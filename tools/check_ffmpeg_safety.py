#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Windows FFmpeg transcode safety test: hard timeout, 64 MiB byte cap, and quote-safe argv.

Builds two tiny fake `ffmpeg` executables (one hangs silently, one floods stdout) and runs
`avatarc geometry --ffmpeg ...` with a texture filename containing a single quote.
Requires Windows and a C++ compiler (MinGW g++); cleans all temporary files on exit.
"""
import argparse
import json
import pathlib
import shutil
import subprocess
import tempfile
import time

HANG_SRC = '#include <windows.h>\nint main() { Sleep(60000); return 0; }\n'
SPAM_SRC = (
    '#include <windows.h>\n#include <cstdio>\nint main() {\n'
    '    unsigned char buf[65536];\n'
    '    for (int i = 0; i < 65536; ++i) buf[i] = (unsigned char)(i & 255);\n'
    '    for (int k = 0; k < 2000; ++k) { fwrite(buf, 1, sizeof(buf), stdout); fflush(stdout); }\n'
    '    Sleep(10000);\n    return 0;\n}\n'
)


def find_cxx(avatarc_build):
    found = shutil.which('g++')
    if found:
        return found
    cache = avatarc_build / 'CMakeCache.txt'
    if cache.exists():
        for line in cache.read_text(encoding='utf-8', errors='ignore').splitlines():
            if line.startswith('CMAKE_CXX_COMPILER:') and pathlib.Path(line.split('=', 1)[1]).exists():
                return line.split('=', 1)[1]
    raise SystemExit('No g++ found; pass a MinGW g++ on PATH')


def process_running(image_name):
    ps = subprocess.run(['powershell', '-NoProfile', '-Command',
                         f"if (Get-Process -Name '{pathlib.Path(image_name).stem}' -ErrorAction SilentlyContinue) {{ exit 1 }} else {{ exit 0 }}"],
                        capture_output=True)
    return ps.returncode != 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--avatarc', default='build/avatarc.exe')
    args = ap.parse_args()
    avatarc = pathlib.Path(args.avatarc).resolve()
    cxx = find_cxx(avatarc.parent)
    geo = {"format_version": "1.12.0", "minecraft:geometry": [
        {"description": {"identifier": "geometry.t", "texture_width": 16, "texture_height": 16}, "bones": []}]}
    with tempfile.TemporaryDirectory(prefix='avatarc_ffsafe_') as tds:
        wd = pathlib.Path(tds)
        (wd / 'g.json').write_text(json.dumps(geo), encoding='utf-8')
        tex = wd / "tex'quote_test.webp"
        tex.write_bytes(b'RIFFfakewebp-not-a-png')
        for name, src, max_allowed, min_allowed in [
            ('hang', HANG_SRC, 26.0, 18.0), ('spam', SPAM_SRC, 8.0, 0.0),
        ]:
            (wd / f'{name}.cpp').write_text(src, encoding='utf-8')
            subprocess.run([cxx, str(wd / f'{name}.cpp'), '-o', str(wd / f'{name}.exe')], check=True)
            t0 = time.monotonic()
            r = subprocess.run([str(avatarc), 'geometry', '-i', str(wd / 'g.json'), '-o', str(wd / f'{name}.bbmodel'),
                                '-t', str(tex), '--ffmpeg', str(wd / f'{name}.exe')],
                               capture_output=True)
            dt = time.monotonic() - t0
            err_tail = r.stderr.decode('utf-8', errors='replace').strip()[-120:]
            print(f'FFMPEG {name}: rc={r.returncode} elapsed={dt:.2f}s err_tail={err_tail}')
            assert r.returncode != 0, f'{name} ffmpeg unexpectedly succeeded'
            assert dt < max_allowed, f'{name} exceeded timeout bound: {dt:.2f}s >= {max_allowed}s'
            if min_allowed and dt < min_allowed:
                raise AssertionError(f'{name} failed too early ({dt:.2f}s) — did not exercise full timeout')
            assert not process_running(f'{name}.exe'), f'{name}.exe orphan process still running'
    print('FFMPEG_SAFETY_OK')


if __name__ == '__main__':
    main()
