# emummc-overclocking

A fork of [emuMMC](https://github.com/m4xw/emuMMC) that runs the SD card
faster than Horizon OS does. Horizon uses SDR104 at 199.68 MHz, about
100 MB/s. This fork offers two ways past that, each at several clocks:

- **DDR builds** run the card in DDR200 mode, which moves data on both
  clock edges. It is built on the DDR200 support in Hekate's SD driver.
  DDR200 reads at **148–177 MB/s** on the cards tested so far.
- **SDR builds** keep Horizon's SDR104 mode and raise its clock, for cards
  that can't run DDR200. SDR142 (285.26 MHz) reads at about **115–119 MB/s**
  on the cards tested so far.

Modes are named by MB/s, as the SD spec does: DDR200 runs the card at
199.68 MHz, SDR142 at 285.26 MHz.

## Performance

The best SDBench result for each card tested so far, updated from the
**[SDBench results page](https://dominatorul.github.io/sdbench-results/)**
whenever a result is added:

<a href="https://dominatorul.github.io/sdbench-results/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://dominatorul.github.io/sdbench-results/summary-dark.svg">
    <img alt="Best SDBench result per SD card with emummc-overclocking" src="https://dominatorul.github.io/sdbench-results/summary-light.svg">
  </picture>
</a>

The page has every result, all seven tests, and filters for emuMMC version,
console and clocks. [Submit yours](https://github.com/dominatorul/sdbench-results/issues/new?template=submit.yml)
with SDBench 1.2.3 or newer; the recommended test is CPU 1785 MHz and RAM
1600 MHz.

The card limits sequential reads: the PRO Ultimate reads about 20% faster
than the PRO Plus on the same driver. The driver keeps a card read running
behind every Horizon read, so the card never waits for Horizon. Small writes
match or beat Nintendo's own driver: with stock emuMMC on the PRO Plus, 4 KiB
overwrites ran at 1.79 MB/s and new-file writes at 1.01 MB/s, against 1.95
and 1.01 MB/s with v1.0.2.

## Builds

Each release has one zip per build, named `<version>-<build>.zip`. A zip
holds `bootloader/sys/emummc.kipm` and `switch/sdbench.nro` in their SD
card folders.

| Build | Mode | Card clock | Starts in | If it fails |
|---|---|---|---|---|
| DDR250 | DDR | 249.6 MHz | DDR | DDR166, then stock SDR104 |
| DDR204 | DDR | 204 MHz | DDR | DDR166, then stock SDR104 |
| **DDR200** | DDR | 199.68 MHz | DDR | DDR166, then stock SDR104 |
| DDR166 | DDR | 166.4 MHz | DDR | DDR142, then stock SDR104 |
| DDR142 | DDR | 142.6 MHz | DDR | DDR125, then stock SDR104 |
| SDR250 | SDR | up to 499.2 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR204 | SDR | up to 408 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR200 | SDR | up to 399.36 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR166 | SDR | up to 332.8 MHz | stock SDR104 | each lower SDR step, then stock |
| **SDR142** | SDR | up to 285.26 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR136 | SDR | up to 272 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR125 | SDR | up to 249.6 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR111 | SDR | up to 221.87 MHz | stock SDR104 | each lower SDR step, then stock |
| SDR102 | SDR | up to 204 MHz | stock SDR104 | stock SDR104 |

DDR200 and SDR142 are the builds tested the most. How far a card goes
above them depends on the card and the console: one Samsung EVO Select
read back correctly up to 499.2 MHz on a Switch Lite, while a Samsung PRO
Plus stopped at 332.8 MHz on an OLED.

### How the SDR builds pick a clock

The card starts at stock SDR104 and is never put in DDR mode. After
Horizon opens the card, the driver tries the build's clock, then each
lower step (408, 399.36, 332.8, 285.26, 272, 249.6, 221.87, 204 MHz), and
keeps the first one where tuning passes and eight spots across the card
read back identically twice. A data error at runtime drops one step;
below 204 MHz it runs at stock SDR104.

Some consoles pass those checks at a clock and still hang the boot later,
in Horizon's own SD handling (a Switch OLED on HOS 21.2.0 at 332.8 MHz).
The driver can't see that happen, so it keeps a boot record: the clock in
use is written down before Horizon runs on it and confirmed after two
minutes of use. If a boot never confirmed its clock, the next boot stays
below that clock from then on. A clock that hangs the boot therefore
costs one hang, after which the console boots one step lower.

The record is one sector in the unpartitioned space before the first
partition (Hekate leaves 16 MiB there). It is only used if that sector
is empty or already holds a record. Without it, the SDR builds stop at
285.26 MHz. Moving to another card starts a new record.

## Choosing and testing a build

1. Back up `bootloader/sys/emummc.kipm`, so you can restore it from a PC.
2. Start with **DDR200** if your card supports DDR200 (see
   [SD cards](#sd-cards)), or **SDR142** if it doesn't.
3. Copy the contents of the zip to the root of the SD card, replacing
   `emummc.kipm`.
4. Boot, start SDBench through title override (hold **R** while starting a
   game) and run the full test. Use the console for a few minutes, then
   sleep and wake it.
5. If everything works, try the next build up (DDR204, DDR250; or SDR166,
   SDR200, SDR204, SDR250) and compare the SDBench logs. SDR builds above
   SDR142 may hang the first boot on some consoles; force it off (hold
   **POWER** for 12 seconds) and boot again, as described above.
6. If a build doesn't boot, or SDBench reports errors, go back to the
   last one that worked.

For any crash or hang, hold **VOL+ and VOL−** for three seconds while it
happens, then release both. This saves the driver's trace to
`atmosphere/fatal_errors`. Please
[open an issue](https://github.com/dominatorul/emummc-overclocking/issues/new?template=test-report.md)
with the build name, the SDBench log, the newest `report_*.bin` there, and
your card, console and firmware versions.

## Status

- **Tested setup:** Samsung PRO Plus on HOS 21.2.0, Atmosphère 1.12.2 and
  Hekate 6.5.5, Samsung PRO Ultimate on HOS 16.0.3 (both on a Switch OLED),
  and Samsung EVO Select on a Switch Lite with HOS 23.0.1. See the
  [results page](https://dominatorul.github.io/sdbench-results/) for more.
- **SDR142:** 118.6 MB/s sequential reads with a Samsung PRO Plus on a
  Switch OLED, 115 MB/s with a Samsung EVO Select on a Switch Lite, no
  errors on either.
- **Supported HOS:** 1.0.0 to 23.5.0, from the mainline emuMMC FS tables.
- **Boot:** Hekate launches Atmosphère directly with `emummcforce=1`.
  Fusée isn't needed.

## SD cards

DDR builds need a card that supports DDR200. Check the
[Switchroot SD card guide](https://wiki.switchroot.org/wiki/sd-card-guide)
before buying or installing: it lists which cards run DDR200 on the Switch.
SanDisk cards need DLL sync, which the Tegra X1 SD controller can't do, so
they don't run DDR200 on the Switch. Use an SDR build with them.

SDR builds work with any UHS-I card that runs SDR104.

## Features

- DDR at the build's clock with manual tap tuning, as in Hekate. The
  driver centers the widest passing CMD19 window and retunes only after a
  data error.
- SDR104 overclocking with a verified clock ladder, a boot record and a
  guard that restores the clock if Horizon reprograms it (seen on a
  Switch OLED with HOS 21.2.0).
- ADMA2 for all ordinary SD transfers.
- **Background read streaming.** Horizon never asks for more than 512 KiB
  at a time, and the card waits about 0.5 ms before each command. The
  driver recognises sequential readers (up to four at once, so metadata
  reads don't break a game's data stream) and keeps the next 1 MiB card
  read running while Horizon copies out the previous one. It pauses while
  Horizon writes next to the data it reads, so small writes never wait
  behind a background read.
- **SD card write cache** (DDR builds). SD 6.0 cards (all A2 cards) can
  take writes into their own RAM. The driver turns the cache on and
  flushes it after every write to the emuMMC NAND image, 100–200 ms after
  the last SD write, and before sleep. A hard power cut can lose SD writes
  from the last 200 ms; emuMMC system and save data is always flushed
  first. Cards that list no cache, such as the Samsung PRO Plus tested,
  are left alone.
- Sleep and wake support. The link is handed back at stock SDR104 before
  sleep and raised again after wake.
- A diagnostic trace. Hold **VOL+ and VOL−** for three seconds, then
  release both to save a report to `atmosphere/fatal_errors`. Decode it
  with `python3 tools/read-ddr-trace.py report_*.bin`.

The upstream emuMMC features are unchanged: raw-partition and file-based
emuMMC, `/Nintendo` folder redirection and exosphere-based configuration.

## SDBench results

To add your card to the
[SDBench results page](https://dominatorul.github.io/sdbench-results/),
[submit your SDBench log there](https://github.com/dominatorul/sdbench-results/issues/new?template=submit.yml)
with just your name. SDBench 1.2.3 and newer log the card (from its CID,
as Hekate shows it), console model, CPU/GPU/RAM clocks, emuMMC build and
firmware, and end each run with a log check, so the page reads everything
from the log and rejects edited ones. The recommended test is CPU 1785 MHz
and RAM 1600 MHz, through title override.

## Installing

1. Download a build's zip from the
   [latest release](https://github.com/dominatorul/emummc-overclocking/releases/latest)
   (see [Choosing and testing a build](#choosing-and-testing-a-build)).
2. Back up `bootloader/sys/emummc.kipm` on the SD card.
3. Copy the contents of the zip to the root of the SD card.
4. Add or keep a Hekate entry like this:

   ```ini
   [CFW on emuMMC]
   pkg3=atmosphere/package3
   emummcforce=1
   ```

To roll back, restore the backup.

## Building

You need devkitPro with devkitA64 and libnx.

```sh
python3 tools/build-variants.py v1.0.3          # every build, into out/
python3 tools/build-variants.py v1.0.3 SDR142   # only the ones named
```

The builds and their clocks are listed in `VARIANTS` at the top of
[tools/build-variants.py](tools/build-variants.py). One build by hand:

```sh
make clean
make -j4 TEST_FLAGS="-DEMUMMC_SDR_OC -DEMUMMC_SDR_MAX_KHZ=285257"
python3 tools/package-build.py
```

`EMUMMC_DDR200_SRC_KHZ` sets the DDR module clock (the card runs at half
of it), and `EMUMMC_SDR_OC` with `EMUMMC_SDR_MAX_KHZ` makes an SDR build.
Every clock must be an entry in the clock table in
[source/soc/clock.c](source/soc/clock.c). Each `emummc.kipm` carries its
version (`DDR200_VERSION=...` on the make line) so SDBench can name it.
Run the host tests with `sh tests/run.sh` (clang with ASan and UBSan).

SDBench, the benchmark used for the numbers above, lives in
[tools/sdbench](tools/sdbench). Build it with `make -C tools/sdbench`.

See [DDR200.md](DDR200.md) for how the link, recovery, streaming and
trace work.

## Credits

- **Dominatorul** develops and maintains this fork.
- **CTCaer** wrote the original DDR200 implementation in
  [Hekate](https://github.com/CTCaer/hekate/blob/8e1392df4569ac501a115867056b13c361429e9e/bdk/storage/sdmmc.c#L1388).
- **Lightos** wrote the [first DDR200 port to Horizon OS](https://github.com/Lightos1/emuMMC_ddr200).
- **HAZEL** helped with development and debugging.
- **m4xw** wrote emuMMC. **SciresM** and **hexkyz** provided FS offsets and
  research. **naehrwert** wrote the original Hekate SDMMC driver.
  **jakibaki** wrote the KIP injection PoC. **switchbrew** and
  **devkitPro** provided the toolchain.

## License

GPLv2. See [LICENSE](LICENSE).
