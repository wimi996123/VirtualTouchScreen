#!/usr/bin/env python3
"""Cross-process smoke test for the portable virtual touch screen.

Usage::

    python tests/smoke.py <path-to-vts_demo>

The test drives the real ``tools/vscreen.py`` CLI in a subprocess against the
given executable, using only the Python standard library:

    python tools/vscreen.py --app <exe> --width 240 --height 160 \\
        --action "shot before" --action "tap 120,80" --output <tmp>/smoke.png

``--action "shot before"`` stores the pre-tap frame next to ``--output`` as
``smoke-before.png``; ``--output`` receives the post-tap frame.  Both files
must exist, be structurally valid 240x160 PNGs (signature, CRCs, chunk
layout, zlib stream, scanline lengths and filter types are all checked), and
decode to different pixels.  That exercises the app process, the stdin/stdout
line protocol, raw RGB888 frame transfer over the stdout pipe, PNG encoding
and touch handling in one go.  No LVGL, display server, Tk or third-party
package is required.

Exit codes: 0 all checks passed, 1 a check failed (missing app, tool error,
bad PNG, unchanged frames), 2 wrong command line.
"""

import shlex
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

WIDTH = 240
HEIGHT = 160
TOOL_TIMEOUT_SECONDS = 120
PREFIX = "smoke: "
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
# color type -> bytes per pixel for bit depth 8
CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}


class SmokeError(Exception):
    """A smoke check failed; the message explains what was expected."""


def _tail(text, limit=2000):
    text = (text or "").strip()
    if len(text) <= limit:
        return text
    return "..." + text[-limit:]


def _read_chunks(data):
    """Validate the PNG container and return its (type, payload) chunks."""
    if not data.startswith(PNG_SIGNATURE):
        raise SmokeError("missing PNG signature")
    chunks = []
    pos = len(PNG_SIGNATURE)
    while pos < len(data):
        if pos + 12 > len(data):
            raise SmokeError("truncated PNG chunk header")
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        end = pos + 8 + length
        if end + 4 > len(data):
            raise SmokeError("truncated %r chunk" % (kind,))
        payload = data[pos + 8:end]
        (stored_crc,) = struct.unpack(">I", data[end:end + 4])
        actual_crc = zlib.crc32(kind + payload) & 0xFFFFFFFF
        if stored_crc != actual_crc:
            raise SmokeError("bad CRC in %r chunk" % (kind,))
        chunks.append((kind, payload))
        pos = end + 4
        if kind == b"IEND":
            break
    if not chunks or chunks[-1][0] != b"IEND":
        raise SmokeError("missing IEND chunk")
    if pos != len(data):
        raise SmokeError("%d trailing bytes after IEND" % (len(data) - pos))
    return chunks


def _unfilter(raw, width, height, bpp):
    """Undo PNG scanline filters 0..4 and return tightly packed pixels."""
    stride = width * bpp
    if len(raw) != height * (1 + stride):
        raise SmokeError(
            "decompressed image is %d bytes, expected %d" % (len(raw), height * (1 + stride))
        )
    out = bytearray(height * stride)
    previous = bytearray(stride)
    pos = 0
    for y in range(height):
        filter_type = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if filter_type == 0:
            pass
        elif filter_type == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif filter_type == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif filter_type == 3:
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif filter_type == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = previous[i]
                c = previous[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa = abs(p - a)
                pb = abs(p - b)
                pc = abs(p - c)
                if pa <= pb and pa <= pc:
                    predictor = a
                elif pb <= pc:
                    predictor = b
                else:
                    predictor = c
                line[i] = (line[i] + predictor) & 0xFF
        else:
            raise SmokeError("invalid PNG filter type %d on scanline %d" % (filter_type, y))
        out[y * stride:(y + 1) * stride] = line
        previous = line
    return out


def _to_rgb(pixels, channels):
    """Convert decoded pixels (any supported colour type) to packed RGB888."""
    if channels == 3:
        return bytes(pixels)
    if channels == 4:
        rgb = bytearray(len(pixels) // 4 * 3)
        rgb[0::3] = pixels[0::4]
        rgb[1::3] = pixels[1::4]
        rgb[2::3] = pixels[2::4]
        return bytes(rgb)
    if channels == 1:
        rgb = bytearray(len(pixels) * 3)
        rgb[0::3] = pixels
        rgb[1::3] = pixels
        rgb[2::3] = pixels
        return bytes(rgb)
    if channels == 2:
        gray = pixels[0::2]
        rgb = bytearray(len(gray) * 3)
        rgb[0::3] = gray
        rgb[1::3] = gray
        rgb[2::3] = gray
        return bytes(rgb)
    raise SmokeError("unsupported PNG channel count %d" % (channels,))


def decode_png(path):
    """Validate *path* as a PNG and return (width, height, packed RGB888)."""
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise SmokeError("cannot read %s: %s" % (path, exc)) from exc
    chunks = _read_chunks(data)
    if not chunks:
        raise SmokeError("%s contains no chunks" % (path,))
    kind, header = chunks[0]
    if kind != b"IHDR":
        raise SmokeError("%s: first chunk is %r, expected IHDR" % (path, kind))
    if len(header) != 13:
        raise SmokeError("%s: IHDR is %d bytes, expected 13" % (path, len(header)))
    width, height, bit_depth, color_type, compression, filter_method, interlace = (
        struct.unpack(">IIBBBBB", header)
    )
    if width == 0 or height == 0:
        raise SmokeError("%s: PNG has zero width or height" % (path,))
    if bit_depth != 8:
        raise SmokeError("%s: unsupported PNG bit depth %d (expected 8)" % (path, bit_depth))
    if color_type not in CHANNELS:
        raise SmokeError("%s: unsupported PNG color type %d" % (path, color_type))
    if compression != 0:
        raise SmokeError("%s: unsupported PNG compression method %d" % (path, compression))
    if filter_method != 0:
        raise SmokeError("%s: unsupported PNG filter method %d" % (path, filter_method))
    if interlace != 0:
        raise SmokeError("%s: interlaced PNG is not supported by this test" % (path,))

    known = {b"IHDR", b"PLTE", b"IDAT", b"IEND"}
    idat = bytearray()
    saw_iend = False
    for kind, payload in chunks:
        if kind == b"IHDR" and payload is not header:
            raise SmokeError("%s: duplicate IHDR chunk" % (path,))
        if kind == b"IDAT":
            idat.extend(payload)
        elif kind == b"IEND":
            if payload:
                raise SmokeError("%s: IEND carries %d bytes of data" % (path, len(payload)))
            saw_iend = True
        elif kind not in known and not (kind[0] & 0x20):
            # Unknown critical chunk (uppercase first letter): cannot safely skip.
            raise SmokeError("%s: unknown critical chunk %r" % (path, kind))
    if not saw_iend:
        raise SmokeError("%s: missing IEND chunk" % (path,))
    if not idat:
        raise SmokeError("%s: no IDAT image data" % (path,))
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error as exc:
        raise SmokeError("%s: corrupt IDAT zlib stream: %s" % (path, exc)) from exc

    channels = CHANNELS[color_type]
    pixels = _unfilter(raw, width, height, channels)
    return width, height, _to_rgb(pixels, channels)


def _run_tool(cmd, cwd):
    """Run vscreen.py once and return the CompletedProcess, or raise SmokeError."""
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd),
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf-8",
            errors="replace",
            timeout=TOOL_TIMEOUT_SECONDS,
        )
    except subprocess.TimeoutExpired as exc:
        raise SmokeError(
            "timed out after %ds: %s" % (TOOL_TIMEOUT_SECONDS, shlex.join(cmd))
        ) from exc
    except OSError as exc:
        raise SmokeError("cannot start %s: %s" % (shlex.join(cmd), exc)) from exc
    if proc.returncode != 0:
        detail = ["vscreen.py exited with code %d" % proc.returncode, "command: " + shlex.join(cmd)]
        if proc.stdout.strip():
            detail.append("stdout: " + _tail(proc.stdout))
        if proc.stderr.strip():
            detail.append("stderr: " + _tail(proc.stderr))
        raise SmokeError("\n  ".join(detail))
    return proc


def check(repo_root, app):
    """Run the end-to-end check; return a one-line summary on success."""
    tool = repo_root / "tools" / "vscreen.py"
    if not tool.is_file():
        raise SmokeError("missing %s" % (tool,))
    if not app.is_file():
        raise SmokeError("app executable not found: %s" % (app,))

    with tempfile.TemporaryDirectory(prefix="vts-smoke-") as tmp:
        tmpdir = Path(tmp)
        output = tmpdir / "smoke.png"
        before = tmpdir / "smoke-before.png"
        cmd = [
            sys.executable,
            str(tool),
            "--app", str(app),
            "--width", str(WIDTH),
            "--height", str(HEIGHT),
            "--action", "shot before",
            "--action", "tap 120,80",
            "--output", str(output),
        ]
        proc = _run_tool(cmd, repo_root)

        for name, path in (("pre-tap screenshot", before), ("post-tap screenshot", output)):
            if not path.is_file():
                raise SmokeError(
                    "missing %s: %s\n  command: %s\n  stdout: %s\n  stderr: %s"
                    % (
                        name, path, shlex.join(cmd),
                        _tail(proc.stdout, 500), _tail(proc.stderr, 500),
                    )
                )

        before_w, before_h, before_rgb = decode_png(before)
        after_w, after_h, after_rgb = decode_png(output)
        if (before_w, before_h) != (WIDTH, HEIGHT):
            raise SmokeError(
                "%s is %dx%d, expected %dx%d" % (before, before_w, before_h, WIDTH, HEIGHT)
            )
        if (after_w, after_h) != (WIDTH, HEIGHT):
            raise SmokeError(
                "%s is %dx%d, expected %dx%d" % (output, after_w, after_h, WIDTH, HEIGHT)
            )

        pixels_before = [before_rgb[i:i + 3] for i in range(0, len(before_rgb), 3)]
        pixels_after = [after_rgb[i:i + 3] for i in range(0, len(after_rgb), 3)]
        changed = sum(1 for a, b in zip(pixels_before, pixels_after) if a != b)
        if changed == 0:
            raise SmokeError(
                "the two screenshots are pixel-identical; tapping 120,80 had no visible effect\n"
                "  before: %s\n  after:  %s" % (before, output)
            )

        return (
            "%dx%d PNGs valid; %d of %d pixels changed after 'tap 120,80' (%d bytes before, %d bytes after)"
            % (WIDTH, HEIGHT, changed, len(pixels_before), before.stat().st_size, output.stat().st_size)
        )


def main(argv=None):
    args = list(sys.argv[1:] if argv is None else argv)
    if len(args) != 1 or args[0] in ("-h", "--help"):
        print("usage: python tests/smoke.py <path-to-vts_demo>", file=sys.stderr)
        return 2
    repo_root = Path(__file__).resolve().parent.parent
    # Resolve the app against the caller's cwd, then run the tool from the repo
    # root so it never depends on where smoke.py was invoked from.
    app = Path(args[0]).expanduser()
    if not app.is_absolute():
        app = Path.cwd() / app
    app = app.resolve()
    try:
        summary = check(repo_root, app)
    except SmokeError as exc:
        print(PREFIX + "FAILED: " + str(exc), file=sys.stderr)
        return 1
    print(PREFIX + "OK: " + summary)
    return 0


if __name__ == "__main__":
    sys.exit(main())
