/* SPDX-License-Identifier: GPL-2.0-only */
#include <stddef.h>
#include <string.h>
#include "sdmmc.h"
#include "mmc.h"
#include "sd.h"
#include "../nx/cache.h"
#include "../utils/ddr_trace.h"
#include "../utils/util.h"
#ifdef EMUMMC_SDR_OC
#include "../soc/clock.h"
#endif

enum { DdrVerifyBytes = DdrVerifyBlocks * 512 };
static u8 verify_backup[DdrVerifyBytes];

static u32 tap_readback(const sdmmc_t *host)
{
    return (host->regs->venclkctl >> 16) & 0xff;
}

static void exclude_tap(u32 used[4], unsigned tap)
{
    if (tap < DdrTapCount)
        used[tap / 32] |= 1u << (tap % 32);
}

/* The caller owns both storage mutexes. A probe can temporarily use an FS
   DMA window as long as its complete contents are saved and restored. */
static char *borrow_dma(unsigned blocks, void *backup)
{
    if (!_current_accessor || !_current_accessor->parent)
        return NULL;
    int index = sdmmc_calculate_fitting_dma_index(_current_accessor, blocks);
    sdmmc_dma_buffer_t *pool = &_current_accessor->parent->dmaBuffers[index];
    size_t bytes = blocks * 512u;
    if (!pool->device_addr_buffer || !pool->device_addr_buffer_masked ||
        pool->device_addr_buffer_size < bytes)
        return NULL;
    armDCacheFlush(pool->device_addr_buffer, bytes);
    memcpy(backup, pool->device_addr_buffer, bytes);
    return pool->device_addr_buffer;
}

static void restore_dma(char *dma, const void *backup, size_t bytes)
{
    memcpy(dma, backup, bytes);
    armDCacheFlush(dma, bytes);
}

static u64 begin_budget(sdmmc_t *host, u64 budget)
{
    u64 old = host->deadline_us;
    host->deadline_us = get_tmr_us() + budget;
    if (old)
        host->deadline_us = MIN(old, host->deadline_us);
    return old;
}

static bool probe_read(sdmmc_storage_t *storage, char *dma, u32 sector, unsigned tap, u64 *hash)
{
    u32 done = 0;
    sdmmc_set_ddr200_tap(storage->sdmmc, tap);
    if (tap_readback(storage->sdmmc) != tap ||
        !sdmmc_storage_transfer(storage, &done, sector, DdrVerifyBlocks, dma, 0) ||
        done != DdrVerifyBlocks)
        return false;
    *hash = ddr_data_checksum((const u8 *)dma, DdrVerifyBytes);
    return true;
}

static int verification_neighbor(ddr_eye_t eye, int tap, int guard, const u32 used[4])
{
    int left = eye.left + guard;
    int right = eye.right - guard;
    if (tap - 1 >= left && tap - 1 <= right && !ddr_tap_passes(used, tap - 1))
        return tap - 1;
    if (tap + 1 >= left && tap + 1 <= right && !ddr_tap_passes(used, tap + 1))
        return tap + 1;
    return ddr_pick_tap_in_range(left, right, used, false);
}

static bool verify_tap(sdmmc_storage_t *storage, ddr_eye_t eye, u32 sector, unsigned tap,
    unsigned guard, u32 used[4])
{
    if (!storage->has_sector_access || storage->sec_cnt < DdrVerifyBlocks)
        return false;
    exclude_tap(used, tap);
    int neighbor = verification_neighbor(eye, tap, guard, used);
    /* A seven-tap eye has only one tap with a three-tap guard. The
       secondary data probe can use the next margin, leaving the primary guarded. */
    if (neighbor < 0)
        neighbor = verification_neighbor(eye, tap, guard - 1, used);
    if (neighbor < 0)
        return false;

    char *dma = borrow_dma(DdrVerifyBlocks, verify_backup);
    if (!dma)
        return false;
    sector = MIN(sector, storage->sec_cnt - DdrVerifyBlocks);
    storage->sdmmc->regs->hostctl2 |= SDHCI_CTRL_TUNED_CLK;
    u64 first, second;
    bool ok = probe_read(storage, dma, sector, tap, &first);
    if (ok) {
        exclude_tap(used, neighbor);
        ok = probe_read(storage, dma, sector, neighbor, &second) && first == second;
    }
    restore_dma(dma, verify_backup, sizeof(verify_backup));
    if (ok) {
        sdmmc_set_ddr200_tap(storage->sdmmc, tap);
        ok = tap_readback(storage->sdmmc) == tap;
    }
    ddr_trace_verify(tap, neighbor, ok);
    return ok;
}

/* Only a guarded tap can be installed. Other passing taps can supply the
   independent checksum or expose why the full-rate eye cannot be used. */
static unsigned verify_full_rate(sdmmc_storage_t *storage, const ddr_history_t *history,
    ddr_eye_t eye, u32 sector, unsigned guard, u32 tried[4])
{
    enum { MaxProbes = 6 };
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    char *dma = borrow_dma(DdrVerifyBlocks, verify_backup);
    if (!dma || !storage->has_sector_access || storage->sec_cnt < DdrVerifyBlocks) {
        policy->tune_failure = DdrDropScratch;
        return SDMMC_INVALID_TAP;
    }

    sector = MIN(sector, storage->sec_cnt - DdrVerifyBlocks);
    host->regs->hostctl2 |= SDHCI_CTRL_TUNED_CLK;
    u64 hashes[MaxProbes];
    u8 taps[MaxProbes];
    bool guarded[MaxProbes];
    unsigned good = 0, applied = SDMMC_INVALID_TAP, partner = SDMMC_INVALID_TAP;
    unsigned relaxed = SDMMC_INVALID_TAP, relaxed_partner = SDMMC_INVALID_TAP;
    bool mismatch = false;
    unsigned first_probe = 255, second_probe = 255;
    policy->tune_failure = DdrDropMargin;
    while (policy->tune_probes < MaxProbes && policy->rate == DdrRateFull) {
        if (host->deadline_us && get_tmr_us() >= host->deadline_us) {
            policy->tune_failure = DdrDropDeadline;
            break;
        }

        int tap = good && guarded[0] ? verification_neighbor(eye, taps[0], guard, tried) :
            ddr_pick_tap(history, tried, guard, true);
        if (tap < 0)
            tap = ddr_pick_tap_in_range(eye.left, eye.right, tried, false);
        if (tap < 0)
            break;

        exclude_tap(tried, tap);
        if (policy->tune_probes == 0)
            first_probe = tap;
        else if (policy->tune_probes == 1)
            second_probe = tap;
        ++policy->tune_probes;
        u64 hash;
        if (!probe_read(storage, dma, sector, tap, &hash)) {
            policy->tune_failure = policy->rate == DdrRateUnknown ? DdrDropLinkLost : DdrDropProbeIo;
            continue;
        }
        bool guarded_tap = tap >= eye.left + (int)guard && tap + (int)guard <= eye.right;
        for (unsigned i = 0; i < good; ++i) {
            if (hash != hashes[i]) {
                mismatch = true;
                continue;
            }
            if (guarded_tap && guarded[i]) {
                applied = taps[i];
                partner = tap;
                policy->narrow_pair = true;
                break;
            }
            if ((guarded_tap || guarded[i]) && relaxed == SDMMC_INVALID_TAP) {
                relaxed = guarded[i] ? taps[i] : tap;
                relaxed_partner = guarded[i] ? tap : taps[i];
            }
        }
        if (applied != SDMMC_INVALID_TAP || (relaxed != SDMMC_INVALID_TAP && policy->tune_probes >= 3))
            break;
        hashes[good] = hash;
        taps[good] = tap;
        guarded[good++] = guarded_tap;
    }
    restore_dma(dma, verify_backup, sizeof(verify_backup));
    if (applied == SDMMC_INVALID_TAP && policy->rate == DdrRateFull && policy->tune_failure != DdrDropDeadline) {
        applied = relaxed;
        partner = relaxed_partner;
    }
    if (applied == SDMMC_INVALID_TAP) {
        if (mismatch && policy->tune_failure != DdrDropDeadline && policy->tune_failure != DdrDropLinkLost)
            policy->tune_failure = DdrDropMismatch;
        if (policy->tune_probes)
            ddr_trace_verify(first_probe, second_probe, false);
        return applied;
    }

    sdmmc_set_ddr200_tap(host, applied);
    bool ok = tap_readback(host) == applied;
    ddr_trace_verify(applied, partner, ok);
    policy->tune_failure = ok ? DdrDropUnknown : DdrDropClockSetup;
    return ok ? applied : SDMMC_INVALID_TAP;
}

static ddr_eye_t scan_eye(sdmmc_storage_t *storage, const ddr_history_t *history,
                          bool local, u32 *raw, u32 *passing, u32 *samples)
{
    sdmmc_t *host = storage->sdmmc;
    unsigned first = 0, end = DdrTapCount;
    ddr_eye_t old = history->count ? history->eyes[0] : (ddr_eye_t){DdrTapCount, 0};
    if (local && ddr_eye_width(old)) {
        int center = (old.left + old.right) / 2;
        first = MAX(0, center - 16);
        end = MIN(DdrTapCount, center + 17);
    }
    *samples = sdmmc_scan_ddr200(host, first, end, raw, passing);
    ddr_eye_t eye = ddr_select_eye(passing, first, first + *samples, DdrRuntimeWidth, old);
    if (first || end < DdrTapCount) {
        if (ddr_eye_width(eye) && eye.left != first && eye.right + 1u < end && *samples == end - first)
            return eye;
        memset(raw, 0, sizeof(u32) * 4);
        memset(passing, 0, sizeof(u32) * 4);
        *samples = sdmmc_scan_ddr200(host, 0, DdrTapCount, raw, passing);
        return ddr_select_eye(passing, 0, *samples, DdrRuntimeWidth, old);
    }
    return eye;
}

static ddr_eye_t scan_after_pad_calibration(sdmmc_storage_t *storage, ddr_eye_t before)
{
    ddr_history_t hint = {.eyes = {before}, .count = 1};
    u32 raw[4] = {0}, passing[4] = {0}, samples;
    ddr_eye_t eye = scan_eye(storage, &hint, true, raw, passing, &samples);
    if (ddr_eye_width(eye) >= SDMMC_SAMPLE_WIN_SIZE_MIN) {
        /* Accept a wider eye only where consecutive scans agree. */
        hint.eyes[0] = eye;
        memset(raw, 0, sizeof(raw));
        memset(passing, 0, sizeof(passing));
        ddr_eye_t confirmed = scan_eye(storage, &hint, true, raw, passing, &samples);
        eye.left = MAX(eye.left, confirmed.left);
        eye.right = MIN(eye.right, confirmed.right);
    }
    return eye;
}

static bool train_link(sdmmc_storage_t *storage, enum DdrRate rate, u8 kind, bool local,
                  u32 sector, int failed_tap, const u32 failed[4])
{
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    bool reduced = rate == DdrRateReduced;
    policy->tune_failure = DdrDropLinkLost;
    policy->tune_probes = 0;
    policy->tune_eye = (ddr_eye_t){DdrTapCount, 0};
    ddr_history_t *history = &policy->history[reduced];
    if (policy->rate == DdrRateUnknown)
        return false;
    bool clock_changed = policy->rate != rate;
    policy->rate = rate;
    if (clock_changed) {
        if (!sdmmc_setup_ddr200_clock(host, reduced)) {
            policy->tune_failure = DdrDropClockSetup;
            policy->rate = DdrRateUnknown;
            return false;
        }
        local = false;
    }
    u32 raw[4] = {0}, passing[4] = {0}, samples;
    u64 started = get_tmr_us();
    ddr_eye_t eye;
    if (kind == DdrSweepInitial) {
        *history = (ddr_history_t){0};
        samples = sdmmc_scan_ddr200(host, 0, DdrTapCount, raw, passing);
        eye = ddr_widest_eye(passing, samples);
    } else {
        eye = scan_eye(storage, history, local, raw, passing, &samples);
    }
    bool recalibrated = false;
    unsigned baseline_width = ddr_eye_width(eye);
    if (rate == DdrRateFull && kind == DdrSweepRecovery &&
        !policy->narrow_recalibrated && !host->handoff_sdma && !host->wake_pending && !host->wake_commands &&
        baseline_width >= 2 * DdrNarrowMargin + 1 && baseline_width < SDMMC_SAMPLE_WIN_SIZE_MIN &&
        sdmmc_recalibrate_ddr200_pads(host)) {
        policy->narrow_recalibrated = recalibrated = true;
        eye = scan_after_pad_calibration(storage, eye);
    }
    if (ddr_eye_width(eye))
        ddr_remember_eye(history, eye);

    bool runtime_full = rate == DdrRateFull && kind != DdrSweepInitial;
    unsigned width = ddr_eye_width(eye);
    policy->tune_eye = eye;
    policy->tune_failure = width ? DdrDropMargin : DdrDropNoEye;
    bool narrow = runtime_full && width >= 2 * DdrNarrowMargin + 1 && width < 2 * DdrTapMargin + 1;
    unsigned guard = narrow ? DdrNarrowMargin : DdrTapMargin;
    unsigned applied = SDMMC_INVALID_TAP;
    if (width >= (kind == DdrSweepInitial ? SDMMC_SAMPLE_WIN_SIZE_MIN : DdrRuntimeWidth)) {
        u32 tried[4] = {0};
        if (failed)
            memcpy(tried, failed, sizeof(tried));
        if (failed_tap >= 0)
            exclude_tap(tried, failed_tap);

        if (runtime_full && !host->handoff_sdma) {
            policy->narrow_pair = false;
            applied = verify_full_rate(storage, history, eye, sector, guard, tried);
        } else
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            int tap = ddr_pick_tap(history, tried, guard, runtime_full);
            if (tap < 0 || policy->rate == DdrRateUnknown)
                break;
            if (kind == DdrSweepInitial) {
                sdmmc_set_ddr200_tap(host, tap);
                host->regs->hostctl2 |= SDHCI_CTRL_TUNED_CLK;
                if (tap_readback(host) == (unsigned)tap && sdmmc_storage_wait_ready(storage, get_tmr_us() + 100000))
                    applied = tap;
                break;
            }
            if (verify_tap(storage, eye, sector, tap, guard, tried)) {
                applied = tap;
                break;
            }
        }
    }
    ddr_trace_policy_sweep(host, eye, applied, kind, policy->drive, started);
    policy->ready = applied != SDMMC_INVALID_TAP;
    policy->narrow = policy->ready && narrow;
    if (policy->ready)
        ddr_trace_stage(DdrReady, host->divisor);
    return policy->ready;
}

static bool train(sdmmc_storage_t *storage, enum DdrRate rate, u8 kind, bool local,
                  u32 sector, int failed_tap)
{
    return train_link(storage, rate, kind, local, sector, failed_tap, NULL);
}

static void remember_functions(sdmmc_storage_t *storage, const u8 *status)
{
    storage->ddr.drive_support = (u16)status[8] << 8 | status[9];
    storage->ddr.power_support = (u16)status[6] << 8 | status[7];
    storage->ddr.drive = status[15] & 15;
    storage->ddr.power = status[15] >> 4;
    ddr_trace_functions(storage->ddr.drive_support, storage->ddr.power_support,
                        storage->ddr.drive, storage->ddr.power);
}

static bool check_ddr_switch(sdmmc_storage_t *storage, u8 status[64], u32 arg)
{
    return sdmmc_sd_switch(storage, status, arg) && status[16] == 0xe0 &&
        ((unsigned)status[0] << 8 | status[1]) <= 800;
}

static bool enter_ddr(sdmmc_storage_t *storage, u8 status[64])
{
    /* Check and set function 14 in command-system group 2. Access group 1
       stays at SDR12. The status block uses the preceding signaling. */
    const u32 no_drive_change = 0x00ffffef;
    u32 arg = no_drive_change;
    if (arg == no_drive_change && !check_ddr_switch(storage, status, arg))
        return false;
    if (!sdmmc_sd_switch(storage, status, arg | 0x80000000) || status[16] != 0xe0) {
        storage->ddr.rate = DdrRateUnknown;
        return false;
    }
    ddr_trace_card(status, true);
    remember_functions(storage, status);
    bool clock = sdmmc_setup_ddr200_clock(storage->sdmmc, false);
    storage->ddr.rate = clock ? DdrRateFull : DdrRateUnknown;
    return clock;
}

static bool enter_from_sdr104(sdmmc_storage_t *storage, u8 status[64])
{
    if (!sdmmc_setup_clock(storage->sdmmc, SDHCI_TIMING_UHS_SDR12) ||
        !sdmmc_sd_switch(storage, status, 0x80fffff0) || status[16] != 0) {
        storage->ddr.rate = DdrRateUnknown;
        return false;
    }
    return enter_ddr(storage, status);
}

static bool set_sdr104(sdmmc_storage_t *storage, u8 status[64])
{
    /* Even an eye too narrow for production can carry the CMD6 status
       block. Park the host at its center before changing both modes. */
    if (storage->ddr.rate >= DdrRateReduced) {
        const ddr_history_t *history = &storage->ddr.history[storage->ddr.rate == DdrRateReduced];
        if (history->count) {
            ddr_eye_t eye = history->eyes[0];
            sdmmc_set_ddr200_tap(storage->sdmmc, (eye.left + eye.right) / 2);
            storage->sdmmc->regs->hostctl2 |= SDHCI_CTRL_TUNED_CLK;
        }
    }

    /* Select standard command system and SDR104 in one SET. Only a
       CRC-checked reply confirming both groups lets us commit the mode. */
    if (!sdmmc_sd_switch(storage, status, 0x80ffff03) || status[16] != 3) {
        storage->ddr.rate = DdrRateUnknown;
        return false;
    }
    storage->ddr.rate = DdrRateSdr104;
    return sdmmc_setup_clock(storage->sdmmc, SDHCI_TIMING_UHS_SDR104) &&
        sdmmc_tuning_execute(storage->sdmmc, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
        sdmmc_storage_wait_ready(storage, get_tmr_us() + 100000);
}

/* There is no SDR104 fallback: retrain 199.68 MHz with a full sweep. If
   the card's mode is unknown, switch it into DDR200 again from SDR12. */
/* Last resort after fallback() fails: switch the card back to SDR104 and
   keep serving I/O there. No background upgrades for the rest of the boot;
   the next power cycle tries DDR200 again. */
static bool serve_sdr104(sdmmc_storage_t *storage, u8 status[64])
{
    ddr_policy_t *policy = &storage->ddr;
    policy->ready = set_sdr104(storage, status);
    if (policy->ready) {
        policy->upgrades = DdrMaxUpgrades;
        storage->csd.busspeed = 104;
    }
    ddr_trace_ladder(policy->rate, policy->ready, policy->unstable, policy->upgrades);
    return policy->ready;
}

static bool fallback(sdmmc_storage_t *storage, u8 status[64])
{
    ddr_policy_t *policy = &storage->ddr;
    policy->ready = false;
    memset(policy->history, 0, sizeof(policy->history));
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (policy->rate != DdrRateFull && !enter_from_sdr104(storage, status))
            continue;
        if (train(storage, DdrRateFull, DdrSweepRecovery, false, 0, -1)) {
            policy->ready = true;
            storage->csd.busspeed = 200;
            policy->blocks = policy->busy_us = 0;
            ddr_trace_stage(DdrReady, storage->sdmmc->divisor);
            ddr_trace_ladder(DdrRateFull, true, policy->unstable, policy->upgrades);
            return true;
        }
        policy->rate = DdrRateUnknown;
    }
    ddr_trace_ladder(policy->rate, false, policy->unstable, policy->upgrades);
    return false;
}

bool sdmmc_ddr200_initial(sdmmc_storage_t *storage, const u8 *functions)
{
    u8 status[64];
    if (!(((u16)functions[10] << 8 | functions[11]) & SD_MODE_UHS_DDR200))
        return false;
    remember_functions(storage, functions);
    /* Boot starts in standard SD signaling. A rejected CHECK leaves it
       there. An ambiguous DDR200 SET invalidates this state in enter_ddr. */
    storage->ddr.rate = DdrRateSdr104;
    if (!enter_ddr(storage, status) ||
        !train(storage, DdrRateFull, DdrSweepInitial, false, 0, -1))
        return fallback(storage, status) && (storage->ddr.capable = true);
    storage->ddr.capable = true;
    storage->csd.busspeed = 200;
    ddr_trace_ladder(DdrRateFull, true, false, 0);
    return true;
}

static bool probe_native_sdr104(sdmmc_storage_t *storage, u8 status[64])
{
    sdmmc_t *host = storage->sdmmc;
    u64 old = begin_budget(host, 120000);
    bool read = sdmmc_sd_switch(storage, status, 0x00ffffff);
    host->deadline_us = old;
    if (read)
        return (status[16] >> 4) == 0;

    /* Native wake can program the SDR104 mode with the tap it sampled
       while the physical link was DDR200. Recheck at a tuned SDR104 tap. */
    old = begin_budget(host, 200000);
    read = sdmmc_setup_clock(host, SDHCI_TIMING_UHS_SDR104) &&
        sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
        sdmmc_sd_switch(storage, status, 0x00ffffff);
    host->deadline_us = old;
    return read && (status[16] >> 4) == 0;
}

static bool train_retained_ddr(sdmmc_storage_t *storage, enum DdrRate rate)
{
    sdmmc_t *host = storage->sdmmc;
    u64 old = begin_budget(host, 500000);
    /* The software rate predates the host reset. Always program the clock. */
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    bool clock = sdmmc_setup_ddr200_clock(host, rate == DdrRateReduced);
    bool ready = clock && sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000);
    storage->ddr.rate = ready ? rate : DdrRateUnknown;
    bool verified = ready && train(storage, rate, DdrSweepHandoff, true, 0, -1);
    host->deadline_us = old;
    return verified;
}

static bool restore_retained_ddr(sdmmc_storage_t *storage, enum DdrRate requested, u8 status[64])
{
    /* Horizon may have restored only the controller. Confirm the retained
       DDR200 link before relying on it to carry the SDR104 switch. */
    bool ok = train_retained_ddr(storage, requested);
    ddr_trace_power(DdrPowerRetained, ok);
    if (!ok)
        storage->ddr.tune_failure = DdrDropWakeCheck;
    return ok || fallback(storage, status);
}

#ifdef EMUMMC_SDR_OC
#ifndef EMUMMC_SDR_MAX_KHZ
#define EMUMMC_SDR_MAX_KHZ 285257
#endif
/* Overclocked SDR104 steps, fastest first, by card clock (SD names modes
   by MB/s: 285.3 MHz is SDR142). Each needs a CAR source the divider can
   make: PLLC4_OUT0 (998.4 MHz) / 1, 1.5, 2, 2.5, 3, 3.5, 4, 4.5 and
   PLLP (408 MHz) / 1, 1.5, 2. */
static const u32 sdr_ladder[] = {998400, 665600, 499200, 408000, 399360, 332800, 285257,
    272000, 249600, 221866, 204000};
enum { SdrProbeBlocks = 2, SdrProbeSpots = 8, SdrPasses = 2 };

static u32 sdr_probe_sector(const sdmmc_storage_t *storage, unsigned spot)
{
    /* Spread over the card, 1 MiB aligned, so the check isn't one sector
       that happens to survive a bad sampling point. */
    u64 span = storage->sec_cnt - SdrProbeBlocks;
    return (u32)((span * spot / SdrProbeSpots) & ~(u64)2047);
}

static u64 sdr_hash(const u8 *data, size_t size)
{
    u64 hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ data[i]) * 0x100000001b3ull;
    return hash;
}

enum SdrSpots { SpotsMatch, SpotsReadFailed, SpotsMismatch };

/* With reference set, records each spot's hash; otherwise every spot must
   match what was recorded. */
static enum SdrSpots sdr_read_spots(sdmmc_storage_t *storage, char *dma, u64 sums[SdrProbeSpots], bool reference)
{
    for (unsigned i = 0; i < SdrProbeSpots; ++i) {
        u32 done = 0;
        if (!sdmmc_storage_transfer(storage, &done, sdr_probe_sector(storage, i), SdrProbeBlocks, dma, 0) ||
            done != SdrProbeBlocks)
            return SpotsReadFailed;
        u64 sum = sdr_hash((const u8 *)dma, SdrProbeBlocks * 512);
        if (reference)
            sums[i] = sum;
        else if (sum != sums[i])
            return SpotsMismatch;
    }
    return SpotsMatch;
}

static bool sdr_back_to_native(sdmmc_storage_t *storage)
{
    sdmmc_t *host = storage->sdmmc;
    return sdmmc_setup_clock(host, SDHCI_TIMING_UHS_SDR104) &&
        sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
        sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000);
}

enum SdrResult { SdrNative, SdrAccepted, SdrLost };

#ifdef EMUMMC_SDR_PROBE
enum { ProbeNoClock = 1, ProbeNoTuning, ProbeNoStatus, ProbeReadFailed, ProbeMismatch,
    ProbeMismatch2, ProbePassed, ProbeLost = 0x80 };

/* Probe build: once per boot, try every step, ignoring the cap, with
   reads only, and record how far each got and the clock the PTO counter
   measured. Writes never run at an unverified clock: the normal ladder
   picks the running clock afterwards. Returns false if the card was lost. */
static bool sdr_probe_all(sdmmc_storage_t *storage, char *dma, u64 sums[SdrProbeSpots])
{
    sdmmc_t *host = storage->sdmmc;
    for (unsigned i = 0; i < sizeof(sdr_ladder) / sizeof(sdr_ladder[0]); ++i) {
        u32 khz = sdr_ladder[i], measured = 0;
        u8 result = ProbeNoClock, tap = 0;
        host->deadline_us = 0;
        begin_budget(host, 300000);
        if (sdmmc_setup_sdr104_trial_clock(host, khz)) {
            measured = clock_sdmmc1_measure_khz();
            result = ProbeNoTuning;
            if (sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK)) {
                tap = tap_readback(host);
                result = ProbeNoStatus;
                if (sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000)) {
                    result = ProbePassed;
                    for (unsigned pass = 0; pass < SdrPasses; ++pass) {
                        enum SdrSpots spots = sdr_read_spots(storage, dma, sums, false);
                        if (spots != SpotsMatch) {
                            result = spots == SpotsReadFailed ? ProbeReadFailed :
                                pass ? ProbeMismatch2 : ProbeMismatch;
                            break;
                        }
                    }
                }
            }
        }
        host->deadline_us = 0;
        begin_budget(host, 300000);
        bool back = sdr_back_to_native(storage);
        ddr_trace_sdr_probe(i, khz, measured, result | (back ? 0 : ProbeLost), tap);
        if (!back)
            return false;
    }
    return true;
}
#endif

static u32 sdr_step_below(u32 khz);

/* Boot record: some consoles pass every check at a step and still hang
   the boot later (an OLED on HOS 21.2.0 at 332.8 MHz: Horizon's own SD
   use fails, ams.mitm aborts with 2002-2002). Nothing the driver sees
   catches that, so the step in use is written down before Horizon runs
   on it and confirmed once the console has run on it for
   SdrConfirmUs. A boot that never confirmed its step was a hang or a
   forced power-off: the next boot stays below that step for good.

   The record lives in the last sector before the first partition (hekate
   leaves the first 16 MiB unpartitioned). It is used only if that sector
   is at least 2048 sectors in, outside every MBR and GPT partition, and
   is all zeros or already ours; otherwise the record is off and the
   ladder stays at or below SdrSafeKhz. */
enum { SdrConfirmUs = 120000000, SdrSafeKhz = 285257, SdrRecordVersion = 1 };
#define SDR_RECORD_MAGIC 0x434F524453554D45ull /* "EMUSDROC" */
typedef struct {
    u64 magic;
    u32 version, card;  /* card: hash of the CID */
    u32 ceiling;        /* steps above this hung a boot; 0: none */
    u32 trying;         /* step this boot runs on, not confirmed yet */
    u32 confirmed;      /* last step a boot confirmed */
    u32 boots;          /* boots that wrote the record */
    u64 check;
} sdr_record_t;

static struct {
    enum { RecordUnread, RecordOff, RecordOn, RecordBypassed /* host tests */ } state;
    u32 sector;
    sdr_record_t rec;
    bool pending;       /* trying written this boot, not confirmed */
    u64 since;
} sdr_boot;

static u64 sdr_hash(const u8 *data, size_t size);

static u64 sdr_record_check(const sdr_record_t *rec)
{
    return sdr_hash((const u8 *)rec, offsetof(sdr_record_t, check));
}

static u32 sdr_card_id(const sdmmc_storage_t *storage)
{
    return (u32)sdr_hash(storage->raw_cid, sizeof(storage->raw_cid)) | 1u;
}

static bool sdr_read1(sdmmc_storage_t *storage, char *dma, u32 sector)
{
    u32 done = 0;
    return sdmmc_storage_transfer(storage, &done, sector, 1, dma, 0) && done == 1;
}

static u32 rd32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u64 rd64(const u8 *p) { return rd32(p) | (u64)rd32(p + 4) << 32; }

/* Lowest first sector of any partition, or 0 if the table can't be read. */
static u64 sdr_first_partition(sdmmc_storage_t *storage, char *dma)
{
    const u8 *b = (const u8 *)dma;
    if (!sdr_read1(storage, dma, 0) || b[510] != 0x55 || b[511] != 0xAA)
        return 0;
    u64 first = ~0ull;
    bool gpt = false;
    for (unsigned i = 0; i < 4; ++i) {
        const u8 *e = b + 446 + i * 16;
        u32 start = rd32(e + 8);
        if (!e[4])
            continue;
        if (e[4] == 0xEE)
            gpt = true;
        else if (start && start < first)
            first = start;
    }
    if (gpt) {
        if (!sdr_read1(storage, dma, 1) || rd64(b) != 0x5452415020494645ull) /* "EFI PART" */
            return 0;
        u64 entries = rd64(b + 0x48);
        u32 count = rd32(b + 0x50), size = rd32(b + 0x54);
        if (size != 128 || count > 128 || entries < 2 || entries > 64)
            return 0;
        for (u32 n = 0; n < count; ++n) {
            if (n % 4 == 0 && !sdr_read1(storage, dma, (u32)entries + n / 4))
                return 0;
            const u8 *e = b + (n % 4) * 128;
            if (!rd64(e) && !rd64(e + 8))
                continue;
            u64 start = rd64(e + 0x20);
            if (start && start < first)
                first = start;
        }
    }
    return first == ~0ull ? 0 : first;
}

static bool sdr_record_write(sdmmc_storage_t *storage, char *dma)
{
    sdr_boot.rec.check = sdr_record_check(&sdr_boot.rec);
    memset(dma, 0, SdrProbeBlocks * 512);
    memcpy(dma, &sdr_boot.rec, sizeof(sdr_boot.rec));
    armDCacheFlush(dma, SdrProbeBlocks * 512);
    u32 done = 0;
    return sdmmc_storage_transfer(storage, &done, sdr_boot.sector, 1, dma, 1) && done == 1;
}

/* At the stock clock, once per boot: find and read the record, and turn
   a step left unconfirmed into a ceiling. */
static void sdr_record_load(sdmmc_storage_t *storage, char *dma)
{
    if (sdr_boot.state != RecordUnread)
        return;
    sdr_boot.state = RecordOff;
    u64 first = sdr_first_partition(storage, dma);
    if (first < 2049 || first > 0xFFFFFFFFull || !sdr_read1(storage, dma, (u32)first - 1))
        return;
    sdr_record_t rec;
    memcpy(&rec, dma, sizeof(rec));
    bool blank = true;
    for (unsigned i = 0; i < 512; ++i)
        blank &= !dma[i];
    bool ours = rec.magic == SDR_RECORD_MAGIC && rec.version == SdrRecordVersion &&
        rec.check == sdr_record_check(&rec);
    if (!blank && !ours)
        return;
    u32 card = sdr_card_id(storage);
    if (!ours || rec.card != card)
        rec = (sdr_record_t){.magic = SDR_RECORD_MAGIC, .version = SdrRecordVersion, .card = card};
    sdr_boot.sector = (u32)first - 1;
    sdr_boot.state = RecordOn;
    if (rec.trying) {
        u32 below = sdr_step_below(rec.trying);
        rec.ceiling = below ? below : 1; /* 1: even the lowest step hung */
        if (rec.confirmed > rec.ceiling)
            rec.confirmed = 0;
        rec.trying = 0;
        sdr_boot.rec = rec;
        /* Written now too, in case no step is accepted this boot. */
        sdr_record_write(storage, dma);
    }
    sdr_boot.rec = rec;
}


/* The highest step this boot may use. */
static u32 sdr_record_top(u32 top)
{
    if (sdr_boot.state == RecordOff)
        return MIN(top, (u32)SdrSafeKhz);
    if (sdr_boot.state != RecordOn)
        return top;
    if (sdr_boot.rec.ceiling)
        return MIN(top, sdr_boot.rec.ceiling);
    return top;
}

/* A step was just accepted: write it down before Horizon runs on it. A
   lower step accepted after one failed this boot also lowers the
   ceiling. Returns false if the write failed (the step is then not
   trusted). */
static bool sdr_record_trying(sdmmc_storage_t *storage, char *dma, u32 khz)
{
    if (sdr_boot.state != RecordOn)
        return true;
    sdr_record_t *rec = &sdr_boot.rec;
    if (sdr_boot.pending && rec->trying == khz)
        return true;
    if (sdr_boot.pending && khz < rec->trying)
        rec->ceiling = khz;
    if (!sdr_boot.pending)
        ++rec->boots;
    rec->trying = khz;
    sdr_boot.pending = true;
    sdr_boot.since = get_tmr_us();
    return sdr_record_write(storage, dma);
}

/* From the I/O path while overclocked: after SdrConfirmUs on the step,
   record it as confirmed. Runs before one of Horizon's writes, borrowing
   its DMA window. */
static void sdr_record_confirm(sdmmc_storage_t *storage, bool writing)
{
    if (sdr_boot.state != RecordOn || !sdr_boot.pending || !writing ||
        get_tmr_us() - sdr_boot.since < SdrConfirmUs)
        return;
    u8 backup[SdrProbeBlocks * 512];
    char *dma = borrow_dma(SdrProbeBlocks, backup);
    if (!dma)
        return;
    sdr_record_t *rec = &sdr_boot.rec;
    u32 trying = rec->trying;
    rec->confirmed = storage->ddr.sdr_khz;
    rec->trying = 0;
    if (sdr_record_write(storage, dma))
        sdr_boot.pending = false;
    else
        rec->trying = trying;
    restore_dma(dma, backup, sizeof(backup));
}

/* Runs with a verified SDR104 link at the stock 199.68 MHz (Horizon's or
   ours). Walks down the ladder from the cap (EMUMMC_SDR_MAX_KHZ, or the
   last accepted step): a step must tune, answer CMD13 and read every
   probe spot back identically twice. A failed step returns to 199.68 MHz
   and retunes before the next one. SdrLost: the card stopped answering
   even there, and the link must be rebuilt. */
static enum SdrResult try_sdr104(sdmmc_storage_t *storage, u8 status[64])
{
    sdmmc_t *host = storage->sdmmc;
    ddr_policy_t *policy = &storage->ddr;
    u8 backup[SdrProbeBlocks * 512];
    if (!storage->has_sector_access || storage->sec_cnt < 4096)
        return SdrNative;
    char *dma = borrow_dma(SdrProbeBlocks, backup);
    if (!dma)
        return SdrNative;

    /* Each step gets its own budget, so steps that fail slowly at the top
       can't starve the ones below or the way back. */
    u64 old = host->deadline_us;
    host->deadline_us = 0;
    begin_budget(host, 300000);
    u64 sums[SdrProbeSpots];
    enum SdrResult result = SdrNative;
    bool reference = sdmmc_sd_switch(storage, status, 0x00ffffff) &&
        status[16] == UHS_SDR104_BUS_SPEED && sdr_read_spots(storage, dma, sums, true) == SpotsMatch;
    if (reference) {
        /* Horizon picks its own power limit; select ours as the DDR200
           path does. */
        remember_functions(storage, status);
        sdmmc_sd_set_current_limit(storage, policy->power_support, status);
#ifdef EMUMMC_SDR_PROBE
        static bool probed;
        if (!probed) {
            probed = true;
            if (!sdr_probe_all(storage, dma, sums))
                result = SdrLost;
        }
        if (result == SdrLost)
            goto done;
#endif
        sdr_record_load(storage, dma);
        u32 top = sdr_record_top(policy->sdr_khz ? policy->sdr_khz : EMUMMC_SDR_MAX_KHZ);
        for (unsigned i = 0; i < sizeof(sdr_ladder) / sizeof(sdr_ladder[0]); ++i) {
            u32 khz = sdr_ladder[i];
            if (khz > top)
                continue;
            host->deadline_us = 0;
            begin_budget(host, 300000);
            bool ok = sdmmc_setup_sdr104_trial_clock(host, khz) &&
                sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
                sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000);
            for (unsigned pass = 0; ok && pass < SdrPasses; ++pass)
                ok = sdr_read_spots(storage, dma, sums, false) == SpotsMatch;
            ok = ok && sdr_record_trying(storage, dma, khz);
            if (ok) {
                policy->sdr_khz = khz;
                policy->sdr_car = clock_sdmmc1_source_reg();
                result = SdrAccepted;
                break;
            }
            host->deadline_us = 0;
            begin_budget(host, 300000);
            if (!sdr_back_to_native(storage)) {
                result = SdrLost;
                break;
            }
        }
    }
#ifdef EMUMMC_SDR_PROBE
done:
#endif
    restore_dma(dma, backup, sizeof(backup));
    host->deadline_us = old;
    return result;
}

/* The last rung of every ladder: with the card on stock SDR104, try the
   overclocked steps. Never fails a working link: a lost card is switched
   back to SDR104 from scratch. Returns whether the link is usable. */
static bool sdr_overclock(sdmmc_storage_t *storage, u8 status[64])
{
    ddr_policy_t *policy = &storage->ddr;
    policy->sdr104_trial_active = false;
    if (policy->sdr104_trial_rejected)
        return true;
    enum SdrResult result = try_sdr104(storage, status);
    policy->sdr104_trial_active = result == SdrAccepted;
    policy->sdr104_trial_rejected = result != SdrAccepted;
    ddr_trace_stage(DdrReady, storage->sdmmc->divisor);
    if (result != SdrLost)
        return true;
    sdmmc_t *host = storage->sdmmc;
    u64 old = host->deadline_us;
    host->deadline_us = 0;
    begin_budget(host, 300000);
    bool ok = set_sdr104(storage, status);
    host->deadline_us = old;
    return ok;
}

static u32 sdr_step_below(u32 khz)
{
    for (unsigned i = 0; i < sizeof(sdr_ladder) / sizeof(sdr_ladder[0]); ++i)
        if (sdr_ladder[i] < khz && sdr_ladder[i] <= EMUMMC_SDR_MAX_KHZ)
            return sdr_ladder[i];
    return 0;
}

/* A data error on an overclocked step: drop to the next step down (and
   verify it), or to stock SDR104 below the last one. */
static bool sdr_recover(sdmmc_storage_t *storage, u8 status[64])
{
    ddr_policy_t *policy = &storage->ddr;
    policy->sdr104_trial_active = false;
    u32 next = sdr_step_below(policy->sdr_khz);
    bool ok = sdr_back_to_native(storage) || set_sdr104(storage, status);
    if (!ok)
        return false;
    if (!next) {
        policy->sdr104_trial_rejected = true;
        return true;
    }
    policy->sdr_khz = next;
    return sdr_overclock(storage, status);
}

/* Horizon (seen on an OLED, HOS 21.2.0) can reprogram SDMMC1's clock
   source after the handoff, to its own 199.68 MHz (PLLC4_OUT0 / 5) with
   the tuned sampling clock cleared, without our cached clock state
   knowing. Checked before every command: put the accepted step back and
   retune, or step down the ladder. */
static bool sdr_guard(sdmmc_storage_t *storage, bool writing)
{
    static u32 overrides;
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    u32 car = clock_sdmmc1_source_reg();
    if (car == policy->sdr_car && (host->regs->hostctl2 & SDHCI_CTRL_TUNED_CLK)) {
        sdr_record_confirm(storage, writing);
        return true;
    }
    u64 old = host->deadline_us;
    host->deadline_us = 0;
    begin_budget(host, 300000);
    bool powersave = host->powersave_enabled;
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    clock_sdmmc_invalidate_clock_source(SDMMC_1);
    bool ok = sdmmc_setup_sdr104_trial_clock(host, policy->sdr_khz) &&
        sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
        sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000);
    if (ok) {
        policy->sdr_car = clock_sdmmc1_source_reg();
    } else {
        u8 status[64];
        ok = sdr_recover(storage, status);
    }
    sdmmc_card_clock_powersave(host, powersave);
    host->deadline_us = old;
    ddr_trace_sdr_override(++overrides, car, ok);
    policy->ready = ok;
    return ok;
}

/* Cards without DDR200: Horizon's open leaves stock SDR104; overclock it. */
bool sdmmc_sdr_overclock_after_open(sdmmc_storage_t *storage)
{
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    policy->resume_rate = DdrRateUnknown;
    policy->sdr104_trial_active = false;
    if (!policy->ready || policy->sdr104_trial_rejected)
        return policy->ready;
    u8 backup[512], status[64];
    char *dma = borrow_dma(1, backup);
    if (!dma)
        return policy->ready;
    bool previous_sdma = host->handoff_sdma;
    host->handoff_sdma = true;
    u64 old = begin_budget(host, 1500000);
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    policy->ready = sdr_overclock(storage, status);
    restore_dma(dma, backup, sizeof(backup));
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_ENABLE);
    host->deadline_us = old;
    host->handoff_sdma = previous_sdma;
    return policy->ready;
}
#endif

bool sdmmc_ddr200_handoff(sdmmc_storage_t *storage)
{
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    u8 backup[512], status[64];
    char *dma = borrow_dma(1, backup);
    if (!dma)
        return false;
    /* Horizon owns the SD address space during the handoff. Use its
       existing DMA buffers until the card and host agree on the mode. */
    bool previous_sdma = host->handoff_sdma;
    host->handoff_sdma = true;
    policy->narrow_pair = false;
    u64 old = begin_budget(host, 1500000);
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    enum DdrRate requested = policy->resume_rate;
#ifdef EMUMMC_SDR_OC
    policy->sdr104_trial_active = false;
#endif
    if (requested == DdrRateUnknown && policy->unstable)
        requested = policy->rate;
    if (requested == DdrRateUnknown)
        requested = DdrRateFull;
#ifdef EMUMMC_SDR_OC
    /* SDR build: keep Horizon's SDR104 link after its open, then
       overclock it. */
    requested = DdrRateSdr104;
#endif
    policy->rate = DdrRateSdr104;
    policy->ready = false;
    policy->blocks = policy->busy_us = 0;
    ddr_trace_reassert();

    bool want_ddr = policy->capable && requested >= DdrRateReduced;
    bool ok = false;
    if (want_ddr)
        sdmmc_ddr200_restore_host_cfg(host);
    bool standard = probe_native_sdr104(storage, status);
    if (standard && want_ddr) {
        remember_functions(storage, status);
        sdmmc_sd_set_current_limit(storage, policy->power_support, status);
        if (enter_from_sdr104(storage, status)) {
            /* A fresh CMD6 switch starts a new link. The pre-handoff
               samples can force the tap too far right as the eye contracts. */
            memset(policy->history, 0, sizeof(policy->history));
            ok = train(storage, requested, DdrSweepHandoff, false, 0, -1);
        }
        if (!ok)
            ok = fallback(storage, status);
        /* The card can't hold DDR200 after Horizon's open. Serve this
           power cycle at SDR104 rather than failing every SD access. */
        if (!ok)
            ok = serve_sdr104(storage, status);
    } else if (standard) {
        /* Horizon has already completed its native SDR104 init. Reuse the
           standard timing while keeping our serialized emuMMC transport. */
        ok = sdmmc_setup_clock(host, SDHCI_TIMING_UHS_SDR104) &&
             sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
             sdmmc_storage_wait_ready(storage, get_tmr_us() + 100000);
        storage->csd.busspeed = 104;
    } else if (want_ddr) {
        ok = restore_retained_ddr(storage, requested, status);
    }
    if (!ok && standard && !want_ddr && policy->rate == DdrRateSdr104)
        ok = set_sdr104(storage, status);
#ifdef EMUMMC_SDR_OC
    if (ok && policy->rate == DdrRateSdr104)
        ok = sdr_overclock(storage, status);
#endif
    restore_dma(dma, backup, sizeof(backup));
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_ENABLE);
    host->deadline_us = old;
    host->handoff_sdma = previous_sdma;
    policy->ready = ok;
    if (ok) {
        storage->csd.busspeed = policy->rate >= DdrRateReduced ? 200 : 104;
        policy->resume_rate = DdrRateUnknown;
        ddr_trace_stage(DdrReady, host->divisor);
    }
    ddr_trace_ladder(policy->rate, ok, policy->unstable, policy->upgrades);
    return ok;
}

bool sdmmc_ddr200_prepare_suspend(sdmmc_storage_t *storage)
{
    ddr_policy_t *policy = &storage->ddr;
    if (!policy->ready)
        return false;
    policy->resume_rate = policy->rate;
#ifdef EMUMMC_SDR_OC
    /* Sleep with Horizon's clock and tuning: wake starts from its state. */
    if (policy->sdr104_trial_active) {
        sdmmc_t *host = storage->sdmmc;
        u64 old = begin_budget(host, 350000);
        bool powersave = host->powersave_enabled;
        sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
        bool ok = sdmmc_setup_clock(host, SDHCI_TIMING_UHS_SDR104) &&
            sdmmc_tuning_execute(host, SDHCI_TIMING_UHS_SDR104, MMC_SEND_TUNING_BLOCK) &&
            sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000);
        sdmmc_card_clock_powersave(host, powersave);
        host->deadline_us = old;
        policy->ready = ok;
        return ok;
    }
#endif
    if (policy->rate == DdrRateSdr104)
        return true;
    if (policy->rate < DdrRateReduced)
        return false;

    u8 backup[512], status[64];
    char *dma = borrow_dma(1, backup);
    if (!dma)
        return false;
    sdmmc_t *host = storage->sdmmc;
    u64 old = begin_budget(host, 350000);
    bool powersave = host->powersave_enabled;
    bool previous_sdma = host->handoff_sdma;
    host->handoff_sdma = true;
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    bool ok = sdmmc_storage_wait_ready(storage, get_tmr_us() + 50000) &&
        set_sdr104(storage, status);
    restore_dma(dma, backup, sizeof(backup));
    sdmmc_card_clock_powersave(host, powersave);
    host->deadline_us = old;
    host->handoff_sdma = previous_sdma;
    policy->ready = ok;
    if (ok) {
        ddr_trace_clock_drop(policy->resume_rate, DdrRateSdr104, DdrDropSuspend, 0, (ddr_eye_t){DdrTapCount, 0});
        storage->csd.busspeed = 104;
        ddr_trace_stage(DdrReady, host->divisor);
    }
    return ok;
}

bool sdmmc_ddr200_profile_ready(const sdmmc_storage_t *storage)
{
    return storage->ddr.ready;
}

static bool recover_io(sdmmc_storage_t *storage, u32 sector, bool degrade, const u32 failed[4])
{
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
    enum DdrRate rate = policy->rate;
    bool trial = false;
#ifdef EMUMMC_SDR_OC
    trial = policy->sdr104_trial_active;
#endif
    if ((!policy->ready || rate < DdrRateReduced) && !trial)
        return false;
    u8 backup[512], status[64];
    char *dma = borrow_dma(1, backup);
    if (!dma)
        return false;

    int failed_tap = tap_readback(host);
    u64 old = begin_budget(host, 1500000);
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    ddr_trace_read_recovery(host, false);
    if (!trial && degrade) {
        policy->tune_failure = failed ? DdrDropRetryLimit : DdrDropDiagnostic;
        policy->tune_probes = 0;
        if (failed)
            for (unsigned i = 0; i < 4; ++i)
                policy->tune_probes += __builtin_popcount(failed[i]);
        policy->tune_eye = policy->history[rate == DdrRateReduced].count ?
            policy->history[rate == DdrRateReduced].eyes[0] : (ddr_eye_t){DdrTapCount, 0};
    }
    bool ok;
#ifdef EMUMMC_SDR_OC
    if (trial)
        ok = sdr_recover(storage, status);
    else
#endif
    ok = (!degrade && train_link(storage, rate, DdrSweepRecovery, true, sector, failed_tap, failed)) ||
        fallback(storage, status) || serve_sdr104(storage, status);
    if (ok)
        ddr_trace_read_recovery(host, true);
    policy->blocks = policy->busy_us = 0;
    restore_dma(dma, backup, sizeof(backup));
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_ENABLE);
    host->deadline_us = old;
    return ok;
}

bool sdmmc_ddr200_retry_io(sdmmc_storage_t *storage, u32 sector, u32 failed[4], bool exhausted)
{
    exclude_tap(failed, tap_readback(storage->sdmmc));
    return recover_io(storage, sector, exhausted, failed);
}

/* Like Hekate, the link is tuned once and retuned only after a data
   error, so ordinary I/O needs no work here. The one exception is a link
   that recovery left below full rate: after a quiet period, a read tries
   to bring it back to 199.68 MHz. */
bool sdmmc_ddr200_before_io(sdmmc_storage_t *storage, u32 sector, bool writing)
{
    ddr_policy_t *policy = &storage->ddr;
    sdmmc_t *host = storage->sdmmc;
#ifdef EMUMMC_SDR_OC
    if (policy->ready && policy->sdr104_trial_active)
        return sdr_guard(storage, writing);
#endif
    if (!policy->capable || !policy->ready)
        return policy->ready;

    u64 now = get_tmr_us();
    if (writing) {
        policy->last_write = now;
        return true;
    }
    if (!ddr_should_upgrade(policy, now))
        return true;
    u8 backup[512], status[64];
    char *dma = borrow_dma(1, backup);
    if (!dma)
        return true;

    u64 old = begin_budget(host, 1500000);
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_DISABLE);
    enum DdrRate was = policy->rate;
    ++policy->upgrades;
    policy->retry_at = get_tmr_us() + ddr_retry_delay(policy->upgrades);
    ddr_trace_ladder(DdrRateFull, false, policy->unstable, policy->upgrades);
    if (was != DdrRateSdr104 || enter_from_sdr104(storage, status)) {
        if (!train(storage, DdrRateFull, DdrSweepUpgrade, false, sector, -1)) {
            if (!fallback(storage, status))
                serve_sdr104(storage, status);
        } else
            storage->csd.busspeed = 200;
    } else {
        policy->ready = policy->rate == DdrRateSdr104 && set_sdr104(storage, status);
    }
    ddr_trace_ladder(policy->rate, policy->ready, policy->unstable, policy->upgrades);
    policy->blocks = policy->busy_us = 0;
    restore_dma(dma, backup, sizeof(backup));
    sdmmc_card_clock_powersave(host, SDMMC_POWER_SAVE_ENABLE);
    host->deadline_us = old;
    return policy->ready;
}

void sdmmc_ddr200_count_io(sdmmc_storage_t *storage, u32 blocks, u64 elapsed)
{
    storage->ddr.blocks = MIN((u64)storage->ddr.blocks + blocks, 0xffffffffu);
    storage->ddr.busy_us = MIN(storage->ddr.busy_us + elapsed, 0xffffffffu);
    storage->ddr.last_io = get_tmr_us();
}



