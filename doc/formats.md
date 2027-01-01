# Asset Formats, Packaging, and Export Notes

This document describes the on-disk formats produced and consumed by avatarc: Figura avatar directories (`.bbmodel` + `main.lua` + `avatar.json`), multi-model skin-pack arrays and native Persona packaging, Bedrock `1.8.0` `poly_mesh` export, and round-trip preservation metadata.

For command-line flags see [cli.md](cli.md); for compiler internals see [architecture.md](architecture.md). Sections below retain the detailed technical notes from the original README.

## 多模型数组合成基岩皮肤包 + 原生 Persona 打包（2027-01-01）

新增 C++ 原生子命令 `pack-bedrock`（别名 `be-skinpack`、`pack-skinpack`），不依赖 Python：
把一个 JSON 数组里的多个 Figura `.bbmodel`（或含 `main.bbmodel` 的目录）自动转换成 Persona 盒式 UV 几何与重排图集（面网去重、`face-rect` 防串色），合并进**同一个**基岩皮肤包（多个皮肤槽位）。

```powershell
D:\ysm2figura\build\avatarc.exe pack-bedrock --array D:\ysm2figura_out\bedrock_models_array.json -o D:\ysm2figura_out\my_skin_pack --pack-name my_pack --pack-display "我的皮肤包"
# 也可直接命令行传多个 -i：
D:\ysm2figura\build\avatarc.exe pack-bedrock -i D:\ysm2figura_out\露米娅 -i D:\ysm2figura_out\古明地恋 -o D:\ysm2figura_out\my_skin_pack --pack-name my_pack2
```

数组 JSON 支持字符串元素或对象元素：
```json
[
  "D:/models/模型A/main.bbmodel",
  {"input": "D:/models/模型B", "name": "模型B显示名", "strip_bones": ["额外要隐藏的骨骼组"]}
]
```
- 默认采用已实机验证稳定的盒式 UV 面网排布（参考 `convert_persona_box_uv`）；自带的 `render-preview` 子命令可以在不开游戏的情况下用内置软件光栅器预览打包结果（按骨骼层级、旋转、pivot 与贴图 UV 做正交光栅化 + Z-buffer 采样）：
  `avatarc.exe render-preview --pack <皮肤包目录> -o preview.png --yaw -15 --pitch 8`
  默认把 `skins.json` 里所有皮肤横向拼成一张对比图（也可用 `--skin 1` 只渲染指定皮肤，或 `--geometry xxx.json --texture xxx.png` 渲染单份几何），方便离线排查图集/UV/位置问题。
- 图集默认上限 `--max-atlas 128`（基岩 Persona 皮肤槽位实测只吃 128×128 PNG，256×256 会导致该槽位空白）：超过时仅把 PNG 最近邻缩到 128×128，**保留 `uv` 与 `texturewidth/height` 在原图集坐标系**以维持盒式 UV 采样比例。同时自动校正 YSM 模型中混用“绝对/相对父骨”的骨骼 `pivot` 为模型空间绝对坐标（仅处理明显偏离的组骨，不改动 `__cube_` 方块自身精确支点），避免带旋转骨骼把方块甩飞；裁面 UV 会按“源 PNG 像素尺寸 ÷ 几何声明 `texture_width/height`”换算（兼容 1024 UV 分辨率配 2048 贴图的模型）。
- 默认自动剔除 YSM 默认隐藏的 `Gui` 辅助板子树，以及 `pre_parallel` 中数值恒为 `scale=[0,0,0]` 的隐藏道具/变体子树（`--keep-gui` 可保留）；并自动去掉无旋转方块上多余的 `pivot`，避免被全部提成子骨骼导致骨骼数膨胀。每个数组项可用 `strip_bones` 额外去掉指定骨骼组。
- 输出完全对齐官方 Python 工具 `build_stable_persona_pack` 的默认 `stable-persona` 模式（该模式产出的包在基岩实测可驱动全身动作）：`geometry.json` 为 `format_version:"1.11.0"`、带 `visible_bounds_*` 三字段、紧凑 JSON 且末尾带官方签名式 `,}`；`skins.json` 每条皮肤带官方 `animations`（`humanoid_base_pose: animation.rabbit.move`、`move.arms: animation.piglin.move`、`move.legs: animation.phantom.move`，基岩靠这组映射把玩家动作驱动到自定义骨上）及 `type:"free"`、`hide_armor:true`，并写 `texts/en_US.lang`（键 `skin.<包名>.<loc>`）。`--pack-display` 用于 `en_US.lang` 中的包显示名。数组项可选 `persona_bind`（`none` 默认 / `wrap` / `rename`）做骨骼重映射实验，默认保持原骨名（官方工具同样保留 500+ 自定义骨名，无需改成 `leftArm` 或转成 17 骨 `poly_mesh`）。
- 更换 `--pack-name` 会生成新 UUID，避免基岩缓存旧包。



## 1.8.0 `poly_mesh` 导出与 Controller/Molang 严格模式修复（2027-01-01）

- **Bedrock 1.8.0 `poly_mesh` 几何导出**：
  - `to-bedrock --format-version 1.8.0`（或 `--poly-mesh`）：输出顶层 `"<identifier>": {texturewidth, textureheight, bones}` 的 1.8.0 布局；普通 `cube` 与此前跳过的 `mesh` 多边形元素都会转为骨骼上的 `poly_mesh`（`normalized_uvs: true`，`polys` 为 `[positionIndex, normalIndex, uvIndex]` 三元组，positions 为模型空间坐标、UV 按贴图宽高原生归一化），支持 `mesh` 的 `vertices`/`faces.uv` 多边形。
  - `pack-bedrock --format-version 1.8.0`（或 `--poly-mesh`）：Persona 多皮肤包 `geometry.json` 改为 `format_version: "1.8.0"`，每个几何项仅含 `bones`/`texturewidth`/`textureheight`；复用已验证的盒 UV 图集打包结果，将图集 UV 矩形精确换算为 `poly_mesh` 归一化 UV（与 PNG 缩放无关），`pack-bedrock` 产物仍保持官方 `,}` 尾签名。
- **Controller strict 错误传播修复**：`ControllerCompiler` 此前把 `QueryLayer` 的 strict 标志写反（`!strictMolang`），且将所有 Molang 诊断无条件降级为 Warning，导致 `--strict-molang` 下语法错误与未知 `query.*` 仍返回退出码 0。现在 strict 模式保留 `Severity::Error` 并正确向上传播（CLI 返回 1、`compile` 汇总错误），非 strict 模式仍保持宽容降级警告与回退编译。
- **Molang `for_each` LValue 修复**：循环变量赋值此前误用 `emit()`（生成 `(t["item"] or 0) = __val` 的非法 Lua 左值），改为 `emitLValue()`（生成 `t["item"] = __val`）；语义分析新增循环变量可赋值校验（非 `v.`/`t.` 变量如 `query.x` 会报明确的 semantic 错误）。

