#!/usr/bin/env python3
"""Self-contained tests for tools/vscreen.py (no real virtual-screen app).

A small fake app written in plain Python, started through a ``.cmd`` or
``.sh`` launcher, speaks the VTS_OK/VTS_RGB pipe protocol.  It records every
command it receives, renders a deterministic RGB frame (sent as
``VTS_RGB\n`` + raw bytes + ``VTS_OK\n`` on stdout) that encodes the
simulated clock/touch state, and can simulate failures (VTS_ERROR, crashes,
hangs, missing/short frame payloads).

Run directly (Python 3.9+)::

    python tests/test_actions.py
"""

import os
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import textwrap
import time
import types
import unittest
import zlib
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)

import vscreen  # noqa: E402

WIDTH, HEIGHT = 24, 16

# --------------------------------------------------------------------------
# Fake virtual-screen app
# --------------------------------------------------------------------------
FAKE_SERVER = r'''
import os
import sys
import time

WIDTH = int(sys.argv[1])
HEIGHT = int(sys.argv[2])
LOG = os.environ.get("FAKE_VTS_LOG", "")
MODE = os.environ.get("FAKE_VTS_MODE", "ok")
EXIT = int(os.environ.get("FAKE_VTS_EXIT", "0"))
total = 0
touch_x = 0
touch_y = 0
pressed = 0
commands = 0


def log(line):
    if LOG:
        with open(LOG, "a", encoding="utf-8") as handle:
            handle.write(line + "\n")


def say(line):
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def send_frame(data):
    # VTS_RGB line, raw RGB888 bytes (no separator), then VTS_OK.
    sys.stdout.flush()
    sys.stdout.buffer.write(b"VTS_RGB\n" + data + b"VTS_OK\n")
    sys.stdout.buffer.flush()


def render():
    out = bytearray()
    for sy in range(HEIGHT):
        for sx in range(WIDTH):
            out.append((total + sx) & 255)
            out.append((touch_x + sy) & 255)
            out.append((touch_y + sx * 2 + pressed * 50) & 255)
    return bytes(out)


log("ARGS %d %d" % (WIDTH, HEIGHT))
log("CWD " + os.getcwd())
log("PID %d" % os.getpid())
while True:
    raw = sys.stdin.readline()
    if not raw:
        break
    line = raw.rstrip("\r\n")
    commands += 1
    log("CMD " + line)
    if MODE == "crash" and commands >= int(os.environ.get("FAKE_VTS_CRASH_AFTER", "2")):
        sys.exit(5)
    # Business logs on both streams that the driver must ignore.
    say("I: business log line that is not a marker")
    say("VTS_OKAY is not the marker")
    if commands == 1:
        # More than a pipe buffer of stderr noise: a naive PIPE would deadlock.
        sys.stderr.write("D: " + "x" * 65536 + "\n")
    sys.stderr.write("D: stderr business log\n")
    sys.stderr.flush()
    if line == "quit":
        log("QUIT %d" % EXIT)
        if MODE == "ignore_quit":
            time.sleep(120)
        sys.exit(EXIT)
    parts = line.split(" ")
    if parts[0] == "step":
        total += int(parts[1])
        touch_x = int(parts[2])
        touch_y = int(parts[3])
        pressed = int(parts[4])
        say("VTS_OK")
    elif parts[0] == "frame":
        if MODE == "hang":
            time.sleep(120)  # never reply: the driver must time out and kill us
        if MODE == "error":
            say("VTS_ERROR")
            continue
        if MODE == "noframe":
            say("VTS_OK")  # a reply without the VTS_RGB frame payload
            continue
        data = render()
        if MODE == "marker":
            # Protocol-looking text inside the binary payload must be treated as data.
            data = b"\nVTS_OK\nVTS_RGB\n" + data[16:]
        if MODE == "partial_hang":
            # Header plus half the payload, then silence: the driver must time out.
            sys.stdout.flush()
            sys.stdout.buffer.write(b"VTS_RGB\n" + data[:len(data) // 2])
            sys.stdout.buffer.flush()
            time.sleep(120)
            continue
        if MODE == "short":
            # Truncated payload: fewer bytes than promised, then end of stream.
            sys.stdout.flush()
            sys.stdout.buffer.write(b"VTS_RGB\n" + data[:-1])
            sys.stdout.buffer.flush()
            sys.exit(0)
        send_frame(data)
    else:
        say("VTS_ERROR")
sys.exit(0)
'''


def process_alive(pid):
    """Best-effort cross-platform liveness check for a fake-app process."""
    if os.name == "nt":
        try:
            result = subprocess.run(
                ["tasklist", "/FI", "PID eq %d" % pid, "/NH", "/FO", "CSV"],
                capture_output=True, text=True, timeout=15,
            )
        except (OSError, subprocess.SubprocessError):
            return False
        return ('"%d"' % pid) in result.stdout
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False
    return True


def expected_rgb(width, height, total, touch_x, touch_y, pressed=0):
    """Mirror of the fake app's render(): must match the raw bytes on stdout."""
    out = bytearray()
    for sy in range(height):
        for sx in range(width):
            out.append((total + sx) & 255)
            out.append((touch_x + sy) & 255)
            out.append((touch_y + sx * 2 + pressed * 50) & 255)
    return bytes(out)


def decode_png(path):
    """Strict minimal PNG reader for 8-bit RGB, non-interlaced, filter 0."""
    with open(path, "rb") as handle:
        data = handle.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "bad PNG signature"
    pos = 8
    chunks = []
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        (crc,) = struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])
        assert zlib.crc32(kind + body) & 0xFFFFFFFF == crc, "bad CRC in %r" % kind
        chunks.append((kind, body))
        pos += 12 + length
    assert pos == len(data), "trailing bytes after IEND"
    assert chunks[0][0] == b"IHDR", "IHDR must come first"
    assert chunks[-1][0] == b"IEND" and chunks[-1][1] == b"", "bad IEND"
    width, height, depth, color, comp, filt, interlace = struct.unpack(">IIBBBBB", chunks[0][1])
    assert (depth, color, comp, filt, interlace) == (8, 2, 0, 0, 0), "expected 8-bit RGB PNG"
    raw = zlib.decompress(b"".join(body for kind, body in chunks if kind == b"IDAT"))
    stride = width * 3
    assert len(raw) == (stride + 1) * height, "unexpected raw image size"
    pixels = bytearray()
    for y in range(height):
        start = y * (stride + 1)
        assert raw[start] == 0, "expected filter type 0"
        pixels += raw[start + 1:start + 1 + stride]
    return width, height, bytes(pixels)


def plan_commands(actions, settle_ms=150):
    """Reference model of the commands the driver should send for *actions*."""
    commands = ["step 50 0 0 0"]
    pos = (0, 0)
    for action in actions:
        parts = action.split()
        kind = parts[0]
        if kind == "tap":
            x, y = map(int, parts[1].split(","))
            count = int(parts[2]) if len(parts) > 2 else 1
            interval = int(parts[3]) if len(parts) > 3 else 0
            pos = (x, y)
            for index in range(count):
                if index and interval:
                    commands.append("step %d %d %d 0" % (interval, x, y))
                commands.append("step 100 %d %d 1" % (x, y))
                commands.append("step 40 %d %d 0" % (x, y))
        elif kind == "hold":
            x, y = map(int, parts[1].split(","))
            pos = (x, y)
            commands.append("step %d %d %d 1" % (int(parts[2]), x, y))
            commands.append("step 40 %d %d 0" % (x, y))
        elif kind == "swipe":
            ax, ay = map(int, parts[1].split(","))
            bx, by = map(int, parts[2].split(","))
            duration = int(parts[3])
            segments = duration // 30
            elapsed = 0
            for index in range(1, segments):
                target = round(duration * index / segments)
                x = round(ax + (bx - ax) * index / (segments - 1))
                y = round(ay + (by - ay) * index / (segments - 1))
                commands.append("step %d %d %d 1" % (target - elapsed, x, y))
                elapsed = target
            commands.append("step %d %d %d 1" % (duration - elapsed, bx, by))
            commands.append("step 40 %d %d 0" % (bx, by))
            pos = (bx, by)
        elif kind == "wait":
            if int(parts[1]):
                commands.append("step %d %d %d 0" % (int(parts[1]), pos[0], pos[1]))
        elif kind == "shot":
            if settle_ms:
                commands.append("step %d %d %d 0" % (settle_ms, pos[0], pos[1]))
            commands.append("frame")
        else:
            raise AssertionError("plan_commands cannot model %r" % action)
    if settle_ms:
        commands.append("step %d %d %d 0" % (settle_ms, pos[0], pos[1]))
    commands.append("frame")
    commands.append("quit")
    return commands


class FakeAppCase(unittest.TestCase):
    """Creates the fake app launcher and a per-test log/temp/output area."""

    @classmethod
    def setUpClass(cls):
        cls.support = tempfile.mkdtemp(prefix="vscreen-test-support-")
        cls.server = os.path.join(cls.support, "fake_vts.py")
        with open(cls.server, "w", encoding="utf-8") as handle:
            handle.write(FAKE_SERVER)
        cls.app = cls._make_launcher(os.path.join(cls.support, "fake_vts"))

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.support, ignore_errors=True)

    @classmethod
    def _make_launcher(cls, base):
        if os.name == "nt":
            path = base + ".cmd"
            with open(path, "w", encoding="utf-8", newline="\r\n") as handle:
                handle.write('@echo off\n"%s" "%s" %%*\n' % (sys.executable, cls.server))
            return path
        path = base + ".sh"
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(
                "#!/bin/sh\nexec %s %s \"$@\"\n"
                % (shlex.quote(sys.executable), shlex.quote(cls.server))
            )
        os.chmod(path, 0o755)
        return path

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="vscreen-test-")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.log = os.path.join(self.tmp, "fake.log")
        self.out = os.path.join(self.tmp, "out", "preview.png")

    # -- environment -------------------------------------------------------
    def set_env(self, **values):
        for key, value in values.items():
            previous = os.environ.get(key)

            def restore(name=key, old=previous):
                if old is None:
                    os.environ.pop(name, None)
                else:
                    os.environ[name] = old

            os.environ[key] = str(value)
            self.addCleanup(restore)

    def configure(self, mode="ok", exit_code=0, **extra):
        values = {
            "FAKE_VTS_LOG": self.log,
            "FAKE_VTS_MODE": mode,
            "FAKE_VTS_EXIT": str(exit_code),
        }
        values.update(extra)
        self.set_env(**values)

    # -- fake-app evidence -------------------------------------------------
    def logs(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log, "r", encoding="utf-8", errors="replace") as handle:
            return handle.read().splitlines()

    def field(self, prefix):
        for line in self.logs():
            if line.startswith(prefix):
                return line[len(prefix):]
        return None

    def commands(self):
        return [line[4:] for line in self.logs() if line.startswith("CMD ")]

    def assert_dead_and_clean(self):
        pid = int(self.field("PID "))
        deadline = time.time() + 8
        while time.time() < deadline and process_alive(pid):
            time.sleep(0.05)
        self.assertFalse(process_alive(pid), "fake app process %d is still running" % pid)
        cwd = self.field("CWD ")
        self.assertTrue(cwd)
        self.assertFalse(os.path.exists(cwd), "temporary working directory was not removed: %s" % cwd)


# --------------------------------------------------------------------------
# Action grammar and argument validation
# --------------------------------------------------------------------------
class ValidationTests(unittest.TestCase):
    def test_parse_expands_actions(self):
        plan = vscreen.parse_actions(
            ["  tap 10,20 2 30  ", "hold 1,2 100", "swipe 3,4 5,6 150", "wait 0", "shot home"],
            800, 480,
        )
        self.assertEqual(plan, [
            {"kind": "tap", "x": 10, "y": 20, "count": 2, "interval": 30},
            {"kind": "hold", "x": 1, "y": 2, "duration": 100},
            {"kind": "swipe", "from": (3, 4), "to": (5, 6), "duration": 150},
            {"kind": "wait", "duration": 0},
            {"kind": "shot", "name": "home"},
        ])
        self.assertEqual(
            vscreen.parse_actions(["tap 0,0"], 800, 480),
            [{"kind": "tap", "x": 0, "y": 0, "count": 1, "interval": 0}],
        )
        self.assertEqual(vscreen.parse_actions([], 800, 480), [])

    def test_boundary_values_are_accepted(self):
        plan = vscreen.parse_actions(
            ["tap 799,479 100 30000", "hold 0,0 100", "hold 799,479 30000",
             "swipe 0,0 799,479 30000", "swipe 7,7 7,8 100", "wait 0", "wait 30000",
             "shot " + "a" * 40, "shot 0_-"],
            800, 480,
        )
        self.assertEqual(len(plan), 9)

    def test_invalid_actions_are_rejected(self):
        cases = [
            ("", 800, 480, "Invalid action"),
            ("   ", 800, 480, "Invalid action"),
            ("tap", 800, 480, "Invalid action"),
            ("TAP 1,2", 800, 480, "Invalid action"),
            ("Tap 1,2", 800, 480, "Invalid action"),
            ("tap 1,2 0 0", 800, 480, "Tap expects"),
            ("tap 1,2 101 0", 800, 480, "Tap expects"),
            ("tap 1,2 1 30001", 800, 480, "Tap expects"),
            ("tap 1,2 1", 800, 480, "Invalid action"),
            ("tap 1,2 1 2 3", 800, 480, "Invalid action"),
            ("tap 1,2,3", 800, 480, "position"),
            ("tap a,b", 800, 480, "position"),
            ("tap -1,0", 800, 480, "position"),
            ("tap 1, 2", 800, 480, "Invalid action"),
            ("tap 800,0", 800, 480, "inside 800x480"),
            ("tap 0,480", 800, 480, "inside 800x480"),
            ("tap 12345,0", 800, 480, "position"),
            ("hold 1,2 99", 800, 480, "Hold expects"),
            ("hold 1,2 30001", 800, 480, "Hold expects"),
            ("hold 1,2", 800, 480, "Invalid action"),
            ("hold 800,0 100", 800, 480, "inside 800x480"),
            ("swipe 1,1 1,1 100", 800, 480, "endpoints must differ"),
            ("swipe 1,1 2,2 99", 800, 480, "Swipe expects"),
            ("swipe 1,1 2,2 30001", 800, 480, "Swipe expects"),
            ("swipe 1,1 2,2", 800, 480, "Invalid action"),
            ("swipe 1,1 800,2 100", 800, 480, "inside 800x480"),
            ("wait 30001", 800, 480, "Wait expects"),
            ("wait -1", 800, 480, "Invalid action"),
            ("wait 1 2", 800, 480, "Invalid action"),
            ("wait 100000", 800, 480, "Invalid action"),
            ("shot", 800, 480, "Invalid action"),
            ("shot Home", 800, 480, "Invalid action"),
            ("shot -home", 800, 480, "Invalid action"),
            ("shot home!", 800, 480, "Invalid action"),
            ("shot " + "a" * 41, 800, 480, "Invalid action"),
            ("shot a b", 800, 480, "Invalid action"),
            ("drag 1,1 2,2 100", 800, 480, "Invalid action"),
        ]
        for action, width, height, expected in cases:
            with self.subTest(action=action):
                with self.assertRaises(vscreen.VScreenError) as caught:
                    vscreen.parse_actions([action], width, height)
                self.assertIn(expected, str(caught.exception))

    def test_duplicate_shot_names_are_rejected(self):
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.parse_actions(["shot home", "tap 1,1", "shot home"], 800, 480)
        self.assertIn("Duplicate screenshot name", str(caught.exception))

    def test_action_list_must_be_a_list_of_strings(self):
        for bad in ("tap 1,1", b"tap 1,1", None, 5):
            with self.subTest(bad=bad):
                with self.assertRaises(vscreen.VScreenError):
                    vscreen.parse_actions(bad, 800, 480)
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.parse_actions(["tap 1,1", 7], 800, 480)
        self.assertIn("must be a string", str(caught.exception))

    def test_run_validates_arguments_before_spawning(self):
        missing = os.path.join(tempfile.gettempdir(), "vscreen-no-such-app-xyz")
        out = os.path.join(tempfile.gettempdir(), "vscreen-arg-test.png")
        cases = [
            ({"width": 15}, "width"),
            ({"width": 4097}, "width"),
            ({"height": 15}, "height"),
            ({"height": 4097}, "height"),
            ({"width": "800"}, "width"),
            ({"width": True}, "width"),
            ({"settle_ms": -1}, "settle_ms"),
            ({"settle_ms": 30001}, "settle_ms"),
            ({"output": "preview.jpg"}, "png"),
            ({"output": "preview"}, "png"),
            ({"output": os.path.join(tempfile.gettempdir(), ".png")}, "png"),
        ]
        for overrides, expected in cases:
            kwargs = dict(app=missing, width=800, height=480, actions=["tap 1,1"], output=out)
            kwargs.update(overrides)
            with self.subTest(overrides=overrides):
                with self.assertRaises(vscreen.VScreenError) as caught:
                    vscreen.run(**kwargs)
                self.assertIn(expected, str(caught.exception))
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(missing, 800, 480, ["bogus"], out)
        self.assertIn("Invalid action", str(caught.exception))
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(missing, 800, 480, ["tap 1,1"], out)
        self.assertIn("not found", str(caught.exception))
        self.assertFalse(os.path.exists(out))


# --------------------------------------------------------------------------
# Protocol playback, PNG output and viewer hand-off
# --------------------------------------------------------------------------
class MacroProtocolTests(FakeAppCase):
    def test_full_macro_protocol_and_pngs(self):
        self.configure()
        actions = [
            "tap 3,4",
            "wait 50",
            "shot a",
            "hold 10,2 250",
            "swipe 1,1 20,10 300",
            "tap 5,5 3 40",
            "shot b",
        ]
        written = vscreen.run(self.app, WIDTH, HEIGHT, actions, self.out)
        expected = [
            "step 50 0 0 0",                          # initial frame, before any action
            "step 100 3 4 1", "step 40 3 4 0",        # tap 3,4
            "step 50 3 4 0",                          # wait 50
            "step 150 3 4 0", "frame",                # settle + shot a
            "step 250 10 2 1", "step 40 10 2 0",      # hold 10,2 250
            # swipe 1,1 -> 20,10 over 300 ms: segments = floor(300/30) = 10
            "step 30 3 2 1", "step 30 5 3 1", "step 30 7 4 1", "step 30 9 5 1",
            "step 30 12 6 1", "step 30 14 7 1", "step 30 16 8 1", "step 30 18 9 1",
            "step 30 20 10 1", "step 30 20 10 1", "step 40 20 10 0",
            # tap 5,5 count 3 interval 40
            "step 100 5 5 1", "step 40 5 5 0", "step 40 5 5 0",
            "step 100 5 5 1", "step 40 5 5 0", "step 40 5 5 0",
            "step 100 5 5 1", "step 40 5 5 0",
            "step 150 5 5 0", "frame",                # settle + shot b
            "step 150 5 5 0", "frame",                # settle + final output
            "quit",
        ]
        self.assertEqual(self.commands(), expected)
        self.assertEqual(self.commands(), plan_commands(actions, settle_ms=150))

        shot_a = os.path.join(self.tmp, "out", "preview-a.png")
        shot_b = os.path.join(self.tmp, "out", "preview-b.png")
        self.assertEqual(written, [shot_a, shot_b, self.out])
        self.assertEqual(self.field("ARGS "), "%d %d" % (WIDTH, HEIGHT))

        # Virtual clock: a = 390 ms @ (3,4); b = 1670 ms @ (5,5); final = 1820 ms @ (5,5).
        self.assertEqual(decode_png(shot_a), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 390, 3, 4, 0)))
        self.assertEqual(decode_png(shot_b), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 1670, 5, 5, 0)))
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 1820, 5, 5, 0)))
        # Raw frame bytes are binary (the payload contains newline bytes), so the
        # reader must take them by exact length rather than by lines.
        self.assertIn(b"\n", expected_rgb(WIDTH, HEIGHT, 390, 3, 4, 0))
        self.assertNotEqual(decode_png(shot_a)[2], decode_png(shot_b)[2])

        # The app ran in its own temporary directory, never the caller's.
        cwd = self.field("CWD ")
        self.assertTrue(os.path.basename(cwd).startswith("vscreen-"))
        self.assertNotEqual(os.path.abspath(cwd), os.path.abspath(self.tmp))
        self.assertFalse(os.path.exists(cwd))
        self.assert_dead_and_clean()

    def test_empty_actions_use_default_settle_and_initial_frame(self):
        self.configure()
        written = vscreen.run(self.app, WIDTH, HEIGHT, [], self.out)
        self.assertEqual(self.commands(), ["step 50 0 0 0", "step 150 0 0 0", "frame", "quit"])
        self.assertEqual(written, [self.out])
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 200, 0, 0, 0)))
        self.assert_dead_and_clean()

    def test_zero_settle_still_steps_initial_frame_and_release(self):
        self.configure()
        written = vscreen.run(self.app, WIDTH, HEIGHT, ["wait 0", "tap 0,15"], self.out, settle_ms=0)
        self.assertEqual(self.commands(), [
            "step 50 0 0 0",
            "step 100 0 15 1", "step 40 0 15 0",
            "frame", "quit",
        ])
        self.assertEqual(written, [self.out])
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 190, 0, 15, 0)))
        self.assert_dead_and_clean()

    def test_swipe_interpolation_rounding_and_wait_position(self):
        self.configure()
        actions = ["hold 23,15 100", "wait 25", "swipe 23,15 0,0 100", "wait 70"]
        vscreen.run(self.app, WIDTH, HEIGHT, actions, self.out, settle_ms=10)
        self.assertEqual(self.commands(), [
            "step 50 0 0 0",
            "step 100 23 15 1", "step 40 23 15 0",        # hold at the bottom-right corner
            "step 25 23 15 0",                            # wait keeps the last position
            # swipe 100 ms -> 3 segments at 33/67/100 ms; moves at the midpoint (12, 8)
            # (i/(segments-1) = 1/2, like capture.ps1) and then at the endpoint
            "step 33 12 8 1", "step 34 0 0 1", "step 33 0 0 1", "step 40 0 0 0",
            "step 70 0 0 0",                              # wait after swipe
            "step 10 0 0 0", "frame", "quit",
        ])
        # 50 + 100 + 40 + 25 + 100 + 40 + 70 + 10 = 435 ms
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 435, 0, 0, 0)))
        self.assert_dead_and_clean()

    def test_frame_payload_with_marker_like_bytes_is_read_by_length(self):
        self.configure(mode="marker")
        vscreen.run(self.app, WIDTH, HEIGHT, ["wait 0"], self.out, settle_ms=0)
        self.assertEqual(self.commands(), ["step 50 0 0 0", "frame", "quit"])
        marker = b"\nVTS_OK\nVTS_RGB\n"
        data = marker + expected_rgb(WIDTH, HEIGHT, 50, 0, 0, 0)[len(marker):]
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, data))
        self.assert_dead_and_clean()

    def test_window_uses_same_session_after_macro(self):
        self.configure()
        frames = {}
        seen = []
        viewer = types.ModuleType("viewer")

        def show(width, height, step, frame):
            seen.append((width, height, callable(step), callable(frame)))
            frames["initial"] = frame()
            step(0, 7, 8, 1)
            frames["pressed"] = frame()
            step(40, 7, 8, 1)
            frames["moved"] = frame()
            step(0, 7, 8, 0)
            frames["released"] = frame()

        viewer.show = show
        with mock.patch.dict(sys.modules, {"viewer": viewer}):
            written = vscreen.run(
                self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0, window=True
            )
        self.assertEqual(seen, [(WIDTH, HEIGHT, True, True)])
        self.assertEqual(written, [self.out])
        self.assertEqual(self.commands(), [
            "step 50 0 0 0", "step 100 3 4 1", "step 40 3 4 0", "frame",   # macro (settle 0)
            "frame",                                                      # viewer: initial
            "step 0 7 8 1", "frame",
            "step 40 7 8 1", "frame",
            "step 0 7 8 0", "frame",
            "quit",
        ])
        # The macro ended at 190 ms @ (3,4); the viewer shares that session.
        self.assertEqual(frames["initial"], expected_rgb(WIDTH, HEIGHT, 190, 3, 4, 0))
        self.assertEqual(frames["pressed"], expected_rgb(WIDTH, HEIGHT, 190, 7, 8, 1))
        self.assertEqual(frames["moved"], expected_rgb(WIDTH, HEIGHT, 230, 7, 8, 1))
        self.assertEqual(frames["released"], expected_rgb(WIDTH, HEIGHT, 230, 7, 8, 0))
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, frames["initial"]))
        self.assert_dead_and_clean()

    def test_window_loads_sibling_viewer_file(self):
        self.configure()
        fake_tools = os.path.join(self.tmp, "faketools")
        os.makedirs(fake_tools)
        marker = os.path.join(self.tmp, "viewer-called.txt")
        with open(os.path.join(fake_tools, "viewer.py"), "w", encoding="utf-8") as handle:
            handle.write(textwrap.dedent(
                """
                import os


                def show(width, height, step, frame):
                    data = frame()
                    step(10, 1, 2, 0)
                    with open(os.environ["FAKE_VIEWER_MARKER"], "w", encoding="utf-8") as fh:
                        fh.write("%d %d %d %d" % (width, height, len(data), data[0]))
                """
            ))
        self.set_env(FAKE_VIEWER_MARKER=marker)
        with mock.patch.object(vscreen, "__file__", os.path.join(fake_tools, "vscreen.py")):
            with mock.patch.dict(sys.modules):
                sys.modules.pop("viewer", None)
                written = vscreen.run(
                    self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0, window=True
                )
        self.assertEqual(written, [self.out])
        self.assertEqual(self.commands(), [
            "step 50 0 0 0", "step 100 3 4 1", "step 40 3 4 0", "frame",
            "frame", "step 10 1 2 0", "quit",
        ])
        with open(marker, "r", encoding="utf-8") as handle:
            width, height, size, first_byte = map(int, handle.read().split())
        self.assertEqual((width, height), (WIDTH, HEIGHT))
        self.assertEqual(size, WIDTH * HEIGHT * 3)
        self.assertEqual(first_byte, (190 + 0) & 255)  # red of pixel (0,0) at the first viewer frame
        self.assert_dead_and_clean()

    def test_window_without_viewer_reports_error_and_cleans_up(self):
        self.configure()
        fake_tools = os.path.join(self.tmp, "empty-tools")
        os.makedirs(fake_tools)
        with mock.patch.object(vscreen, "__file__", os.path.join(fake_tools, "vscreen.py")):
            with mock.patch.dict(sys.modules):
                sys.modules.pop("viewer", None)
                with self.assertRaises(vscreen.VScreenError) as caught:
                    vscreen.run(
                        self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0, window=True
                    )
        self.assertIn("viewer.py", str(caught.exception))
        self.assertTrue(os.path.exists(self.out))  # the macro finished before the viewer was loaded
        self.assert_dead_and_clean()

    def test_window_viewer_exception_kills_app(self):
        self.configure()
        viewer = types.ModuleType("viewer")

        def show(width, height, step, frame):
            raise RuntimeError("viewer exploded")

        viewer.show = show
        with mock.patch.dict(sys.modules, {"viewer": viewer}):
            with self.assertRaises(RuntimeError) as caught:
                vscreen.run(
                    self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0, window=True
                )
        self.assertIn("viewer exploded", str(caught.exception))
        self.assertTrue(os.path.exists(self.out))
        self.assert_dead_and_clean()


# --------------------------------------------------------------------------
# Failure handling: protocol errors, crashes, hangs, cleanup
# --------------------------------------------------------------------------
class FailureHandlingTests(FakeAppCase):
    def test_vts_error_is_reported_and_cleaned_up(self):
        self.configure(mode="error")
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0)
        message = str(caught.exception)
        self.assertIn("VTS_ERROR", message)
        self.assertIn("frame", message)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_frame_reply_without_rgb_payload_is_an_error(self):
        self.configure(mode="noframe")
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0)
        message = str(caught.exception)
        self.assertIn("VTS_OK", message)
        self.assertIn("without sending a VTS_RGB frame", message)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_truncated_frame_payload_is_an_error(self):
        self.configure(mode="short")
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(self.app, WIDTH, HEIGHT, [], self.out)
        message = str(caught.exception)
        self.assertIn("short frame read", message)
        self.assertIn("expected %d bytes" % (WIDTH * HEIGHT * 3), message)
        self.assertIn("got %d bytes" % (WIDTH * HEIGHT * 3 - 1), message)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_app_exits_before_replying(self):
        self.configure(mode="crash", FAKE_VTS_CRASH_AFTER="2")
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0)
        message = str(caught.exception)
        self.assertIn("exited before replying VTS_OK", message)
        self.assertIn("step 100 3 4 1", message)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_nonzero_exit_after_quit_is_an_error(self):
        self.configure(exit_code=3)
        with self.assertRaises(vscreen.VScreenError) as caught:
            vscreen.run(self.app, WIDTH, HEIGHT, [], self.out)
        self.assertIn("code 3", str(caught.exception))
        self.assertTrue(os.path.exists(self.out))  # the output was captured before quit
        self.assert_dead_and_clean()

    def test_silent_app_times_out_and_is_killed(self):
        self.configure(mode="hang")
        started = time.monotonic()
        with mock.patch.object(vscreen, "COMMAND_TIMEOUT", 0.5):
            with self.assertRaises(vscreen.VScreenError) as caught:
                vscreen.run(self.app, WIDTH, HEIGHT, ["tap 3,4"], self.out, settle_ms=0)
        elapsed = time.monotonic() - started
        self.assertIn("timed out", str(caught.exception))
        self.assertIn("frame", str(caught.exception))
        self.assertLess(elapsed, 8)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_half_sent_frame_times_out_and_is_killed(self):
        self.configure(mode="partial_hang")
        started = time.monotonic()
        with mock.patch.object(vscreen, "COMMAND_TIMEOUT", 0.5):
            with self.assertRaises(vscreen.VScreenError) as caught:
                vscreen.run(self.app, WIDTH, HEIGHT, [], self.out)
        elapsed = time.monotonic() - started
        self.assertIn("timed out", str(caught.exception))
        self.assertLess(elapsed, 8)
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_app_that_ignores_quit_is_killed(self):
        self.configure(mode="ignore_quit")
        with mock.patch.object(vscreen, "QUIT_TIMEOUT", 0.5):
            with self.assertRaises(vscreen.VScreenError) as caught:
                vscreen.run(self.app, WIDTH, HEIGHT, [], self.out)
        self.assertIn("after quit", str(caught.exception))
        self.assertTrue(os.path.exists(self.out))
        self.assert_dead_and_clean()


# --------------------------------------------------------------------------
# Command line
# --------------------------------------------------------------------------
class CliTests(FakeAppCase):
    def run_cli(self, *args):
        command = [sys.executable, os.path.join(TOOLS, "vscreen.py")] + list(args)
        return subprocess.run(command, capture_output=True, text=True, timeout=120)

    def test_cli_runs_macro_and_prints_written_paths(self):
        self.configure()
        result = self.run_cli(
            "--app", self.app, "--width", str(WIDTH), "--height", str(HEIGHT),
            "--action", "tap 3,4", "--action", "shot mid",
            "--output", self.out, "--settle-ms", "0",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        shot = os.path.join(self.tmp, "out", "preview-mid.png")
        self.assertEqual(result.stdout.splitlines(), [shot, self.out])
        self.assertEqual(self.commands(), [
            "step 50 0 0 0", "step 100 3 4 1", "step 40 3 4 0", "frame", "frame", "quit",
        ])
        self.assertEqual(decode_png(shot), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 190, 3, 4, 0)))
        self.assertEqual(decode_png(self.out), (WIDTH, HEIGHT, expected_rgb(WIDTH, HEIGHT, 190, 3, 4, 0)))
        self.assert_dead_and_clean()

    def test_cli_defaults(self):
        self.configure()
        result = self.run_cli("--app", self.app, "--output", self.out)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.splitlines(), [self.out])
        self.assertEqual(self.field("ARGS "), "800 480")
        self.assertEqual(self.commands(), ["step 50 0 0 0", "step 150 0 0 0", "frame", "quit"])
        self.assertEqual(decode_png(self.out), (800, 480, expected_rgb(800, 480, 200, 0, 0, 0)))
        self.assert_dead_and_clean()

    def test_cli_requires_app(self):
        result = self.run_cli("--output", self.out)
        self.assertEqual(result.returncode, 2)
        self.assertIn("--app", result.stderr)

    def test_cli_invalid_action_is_a_clean_error(self):
        self.configure()
        result = self.run_cli(
            "--app", self.app, "--width", str(WIDTH), "--height", str(HEIGHT),
            "--action", "tap 999,1", "--output", self.out,
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("vscreen: error:", result.stderr)
        self.assertIn("inside %dx%d" % (WIDTH, HEIGHT), result.stderr)
        self.assertNotIn("Traceback", result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertFalse(os.path.exists(self.out))
        self.assertFalse(os.path.exists(self.log))  # the app was never started

    def test_cli_protocol_failure_exits_nonzero(self):
        self.configure(mode="error")
        result = self.run_cli(
            "--app", self.app, "--width", str(WIDTH), "--height", str(HEIGHT),
            "--action", "tap 3,4", "--output", self.out, "--settle-ms", "0",
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("VTS_ERROR", result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertFalse(os.path.exists(self.out))
        self.assert_dead_and_clean()

    def test_cli_help(self):
        result = self.run_cli("--help")
        self.assertEqual(result.returncode, 0)
        for flag in ("--app", "--width", "--height", "--action", "--output", "--settle-ms", "--window"):
            self.assertIn(flag, result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
