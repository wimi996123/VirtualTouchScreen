# VirtualTouchScreen

[English README](../README.md) | [中文首页](../README.zh-CN.md) | 中文 API 手册

VirtualTouchScreen 是一套独立的虚拟触摸屏：一个不依赖任何 GUI 库的 C11 小库负责“写入 RGB 帧、读取触摸”，自带的脚本化主机与跨平台 Python 工具用确定性的动作宏驱动它并保存 PNG 截图。它**不需要 LVGL**，可嵌入任何 C/C++ 程序（LVGL 应用、裸机 UI 仿真或普通绘图代码），也可用于离屏渲染与触摸自动化测试。

本仓库同时包含两套**互不兼容**的实现，请先分清：

| | 可移植虚拟屏（默认构建） | Windows 原生后端（可选） |
| --- | --- | --- |
| 位置 | `include/vts.h`、`src/vts.c`、`examples/`、`tools/`、`tests/` | `windows/` |
| 形态 | C11 静态库 `vts_portable`（别名 `VTS::portable`），配套脚本化主机 `vts_run` | Win32 + Direct3D 11 窗口主机 `VirtualTouchScreenCLI.exe`、`vscreen.dll` C ABI SDK、共享内存/命名管道传输 |
| 驱动方式 | 进程内调用 `vts_*` API；主机模式下经 stdin/stdout 交换文本命令与二进制帧（`step` / `frame` / `quit`） | Win32 窗口实时显示；客户端经 `vscreen.dll`（`VScreen_WriteRect` / `VScreen_ReadTouch` / `VScreen_SetTouchCallback`）与主机通信 |
| 平台 | Windows / Linux / macOS 等 C11 平台 | 仅 Windows x64（MinGW-w64） |
| 依赖 | C 标准库；Python 工具仅标准库（`--window` 另需 Tk） | Win32、Direct3D 11、nlohmann/json（`windows/third_party/nlohmann`，MIT） |
| 开启方式 | 默认 | `-DVTS_WINDOWS_HOST=ON`，默认 OFF |

两条实现不共享 API、协议或产物：用 `vts_run` 写的程序不是 Windows 原生主机的客户端，`vscreen.dll` 也不是 `VTS::portable` 的封装，二者不能互相替换或混用。默认构建只包含可移植虚拟屏。

## 目录

| 路径 | 内容 |
| --- | --- |
| `include/vts.h`、`src/vts.c` | 可移植 C11 核心与 `vts_run` 脚本化主机 |
| `examples/demo.c` | 不依赖 GUI 库的示例：读取触摸并写入 RGB 帧 |
| `tools/vscreen.py` | 跨平台命令行：执行动作宏并保存 PNG（Python 3.9+，仅标准库） |
| `tools/viewer.py` | 可选 Tk 交互窗口（仅 `--window` 使用） |
| `tests/core.c` | C 边界测试（注册为 CTest 测试 `screen`） |
| `tests/smoke.py` | 跨进程冒烟测试 |
| `windows/` | Windows 原生 D3D11 主机、传输层、`vscreen.dll` SDK 与 nlohmann/json |
| `CMakeLists.txt` | 顶层构建；`VTS_WINDOWS_HOST` 默认 OFF |

## 快速开始（可移植部分）

要求：CMake ≥ 3.20 与支持 C11 的 C 编译器。

```sh
cmake -S . -B build
cmake --build build
```

生成示例程序 `build/vts_demo`（Windows 下为 `build\vts_demo.exe`；多配置生成器可能位于 `build/<配置>/`）。直接运行它会等待 stdin 上的 `step` / `frame` / `quit` 文本命令；日常使用推荐下面的 Python 工具。

### 动作宏与截图

```sh
python tools/vscreen.py --app build/vts_demo --width 480 --height 272 --action 'shot before' --action 'tap 240,136' --output build/demo.png
```

动作按逻辑像素顺序执行，时序由虚拟时钟推进（不按真实时间等待），最终输出 `build/demo.png`；上面的 `shot before` 会额外写出中间截图 `build/demo-before.png`。示例程序 `examples/demo.c` 在每次新按下时切换背景亮度并在触点处绘制标记。

在动作与最终截图完成后，可选地打开同一会话的 Tk 交互窗口，关闭窗口后正常退出：

```sh
python tools/vscreen.py --app build/vts_demo --width 480 --height 272 --action 'tap 240,136' --output build/demo.png --window
```

Windows 上把 `--app` 写成 `build\vts_demo.exe`；PowerShell 与 POSIX shell 可直接使用上面的单引号写法，在 `cmd.exe` 中请把动作参数两侧的单引号改为双引号。

#### 命令行参数

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `--app` | 必填 | 可执行文件路径本身（工具以 `app WIDTH HEIGHT` 直接启动，不经过 `python` 等解释器）；相对路径按调用者当前目录解析 |
| `--width`、`--height` | `800`、`480` | 逻辑像素，范围 16..4096 |
| `--action` | 空 | 动作串，可重复并按给出顺序执行 |
| `--output` | `preview.png` | 最终 PNG 路径，扩展名须为 `.png`（大小写不敏感），父目录自动创建 |
| `--settle-ms` | `150` | 每次截图前额外空闲推进的模拟毫秒数，范围 0..30000 |
| `--window` | 关 | 宏与最终 PNG 完成后加载同目录的 `viewer.py`，在同一会话中显示实时窗口 |

- 中间截图命名：`<输出目录>/<输出文件名去掉扩展名>-<shot 名>.png`。例如 `--output build/demo.png` 加 `shot before` 写出 `build/demo-before.png`；最终文件 `build/demo.png` 在所有动作之后写出。
- 成功时 stdout 每行打印一个写出的 PNG 路径：先按动作顺序列出中间 `shot`，最后是 `--output`。
- 退出码：`0` 成功；`1` 可预期的失败（参数或动作校验失败、找不到应用、收到 `VTS_ERROR`、等待应答超时、帧应答缺少 `VTS_RGB` 行或像素字节数不符、应用未正常退出、窗口加载或运行失败等），其中命令行校验与协议类失败在 stderr 输出一行 `vscreen: error: <原因>`；`2` 为 argparse 用法错误；Ctrl+C 为 `130`。
- 工具在私有临时工作目录中运行应用，失败时会终止应用并清理临时目录。应用的日志必须写 stderr（stdout 专用于协议应答与二进制帧），工具不转发应用日志（失败信息可能附带 stderr 末尾）。

#### 动作语法

动作串先去掉首尾空白，字段间用空白分隔；动词区分大小写，必须为小写。坐标写作 `x,y`（1..4 位十进制数字），需满足 `0 <= x < width`、`0 <= y < height`。

| 动作 | 说明 |
| --- | --- |
| `tap x,y [count [interval]]` | 在 `x,y` 按下并保持 100 ms 后释放，释放后再推进 40 ms。`count` 默认 1（1..100），`interval` 默认 0（0..30000 ms）；`count > 1` 且 `interval > 0` 时，相邻两次点按之间额外空闲 `interval` ms。`count` 与 `interval` 必须成对出现 |
| `hold x,y ms` | 按住 `x,y` 共 `ms`（100..30000）后释放，再推进 40 ms |
| `swipe x1,y1 x2,y2 ms` | 在起点按下，在 `ms`（100..30000）内沿直线移动到终点并释放，再推进 40 ms；两端点不能相同 |
| `wait ms` | 保持最后一次触点位置且未按下，空闲推进 `ms`（0..30000） |
| `shot name` | 在当前位置保存中间截图。`name` 必填，需匹配 `[a-z0-9][a-z0-9_-]{0,39}`，同名（不区分大小写）重复会报错 |

时序约定：

- 会话开始先空闲推进 50 ms，让应用渲染出初帧。
- 每次触摸释放后额外推进 40 ms，以便类 LVGL 的约 33 ms 输入采样能区分快速连点。
- 每次截图（中间 `shot` 与最终 `--output`）前，若 `--settle-ms` 大于 0，先空闲推进 `--settle-ms` ms 再取帧。因此“动作结束到最终图”之间还会多出这段时间。

#### 交互窗口（`--window`，可选）

`tools/vscreen.py` 自身只需要 Python 3.9+ 标准库；`--window` 才会加载同目录的 `tools/viewer.py`，后者需要 Tkinter（Windows/macOS 官方 Python 通常自带；Debian/Ubuntu 可安装 `python3-tk`）。缺少 Tk 时工具以错误退出并清理应用进程。

窗口按 1:1 显示同一会话的画面：鼠标左键按下、拖动、抬起分别注入触摸；定时器按真实经过的毫秒推进同一虚拟时钟并重绘。窗口失去焦点或关闭时若仍按住会先释放触摸；关闭窗口会正常结束会话并以 0 退出。

## 自己写一个应用

可移植核心的模型：**单线程**、原点在左上角、宽高范围 1..4096。应用在回调中读取当前触摸状态，用 `vts_write` 提交 RGB 像素；`vts_run` 负责创建与销毁屏幕并驱动 `tick`。

```cmake
# 方式一：作为子目录引入（此时不会额外构建 demo 与测试）
add_subdirectory(path/to/VirtualTouchScreen)
target_link_libraries(my_app PRIVATE VTS::portable)

# 方式二：直接编译 src/vts.c，并把 include/ 加入头文件搜索路径
```

```c
#include "vts.h"

static bool start(Vts *screen, int width, int height, void *context)
{
    (void)screen; (void)width; (void)height; (void)context;
    /* 初始化界面状态 */
    return true; /* 返回 false 表示启动失败 */
}

static bool tick(Vts *screen, void *context)
{
    (void)context;
    VtsTouch t = vts_touch(screen);
    uint8_t pixel[3] = { t.pressed ? 255 : 0, 0, 0 };
    return vts_write(screen, t.x, t.y, 1, 1, VTS_RGB888, pixel, sizeof pixel, sizeof pixel);
}

int main(int argc, char **argv)
{
    /* vts_run(argc, argv, start, tick, context)：应用可执行文件参数为 WIDTH HEIGHT */
    return vts_run(argc, argv, start, tick, NULL);
}
```

完整示例见 `examples/demo.c`（按行写入 RGB888、读取触摸，不链接任何 GUI 库）。

### API 速查（`include/vts.h`）

| 函数 / 类型 | 说明 |
| --- | --- |
| `Vts *vts_create(int width, int height)` | 创建屏幕；宽高须在 1..4096，失败返回 `NULL`。初始触摸为 `{0, 0, false}`，虚拟时钟为 0 |
| `void vts_destroy(Vts *screen)` | 销毁屏幕（接受 `NULL`）；之后不得再使用该句柄或其借用指针 |
| `bool vts_write(Vts *screen, int x, int y, int w, int h, VtsFormat format, const void *pixels, size_t size, size_t stride)` | 把 `w×h` 像素写入 `(x, y)` 处的矩形并立即拷贝。矩形须在屏内、`w/h > 0`、`pixels` 非空，否则返回 `false`；`stride` 与 `size` 均以字节计，须足以覆盖每一行（含行间填充）。调用后即可复用原缓冲 |
| `const uint8_t *vts_rgb(const Vts *screen)` | 借用的只读 RGB888 帧缓冲，紧密排列、自上而下，长度 `width*height*3`，在 `vts_destroy` 前有效；不要释放或修改 |
| `bool vts_input(Vts *screen, int x, int y, bool pressed)` | 设置当前触摸状态（只保留最新状态，不是队列）；坐标越界返回 `false` |
| `VtsTouch vts_touch(const Vts *screen)` | 返回 `{ int x, y; bool pressed; }` 当前触摸 |
| `uint32_t vts_now(const Vts *screen)` | 虚拟时钟，单位毫秒；仅在主机推进时间时增长 |
| `int vts_run(int argc, char **argv, VtsStart start, VtsTick tick, void *context)` | 脚本化主机入口：解析 `WIDTH HEIGHT`，创建并拥有屏幕，依次调用 `start`、`tick` 并处理 stdin 命令；应用日志请写 stderr |

`VtsFormat` 像素格式（下表字节顺序均指内存中的字节顺序）：

| 格式 | 字节/像素 | 说明 |
| --- | --- | --- |
| `VTS_RGB565_LE` | 2 | 16 位小端 5-6-5，低字节在前；按位扩展为 RGB888 |
| `VTS_RGB565_BE` | 2 | 16 位大端 5-6-5，高字节在前；按位扩展为 RGB888 |
| `VTS_RGB888` | 3 | `[R][G][B]`，直接拷贝 |
| `VTS_BGRA8888` | 4 | `[B][G][R][A]`，忽略 A，转换为 RGB |

回调约定：`start`、`tick` 返回 `false` 表示失败并结束主机（退出码 1）；`tick` 在 `t = 0`、每次输入变化时调用，并在推进时间时以不超过 5 ms 的增量反复调用（`vts_now` 同步递增）。屏幕归 `vts_run` 所有，回调中不要销毁它。

### 线协议（`vts_run` 脚本化主机）

可执行文件以 `WIDTH HEIGHT` 启动（宽高 1..4096，否则 stderr 提示并退出 2）。之后从 stdin 每次读取一行命令（不含换行最多 127 个字符）：

| 命令 | 行为 | 应答 |
| --- | --- | --- |
| `step ms x y down` | 先把触摸设为 `(x, y)`、`down`（0 或 1，坐标须在屏内，`ms` 范围 0..60000），立即调用一次 `tick`，再以不超过 5 ms 的步进推进虚拟时钟 `ms` 毫秒，每次步进调用 `tick` | `VTS_OK\n` |
| `frame` | 把当前 RGB888 帧直接输出到 stdout（见下方字节格式） | `VTS_RGB\n` + 原始帧 + `VTS_OK\n` |
| `quit` | 正常结束 | 无应答，退出码 0 |

- `frame` 的应答是 stdout 上精确的字节序列：先输出 ASCII 行 `VTS_RGB\n`，紧接着输出 `width*height*3` 字节 RGB888 原始帧（自上而下、行优先、紧密排列，帧数据本身无文件头），然后立即输出 `VTS_OK\n`；三段之间没有任何其他分隔符、空白或填充，也不再生成 `frame.rgb` 文件。原始帧中可能出现换行等任意字节，读取方须先读完 `VTS_RGB` 行，再按精确字节数读取帧，最后读取 `VTS_OK` 行，不能对帧数据按行解析。
- 每条 `step` 成功后 stdout 输出一行 `VTS_OK\n`；任一参数非法、触摸越界或回调返回 `false` 时输出 `VTS_ERROR\n`，主机随后以退出码 1 结束。stdin 结束（EOF）时正常退出 0。
- stdout 专用于协议应答（`VTS_OK` / `VTS_ERROR` / `VTS_RGB` 行及其后的原始帧字节）；应用自身的日志必须写 stderr，向 stdout 写日志会破坏协议流。`vscreen.py` 把应用 stderr 归入临时日志。
- `tools/vscreen.py` 在私有临时目录中启动应用，因此应用不应依赖当前目录。

## 测试

先完成上面的构建，再运行：

```sh
# C 边界测试（CTest 测试名 screen，运行 tests/core.c）
ctest --test-dir build --output-on-failure

# 跨进程冒烟测试：参数为已构建的示例可执行文件
python tests/smoke.py build/vts_demo
```

- `tests/core.c` 只依赖公开的 `vts.h` API，自行统计检查项（0 全部通过，1 有失败；不依赖 `assert`，Release/NDEBUG 下同样执行）。它在顶层构建且 `BUILD_TESTING` 为 ON（默认）时注册为 CTest 测试 `screen`，也可直接运行 `build/vts_test`（Windows：`build\vts_test.exe`）。
- `tests/smoke.py` 只接收一个位置参数：已构建的 `vts_demo` 路径（Windows 下为 `build\vts_demo.exe`，或使用多配置生成器时的实际路径）。它调用 `tools/vscreen.py` 在 240×160 下执行 `shot before` 与 `tap 120,80`，检查前后两张 PNG 的结构（签名、块 CRC、IHDR 尺寸、IDAT、IEND）且像素必须不同；不写入仓库，需要 Python 3.9+ 标准库，不需要 Tk 或显示环境。退出码 0 通过、1 测试失败、2 用法错误。
- `tests/test_actions.py` 是 `tools/vscreen.py` 的自包含测试：用脚本写的模拟应用替代真实 `vts_demo`，覆盖动作校验、协议失败与 PNG 输出等细节，可直接运行 `python tests/test_actions.py`（Python 3.9+，不依赖 Tk 或显示环境）；它不是 CTest 用例。

以上命令请在目标平台本机实际执行，本指南不代替平台实测结论。

## Windows 原生后端（`windows/`，可选）

`windows/` 是随仓库保存的另一套 Windows 专用原生实现，默认不参与构建：

- `windows/host`：Win32 窗口 + Direct3D 11 渲染主机（目标输出 `VirtualTouchScreenCLI.exe`），支持截图、缩放、帧率、触摸映射等命令行与交互命令。
- `windows/sdk`：`vscreen.dll`，只导出 `VScreen_WriteRect`、`VScreen_ReadTouch`、`VScreen_SetTouchCallback` 三个 C ABI 函数。
- `windows/transport`：Windows 共享内存与命名管道传输，含触摸事件队列。
- `windows/third_party/nlohmann`：nlohmann/json 3.11.3（MIT，许可原文 `windows/third_party/nlohmann/LICENSE.MIT`），仅供 Windows 主机代码使用。

启用方式（要求 Windows + MinGW-w64 x64，C11 与 C++17；不满足时 CMake 直接报错）：

```sh
cmake -S . -B build-win -DVTS_WINDOWS_HOST=ON
cmake --build build-win
```

运行时产物输出到 `build-win/bin/`（如 `VirtualTouchScreenCLI.exe`、`vscreen.dll`），库输出到 `build-win/lib/`，具体文件名以本机构建结果为准。主机启动参数与交互命令可运行 `VirtualTouchScreenCLI.exe --help` 查看。

再次强调：它**不是**可移植虚拟屏的移植层，不使用 `vts_portable`、`vts_run` 的 `step` / `frame` / `quit` stdin/stdout 协议（含 stdout 二进制帧应答），也不使用 `VTS::portable` 的 API 或 `VtsFormat`；用 `vts_run` 写的应用无法连接到 Windows 原生主机。二者可以在 Windows 的同一次 CMake 配置中一起构建，但产物彼此独立、互不兼容。

## 许可

本项目原创代码和文档采用 [MIT License](../LICENSE)，Copyright (c) 2026 wimi996123。

Windows 原生后端使用的 nlohmann/json 及其内嵌代码保留各自的许可，详见 [第三方许可声明](../THIRD_PARTY_NOTICES.md)。可移植核心不依赖该库。
