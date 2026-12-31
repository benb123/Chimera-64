# SPDX-License-Identifier: GPL-3.0-or-later
"""Run after sh build.sh with python3 vice_smoke.py [path/to/x64sc].

Stock PAL VICE has no Chimera copper. Expect a logged version failure
and $D7FF=$FF for T2-T6/T9. T10 checks completion only, not bank speed.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent
vice = sys.argv[1] if len(sys.argv) > 1 else 'x64sc'


def run(prg, n, tmp):
    data = prg.read_bytes()
    if data[:15] != b'\x01\x08\x0b\x08\x0a\x00\x9e2061\0\0\0\x78':
        raise SystemExit(f'{prg.name}: expected SYS 2061 pointing to SEI')
    commands = tmp / 'test.mon'
    log = tmp / 'monitor.log'
    log.write_text('')
    commands.write_text(f'''load "{prg.name}" 0
> 4000 {n & 255:02x} {n >> 8:02x}
watch store d7ff
g 080d
m 4100 410f
m 4200 4207
quit
''')
    proc = subprocess.run([vice, '-default', '-console', '-pal', '-warp', '+sound',
                           '-limitcycles', '14000000', '-moncommands', str(commands),
                           '-monlog', '-monlogname', str(log)], cwd=root,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    text = log.read_text(encoding='latin1').lower()
    expected = '00' if n else 'ff'
    summary = 'a5 00 00 00  00 f4 01' if n else 'a5 01 00 01'
    ok = (proc.returncode == 0 and 'stop on store d7ff' in text
          and re.search(r'sta \$d7ff.*a:' + expected, text)
          and ' '.join(summary.split()) in ' '.join(text.split())
          and (n or re.search(r'4200\s+01 00 00 82', text)))
    if not ok:
        raise SystemExit(proc.stdout.decode(errors='replace')[-700:] + text)
    print(f'{prg.name} {n or "no copper"}: expected result ${expected} observed')


with tempfile.TemporaryDirectory() as directory:
    for test in (2, 3, 4, 5, 6, 9, 10):
        prg, = root.glob(f't{test}_*.prg')
        for n in ((100, 200, 500, 1000, 2000, 3500, 5000) if test == 10 else (0,)):
            run(prg, n, Path(directory))
