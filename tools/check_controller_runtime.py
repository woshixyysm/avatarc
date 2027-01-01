#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Long-duration AnimationController runtime test in real Figura LuaJ (not string checks).

Compiles a multi-controller JSON via `avatarc controller`, executes the generated Lua module
inside Figura's LuaJ runtime against a Figura AnimationPlayer-like mock (priority, blend,
play/stop, per-slot loop overrides, loop/holding progression, missing handles), and drives
thousands of ticks covering:
  - rapid state transitions during active fades and multi-hop tick chains;
  - a declared-ONCE animation in a custom slot stopping on completion with no per-tick restart loop;
  - cross-controller sequential handoff of a shared animation handle;
  - a state referencing a missing (nil) animation handle and subsequent recovery;
  - final convergence back to idle/off with expected blend weights and no stuck fades.

Usage:
  python tools/check_controller_runtime.py --avatarc build/avatarc.exe ^
    --java D:/java/jdk21/bin/java.exe --javac D:/java/jdk21/bin/javac.exe
"""
import argparse
import json
import pathlib
import subprocess
import tempfile

CONTROLLER_DOC = {"animation_controllers": {
    "player.main": {
        "initial_state": "idle",
        "states": {
            "idle": {"animations": {"idle_a": 1}, "blend_transition": 0.2,
                     "transitions": [{"run": "ctrl.go == 1"}, {"missing": "ctrl.miss == 1"}]},
            "run": {"animations": {"walk_a": 0.75, "shared_anim": 0.6}, "blend_transition": 0.3,
                    "transitions": [{"shared_hold": "ctrl.sh == 1"}, {"idle": "ctrl.go == 0"}]},
            "shared_hold": {"animations": {"shared_anim": 0.5}, "blend_transition": 0.25,
                            "transitions": [{"idle": "ctrl.go == 0"}]},
            "missing": {"animations": {"nonexistent_anim_xyz": 1}, "blend_transition": 0.1,
                        "transitions": [{"idle": "ctrl.miss == 0"}]}
        }
    },
    "player.custom_once": {
        "initial_state": "off",
        "states": {
            "off": {"animations": {}, "blend_transition": 0.1,
                    "transitions": [{"hold_st": "ctrl.once == 1"}]},
            "hold_st": {"animations": {"once_a": 1}, "blend_transition": 0.1,
                        "transitions": [{"off": "ctrl.once == 0"}]}
        }
    },
    "player.parallel_extra": {
        "initial_state": "off",
        "states": {
            "off": {"animations": {"b_idle": 1}, "blend_transition": 0.15,
                    "transitions": [{"take_shared": "ctrl.b_take == 1"}]},
            "take_shared": {"animations": {"shared_anim": 0.9}, "blend_transition": 0.2,
                            "transitions": [{"off": "ctrl.b_take == 0"}]}
        }
    }
}}

LUA_TEMPLATE = r'''
local all_anims = {}
local function newAnim(name, loopMode, length)
  local a = { _name = name, _loop = loopMode or 'LOOP', _len = length or 2.0, _blend = 0, _prio = 0,
              _stopped = true, _holding = false, _age = 0, playCount = 0 }
  function a:getName() return self._name end
  function a:setPriority(p) self._prio = p end
  function a:getPriority() return self._prio end
  function a:getLoop() return self._loop end
  function a:setLoop(l) self._loop = l end
  function a:isStopped() return self._stopped end
  function a:isHolding() return self._holding end
  function a:isPlaying() return not self._stopped and not self._holding end
  function a:play() if self._stopped or self._holding then self._age = 0; self._holding = false; self.playCount = self.playCount + 1 end; self._stopped = false end
  function a:stop() self._stopped = true; self._holding = false end
  function a:setBlend(b)
    assert(type(b) == 'number' and b == b, 'NaN/non-number blend on ' .. self._name)
    assert(b >= -0.001 and b <= 1.001, 'blend out of range on ' .. self._name .. ': ' .. tostring(b))
    self._blend = b
  end
  function a:getBlend() return self._blend end
  table.insert(all_anims, a)
  return a
end

local animTable = {}
for _, spec in ipairs({{'idle_a','LOOP',2},{'walk_a','ONCE',1},{'shared_anim','LOOP',2},{'once_a','ONCE',0.4},{'b_idle','LOOP',2}}) do
  animTable[spec[1]] = newAnim(spec[1], spec[2], spec[3])
end
-- Deliberately omit 'nonexistent_anim_xyz' to exercise missing-handle behavior.
animations = animTable
function animations:getAnimations() return all_anims end

player = {}
function player:isLoaded() return true end
function player:getHealth() return 20 end
function player:getVelocity() return {x=0, y=0, z=0} end

__ysm_ctrl = { go = 0, sh = 0, miss = 0, once = 0, b_take = 0 }
v = {}

local ctrl_factory = (function()
%CTRL_LUA%
end)
local ctrl = ctrl_factory()

local function step(dt)
  ctrl.tick(dt, dt)
  for _, a in ipairs(all_anims) do
    if not a:isStopped() then
      a._age = a._age + dt
      if a._loop == 'ONCE' and a._age >= a._len then a:stop()
      elseif a._loop == 'HOLD' and a._age >= a._len then a._holding = true end
    end
  end
  assert(type(ctrl.state('player.main')) == 'string' and type(ctrl.state('player.parallel_extra')) == 'string')
end

-- 1) 6000 frames of deterministic randomized mid-fade transitions and missing-state visits.
local seed = 20270101
local function rnd(n) seed = (seed * 1103515245 + 12345) % 2147483648; return seed % n end
for f = 1, 6000 do
  if f % 37 == 0 then __ysm_ctrl.miss = 1 elseif f % 37 == 6 then __ysm_ctrl.miss = 0 end
  if f % 23 == 0 then __ysm_ctrl.once = 1 elseif f % 23 == 11 then __ysm_ctrl.once = 0 end
  if f % 3 == 0 then __ysm_ctrl.go = rnd(2) end
  if f % 7 == 0 then __ysm_ctrl.sh = rnd(2) end
  if f % 5 == 0 then __ysm_ctrl.b_take = rnd(2) end
  step(0.05)
end

-- 2a) Built-in player.main overrides declared-ONCE walk to LOOP so locomotion never freezes.
__ysm_ctrl = { go = 1, sh = 0, miss = 0, once = 0, b_take = 0 }
for f = 1, 200 do step(0.05) end
local walkA = animTable['walk_a']
assert(ctrl.state('player.main') == 'run' and walkA:getLoop() == 'LOOP' and not walkA:isStopped() and not walkA:isHolding(),
       'player.main walk was not overridden to continuous LOOP: loop=' .. tostring(walkA:getLoop()) .. ' stopped=' .. tostring(walkA:isStopped()) .. ' holding=' .. tostring(walkA:isHolding()))

-- 2b) Custom slot declared-ONCE animation finishes via stop() and must not be restarted every tick.
__ysm_ctrl = { go = 0, sh = 0, miss = 0, once = 1, b_take = 0 }
for f = 1, 10 do step(0.05) end
assert(ctrl.state('player.custom_once') == 'hold_st', 'expected custom_once hold_st, got ' .. tostring(ctrl.state('player.custom_once')))
local onceA = animTable['once_a']
for f = 1, 300 do step(0.05) end
assert(onceA:isStopped() and not onceA:isHolding(), 'custom ONCE animation should stop on completion')
local pcDone = onceA.playCount
for f = 1, 200 do step(0.05) end
assert(onceA.playCount == pcDone, 'finished ONCE animation restarted ' .. tostring(onceA.playCount - pcDone) .. ' times')

-- 3) Cross-controller shared handle handoff (A run -> idle while B off -> take_shared).
__ysm_ctrl = { go = 1, sh = 0, miss = 0, once = 0, b_take = 0 }
for f = 1, 150 do step(0.05) end
local shared = animTable['shared_anim']
assert(math.abs(shared:getBlend() - 0.6) < 0.02, 'pre-handoff blend expected 0.6, got ' .. tostring(shared:getBlend()))
__ysm_ctrl.go = 0
__ysm_ctrl.b_take = 1
for f = 1, 150 do step(0.05) end
assert(not shared:isStopped() and math.abs(shared:getBlend() - 0.9) < 0.03,
       'shared handoff lost handle: stopped=' .. tostring(shared:isStopped()) .. ' blend=' .. tostring(shared:getBlend()))

-- 4) Missing animation state entry and explicit recovery back to run/idle.
__ysm_ctrl = { go = 0, sh = 0, miss = 1, once = 0, b_take = 0 }
for f = 1, 30 do step(0.05) end
assert(ctrl.state('player.main') == 'missing', 'expected missing state, got ' .. tostring(ctrl.state('player.main')))
__ysm_ctrl.miss = 0
__ysm_ctrl.go = 1
for f = 1, 120 do step(0.05) end
assert(ctrl.state('player.main') == 'run', 'recovery from missing animation failed')

-- 5) Final convergence to idle/off with clean weights and no stuck walk fade.
__ysm_ctrl = { go = 0, sh = 0, miss = 0, once = 0, b_take = 0 }
for f = 1, 200 do step(0.05) end
assert(ctrl.state('player.main') == 'idle' and ctrl.state('player.parallel_extra') == 'off')
assert(math.abs(animTable['idle_a']:getBlend() - 1) < 0.02, 'idle blend wrong')
assert(animTable['walk_a']:isStopped() or animTable['walk_a']:getBlend() == 0, 'walk still active after settle')
return 'CONTROLLER_LONG_OK'
'''


CONTROLLER_EXTRA_DOC = {'animation_controllers': {'player.priority_test': {'initial_state': 'p0', 'states': {'p0': {'animations': {'base_idle': 1}, 'blend_transition': 0.1, 'transitions': [{'work': 'ctrl.go_work == 1'}, {'b_state': 'ctrl.both == 1'}, {'c_state': 'ctrl.both == 1'}]}, 'work': {'animations': {'base_idle': 1}, 'blend_transition': 0.1, 'on_entry': ['v.enters = v.enters + 1; loop(4, { v.loopsum = v.loopsum + 2; }); v.mag = math.abs(-3); fn.bump(5);'], 'on_exit': ['v.exits = v.exits + 1; v.exitsum = v.exitsum + 7;'], 'transitions': [{'p0': 'ctrl.go_work == 0'}]}, 'b_state': {'animations': {'b_anim': 1}, 'blend_transition': 0.1, 'transitions': [{'p0': 'ctrl.both == 0'}]}, 'c_state': {'animations': {'c_anim': 1}, 'blend_transition': 0.1, 'transitions': [{'p0': 'ctrl.both == 0'}]}}}, 'player.swing': {'initial_state': 'hi_off', 'states': {'hi_off': {'animations': {'hi_only': 1}, 'blend_transition': 0.05, 'transitions': [{'hi_on': 'ctrl.p_hi == 1'}]}, 'hi_on': {'animations': {'prio_shared': 0.5}, 'blend_transition': 0.05, 'transitions': [{'hi_off': 'ctrl.p_hi == 0'}]}}}, 'player.parallel_0': {'initial_state': 'lo_on', 'states': {'lo_on': {'animations': {'prio_shared': 0.7}, 'blend_transition': 0.05, 'transitions': [{'lo_idle': 'ctrl.p_lo == 0'}]}, 'lo_idle': {'animations': {'lo_only': 1}, 'blend_transition': 0.05, 'transitions': [{'lo_on': 'ctrl.p_lo == 1'}]}}}, 'player.blend_test': {'initial_state': 's0', 'states': {'s0': {'animations': {'z_a': 1}, 'blend_transition': 0, 'transitions': [{'s_zero': 'ctrl.sw == 1'}]}, 's_zero': {'animations': {'z_b': 0.5}, 'blend_transition': 0, 'transitions': [{'s_neg': 'ctrl.sw == 2'}]}, 's_neg': {'animations': {'z_c': 0.25}, 'blend_transition': -5.0, 'transitions': [{'s_pos': 'ctrl.sw == 3'}]}, 's_pos': {'animations': {'z_d': 0.8}, 'blend_transition': 0.25, 'transitions': []}}}}}

EXTRA_LUA_TEMPLATE = r'''
local all_anims = {}
local function newAnim(name)
  local a = { _name = name, _loop = 'LOOP', _blend = 0, _prio = 0, _stopped = true, _holding = false, _age = 0 }
  function a:getName() return self._name end
  function a:setPriority(p) self._prio = p end
  function a:getPriority() return self._prio end
  function a:getLoop() return self._loop end
  function a:setLoop(l) self._loop = l end
  function a:isStopped() return self._stopped end
  function a:isHolding() return self._holding end
  function a:isPlaying() return not self._stopped and not self._holding end
  function a:play() self._stopped = false; self._holding = false end
  function a:stop() self._stopped = true; self._holding = false end
  function a:setBlend(b)
    assert(type(b) == 'number' and b == b and b >= -1e-9 and b <= 1.000001, 'bad blend on ' .. self._name .. ': ' .. tostring(b))
    self._blend = b
  end
  function a:getBlend() return self._blend end
  table.insert(all_anims, a)
  return a
end
local names = {'base_idle','b_anim','c_anim','hi_only','prio_shared','lo_only','z_a','z_b','z_c','z_d'}
local tbl = {}
for _, n in ipairs(names) do tbl[n] = newAnim(n) end
animations = tbl
function animations:getAnimations() return all_anims end
player = {}; function player:isLoaded() return true end; function player:getHealth() return 20 end
v = {}
__fn = { bump = function(args) v.fnArg = args[0]; return (args[0] or 0) * 2 end }
__ysm_ctrl = { go_work = 0, both = 0, p_hi = 0, p_lo = 1, sw = 0 }

local factory = (function()
%CTRL_LUA%
end)
local ctrl = factory()
local function step(dt) ctrl.tick(dt, dt) end

-- A. Zero and negative blend numeric exactness (blend_test shares global ctrl but independent state machine)
step(0.001)
local za, zb, zc, zd = tbl['z_a'], tbl['z_b'], tbl['z_c'], tbl['z_d']
assert(math.abs(za:getBlend() - 1) < 1e-9, 'init z_a blend not 1: ' .. za:getBlend())
__ysm_ctrl.sw = 1
step(0.001) -- one tiny tick into blend_transition = 0 target
assert(ctrl.state('player.blend_test') == 's_zero', 'blend_test did not reach s_zero')
assert(math.abs(zb:getBlend() - 0.5) < 1e-9, 'zero-blend target blend expected 0.5 exact, got ' .. zb:getBlend())
assert(za:isStopped() and za:getBlend() == 0, 'zero-blend source not immediately stopped/blend=0: stopped=' .. tostring(za:isStopped()) .. ' blend=' .. za:getBlend())
__ysm_ctrl.sw = 2
step(0.001) -- one tiny tick into blend_transition = -5.0 (negative must be sanitized to 0)
assert(ctrl.state('player.blend_test') == 's_neg', 'blend_test did not reach s_neg')
assert(math.abs(zc:getBlend() - 0.25) < 1e-9, 'negative-blend target must jump to 0.25 immediately, got ' .. zc:getBlend())
assert(zb:isStopped() and zb:getBlend() == 0, 'negative-blend source must be immediately stopped with blend 0, blend=' .. zb:getBlend())
print('ZERO_NEG_BLEND_OK z_b=' .. zb:getBlend() .. ' z_c=' .. zc:getBlend())

-- B. Multiple transitions simultaneously true: first array entry (b_state before c_state) must win repeatedly
__ysm_ctrl.both = 1
for trial = 1, 30 do
  __ysm_ctrl.both = 1
  for f = 1, 3 do step(0.05) end
  local st = ctrl.state('player.priority_test')
  assert(st == 'b_state', 'expected b_state priority win, got ' .. tostring(st))
  __ysm_ctrl.both = 0
  for f = 1, 3 do step(0.05) end
  assert(ctrl.state('player.priority_test') == 'p0')
end
print('MULTI_TRANS_PRIORITY_OK')

-- C. on_entry / on_exit with assignment + loop + math call + custom fn call
v.enters, v.exits, v.loopsum, v.exitsum = 0, 0, 0, 0
__ysm_ctrl.go_work = 1
for f = 1, 5 do step(0.05) end
assert(ctrl.state('player.priority_test') == 'work')
assert(v.enters == 1 and v.loopsum == 8 and v.mag == 3 and v.fnArg == 5, 'on_entry combo mismatch: enters='..tostring(v.enters)..' loopsum='..tostring(v.loopsum)..' mag='..tostring(v.mag)..' fnArg='..tostring(v.fnArg))
for f = 1, 20 do step(0.05) end
assert(v.enters == 1 and v.exits == 0, 'on_entry/on_exit fired per tick while staying in state')
__ysm_ctrl.go_work = 0
for f = 1, 5 do step(0.05) end
assert(ctrl.state('player.priority_test') == 'p0' and v.exits == 1 and v.exitsum == 7, 'on_exit combo mismatch')
print('ENTRY_EXIT_SCRIPT_OK')

-- D. Priority difference and ownership when one controller repeatedly switches and the other stays stable
__ysm_ctrl.p_lo = 1
__ysm_ctrl.p_hi = 1
for f = 1, 40 do step(0.05) end
local ps = tbl['prio_shared']
print('BOTH_ACTIVE prio=' .. ps:getPriority() .. ' blend=' .. ps:getBlend())
for round = 1, 6 do
  __ysm_ctrl.p_hi = 0
  for f = 1, 12 do step(0.05) end
  __ysm_ctrl.p_hi = 1
  for f = 1, 4 do step(0.05) end -- rapid re-entry before previous fade settled
end
__ysm_ctrl.p_hi = 0 -- high controller leaves prio_shared permanently; low controller NEVER left its state
for f = 1, 150 do step(0.05) end
print('AFTER_HIGH_LEAVE prio_shared stopped=' .. tostring(ps:isStopped()) .. ' blend=' .. tostring(ps:getBlend()) .. ' prio=' .. ps:getPriority())
assert(not ps:isStopped(), 'shared animation was stopped although low-priority controller still drives it')
assert(math.abs(ps:getBlend() - 0.7) < 0.02, 'stable owner blend expected ~0.7, got ' .. tostring(ps:getBlend()))
return 'CTRL_EXT_OK'
'''

def find_luaj_jars(hint):
    if hint:
        jars = sorted(pathlib.Path(hint).glob('*luaj*.jar'))
        if jars:
            return jars
    versions = pathlib.Path('D:/.minecraft/versions')
    return sorted(versions.glob('*/.fabric/processedMods/*luaj*.jar')) if versions.is_dir() else []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--avatarc', default='build/avatarc.exe')
    ap.add_argument('--java', default='D:/java/jdk21/bin/java.exe')
    ap.add_argument('--javac', default='D:/java/jdk21/bin/javac.exe')
    ap.add_argument('--luaj-dir', default='')
    args = ap.parse_args()
    jars = find_luaj_jars(args.luaj_dir)
    if not jars:
        raise SystemExit('Luaj jars not found; pass --luaj-dir')
    cpj = ';'.join(str(j) for j in jars)
    here = pathlib.Path(__file__).resolve().parent
    avatarc = str(pathlib.Path(args.avatarc).resolve())

    with tempfile.TemporaryDirectory(prefix='avatarc_ctrl_rt_') as tds:
        td = pathlib.Path(tds)
        (td / 'controllers.json').write_text(json.dumps(CONTROLLER_DOC), encoding='utf-8')
        r = subprocess.run([avatarc, 'controller', '-i', str(td / 'controllers.json'), '-o', str(td / 'ctrl.lua'),
                            '--model-name', 'main'], capture_output=True, text=True)
        if r.returncode != 0:
            raise SystemExit(f'controller compile failed:\n{r.stderr}')
        subprocess.run([args.javac, '-encoding', 'UTF-8', '-cp', cpj, '-d', str(td),
                        str(here / 'LuaSemRunner.java')], check=True)
        ctrl_lua = (td / 'ctrl.lua').read_text(encoding='utf-8')
        (td / 'run_ctrl.lua').write_text(LUA_TEMPLATE.replace('%CTRL_LUA%', ctrl_lua), encoding='utf-8')
        run = subprocess.run([args.java, '-cp', f'{td};{cpj}', 'LuaSemRunner', str(td / 'run_ctrl.lua')],
                             capture_output=True, text=True)
        if run.returncode != 0 or 'CONTROLLER_LONG_OK' not in run.stdout:
            raise SystemExit(f'controller LuaJ long-run failed:\n{run.stderr}\n{run.stdout}')
        # Extended suite: zero/negative blend exactness, transition priority, on_entry/on_exit, shared handle ownership
        (td / 'controllers_extra.json').write_text(json.dumps(CONTROLLER_EXTRA_DOC), encoding='utf-8')
        r2 = subprocess.run([avatarc, 'controller', '-i', str(td / 'controllers_extra.json'), '-o', str(td / 'ctrl_extra.lua'),
                             '--model-name', 'main'], capture_output=True, text=True)
        if r2.returncode != 0:
            raise SystemExit(f'extra controller compile failed:\n{r2.stderr}')
        ctrl_extra_lua = (td / 'ctrl_extra.lua').read_text(encoding='utf-8')
        (td / 'run_ctrl_extra.lua').write_text(EXTRA_LUA_TEMPLATE.replace('%CTRL_LUA%', ctrl_extra_lua), encoding='utf-8')
        run_x = subprocess.run([args.java, '-cp', f'{td};{cpj}', 'LuaSemRunner', str(td / 'run_ctrl_extra.lua')],
                               capture_output=True, text=True)
        if run_x.returncode != 0 or 'CTRL_EXT_OK' not in run_x.stdout:
            raise SystemExit(f'controller extended LuaJ test failed:\n{run_x.stderr}\n{run_x.stdout}')
        print('CONTROLLER_RUNTIME_OK ticks=7160 phases=5 result=CONTROLLER_LONG_OK extra=CTRL_EXT_OK')


if __name__ == '__main__':
    main()
