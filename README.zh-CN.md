# VirtualTouchScreen

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

**让 AI 看见屏幕、动手点按，哪怕开发板还没到。**

[English](README.md) | [简体中文](README.zh-CN.md)

你的界面本来就知道**往哪个矩形写像素**，也知道**从哪里读触摸坐标**。把这两个操作接到虚拟屏，同一份绘图代码就能在电脑上跑，也能在没有显示器的 CI 环境里测。

![纯 C 绘制的示波器实帧：一次点按改变波形和游标](docs/scope.gif)

**这台示波器没用任何 GUI 框架。** [示例程序](examples/scope.c)用 C 画出每个像素，命令行负责点按和截图。换成你自己的绘图程序，测试命令照用。

<details>
<summary>编译后复现上面的示波器（Windows 可执行文件加 .exe）</summary>

```sh
python tools/vscreen.py --app build/vts_scope --width 960 --height 360 --action 'shot before' --action 'tap 680,140' --output build/scope.png
```

</details>

[快速开始](#快速开始) · [C 接口](include/vts.h) · [最小示例](examples/demo.c)

- **不需要 LVGL，也不需要开发板。** 核心不关心控件和硬件，可用于 LVGL 应用、裸机 UI 仿真或普通 C/C++ 绘图代码，作为无窗口的桌面进程运行。
- **为自动化回归而建。** 确定性的 `tap`、`hold`、`swipe`、`wait`、`shot` 宏使用逻辑像素坐标和虚拟时钟，保存具名的中间截图和最终 PNG；默认路径不需要显示器或 Tk。
- **独立库 + 命令行。** 可链接 C11 静态库 `VTS::portable`，或构建脚本化主机 `vts_run`；`tools/vscreen.py` 只需 Python 3.9+ 标准库，就能驱动任意兼容的可执行文件并输出 PNG。
- **可选实时窗口。** 加 `--window` 会在同一会话上打开 1:1 的 Tkinter 窗口，把鼠标按下、拖动、抬起注入为触摸；只有这个选项需要 Tk。

## 约定只有两条：矩形像素和触摸坐标

可移植核心是单线程的，原点在左上角，每边接受 1–4096 像素的屏幕。在 `tick` 中，用 `vts_touch()` 读取最新触摸，用 `vts_write()` 提交任意矩形。`vts_run()` 拥有屏幕、解析 `WIDTH HEIGHT`，并通过极小的 stdin 协议（`step`、`frame`、`quit`）驱动 `start` / `tick`。一个最小完整程序：

```c
#include "vts.h"

static bool start(Vts *s, int width, int height, void *ctx)
{
    (void)s; (void)width; (void)height; (void)ctx;
    return true; /* 返回 false 表示启动失败 */
}

static bool tick(Vts *s, void *ctx)
{
    (void)ctx;
    VtsTouch t = vts_touch(s);                  /* 当前触摸：x、y、pressed */
    uint8_t pixel[3] = { t.pressed ? 255 : 0, 0, 0 };
    return vts_write(s, t.x, t.y, 1, 1, VTS_RGB888, pixel, sizeof pixel, sizeof pixel);
}

int main(int argc, char **argv)
{
    return vts_run(argc, argv, start, tick, NULL); /* 可执行文件 WIDTH HEIGHT */
}
```

链接 `VTS::portable`，或直接编译 `src/vts.c` 并把 `include/` 加入头文件路径。[examples/demo.c](examples/demo.c) 按行绘制完整背景，并在每次新的按下时切换亮度。应用日志请写 stderr：stdout 专用于协议应答和原始帧字节。

## 快速开始

要求：CMake ≥ 3.20、支持 C11 的 C 编译器，以及供命令行工具使用的 Python 3.9+（仅标准库）。

```sh
cmake -S . -B build
cmake --build build
python tools/vscreen.py --app build/vts_demo --width 480 --height 272 --action 'shot before' --action 'tap 240,136' --output build/demo.png
```

- 前两条命令构建可移植静态库和无窗口示例 `vts_demo`。
- 命令行工具启动示例，按虚拟时间执行 `shot before` 和 `tap 240,136`，依次写出 `build/demo-before.png` 和 `build/demo.png`；每个写出的 PNG 路径都会打印到 stdout。
- 请使用系统里可用的 Python 3.9+ 启动方式（`python`、`python3`，Windows 上常见 `py -3`）。Windows 下把 `--app` 换成 `build\vts_demo.exe`；使用多配置生成器时，示例可能位于 `build/<配置>/`。`cmd.exe` 中请把动作串两侧的单引号改为双引号。
- 可用 `ctest --test-dir build --output-on-failure` 与 `python tests/smoke.py build/vts_demo` 验证构建（后者接收示例可执行文件路径；Windows 下为 `build\vts_demo.exe`）。

## 平台说明

- 可移植路径面向 C11 平台（Windows、Linux、macOS 等）。Python 命令行工具跨平台，只需 Python 3.9+ 标准库；`--window` 额外需要 Tkinter（例如 Debian/Ubuntu 的 `python3-tk`），缺少 Tk 时会报错退出；无窗口路径既不需要 Tk，也不需要显示环境。
- 核心屏幕每边 1..4096 像素；命令行工具的 `--width` / `--height` 接受 16..4096（默认 800×480）。命令行工具在私有临时目录中运行应用，并把 stdout 留给协议，因此自定义应用不应依赖当前目录，且必须把日志写到 stderr。
- 本仓库中 Windows（MinGW-w64）和 Linux 的 Release 构建均通过 CTest `screen`。macOS 在 CI 矩阵中，但这里没有做本机实测，请在目标平台上运行上面的检查。

## 两套后端，互不替换

| | 可移植虚拟屏（默认） | Windows 原生后端（可选） |
| --- | --- | --- |
| 位置 | `include/`、`src/`、`examples/`、`tools/`、`tests/` | `windows/` |
| 形态 | C11 静态库 `vts_portable`（别名 `VTS::portable`）与 `vts_run` 脚本化主机；stdin/stdout 上的 `step` / `frame` / `quit` 与原始 RGB888 帧应答 | Win32 + Direct3D 11 窗口主机 `VirtualTouchScreenCLI.exe`、`vscreen.dll` C ABI SDK、共享内存/命名管道传输 |
| 平台 | Windows、Linux、macOS 等 C11 平台 | 仅 Windows x64（MinGW-w64） |
| 开启 | 始终构建 | `-DVTS_WINDOWS_HOST=ON`（默认 OFF） |
| 额外依赖 | C 标准库；命令行工具仅 Python 标准库；`--window` 另需 Tk | Win32、Direct3D 11、nlohmann/json |

两套实现不共享 API、线协议或产物：为 `vts_run` 写的应用不是 Windows 原生主机的客户端，`vscreen.dll` 也不是 `VTS::portable` 的封装。在 Windows 上二者可以在同一次 CMake 配置中一起构建，但不能互相替换或混用。

## 手册与许可

- [中文 API 手册](docs/reference.zh-CN.md)：完整中文参考，涵盖 API 与像素格式、线协议、全部命令行参数与动作语法、时序规则、交互窗口行为、测试说明，以及 Windows 原生后端的构建。
- [LICENSE](LICENSE)：本项目原创代码与文档采用 MIT License，Copyright (c) 2026 wimi996123。
- [第三方许可声明](THIRD_PARTY_NOTICES.md)：nlohmann/json 仅供 Windows 原生后端使用，可移植核心不依赖它。
