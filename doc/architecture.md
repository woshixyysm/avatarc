# Architecture and Implementation Notes

avatarc compiles YSM/Bedrock Molang and animation controllers **ahead of time** into Lua 5.2 / LuaJ source. No Molang interpreter, AST evaluator, or query bytecode VM is embedded into the target Figura avatar.

## Subsystems and code map

| Subsystem | Primary sources | Output |
| --- | --- | --- |
| Molang compiler | `src/molang.cpp`, `include/ysm2figura/molang.hpp` | Lua expressions, IIFE programs, or statement chunks |
| Query compatibility | `src/query.cpp`, `include/ysm2figura/query.hpp` | Inline Lua expressions mapped to Figura `player`/`query` state |
| Animation controllers | `src/controller.cpp`, `src/project_controllers.cpp` | Self-contained Lua state machines using Figura `Animation` handles |
| Geometry & animation → `.bbmodel` | `src/geometry.cpp`, `src/model_convert.cpp`, `src/poly_mesh.hpp` | Blockbench 4.x `.bbmodel` with embedded PNG textures and keyframes |
| Full YSM project pipeline | `src/project.cpp`, `src/project_paths.cpp`, `src/project_helpers.cpp`, `src/project_controllers.cpp` | `avatar.json`, `main.lua`, `<name>.bbmodel`, optional `ysm_preserve.json` |
| Typed Scene IR | `src/scene_ir.cpp`, `include/ysm2figura/scene_ir.hpp` | `scene_ir::Scene` model, Bedrock serialization, shared Lua backend |
| Reverse / other formats | `src/figura_to_ysm*.cpp`, `src/to_bedrock.cpp`, `src/cpm_to_models.cpp`, `src/mpm_convert.cpp`, `src/nbs_convert.cpp` | YSM spec-2 projects, Bedrock geometry JSON, CPM/MPM/NBS exports |

Note on `project.cpp` layout: the monolithic `project.cpp` has been split into `project.cpp` plus `project_paths.cpp` (path containment and safe file discovery), `project_helpers.cpp` (Lua helper emission and action wheel), and `project_controllers.cpp` (controller integration), with internal shared declarations in `src/project_internal.hpp`.

Note on generated Lua license headers: emitted Lua is standalone user output and intentionally has no AGPL banner; see [licensing.md](licensing.md).

### Generated glue and code-quality contract

Generated Lua targets deterministic Figura APIs rather than defensive-per-access scripting:
- **Direct verified API calls in glue (with narrow view boundaries):** controller `Animation` handles and model state helpers use direct calls without per-access `pcall` wrappers. Model hierarchy normalization, head/arm `preRender` matrix hooks, and optional parent-type writes retain `pcall` at the view-engine boundary so a single bone/matrix failure cannot abort an entire render callback chain. Model helpers query native entity methods (`getHeldItem`, `getPose()`, `getVehicle()`, `riptideSpinning()`), never non-existent stack/pose helpers.
- **Edge-triggered hierarchy and lifecycle visibility:** arm `ParentType` switching runs only on the first-person/third-person edge; head/arm setup runs at load and `entity_init`, not per frame. Vanilla body/armor hiding is applied in `entity_init`, while held-item (`RIGHT_ITEM`/`LEFT_ITEM`) visibility is maintained per render because vanilla/FP item layers can toggle visibility between passes.
- **Optimization tiers (`-O0`…`-O3` / `--opt-level`, default `-O2`):** codegen passes are gated by `LuaGenOptions.optLevel` / `ProjectOptions.optLevel` / `ControllerCompileOptions.optLevel` so users get GCC/Clang-style tier selection (see `doc/cli.md`). `-O0` disables optional passes for readable reference output; `-O1` enables pure compile-time constant evaluation and condition simplification; `-O2` adds pure numeric ternary lowering, *same-tick / same-render-frame* memoization, and uniform binary single-keyframe `scale` track conversion to batched edge-triggered `part:setVisible` sync (`ScaleVisibilityBinding` from `convertAnimations`; AST `isBinaryScaleExpr` guard excludes continuous scales such as physics factors, and pure constant 0/1 tracks (e.g. a sleep animation literal `scale: 0` pose) excluded from static visibility binding, and bones with multiple candidate conditions are left untouched so `custom.visible=false` safely culls the whole subtree in Figura); `-O3` adds controller weight inlining and 5-tick `getNbt()` throttling.
- **Item memoization (`-O1` and above):** slot item stacks are fetched once per slot per tick (`getHeldItem`/`getItem`) and `__ysm_ctrl_item` pattern-match results are memoized for that tick, with caches invalidated once per `events.tick` before controllers run. At `-O0`, stacks and matches are queried fresh per call.
- **Boundary caching and throttling by tier:** at `-O2` and above, `__ysm_head_yaw()` memoizes per render frame via `_G.__ysm_rf` (incremented in `events.render`; calls outside render lifecycle stay uncached). At `-O3` only, `player:getNbt()` (full-entity `saveWithoutId` serialization in Figura) refreshes at most once every 5 ticks for `fly`/`attacked`; at `-O0`…`-O2` NBT is read fresh every tick.
- **Closure-free numeric ternaries and constant folding (tiered):** at `-O2` and above, ternaries whose two branches provably emit Lua numbers lower to short-circuiting `cond and (A) or (B)` without an allocating `(function() ... end)()` per evaluation; string or untyped branches always keep the block form (and numeric ternaries also keep the `if/else` IIFE form at `-O0`/`-O1`). At `-O1` and above, numeric-literal/provably-numeric operands skip redundant `tonumber(...)` wrappers (variable reads keep `tonumber` guards) and literals use shortest round-trip formatting; `-O0` retains full `tonumber` wrapping and 17-digit literal formatting.
- **Molang boolean lowering:** at `-O1` and above, `emitCondition` emits native Lua boolean expressions (flattened `and`/`or` chains, direct comparisons) for `if` conditions and controller transitions, and wraps `and 1 or 0` only once when a numeric `0`/`1` value is required. At `-O0` it falls back to the classic `((emit(e) or 0) ~= 0)` wrapper. `query.is_first_person` maps directly to `renderer:isFirstPerson()`.
- **Compact vs inlined controller state machines:** at `-O0`…`-O2`, slot weight expressions compile once into `(t, delta)` closures stored in `__slots` and shared via `__apply_slots`. At `-O3`, weights are inlined directly into `__enter_fn`/`__tick_fn` and `__slots`/`__apply_slots` are not emitted (speed-over-size). State switching and ticking dispatch via direct table lookups on `__enter_fn`/`__tick_fn` at all tiers. Write-only tables (`__state_anim_names`, `__slot_n`, `__state_script_states`) and dead loops (`__tick_fading`) are not emitted. The `__vis` table is retained at all tiers as the per-hop cycle guard.

---

## Detailed implementation notes (from original README, kept verbatim)

## 四个子系统的实现说明

### 1) Molang Compiler

- **Lexer**：数字（含科学计数、十六进制）、单双引号字符串、`//` 与 `/* */` 注释；Molang 标识符与关键字按官方规则**不区分大小写**（字符串内容保留大小写）。具有 line/column/offset 诊断。
- **Parser**：手写递归下降 + Pratt 风格优先级层，支持：
  - 运算符 `+ - * / %`、`!`、比较、`== !=`、`&& ||`、右结合三元 `? :`、最低优先级空值合并 `??`（官方运算符集合之外的 `%`、`**` 也兼容）；
  - Bedrock **二元条件语句** `cond ? stmt`（无冒号）、作用域块 `{ ... }`；
  - `loop(count, { ... })`（按官方 1024 上限钳制）、`for_each(var, array, { ... })`、`break`、`continue`、`return`；
  - 成员访问、数组索引（含 `args[0]` 零基索引）、`->` 箭头表达式、`v.location.x` 结构体成员链；
  - YSM `fn.name(...)` 自定义函数（编译为 `__fn["name"]`，每次调用新建局部 `t` 表实现官方规定的 `t.*` 帧隔离）。
- **Semantic analysis**：
  - 赋值目标检查（只允许 `v./variable./t./temp.` 或结构体成员；禁止改写 `q.*` 和函数）；
  - `math.*` 与 `loop/for_each` 参数个数检查；
  - `break/continue` 循环深度检查（包括 `loop/for_each` 块内部）；
  - 控制器跳转目标状态存在性检查；query 严格/宽松模式。
- **Lua 5.2 codegen**：
  - Molang 的布尔即数值 `1/0`，比较和逻辑表达式生成 `and 1 or 0`，避免 Lua 中 **`0` 为真值** 的经典陷阱；条件位置统一转换为非零判断；
  - 三元表达式生成无副作用控制流顺序的原生 `if`（IIFE 内），循环与 `break/continue` 使用 Lua 5.2 `goto` 标签到当前循环作用域外的目标，不解释 AST；
  - `math.sin/cos/tan` 自动从角度转弧度，`asin/acos/atan/atan2(y,x)` 返回值转角度；实现 `lerp`、`lerprotate`、`clamp`、`min_angle`、`hermite_blend`、30 个缓动函数、`random/random_integer/die_roll` 等，并兼容 YSM `randomi`、`roll`、`hermite` 与文档拼写别名 `lerprotatee`；浮点 `random` 支持反向区间自动交换；
  - 针对真实模型包加入的兼容：算术/关系运算的 `nil` 数值归一化、不等于 `!= -> ~=`、畸形纯数字字面量如 `'0.0.05'` 在关键帧层告警修复、空 `states` 控制器跳过；
  - YSM/控制器扩展函数映射：`ysm.bone_rot/bone_pos/bone_scale/bone_pivot_abs`（读取 `ModelPart` 变换）、`ysm.first_order/second_order`（按名索引的阻尼平滑状态表；二阶输入惰性求值，并在同一 tick/render 帧内按状态键复用结果，避免并行动画重复耗用脚本指令）、`ctrl.hold/use/swing/armor`（通过已核实的 `player:getItem(1..6)`、`getActiveItem()`、`isUsingItem()` 与 `.id` 匹配；`#tag` 物品标签和 `:ride` 当前保守返回 0）；
  - 支持 `programToJson()` 导出 AST JSON IR。

### 2) Query Compatibility Layer

只映射**文档核实存在**的 Figura `player` API（例如不存在 `player:getAnimationState()`，动作判断使用 `player:getPose()` 与 `isCrouching/isGliding/...`）。所有直接调用 `player:` 的映射都自动包裹 `player:isLoaded()` 守卫——因为 Figura 可能在 `ENTITY_INIT` 完成前提前求值关键帧，未初始化实体上调用 Entity API 会直接报错：

- 状态类：`q.is_moving` -> `player:isMoving(true)`，`q.is_sprinting`、`q.is_on_ground`、`q.is_in_water`、`q.is_gliding`、`q.is_swimming`、`q.is_blocking` 等；
- 数值类：`q.health`、`q.max_health`、`q.armor_value`、`q.experience_level`、`q.ground_speed`（用 `player:getVelocity()` 水平分量计算）、`q.vertical_speed`、`q.head_pitch` 等；
- `q.anim_time` 映射到生成的时钟表 `__ysm.time`，在 `events.tick` 中按 0.05 秒递增；
- `ysm.head_pitch` / `ysm.head_yaw` 有基础映射，其余 YSM 私有状态留到 `__ysm_ysm_state` 可扩展表并在非严格模式下告警。

所有映射都在生成表达式时**内联展开**为 Figura API 调用，没有 `query[name]` 分发 VM（极少数未识别的宽松回退项除外）。

### 3) Animation Controller Compiler

- 完整读取 `states`（对象）、`initial_state`、`animations`（字符串/数组/`{"anim": weightExpr}` 混合）、`transitions`（对象数组按数组顺序保序优先；对象形式按键名字典序迭代、不保证源文件书写顺序）、`blend_transition`、`on_entry`/`on_exit`；
- 生成显式的 `__enter_<controller>_<state>()` 与 `__tick_<controller>_<state>()` Lua 函数：
  - **并行控制器隔离**：`__cur[ctrlId]` 与 `__stime[ctrlId]` 为每个控制器维护独立状态和计时器；
  - 状态函数存入 `__enter_fn` / `__tick_fn` 表字段而非顶层 `local function`，避免大型多控制器模型累积顶层局部变量触发 Lua 的 **200 locals** 上限（已用 150 状态合成控制器实测）；
  - **并行动画**：同一状态的全部动画槽同时启动并独立应用权重；
  - 转换按列出顺序短路求值，每次 tick 最多切换一次（命中即 `return`）；转换条件统一按 Molang 真值写成 `((expr or 0) ~= 0)`，避免未初始化的裸变量（如未提供的 `tlm.is_sitting`）因 Lua 的 `nil ~= 0 == true` 而恒真并引发多状态逐 tick 振荡叠加动画；
  - 交叉淡化权重守恒与统一优先级：所有控制器动画使用同一 `setPriority`（避免 Figura 高优先级 `merge=false` 覆盖 `parallel` 层的 `scale=0` 显隐轨道导致 `walk/run` 挤压缩放把隐藏裙装/饰品顶出），使合并走 `merge=true`（位移/旋转按 blend 加权相加、scale 相乘保持显隐 `0`）；切换时旧动画从当前 blend 淡出到 0，新状态动画的条件权重同时乘以 `t/duration` 淡入系数，保证权重和≈1 不叠加翻倍；
  - 手持物品挂点与 YSM 一致：在 `RightHandLocator`/`LeftHandLocator`（缺则回退 `RightHand`/`RightArm`）组下生成空组 `RightItemPivot`/`LeftItemPivot`（Figura 按名称前缀识别为 `ParentType.RightItemPivot`/`LeftItemPivot`，`isPivot` 且非 `isSeparate`），局部原点带 YSM 官方 `translate(0,-0.0625,-0.1)` 对应的 `(0,-1,-1.6)` 像素偏移；Figura `ItemInHandLayerMixin` 自动在这些部件矩阵下渲染原版手持物品（`scale(16)` + `rotateX(-90°)`），并在 `entity_init` 保持 `vanilla_model.RIGHT_ITEM/LEFT_ITEM` 可见以启用该路径；
  - 防空动画状态弹跳：状态切换增加同状态去重（`__cur[ctrlId] == target` 直接返回）与 `__can_switch_to` 检查——若目标状态声明了动画但其所有动画在 `.bbmodel` 中均无法解析且无 `on_entry` 脚本（如源模型 `idle_longtime` 动画本身缺失），则不切入该状态，避免原状态动画被淡出后 1 tick 又拉回导致的周期性抽搐；
  - `ctrl.idle/walk/run/sneak/sneaking/jump/fly/elytra_fly/swim` 按 YSM 官方 `ControllerPredicateBuiltins.classify()` 优先级级联做**互斥（one-hot）**分类（每 tick 先清零再只置唯一一项，避免多项同时真导致 `transfer` 状态乱跳）：`fly` 读取 NBT `abilities.flying`（创造/能力飞行，排在 `jump` 前且缓降不中断），`elytra_fly` 用 `isGliding()`；`jump` 为离地且不在水中；`sneak` 为地面蹲下且水平速度超过阈值、`sneaking` 为地面蹲下不动（阈值防抖避免原地微漂在两者间抖动），`run` 为地面疾跑，`walk` 为地面移动，`idle` 兜底；
  - YSM 默认控制器兜底：对只带 `pre_*`/`post_*` 空钩子的模型，按 `ParallelControllerDiscovery` 自动为非空 `parallelN`/`pre_parallelN` 动画补齐未声明的循环并行层（保证 `scale=0` 饰品显隐轨道生效）；若模型未声明 JSON `player.main`，按 `AnimationRegister` 合成默认主状态机（`transfer` 中枢切换 `idle`/`walk`/`run`/`fly` 等同名状态）；
  - `ctrl.hold`/`ctrl.use` 按 YSM `HandRenderFunction` 规则解析前缀：`$` 精确物品 ID（含 `$minecraft:...`），`:` 特殊分类（按物品路径 `cat`/`_cat` 后缀及 `spear→trident` 等匹配剑/斧/镐/铲/锄/弓/弩/盾等类别），`empty` 匹配空手；不再把 `:` 类别错误短路为 0 导致永远停在默认空手状态；
  - 交叉淡化：`blend_transition` 期间通过已核实的 `Animation:setBlend` 淡出旧动画句柄并淡入新动画，正在保留的共享动画句柄会从淡出列表移除；
  - 保留 `.bbmodel` 中原始 `loop/once/hold` 模式，支持 `q.all_animations_finished` 监听非循环动画结束；
  - 使用文档/源码核实的 `play/stop/isStopped/isPlaying/isHolding/setBlend/getBlend/setPriority/getName` API；模型动画索引支持完整名称、短名映射及 `animations:getAnimations()` 回退缓存。

### 4) Geometry Converter

- 支持 `minecraft:geometry` 数组、数组根或裸 `bones`；读取 `description.texture_width/texture_height/identifier`、骨骼 `parent/pivot/rotation` 与立方体 `origin/size/pivot/rotation/inflate/uv/mirror`；
- 生成 `.bbmodel` V4 所需的 `meta/resolution/elements/outliner/textures/animations`；Group UUID 与 animator key 精确对应；
- 盒式 UV 自动展开为六面 `[x1,y1,x2,y2]` **对角端点格式**（Figura `FiguraModelPartReader` 使用 `lerp(uv.x,uv.z)`，不能写 `[u,v,w,h]`），同时支持逐面显式 `uv`/`uv_size`（含 `top/bottom/left/right/front/back` 别名）、`uv_rotation` 以及 `up/down` 面 UV 端点对调；
- **Bedrock → Blockbench 内部坐标镜像**（严格对齐官方 `bedrock.js` / `bedrock_animation.js` 导入器，因为 Figura V4 解析器直接消费 Blockbench 内部坐标且不再二次翻号）：骨骼 `origin.x = -pivot.x`、骨骼与 cube `rotation = [-rx, -ry, rz]`；cube `from = [-(ox+sx), oy, oz]`、`to = from + size`、cube pivot 的 X 取反；关键帧则**保持原始 Bedrock 数值不翻转**（Figura V4 在 `animPosition(-x,y,z)` / `animRotation(-x,-y,z)` 入口会自行取反，正好映射回已镜像静态空间；`bbmodel.js` 的 V4→V5 升级代码也印证 V4 存的是未按内部坐标翻转前的值）；动画骨骼名先精确匹配、再按 ASCII 大小写不敏感回退匹配，避免 `Longhair`/`LongHair` 之类的轨道被丢弃；
- 在脚本加载和 `entity_init` 中递归将 `ParentType` 为 `Hud` 的部件（如名为 `GUI*` 的组，Figura V4 解析器忽略 `parent_type` 字段而按组名 `startsWith` 前缀匹配 `Hud` 别名 `"GUI"`，会把它们放进 `isSeparate` 的独立 HUD 渲染层并被主模型 `cancelOnSeparate` 剪掉）重置回 `"Model"`；`Head`/`LeftArm`/`RightArm` 等保留 Figura 原版部位绑定以支持视角转头与第一人称手部渲染通道（`PartFilterScheme.LEFT_ARM` 等只渲染对应 `ParentType` 子树）。第一人称手臂使用通用静态局部矩阵方案：默认 `lift=8`（外层向上刚性抬升，对应旧参数 `-lift` 语义）、`scale=1.3`、`no_anim=true`，在手臂 `preRender` 内仅用 `piv`/`getRot`/`getScale` 按 `recalculate` 公式构造不含任何 `anim*` 通道的局部矩阵并 `setMatrix`（`needsMatrixRecalculation=false` 使渲染器跳过重算，免疫全部动画通道且不会拆散手臂），仅对根臂骨外层做抬升和绕肩缩放；`ParentType` 在 preRender 内按 `getParentType()` 差值写入（FP 为对应 `LeftArm`/`RightArm`，TP 恢复 `Model`），FP→TP 边沿通过 `setPos` 标脏恢复正常骨骼矩阵；不强制设置 `renderer:setRenderLeftArm/RightArm`（仅在加载时重置为 `nil` 一次以清理旧脚本可能残留的覆盖）：Figura 的 `renderLeftArm`/`renderRightArm` 标志在 `ItemInHandRendererMixin` 中属于强制渲染手臂开关，开启后会在手持物品时强行叠画手臂、并会把原版正常不渲染的空副手第一人称手臂也拉出来；保持默认 `nil` 时完全遵循原生手部渲染调度（空手副手不渲染、主空手正常渲染、持物不强制叠手臂）；
- 按 YSM 官方定义映射头部视角变量：`ysm.head_yaw = -clamp(wrapDegrees(yRot - bodyYaw), -85, 85)`（头部相对身体的偏航角、取负、±85° 限幅，不能映射为绝对世界 yaw，否则疾跑 `Root` 的 `0.4*ysm.head_yaw` 旋转会把头部/眼部甩出去并产生绕圈公转），`ysm.head_pitch = -xRot`（抬头为正），`q.head_y_rotation` 为相对身体 yaw；同时在 `Head` 组的 `preRender`（在 `applyVanillaTransforms` 之后、`recalculate` 之前执行）中用 `getOffsetRot`/`setOffsetRot` 将原版头部俯仰角夹在 ±45°，实现“抬头限幅而眼部追踪轨道继续使用完整 `ysm.head_pitch` 补偿”；
- 初始化 `ctrl.parcool_state` 默认值为空字符串 `""`：源动画大量条件权重带 `ctrl.parcool_state == ''`，Lua 下未赋值的 `nil == ""` 为假会把整组骨骼动画的 `blend` 权重算成 0 导致动画在播放但姿势完全不生效；
- 默认在脚本加载和 `entity_init` 中按 Figura 官方 Avatar Wizard 模板无条件调用 `vanilla_model.PLAYER/ARMOR/CAPE/ELYTRA:setVisible(false)` 隐藏原版玩家与防具（带显式分号避免与后续括号表达式粘连；可用 `--keep-vanilla` 保留）；支持解析 `ysm.json` 的 `properties.extra_animation`、`extra_animation_classify`、`extra_animation_buttons`   - 避免原版肢体变换叠加污染 YSM 骨骼动画：Figura `ParentType.get(name)` 按前缀匹配，会把 `RightLeg1a`/`RightLegDecoration` 等也认成 `RightLeg`，并把原版四肢摆动 `partData.rot` 与蹲下位置偏移 `defaultPivot` 加进 `offsetRot`/`offsetPos`，造成蹲下块漂移/不动、跑步姿态叠加走样。处理：`__ysm_reset_parent_types` 除精确的 `LeftArm`/`RightArm`/`Head` 根组和 `ItemPivot` 外一律 `setParentType('Model')`（保留 `LeftArm`/`RightArm` 以维持第一人称 `PartFilterScheme` 子树过滤）；对保留 `ParentType` 的 `LeftArm`/`RightArm` 安装 `preRender`，在每帧 `applyVanillaTransforms` 之后用 `setOffsetRot(0,0,0)` 清除原版摆臂角、并用固定基准 `pos` 减去 `offsetPivot` 平移精确抵消 `defaultPivot` 位移（跨帧不累积）；
生成 Figura Action Wheel（普通项播放/切换对应 extra 动画，支持多级分类子页与返回按钮，以及 radio 子页、checkbox 开关、range 步进配置；为避免 Figura `pings` 函数序列化/独立编译丢失外部 `local` upvalue 导致点击无效果，所有按钮回调只引用 `_G` 全局表——页面表挂到 `_G.__ysm_wheel_pages` 经 `_G.__ysm_wheel_go` 切换，配置写入函数挂到 `_G.__ysm_wheel_cbs` 并在函数体内显式绑定 `local v = _G.v`，同时保留 `pings` 别名转发），同时在每 tick 更新 `ctrl.walk/run/sneak/swim/idle/playing_extra_animation` 等状态表供控制器条件使用；
- 按 Figura 文档将贴图以 `data:image/png;base64,...` **内嵌到 `.bbmodel` 的 textures 中**（游离 PNG 不会被 Figura 当模型贴图加载）。YSM 包里很多 `.png` 后缀文件实际是 **WebP 或 AVIF**，且 PNG 魔数校验会被 Figura 的 PNG 解码器拒绝——遇到非 PNG 魔数的贴图，编译器通过 `CreateProcessW` 直接调用 `ffmpeg` 转成 RGBA PNG 流（可用 `--ffmpeg <路径>` 指定程序），并从 PNG IHDR 读取真实宽高再计算 UV 比例；
- 关键帧支持常量向量、直接标量/字符串通道（Bedrock 常见的 `scale` 骨骼显隐轨道与数值 `position`）、时间对象表中的标量值、`pre/post`、`vector`/`lerp_mode` 与 `loop`（缺省按 Bedrock 规则为不循环）。缺省 `animation_length` 时自动取最大关键帧时间；纯 t=0 常量循环轨道给出非零长度以避免 Figura 零长度动画立即停止或除零。关键帧中的每个 Molang 标量都在编译期编译为 **Lua 表达式字符串**——这是经过 Figura `Keyframe.java` 源码确认的：V4 关键帧本身由 Figura 用 `"return " + source` 作为 Lua 编译。
- `swim`/`swim2` 等游泳动画的根骨骼俯仰基准归一到水平姿态；动画若没有其他视线俯仰轨道，则根骨骼会跟随玩家俯仰。`swim_stand` 不做此归一化。

## 已知边界（当前版本）

- **模型范围**：完整打包主玩家几何；`files.player.model` 中额外的 `arm` 等模型会给出 warning 而不会额外挂进主模型动画命名空间。
- **几何范围**：Bedrock cubes（含多轴 `rotation` 向量，Figura V4 解析器直接按三轴欧拉角读取）完整转换；多轴旋转顺序与 Blockbench 默认欧拉顺序一致。
- **箭头 `->`**：Figura 缺少通用“其他实体 Actor Reference”对象，当前降级为“左值是非零数字时才在当前实体上下文求值右式”（左值为 `0`/`nil`/`false`/非数字时短路返回 `0` 且不执行右式），并发出 `Approximate` 级告警；`--strict-molang`（或 strict 控制器编译）下直接报 Error 拒绝该有损降级。
- **变量持久化**：`v.*` 在当前 Avatar 运行期保存在全局 `v` 表中；YSM `variable.roaming.*` 的跨重进持久化未绑定到 Figura 存档配置。
- **原版玩家外观隐藏**：输出保留标准 Avatar 结构，不臆造未核实的隐藏原版模型调用；可在 Figura 菜单/导出配置中关闭原版模型显示。

## 代码结构

对外名称统一为 `avatarc`（内部 C++ 命名空间 `ysm2f`、头文件目录 `include/ysm2figura/` 保持不变）。CMake 目标：

- `avatarc_lib`：核心静态库（全部转换/编译/渲染模块，无 `main`）；
- `avatarc`：CLI 可执行程序（`src/main.cpp`，链接 `avatarc_lib`，Windows 下静态链接 GCC/C++ 运行时）；
- `avatarc_tests`：CTest 单元测试可执行文件，测试源码按模块拆分（见下）。

```text
include/ysm2figura/
  common.hpp        公共类型、Diagnostic（含 file 路径与 resource 资源上下文、tagDiagnostics）与工具函数
  output.hpp        统一输出层 out::writeText/writeBytes/writeJson（建目录检查→同目录临时文件→flush→close 状态检查→rename 原子提交/回滚）
  zip_safe.hpp      共享安全 ZIP 读取器（文件数/单文件/总解压大小上限、压缩率异常检测、路径与段长度限制、拒绝 .. 与绝对路径、解压失败立即停止且不返回部分结果、Windows _wfopen Unicode 路径）
  poly_mesh.hpp     Bedrock 1.8.0 poly_mesh 共享构建器（顶点去重、法线、UV 归一化、[pos,normal,uv] 三元组）
  molang.hpp        词法、AST、Parser、语义分析、Lua 代码生成（含 LValue）、AST IR
  query.hpp         q.* / query.* / ysm.* 兼容映射（QueryLayer）
  controller.hpp    动画控制器 JSON、IR 与 Lua 状态机编译（strictMolang 诊断传播）
  geometry.hpp      Bedrock 几何与动画 -> Blockbench V4 .bbmodel（关键帧与贴图处理）
  project.hpp       YSM 项目（ysm.json/旧版清单）整合 -> Figura avatar（实现拆分于 src/project.cpp、project_paths.cpp、project_helpers.cpp、project_controllers.cpp）
  to_bedrock.hpp    .bbmodel -> Bedrock 几何 JSON（1.12/1.16/1.11 盒式及 1.8.0 poly_mesh）
  skinpack.hpp      多模型数组 -> Persona 皮肤包（盒 UV 图集打包与 1.8.0 poly_mesh 输出）
  preview.hpp       离线 CPU 软件光栅渲染器（Z-buffer 预览皮肤包 PNG）
  figura_to_ysm.hpp Figura -> YSM 反向转换；scene_ir.hpp / model_convert.hpp / cpm_to_models.hpp /
                    mpm_convert.hpp / nbs_convert.hpp：各类外部格式与共享 IR 转换
src/
  与上述头文件对应的模块实现；main.cpp 仅负责 CLI11 参数解析、调用库模块与退出码汇总
third_party/
  CLI11/            CLI11 2.7.2（BSD-3-Clause）；json.hpp：nlohmann/json 3.11.3（MIT）；
  miniz/            miniz 2.2.0（Public domain / Unlicense）
                    精确版本、commit 与许可证全文统一记录在 THIRD_PARTY_NOTICES.md
tests/
  test_common.hpp   公共 include、CHECK 宏（报告文件与行号、累计到 g_test_failures）与共享测试夹具
  test_main.cpp     仅测试入口 main()，顺序调用各模块测试函数
  test_molang.cpp   Molang 表达式/语句/LValue/for_each 等编译测试
  test_controller.cpp 动画控制器编译与 strict 错误传播测试
  test_geometry_export.cpp 几何转换、关键帧/时间轴与 Bedrock 导出（含 1.8.0 poly_mesh）测试
  test_project.cpp  YSM 项目编译、preserve 标志、Diagnostic 文件/资源上下文与统一输出层测试
  test_regressions.cpp 运行时/状态机 Lua 回归测试
  test_skinpack.cpp 皮肤包数组、图集打包与 1.8.0 poly_mesh 皮肤包测试
  test_formats.cpp  CPM、NBS、通用模型格式转换测试
```

构建与运行测试：

```powershell
cmake -S . -B build
cmake --build build --parallel 1
ctest --test-dir build --output-on-failure
```


---

## 安全与原子输出约束（2027-01-01）

- **ZIP 资源上限与 fail-fast**：`figura_to_ysm`（及 `cpm2*`/MPM 导入）统一走 `zip_safe.hpp` 的 `readZipAllFilesSafe`：默认最多 4096 个文件条目（中央目录总条目上限 8192）、单文件解压后最大 256 MiB、总解压后最大 512 MiB、4 MiB 以上条目压缩率上限 200:1、单条路径最大 1024 字节且每段文件名不超过 255 字节；条目名拒绝内嵌 NUL、`..` 段和绝对/盘符路径；任何元数据读取失败或解压失败立即停止并返回空结果（不返回已解压的部分文件）。Windows 下通过 `_wfopen` 宽字符打开 + `init_cfile` 支持中文压缩包路径（退出时由本层统一 `fclose`）。
- **Manifest 路径防穿越与本地文件防泄露**：`project.cpp` 所有 manifest 指定的资源（`model.*`、`animation.*`、`animation_controllers`、`texture`/`texture.uv`、`function_path`）必须经过统一 `resolveManifestPath`：拒绝绝对/盘符路径、NUL 与 `..` 段；`isPathWithin` 按路径组件逐一比对（Windows 大小写不敏感），并通过 `weakly_canonical` 解析符号链接，拦截目录符号链接指向根目录外的逃逸（不使用字符串前缀比较）。命中违规立即产生 `project.path` Error 诊断并在读取外部文件与写盘之前终止编译。
- **原子写入**：所有文件落盘统一经 `output.hpp`：先在同目录写 `.tmp.*` 临时文件并依次检查建目录、打开、写入、`flush()`、`close()` 最终流状态，成功后 rename 提交；目标已存在且系统 rename 不支持覆盖时采用旧目标 `.bak` 备份后替换并在失败时回滚，任何失败路径清理临时文件，不留下半成品目标文件。

## Molang/代码生成与外部贴图安全修正（2027-01-01）

- **`math.random_integer(low, high)`**：生成 `math.random(a, b)` 闭区间随机整数（Molang 语义），不再漏掉上界。
- **`math.atan2(y, x)`**：生成 Lua 5.2 原生双参数 `math.deg(math.atan2(y, x))`（不再误用单参数 `math.atan` 丢失象限）。
- **bounce 缓动**：替换错误的 `1-(1-x)^2*|sin(9x)|` 为 Penner 四段标准弹跳曲线（ease-in/out/in_out 组合保证 `f(0)=0`、`f(1)=1`，对输入做 `[0,1]` 边界截断，并将外层截断改用标准 Lua 5.2 `math.min/math.max`（原先误用运行时未定义的 `math.clamp` 会在执行时报 nil），保留 bounce 应有的回弹过冲而非全局单调）。
- **Arrow `->` 优先级**：从 `parseTernary` 拆出为独立的 `parseArrow` 层，优先级高于逻辑 `&&`/`||`（低于比较运算）：`a -> b && c` 解析为 `(a -> b) && c`；同一未加括号表达式中连续多个 `->` 报 `molang.parse` 错误（显式括号分组允许）。
- **二元条件赋值分支**：`cond ? v.x = 1;`（含 `+=` 等复合赋值及 `:` 右侧赋值）通过 `parseBranchValue` 解析为 `ExprKind::Assign`，走正常可赋值语义检查与条件赋值代码生成，不再把 `=` 错配到整个三元表达式上。
- **词法边界**：数字字面量用 `std::stod(s, &consumed)` 校验 `consumed == s.size()` 并要求 `0x` 后至少一位十六进制数字（拒绝 `1e+`、`0x`）；块注释以 `closed` 标记跟踪，文件尾未闭合输出 `molang.lex` Error `unterminated block comment`（带起始行列号）。
- **`luaQuote`**：控制字符（`<0x20` 及 `0x7F`）改用 Lua 三位十进制转义 `\ddd`（如 `0x1F` 后跟 `f` 输出 `\031f`，不会变成歧义的 `\1f`）。
- **Controller 对象键顺序**：默认 `nlohmann::json` 对象按 key 字典序（`std::map`）迭代而非插入顺序。需严格 transition 优先级的请使用数组形式 `[{"s1": "..."}, {"s2": "..."}]`；多键 `transitions` 对象形式会给出 `controller.semantic` 提示警告。`initial_state` 缺失/找不到时的回退顺序显式固定为 `default` → `idle` → 字典序首键，并输出 Warning 明示实际选用的状态。README 原“保序对象”表述已更正。
- **`to-bedrock` 外部贴图路径约束**：非 `data:` 内嵌的外部贴图路径（`source` 相对路径或 `relative_path`）默认统一限制在 `options.sourceDir` 内——拒绝绝对/盘符路径与 `..` 逃逸，并用 `isPathWithin`（组件级比较 + `weakly_canonical` 解析符号链接）拦截符号链接逃逸；违规产生 `to_bedrock.path` Error 使转换失败、不读取也不输出外部图片。确需引用外部贴图时，库侧显式设置 `BedrockExportOptions::allowExternalTextures = true` 或 CLI 传 `--allow-external-textures`。

- 内置 `hold_mainhand`/`hold_offhand` 控制器合成：对齐 YSM `PlayerControllerCollection`（官方在代码里固定注册这两个控制器，不要求写入 `ysm.json` 的 `animation_controllers`）与 `ConditionalHold` 匹配优先级（精确物品 ID `$` > 标签 `#` > 内建分类/UseAnim `:`，跳过 `none`），仅在动画未被已有 JSON 控制器引用且模型不存在同名控制器时合成；`blend_transition=0.1`，状态转换严格按优先级分层避免直接跳变空窗，槽位优先级沿用 `controller.cpp` 预留的 `hold` = 5000（高于 `pre_parallel` 的 1000 从而稳定抬出被默认隐藏的自定义武器网格，低于 `swing` 的 8000 让位给攻击动作）。

