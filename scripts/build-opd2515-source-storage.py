#!/usr/bin/env python3
"""OPD2515 wrapper around upstream build-sheng-source-storage.py.

Passes the resolved build tree and the device repository path (UNIXNU_DEVICE)
so build-sheng-source-storage.py compiles OPD2515's SM8845P-adapted ShengUfs
driver and package sources without modifying upstream UniXNU scripts.
"""
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or ROOT).resolve()

cmd = [
    sys.executable,
    str(ROOT / 'scripts/build-sheng-source-storage.py'),
    '--tree', str(ROOT),
    '--device', str(DEVICE),
    *sys.argv[1:],
]
raise SystemExit(subprocess.call(cmd))
