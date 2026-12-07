# emummc-overclocking

A fork of [emuMMC](https://github.com/m4xw/emuMMC) that runs your SD card
faster than Horizon does. Horizon reads at about 100 MB/s; this fork
reaches **148–177 MB/s** with DDR200 cards and **115–119 MB/s** with any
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

1. Download a zip from the
   [latest release](https://github.com/dominatorul/emummc-overclocking/releases/latest).
2. Back up `bootloader/sys/emummc.kipm` from your SD card.
3. Copy the zip's contents to the root of your SD card.
4. Boot emuMMC from Hekate with an entry like:

   ```ini
   [CFW on emuMMC]
   pkg3=atmosphere/package3
   emummcforce=1
   ```

To go back, restore your `emummc.kipm` backup.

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
python3 tools/build-variants.py v1.0.3          # every build, into out/
python3 tools/build-variants.py v1.0.3 SDR142   # just one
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
  
## License

GPLv2. See [LICENSE](LICENSE).
