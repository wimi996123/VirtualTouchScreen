# VirtualTouchScreen

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

**Give your AI agent eyes and fingers for embedded UI testing.**

[English](README.md) | [简体中文](README.zh-CN.md)

Your UI already knows how to **write a rectangle of pixels** and **read a touch point**. Connect those two operations to a virtual screen and you can test the same drawing code on a laptop or a headless CI runner.

![A touch changes the trace and cursor on a scope drawn entirely in C](docs/scope.gif)

**No GUI framework drew this.** The [scope example](examples/scope.c) writes its own pixels. The CLI taps the screen and captures the result. Swap the scope for your own renderer and the test commands stay the same.

<details>
<summary>Replay the scope after building (on Windows, add .exe)</summary>

```sh
python tools/vscreen.py --app build/vts_scope --width 960 --height 360 --action 'shot before' --action 'tap 680,140' --output build/scope.png
```

</details>

[Quick start](#quick-start) · [C API](include/vts.h) · [Minimal example](examples/demo.c)

- **No LVGL, no board.** The core knows nothing about widgets or hardware. It can sit under an LVGL app, a bare-metal UI simulation or plain C/C++ drawing code, running as a headless desktop process.
- **Built for automated regression.** Deterministic `tap`, `hold`, `swipe`, `wait` and `shot` macros use logical pixel coordinates and a virtual clock, writing named in-between frames and a final PNG. The default path needs no display or Tk.
- **Standalone library and CLI.** Link the C11 static library `VTS::portable` or build the `vts_run` scripted host; `tools/vscreen.py` drives any compatible executable and writes PNGs using only the Python 3.9+ standard library.
- **Optional live window.** Adding `--window` opens a 1:1 Tkinter window on the same session, feeding mouse presses, drags and releases in as touch. Tk is required only for this option.

## The whole contract: rectangular pixels and a touch point

The portable core is single-threaded with a top-left origin and accepts screens from 1 to 4096 px per side. In `tick`, read the latest touch with `vts_touch()` and submit any rectangle with `vts_write()`. `vts_run()` owns the screen, parses `WIDTH HEIGHT`, and drives `start` / `tick` from a tiny stdin protocol (`step`, `frame`, `quit`). A complete minimal program:

```c
#include "vts.h"

static bool start(Vts *s, int width, int height, void *ctx)
{
    (void)s; (void)width; (void)height; (void)ctx;
    return true; /* false means startup failed */
}

static bool tick(Vts *s, void *ctx)
{
    (void)ctx;
    VtsTouch t = vts_touch(s);                  /* latest touch: x, y, pressed */
    uint8_t pixel[3] = { t.pressed ? 255 : 0, 0, 0 };
    return vts_write(s, t.x, t.y, 1, 1, VTS_RGB888, pixel, sizeof pixel, sizeof pixel);
}

int main(int argc, char **argv)
{
    return vts_run(argc, argv, start, tick, NULL); /* executable WIDTH HEIGHT */
}
```

Link `VTS::portable`, or compile `src/vts.c` with `include/` on your header path. [examples/demo.c](examples/demo.c) draws the whole background row by row and flips its brightness on every new press. Write application logs to stderr: stdout is reserved for protocol replies and raw frame bytes.

## Quick start

Requirements: CMake ≥ 3.20, a C11 compiler, and Python 3.9+ for the CLI (standard library only).

```sh
cmake -S . -B build
cmake --build build
python tools/vscreen.py --app build/vts_demo --width 480 --height 272 --action 'shot before' --action 'tap 240,136' --output build/demo.png
```

- The first two commands build the portable static library and the headless demo `vts_demo`.
- The CLI starts the demo, advances simulated time through `shot before` and `tap 240,136`, and writes `build/demo-before.png` followed by `build/demo.png`. Every written PNG path is printed on stdout.
- Use the Python 3.9+ launcher available on your system (`python`, `python3`, or `py -3` on Windows). On Windows pass `build\vts_demo.exe` as `--app`; with a multi-config generator the demo may be under `build/<config>/`. In `cmd.exe`, use double quotes around the action strings.
- Verify the build with `ctest --test-dir build --output-on-failure` and `python tests/smoke.py build/vts_demo` (the latter takes the demo path; on Windows `build\vts_demo.exe`).

## Platform notes

- The portable path targets C11 platforms (Windows, Linux, macOS and others). The Python CLI is cross-platform and needs Python 3.9+ with the standard library only. `--window` additionally needs Tkinter (for example `python3-tk` on Debian/Ubuntu) and exits with an error if Tk is missing; the headless path needs neither Tk nor a display.
- Core screens are 1..4096 px per side; the CLI's `--width` / `--height` accept 16..4096 (default 800×480). The CLI runs the app in a private temporary directory and gives stdout to the protocol, so custom apps should not depend on the current directory and must log to stderr.
- The Windows (MinGW-w64) and Linux Release builds in this repository pass CTest `screen`. macOS is in the CI matrix but has not been hand-verified here, so run the checks above on your target platform.

## Two backends, not interchangeable

| | Portable screen (default) | Native Windows backend (optional) |
| --- | --- | --- |
| Where | `include/`, `src/`, `examples/`, `tools/`, `tests/` | `windows/` |
| What | C11 static library `vts_portable` (alias `VTS::portable`) with the `vts_run` scripted host; stdin/stdout `step` / `frame` / `quit` and raw RGB888 frame replies | Win32 + Direct3D 11 window host `VirtualTouchScreenCLI.exe`, `vscreen.dll` C ABI SDK, shared-memory / named-pipe transport |
| Platforms | Windows, Linux, macOS and other C11 targets | Windows x64 only (MinGW-w64) |
| Enable | Always built | `-DVTS_WINDOWS_HOST=ON` (default OFF) |
| Extra dependencies | C standard library; Python standard library for the CLI; Tk only for `--window` | Win32, Direct3D 11, nlohmann/json |

They share no API, wire protocol or artifacts: an app written for `vts_run` is not a client of the Windows native host, and `vscreen.dll` is not a wrapper around `VTS::portable`. On Windows both can be built in one CMake configuration, but they cannot replace or mix with each other.

## Manual and license

- [中文 API 手册](docs/reference.zh-CN.md) — the complete Chinese reference: API and pixel formats, wire protocol, every CLI option and action, timing rules, viewer behavior, tests, and building the Windows native backend.
- [LICENSE](LICENSE) — original code and documentation are under the MIT License, Copyright (c) 2026 wimi996123.
- [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) — third-party notices. nlohmann/json is used only by the Windows native backend; the portable core does not depend on it.
