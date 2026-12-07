---
name: Test report
about: Share benchmark results, a trace, or a crash with a release or test build
title: "[Test] <card model> on <build, e.g. v1.0.3-SDR142>"
labels: test report
---

**Setup**

- emummc-overclocking build (zip name):
- SD card (brand, model, size):
- Console (Erista / Mariko, model):
- HOS / Atmosphère / Hekate versions:
- emuMMC type (partition or file):

**Results**

Also submit your SDBench log to the
[results page](https://github.com/dominatorul/sdbench-results/issues/new?template=submit.yml)
so it can be compared with other cards.

- SDBench log (`/bench/sdbench.log`), including the write tests. Say whether
  you ran it from the album or through title override (hold R while starting
  a game); title override is recommended too:
- DDR200 trace: hold VOL+ and VOL− for 3 seconds and attach the newest
  `atmosphere/fatal_errors/report_*.bin`. Avoid a HOC with a `secmon` entry
  for this step, it can hang. If no report is written, set
  `enable_sd_card_logging=u8!0x1` in `atmosphere/config/system_settings.ini`.
- The same tests without DDR200 (stock `emummc.kipm`), if you can:
- Game install speed, game boot and loading times, before and after:

**Problems**

Crashes, hangs, instability or anything unexpected, with steps to reproduce:
