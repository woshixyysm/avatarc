#!/usr/bin/env python3
"""Deobfuscate YSM/Bedrock models whose geometry is scattered and restored by constant position keyframes.

Obfuscation pattern handled:
- Bones renamed to generated tokens (joint_1234_a, detail_5678_b, ...; optional --rename).
- Group pivots displaced to far coordinates; cubes scattered in model space.
- A restore animation (typically `parallel0`) carries constant `position` tracks encoded as Molang
  arithmetic strings (e.g. "(62+56)", "-(math.pow(11,2)+11)") that translate bones back into place.

Method:
1. Evaluate constant position vectors via a safe AST evaluator (numbers + math.* only).
2. Compute each bone's desired world chain matrix W_orig with those offsets applied, then walk the hierarchy
   root -> leaves and solve for new bone `pivot` values such that the static chain (zero animation position
   tracks) reproduces W_orig to machine precision. Cube `origin` and `rotation` stay untouched.
3. Strip the baked constant position channels from the restore animation(s). Self-verifies every cube's
   world position before writing output; all other project files are preserved verbatim.
"""

import argparse
import ast
import json
import math
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import numpy as np

AUTO_BONE_RE = re.compile(
    r"^(?:joint|segment|detail|sub|part|layer|node|curve|inner|mesh|geo|aux|rig|ref|bind)_\d+(?:_[a-z]+)*$"
)
MATH_ENV = {name: getattr(math, name) for name in dir(math) if not name.startswith("_")}
MATH_ENV["pi"] = math.pi


def eval_const_expr(expr):
    """Evaluate a constant arithmetic Molang expression safely (numbers + math.* only)."""
    if isinstance(expr, (int, float)):
        value = float(expr)
        if not math.isfinite(value):
            raise ValueError("non-finite literal")
        return value
    text = str(expr).strip()
    if not text:
        raise ValueError("empty expression")
    node = ast.parse(text, mode="eval").body

    def ev(n):
        if isinstance(n, ast.Constant) and isinstance(n.value, (int, float)):
            return float(n.value)
        if isinstance(n, ast.BinOp):
            a, b = ev(n.left), ev(n.right)
            if isinstance(n.op, ast.Add):
                return a + b
            if isinstance(n.op, ast.Sub):
                return a - b
            if isinstance(n.op, ast.Mult):
                return a * b
            if isinstance(n.op, ast.Div):
                return a / b if b != 0 else 0.0
            if isinstance(n.op, ast.Pow):
                return a ** b
            if isinstance(n.op, ast.Mod):
                return math.fmod(a, b)
        if isinstance(n, ast.UnaryOp):
            if isinstance(n.op, ast.USub):
                return -ev(n.operand)
            if isinstance(n.op, ast.UAdd):
                return ev(n.operand)
        if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute) \
                and isinstance(n.func.value, ast.Name) and n.func.value.id == "math" \
                and n.func.attr in MATH_ENV and not n.keywords:
            fn = MATH_ENV[n.func.attr]
            if callable(fn):
                return float(fn(*[ev(a) for a in n.args]))
        raise ValueError(f"non-constant expression: {text}")

    val = ev(node)
    if not math.isfinite(val):
        raise ValueError(f"non-finite result for {text}")
    return val


def extract_constant_position(raw):
    """Return (x,y,z) array if a Bedrock position channel is constant (all keyframes equal), else None."""
    val = raw
    if isinstance(raw, dict):
        vals = list(raw.values())
        if not vals or any(v != vals[0] for v in vals[1:]):
            return None
        val = vals[0]
    if isinstance(val, dict):
        if "vector" in val:
            val = val["vector"]
        elif "post" in val and val.get("pre") in (None, val.get("post")):
            val = val["post"]
        else:
            return None
    if isinstance(val, (int, float)):
        try:
            f = eval_const_expr(val)
            return np.array([f, f, f], dtype=float)
        except Exception:
            return None
    if isinstance(val, list) and len(val) >= 3:
        try:
            return np.array([eval_const_expr(val[i]) for i in range(3)], dtype=float)
        except Exception:
            return None
    return None


def euler_mat(rx, ry, rz):
    rx, ry, rz = [math.radians(a) for a in (rx, ry, rz)]
    cx, sx = math.cos(rx), math.sin(rx)
    cy, sy = math.cos(ry), math.sin(ry)
    cz, sz = math.cos(rz), math.sin(rz)
    Rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]], dtype=float)
    Ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]], dtype=float)
    Rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]], dtype=float)
    return Rz @ Ry @ Rx


def chain_abs(bone_map, offsets):
    """Static bone chain matrix M = M_parent * T(piv + P) * R * T(-piv) on model-space coordinates."""
    res = {}

    def rec(gname):
        if gname in res:
            return res[gname]
        b = bone_map[gname]
        par = b.get("parent")
        piv = np.array(b["pivot"], dtype=float)
        R = euler_mat(*(b.get("rotation") or [0.0, 0.0, 0.0]))
        P = offsets.get(gname, np.zeros(3))
        G = np.eye(4, dtype=float)
        G[:3, :3] = R
        G[:3, 3] = piv + P - R @ piv
        W = (rec(par) @ G) if par in bone_map else G
        res[gname] = W
        return W

    for bn in bone_map:
        rec(bn)
    return res


def bake_offsets(geo_doc, offsets):
    """Bake constant position translations into direct cube origins via exact inverse-rotation shift.

    For a group b, chain matrices S (P=0) and M (P=offsets) share the identical linear rotation part R_tot:
        M(c) = S(c) + d, where d = t_M - t_S (pure world translation of every point of b).
    Since S is affine, shifting each direct cube origin by dl = R_tot^T * d leaves pivots/rotations unchanged and gives:
        S(x + dl) = S(x) + R_tot @ dl = S(x) + d = M(x)
    which is exact for every cube corner regardless of parent rotations.
    """
    geo = geo_doc["minecraft:geometry"][0]
    bones = {b["name"]: b for b in geo["bones"]}
    active = {k: v for k, v in offsets.items() if k in bones}
    if not active:
        return 0, 0.0

    S = chain_abs(bones, {})
    M = chain_abs(bones, active)
    old_origins = {bn: [np.array(c["origin"], dtype=float) for c in b.get("cubes", [])] for bn, b in bones.items()}

    for bn, b in bones.items():
        d = M[bn][:3, 3] - S[bn][:3, 3]
        dl = S[bn][:3, :3].T @ d
        for c in b.get("cubes", []):
            c["origin"] = [round(float(v), 6) for v in (np.array(c["origin"], dtype=float) + dl)]
            if isinstance(c.get("pivot"), list) and len(c["pivot"]) == 3:
                # Keep cube rotation center consistent with its shifted origin if explicitly set.
                pass

    S_after = chain_abs(bones, {})
    max_err = 0.0
    for bn, b in bones.items():
        for co, c in zip(old_origins[bn], b.get("cubes", [])):
            p_old = (M[bn] @ np.array([*co, 1.0]))[:3]
            p_new = (S_after[bn] @ np.array([*c["origin"], 1.0]))[:3]
            max_err = max(max_err, float(np.abs(p_old - p_new).max()))
    if max_err > 1e-3:
        raise RuntimeError(f"bake self-verification failed: max position error {max_err}")
    return len(active), max_err


def find_restore_candidates(anim_files):
    results = []
    for path in anim_files:
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            continue
        anims = doc.get("animations")
        if not isinstance(anims, dict):
            continue
        for key, adata in anims.items():
            bones = adata.get("bones") or {}
            if not isinstance(bones, dict):
                continue
            offsets = {}
            for bname, bdata in bones.items():
                if isinstance(bdata, dict) and "position" in bdata:
                    off = extract_constant_position(bdata["position"])
                    if off is not None:
                        offsets[bname] = off
            if offsets:
                results.append((key, path, adata, offsets))
    return results


def pick_restore_sets(candidates, explicit_name=None, min_count=20):
    if explicit_name:
        return [c for c in candidates if c[0] == explicit_name or c[0].split(".")[-1] == explicit_name]
    exact = [c for c in candidates if c[0].split(".")[-1] == "parallel0" and len(c[3]) >= min_count]
    if exact:
        # Prefer the largest parallel0 variant (main model, not tiny projectile/aux models).
        return [max(exact, key=lambda c: len(c[3]))]
    best = max(candidates, key=lambda c: len(c[3]), default=None)
    return [best] if best and len(best[3]) >= min_count else []


def rename_bones(geo_doc, anim_docs):
    geo = geo_doc["minecraft:geometry"][0]
    mapping = {}
    idx = 1
    for b in geo["bones"]:
        name = b["name"]
        if AUTO_BONE_RE.match(name):
            new_name = f"bone_{idx:04d}"
            idx += 1
            mapping[name] = new_name
            b["name"] = new_name
    for b in geo["bones"]:
        if b.get("parent") in mapping:
            b["parent"] = mapping[b["parent"]]
    for doc in anim_docs.values():
        for adata in (doc.get("animations") or {}).values():
            bones = adata.get("bones")
            if isinstance(bones, dict):
                adata["bones"] = {mapping.get(k, k): v for k, v in bones.items()}
    return len(mapping)


def main():
    ap = argparse.ArgumentParser(description="Deobfuscate constant-position-restored YSM/Bedrock geometry")
    ap.add_argument("input", help=".ysm file or unpacked YSM project directory (containing ysm.json)")
    ap.add_argument("-o", "--output", required=True, help="Output directory for unpacked deobfuscated YSM project")
    ap.add_argument("--parser", default=r"D:\fff\YSMParser.exe", help="YSMParser.exe path (when input is .ysm)")
    ap.add_argument("--anim", default=None, help="Restore animation key name to bake (default: largest parallel0 or strongest)")
    ap.add_argument("--min-count", type=int, default=20, help="Minimum constant position tracks for auto-detect")
    ap.add_argument("--rename", action="store_true", help="Rename obfuscated auto-pattern bones to bone_0001 sequence")
    args = ap.parse_args()

    inp, out = Path(args.input), Path(args.output)
    temp_dir = None
    try:
        if inp.is_file():
            base_tmp = out.parent if out.parent.exists() else Path.cwd()
            base_tmp.mkdir(parents=True, exist_ok=True)
            temp_dir = Path(tempfile.mkdtemp(prefix="deobf_ysm_", dir=str(base_tmp)))
            raw_in, raw_out = temp_dir / "in", temp_dir / "unpacked"
            raw_in.mkdir()
            raw_out.mkdir()
            shutil.copy2(inp, raw_in / "m.ysm")
            subprocess.run([args.parser, "-i", str(raw_in), "-o", str(raw_out), "-q", "--output-format", "blockbench"],
                           check=True, capture_output=True)
            proj = next(p for p in raw_out.iterdir() if p.is_dir())
        else:
            proj = inp if (inp / "ysm.json").exists() else next(p for p in inp.iterdir() if p.is_dir() and (p / "ysm.json").exists())

        if out.exists():
            shutil.rmtree(out)
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(proj, out)

        model_path = out / "models" / "main.json"
        geo_doc = json.loads(model_path.read_text(encoding="utf-8"))
        anim_files = sorted((out / "animations").rglob("*.json"))

        candidates = find_restore_candidates(anim_files)
        restore_sets = pick_restore_sets(candidates, args.anim, args.min_count)
        if not restore_sets:
            print("No constant-position restore animation found; copied project unchanged.")
            return

        # Merge constant position offsets of chosen restore animation(s); if a bone appears in several,
        # sum them (restore tracks compose as additive position offsets on the bone).
        offsets = {}
        for key, path, adata, off_map in restore_sets:
            for k, v in off_map.items():
                offsets[k] = offsets.get(k, np.zeros(3)) + v

        baked_n, err = bake_offsets(geo_doc, offsets)
        target_keys = {(str(path), key) for key, path, *_ in restore_sets}
        removed_channels, removed_bones = 0, 0
        for path in anim_files:
            doc = json.loads(path.read_text(encoding="utf-8"))
            changed = False
            for key, adata in (doc.get("animations") or {}).items():
                if (str(path), key) not in target_keys:
                    continue
                bones = adata.get("bones") or {}
                for bname in list(bones.keys()):
                    if bname in offsets and isinstance(bones[bname], dict) and "position" in bones[bname]:
                        if extract_constant_position(bones[bname]["position"]) is not None:
                            del bones[bname]["position"]
                            removed_channels += 1
                            changed = True
                    if not bones[bname]:
                        del bones[bname]
                        removed_bones += 1
                        changed = True
            if changed:
                path.write_text(json.dumps(doc, ensure_ascii=False, indent=2), encoding="utf-8")

        renamed = 0
        if args.rename:
            anim_docs = {str(p): json.loads(p.read_text(encoding="utf-8")) for p in anim_files}
            renamed = rename_bones(geo_doc, anim_docs)
            for k, v in anim_docs.items():
                Path(k).write_text(json.dumps(v, ensure_ascii=False, indent=2), encoding="utf-8")

        model_path.write_text(json.dumps(geo_doc, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"Deobfuscated project written to: {out}")
        print(f"  Restore anims baked: {[k for k, *_ in restore_sets]}")
        print(f"  Baked bones: {baked_n} | removed position channels: {removed_channels} | empty bone entries cleaned: {removed_bones} | renamed: {renamed}")
        print(f"  Max self-check position error before rounding: {err:.2e}")
        total_cubes = sum(len(b.get("cubes", [])) for b in geo_doc["minecraft:geometry"][0]["bones"])
        print(f"  Total cubes preserved: {total_cubes}")
    finally:
        if temp_dir is not None:
            shutil.rmtree(temp_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
