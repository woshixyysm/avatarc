# avatarc

**English** | [简体中文](doc/README.zh-CN.md)

`avatarc` is a C++20 ahead-of-time (AOT) compiler and model toolkit that converts **YesSteveModel (YSM)** and Bedrock-format assets into **Figura** avatars — and converts Figura avatars and several other model formats back into YSM or Bedrock geometry.

Generated avatars are standard Figura avatar directories containing `avatar.json`, `main.lua` (plain Lua 5.2 / LuaJ using Figura's native `player`, `animations`, and model APIs), and one or more Blockbench `.bbmodel` files. **No Molang interpreter, AST walker, or query VM is shipped inside the generated model:** Molang expressions and animation controllers are compiled ahead of time into Lua expressions and native Lua state machines.

## Highlights

- **YSM → Figura (`compile`)**: geometry, embedded PNG textures, keyframe animations, AOT-compiled animation controllers, first-person arm handling, optional action wheel, round-trip preservation metadata, and YesFigura-style metadata inheritance into `avatar.json` (name/description/authors/owner/version/color/background/links/license) plus an `avatar.png` Wardrobe card icon (opt out with `--no-metadata-inherit`).
- **AOT Molang compiler (`molang`)**: lexer, parser, semantic checks, and Lua code generation with deterministic numeric and Struct/Array semantics.
- **Bidirectional & multi-format tooling**: `figura2ysm` / `f2y`, `to-bedrock` (including 1.8.0 `poly_mesh`), universal `model` converter (Java entity / Bedrock / Figura), `cpm2ysm` / `cpm2fig`, `mpm2ysm` / `mpm2fig`, `nbs2ysm` / `nbs2fig`, and `render-preview`.
- **Hardened asset pipeline**: bounded ZIP extraction, fail-closed path/symlink containment, atomic output writes, and sandboxed WebP/AVIF-to-PNG FFmpeg transcoding at build time only (20 s timeout, 64 MiB output cap).

## Repository Layout

- `src/`, `include/ysm2figura/` — compiler library (`avatarc_lib`) and CLI (`src/main.cpp`).
- `tests/` — C++ unit and boundary test suite (`CTest`).
- `tools/` — real-LuaJ semantic and controller runtime verification scripts plus Windows FFmpeg safety test.
- `doc/` — extended documentation, Chinese README, architecture notes, and archived audit logs.
- `skills/` — reusable agent skills (including converting YSM-emulated Lua helpers into native Figura Lua).
- `AGENTS.md` — entry point for AI coding agents working in this repository.

Internal C++ namespace `ysm2f`, header directory `include/ysm2figura`, and serialization keys such as `ysm2figura_meta` are retained intentionally for compatibility; all user-facing binaries, commands, and CMake targets are named `avatarc`.

## Quick Build

Requirements: CMake ≥ 3.20 and a C++20 compiler. `third_party/` bundles nlohmann/json, miniz, and CLI11 headers (see `third_party/CLI11` setup in [doc/architecture.md](doc/architecture.md) if CLI11 is not populated).

```powershell
cmake -S . -B build
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

On Windows/MinGW with a specific compiler, add `-G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=<path-to-g++>` during configure. FFmpeg is **optional at compile time** and only needed when source textures are WebP/AVIF.

## Quick Start

```powershell
# YSM folder -> Figura avatar folder (drop straight into .minecraft/figura/avatars/)
./build/avatarc compile -i /path/to/ysm_model -o /path/to/figura/avatars/my_model --model-name main

# Molang -> Lua (expr | program | chunk)
./build/avatarc molang -c 'q.is_sneaking ? math.sin(q.anim_time * 90) : 0' -m expr

# Animation controllers JSON -> Lua state-machine module
./build/avatarc controller -i controllers.json -o controllers.lua --model-name main

# Bedrock geometry + animations -> .bbmodel
./build/avatarc geometry -i geometry.json -t skin.png --animations animations.json -o main.bbmodel

# Figura -> YSM (with round-trip preserve options)
./build/avatarc figura2ysm -i /path/to/avatar -o /path/to/ysm_out --preserve-all
```

Full command and flag reference: **[doc/cli.md](doc/cli.md)**.

## Documentation

- [doc/README.zh-CN.md](doc/README.zh-CN.md) — 简体中文说明
- [doc/cli.md](doc/cli.md) — all CLI subcommands, options, and conversion workflows
- [doc/architecture.md](doc/architecture.md) — Molang AOT, query layer, controllers, Scene IR, and project layout
- [doc/formats.md](doc/formats.md) — `.bbmodel`, skin-pack array, Persona, and `poly_mesh` export details
- [doc/testing.md](doc/testing.md) — CTest, real-LuaJ runtime suites, and `CheckLua` verification workflow
- [doc/licensing.md](doc/licensing.md) — license model and third-party notices
- [doc/audit-history.md](doc/audit-history.md) — archived audit and iteration history (non-normative)

## For AI Agents

Read **[AGENTS.md](AGENTS.md)** first for build/test conventions, safety rules, and skill routing. To turn a YSM-converted avatar's Lua helper/state-machine layer into idiomatic **native Figura** Lua, use the skill in **[skills/native-figura-lua/SKILL.md](skills/native-figura-lua/SKILL.md)**.

## License

- **avatarc itself is licensed under AGPL-3.0-only** (see [LICENSE](LICENSE)). Source files carry `SPDX-License-Identifier: AGPL-3.0-only` headers; third-party components retain their own licenses (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
- **Standalone Lua files generated by avatarc do not carry an AGPL or copyright notice by default.** The generator's AGPL-3.0 license applies to the compiler source code, not automatically to standalone generated output; model asset licenses (in model metadata such as `ysm.json` `metadata.license`) belong to the model author and are separate from the generator's license. Details in [doc/licensing.md](doc/licensing.md).
