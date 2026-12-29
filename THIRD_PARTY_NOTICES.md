# 第三方组件与许可声明

本文件记录项目自研部分与第三方组件的许可范围，不替代各原始许可文本。

## VirtualTouchScreen 自研部分

- 范围：本仓库中除 `windows/third_party/nlohmann/` 之外的源码与文档，包括可移植核心 `include/`、`src/`、示例 `examples/`、工具 `tools/`、测试 `tests/`，以及 `windows/` 下的主机、SDK、传输层与着色器。
- 来源：VirtualTouchScreen 是本项目作者设计并借助 AI 编程工具开发的自研虚拟触摸屏项目，并非引入的第三方屏幕项目。
- 许可：自研部分采用 [MIT License](LICENSE)，Copyright (c) 2026 wimi996123。第三方组件仍遵循各自的许可。

## nlohmann/json 3.11.3

- 位置：`windows/third_party/nlohmann/json.hpp`（随附头文件内的版本宏为 3.11.3）；许可原文：`windows/third_party/nlohmann/LICENSE.MIT`。
- 用途：仅被 Windows 原生后端的主机代码（`windows/host/settings/config.cpp`、`windows/host/src/host_app.cpp`）用于 JSON 配置与状态处理。可移植核心 `VTS::portable` 不依赖它，默认构建不会编译或链接它。
- 许可：MIT License，Copyright (c) 2013-2022 Niels Lohmann，以随附的 [LICENSE.MIT](windows/third_party/nlohmann/LICENSE.MIT) 原文为准。
- [上游 v3.11.3 许可说明](https://github.com/nlohmann/json/blob/v3.11.3/docs/mkdocs/docs/home/license.md)。随附单头文件未修改，标注 Copyright 2013–2023 Niels Lohmann；原版 MIT 文本年份不同，均按原样保留。

### 单头文件中的其他来源

下列说明针对 `windows/third_party/nlohmann/json.hpp` 内部的对应片段，并非对整个虚拟屏重新授权。再分发源码时请保留头文件内的原始注释、署名和同目录中的许可文件；发布二进制时按实际包含的组件附相应声明与条款。

- Grisu2：Copyright (c) 2009 Florian Loitsch；UTF-8 Decoder：Copyright (c) 2008–2009 Björn Hoehrmann。均适用上述 MIT 条款。
- Hedley：Copyright 2016–2021 Evan Nemerson。上游说明为 [CC0-1.0](windows/third_party/nlohmann/CC0-1.0.txt)（[SPDX 文本来源](https://github.com/spdx/license-list-data/blob/v3.25.0/text/CC0-1.0.txt)）。
- [Google Abseil utility.h](https://github.com/abseil/abseil-cpp/blob/10cb35e459f5ecca5b2ff107635da0bfa41011b4/absl/utility/utility.h)：Copyright 2018 The Abseil Authors。单头文件第 3097–3201 行注明此来源，保留 [Apache-2.0 全文](windows/third_party/nlohmann/Apache-2.0.txt)（[上游副本](https://github.com/nlohmann/json/blob/v3.11.3/LICENSES/Apache-2.0.txt)）。
- `priority_tag`、`static_const`：上游头文件注释标明取自 range-v3，未注明具体提交。附 [range-v3 0.12.0 的许可汇编](windows/third_party/nlohmann/range-v3-LICENSE.txt)作为参考，含 Boost Software License 1.0（[来源](https://github.com/ericniebler/range-v3/blob/0.12.0/LICENSE.txt)），不表示引入了其中列出的所有库。
- `is_complete_type`：保留了上游关于 Xiang Fan 同意该库使用此实现的原始注释。

## 其他构建与运行依赖（不随本仓库分发）

CMake、C/C++ 编译器（Windows 原生后端需要 MinGW-w64）、Python 3.9+、Tkinter（仅 `--window` 交互窗口需要）、Windows 系统组件（Win32、Direct3D 11 等）均由使用者环境提供，不包含在本仓库中，适用各自许可。
