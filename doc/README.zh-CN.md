# avatarc 简体中文说明

[English](../README.md) | **简体中文**

`avatarc` 是一个使用 **C++20** 编写的前置编译（AOT）与模型格式转换工具，用于把 **YesSteveModel（YSM）** 和基岩版（Bedrock）资源转换为 **Figura** Avatar，也支持把 Figura Avatar 及多种第三方模型格式反向转回 YSM 或基岩几何。

生成的 Avatar 目录可以直接放进 `.minecraft/figura/avatars/` 供 Figura Wardrobe 识别：

- `avatar.json`：Wardrobe 要求的元数据对象；
- `main.lua`：原生 Lua 5.2 / LuaJ 脚本，直接调用 `player` 与 Figura 的 `animations` / 模型 API；
- `<model>.bbmodel`：Blockbench V4 模型，包含骨骼层级、内嵌 PNG 贴图与关键帧动画。

**生成的模型中不包含 Molang 解释器、AST 遍历器或查询脚本虚拟机。** Molang 在 C++ 编译期被翻译成 Lua 表达式或语句块，动画控制器在编译期展开为独立的 Lua 状态机。

## 主要功能

- **YSM → Figura（`compile`）**：几何、内嵌 PNG 贴图、关键帧动画、AOT 控制器、第一人称手臂位置/缩放/挥动适配、可选轮盘（Action Wheel）、用于无损回环的 `ysm_preserve.json` 保留清单，以及 **YesFigura 风格的元信息继承**（把模型名称、去 `§` 色码的描述、`authors` 作者列表、所有者 `owner`、版本、主题色、卡片背景与链接/许可证写进 `avatar.json`，并把作者头像/模型图标复制或转码为 Wardrobe 卡片图标 `avatar.png`；可用 `--no-metadata-inherit` 关闭，详见 [cli.md](cli.md)）。
- **独立 Molang 编译器（`molang`）**：支持 `expr`、`program`、`chunk` 三种模式，具有确定性数值、`Struct` 嵌套表与稠密数组下标语义；支持 `--strict-molang`、`--strict-queries`。
- **双向与多格式转换**：`figura2ysm` / `f2y`、`to-bedrock`（支持 1.12.0、1.16.0、旧版 1.11.0 与 1.8.0 `poly_mesh`）、通用模型转换 `model`（Java 实体 / 基岩 / Figura → YSM / Figura / 基岩）、`cpm2ysm` / `cpm2fig`、`mpm2ysm` / `mpm2fig`、`nbs2ysm` / `nbs2fig` 以及离线预览 `render-preview`。
- **安全加固**：有界 ZIP 解压与流式写出、默认拒绝越界路径与符号链接逃逸、原子文件写入、WebP/AVIF 贴图仅在建模编译期通过 FFmpeg 转 PNG（20 秒硬超时 + 64 MiB 输出上限，独立读取线程防管道阻塞）。

## 目录与命名约定

- `src/`、`include/ysm2figura/`：编译器核心库 `avatarc_lib` 与 CLI（`src/main.cpp`）。
- `tests/`：C++ CTest 测试；`tools/`：真实 LuaJ 语义/控制器运行时验证脚本与 Windows FFmpeg 安全测试。
- 对外名称统一为 `avatarc`（CMake 目标、可执行文件、CLI 帮助）。内部命名空间 `ysm2f`、头文件目录 `include/ysm2figura` 及序列化键（`ysm2figura_meta`、`ysm2figura.ir.json`）为兼容既有产物而保留。

## 构建与测试

依赖：CMake ≥ 3.20、支持 C++20 的编译器。`third_party/` 包含 `json.hpp` 与 `miniz`；CLI11 目录通过 `git clone https://github.com/CLIUtils/CLI11.git third_party/CLI11` 获取。

```powershell
cmake -S . -B build
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Windows / MinGW 指定编译器示例：

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER="D:/gc/bin/g++.exe"
cmake --build build --parallel 4
```

FFmpeg 只在源贴图为 WebP/AVIF 时需要，可通过 `--ffmpeg <path>` 指定。完整构建与运行时验证流程见 [testing.md](testing.md)。

## 快速上手

```powershell
# 1. 整个解压后的 YSM 模型目录 -> Figura Avatar 目录
./build/avatarc compile -i /path/to/ysm_model -o /path/to/figura/avatars/my_model --model-name main

# 常用第一人称手臂微调参数
#   --first-person-arm-lift 9 --first-person-arm-scale 1.3 --no-first-person-arm-anim

# 2. Molang -> Lua（模式：expr | program | chunk）
./build/avatarc molang -c 'q.is_sneaking ? math.sin(q.anim_time * 90) : 0' -m expr

# 3. 动画控制器 JSON -> Lua 状态机
./build/avatarc controller -i controllers.json -o controllers.lua --model-name main

# 4. 基岩几何与动画 -> .bbmodel
./build/avatarc geometry -i geometry.json -t skin.png --animations animations.json -o main.bbmodel

# 5. Figura -> YSM（恢复原始骨骼名/标签/分组/元数据）
./build/avatarc figura2ysm -i /path/to/avatar -o /path/to/ysm_out --preserve-all
```

所有子命令与参数说明见 **[cli.md](cli.md)**（当前文档主体为英文，命令与参数名与 `--help` 一致）。

## 文档导航

- [cli.md](cli.md)：完整 CLI 命令、参数与转换流程
- [architecture.md](architecture.md)：Molang AOT、查询兼容层、控制器编译、Scene IR 与代码结构
- [formats.md](formats.md)：`.bbmodel` 结构、多模型皮肤包与原生 Persona 打包、`poly_mesh` 导出
- [testing.md](testing.md)：CTest、LuaJ 运行时语义与控制器长时测试、FFmpeg 安全测试与 `CheckLua`
- [licensing.md](licensing.md)：许可证边界与第三方声明
- [audit-history.md](audit-history.md)：历次审查与修复记录归档（非规范说明，仅作历史参考）

## 给 AI Agent 的入口

请先阅读仓库根目录的 **[../AGENTS.md](../AGENTS.md)**。若要把 YSM 转换产物中的模拟层 Lua helper 改写为真正原生风格的 Figura Lua 脚本，请遵循技能文件 **[../skills/native-figura-lua/SKILL.md](../skills/native-figura-lua/SKILL.md)**。

## 许可证

- **avatarc 本体采用 AGPL-3.0-only 许可证**（全文见 [../LICENSE](../LICENSE)），源代码文件带有 `SPDX-License-Identifier: AGPL-3.0-only` 头注释。第三方依赖保留各自许可证，详见 [../THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)。
- **独立生成的 Lua 文件默认不附加 AGPL 或版权许可声明。** 编译器本体的 AGPL 许可证适用于编译器源代码本身，不自动附加到独立生成的 Lua 产物上；模型清单里的 `metadata.license` 属于模型作者的素材许可证，与生成器许可证相互独立。详见 [licensing.md](licensing.md)。
