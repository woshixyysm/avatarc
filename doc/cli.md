# CLI Reference

Binary name: `avatarc` (Windows: `avatarc.exe`). Run `avatarc <subcommand> --help` for the authoritative option list from CLI11.

General notes:
- `compile` (alias `y2f`) writes a **directory** to `-o` (containing `avatar.json`, `main.lua`, `<model-name>.bbmodel`, and optionally `ysm_preserve.json` / IR JSON). To install an avatar, copy that directory into `.minecraft/figura/avatars/<name>/` and select it in Figura Wardrobe.
- Input YSM models may be unpacked folders (`ysm.json` modern spec-2 or legacy `main.json`). `.ysm` packed archives are not unpacked internally unless they are plain ZIPs handled by the model loader — check `src/project_paths.cpp` and unpack archives first when in doubt.
- Only WebP/AVIF textures require `ffmpeg` (compile time only, never invoked by the generated avatar). Pass `--ffmpeg <path>` if ffmpeg is not on `PATH`.

### Optimization levels (`-O0` … `-O3`)

The Lua-generating subcommands (`compile`/`y2f`, `molang`, `geometry`, `controller`) accept `-O0`, `-O1`, `-O2`, `-O3`, the long form `--opt-level <0-3>`, or the lowercase alias `-o0` … `-o3` (exact 3-character token only — `-o out` still selects the output directory). Levels are validated to `0..3` (out-of-range values are CLI errors). **Default is `-O2`.**

| Level | Enabled passes (cumulative) | Semantics / trade-off |
| --- | --- | --- |
| `-O0` | None: classic `tonumber(...)` numeric wrappers, classic `~= 0` Molang truthiness conditions, explicit `if/else` IIFE ternaries, fresh per-call stack/NBT/head-yaw queries, controller `__slots` shared dispatch | Unoptimized reference output for debugging and semantic A/B comparison. |
| `-O1` | Local compile-time simplification: **pure compile-time evaluation (constant folding) of constant arithmetic/logical expressions and pure `math.*` calls** (exact runtime-equivalent degree-trig/floor-mod formulas, non-finite results left un-folded, `math.random`/`roll` never folded), constant-condition ternary branch selection, shortest round-trip numeric literals, skip `tonumber` on provably numeric operands, direct native-boolean `emitCondition` | Pure local simplifications; non-constant ternaries still use explicit `if` blocks and runtime queries are not cached across calls. |
| `-O2` *(default)* | `-O1` + closure-free short-circuit lowering of provably numeric ternaries (`cond and (A) or (B)`), same-tick item stack / match memoization (`_sc`/`_mc`), same-render-frame `__ysm_head_yaw()` memoization via `_G.__ysm_rf`, **uniform binary `0/1` single-keyframe `scale` visibility tracks converted to batched edge-triggered `part:setVisible` sync run once per `events.tick`** (plus generic per-tick zero-`animScale` subtree culling on scale-animated bones; only bones with a unique candidate condition for direct condition rules; continuous tracks are culled only when their actual animated scale is uniformly zero and constant 0/1 scale tracks stay native keyframes (culled dynamically via zero-animScale visibility only while animated to zero), and multi-candidate tracks are not directly bound; FP→TP arm offset restore is also edge-triggered to avoid per-frame setter/matrix churn), compact controller `__slots` weight closures | **Zero cross-tick or cross-frame staleness**: caches only hold values that cannot change within the same tick/render pass. `setVisible(false)` lets Figura skip the hidden subtree's matrix, light, and vertex work. |
| `-O3` | `-O2` + inline controller slot weights directly into `__enter_fn`/`__tick_fn` (removes per-slot `__slots` closure calls and `ipairs` dispatch, drops `__slots` tables, enlarges generated Lua) + 5-tick cached `player:getNbt()` (`fly`/`attacked` share one cached snapshot refreshed every 5 ticks) | Classic size-for-speed inlining plus an explicit, small cross-tick cache latency (≤0.25 s) on `fly`/`attacked`. |

## Commands overview

| Subcommand | Purpose |
| --- | --- |
| `compile` (`y2f` short alias) | Compile an unpacked YSM folder into a Figura avatar directory |
| `molang` | Compile a Molang expression or script directly to Lua |
| `geometry` | Convert Bedrock geometry + optional animations to a `.bbmodel` |
| `controller` | Compile `animation_controllers` JSON to a Lua state-machine module |
| `to-bedrock` | Convert a `.bbmodel` back to Bedrock geometry JSON (`1.12.0`, `1.16.0`, `1.11.0` legacy, `1.8.0` `poly_mesh`) |
| `figura2ysm` (`f2y` alias) | Convert a Figura avatar (`.zip` / `.bbmodel` / folder) into a YSM spec-2 project |
| `model` (`m` alias) | Universal model converter: Java `.java` entity / Bedrock geometry / `.bbmodel` → `ysm`, `fig`, or `bedrock` |
| `cpm2ysm` / `cpm2fig` | Convert a CPM `.cpmproject` (or unpacked folder / `config.json`) to YSM or Figura |
| `mpm2ysm` / `mpm2fig` | Convert MPM model part packs to YSM or Figura |
| `nbs2ysm` / `nbs2fig` | Convert an NBS song into a YSM music timeline or Figura music-player Lua |
| `render-preview` | Offline software-render Bedrock geometry + UV textures to a PNG image |

## 1. `compile` (YSM → Figura)

```text
avatarc compile -i <folder> [-o <outDir>] [options]
```

Key options:
- `-i, --input` (required): YSM folder containing `ysm.json` or legacy `main.json`.
- `-o, --output`: output directory (defaults to `<input>/figura_out`).
- `--model-name <name>`: `.bbmodel` stem and `animations.<name>` namespace (default `main`).
- `--model-scale <factor>`: uniform model scale factor (default `1.0`, valid range `0.01`–`100`) applied to `.bbmodel` geometry (`from`/`to`/`origin`/`inflate`), bone/group pivots (`outliner` `origin`), and `position` keyframe coordinates (both numeric and Lua string expressions). Rotation/scale tracks, UVs, and textures are unchanged; scales uniformly around model origin `(0,0,0)`. Also available on `geometry` (`--model-scale` applied to the output `.bbmodel`).
- `--emit-ir`: also write IR JSON for inspection/round-trip tooling.
- `--no-controllers`, `--no-textures`, `--no-preserve-file`: omit controller code, embedded textures, or preserve manifest.
- `--strict-molang`, `--strict-queries`: escalate unmapped/lossy Molang or `query.*` references from warnings to errors.
- `--keep-vanilla`: do not hide the vanilla player via `vanilla_model`.
- `--show-cape`: keep the vanilla cape visible while hiding other vanilla parts.
- First-person arm handling (generic defaults, no per-model tuning needed): `--first-person-arm-lift <px>` (rigid vertical lift in FP, default 8), `--first-person-arm-z <px>` (depth offset, default 0), `--first-person-arm-scale <factor>` (uniform scale around shoulder pivot, default 1.3), `--first-person-arm-model` (treat model as FP-only arm rig), static bind-pose lock against animation sway (default on; opt out with `--first-person-arm-anim`, explicit lock flag `--no-first-person-arm-anim` retained), `--first-person-walk-arms`.
- `--no-action-wheel`: omit generated action-wheel Lua.
- `--no-metadata-inherit`: write the legacy empty `avatar.json` instead of inheriting metadata from `ysm.json`. By default avatarc writes **YesFigura-style inherited card/owner metadata**:
  - Native Figura fields: `name` (from `metadata.name`, with `§` formatting codes stripped), `description` (`metadata.description` or `tips`, formatting codes stripped and blank-line runs collapsed), `authors` (string array — required by Figura's Gson parser — plus `author` as the first author), `version` (from `metadata.version`, leading `v` stripped; defaults to `"1.0"` because Figura's `Version` parser rejects non-numeric text), `color` (hex accent color; defaults to `#4a90d9`), `background` (only valid Figura `CardBackground` names such as `SPACE`, `CLOUDS`, `RAINBOW` are emitted; `DEFAULT` omitted), and any string `badge_color_*` entries from `metadata` or `metadata.card`.
  - Lossless extension fields (Gson ignores unknown keys on `AvatarMetadataParser.Metadata`, so Figura still loads cleanly): `owner` (explicit `metadata.owner` string/`{name}`, falling back to the primary author name — credit text, **not** a forged player UUID), `author_details` (original `authors` objects preserving `role`/`avatar`/`contact`/`comment`), `link` (`metadata.link`), and `license` (`metadata.license` — the model asset license, unrelated to avatarc's AGPL).
  - Card icon `avatar.png`: copies the model's `metadata.avatar`/`metadata.icon`/`metadata.card.icon` or first author's `avatar` image into `<out>/avatar.png` (the exact file Figura's Wardrobe card reads). Paths are checked by safe relative-path and canonical containment rules (probed quietly so a missing/escaping optional icon never fails compilation), non-PNG thumbnails such as AVIF/WebP saved with a `.png` suffix are normalized to genuine PNG through the bounded FFmpeg transcode helper (max 2 attempts), and `avatar.png` is only added to `writtenFiles` when actually written.
- `--strip-accessories <regex>`: remove case-insensitively matching bones and descendants (including their animation tracks).
- `--ffmpeg <exe>`: ffmpeg executable path (default `ffmpeg`).

Examples:

```powershell
./build/avatarc compile -i "D:/models/Satori" -o "D:/avatars/Satori" --model-name main

./build/avatarc y2f -i "D:/models/Simple" -o "D:/avatars/Simple"
```

## 2. `molang`

```powershell
./build/avatarc molang -c 'q.is_sneaking ? math.sin(q.anim_time * 90) : 0' -m expr
./build/avatarc molang -f script.molang -m chunk -o out.lua --emit-ir ast.json
```

- Input: `-c, --code` or `-f, --file`.
- `-m, --mode`: `expr` (default, Lua expression), `program` (value-returning IIFE), `chunk` (Lua statement block).
- `--strict-queries`, `--strict-molang`: fail on unmapped queries or lossy degradations such as Actor Reference `->` fallback.
- `-o, --output`: output Lua file (stdout if omitted); `--emit-ir <file>`: AST JSON output.

## 3. `geometry`

```powershell
./build/avatarc geometry -i geometry.json -o main.bbmodel -t skin.png --animations anims.json --model-name main
```

- `-i, --input` (required): Bedrock geometry JSON.
- `-o, --output` (required): `.bbmodel` destination path.
- `-t, --texture`: PNG texture(s) to embed (repeatable / multiple values). Non-PNG sources are transcoded via ffmpeg.
- `--animations`: Bedrock animation JSON file(s) converted into keyframes.
- `--model-name`, `--strict-molang`, `--ffmpeg`.

## 4. `controller`

```powershell
./build/avatarc controller -i controllers.json -o controllers.lua --model-name main --emit-ir ctrl_ir.json
```

- `-i, --input` (required): `animation_controllers` JSON file.
- `-o, --output` (required): output Lua module path. The module returns a table with `tick(dt, deltaFrame)`, `state(id)`, and `timeInState(id)`.
- `--model-name` (default `main`): lookup namespace under `animations`.
- `--strict-molang`, `--emit-ir`.

## 5. Reverse and multi-format conversions

### `to-bedrock`

- `-i` `.bbmodel` file or directory containing `main.bbmodel`; `-o` output directory or `.json` path.
- `--format-version` (`1.12.0` default, `1.16.0`, `1.11.0`, or `1.8.0`) or `--poly-mesh` (Bedrock 1.8.0 poly_mesh).
- `--legacy` (1.11.0 identifier-keyed format), `--keep-cube-rotation` (avoid lifting cube rotations to helper bones), `--no-textures`, `--model-name`, `--allow-external-textures` (off by default for path safety).

### `figura2ysm` (alias `f2y`) / `f2y`

- `-i` `.zip` avatar, `.bbmodel`, or folder; `-o` output YSM directory; `--name` display name.
- Round-trip preservation flags when the avatar was built with avatarc (`ysm_preserve.json`): `--preserve-bones` (`--pb`), `--preserve-labels` (`--pl`), `--preserve-groups` (`--pg`), `--preserve-meta` (`--pm`), `--preserve-all` (`--pa`), `--preserve-file <path>`.
- `--hide-bones <regex>`, `--fill-standard-slots`, `--no-synth-motion` control output animation cleanup/synthesis.

### `model` (alias `m`)

- `-i` `.java` entity source, Bedrock new/legacy geometry JSON, `.bbmodel`, or folder.
- `-o` output directory (or `.json` path with `-t bedrock`).
- `-t, --to` target: `fig` (default Figura avatar), `ysm` (YSM project), `bedrock` (Bedrock 1.12 JSON). `--texture`, `--name` optional overrides.

### CPM / MPM / NBS

- `cpm2ysm` / `cpm2fig`: `-i` `.cpmproject` zip, folder, or `config.json`; `-o` output dir; `--name`.
- `mpm2ysm` / `mpm2fig`: `-i` MPM pack zip/folder; `-o` output dir; `--name`, `--parts a,b` (select parts to assemble), or `--all-parts`.
- `nbs2ysm`: `-i song.nbs`, `-o outDir` (or `--into <existingYsmProject>` to merge); see `avatarc nbs2ysm --help` for loop flags. `nbs2fig` emits a standalone Figura music-player avatar script.
