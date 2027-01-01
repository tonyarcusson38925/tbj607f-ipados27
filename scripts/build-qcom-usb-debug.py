#!/usr/bin/env python3
"""Build QcomXnuUsbDebug (SM7225 profile) into .cache/qcom-usb-debug/libQcomXnuUsbDebug.a.

Invoked from board.toml [kernel].archives after the bootstrap XNU pass writes
pexpert/DEVELOPMENT/pe_kprintf.o.json. Matches gts7xlwifi's build-qcom-usb-debug.py.
"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path.cwd()
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1]).resolve()
module = ROOT / 'drivers/QcomXnuUsbDebug'
if not module.exists():
    module.parent.mkdir(parents=True, exist_ok=True)
    module.symlink_to(DEVICE / 'drivers/QcomXnuUsbDebug')

record = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT/pe_kprintf.o.json'
if not record.is_file():
    raise SystemExit(f'Missing compile record: {record}')

out = ROOT / '.cache/qcom-usb-debug'
subprocess.run(
    [
        sys.executable, '-B', str(module / 'scripts/build.py'),
        '--compile-record', str(record),
        '--soc', 'soc/Sm7225.h',
        '--output', str(out),
        '--replace',
    ],
    check=True,
    cwd=module,
)
