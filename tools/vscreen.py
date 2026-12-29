#!/usr/bin/env python3
"""VirtualTouchScreen cross-platform driver: action macros -> PNG screenshots.

The driver starts a headless virtual-screen executable in its own temporary
working directory and talks to it over a tiny synchronous protocol: one
command per stdin line; stdout carries the replies below and business log
lines (any stdout line that is not a protocol marker is ignored):

    step MS X Y PRESSED   advance simulated time by MS (0..60000) while the
                          touch state is X Y PRESSED (PRESSED is 0 or 1);
                          answered by one ``VTS_OK`` line
    frame                 answered by the exact line ``VTS_RGB`` immediately
                          followed by width*height*3 raw RGB888 bytes
                          (top-down, tightly packed) and then ``VTS_OK``
    quit                  exit cleanly; no reply

Frames travel over the stdout pipe by exact length; they never use files.

Public API::

    run(app, width, height, actions, output, settle_ms=150, window=False)

``app`` is the path of the executable, ``actions`` a list of action strings
(see ``parse_actions``) and ``output`` the final PNG path.  ``run`` returns
the PNG files it wrote: the named screenshots in action order, then ``output``.

CLI::

    python vscreen.py --app build/vts_demo --width 480 --height 272 \
        --action "shot before" --action "tap 240,136" --output build/demo.png

Only the Python standard library is required.  ``--window`` additionally
imports ``viewer.py`` from this directory (Tk is used by the viewer, not by
this module).
"""

import argparse
import importlib.util
import os
import queue
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

# Limits mirror 04.lvgl-ui/scripts/capture.ps1 so macros stay portable.
MIN_SIZE, MAX_SIZE = 16, 4096
MIN_SETTLE_MS, MAX_SETTLE_MS = 0, 30000
MIN_TAP_COUNT, MAX_TAP_COUNT = 1, 100
MIN_TAP_INTERVAL, MAX_TAP_INTERVAL = 0, 30000
MIN_TOUCH_MS, MAX_TOUCH_MS = 100, 30000
MIN_WAIT_MS, MAX_WAIT_MS = 0, 30000

# Touch timing in simulated milliseconds.  LVGL samples input roughly every
# 33 ms, so the clock is advanced a little before the first action and after
# every release; otherwise a quick tap or two consecutive taps could be
# sampled as the same state.
INITIAL_FRAME_MS = 50
TAP_DURATION_MS = 100
RELEASE_MS = 40
SWIPE_SEGMENT_MS = 30

# Safety nets against a stuck or silent app.
COMMAND_TIMEOUT = 15.0  # seconds to wait for VTS_OK after step/frame
QUIT_TIMEOUT = 10.0  # seconds to wait for a clean exit after quit

OK_MARKER = b"VTS_OK"
ERROR_MARKER = b"VTS_ERROR"
RGB_MARKER = b"VTS_RGB"

_TAP_RE = re.compile(r"tap\s+(\S+)(?:\s+([0-9]{1,3})\s+([0-9]{1,5}))?")
_HOLD_RE = re.compile(r"hold\s+(\S+)\s+([0-9]{1,5})")
_SWIPE_RE = re.compile(r"swipe\s+(\S+)\s+(\S+)\s+([0-9]{1,5})")
_WAIT_RE = re.compile(r"wait\s+([0-9]{1,5})")
_SHOT_RE = re.compile(r"shot\s+([a-z0-9][a-z0-9_-]{0,39})")
_POSITION_RE = re.compile(r"([0-9]{1,4}),([0-9]{1,4})")


class VScreenError(ValueError):
    """Invalid argument/action or a failure while talking to the app."""


def _int_arg(value, name, low, high):
    if isinstance(value, bool) or not isinstance(value, int):
        raise VScreenError(f"{name} must be an integer in {low}..{high}, got {value!r}")
    if not low <= value <= high:
        raise VScreenError(f"{name} must be in {low}..{high}, got {value}")
    return value


def _output_path(output):
    try:
        path = os.fspath(output)
    except TypeError as exc:
        raise VScreenError(f"output must be a .png file path, got {output!r}") from exc
    if isinstance(path, bytes):
        path = os.fsdecode(path)
    name = os.path.basename(path)
    if not path or not name.lower().endswith(".png") or len(name) <= 4:
        raise VScreenError(f"Output must be a .png file path: {output!r}")
    return path


def _position(token, width, height, action):
    match = _POSITION_RE.fullmatch(token)
    if not match:
        raise VScreenError(f"Expected a logical x,y position for {action!r}: {token}")
    x, y = int(match.group(1)), int(match.group(2))
    if x >= width or y >= height:
        raise VScreenError(
            f"Expected a logical x,y position inside {width}x{height} for {action!r}: {token}"
        )
    return x, y


def parse_actions(actions, width, height):
    """Validate action strings and expand them into a step plan.

    Accepted syntax (leading/trailing whitespace is ignored)::

        tap x,y [count [interval]]   count 1..100 (default 1), interval 0..30000 ms (default 0)
        hold x,y ms                  ms 100..30000
        swipe x,y x,y ms             ms 100..30000, endpoints must differ
        wait ms                      ms 0..30000
        shot name                    name [a-z0-9][a-z0-9_-]{0,39}, unique
    """
    if isinstance(actions, (str, bytes)):
        raise VScreenError("actions must be a list of strings, not a single string")
    try:
        items = list(actions)
    except TypeError as exc:
        raise VScreenError("actions must be a list of strings") from exc

    plan = []
    shot_names = set()
    for raw in items:
        if not isinstance(raw, str):
            raise VScreenError(f"action must be a string, got {raw!r}")
        text = raw.strip()

        match = _TAP_RE.fullmatch(text)
        if match:
            x, y = _position(match.group(1), width, height, text)
            count = int(match.group(2)) if match.group(2) is not None else 1
            interval = int(match.group(3)) if match.group(3) is not None else 0
            if not MIN_TAP_COUNT <= count <= MAX_TAP_COUNT or not (
                MIN_TAP_INTERVAL <= interval <= MAX_TAP_INTERVAL
            ):
                raise VScreenError(
                    f"Tap expects a count of 1..100 and an interval of 0..30000 ms: {text}"
                )
            plan.append({"kind": "tap", "x": x, "y": y, "count": count, "interval": interval})
            continue

        match = _HOLD_RE.fullmatch(text)
        if match:
            x, y = _position(match.group(1), width, height, text)
            duration = int(match.group(2))
            if not MIN_TOUCH_MS <= duration <= MAX_TOUCH_MS:
                raise VScreenError(f"Hold expects 100..30000 ms: {text}")
            plan.append({"kind": "hold", "x": x, "y": y, "duration": duration})
            continue

        match = _SWIPE_RE.fullmatch(text)
        if match:
            start = _position(match.group(1), width, height, text)
            end = _position(match.group(2), width, height, text)
            duration = int(match.group(3))
            if not MIN_TOUCH_MS <= duration <= MAX_TOUCH_MS:
                raise VScreenError(f"Swipe expects 100..30000 ms: {text}")
            if start == end:
                raise VScreenError(f"Swipe endpoints must differ: {text}")
            plan.append({"kind": "swipe", "from": start, "to": end, "duration": duration})
            continue

        match = _WAIT_RE.fullmatch(text)
        if match:
            duration = int(match.group(1))
            if duration > MAX_WAIT_MS:
                raise VScreenError(f"Wait expects 0..30000 ms: {text}")
            plan.append({"kind": "wait", "duration": duration})
            continue

        match = _SHOT_RE.fullmatch(text)
        if match:
            name = match.group(1)
            if name.lower() in shot_names:
                raise VScreenError(f"Duplicate screenshot name: {name}")
            shot_names.add(name.lower())
            plan.append({"kind": "shot", "name": name})
            continue

        raise VScreenError(f"Invalid action: {raw!r}. Use tap, hold, swipe, wait or shot.")
    return plan


def _encode_png(width, height, rgb):
    """Encode tightly packed top-down RGB888 bytes as an 8-bit RGB PNG."""
    stride = width * 3
    raw = bytearray()
    for offset in range(0, stride * height, stride):
        raw.append(0)  # filter type 0 (None) for every scanline
        raw.extend(rgb[offset:offset + stride])

    def chunk(kind, data):
        return (
            struct.pack(">I", len(data))
            + kind
            + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
        )

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )


def _write_png(path, width, height, rgb):
    data = _encode_png(width, height, rgb)
    parent = os.path.dirname(os.path.abspath(path))
    try:
        os.makedirs(parent, exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
    except OSError as exc:
        raise VScreenError(f"failed to write screenshot {path}: {exc}") from exc


def _read_exact(stream, size):
    """Read up to *size* bytes; a shorter result means the stream ended early."""
    chunks = []
    remaining = size
    while remaining:
        chunk = stream.read(remaining)
        if not chunk:
            break
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


class _Session:
    """One app process, its temporary working directory and the protocol."""

    def __init__(self, app, width, height):
        self.width = width
        self.height = height
        self._lock = threading.Lock()
        # Reader events: ("line", bytes) | ("frame", bytes) | ("error", text) | ("eof", None)
        self._lines = queue.Queue()
        self._frame_size = 0  # payload bytes the next VTS_RGB marker must carry
        self._tmp = tempfile.mkdtemp(prefix="vscreen-")
        self._stderr_path = os.path.join(self._tmp, "stderr.log")
        self._stderr = open(self._stderr_path, "wb")
        try:
            self._proc = subprocess.Popen(
                [app, str(width), str(height)],
                cwd=self._tmp,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=self._stderr,  # a file, so app logs can never fill a pipe
            )
        except OSError as exc:
            self._stderr.close()
            shutil.rmtree(self._tmp, ignore_errors=True)
            raise VScreenError(f"failed to start {app}: {exc}") from exc
        self._reader = threading.Thread(target=self._pump, daemon=True)
        self._reader.start()

    def _pump(self):
        """Parse stdout into events: reply/log lines, binary frames and EOF.

        ``VTS_RGB`` is recognised as a marker line; the raw RGB bytes that
        follow are read by exact length (so newlines and any other byte value
        are payload, not delimiters), and the line after them is the reply.
        """
        stream = self._proc.stdout
        try:
            while True:
                raw = stream.readline()
                if not raw:
                    break
                if raw.strip() == RGB_MARKER:
                    size = self._frame_size
                    self._frame_size = 0
                    if not size:
                        self._lines.put(
                            ("error", "unexpected VTS_RGB frame when none was requested")
                        )
                        return
                    data = _read_exact(stream, size)
                    if len(data) != size:
                        self._lines.put((
                            "error",
                            f"short frame read: expected {size} bytes, got {len(data)} "
                            "bytes before end of stream",
                        ))
                        return
                    self._lines.put(("frame", data))
                    continue
                self._lines.put(("line", raw))
        except (OSError, ValueError) as exc:
            self._lines.put(("error", f"failed to read app stdout: {exc}"))
        finally:
            self._lines.put(("eof", None))

    def _exit_detail(self):
        code = self._proc.poll()
        return "" if code is None else f" (process exit code {code})"

    def _stderr_tail(self, limit=1500):
        try:
            with open(self._stderr_path, "rb") as handle:
                handle.seek(0, os.SEEK_END)
                handle.seek(max(0, handle.tell() - limit))
                text = handle.read().decode("utf-8", "replace").strip()
        except OSError:
            return ""
        return f"; stderr tail: {text}" if text else ""

    def _request(self, command, want_frame=False):
        """Send one command and wait for its complete reply.

        ``step`` is answered by a ``VTS_OK`` line.  ``frame`` is answered by
        a ``VTS_RGB`` line, exactly width*height*3 raw bytes and a final
        ``VTS_OK`` line.  Other stdout lines are business logs and ignored.
        """
        timeout = COMMAND_TIMEOUT
        try:
            self._proc.stdin.write(command.encode("ascii") + b"\n")
            self._proc.stdin.flush()
        except (OSError, ValueError) as exc:
            raise VScreenError(
                f"failed to send {command!r} to the app: {exc}"
                f"{self._exit_detail()}{self._stderr_tail()}"
            ) from exc
        deadline = time.monotonic() + timeout
        frame_data = None
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise VScreenError(
                    f"timed out after {timeout:g}s waiting for VTS_OK to {command!r}"
                    f"{self._exit_detail()}{self._stderr_tail()}"
                )
            try:
                kind, payload = self._lines.get(timeout=remaining)
            except queue.Empty:
                continue
            if kind == "line":
                marker = payload.strip()
                if marker == OK_MARKER:
                    if want_frame and frame_data is None:
                        raise VScreenError(
                            f"app replied VTS_OK to {command!r} without sending a VTS_RGB frame"
                            f"{self._exit_detail()}{self._stderr_tail()}"
                        )
                    return frame_data
                if marker == ERROR_MARKER:
                    raise VScreenError(
                        f"app reported VTS_ERROR for {command!r}{self._stderr_tail()}"
                    )
                # Any other stdout line is business log noise and is ignored.
            elif kind == "frame":
                if not want_frame or frame_data is not None:
                    raise VScreenError(
                        f"unexpected VTS_RGB frame while waiting for a reply to {command!r}"
                        f"{self._exit_detail()}{self._stderr_tail()}"
                    )
                frame_data = payload
            elif kind == "error":
                raise VScreenError(
                    f"protocol error while waiting for a reply to {command!r}: {payload}"
                    f"{self._exit_detail()}{self._stderr_tail()}"
                )
            else:  # "eof": the reader has seen the end of stdout
                if want_frame and frame_data is None:
                    raise VScreenError(
                        f"app exited before sending the VTS_RGB frame for {command!r}"
                        f"{self._exit_detail()}{self._stderr_tail()}"
                    )
                raise VScreenError(
                    f"app exited before replying VTS_OK to {command!r}"
                    f"{self._exit_detail()}{self._stderr_tail()}"
                )

    def step(self, ms, x, y, pressed):
        """Advance simulated time by ms while holding the touch state."""
        _int_arg(ms, "ms", 0, 60000)
        _int_arg(x, "x", 0, self.width - 1)
        _int_arg(y, "y", 0, self.height - 1)
        flag = int(pressed) if isinstance(pressed, bool) else _int_arg(pressed, "pressed", 0, 1)
        with self._lock:
            self._request(f"step {ms} {x} {y} {flag}")

    def frame(self):
        """Ask for a fresh frame; return width*height*3 RGB888 bytes from stdout."""
        expected = self.width * self.height * 3
        with self._lock:
            # Tell the reader how many raw bytes follow the next VTS_RGB marker.
            self._frame_size = expected
            data = self._request("frame", want_frame=True)
        if len(data) != expected:
            raise VScreenError(
                f"frame payload has {len(data)} bytes, expected {expected} "
                f"({self.width}x{self.height} RGB888)"
            )
        return data

    def quit(self):
        """Ask the app to exit cleanly and require exit code 0."""
        with self._lock:
            try:
                self._proc.stdin.write(b"quit\n")
                self._proc.stdin.flush()
                self._proc.stdin.close()
            except (OSError, ValueError) as exc:
                raise VScreenError(
                    f"failed to send quit: {exc}{self._exit_detail()}{self._stderr_tail()}"
                ) from exc
            try:
                code = self._proc.wait(timeout=QUIT_TIMEOUT)
            except subprocess.TimeoutExpired as exc:
                raise VScreenError(
                    f"app did not exit within {QUIT_TIMEOUT:g}s after quit"
                    f"{self._stderr_tail()}"
                ) from exc
            if code != 0:
                raise VScreenError(f"app exited with code {code} after quit{self._stderr_tail()}")

    def _kill_tree(self):
        """Kill the app and, on Windows, any children (batch wrappers etc.)."""
        proc = self._proc
        if proc.poll() is not None:
            return
        if os.name == "nt":
            flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            try:
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=flags,
                    timeout=5,
                )
            except (OSError, subprocess.SubprocessError):
                pass
        if proc.poll() is None:
            try:
                proc.kill()
            except OSError:
                pass
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass

    def dispose(self):
        """Kill a still-running app and remove every temporary artifact."""
        self._kill_tree()
        self._reader.join(timeout=5)
        for stream in (self._proc.stdin, self._proc.stdout):
            try:
                stream.close()
            except (OSError, ValueError):
                pass
        try:
            self._stderr.close()
        except OSError:
            pass
        shutil.rmtree(self._tmp, ignore_errors=True)


def _load_viewer():
    """Return the interactive viewer module (sys.modules stub or viewer.py)."""
    module = sys.modules.get("viewer")
    if module is None or not callable(getattr(module, "show", None)):
        here = os.path.dirname(os.path.abspath(__file__))
        path = os.path.join(here, "viewer.py")
        if not os.path.isfile(path):
            raise VScreenError("--window requires viewer.py next to vscreen.py")
        if here not in sys.path:
            sys.path.insert(0, here)
        spec = importlib.util.spec_from_file_location("viewer", path)
        if spec is None or spec.loader is None:
            raise VScreenError(f"cannot load the viewer module from {path}")
        module = importlib.util.module_from_spec(spec)
        sys.modules["viewer"] = module
        try:
            spec.loader.exec_module(module)
        except BaseException:
            sys.modules.pop("viewer", None)
            raise
    if not callable(getattr(module, "show", None)):
        raise VScreenError("viewer.py must provide show(width, height, step, frame)")
    return module


def run(app, width, height, actions, output, settle_ms=150, window=False):
    """Play *actions* against *app* and write PNG screenshots.

    app       path of the virtual-screen executable (run as ``app width height``)
    width     screen width in pixels, 16..4096
    height    screen height in pixels, 16..4096
    actions   list of action strings, see :func:`parse_actions`
    output    final PNG path (its parent directory is created when needed)
    settle_ms simulated idle time before every screenshot, 0..30000
    window    after the macro, show the same live session via
              ``viewer.show(width, height, step, frame)``

    Returns the PNG paths written: intermediate ``shot`` files in action
    order, followed by *output*.  Any failure raises :class:`VScreenError`
    (or the viewer's own exception); the app is always terminated and its
    temporary working directory removed.
    """
    width = _int_arg(width, "width", MIN_SIZE, MAX_SIZE)
    height = _int_arg(height, "height", MIN_SIZE, MAX_SIZE)
    settle_ms = _int_arg(settle_ms, "settle_ms", MIN_SETTLE_MS, MAX_SETTLE_MS)
    output = _output_path(output)
    plan = parse_actions(actions, width, height)
    try:
        app = os.path.abspath(os.fspath(app))
    except TypeError as exc:
        raise VScreenError(f"app must be an executable path, got {app!r}") from exc
    if not os.path.isfile(app):
        raise VScreenError(f"app executable not found: {app}")

    out_dir = os.path.dirname(output)  # keep the caller's style (relative stays relative)
    stem = os.path.splitext(os.path.basename(output))[0]
    written = []
    session = _Session(app, width, height)
    try:
        pos = [0, 0]  # last touch position; frames never leave a touch pressed

        def idle(ms, pressed=0):
            if ms > 0:
                session.step(ms, pos[0], pos[1], pressed)

        def capture(path):
            if settle_ms > 0:
                session.step(settle_ms, pos[0], pos[1], 0)
            _write_png(path, width, height, session.frame())
            written.append(path)

        # Let the app render its initial frame before the first action.
        session.step(INITIAL_FRAME_MS, 0, 0, 0)
        for item in plan:
            kind = item["kind"]
            if kind == "tap":
                pos[:] = [item["x"], item["y"]]
                for index in range(item["count"]):
                    if index and item["interval"]:
                        idle(item["interval"])
                    idle(TAP_DURATION_MS, 1)
                    idle(RELEASE_MS)
            elif kind == "hold":
                pos[:] = [item["x"], item["y"]]
                idle(item["duration"], 1)
                idle(RELEASE_MS)
            elif kind == "swipe":
                start, end = item["from"], item["to"]
                duration = item["duration"]
                segments = max(2, duration // SWIPE_SEGMENT_MS)
                elapsed = 0
                for index in range(1, segments):
                    target = round(duration * index / segments)
                    # Same interpolation as capture.ps1: i/(segments-1).
                    x = round(start[0] + (end[0] - start[0]) * index / (segments - 1))
                    y = round(start[1] + (end[1] - start[1]) * index / (segments - 1))
                    session.step(target - elapsed, x, y, 1)
                    elapsed = target
                session.step(duration - elapsed, end[0], end[1], 1)
                session.step(RELEASE_MS, end[0], end[1], 0)
                pos[:] = [end[0], end[1]]
            elif kind == "wait":
                idle(item["duration"])
            else:  # shot
                capture(os.path.join(out_dir, f"{stem}-{item['name']}.png"))
        capture(output)
        if window:
            viewer = _load_viewer()
            viewer.show(width, height, session.step, session.frame)
        session.quit()
    finally:
        session.dispose()
    return written


def _build_parser():
    parser = argparse.ArgumentParser(
        prog="vscreen.py",
        description="Drive a headless VirtualTouchScreen app with action macros and save PNG screenshots.",
        epilog=(
            'Actions: "tap x,y [count [interval]]", "hold x,y ms", '
            '"swipe x,y x,y ms", "wait ms", "shot name". '
            "Repeat --action in order; named shots are written next to --output as <stem>-<name>.png."
        ),
    )
    parser.add_argument("--app", required=True, help="path of the virtual-screen executable")
    parser.add_argument("--width", type=int, default=800, help="screen width in pixels (default: 800)")
    parser.add_argument("--height", type=int, default=480, help="screen height in pixels (default: 480)")
    parser.add_argument(
        "--action", action="append", default=[], metavar="ACTION",
        help="action to perform; may be repeated and runs in the given order",
    )
    parser.add_argument("--output", default="preview.png", help="final PNG path (default: preview.png)")
    parser.add_argument(
        "--settle-ms", type=int, default=150, dest="settle_ms", metavar="MS",
        help="idle time added before each screenshot (default: 150)",
    )
    parser.add_argument(
        "--window", action="store_true",
        help="after the macro, show the live session in the viewer window",
    )
    return parser


def main(argv=None):
    args = _build_parser().parse_args(argv)
    try:
        written = run(
            args.app, args.width, args.height, args.action, args.output,
            settle_ms=args.settle_ms, window=args.window,
        )
    except VScreenError as exc:
        print(f"vscreen: error: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("vscreen: interrupted", file=sys.stderr)
        return 130
    for path in written:
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
