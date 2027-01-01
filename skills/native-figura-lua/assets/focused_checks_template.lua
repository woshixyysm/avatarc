-- LuaJ behavioral mock harness for refactored avatarc avatar main.lua.
-- Run via tools/LuaSemRunner.java (JsePlatform.standardGlobals + LuaJ standard libraries).
-- Fill the three placeholders below before running.

local MAIN_LUA_PATH = [[__MAIN_LUA_PATH__]]
local MODEL_BONES = { __MODEL_BONES_LUA__ }     -- e.g. "Head", "Body", "LeftArm", "RightArm", ...
local ANIM_NAMES = { __ANIM_NAMES_LUA__ }       -- e.g. "idle", "walk", "run", ...

-- ---- Figura scripts/math.lua builtins (missing from bare LuaJ) ----
function math.clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi else return v end end
function math.lerp(a, b, t) return a + (b - a) * t end
function math.round(v) return math.floor(v + 0.5) end
function math.map(v, a1, b1, a2, b2) if b1 == a1 then return a2 end return a2 + (v - a1) * (b2 - a2) / (b1 - a1) end
function math.shortAngle(a, b) local d = (b - a) % 360; if d > 180 then d = d - 360 end; return d end
function math.lerpAngle(a, b, t) return a + math.shortAngle(a, b) * t end
function math.sign(v) if v > 0 then return 1 elseif v < 0 then return -1 else return 0 end end

local function makeVec(x, y, z)
  if type(x) == 'table' then x, y, z = x.x or 0, x.y or 0, x.z or 0 end
  local v = { x = x or 0, y = y or 0, z = z or 0 }
  local mt = {
    __index = {
      length = function(s) return math.sqrt(s.x*s.x + s.y*s.y + s.z*s.z) end,
      dot = function(s, o) return s.x*o.x + s.y*o.y + s.z*o.z end,
      normalize = function(s) local l = math.sqrt(s.x*s.x + s.y*s.y + s.z*s.z); if l == 0 then return makeVec(0,0,0) end; return makeVec(s.x/l, s.y/l, s.z/l) end,
    },
    __add = function(a, b) return makeVec(a.x+b.x, a.y+b.y, a.z+b.z) end,
    __sub = function(a, b) return makeVec(a.x-b.x, a.y-b.y, a.z-b.z) end,
    __mul = function(a, b) if type(b) == 'number' then return makeVec(a.x*b, a.y*b, a.z*b) end return makeVec(a.x*b.x, a.y*b.y, a.z*b.z) end,
  }
  return setmetatable(v, mt)
end
vec = function(x, y, z) return makeVec(x or 0, y or x or 0, z or 0) end

-- ---- Matrix mock (chainable) ----
local function newMat()
  local m = {}
  function m:copy() return newMat() end
  function m:reset() return self end
  function m:translate() return self end
  function m:scale() return self end
  function m:multiply() return self end
  return m
end

-- ---- FiguraModelPart mock (direct-child __index + method table) ----
local partList = {}
local PartMethods = {}
local PartMT = {
  __index = function(t, k)
    local m = PartMethods[k]
    if m then return m end
    return t._children[k]
  end,
}
local function setVecField(field, a, b, c)
  if type(a) == 'table' then return makeVec(a.x or 0, a.y or 0, a.z or 0) end
  return makeVec(a or 0, b or a or 0, c or b or 0)
end
function PartMethods:getName() return self._name end
function PartMethods:getChildren() return self._children end
function PartMethods:getParent() return self._parent end
function PartMethods:setParent(p) self._parent = p end
function PartMethods:getParentType() return self._pt end
function PartMethods:setParentType(pt) assert(type(pt) == 'string', 'ParentType must be string'); self._pt = pt end
function PartMethods:getVisible() return self._visible end
function PartMethods:setVisible(v) assert(type(v) == 'boolean', 'setVisible expects boolean'); self._visible = v end
function PartMethods:getPos() return self._pos end
function PartMethods:setPos(a, b, c) self._pos = setVecField('_pos', a, b, c) end
function PartMethods:getRot() return self._rot end
function PartMethods:setRot(a, b, c) self._rot = setVecField('_rot', a, b, c) end
function PartMethods:getOffsetRot() return self._offsetRot end
function PartMethods:setOffsetRot(a, b, c) self._offsetRot = setVecField('_offsetRot', a, b, c) end
function PartMethods:getScale() return self._scale end
function PartMethods:setScale(a, b, c) self._scale = setVecField('_scale', a or 1, b or a or 1, c or b or 1) end
function PartMethods:getOffsetScale() return self._offsetScale end
function PartMethods:setOffsetScale(a, b, c) self._offsetScale = setVecField('_offsetScale', a or 1, b or a or 1, c or b or 1) end
function PartMethods:getPivot() return self._pivot end
function PartMethods:setPivot(a, b, c) self._pivot = setVecField('_pivot', a, b, c) end
function PartMethods:getOffsetPivot() return self._offsetPivot end
function PartMethods:setOffsetPivot(a, b, c) self._offsetPivot = setVecField('_offsetPivot', a, b, c) end
function PartMethods:getAnimPos() return self._pos end
function PartMethods:getAnimRot() return self._rot end
function PartMethods:getAnimScale() return self._scale end
function PartMethods:getTrueRot() return self._rot end
function PartMethods:getTruePos() return self._pos end
function PartMethods:getTrueScale() return self._scale end
function PartMethods:getTruePivot() return self._pivot end
function PartMethods:setPreRender(fn) self._preRender = fn end
function PartMethods:setMidRender(fn) self._midRender = fn end
function PartMethods:setPostRender(fn) self._postRender = fn end
function PartMethods:getPositionMatrix() return newMat() end
function PartMethods:setMatrix(m) self._mat = m end

local function newPart(name, parentType, parent)
  local p = setmetatable({
    _name = name, _pt = parentType or 'Model', _parent = parent, _children = {},
    _pos = makeVec(0,0,0), _rot = makeVec(0,0,0), _offsetRot = makeVec(0,0,0),
    _scale = makeVec(1,1,1), _offsetScale = makeVec(1,1,1), _pivot = makeVec(0,0,0), _offsetPivot = makeVec(0,0,0),
    _visible = true, _mat = newMat(),
  }, PartMT)
  table.insert(partList, p)
  if parent then parent._children[name] = p end
  return p
end

local function autoPT(name)
  for _, prefix in ipairs({'RightItemPivot', 'LeftItemPivot', 'LeftArm', 'RightArm', 'Head', 'Body'}) do
    if name:sub(1, #prefix) == prefix then return prefix end
  end
  return 'Model'
end

models = newPart('root', 'Model', nil)
models.main = newPart('main', 'Model', models)
local modelRoot = models.main
local function addSpec(spec, parent)
  if type(spec) == 'string' then
    if spec ~= 'main' and parent._children[spec] == nil then newPart(spec, autoPT(spec), parent) end
  elseif type(spec) == 'table' then
    local nm = spec.name
    if type(nm) == 'string' then
      local p = parent._children[nm]
      if not p then p = newPart(nm, spec.parentType or autoPT(nm), parent) end
      for _, ch in ipairs(spec.children or {}) do addSpec(ch, p) end
    end
  end
end
for _, entry in ipairs(MODEL_BONES) do addSpec(entry, modelRoot) end

-- ---- Animation mock (faithful play() no-op on PLAYING/HOLDING; strict setBlend) ----
local allAnims = {}
local function newAnim(name)
  local a = { _name = name, _loop = 'LOOP', _blend = 0, _prio = 0, _stopped = true, _holding = false, _time = 0 }
  function a:getName() return self._name end
  function a:setPriority(p) assert(type(p) == 'number'); self._prio = p; return self end
  function a:getPriority() return self._prio end
  function a:getLoop() return self._loop end
  function a:setLoop(l) local u = string.upper(l); assert(u == 'LOOP' or u == 'ONCE' or u == 'HOLD', 'bad loop ' .. tostring(l)); self._loop = u; return self end
  function a:isStopped() return self._stopped end
  function a:isHolding() return self._holding end
  function a:isPlaying() return not self._stopped end
  function a:getPlayState() if self._stopped then return 'STOPPED' elseif self._holding then return 'HOLDING' else return 'PLAYING' end end
  function a:play()
    if self._stopped then self._stopped = false; self._holding = false; self._time = 0 end
    return self -- no-op when already PLAYING or HOLDING (matches Figura)
  end
  function a:restart() self._stopped = false; self._holding = false; self._time = 0; return self end
  function a:stop() self._stopped = true; self._holding = false; self._time = 0; return self end
  function a:pause() self._stopped = false; self._paused = true; return self end
  function a:isPaused() return self._paused == true end
  function a:setBlend(b)
    assert(type(b) == 'number' and b == b and b >= -0.001 and b <= 1.001, 'invalid blend on ' .. self._name .. ': ' .. tostring(b))
    self._blend = math.max(0, math.min(1, b)); return self
  end
  function a:getBlend() return self._blend end
  function a:setSpeed(s) self._speed = s; return self end
  function a:getSpeed() return self._speed or 1 end
  function a:getLength() return self._len or 2 end
  function a:setLength(l) self._len = l; return self end
  function a:getTime() return self._time end
  function a:setTime(t) self._time = t; return self end
  function a:setOffset(o) return self end
  function a:setOverride(b) return self end
  function a:setOverrideRot(b) return self end
  function a:setOverridePos(b) return self end
  function a:setOverrideScale(b) return self end
  table.insert(allAnims, a)
  return a
end

animations = {}
animations.main = {}
for _, name in ipairs(ANIM_NAMES) do
  local a = newAnim(name)
  animations.main[name] = a
  animations.main['main.' .. name] = a
end
if #ANIM_NAMES == 0 then
  local a = newAnim('idle'); animations.main['idle'] = a
end
function animations:getAnimations() return allAnims end
function animations:getPlaying(includeHolding)
  local out = {}
  for _, a in ipairs(allAnims) do if not a:isStopped() and (includeHolding or not a:isHolding()) then table.insert(out, a) end end
  return out
end
function animations:stopAll() for _, a in ipairs(allAnims) do a:stop() end end

-- ---- vanilla_model mock (case-insensitive field lookup) ----
local vanillaParts = {}
local function makeVanPart()
  local v = { _vis = true }
  function v:setVisible(b) assert(b == nil or type(b) == 'boolean', 'vanilla setVisible arg'); self._vis = b end
  function v:getVisible() return self._vis end
  function v:setPos() return self end
  function v:setRot() return self end
  function v:setOffsetRot() return self end
  function v:setScale() return self end
  function v:setOffsetScale() return self end
  return v
end
for _, n in ipairs({'PLAYER','ALL','HEAD','BODY','LEFT_ARM','RIGHT_ARM','LEFT_LEG','RIGHT_LEG','HAT','JACKET','LEFT_SLEEVE','RIGHT_SLEEVE','LEFT_PANTS','RIGHT_PANTS','ARMOR','CAPE','ELYTRA','HELD_ITEMS','LEFT_ITEM','RIGHT_ITEM','OUTER_LAYER'}) do
  vanillaParts[n] = makeVanPart()
end
vanilla_model = setmetatable({}, { __index = function(_, k) return vanillaParts[string.upper(k)] end })

-- ---- events mock (assignment OR :register adds a listener, matching EventsAPI.__newindex) ----
local listeners = {}
local eventProxies = {}
local function addListener(name, fn)
  assert(type(fn) == 'function', 'event listener must be function: ' .. name)
  listeners[name] = listeners[name] or {}
  table.insert(listeners[name], fn)
end
events = setmetatable({}, {
  __index = function(t, k)
    if eventProxies[k] then return eventProxies[k] end
    local proxy = { _name = k }
    function proxy:register(fn, _name) addListener(k, fn); return self end
    function proxy:clear() listeners[k] = {} end
    eventProxies[k] = proxy
    return proxy
  end,
  __newindex = function(_, k, fn) addListener(k, fn) end,
})
local function fire(name, ...)
  local l = listeners[name]
  if l then for i = 1, #l do l[i](...) end end
end

-- ---- player / renderer / host / particles / action_wheel mocks ----
local P = { sneak = false, sprint = false, speed = 0, held = 'minecraft:air', offhand = 'minecraft:air',
            pose = 'STANDING', water = false, fp = false, flying = false, riptide = false, vehicle = nil, fire = false, lava = false }
local function makeStack(id)
  if not id or id == '' then return nil end
  return { id = id, getID = function(self) return self.id end, isEmpty = function(self) return self.id == 'minecraft:air' end }
end
player = {
  isLoaded = function() return true end,
  isSneaking = function() return P.sneak end,
  isCrouching = function() return P.sneak end,
  isSprinting = function() return P.sprint end,
  isOnGround = function() return true end,
  isInWater = function() return P.water end,
  isUnderwater = function() return P.water end,
  isFalling = function() return false end,
  isAlive = function() return true end,
  isUsingItem = function() return false end,
  isBlocking = function() return false end,
  isGliding = function() return false end,
  isVisuallySwimming = function() return P.water end,
  isClimbing = function() return false end,
  isSwingingArm = function() return false end,
  isFishing = function() return false end,
  isOnFire = function() return P.fire == true end,
  isInLava = function() return P.lava == true end,
  riptideSpinning = function() return P.riptide end,
  getVelocity = function() return makeVec(P.speed, 0, P.speed) end,
  getPos = function() return makeVec(0, 64, 0) end,
  getRot = function() return makeVec(10, 30, 0) end,
  getBodyYaw = function() return 30 end,
  getItem = function(a, b) local idx = (a == player) and b or a; if idx == 1 then return makeStack(P.held) elseif idx == 2 then return makeStack(P.offhand) end return makeStack('minecraft:air') end,
  getHeldItem = function(a, b) local off; if a == player then off = b else off = a end; if off == true then return makeStack(P.offhand) else return makeStack(P.held) end end,
  getActiveItem = function() return makeStack(P.held) end,
  getPose = function() return P.pose end,
  getVehicle = function() return P.vehicle end,
  getNbt = function() return { abilities = { flying = P.flying } } end,
  getHealth = function() return 20 end,
  getFood = function() return 20 end,
}
renderer = { isFirstPerson = function() return P.fp end }
host = { isFirstPerson = function() return P.fp end, isFlying = function() return P.flying end }
particles = { newParticle = function() return {} end }
action_wheel = {
  newPage = function() local p = {} ; function p:newAction() local a = {}; function a:setTitle() return self end; function a:setItem() return self end; function a:setOnLeftClick(fn) self._l = fn; return self end; function a:setOnRightClick(fn) self._r = fn; return self end; return a end; return p end,
  setPage = function() end,
  getCurrentPage = function() return nil end,
}
function player:getMainHandStack() error('BUG: player:getMainHandStack does not exist in Figura; use getHeldItem(false)') end
function player:getOffhandStack() error('BUG: player:getOffhandStack does not exist in Figura; use getHeldItem(true)') end
function player:isRiptide() error('BUG: player:isRiptide does not exist in Figura; use riptideSpinning()') end

-- ---- Instrumented focused behavior checks ----
-- Placeholders: __MAIN_LUA_PATH__, __EXPECT_REFACTORED__ (true or false)
-- Run with MODE=baseline expectations on stock main.lua to prove the test is sensitive, then with
-- EXPECT_REFACTORED=true on the edited main.lua to assert the native behaviors.
local MAIN_PATH = [[__MAIN_LUA_PATH__]]
local EXPECT_REF = __EXPECT_REFACTORED__

local calls = { held = 0, legacyMain = 0, legacyOff = 0, vanRender = 0 }
local origHeld = player.getHeldItem
player.getHeldItem = function(...) calls.held = calls.held + 1; return origHeld(...) end
player.getMainHandStack = function() calls.legacyMain = calls.legacyMain + 1; error('getMainHandStack missing in Figura') end
player.getOffhandStack = function() calls.legacyOff = calls.legacyOff + 1; error('getOffhandStack missing in Figura') end
for _, v in pairs(vanillaParts) do
  local origSV = v.setVisible
  v.setVisible = function(self, b) if inRender then calls.vanRender = calls.vanRender + 1 end; return origSV(self, b) end
end
inRender = false

local okLoad, errLoad = pcall(dofile, MAIN_PATH)
assert(okLoad, 'main.lua load failed: ' .. tostring(errLoad))
fire('entity_init')
P.held = 'minecraft:diamond_sword'
P.offhand = 'minecraft:apple'
P.sneak, P.sprint, P.speed, P.water, P.pose = false, false, 0, false, 'STANDING'
local function step()
  fire('tick'); fire('world_render', 0.5)
  inRender = true; fire('render', 0.5, 'RENDER', newMat()); inRender = false
end
for _ = 1, 10 do step() end

assert(type(__ysm_ctrl_item) == 'function', 'expected __ysm_ctrl_item helper to exist')
calls.held, calls.legacyMain, calls.legacyOff = 0, 0, 0
local swordMatch = __ysm_ctrl_item('hold', 'mainhand', ':sword')
local offhandSword = __ysm_ctrl_item('hold', 'offhand', ':sword')
local heldC, mhsC = calls.held, calls.legacyMain + calls.legacyOff

P.pose = 'SLEEPING'; step()
local sleepC, sleepS = _G.__ysm_ctrl and _G.__ysm_ctrl.sleep, _G.__ysm_ysm_state and _G.__ysm_ysm_state.is_sleep

P.pose = 'STANDING'; P.riptide = true; step()
local riptideC = _G.__ysm_ctrl and _G.__ysm_ctrl.riptide
P.riptide = false

P.vehicle = { id = 'minecraft:boat' }; step()
local sitC, passS = _G.__ysm_ctrl and _G.__ysm_ctrl.sit, _G.__ysm_ysm_state and _G.__ysm_ysm_state.is_passenger
P.vehicle = nil

calls.vanRender = 0
for _ = 1, 20 do inRender = true; fire('render', 0.5, 'RENDER', newMat()); inRender = false end
local vanRenderCalls = calls.vanRender

if EXPECT_REF then
  assert(swordMatch == 1 and offhandSword == 0, 'mainhand/offhand discrimination failed: sword=' .. tostring(swordMatch) .. ' offSword=' .. tostring(offhandSword))
  assert(heldC >= 1 and mhsC == 0, 'expected native getHeldItem path: held=' .. heldC .. ' legacy=' .. mhsC)
  assert(sleepC == 1 and sleepS == 1, 'expected sleep=1: C=' .. tostring(sleepC) .. ' S=' .. tostring(sleepS))
  assert(riptideC == 1, 'expected riptide=1: got ' .. tostring(riptideC))
  assert(sitC == 1 and passS == 1, 'expected sit/is_passenger=1: got ' .. tostring(sitC) .. '/' .. tostring(passS))
  assert(vanRenderCalls == 0, 'expected 0 per-render vanilla setVisible calls after refactor, got ' .. vanRenderCalls)
  assert(_G.__ysm_first_person == nil, 'expected dead __ysm_first_person global removed')
  assert(vanilla_model.PLAYER:getVisible() == false and vanilla_model.RIGHT_ITEM:getVisible() == true and vanilla_model.LEFT_ITEM:getVisible() == true, 'vanilla visibility states wrong')
else
  -- Baseline sensitivity checks: confirms stock exhibits the old bugs this template targets
  assert(mhsC >= 1 and heldC == 0, 'baseline expected legacy getMainHandStack path')
  assert(sleepC == 0 and riptideC == 0 and sitC == 0, 'baseline expected legacy pose/riptide/vehicle checks to be 0')
  assert(vanRenderCalls > 0, 'baseline expected per-render vanilla setVisible calls')
end
return string.format('FOCUSED_%s_OK sword=%s offSword=%s heldCalls=%d legacyCalls=%d sleep=%s riptide=%s sit=%s vanRenderVis=%d',
  EXPECT_REF and 'REFACTORED' or 'BASELINE', tostring(swordMatch), tostring(offhandSword), heldC, mhsC,
  tostring(sleepC), tostring(riptideC), tostring(sitC), vanRenderCalls)
