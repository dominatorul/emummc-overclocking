<div align="center">

# emummc-overclocking

**Faster SD card access for emuMMC on the Nintendo Switch**

[![Latest release](https://img.shields.io/github/v/release/dominatorul/emummc-overclocking?style=for-the-badge&color=2ea44f)](https://github.com/dominatorul/emummc-overclocking/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/dominatorul/emummc-overclocking/total?style=for-the-badge&color=blue)](https://github.com/dominatorul/emummc-overclocking/releases)
[![Stars](https://img.shields.io/github/stars/dominatorul/emummc-overclocking?style=for-the-badge&color=yellow)](https://github.com/dominatorul/emummc-overclocking/stargazers)
[![License: GPLv2](https://img.shields.io/github/license/dominatorul/emummc-overclocking?style=for-the-badge)](LICENSE)

[![SDBench results](https://img.shields.io/badge/SDBench-results-8A2BE2?style=for-the-badge)](https://dominatorul.github.io/sdbench-results/)
[![Issues](https://img.shields.io/github/issues/dominatorul/emummc-overclocking?style=for-the-badge)](https://github.com/dominatorul/emummc-overclocking/issues)
[![Last commit](https://img.shields.io/github/last-commit/dominatorul/emummc-overclocking?style=for-the-badge)](https://github.com/dominatorul/emummc-overclocking/commits/main)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support_me-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/dominatorul)

[Download](https://github.com/dominatorul/emummc-overclocking/releases/latest) ·
[Which build](#which-build) ·
[Install](#install) ·
[Testing](#testing) ·
[Results](https://dominatorul.github.io/sdbench-results/) ·
[Report a problem](https://github.com/dominatorul/emummc-overclocking/issues/new?template=test-report.md)

</div>

A fork of [emuMMC](https://github.com/m4xw/emuMMC) that runs your SD card
faster than Horizon does. Horizon reads at about 90 MB/s; this fork
reaches **148–177 MB/s** with DDR200 cards and **115–177 MB/s** with any
other card.

<a href="https://dominatorul.github.io/sdbench-results/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://dominatorul.github.io/sdbench-results/summary-dark.svg">
    <img alt="Best SDBench result per SD card" src="https://dominatorul.github.io/sdbench-results/summary-light.svg">
  </picture>
</a>

Every result is on the **[SDBench results page](https://dominatorul.github.io/sdbench-results/)**.

## Which build

**Your card supports DDR200** ([check here](https://wiki.switchroot.org/wiki/sd-card-guide)): use a DDR build.

| Build | Card clock | |
|---|---|---|
| DDR250 | 249.6 MHz | Faster, if your card holds it |
| **DDR200** | **199.68 MHz** | **Start here** |
| DDR166 | 166.4 MHz | If DDR200 gives errors |

**Any other card**, SanDisk included: use an SDR build.

| Build | Card clock | |
|---|---|---|
| SDR250 | 499.2 MHz | Faster, if your card holds it |
| **SDR204** | **408 MHz** | **Start here** |
| SDR166 | 332.8 MHz | If SDR204 doesn't run |
| SDR142 | 285.26 MHz | If SDR166 doesn't run |

Each build runs at its own clock only. If one doesn't boot or SDBench
shows errors, restore your backup from a PC and go one row down.

## Install

The emuMMC filesystem tables cover Horizon OS 1.0.0 through 23.6.0.

1. Download a zip from the
   [latest release](https://github.com/dominatorul/emummc-overclocking/releases/latest).
2. Back up `bootloader/sys/emummc.kipm` and any existing
   `atmosphere/emummc.kip` from your SD card.
3. Copy the zip's contents to the root of your SD card.
4. On **23.6.0**, launch `fusee.bin` from
   [Atmosphère 1.12.3](https://github.com/Atmosphere-NX/Atmosphere/releases/tag/1.12.3)
   with emuMMC enabled. Fusee loads `atmosphere/emummc.kip`.
   Hekate 6.5.5 can launch the Fusee payload from its Payloads menu.

For firmware supported by Hekate's direct boot, use an entry like this
to load `bootloader/sys/emummc.kipm`.

```ini
[CFW on emuMMC]
pkg3=atmosphere/package3
emummcforce=1
```

To go back, restore your backups. If you had no `atmosphere/emummc.kip`
before installing, delete it to use the emuMMC bundled with Atmosphère.

## Testing

Each zip includes SDBench (`switch/sdbench.nro`).

1. Set CPU **1785 MHz** and RAM **1600 MHz** (sys-clk or Horizon OC).
2. Hold **R** while starting a game, open SDBench and let it run until
   `Done.`
3. Use the console for a few minutes, then sleep and wake it.
4. Comparing builds: copy the next zip, reboot and run SDBench again.
5. [Submit your log](https://github.com/dominatorul/sdbench-results/issues/new?template=submit.yml)
   (`/bench/sdbench.log`) to the results page and pick the build you tested.

**Problems** (hang, crash, errors in SDBench): while it happens, hold
**VOL+ and VOL−** for three seconds, then release. This saves a report in
`atmosphere/fatal_errors`. [Open an issue](https://github.com/dominatorul/emummc-overclocking/issues/new?template=test-report.md)
with the build name, your SDBench log, the newest `report_*.bin`, and your
card and console.

## Building

Needs devkitPro (devkitA64, libnx).

```sh
python3 tools/build-variants.py v1.0.4          # every build, into out/
python3 tools/build-variants.py v1.0.4 SDR142   # just one
sh tests/run.sh                                 # host tests
```

The builds and their clocks are at the top of
[tools/build-variants.py](tools/build-variants.py). How the driver works:
[DDR200.md](DDR200.md).

## Credits

- **Dominatorul** — Development and maintenance of this fork.
- **CTCaer** — Original DDR200 implementation in [Hekate](https://github.com/CTCaer/hekate/blob/8e1392df4569ac501a115867056b13c361429e9e/bdk/storage/sdmmc.c#L1388).
- **Lightos** — [First DDR200 port to Horizon OS](https://github.com/Lightos1/emuMMC_ddr200).
- **Souldbminer** — First SDR200 implementation.
- **HAZEL** — Development and debugging assistance.
- **m4xw** — Original emuMMC implementation.
- **SciresM** and **hexkyz** — FS offsets and research.
- **naehrwert** — Original Hekate SDMMC driver.
- **jakibaki** — KIP injection proof of concept.
- **switchbrew** and **devkitPro** — Toolchain and development resources.

## Support

If this made your Switch faster, a star helps others find it. Tips keep
development going:

<a href="https://ko-fi.com/dominatorul"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support me on Ko-fi" height="36"></a>

[![Star History](https://api.star-history.com/svg?repos=dominatorul/emummc-overclocking&type=Date)](https://star-history.com/#dominatorul/emummc-overclocking&Date)

## License

GPLv2. See [LICENSE](LICENSE).
