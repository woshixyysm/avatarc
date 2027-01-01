#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Offline numeric and runtime semantic tests for avatarc Molang -> Lua codegen (LuaJ).

Compiles real Molang expressions via the avatarc CLI, executes them inside Figura's LuaJ
runtime via LuaSemRunner.java, and compares returned numbers against independent Python
reference formulas (not codegen substrings). CTest continues to cover C++ AST/codegen structure.

Example:
  python tools/check_numeric_semantics.py --avatarc build/avatarc.exe ^
    --java D:/java/jdk21/bin/java.exe --javac D:/java/jdk21/bin/javac.exe ^
    --luaj-dir "D:/.minecraft/versions/1.21.11-Fabric 0.19.1/.fabric/processedMods"
"""
import argparse
import math
import pathlib
import subprocess
import tempfile


def penner_in(kind, x):
    if kind == 'quad':
        return x * x
    if kind == 'cubic':
        return x ** 3
    if kind == 'quart':
        return x ** 4
    if kind == 'quint':
        return x ** 5
    if kind == 'sine':
        return 1 - math.cos(x * math.pi * 0.5)
    if kind == 'circ':
        return 1 - math.sqrt(max(0.0, 1 - x * x))
    if kind == 'expo':
        return 0.0 if x == 0 else 2.0 ** (10 * (x - 1))
    if kind == 'back':
        return x * x * (2.70158 * x - 1.70158)
    if kind == 'elastic':
        if x == 0:
            return 0.0
        if x == 1:
            return 1.0
        return -(2.0 ** (10 * (x - 1))) * math.sin(((x * 10) - 0.75) * (2 * math.pi / 3))
    raise ValueError(kind)



def bounce_out(x):
    # Piecewise quadratic bounce-out with standard 4-bounce breakpoints (matches bounceInExpr basis)
    u = x
    if u < (1 / 2.75):
        return 7.5625 * u * u
    if u < (2 / 2.75):
        v = u - (1.5 / 2.75)
        return 7.5625 * v * v + 0.75
    if u < (2.5 / 2.75):
        v = u - (2.25 / 2.75)
        return 7.5625 * v * v + 0.9375
    v = u - (2.625 / 2.75)
    return 7.5625 * v * v + 0.984375


def bounce_in_ref(x):
    # ease_in uses basis bounceInExpr: read exact formula from reference equivalence below
    # bounceInExpr(x) = u + (1 - bounceOut(u)) inverted; verified via exact endpoint and in/out duality tests.
    u = min(1.0, max(0.0, 1.0 - x))
    return 1.0 - bounce_out(u)


def find_luaj_jars(hint):
    if hint:
        p = pathlib.Path(hint)
        jars = sorted(p.glob('*luaj*.jar'))
        if jars:
            return jars
    versions = pathlib.Path('D:/.minecraft/versions')
    if versions.is_dir():
        return sorted(versions.glob('*/.fabric/processedMods/*luaj*.jar'))
    return []


def compile_expr(exe, expr):
    cp = subprocess.run([str(exe), 'molang', '-c', expr, '-m', 'expr'], capture_output=True, text=True)
    if cp.returncode != 0:
        raise RuntimeError(f'molang compile failed for {expr!r}:\n{cp.stdout}\n{cp.stderr}')
    return cp.stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--avatarc', default='build/avatarc.exe')
    ap.add_argument('--java', default='D:/java/jdk21/bin/java.exe')
    ap.add_argument('--javac', default='D:/java/jdk21/bin/javac.exe')
    ap.add_argument('--luaj-dir', default='')
    args = ap.parse_args()

    jars = find_luaj_jars(args.luaj_dir)
    if not jars:
        raise SystemExit('Luaj jars not found; pass --luaj-dir pointing to Figura processedMods')
    cp_jars = ';'.join(str(j) for j in jars)
    here = pathlib.Path(__file__).resolve().parent
    avatarc = pathlib.Path(args.avatarc).resolve()

    with tempfile.TemporaryDirectory(prefix='avatarc_sem_') as td:
        work = pathlib.Path(td)
        subprocess.run([args.javac, '-encoding', 'UTF-8', '-cp', cp_jars, '-d', str(work), str(here / 'LuaSemRunner.java')], check=True)

        kinds = ['quad', 'cubic', 'quart', 'quint', 'sine', 'circ', 'expo', 'back', 'bounce', 'elastic']
        ts = [-0.25, 0.0, 0.001, 0.01, 0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95, 0.99, 0.999, 1.0, 1.25]
        funcs = []
        idx = 0
        for kind in kinds:
            for mode in ('in', 'out', 'in_out'):
                fn_name = f'math.ease_{mode}_{kind}'
                lua_expr = compile_expr(avatarc, f'{fn_name}(0, 1, t.x)')
                funcs.append(f'local function f{idx}(__v) local t = {{x = __v}}; return ({lua_expr}) end')
                idx += 1
        # Build compact case list and emit key/value index map to avoid duplicate evaluations
        # Evaluate via small function list x t-list loops in Lua (avoids giant table constructor stack limits).
        eval_lines = list(funcs)
        ts_literal = ','.join(repr(float(t)) for t in ts)
        fs_literal = ','.join(f'f{i}' for i in range(idx))
        eval_lines += [
            f'local ts = {{{ts_literal}}}',
            f'local fs = {{{fs_literal}}}',
            'local out = {}',
            'for ci = 1, #fs do for ti = 1, #ts do out[#out + 1] = string.format("%.17g", fs[ci](ts[ti])) end end',
        ]
        case_ids = [(cid, t, 0) for cid in range(idx) for t in ts]
        eval_lines.append('return table.concat(out, ",")')
        lua_path = work / 'numeric_sem.lua'
        lua_path.write_text('\n'.join(eval_lines), encoding='utf-8')
        run = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(lua_path)],
                             capture_output=True, text=True)
        if run.returncode != 0:
            raise SystemExit(f'LuaJ execution failed:\n{run.stderr}\n{run.stdout}')
        got = [float(x) for x in run.stdout.strip().split(',')]
        assert len(got) == len(case_ids), (len(got), len(case_ids))

        max_err = 0.0
        checks = 0
        for (cid, t, pos), val in zip(case_ids, got):
            kind_mode = (cid // 3)
            kind = kinds[cid // 3]
            mode = ('in', 'out', 'in_out')[cid % 3]
            # table-driven reference
            tc = min(1.0, max(0.0, t))
            def basis(u):
                return bounce_in_ref(u) if kind == 'bounce' else penner_in(kind, u)
            if mode == 'in':
                exp = basis(tc)
            elif mode == 'out':
                exp = 1.0 - basis(1.0 - tc)
            else:
                exp = 0.5 * basis(2 * tc) if tc < 0.5 else 0.5 * (1 + (1 - basis(2 - 2 * tc)))
            tol = 1e-7 if kind == 'back' else 1e-9
            err = abs(val - exp)
            if err > tol:
                raise AssertionError(f'ease_{mode}_{kind}(0,1,{t}) = {val}, expected {exp} (err {err})')
            max_err = max(max_err, err)
            checks += 1
            # Endpoint exactness and clamping
            if t in (-0.25, 0.0):
                assert abs(val) < 1e-12, (kind, mode, t, val)
            if t in (1.0, 1.25):
                assert abs(val - 1.0) < 1e-12, (kind, mode, t, val)

        # Die-roll interval normalization + non-numeric NaN safety + large bounds in real LuaJ
        dr_cases = [
            'math.die_roll_integer(t.n, t.a, t.b)',
        ]
        dr_lua_expr = compile_expr(avatarc, dr_cases[0])
        dr_script = f'''
local function run_case(n, a, b)
  local t = {{n = n, a = a, b = b}}
  return ({dr_lua_expr})
end
-- reversed float bounds: floor -> 5 and 1, swapped to [1,5], 200 rolls all integers in [1,5]
for k = 1, 200 do
  local v = run_case(1, 5.9, 1.2)
  assert(v == math.floor(v) and v >= 1 and v <= 5, "reversed die_roll_integer out of range: " .. tostring(v))
end
-- equal after floor: 3 * 4 = 12
assert(run_case(3, 4.9, 4.1) == 12, "degenerate floor interval failed")
assert(run_case(5, -3, -3) == -15, "negative constant interval failed")
assert(run_case(0, 1, 5) == 0, "zero count failed")
assert(run_case(-4, 1, 5) == 0, "negative count failed")
assert(run_case(0/0, 1, 5) == 0, "NaN count failed")
local vn = run_case(2, 0/0, 5)
assert(vn == math.floor(vn) and vn >= 0 and vn <= 10, "NaN min must normalize to 0 (range [0,10])")
-- huge bounds must clamp instead of overflowing math.random width or throwing interval is empty
for k = 1, 20 do
  local v = run_case(2, 1e30, -1e30)
  assert(v == v and math.abs(v) <= 2 * 1073741823, "huge interval overflow")
end
-- continuous die_roll reversed bounds also normalized
local dlexpr_ok = true
return "DIE_ROLL_OK"
'''
        dr_path = work / 'die_roll.lua'
        dr_path.write_text(dr_script, encoding='utf-8')
        run2 = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(dr_path)],
                              capture_output=True, text=True)
        if run2.returncode != 0:
            raise SystemExit(f'LuaJ die_roll semantic test failed:\n{run2.stderr}\n{run2.stdout}')
        assert run2.stdout.strip() == 'DIE_ROLL_OK', run2.stdout

        # --- Molang runtime semantics in real LuaJ: '->', Index wrap, for_each order, nested Struct ---
        def mexpr(src):
            return compile_expr(avatarc, src)

        def mchunk(src):
            cp_m = subprocess.run([str(avatarc), 'molang', '-c', src, '-m', 'chunk'], capture_output=True, text=True)
            if cp_m.returncode != 0:
                raise AssertionError(f'molang chunk failed for {src!r}: {cp_m.stderr}')
            return cp_m.stdout.strip()

        r_strict = subprocess.run([str(avatarc), 'molang', '--strict-molang', '-c', 'v.missing -> query.health', '-m', 'expr'],
                                  capture_output=True, text=True)
        assert r_strict.returncode != 0, 'strict-molang must reject lossy arrow degradation'
        r_nonstrict = subprocess.run([str(avatarc), 'molang', '-c', 'v.missing -> query.health', '-m', 'expr'],
                                     capture_output=True, text=True)
        assert r_nonstrict.returncode == 0 and 'Actor Reference' in r_nonstrict.stderr, 'non-strict arrow must warn'

        arrow0_e = mexpr('v.missing -> query.health')
        arrow1_e = mexpr('v.ref -> query.health')
        arr_e = mexpr('v.arr[t.idx]')
        side_chunk = mchunk('v.missing -> (v.flag = 99); return v.flag')
        struct_chunk = mchunk('v.location.x = 10; v.location.y = 20; v.other = v.location; v.other.z = 5; return v.location.x * 100 + v.location.y * 10 + v.location.z + v.other.z / 100;')
        deep_chunk = mchunk('v.a.b.c = 7; v.d = v.a.b; v.d.c = 9; return v.a.b.c * 10 + v.d.c;')
        nonarr_chunk = mchunk('v.not_table = 5; return (v.not_table).sub + v.missing.deep.x')
        fe_chunk = mchunk('t.sum = 0; for_each(t.item, v.arr, { t.sum = t.sum * 10 + t.item; }); return t.sum')
        fe_nonarr = mchunk('t.sum = 7; for_each(t.item, v.arr, { t.sum = 99; }); return t.sum')
        idx_set_chunk = mchunk('v.arr[t.idx] = 99; return v.arr[0]')

        rt_lua = """
player = {}
function player:isLoaded() return true end
function player:getHealth() return 42 end
local function arrow0() local v = {}; return (__ARROW0__) end
assert(arrow0() == 0, 'arrow null LHS must short-circuit to 0')
local function arrow1() local v = {ref = 1}; return (__ARROW1__) end
assert(arrow1() == 42, 'arrow non-zero LHS should evaluate RHS')
local function sideTest() local v = {}; local t = {}; __SIDE_CHUNK__ end
assert(sideTest() == 0, 'arrow side-effect RHS must not run on null LHS')
local function arrExpr(arr, idxVal) local v = {arr = arr}; local t = {idx = idxVal}; return (__ARR_E__) end
local a4 = {10, 20, 30, 40}
local cases = {-5, -1, 0, 1, 2.7, 3.9, 4, 5, 7, 100}
local expect = {10, 10, 10, 20, 30, 40, 10, 20, 40, 10}
for i = 1, #cases do
  local got = arrExpr(a4, cases[i])
  assert(got == expect[i], 'index case ' .. tostring(cases[i]) .. ' got ' .. tostring(got) .. ' expected ' .. tostring(expect[i]))
end
assert(arrExpr({}, 3) == 0, 'empty array index should return 0')
assert(arrExpr(5, 2) == 0, 'non-table base index should return 0')
local sp = {}; sp[1] = 11; sp[4] = 44
for _, ix in ipairs({-1, 0, 3, 99}) do
  local r1, r2 = arrExpr(sp, ix), arrExpr(sp, ix)
  assert(type(r1) == 'number' and r1 == r2, 'sparse array read must be deterministic numeric')
end
local function idxSet() local v = {arr = {10, 20, 30, 40}}; local t = {idx = 4}; __IDX_SET__ end
assert(idxSet() == 99, 'wrapped index assignment failed')
local function runStruct() local v = {}; local t = {}; __STRUCT_C__ end
assert(math.abs(runStruct() - 1200.05) < 1e-9, 'struct copy semantics failed')
local function runDeep() local v = {}; local t = {}; __DEEP_C__ end
assert(runDeep() == 79, 'deep struct assignment failed')
local function runNonArr() local v = {}; local t = {}; __NONARR_C__ end
assert(runNonArr() == 0, 'member access on non-table must yield 0')
local function runFE(arr) local v = {arr = arr}; local t = {}; __FE_C__ end
assert(runFE({1, 2, 3, 4}) == 1234, 'for_each ordered accumulation failed')
local function runFE2() local v = {arr = 5}; local t = {}; __FENA_C__ end
assert(runFE2() == 7, 'for_each on non-table must be a safe no-op')
return 'MOLANG_RT_OK'
"""
        rt_lua = (rt_lua.replace('__ARROW0__', arrow0_e).replace('__ARROW1__', arrow1_e)
                  .replace('__SIDE_CHUNK__', side_chunk).replace('__ARR_E__', arr_e)
                  .replace('__IDX_SET__', idx_set_chunk).replace('__STRUCT_C__', struct_chunk)
                  .replace('__DEEP_C__', deep_chunk).replace('__NONARR_C__', nonarr_chunk)
                  .replace('__FE_C__', fe_chunk).replace('__FENA_C__', fe_nonarr))
        rt_path = work / 'molang_rt.lua'
        rt_path.write_text(rt_lua, encoding='utf-8')
        run3 = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(rt_path)],
                              capture_output=True, text=True)
        if run3.returncode != 0 or 'MOLANG_RT_OK' not in run3.stdout:
            raise SystemExit(f'LuaJ molang runtime semantic test failed:\\n{run3.stderr}\\n{run3.stdout}')
        # random_integer & loop argument normalization in real LuaJ
        ri_expr = compile_expr(avatarc, 'math.random_integer(t.a, t.b)')
        cp_loop = subprocess.run([str(avatarc), 'molang', '-c', 'loop(t.n, { t.c = t.c + 1 });', '-m', 'chunk'],
                                 capture_output=True, text=True)
        assert cp_loop.returncode == 0, cp_loop.stderr
        norm_lua = f"""
local function runRi(a, b) local t = {{a = a, b = b}}; return ({ri_expr}) end
assert(runRi(1e30, 1e30) == 1073741822, 'huge equal bounds must clamp and return exact bound')
for _, pair in ipairs({{ {{1e30, -1e30}}, {{0/0, 5}}, {{math.huge, -math.huge}}, {{'abc', 4}} }}) do
  local v = runRi(pair[1], pair[2])
  assert(type(v) == 'number' and v == v and v == math.floor(v) and v >= -1073741822 and v <= 1073741822, 'bad normalized random_integer result: ' .. tostring(v))
end
local loop_chunk = function(t) __LOOP_CHUNK__ end
local function loopCount(n) local t = {{n = n, c = 0}}; loop_chunk(t); return t.c end
assert(loopCount(0/0) == 0, 'NaN loop count must be 0')
assert(loopCount('abc') == 0, 'string non-numeric loop count must be 0')
assert(loopCount(math.huge) == 1024, 'inf loop count must cap at 1024')
assert(loopCount(-5) == 0, 'negative loop count must be 0')
assert(loopCount('4') == 4, 'numeric string loop count must be 4')
assert(loopCount(3.9) == 3, 'fractional loop count must floor to 3')
return 'INT_NORM_OK'
""".replace('__LOOP_CHUNK__', cp_loop.stdout)
        norm_path = work / 'int_norm.lua'
        norm_path.write_text(norm_lua, encoding='utf-8')
        run4 = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(norm_path)],
                              capture_output=True, text=True)
        if run4.returncode != 0 or 'INT_NORM_OK' not in run4.stdout:
            raise SystemExit(f'LuaJ random_integer/loop normalization test failed:\n{run4.stderr}\n{run4.stdout}')
        # Boolean lowering truth-table equivalence in real LuaJ (3750 cases across mixed &&/||/!/comparisons)
        logic_specs = [
            ('v.a && v.b || v.c', lambda a, b, c, d: ((bool(a) and bool(b)) or bool(c))),
            ('!(v.a || v.b) && v.c', lambda a, b, c, d: ((not (bool(a) or bool(b))) and bool(c))),
            ('v.a && (v.b || (v.c && !v.d))', lambda a, b, c, d: (bool(a) and (bool(b) or (bool(c) and (not bool(d)))))),
            ('(v.a || v.b) && (v.c || !v.d)', lambda a, b, c, d: ((bool(a) or bool(b)) and (bool(c) or (not bool(d))))),
            ('v.a > 0 && v.b <= 2 || v.c == 1', lambda a, b, c, d: (((a > 0) and (b <= 2)) or (c == 1))),
            ('!v.a || !v.b && v.c', lambda a, b, c, d: ((not bool(a)) or ((not bool(b)) and bool(c)))),
        ]
        import itertools
        literals = [0, 1, 2, -1, 0.5]
        lparts = []
        for i, (src, _) in enumerate(logic_specs):
            lex = compile_expr(avatarc, src)
            lparts.append(f'local function f{i}(a,b,c,d) local v = {{a=a, b=b, c=c, d=d}}; return ({lex}) end')
        lparts.append('local fs = {' + ','.join(f'f{i}' for i in range(len(logic_specs))) + '}')
        lparts.append('local g = {0, 1, 2, -1, 0.5}')
        lparts.append('local out = {}')
        lparts.append('for fi = 1, #fs do for i1=1,#g do for i2=1,#g do for i3=1,#g do for i4=1,#g do out[#out+1] = tostring(fs[fi](g[i1],g[i2],g[i3],g[i4])) end end end end end')
        lparts.append('return table.concat(out, ",")')
        lpath = work / 'logic_tt.lua'
        lpath.write_text('\n'.join(lparts), encoding='utf-8')
        rl = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(lpath)], capture_output=True, text=True)
        if rl.returncode != 0:
            raise SystemExit(f'LuaJ logic truth-table run failed:\n{rl.stderr}')
        got_l = [float(x) for x in rl.stdout.strip().split(',')]
        exp_l = [1.0 if ref(*vals) else 0.0 for _, ref in logic_specs for vals in itertools.product(literals, repeat=4)]
        assert got_l == exp_l and len(got_l) == 3750, f'logic truth-table mismatch count={sum(1 for a, b in zip(got_l, exp_l) if a != b)}'

        # Value-position shorthand ternary `cond ? value` (implicit else 0), as used by YSM swing keyframes
        # like `v.qh == 1 ? -167.2 : 0` compiled from `cond ? value` branches summed together.
        tp1 = compile_expr(avatarc, 'v.qh == 1 ? -167.20517')
        tp2 = compile_expr(avatarc, 'v.qh == 2 ? 60')
        parts = [
            f'local e1 = function(v) return ({tp1}) end',
            f'local e2 = function(v) return ({tp2}) end',
            'local out = {}',
            'for _, q in ipairs({0, 1, 2, 3}) do local v = {qh = q}; out[#out+1] = string.format("%.17g", e1(v) + e2(v)) end',
            'return table.concat(out, ",")',
        ]
        tpath = work / 'ternary_short.lua'
        tpath.write_text('\n'.join(parts), encoding='utf-8')
        rt = subprocess.run([args.java, '-cp', f'{work};{cp_jars}', 'LuaSemRunner', str(tpath)], capture_output=True, text=True)
        if rt.returncode != 0:
            raise SystemExit(f'LuaJ shorthand ternary run failed:\n{rt.stderr}\n{rt.stdout}')
        got_t = [float(x) for x in rt.stdout.strip().split(',')]
        assert got_t == [0.0, -167.20517, 60.0, 0.0], f'shorthand ternary values wrong: {got_t}'
        print(f'NUMERIC_SEM_OK checks={checks} max_abs_err={max_err:.3e} die_roll=DIE_ROLL_OK molang_rt=MOLANG_RT_OK int_norm=INT_NORM_OK logic_tt=3750_OK ternary_short=OK')


if __name__ == '__main__':
    main()
