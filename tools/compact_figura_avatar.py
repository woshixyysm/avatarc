#!/usr/bin/env python3
"""Compact a Figura avatar's model/animation data to fit Figura's upload size limit.

General, model-agnostic rules (no hardcoded bone/model/animation names):
  1. Drop animations never referenced by a string literal in main.lua (excluding the
     generated identity lookup table, whose entries are pruned to kept names).
  2. Preserve action tracks (`use*` / `swing*`) completely; on other tracks apply
     linear chord Ramer-Douglas-Peucker simplification with separate rotation and
     position tolerances (scale tracks are never RDP-decimated).
  3. Snap numeric rotation/position keyframes to binary-exact step sizes on non-action
     tracks, and cube geometry `from`/`to` to a fine binary-pixel grid, so NBT Float
     mantissas compress far better under GZip.
  4. Palette-quantize embedded PNG textures (preserving alpha) when the result is
     smaller than the original PNG.
"""
import argparse
import base64
import io
import json
import pathlib
import re

from PIL import Image


def rdp_indices(pts, eps):
    n = len(pts)
    if n <= 2:
        return list(range(n))
    keep = [False] * n
    keep[0] = keep[n - 1] = True
    stack = [(0, n - 1)]
    while stack:
        a, b = stack.pop()
        if b <= a + 1:
            continue
        t0, v0 = pts[a]
        t1, v1 = pts[b]
        dt = t1 - t0
        best_d = -1.0
        best_i = -1
        for i in range(a + 1, b):
            t, vv = pts[i]
            f = (t - t0) / dt if dt > 1e-9 else 0.0
            d = max(abs(vv[j] - (v0[j] + (v1[j] - v0[j]) * f)) for j in range(3))
            if d > best_d:
                best_d, best_i = d, i
        if best_d > eps and best_i > 0:
            keep[best_i] = True
            stack.append((a, best_i))
            stack.append((best_i, b))
    return [i for i, k in enumerate(keep) if k]


def numeric_vals(k):
    dp = k['data_points'][0]
    return [float(str(dp.get(c, '0'))) for c in ('x', 'y', 'z')]


def simplify_tracks(bb, rot_rdp, rot_snap, pos_rdp, pos_snap):
    dropped_kf = 0
    for a in bb['animations']:
        is_action = a['name'].startswith(('use', 'swing'))
        for u, an in a.get('animators', {}).items():
            if not isinstance(u, str) or not isinstance(an, dict):
                continue
            if not is_action:
                for ch, eps in (('rotation', rot_rdp), ('position', pos_rdp)):
                    ks = sorted(
                        [k for k in an.get('keyframes', []) if k.get('channel') == ch and k.get('data_points')],
                        key=lambda k: k['time'],
                    )
                    if not eps or len(ks) <= 2:
                        continue
                    try:
                        vals = [numeric_vals(k) for k in ks]
                    except ValueError:
                        continue
                    pts = [(float(k['time']), vals[i]) for i, k in enumerate(ks)]
                    keep_ids = {id(ks[i]) for i in rdp_indices(pts, eps)}
                    drop = {id(k) for k in ks if id(k) not in keep_ids}
                    drop.discard(id(ks[0]))
                    drop.discard(id(ks[-1]))
                    if drop:
                        dropped_kf += len(drop)
                        an['keyframes'] = [k for k in an['keyframes'] if id(k) not in drop]
            if is_action:
                continue
            for k in an.get('keyframes', []):
                ch = k.get('channel')
                st = rot_snap if ch == 'rotation' else (pos_snap if ch == 'position' else None)
                if not st:
                    continue
                for dp in k.get('data_points', []):
                    for ax in ('x', 'y', 'z'):
                        s = str(dp.get(ax, '0')).strip()
                        try:
                            v = float(s)
                        except ValueError:
                            continue
                        r = round(v / st) * st
                        if abs(r) < 1e-9:
                            r = 0.0
                        dp[ax] = format(r, '.5f').rstrip('0').rstrip('.') or '0'
    return dropped_kf


def prune_unreferenced(bb, lua_text):
    lines = lua_text.splitlines()
    keep_idx = None
    for i, l in enumerate(lines):
        if l.lstrip().startswith('local mapped = {'):
            keep_idx = i
            break
    scan_lines = [l for i, l in enumerate(lines) if i != keep_idx]
    lua_nom = '\n'.join(scan_lines)
    quoted = set(re.findall(r'"([^"\n]+)"', lua_nom)) | set(re.findall(r"'([^'\n]+)'", lua_nom))
    before = len(bb['animations'])
    kept = [a for a in bb['animations'] if a['name'] in quoted]
    bb['animations'] = kept
    kept_names = {a['name'] for a in kept}
    if keep_idx is not None:
        pairs = []
        for n in sorted(kept_names):
            esc = json.dumps(n, ensure_ascii=False)
            pairs.append(f'[{esc}]={esc}')
        lines[keep_idx] = 'local mapped = {' + ','.join(pairs) + '}'
    return '\n'.join(lines) + '\n', before - len(kept)


def quantize_textures(bb, colors):
    saved_bytes = 0
    for t in bb.get('textures', []):
        src = t.get('source', '')
        if 'base64,' not in src:
            continue
        head, b64 = src.split('base64,', 1)
        try:
            raw = base64.b64decode(b64)
        except Exception:
            continue
        im = Image.open(io.BytesIO(raw)).convert('RGBA')
        q = im.quantize(colors=colors, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
        buf = io.BytesIO()
        q.save(buf, format='PNG', optimize=True)
        out_raw = buf.getvalue()
        if len(out_raw) < len(raw):
            t['source'] = head + 'base64,' + base64.b64encode(out_raw).decode('ascii')
            saved_bytes += len(raw) - len(out_raw)
    return saved_bytes


def snap_geometry(bb, geom_step):
    if not geom_step:
        return
    for e in bb.get('elements', []):
        if 'from' in e:
            e['from'] = [round(v / geom_step) * geom_step for v in e['from']]
        if 'to' in e:
            e['to'] = [round(v / geom_step) * geom_step for v in e['to']]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--avatar-dir', required=True)
    ap.add_argument('--bb-model', default='main', help='bbmodel stem (default: main)')
    ap.add_argument('--geom-snap', type=float, default=0.0, help='Grid snap for cube from/to; keep 0 to avoid merging anti-zfight layer offsets')
    ap.add_argument('--rot-rdp', type=float, default=1.0)
    ap.add_argument('--rot-snap', type=float, default=0.5)
    ap.add_argument('--pos-rdp', type=float, default=0.3)
    ap.add_argument('--pos-snap', type=float, default=0.125)
    ap.add_argument('--tex-colors', type=int, default=255)
    args = ap.parse_args()
    d = pathlib.Path(args.avatar_dir)
    bp = d / f'{args.bb_model}.bbmodel'
    lp = d / 'main.lua'
    bb = json.loads(bp.read_text(encoding='utf-8'))
    lua = lp.read_text(encoding='utf-8')
    lua, dropped_anims = prune_unreferenced(bb, lua)
    dropped_kf = simplify_tracks(bb, args.rot_rdp, args.rot_snap, args.pos_rdp, args.pos_snap)
    snap_geometry(bb, args.geom_snap)
    tex_saved = quantize_textures(bb, args.tex_colors)
    bp.write_text(json.dumps(bb, ensure_ascii=False), encoding='utf-8')
    lp.write_text(lua, encoding='utf-8')
    print(f'COMPACT_OK dropped_anim={dropped_anims} dropped_kf={dropped_kf} tex_png_bytes_saved={tex_saved}')

if __name__ == '__main__':
    main()
