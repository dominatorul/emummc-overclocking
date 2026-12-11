#!/usr/bin/env python3
"""Build every bus mode and clock, one SD card zip each.

Run from the repository root with devkitA64 on PATH:
    python3 tools/build-variants.py v1.0.4            # every variant
    python3 tools/build-variants.py v1.0.4 SDR142     # only the ones named

Each zip contains the Hekate KIPM, Fusee KIP and SDBench at their SD card
paths and is written to out/<version>-<type>.zip.

Modes are named by MB/s, as the SD spec does. DDR moves data on both clock
edges, so DDR200 runs the card at 199.68 MHz. SDR moves data on one edge,
so SDR142 runs it at 285.26 MHz.

DDR builds: DDR from boot at the given clock. They fall back to the
next lower DDR clock after link errors, and to stock SDR104 if DDR can't
be had.

SDR builds: stock SDR104 from boot, never DDR. After Horizon opens the
card they raise it to the given clock, if it tunes and reads back
identically there.

Edit VARIANTS to add or change a clock. Every clock must be an entry in
_clock_sdmmc_config_clock_host (source/soc/clock.c).
"""
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

# name: (extra compiler flags, what it runs, as the release notes put it)
# Any entry of the clock table works here, e.g.
# 'SDR136': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_KHZ=272000', ...).
VARIANTS = {
    'DDR250': ('-DEMUMMC_DDR200_SRC_KHZ=499200', 'DDR, card at 249.6 MHz'),
    'DDR200': ('', 'DDR, card at 199.68 MHz (same mode as v1.0.2)'),
    'DDR166': ('-DEMUMMC_DDR200_SRC_KHZ=332800', 'DDR, card at 166.4 MHz'),
    'SDR250': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_KHZ=499200', 'SDR, card at 499.2 MHz'),
    'SDR204': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_KHZ=408000', 'SDR, card at 408 MHz'),
    'SDR166': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_KHZ=332800', 'SDR, card at 332.8 MHz'),
    'SDR142': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_KHZ=285257', 'SDR, card at 285.26 MHz'),
}


def run(*cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def main():
    if len(sys.argv) < 2 or not sys.argv[1].startswith('v'):
        sys.exit(__doc__)
    version = sys.argv[1]
    names = sys.argv[2:] or list(VARIANTS)
    unknown = [n for n in names if n not in VARIANTS]
    if unknown:
        sys.exit(f'unknown variant: {", ".join(unknown)}; known: {", ".join(VARIANTS)}')

    root = Path(__file__).resolve().parents[1]
    os.chdir(root)
    jobs = str(os.cpu_count() or 4)
    run('make', '-C', 'tools/sdbench', '-j', jobs, stdout=subprocess.DEVNULL)
    out = root / 'out'
    out.mkdir(exist_ok=True)
    for name in names:
        flags, what = VARIANTS[name]
        run('make', 'clean', stdout=subprocess.DEVNULL)
        run('make', '-j', jobs, f'DDR200_VERSION={version} {name}', f'TEST_FLAGS={flags}',
            stdout=subprocess.DEVNULL)
        run(sys.executable, 'tools/package-build.py', stdout=subprocess.DEVNULL)
        marker = f'emummc-overclocking {version} {name}'.encode()
        assert marker in (root / 'emummc.kipm').read_bytes()
        assert marker in (root / 'emummc_unpacked.kip').read_bytes()
        target = out / f'{version}-{name}.zip'
        with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as zf:
            zf.write('emummc.kipm', 'bootloader/sys/emummc.kipm')
            zf.write('emummc_unpacked.kip', 'atmosphere/emummc.kip')
            zf.write('tools/sdbench/sdbench.nro', 'switch/sdbench.nro')
        print(f'{target.relative_to(root)}: {what}')
    run('make', 'clean', stdout=subprocess.DEVNULL)


if __name__ == '__main__':
    main()
