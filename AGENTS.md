# AGENTS.md — Entry Point for AI Coding Agents

This repository builds **avatarc**, a C++20 AOT compiler converting YSM / Bedrock / other model formats to and from Figura avatars. Read this file before modifying code or generated Lua.

## 1. Non-negotiable project rules

- **Naming and compatibility**
  - Public product, CMake project, binary, and CLI name: `avatarc`.
  - Keep internal C++ namespace `ysm2f`, include directory `include/ysm2figura`, and serialized compatibility keys (`ysm2figura_meta`, `ysm2figura.ir.json`, `ysm2figura-ir-v1`) unchanged.
  - Keep `project(... LANGUAGES CXX)` in CMake; miniz `.c` files are compiled as C++ via `LANGUAGE CXX`. Add new source files explicitly to `CMakeLists.txt` (never use `file(GLOB ...)`).
- **License rules (AGPL-3.0-only source, clean standalone Lua)**
  - avatarc's own source files must keep their `SPDX-License-Identifier: AGPL-3.0-only` header (`LICENSE` is the full AGPL-3.0 text). Never overwrite third-party license headers.
  - **Standalone generated `.lua` files must NOT get an AGPL or copyright license banner by default.** Do not add `-- SPDX-...` or GNU license blocks into emitted Lua strings. Update C++ comments at emission sites and policy docs instead (see `doc/licensing.md`). Keep emitted Lua comments functional and concise.
  - Never conflate a model manifest's `metadata.license` (asset author license) with avatarc's generator license.
- **General implementation discipline**
  - Implement general-purpose rules — never hardcode bone names, animation names, or behaviors specific to one test model.
  - Read files as UTF-8 and preserve intended encoding; never use PowerShell `Get-Content` default ANSI decoding to round-trip Chinese text.
  - Prefer `apply_patch`/`edit` or standalone Python patch scripts written to a file with exact single-occurrence assertions (`count(old) == 1`). Avoid inline `python -c "..."` containing nested quotes in PowerShell double-quoted strings.
  - When slicing or replacing C++ string blocks, verify no `return` statement, exit-code check, or handle cleanup tail was accidentally cut off; run the compiler and tests immediately.

## 2. Build, test, and environment constraints (Windows dev machine)

- Prefer working on **D:** (`D:\ysm2figura`). C: drive is read-only by convention — do not modify global git config (`git config --global`) and do not write scratch files to system temp if a task-specific folder is needed; put temporary artifacts under `D:\ysm2figura\build\_tmp_*` and **delete them when finished**.
- Keep an eye on free disk space on D:; avoid duplicating large `.bbmodel`/texture archives unnecessarily.
- Serial build and CTest before committing:

  ```powershell
  cmake --build D:\ysm2figura\build --parallel 1
  ctest --test-dir D:\ysm2figura\build --output-on-failure
  ```

- Runtime verification suites (require Java 21 and Figura's LuaJ jars; auto-discover jars from `D:\.minecraft\versions\*\.fabric\processedMods\*luaj*.jar` or pass `--luaj-dir`):

  ```powershell
  python -X utf8 tools/check_numeric_semantics.py --avatarc build/avatarc.exe
  python -X utf8 tools/check_controller_runtime.py --avatarc build/avatarc.exe
  python -X utf8 tools/check_ffmpeg_safety.py --avatarc build/avatarc.exe   # Windows only
  ```

- When validating exported Lua for a full model (or after editing generated `main.lua`), run **syntax check with Figura's LuaJ (`CheckLua`)** — never assume a string-generated script compiles. Balance every Lua block (`function`/`if`/`for`/`do` ... `end`) and run a runtime smoke test with mocks when changing control flow.

## 3. Code layout quick map

- `src/molang.cpp` — Molang lexer/parser/AST/LuaGenerator (AOT, no runtime VM).
- `src/query.cpp` — unified `query.*` builtin registry and `QueryRegistry` mappings.
- `src/controller.cpp` — Bedrock/YSM animation controller → Lua state-machine compiler.
- `src/geometry.cpp` — Bedrock geometry/animation → `.bbmodel`, texture embedding and FFmpeg transcode sandbox (Windows worker-thread pipe reader; POSIX `posix_spawnp` + `poll`).
- `src/project.cpp` + `src/project_*.cpp` + `src/project_internal.hpp` — full YSM → Figura project pipeline, first-person arms, compatibility helper Lua template, action wheel, preserve metadata.
- `src/scene_ir.cpp` + `include/ysm2figura/scene_ir.hpp` — typed Scene IR (`scene_ir::Scene`), shared IR backends, standalone Scene IR export.
- `src/figura_to_ysm*.cpp`, `src/to_bedrock.cpp` — reverse conversions (do not route them through the YSM→Figura specialized path).
- `src/skinpack.cpp`, `src/cpm_to_models.cpp`, `src/mpm_convert.cpp`, `src/nbs_convert.cpp`, `src/model_convert.cpp` — multi-format converters.

## 4. Skills for agents

| Task | Skill to read and follow |
| --- | --- |
| Turn a YSM-converted avatar's Lua helpers/state machine into idiomatic **native Figura** Lua (instead of YSM-emulation runtime), and test the result | [`skills/native-figura-lua/SKILL.md`](skills/native-figura-lua/SKILL.md) |

When a user asks to modify a generated model's Lua helpers so it behaves like a native Figura avatar, **load that skill first**, verify Figura API names against real Figura docs/source when available (local reference checkout: `D:\figura\Figura`), and always run the syntax + behavioral checks required by the skill.

## 5. Git and remote safety

- Never force-push, rewrite history, delete branches, or run `git reset --hard` unless the user explicitly asks for it in the current task.
- Do not commit `build/`, `test_work/`, `__pycache__`, `*.pyc`, executables, or temporary test outputs. Check `git status --short` before staging and stage files explicitly.
- For authenticated pushes to this repository without persisting tokens in config or remote URLs, use a single-command HTTP header:

  ```powershell
  $tok = gh auth token
  $basic = [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes("x-access-token:$tok"))
  git -c http.https://github.com.extraheader="Authorization: Basic $basic" push origin main
  ```

- Keep commit messages concise and in English (`fix: ...`, `feat: ...`, `docs: ...`, `chore: ...`).
