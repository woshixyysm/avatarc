# Verified Figura Lua API Reference (checked against `D:\figura\Figura` source)

These entries were checked against Figura's Java implementation. When in doubt, re-open the cited Java file — do not guess method names from other mods (YSM, GeckoLib) or generic Lua libraries.

## 1. `Animation` — `common/src/main/java/org/figuramc/figura/animation/Animation.java`

- `AnimationAPI.java` provides the global `animations`: `animations[modelName][animName]` returns an `Animation`; `animations:getAnimations()` returns a Java `List<Animation>` (iterate with `for _, a in ipairs(animations:getAnimations())` — LuaJ bridges Java List iteration via `ipairs`); `animations:getPlaying(includeHolding)`; `animations:stopAll()`.
- Lua-facing `Animation` whitelisted methods (setters return `self` for chaining unless noted):
  - Playback: `play()`, `pause()`, `stop()`, `restart()`, `setPlaying(bool)` (alias `playing`), `isPlaying()`, `isPaused()`, `isStopped()`, `isHolding()`, `getPlayState()` → `"PLAYING"` | `"STOPPED"` | `"PAUSED"` | `"HOLDING"`.
  - `play()` switch: if state is PLAYING or HOLDING (`default -> {return this;}`), it returns immediately without rewinding. `restart()` resets time and plays.
  - Blend & timing: `getBlend()` / `setBlend(float)` (alias `blend`), `getTime()` / `setTime(float)` (`time`), `getLength()` / `setLength(float)` (`length`), `getOffset()` / `setOffset(float)` (`offset`), `getSpeed()` / `setSpeed(Float)` (`speed`; negative speed plays in reverse).
  - Loop: `getLoop()` / `setLoop(String)` (`loop`) — accepted values `"LOOP"`, `"ONCE"`, `"HOLD"` (case-insensitive input; invalid string raises LuaError).
  - Priority & override: `getPriority()` / `setPriority(int)` (`priority`), `setOverride(bool)` (`override`) plus `setOverrideRot(bool)` / `setOverridePos(bool)` / `setOverrideScale(bool)` (when true, vanilla pos/rot/scale transforms are overridden rather than merged).
  - Misc: `getName()` (also `anim.name` via `__index`), `newCode(float time, String data)` (instruction keyframe alias `code`).
- **Confirmed absent:** `setFade`, `fade`, `fadeIn`, `fadeOut`, or duration parameters on `setBlend`. `setBlend` immediately sets the keyframe blend weight (used by `AnimationPlayer` interpolation weight), so crossfades must be animated by your own short scheduler.

## 2. `models` — `FiguraModelPart.java` and `Avatar.java`

- `Avatar` sets global `models` directly to `renderer.root` (`FiguraModelPart`). `part[childName]` (`__index`) searches direct children by exact `name` and caches.
- `getChildren()` returns a Lua table map (`{[childName] = FiguraModelPart}`), so iterate with `pairs`, not `ipairs`.
- Transform getters/setters (`vec` can be `FiguraVec3` or numbers for 3-axis setters):
  - `getPos` / `setPos` (`pos`), `getRot` / `setRot` (`rot`), `getOffsetRot` / `setOffsetRot` (`offsetRot`), `getScale` / `setScale` (`scale`), `getOffsetScale` / `setOffsetScale` (`offsetScale`), `getPivot` / `setPivot` (`pivot`), `getOffsetPivot` / `setOffsetPivot` (`offsetPivot`).
  - Read-only combined channels: `getAnimPos`, `getAnimRot`, `getAnimScale` (animation keyframe targets); `getTruePos`, `getTrueRot`, `getTrueScale` (final accumulated values); `getTruePivot()`.
  - `getVisible()` / `setVisible(bool)` (`visible`), `getParentType()` / `setParentType(String)` (`parentType`), `getParent()`, `getName()`, `getChildren()`.
  - Render hooks: `setPreRender(LuaFunction)`, `setMidRender`, `setPostRender` (also assignable as `part.preRender = fn`).
  - Matrix hooks: `getPositionMatrix()` → `FiguraMat4`, `setMatrix(mat4)` (`matrix`).
- FiguraMat4 chain methods used by generated code: `copy()`, `reset()`, `translate(x,y,z)`, `scale(x,y,z)`, `multiply(other)`.
- `ParentType.java`:
  - Valid names include `None`, `Model`, `Head`, `Body`, `LeftArm`, `RightArm`, `LeftLeg`, `RightLeg`, `LeftItemPivot`, `RightItemPivot`, `LeftSpyglassPivot`, `Camera`, `World`, `Hud`, plus armor/cape/elytra pivots. `ParentType.get(name)` matches `name.startsWith(parentType.name())` (or alias prefix).
  - `BlockbenchCommonTypes.parseParent` sets a group's initial `ParentType` from **the group name itself** when the `.bbmodel` is imported. Therefore groups named `Head`, `LeftArm`, `RightArm`, `RightItemPivot` automatically get those ParentTypes.
  - Item pivot types have `isPivot = true`: they act as matrix hooks for rendering held items, not normal cube-rendering body groups.
  - `applyVanillaTransforms` merges vanilla pos/rot/scale into offset channels unless animation override flags (`setOverrideRot` etc.) are set. Animation tracks drive `animPos`/`animRot`/`animScale`, distinct from user `setPos`/`setRot`/`setScale`.
- `Avatar:firstPersonRender` (`Avatar.java` lines ~653–683): first-person passes filter parts by `PartFilterScheme.LEFT_ARM`/`RIGHT_ARM` with `ignoreVanillaVisibility = true` (so `vanilla_model.LEFT_ARM:setVisible(false)` does NOT hide custom first-person arms). Configs `ALLOW_FP_HANDS` and `FIRST_PERSON_MATRICES` affect FP hand matrix/rotation application.

## 3. `vanilla_model` — `VanillaModelAPI.java` / `VanillaPart.java` / `VanillaGroupPart.java`

- Fields: `HEAD`, `BODY`, `LEFT_ARM`, `RIGHT_ARM`, `LEFT_LEG`, `RIGHT_LEG`, `HAT`, `JACKET`, `LEFT_SLEEVE`, `RIGHT_SLEEVE`, `LEFT_PANTS`, `RIGHT_PANTS`, groups `PLAYER`, `ALL`, `OUTER_LAYER`, `ARMOR`, `CAPE`, `ELYTRA`, `HELD_ITEMS`, and held item parts `LEFT_ITEM` (`ParentType.LeftArm`), `RIGHT_ITEM` (`ParentType.RightArm`). Case-insensitive field access via `__index`.
- `setVisible(Boolean)` / `getVisible()` (alias `visible`): passing `nil` restores the part's default visibility rule. `setPos`, `setRot`, `setOffsetRot`, `setScale`, `setOffsetScale` exist on vanilla parts too.

## 4. `events` — `EventsAPI.java`, `Avatar.java`, `ParentType`/`EntityRenderMode.java`

- Built-in event fields: `entity_init`, `tick`, `world_tick`, `render`, `post_render`, `world_render`, `post_world_render`, `chat_send_message`, `chat_receive_message`, `skull_render`, `mouse_scroll`, `mouse_move`, `mouse_press`, `key_press`, `char_typed`, `use_item`, `arrow_render`, `trident_render`, `item_render`, `on_play_sound`, `resource_reload`, `totem`, `damage`.
- `EventsAPI.__newindex` (`event:register(func, nil)`) **registers/adds** a listener. Repeated `function events.tick() ... end` assignments stack multiple listeners on the same event object. `:register(fn, name)` is the explicit named-listener form.
- `events.render` arguments (`Avatar.java` line ~389): `(delta, context, matrix)`:
  - `delta`: partial tick float (0..1)
  - `context`: string `renderMode.name()` — `EntityRenderMode` values include `RENDER`, `FIRST_PERSON`, `FIRST_PERSON_WORLD` (plus other modes such as `OTHER` outside render pass)
  - `matrix`: `FiguraMat4` pose matrix.
- `world_render(delta)` fires every frame (including first person when the third-person avatar body is not rendered); `render` only fires for avatar render passes.
- `events.first_person_render` **does not exist**.

## 5. `player` / `host` / `renderer` — Entity, LivingEntity, Player, Viewer, Renderer API Java files

- `player:isLoaded()` guard: required before other entity calls when entity might not exist.
- Verified `player` methods (`EntityAPI.java`, `LivingEntityAPI.java`, `PlayerAPI.java`):
  - Booleans: `isMoving(ignoreY)`, `isOnGround`, `isSneaking`, `isSprinting`, `isCrouching`, `isInWater`, `isUnderwater`, `isInLava` (`EntityAPI.java` ~line 254), `isOnFire` (`EntityAPI.java` ~line 385), `isFalling`, `isAlive`, `isUsingItem`, `isBlocking`, `isGliding`, `isVisuallySwimming`, `isClimbing`, `isSwingingArm`, `isFishing`. (`isSleeping` and `isPassenger` are NOT declared — use `getPose() == "SLEEPING"` and `getVehicle() ~= nil`.)
  - `riptideSpinning()` — exact method name for riptide spin (`LivingEntityAPI` ~line 225; doc key `living_entity.riptide_spinning`). `isRiptide` does not exist.
  - Numeric/value getters: `getVelocity()` → `FiguraVec3` (`:length()` works), `getPos(delta)`, `getRot(delta)` (`FiguraVec2` `.x` pitch `.y` yaw), `getBodyYaw(delta)`, `getPose()` (returns `entity.getPose().toString()`, documented strings: `"STANDING"`, `"FALL_FLYING"`, `"SLEEPING"`, `"SWIMMING"`, `"SPIN_ATTACK"`, `"CROUCHING"`, `"LONG_JUMPING"`, `"DYING"`), `getSwingTime()`, `getFood()`, `getHealth()`.
  - Vehicle: `getVehicle()` returns wrapped entity or nil (`isPassenger` is not a whitelisted method). `isSleeping` is not declared either — use `getPose() == "SLEEPING"`.
  - Inventory/items: `getItem(1..6)` (1 mainhand, 2 offhand, 3 feet, 4 legs, 5 chest, 6 head), `getHeldItem(false)` = mainhand and `getHeldItem(true)` = offhand (`LivingEntityAPI.java` line ~54). Returns `ItemStackAPI` with field `.id` (`stack.id`) and method `:getID()`. `getMainHandStack` / `getOffhandStack` do **not** exist.
  - `getActiveItem()`, `getActiveHand()`, `getNbt()` (table; creative flight at `nbt.abilities.flying`).
- Host / viewer / renderer:
  - `host:isFlying()` — `ViewerAPI` method on `host`, not on `player`.
  - `renderer:isFirstPerson()` (`RendererAPI.java` line ~213) and `host:isFirstPerson()` — first-person camera check.

## 6. Action wheel (`ActionWheelAPI.java`, `Page.java`)

- `action_wheel:newPage(titleOptional)`, `page:newAction(indexOptional)` (or `action_wheel:newAction()`), `action_wheel:setPage(pageOrTitle)`, `action_wheel:getCurrentPage()`.
- Action methods: `setTitle`, `setItem`, `setOnLeftClick(fn)`, `setOnRightClick(fn)`. Existing avatarc wheel output already uses native APIs — mostly wrap callback references cleanly and localize callback helpers instead of mutating `_G` broadly.

## 7. Figura `scripts/math.lua` builtins (present in game, absent in bare LuaJ until mocked)

- `math.clamp(val, min, max)`, `math.lerp(a, b, t)`, `math.round(arg)`, `math.map(value, min1, max1, min2, max2)`, `math.shortAngle(a, b)`, `math.lerpAngle(a, b, t)`, `math.sign(x)`, and global `vec` (`vectors.vec`).
- Bare LuaJ's `JsePlatform.standardGlobals()` only has standard Lua `math.*` — always define `math.clamp`/`lerp`/etc. in offline LuaJ harnesses.
