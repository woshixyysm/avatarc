# Audit & Iteration History (Archived)

This file archives the detailed round-by-round implementation and security-audit notes that previously accumulated in `README.md`. They are historical records, not a specification of the current stable interface. For current behavior see [cli.md](cli.md), [architecture.md](architecture.md), and [testing.md](testing.md).

---

## 本轮新增与微调（2027-01-01）

- **修复蹲下同时跳跃动画打架（对齐 YSM 官方语义）**：
  - YSM `EntityBuiltins` 的 `query.is_sneaking`（以及 `is_sneak`）定义为 `entity.onGround() && entity.getPose() == Pose.CROUCHING`。此前映射到 Figura 的 `player:isSneaking()`（Minecraft `isDiscrete()`，空中按住 Shift 仍为 true），导致起跳后潜行条件仍为真、与跳跃轨道叠加。现改为基于 `player:isOnGround()` 和 `player:isCrouching()`（含 `player:isLoaded()` 守卫）。
  - `C.sneak/sneaking` 分类同样改用 `player:isCrouching()`，起跳后只选 `jump`。
  - 合成 `player.main` 状态机按 YSM `PlayerMainPredicate` + `AnimationRegister` 的优先级顺序（`death, swim, climb, climbing, fly, elytra_fly, swim_stand, jump, sneak, sneaking, run, walk, idle`）在状态间**直接互斥切换**（每状态列出其余状态的 `ctrl.<name>` 条件，单选表保证只命中一个），去掉原先必须经过空 `transfer` 中枢中转 1 tick 的做法（原做法切换帧会清空骨骼动画露出绑定姿势）。
- **转换 Bedrock `timeline` 脚本**：原先未转换的 `timeline` 关键帧脚本现在编译为 Lua 语句并写入 `.bbmodel` 的 `effects` 动画器（`channel: "timeline"`，Figura 转成 `Animation:newCode` 按时序执行）。同一时间戳的多条脚本合并为**同一个 Lua chunk**（Figura `codeFrames` 是按 `float time` 为键的 Map，同刻多条会互相覆盖），并内嵌 `local v = _G.v or {}; local t = {}; local __fn = _G.__fn or {}` 安全绑定。这修复了 `swing:sword` 的 `v.swing_sword=1` 无法触发连击状态机、以及重置/手势类 extra 动画里设置 `v.*` 表情或姿势变量无效的问题。无法编译的脚本（如未支持的 `ysm.particle`）或 `/` 命令降级为 warning 跳过，确保写入的 Lua chunk 可安全编译与执行。
- **extra 挥手/动作播放按钮**：`HOLD`（`hold_on_last_frame`）动画到达末尾后处于 `HOLDING`，Figura 的 `isPlaying()` 对其返回 `false`。原先按钮用 `isPlaying()` 判断，导致停住后再点不是停止而是重播、模型卡在末尾姿势。现改为 `not a:isStopped()` 判断切换停止，并支持**右键点击直接停止当前 extra**；`playing_extra_animation` 在 PLAYING/HOLDING 期间均返回 1。`resolveExtra` 增加可选标签名回退。
- **游泳根俯仰**：移除 `alignSwimRootPitch` 覆写（它把作者设定的 `Root` 72.5° 俯仰强改为 90°，还会因无父骨骼包含脚本骨 `molang` 而覆盖其 X 轴 `v.bv=...` 变量赋值），保留源模型游泳动画原始轨道。
- **零厚度面片与几何规范化**（参考对 `MinecraftPersonaPackBuilder` 的逆向）：
  - 零厚度轴对应的 4 个零宽侧面省略；共面的两侧面都存在时仅保留单张规范面（`east`/`up`/`north`），避免共面闪烁与半透明重复叠加。
  - cube `from`/`to` 逐轴保证 `from <= to`；继承骨级 `inflate` 与 `mirror`（盒式 UV mirror 直接烘入面 UV 端点）。
- **新增反向导出子命令**：`to-bedrock`（别名 `figura2ysm`、`bb2bedrock`），将 `.bbmodel` 转回旧基岩/YSM 几何并提取内嵌 PNG 贴图：
  - 默认按微软 `geometry:1.12.0` schema 输出（`minecraft:geometry`、`description`、逐面 `{uv, uv_size}` 保留负 `uv_size`）到 `<out>/main.json` 与 `<out>/textures/*.png`（`-o` 以 `.json` 结尾时直接写该文件，贴图写到同级 `textures/`）。JSON 紧凑输出。
  - **旋转默认提到子骨骼组**（对应“旧基岩块不能旋转但套个组就能旋转”的现象）：非零旋转方块的 `rotation`/`pivot` 从方块剥离，挂到新建子骨骼 `<骨名>__cube_<序号>`（`parent` 为原骨，`pivot` 取方块原 pivot，`rotation` 取方块原旋转，方块 `origin`/`size` 不变）。可用 `--keep-cube-rotation` 关闭。旋转方块很多的模型导出的骨骼数会明显增加。
  - `--legacy`（或 `--format-version 1.11.0`）输出参考工具 Persona 皮肤包使用的旧基岩格式：`{"format_version":"1.11.0", "<identifier>": {"identifier","texturewidth","textureheight","visible_bounds_*","bones"}}`（小写 `texturewidth`、顶层以几何标识符为键）。
  - 微软 geometry schema 仅定义立方体，遇到 `mesh` 元素给出 warning 跳过。

> Note: the detailed skin-pack / Persona / poly_mesh sections and the security & atomic-output sections previously located here have been moved to [formats.md](formats.md) and [architecture.md](architecture.md) for easier reference.

## 第 3 轮审查修复（查询注册表统一、控制器属性明示、Scene IR 类型层与边界加固，2027-01-01）

- **QueryLayer 单一 builtin 注册表**：`isKnown()` 与 `supportedQueries()` 统一由同一 `builtinRegistry()`（`simpleQueries()` 与扩展内建查询的并集）派生，不再维护多份独立清单。补入 `get_body_yaw` 并修正原 `resolveIdentifier()` 对 `query.*` 的非空兜底提前 return 导致 `resolveCall()` 中 `get_body_yaw()` 映射成为死代码的问题：0 参数 `query.get_body_yaw()` / 裸标识符及 `query.get_body_yaw(delta)` 均映射为带 `player:isLoaded()` 守卫的 `player:getBodyYaw(...)`，严格查询模式下可正常识别与编译。
- **`blend_via_shortest_path` 不再静默忽略**：`AnimationController::toIr()` 保留各状态 `blend_via_shortest_path` 字段；解析到 `true` 时按控制器合并发出 `controller.semantic` Warning，明确说明 Figura `Animation` API 无 shortest-path 标志、实际采用线性通道混合（Bedrock 兼容字段语义如实告知，不伪造后端能力）。
- **Scene IR 渐进类型层**：在保留 `Bundle` 作为多格式桥接载体的前提下新增类型化语义摘要结构 `TypedBone`/`TypedMesh`/`TypedMaterial`/`TypedAnimation`/`TypedController`/`TypedScene` 与 `extractTypedScene(const Bundle&)`（支持 `minecraft:geometry`、顶层几何包装与含 `bones` 的单几何对象、`cubes` 与 `poly_mesh` 网格统计、贴图尺寸/内嵌标记、main/extra 动画轨道与循环模式、`controllersDoc` 控制器摘要），`Bundle` 尾部新增可选 `controllersDoc` 字段。
- **ZIP 单缓冲流式解压消除双份峰值**：`readZipAllFilesSafe` 改为预分配目标大小的单个 `std::vector`，通过 miniz `mz_zip_reader_extract_to_callback` 与写入回调（校验偏移连续性、拒绝越界写入并追踪实际写入末尾）直接写入目标内存后 move 进结果表，去掉原先 `mz_zip_reader_extract_to_heap` + `vector` 构造的二次缓冲与复制；峰值受 `maxTotalUncompBytes` 严格约束，`ZipLimits` 可按需传入收紧。
- **Persona SkinPack 图像尺寸与 UV 溢出边界**：显式限制轴向跨度（`kMaxAxisSpan=2048`）、单面 patch 边长（`kMaxPatchDim=8192`）与像素预算（`kMaxPatchPixels=16M`，RGBA 上限 64 MiB）、逻辑方形图集边长上限（`kMaxAtlasDim=8192`，`--max-atlas` 传入超大值也受此硬顶约束）。`cropFace` 在任何 double→int 强转与像素分配前校验 `isfinite`、缩放比例范围、UV 尺寸与坐标范围、patch 像素预算并用 `try/catch` 兜底分配失败；`quantizeAxis`/`uvSpanVal` 对非有限数与极端值做截断保护。


## 第 4 轮审查修复（数值语义、fail-closed 路径与符号链接、完整 Scene IR 重构、project.cpp 拆分，2027-01-01）

- **Elastic easing 数值语义修正**：此前 `ease_in_elastic` 误用了 Penner **ease-out** 公式（`1 - 2^(-10x)*sin(...)`），导致 `in`/`out`/`in_out` 三态曲线全部颠倒且 `t=1` 不精确。现改为标准 ease-in 基函数 `-2^(10(x-1)) * sin((10x-0.75) * 2pi/3)`，并显式固定 `t=0 → 0`、`t=1 → 1`；`out`/`in_out` 经统一翻转组合得到正确的 `2^(-10x)*sin(...)+1` 形态，保留 elastic 应有的过冲振荡与输入 `[0,1]` 截断。
- **`die_roll_integer` / `rolli`（及连续 `die_roll`/`roll`）区间规范化**：参数只 `tonumber` 求值一次；拒绝 NaN（返回 0）、`count<=0` 返回 0、上限 1024 次；整数区间 `floor` 后若 `lo > hi` 自动交换，单点区间（`lo == hi`）直接返回 `cnt*lo` 不再调用 `math.random`，区间端点夹到 `±1073741823`（`±2^30` 内）避免 Lua 5.2/LuaJ `interval is empty` 或随机宽度溢出。连续骰子同样交换反向上下界、避免相等区间随机误差。
- **路径安全 fail-closed 与符号链接统一包含**：`path_safety.hpp` 新增 `canonicalPathStrict` / `containedCanonicalPath` 与共享相对路径策略 `isSafeRelativeResourcePath`；`weakly_canonical` 任何错误一律返回拒绝（删除原先回退到 `absolute().lexically_normal()` 的非 fail-closed 分支），调用方打开返回的规范路径以收窄 TOCTOU 窗口。`project.cpp` 的 `resolveManifestPath`、legacy `main.json`/`*animation*.json`/`*controller*.json`/`.png` 回退扫描、`ysm.json` 读取、`function_path` 目录及每个 `.molang` 文件入口全部经过规范路径包含校验；显式声明的 `function_path` 目录不存在、目录内符号链接逃逸或文件不可读/读取 I/O 错误现在产生 `project.path`/`project.io` Error 并终止（不再静默跳过或把不可读文件当空字符串编译）。`to_bedrock` 在 `sourceDir` 为空时不再回退到进程 CWD（默认产生 `to_bedrock.path` Error），外部贴图打开前做规范路径包含检查；`model_convert` 明确将 `.bbmodel` 所在目录设为 `sourceDir`；`figura2ysm` 侧车 `ysm_preserve.json` 也走包含检查，`writeYsmProjectFiles` 写盘前预检全部相对路径拒绝 `..`/绝对路径逃逸（防 zip-slip 式写出）。
- **Figura → YSM timeline / Lua 提取能力边界诊断**：新增 `Severity::Warning`（不影响 `r.ok()` 与退出码，原有 timeline 原样透传保持兼容）分级明确告知：
  - `figura2ysm.lua`：检测到头像包含 `main.lua` 等 Lua 脚本文件时说明通用 Figura Lua（`events.tick`、程序化补间、`animations:play` 状态机）不会被转译，只转换 bbmodel 关键帧与 timeline 通道；
  - `figura2ysm.keyframe`：原先被静默跳过的非数值/Molang 表达式 `position`/`rotation`/`scale` 关键帧及非 bone 动画器现在计数并告警（最多 8 条逐动画详情 + 1 条总数汇总，说明仅有数值字面量可转换、曲线插值按线性近似）；
  - `figura2ysm.timeline`：说明复制进 YSM timeline 的脚本是按 **Molang** 求值而非 Lua（统计非 `set*` 与 Lua 风格脚本数并附单行示例）；说明 `set*()` 可见性映射的子集语法限制、0 匹配/多义匹配统计、以及合成 `scale` 轨道会替换同名骨骼已有 scale 通道；原先被静默吞掉的非法 `--hide-bones` 正则表示式现在发出警告；启发式 `INSTRUMENTS/notes` 音乐解码合成及启发式 idle/walk/run 补全也会显式提示。新增 CLI `--no-synth-motion`（`figura2ysm` / `f2y`）关闭启发式 `idle`/`walk`/`run` 动作合成。
- **真 LuaJ 数值语义测试工具（防字符串断言漏检）**：新增可复用工具 `tools/LuaSemRunner.java` 与 `tools/check_numeric_semantics.py`——通过 `avatarc molang` 真实编译表达式，再用 Java 编译运行器调用 Figura 的 LuaJ `JsePlatform.standardGlobals()` 执行，Python 独立参考公式逐点比对 10 种缓动 × `in`/`out`/`in_out` 共 570 个采样点（实测最大误差 `0.0`），并在真 Lua 里断言 `die_roll_integer` 反向区间、退化 floor 区间、零/负次数、NaN 参数与 `1e30/-1e30` 超大上下界不抛错且范围合法。CTest 同时保留结构回归断言。
- **完整 Scene IR 重构（替代 Bedrock JSON 容器）**：`scene_ir.hpp` 中原先以 `geometry`/`mainAnimDoc`/`extraAnimDoc` 等 Bedrock JSON 字段为主体的 `Bundle` 已被格式中立的 `scene_ir::Scene` 完全替代（`Bundle` 已删除）。核心类型包括 `Material`、`Geometry`/`BoneNode`/`CubeNode`/`UvFace`（显式盒 UV 或逐面 UV/尺寸/旋转/pivot/inflate/mirror 及 `poly_mesh`）、`AnimationClip`/`Channel`/`Keyframe`/`TimelineEvent`（含 `loopMode`、`length`、骨骼轨道 `boneOrder`、静态或时间键关键帧、脚本时间线）、`extraLabels` 与类型化 `ControllerSummary`。Bedrock JSON 只出现在边界适配器 `fromBedrockBridge(...)`（输入）与 `toBedrockGeometryJson`/`toBedrockAnimationTableJson`/`toBedrockAnimationDoc`（输出）中；`writeToYsmProject` 与 `writeToFiguraAvatar` 均直接消费 `const Scene&`（从类型字段序列化边界 JSON），`extractTypedScene` 也直接从类型字段汇总而不再反解 JSON。CPM（×2）、MPM、NBS（×2）、通用模型/Bedrock 转换 6 个生产点与 `mpm_convert.hpp`/`main.cpp` 已全部迁移；往返转换保持 1.12 envelope 与关键帧/loop/timeline 字段无损（有单元测试断言 `toBedrock*(fromBedrockBridge(x)) == x` 及修改 `Scene` 类型字段后重序列化生效）。
- **拆分 `project.cpp`**：由单文件约 80 KB（1443 行）拆为 4 个内聚编译单元 + 内部头 `src/project_internal.hpp`：`project.cpp`（主编排与 avatar Lua 汇总，约 45 KB）、`src/project_paths.cpp`（路径解析/旧版模型动画发现/`loadJsonFile`，约 6 KB）、`src/project_helpers.cpp`（配件骨骼剥离、小写工具、`generateWheelLua` 与写文本助手，约 15 KB）、`src/project_controllers.cpp`（控制器加载/合成/编译与 `.molang` 函数加载，约 15 KB）。`CMakeLists.txt` 已显式登记新源文件。

### 第 4 轮数值语义测试运行方式

```powershell
# 默认自动定位 D:\.minecraft\versions\*\.fabric\processedMods\*luaj*.jar；也可显式指定 --luaj-dir
python tools/check_numeric_semantics.py --avatarc build/avatarc.exe `
  --java D:/java/jdk21/bin/java.exe --javac D:/java/jdk21/bin/javac.exe
```


## 第 5 轮审查修复（FFmpeg 进程安全、Molang 运行时语义与 Struct/类型模型、诊断保真度分级、LuaJ 长时状态机测试，2027-01-01）

- **POSIX FFmpeg 去 shell 化与资源上限（`src/geometry.cpp` `transcodeToPng`）**：
  - POSIX 分支删除 `popen` 拼接单引号 shell 命令的写法，改为 **`posix_spawnp` 直接传 `argv` 数组**（`posix_spawn_file_actions` 仅 `dup2` stdout 到管道并关闭多余 fd），路径中的单引号、空格、`$`、反引号等只是普通参数字节，绝不被 shell 解释（仓库 `path_safety` 仍允许含单引号的合法文件名）。
  - 进程读取使用非阻塞管道 + `poll()` 分片等待（分片 ≤200 ms），总墙钟超时 **20 s**、超时收尾宽限 **5 s**，PNG stdout 输出硬顶 **64 MiB**（追加前先检查上限），超限或超时执行 `SIGKILL` + 阻塞 `waitpid` 回收并返回空结果，严格检查 `WIFEXITED`/`WEXITSTATUS` 与 PNG 头。
  - Windows 保持 `CreateProcessW` 进程 API，并同样补上了 **64 MiB stdout 上限**（超出即 `TerminateProcess`）与 **20 s 有界等待 + 超时强杀回收**（替换原先 `INFINITE` 等待）。说明：本开发机为 Windows，POSIX 分支按 POSIX API 语义静态复核并通过共享常量逻辑审查，未在本机执行 Linux 二进制。

- **Molang `->` 真实短路、降级告警与 strict 拒绝**：
  - 旧代码 `(left and right or 0)` 因 Lua 中数字 `0` 为 truthy，`v.missing`（读作 0）仍会执行右侧表达式。现生成 IIFE 单次求值左值：`local __lhs = (left); if type(__lhs) ~= "number" or __lhs == 0 then return 0 end; return (right) or 0`，左值 `nil`/`0`/`false`/非数字一律**短路返回 0 且不执行右侧**（已在 LuaJ 用带副作用的右侧赋值实测确认右式完全未运行）。
  - 非 strict 模式每次 Molang 编译最多发出 1 条 `molang.semantic` Warning 说明 Actor Reference 降级到当前实体上下文（`fidelity=Approximate`）；`SemanticOptions::strictMolang = true`（控制器 `--strict-molang`、几何 strict、项目 strict 已接线）升级为 `Error` 拒绝编译。`avatarc molang` 也新增了 `--strict-molang` 开关。

- **数组索引环绕、索引赋值与 `for_each` 顺序**：
  - `ExprKind::Index`（普通表与数组）统一为 Lua 序列规则：对索引 `math.floor(tonumber(idx) or 0)`，`idx < 0` 钳制为 `0`；长度 `n = #arr > 0` 时按 `i % n` **正向环绕**（长度 4 时索引 `4` 取第 0 个元素）；空数组或非 table 基对象安全返回 `0`，稀疏数组洞位读取返回 `0` 且结果确定。`args[idx]` 原有参数表索引行为保留。对数组元素的赋值（含 `=` 与复合赋值）使用**完全相同的归一化下标**，同样环绕写入。
  - `for_each` 改为 **`ipairs(__arr)`** 按 1..n 确定性升序迭代（非 table 输入视为空表安全跳过，不再 `ipairs`/`pairs` 报错），循环变量赋值对普通变量、嵌套 Struct 字段与 `Index` 统一走安全左值写入。数组契约定义为**稠密 1-based Lua 序列**（稀疏表长度遵循 Lua `#` 边界语义，空洞项读作 0）。

- **显式 Molang 值类型分类与嵌套 Struct 模型**：
  - 在 `molang.hpp` 定义 `MolangValueType { Number, Boolean, String, Array, Struct, ActorRef, ResourceRef, Unknown }` 与 `classifyExprType(const ExprPtr&)`（静态尽力推断；Molang 的 `v.*`/`t.*` 变量本身是动态类型）。Figura Lua 表示契约明确写入头文件与 README：
    - `Number`/`Boolean`：Lua 数字（布尔为 0/1，真值判断 `~= 0`）；`String` 与降级后的 `Resource Reference`：Lua 字符串资源标识；`Array`：稠密 Lua 表序列；`ActorRef`：降级为数值句柄/ID（0 表示空引用）；`Struct`：小写键 Lua 表。
  - `v.location.x` / `t.a.b` 不再拼成扁平键 `v["location.x"]`，而是**嵌套表路径** `v["location"]["x"]`：读取时逐级 `type(...) == "table"` 检查，中间非表或末级 `nil` 安全返回 `0`（`(非表).成员` 的 `ExprKind::Member` 也做同样保护）；写入时**自动创建中间表**（auto-vivify），支持多层链式写入 `v.a.b.c`。
  - 变量 `=` 赋值对表值执行**浅拷贝值语义**：`v.other = v.location` 后修改 `v.other.z` 不会反向污染 `v.location`（已在 LuaJ 实测断言）。字面量/纯算术赋值的语句仍输出干净的 `v["x"] = 1` 形式；`geometry.cpp` 的 timeline“循环脚本保护”由原先 `find(" for ")` 子串判断改为**扫描 AST 中的 `loop`/`for_each` 调用**，避免把内部表拷贝循环误判为用户循环而丢掉整段 timeline 脚本。

- **诊断结果四档保真度结构（`ConversionFidelity`）**：
  - `common.hpp` 新增 `enum class ConversionFidelity { Exact, Preserved, Approximate, Lossy }` 与 `Diagnostic::fidelity` 字段（默认 `Exact`，向后兼容既有聚合初始化）及 `applyConversionFidelityTags`（幂等归类）。非 `Exact` 诊断在 `format()` 尾部追加 `[fidelity=preserved|approximate|lossy]`。
  - 当前映射：`figura2ysm.keyframe`（表达式关键帧丢失）、`figura2ysm.lua`（Lua 逻辑未转译）、被丢弃/跳过的 `animation.timeline` 脚本、`to_bedrock` 缺失未导出贴图标记为 `Lossy`；`figura2ysm.timeline` 的近似映射/透传、启发式动作与音乐合成、`->` 降级标记为 `Approximate`；依赖 `preserve` sidecar/清单恢复相关的提示标记为 `Preserved`。库侧在各转换器返回点与 `compileMolang` 返回前统一打标，测试与外部调用直接读取 `d.fidelity` 枚举。

### 第 5 轮新增 LuaJ 真实运行验证

```powershell
# 数值曲线 + die_roll 区间 + ->/Index/for_each/Struct 运行时语义（共 570 曲线点 + 全套运行时断言）
python tools/check_numeric_semantics.py --avatarc build/avatarc.exe `
  --java D:/java/jdk21/bin/java.exe --javac D:/java/jdk21/bin/javac.exe

# 真实 LuaJ + Figura 行为 mock 下的控制器长时状态机测试（7160 帧，5 个阶段）
python tools/check_controller_runtime.py --avatarc build/avatarc.exe `
  --java D:/java/jdk21/bin/java.exe --javac D:/java/jdk21/bin/javac.exe
```

- 控制器长时测试断言全部 blend 为有限数且处于 `[0,1]`，覆盖：6000 帧随机/淡入淡出中途跳转；ONCE 进入 HOLD 后 200 帧内零重启；跨控制器共享句柄顺序交接（交接后句柄由新控制器持有且不被旧淡出停掉）；引用不存在动画句柄（`nil`）的状态进入与恢复；最终稳定收敛回 idle/off 且旧动画停止或 blend 归零。本机实跑输出 `CONTROLLER_RUNTIME_OK` 与 `MOLANG_RT_OK`。

### 第 6 轮健壮性与运行时归属审计修复

- **Windows FFmpeg 转码超时与字节顶实效**：旧 `PeekNamedPipe` + 15 ms 睡眠轮询每次只取约 5 KiB，实测吞吐仅约 0.45 MB/s，64 MiB 上限永远触不到。现改为**独立读取线程阻塞 `ReadFile`（256 KiB 块，64 MiB 硬顶超限即退出）+ 主线程有界等待线程句柄（20 s）**：超时先 `TerminateProcess` 子进程解除管道阻塞再有界回收读取线程，确认线程退出后才访问输出缓冲并关闭句柄；非零退出码、非 PNG 魔数、超时或超字节顶一律判失败。假 `ffmpeg` 实测：静默卡死 20.05 s 内强杀失败，131 MiB 字节洪泛 0.28 s 内触顶拒绝，含单引号贴图路径原样作为独立 `argv` 传递、无残留子进程。
- **随机/循环参数统一归一化**：共享 `luaIntNormalizeStmt` 先 `tonumber`（NaN 归 0），在 `math.floor` 前夹紧有限范围（`loop` 次数 `0..1024`，`random_integer`/`die_roll_integer` 边界 `±1073741822` 防止 `math.random` 区间溢出），杜绝 `floor(inf)`/NaN 抛错与巨量循环卡死。非平凡赋值语句统一以 `do ... end;` 包裹，修复跟在 `__schedule_fade(...)` 后 Lua 跨行把 `(function()...)` 解析为链式调用导致调用 `nil` 的语法级陷阱。
- **WIC COM 引用计数平衡与像素预算**：`loadPng`/`savePng` 仅在 `CoInitializeEx` 返回 `S_OK`/`S_FALSE` 时配对 `CoUninitialize()`（`RPC_E_CHANGED_MODE` 不多减调用者 STA 计数）。新增 64 MiB 文件输入上限、8192 最大边长、32M 像素（128 MiB RGBA）上限，在任何像素缓冲分配前拦截超大尺寸，失败清空输出图像。
- **控制器边界、脚本组合与跨控制器共享句柄认领**：
  - `blend_transition` 负值/非有限值在解析时归零；零时长淡出立即 `setBlend(0); stop()`。
  - 新增 `__other_active_claim`：其他控制器仍在 `__watch` 中以 `w > 0` 认领同一句柄时，本控制器的淡出不会停掉或改写该句柄；`__sync_slot` 在目标权重 `w > 0` 但句柄被外部停止时自动重启，并在稳定驱动分支每帧重设 `priority` 收回归属。扩展原型实测修复了高优先级控制器离开后共享动画被误停且残留 `prio=8000` 的问题（修复后 `stopped=false, blend=0.7, prio=6000`）。

### 第 6 轮新增验证命令与结果

```powershell
python tools/check_numeric_semantics.py --avatarc build/avatarc.exe   # 输出含 int_norm=INT_NORM_OK
python tools/check_controller_runtime.py --avatarc build/avatarc.exe # 7160 帧长测 + CTRL_EXT_OK（零/负 blend 单帧精确、多条件同真首项优先、on_entry/on_exit 组合计数、跨优先级共享句柄稳定归属）
python tools/check_ffmpeg_safety.py --avatarc build/avatarc.exe      # Windows：FFMPEG_SAFETY_OK，hang 20.05s / spam 0.28s
```

CTest 另含 `testReview6Boundaries`：断言归一化代码生成与负 blend 归零，并在独立 STA 线程中实测预览渲染前后 `CoInitializeEx(MULTITHREADED)` 均返回 `RPC_E_CHANGED_MODE`（且释放自身 STA 后可正常转 MTA），超大 IHDR（500000×500000）贴图干净失败。POSIX 分支仍仅做静态复核（本机为 Windows）。
