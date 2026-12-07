#!/usr/bin/env python3
"""Build every bus mode and clock, one SD card zip each.

Run from the repository root with devkitA64 on PATH:
    python3 tools/build-variants.py v1.0.3            # every variant
    python3 tools/build-variants.py v1.0.3 SDR142     # only the ones named

Each zip is laid out like the SD card (bootloader/sys/emummc.kipm and
switch/sdbench.nro) and is written to out/<version>-<type>.zip.

Modes are named by MB/s, as the SD spec does. DDR moves data on both clock
edges, so DDR200 runs the card at 199.68 MHz. SDR moves data on one edge,
so SDR142 runs it at 285.26 MHz.

DDR builds: DDR from boot at the given clock. They fall back to the
next lower DDR clock after link errors, and to stock SDR104 if DDR can't
be had.

SDR builds: stock SDR104 from boot, never DDR. After Horizon opens the
card they try the given clock first, then each lower step down to 204 MHz,
and keep the first one that tunes and reads back identically. A step that
hung the previous boot is skipped from then on (see the boot record in
source/emmc/sdmmc_ddr200.c).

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
VARIANTS = {
    'DDR250': ('-DEMUMMC_DDR200_SRC_KHZ=499200', 'DDR, card at 249.6 MHz'),
    'DDR204': ('-DEMUMMC_DDR200_SRC_KHZ=408000', 'DDR, card at 204 MHz'),
    'DDR200': ('', 'DDR, card at 199.68 MHz (same mode as v1.0.2)'),
    'DDR166': ('-DEMUMMC_DDR200_SRC_KHZ=332800', 'DDR, card at 166.4 MHz'),
    'DDR142': ('-DEMUMMC_DDR200_SRC_KHZ=285257', 'DDR, card at 142.6 MHz'),
    'SDR250': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=499200', 'SDR, card up to 499.2 MHz'),
    'SDR204': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=408000', 'SDR, card up to 408 MHz'),
    'SDR200': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=399360', 'SDR, card up to 399.36 MHz'),
    'SDR166': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=332800', 'SDR, card up to 332.8 MHz'),
    'SDR142': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=285257', 'SDR, card up to 285.26 MHz'),
    'SDR136': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=272000', 'SDR, card up to 272 MHz'),
    'SDR125': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=249600', 'SDR, card up to 249.6 MHz'),
    'SDR111': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=221866', 'SDR, card up to 221.87 MHz'),
    'SDR102': ('-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=204000', 'SDR, card up to 204 MHz'),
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
        kipm = (root / 'emummc.kipm').read_bytes()
        assert f'emummc-overclocking {version} {name}'.encode() in kipm
        target = out / f'{version}-{name}.zip'
        with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as zf:
            zf.write('emummc.kipm', 'bootloader/sys/emummc.kipm')
            zf.write('tools/sdbench/sdbench.nro', 'switch/sdbench.nro')
        print(f'{target.relative_to(root)}: {what}')
    run('make', 'clean', stdout=subprocess.DEVNULL)


if __name__ == '__main__':
    main()
