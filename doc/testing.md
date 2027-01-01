# Testing and Verification

## 1. C++ unit & boundary tests (CTest)

Always run a serial build and CTest after modifying C++ sources, code generators, or Lua templates:

```powershell
cmake --build build --parallel 1
ctest --test-dir build --output-on-failure
```

Tests are compiled into a single `avatarc_tests` executable (registered in `CMakeLists.txt`; new test source files must be listed explicitly there). Test entry registration lives in `tests/test_main.cpp` with declarations in `tests/test_common.hpp`. Coverage includes Molang AST/codegen contracts, controller parsing and fade rules, geometry/skin-pack ZIP and path containment, typed Scene IR streaming, and `testReview6Boundaries` (WIC COM apartment reference-count balance on an STA thread and oversized IHDR rejection).

## 2. Real-LuaJ runtime verification (`tools/`)

String checks alone are not sufficient for generated Lua. The scripts below compile real inputs via `avatarc` and execute the output inside **Figura's LuaJ runtime** (`LuaSemRunner.java`) with Java 21:

```powershell
$javaHome = 'D:/java/jdk21/bin'
# If your Luaj jars are somewhere else, pass --luaj-dir "D:/.minecraft/versions/<ver>/.fabric/processedMods"
python -X utf8 tools/check_numeric_semantics.py --avatarc build/avatarc.exe --java $javaHome/java.exe --javac $javaHome/javac.exe
python -X utf8 tools/check_controller_runtime.py --avatarc build/avatarc.exe --java $javaHome/java.exe --javac $javaHome/javac.exe
```

Expected markers:
- `check_numeric_semantics.py`: `NUMERIC_SEM_OK ... die_roll=DIE_ROLL_OK molang_rt=MOLANG_RT_OK int_norm=INT_NORM_OK` — 570 easing sample points compared against independent Python reference formulas, `die_roll_integer` reversed/huge/NaN bounds, `->` short-circuiting, Index wrap, `for_each` order, nested Struct shallow-copy semantics, and `random_integer`/`loop` clamping.
- `check_controller_runtime.py`: `CONTROLLER_RUNTIME_OK ticks=7160 phases=5 result=CONTROLLER_LONG_OK extra=CTRL_EXT_OK` — 6000-frame randomized mid-fade stress + ONCE→HOLD persistence + cross-controller handoff + missing animation handle recovery, plus the extended suite (zero/negative `blend_transition` exactness, simultaneous transition priority, `on_entry`/`on_exit` execution with `loop`/math/custom `fn.*` calls, and shared-handle priority ownership when a higher-priority controller repeatedly switches or exits).

## 3. Windows FFmpeg transcode safety

```powershell
python -X utf8 tools/check_ffmpeg_safety.py --avatarc build/avatarc.exe
```

Builds two temporary fake `ffmpeg` binaries (silent hang vs. 131 MiB stdout flood) and runs `avatarc geometry` with a texture filename containing a single quote (`tex'quote_test.webp`). Asserts:
- the hanging child is killed and conversion fails within `[18, 26]` seconds (hard timeout is 20 s);
- the flooding child triggers the 64 MiB cap and fails within `< 8 s` (typically ~0.3 s);
- no orphan fake ffmpeg process remains running. Expected final line: `FFMPEG_SAFETY_OK`. Temporary build folders are removed automatically.

## 4. `CheckLua` syntax validation for exported avatar scripts

Before deploying a model into Figura (especially after hand-editing `main.lua` or helpers), syntax-check every `.lua` file with LuaJ's compiler (`CheckLua.java`, kept in `build/` locally):

```powershell
$jars = (Get-ChildItem 'D:/.minecraft/versions/1.21.11-Fabric 0.19.1/.fabric/processedMods' -Filter '*luaj*.jar' | ForEach-Object FullName) -join ';'
# Compile CheckLua once into build/:
& D:/java/jdk21/bin/javac.exe -encoding UTF-8 -cp $jars -d build build/CheckLua.java
# Pass extracted .lua paths:
& D:/java/jdk21/bin/java.exe -cp "build;$jars" CheckLua "D:/path/to/avatar/main.lua"
# Expected output: LUA_OK D:/path/to/avatar/main.lua
```

For full-model regression (example Satori), run `compile` to a temporary folder under `build/`, then run `CheckLua` on every emitted `.lua` file. Syntax checks catch unbalanced `end`s, but behavioral changes to Lua helpers or state machines should ALSO be driven with mocked `animations`/`player` in LuaJ (see the controller script's mock pattern for how to construct `AnimationPlayer`-like handles with `getName`, `play`, `stop`, `setBlend`, `setPriority`, `isStopped`, `isHolding`, and `animations:getAnimations()`).

## 5. Notes on platform scope

POSIX FFmpeg code paths use `posix_spawnp` with an explicit `argv` array (no shell quoting) plus `poll()` and a bounded cap/timeout. They compile cleanly into a stripped GNU/Linux x86-64 ELF (both `avatarc` and `avatarc_tests`) cross-compiled via Zig `c++ -target x86_64-linux-gnu.2.31` (linked dynamically against glibc core libraries only, with static bundled libc++ and max symbol version `GLIBC_2.29`). Because the Windows build host has no WSL/Docker/QEMU runtime installed, the Linux ELF is verified structurally (`llvm-readobj` headers, `PT_INTERP`, `DT_NEEDED`, symbol versions); runtime CTest and LuaJ suites are executed on the native Windows Release binary of the same C++ tree. Running `ctest` on an actual Linux host/runner is still recommended for runtime POSIX verification.
