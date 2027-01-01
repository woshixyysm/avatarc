# Licensing Policy

## 1. avatarc source code: AGPL-3.0-only

avatarc (the C++ compiler library, CLI executable, and bundled project-authored tooling/tests) is free software licensed under the **GNU Affero General Public License v3.0 only (AGPL-3.0-only)**. The full license text is in the root [`LICENSE`](../LICENSE) file.

Project-authored C/C++ headers and sources, CMake scripts, and Python verification tools carry a machine-readable marker near the top of the file:

```cpp
// SPDX-License-Identifier: AGPL-3.0-only
```

(using `# SPDX-License-Identifier: AGPL-3.0-only` for Python and CMake files).

Third-party dependencies bundled or referenced by avatarc remain under their own licenses — CLI11 (BSD-3-Clause), nlohmann/json (MIT), and miniz (Unlicense). See [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md) for versions and full notices.

## 2. Standalone generated Lua output: no default AGPL notice

**Lua files emitted by avatarc (`main.lua`, controller modules, NBS Lua output, and shared-IR Lua output) are standalone generated code and do NOT carry an AGPL license header, copyright notice, or license comment by default.**

Practical rules for developers and agents modifying the code generators:

1. **Never append an AGPL banner** (or `-- SPDX-License-Identifier: AGPL-3.0-only`, copyright blocks, or copyleft notices) inside generated `.lua` strings or `lua <<` / `avatarLua +=` emission code.
2. Keep comments **inside the emitted Lua text functional** (explaining bone hierarchy, vanilla parent types, physics filter behavior, controller state transitions, etc.) so avatar authors can read and edit the script freely. Policy rationale belongs in C++ comments next to the emission site, not in the user's output file.
3. Do **not** confuse a model manifest's `metadata.license` field (for example the `"All Rights Reserved"` default written into YSM `main.json` / `metadata` manifests by `scene_ir.cpp`) with avatarc's source license. That field describes the **model author's asset license**; never overwrite it with AGPL on avatarc's behalf.
4. Users may license their own custom Lua edits, models, and textures under terms of their choice. (General licensing boundary overview, not legal advice; third-party template snippets copied verbatim from external projects remain governed by their original terms.)

## 3. Reference locations in code

C++ comments documenting this boundary are maintained directly at the Lua emission points:

- `src/project.cpp` — `main.lua` avatar script header and compatibility helpers
- `src/controller.cpp` — standalone animation-controller Lua module header
- `src/nbs_convert.cpp` — NBS → Figura Lua music script header
- `src/scene_ir.cpp` — shared-IR Lua backend output and model manifest `metadata.license`
