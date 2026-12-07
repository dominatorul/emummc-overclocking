/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "../source/emmc/sdmmc_ddr200.c"

/* A card that tunes and reads correctly up to max_khz. Above it, either
   tuning fails or reads come back corrupted, depending on the case. */
enum { NativeClock = 199680, Sectors = 1 << 20 };
static sdmmc_t host;
static sdmmc_storage_t card = {.sdmmc = &host, .has_sector_access = true, .sec_cnt = Sectors};
static char window[1024];
static mmc_obj_t dma = {.dmaBuffers = {{
    .device_addr_buffer = window,
    .device_addr_buffer_size = sizeof(window),
    .device_addr_buffer_masked = window,
}}};
static sdmmc_accessor_t accessor = {.parent = &dma};
sdmmc_accessor_t *_current_accessor = &accessor;

static struct {
    u32 max_khz;
    bool tuning_fails_above, wrong_mode, dead_at_native;
} card_model;
static unsigned reads, power_sets, natives, tried[16], ntried;
static t210_sdmmc_t fake_regs;
static u32 car_reg;           /* CLK_SOURCE_SDMMC1 as the hardware holds it */
static bool guard_mode;       /* the guard reprograms from Horizon's clock */
static unsigned invalidations, powersave_calls;
u32 clock_sdmmc1_source_reg(void) { return car_reg; }
void clock_sdmmc_invalidate_clock_source(u32 id) { assert(id == SDMMC_1); ++invalidations; }
void sdmmc_card_clock_powersave(sdmmc_t *target, int enable) { assert(target == &host); (void)enable; ++powersave_calls; }
static struct { u32 count, car; bool restored; } override_row;
void ddr_trace_sdr_override(u32 count, u32 car, bool restored) { override_row = (typeof(override_row)){count, car, restored}; }

static u64 now_us = 100000;
u64 get_tmr_us(void) { return now_us; }
void armDCacheFlush(void *address, size_t size) { assert(address == window && size == sizeof(window)); }
void sdmmc_set_ddr200_tap(sdmmc_t *target, u32 tap) { (void)target; (void)tap; assert(!"DDR200 tap on an SDR link"); }
void ddr_trace_stage(enum DdrStage stage, u32 detail) { (void)stage; (void)detail; }
void ddr_trace_functions(u16 d, u16 p, u8 sd, u8 sp) { (void)d; (void)p; (void)sd; (void)sp; }

int sdmmc_calculate_fitting_dma_index(sdmmc_accessor_t *target, unsigned int blocks)
{
    assert(target == &accessor && blocks == 2);
    return 0;
}

int sdmmc_sd_switch(sdmmc_storage_t *storage, u8 *status, u32 argument)
{
    assert(storage == &card && argument == 0x00ffffff && host.divisor == NativeClock);
    memset(status, 0, 64);
    status[16] = card_model.wrong_mode ? UHS_SDR50_BUS_SPEED : UHS_SDR104_BUS_SPEED;
    return 1;
}

void sdmmc_sd_set_current_limit(sdmmc_storage_t *storage, u16 current_limit, u8 *buf)
{
    (void)current_limit;
    assert(storage == &card && host.divisor == NativeClock && buf && reads == SdrProbeSpots);
    ++power_sets;
    memset(window, 0xCC, sizeof(window)); /* a real CMD6 lands in the DMA window */
}

int sdmmc_storage_transfer(sdmmc_storage_t *storage, u32 *done, u32 sector,
    u32 count, void *buffer, u32 write)
{
    assert(storage == &card && buffer == window);
    assert(count == 2 && !write);
    assert(sector % 2048 == 0 && sector + count <= Sectors);
    ++reads;
    for (unsigned i = 0; i < sizeof(window); ++i)
        window[i] = (char)(sector * 31 + i);
    if (host.divisor > card_model.max_khz)
        window[sector % sizeof(window)] ^= 0x10;
    *done = count;
    return 1;
}

int sdmmc_setup_sdr104_trial_clock(sdmmc_t *target, u32 khz)
{
    assert(target == &host && (guard_mode || host.divisor == NativeClock));
#ifndef EMUMMC_SDR_PROBE
    assert(khz == EMUMMC_SDR_KHZ);
#endif
    if (ntried == sizeof(tried) / sizeof(tried[0]))
        ntried = 0; /* the probe tries every step */
    tried[ntried++] = khz;
    host.divisor = khz;
    car_reg = 0x10000000u | khz; /* stand-in for the register value */
    fake_regs.hostctl2 |= SDHCI_CTRL_TUNED_CLK;
    return 1;
}

int sdmmc_tuning_execute(sdmmc_t *target, u32 type, u32 command)
{
    assert(target == &host && type == SDHCI_TIMING_UHS_SDR104 && command == MMC_SEND_TUNING_BLOCK);
    assert(host.deadline_us == now_us + 300000); /* each step has its own 300 ms */
    return !(card_model.tuning_fails_above && host.divisor > card_model.max_khz);
}

bool sdmmc_storage_wait_ready(sdmmc_storage_t *storage, u64 deadline)
{
    assert(storage == &card && deadline == now_us + 50000);
    return !(card_model.dead_at_native && host.divisor == NativeClock);
}

int sdmmc_setup_clock(sdmmc_t *target, u32 type)
{
    assert(target == &host && type == SDHCI_TIMING_UHS_SDR104 && host.divisor != NativeClock);
    ++natives;
    host.divisor = NativeClock;
    car_reg = 0x60000000u;
    return 1;
}

#ifdef EMUMMC_SDR_PROBE
static struct { u32 khz, measured; u8 result, tap; } rows[16];
static unsigned nrows;
u32 clock_sdmmc1_measure_khz(void) { return host.divisor; }
void ddr_trace_sdr_probe(unsigned step, u32 khz, u32 measured_khz, u8 result, u8 tap)
{
    assert(step == nrows);
    rows[nrows++] = (typeof(rows[0])){khz, measured_khz, result, tap};
}
#endif

static void run(const char *name, u32 max_khz, bool tuning_fails, bool wrong_mode, bool dead,
    u32 remembered, bool expect_ok, u32 expect_khz, unsigned expect_tries)
{
    card_model.max_khz = max_khz;
    card_model.tuning_fails_above = tuning_fails;
    card_model.wrong_mode = wrong_mode;
    card_model.dead_at_native = dead;
    reads = power_sets = natives = ntried = 0;
    card.ddr.sdr_khz = remembered;
    host.divisor = NativeClock;
    host.deadline_us = 160000;
    memset(window, 0x77, sizeof(window));
    u8 status[64];

    enum SdrResult result = try_sdr104(&card, status);
    bool ok = result == SdrAccepted;
    assert(result == (ok ? SdrAccepted : dead ? SdrLost : SdrNative));
    printf("  %-34s ->", name);
    for (unsigned i = 0; i < ntried; ++i)
        printf(" %u", tried[i]);
    printf("%s\n", ok ? " accepted" : " rejected");
    assert(ok == expect_ok && ntried == expect_tries);
    assert(host.divisor == (ok ? expect_khz : NativeClock));
    assert(card.ddr.sdr_khz == (ok ? expect_khz : remembered));
    assert(power_sets == !wrong_mode);
    assert(natives == (ok ? expect_tries - 1 : expect_tries));
    assert(host.deadline_us == 160000);
    for (unsigned j = 0; j < sizeof(window); ++j)
        assert(window[j] == 0x77);
}

int main(void)
{
    printf("clock %u kHz\n", EMUMMC_SDR_KHZ);
#ifdef EMUMMC_SDR_PROBE
    /* First call probes every step with reads only, then runs at the cap. */
    host.regs = &fake_regs;
    card_model = (typeof(card_model)){.max_khz = 408000};
    card.ddr.sdr_khz = 0;
    host.divisor = NativeClock;
    host.deadline_us = 160000;
    memset(window, 0x77, sizeof(window));
    reads = power_sets = natives = ntried = 0;
    u8 probe_status[64];
    assert(try_sdr104(&card, probe_status) == SdrAccepted);
    assert(nrows == sizeof(sdr_ladder) / sizeof(sdr_ladder[0]));
    for (unsigned i = 0; i < nrows; ++i) {
        printf("  probe %6u kHz measured %6u -> result %u\n", rows[i].khz, rows[i].measured, rows[i].result);
        assert(rows[i].khz == sdr_ladder[i] && rows[i].measured == sdr_ladder[i]);
        assert(rows[i].result == (sdr_ladder[i] > 408000 ? ProbeMismatch : ProbePassed));
    }
    assert(host.divisor == 285257 && card.ddr.sdr_khz == 285257);
    for (unsigned j = 0; j < sizeof(window); ++j)
        assert(window[j] == 0x77);
    /* Later calls (wake) don't probe again. */
    nrows = 0;
    reads = 0;
    host.divisor = NativeClock;
    assert(try_sdr104(&card, probe_status) == SdrAccepted && nrows == 0);
    puts("SDR probe records every step, measured clock and result, then runs at the cap");
    return 0;
#endif
    puts("SDR104 at one clock:");
    const u32 K = EMUMMC_SDR_KHZ;
    run("card good above the clock", K + 1, false, false, false, 0, true, K, 1);
    run("card good exactly to the clock", K, false, false, false, 0, true, K, 1);
    run("reads corrupt at the clock", K - 1, false, false, false, 0, false, 0, 1);
    run("tuning fails at the clock", K - 1, true, false, false, 0, false, 0, 1);
    run("card not in SDR104", 600000, false, true, false, 0, false, 0, 0);
    run("card stops answering after a fail", K - 1, false, false, true, 0, false, 0, 1);
    run("after wake, same clock", 600000, false, false, false, K, true, K, 1);
    /* Data error at runtime: retune and raise the same clock again. */
    card_model = (typeof(card_model)){.max_khz = 600000};
    card.ddr.sdr_khz = K;
    card.ddr.sdr104_trial_active = true;
    card.ddr.sdr104_trial_rejected = false;
    host.divisor = K;
    host.deadline_us = 400000; /* recover_io's budget */
    reads = power_sets = natives = ntried = 0;
    u8 status[64];
    assert(sdr_recover(&card, status));
    assert(card.ddr.sdr104_trial_active && card.ddr.sdr_khz == K && host.divisor == K);
    assert(ntried == 1 && tried[0] == K && natives == 1);
    puts("  error, clock still good           -> same clock again");
    card_model.max_khz = K - 1;
    host.deadline_us = 400000; /* recover_io's budget */
    ntried = natives = reads = 0;
    assert(sdr_recover(&card, status));
    assert(!card.ddr.sdr104_trial_active && card.ddr.sdr104_trial_rejected && host.divisor == NativeClock);
    assert(ntried == 1 && natives == 2);
    puts("  error, clock no longer good       -> Horizon's 199.68 MHz");
    /* Horizon reprograms the clock behind us: the guard puts it back. */
    host.regs = &fake_regs;
    card_model = (typeof(card_model)){.max_khz = 600000};
    card.ddr.ready = true;
    card.ddr.sdr104_trial_active = true;
    card.ddr.sdr104_trial_rejected = false;
    card.ddr.sdr_khz = K;
    host.divisor = K;
    car_reg = card.ddr.sdr_car = 0x10000000u | K;
    fake_regs.hostctl2 = SDHCI_CTRL_TUNED_CLK;
    ntried = invalidations = 0;
    assert(sdr_guard(&card) && ntried == 0 && invalidations == 0);
    car_reg = 0xE0000008u;                       /* Horizon's 199.68 MHz */
    fake_regs.hostctl2 &= ~SDHCI_CTRL_TUNED_CLK; /* and its tuning gone */
    guard_mode = true;
    host.deadline_us = 0;
    assert(sdr_guard(&card));
    assert(ntried == 1 && tried[0] == K && invalidations == 1);
    assert(card.ddr.sdr_car == (0x10000000u | K) && card.ddr.sdr104_trial_active);
    assert(override_row.count == 1 && override_row.car == 0xE0000008u && override_row.restored);
    assert(host.deadline_us == 0);
    puts("  Horizon resets the clock           -> restored");

    /* The clock no longer tunes: Horizon's 199.68 MHz. */
    card_model.max_khz = K - 1;
    card_model.tuning_fails_above = true;
    fake_regs.hostctl2 &= ~SDHCI_CTRL_TUNED_CLK;
    ntried = natives = reads = 0;
    host.deadline_us = 0;
    assert(sdr_guard(&card));
    guard_mode = false;
    assert(!card.ddr.sdr104_trial_active && card.ddr.sdr104_trial_rejected && host.divisor == NativeClock);
    assert(override_row.count == 2 && override_row.restored);
    puts("  restore fails                      -> Horizon's 199.68 MHz");
    card.ddr.ready = false;
    puts("SDR104 runs at the build's clock only, retunes it after errors and Horizon resets, restores DMA");
}
