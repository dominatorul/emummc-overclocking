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

u64 get_tmr_us(void) { return 100000; }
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
    assert(storage == &card && count == 2 && buffer == window && !write);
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
    assert(khz <= EMUMMC_SDR_MAX_KHZ);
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
    assert(host.deadline_us == 400000); /* each step has its own 300 ms */
    return !(card_model.tuning_fails_above && host.divisor > card_model.max_khz);
}

bool sdmmc_storage_wait_ready(sdmmc_storage_t *storage, u64 deadline)
{
    assert(storage == &card && deadline == 150000);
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

/* Ladder steps this build tries above khz: the offset for cases that
   start at the top. */
static unsigned above(u32 khz)
{
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof(sdr_ladder) / sizeof(sdr_ladder[0]); ++i)
        n += sdr_ladder[i] <= EMUMMC_SDR_MAX_KHZ && sdr_ladder[i] > khz;
    return n;
}

int main(void)
{
    printf("cap %u kHz\n", EMUMMC_SDR_MAX_KHZ);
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
    puts("SDR104 overclock ladder:");
#if EMUMMC_SDR_MAX_KHZ >= 408000
    run("card good to 408 MHz", 408000, false, false, false, 0, true, 408000, 1);
    run("card good to 332.8 MHz", 332800, false, false, false, 0, true, 332800, above(332800) + 1);
#endif
    run("card good to 285.3 MHz", 285257, false, false, false, 0, true, 285257, above(285257) + 1);
    run("card good to 249.6 MHz", 249600, false, false, false, 0, true, 249600, above(249600) + 1);
    run("reads corrupt above 221.9 MHz", 221866, false, false, false, 0, true, 221866, above(221866) + 1);
    run("tuning fails above 204 MHz", 204000, true, false, false, 0, true, 204000, above(204000) + 1);
    run("nothing above Horizon's clock", NativeClock, false, false, false, 0, false, 0, above(NativeClock));
    run("card not in SDR104", 400000, false, true, false, 0, false, 0, 0);
    run("card stops answering after a fail", 204000, false, false, true, 0, false, 0, 1);
    run("wake starts at the accepted step", 400000, false, false, false, 221866, true, 221866, 1);
    run("accepted step fails after wake", 204000, false, false, false, 221866, true, 204000, 2);
    /* Data errors at runtime: step down one verified rung, then stock. */
    card_model = (typeof(card_model)){.max_khz = 221866};
    card.ddr.sdr_khz = 249600;
    card.ddr.sdr104_trial_active = true;
    card.ddr.sdr104_trial_rejected = false;
    host.divisor = 249600;
    host.deadline_us = 400000; /* recover_io's budget, as far as this model can tell */
    reads = power_sets = natives = ntried = 0;
    u8 status[64];
    assert(sdr_recover(&card, status));
    assert(card.ddr.sdr104_trial_active && card.ddr.sdr_khz == 221866 && host.divisor == 221866);
    assert(ntried == 1 && tried[0] == 221866 && natives == 1);
    puts("  error at 249.6 MHz                 -> 221866 accepted");

    card.ddr.sdr_khz = 204000;
    host.divisor = 204000;
    host.deadline_us = 400000;
    ntried = natives = 0;
    assert(sdr_recover(&card, status));
    assert(!card.ddr.sdr104_trial_active && card.ddr.sdr104_trial_rejected);
    assert(host.divisor == NativeClock && ntried == 0 && natives == 1);
    puts("  error at 204 MHz                   -> stock SDR104");
    /* Horizon reprograms the clock behind us: the guard puts it back. */
    host.regs = &fake_regs;
    card_model = (typeof(card_model)){.max_khz = 400000};
    card.ddr.ready = true;
    card.ddr.sdr104_trial_active = true;
    card.ddr.sdr104_trial_rejected = false;
    card.ddr.sdr_khz = 285257;
    host.divisor = 285257;
    car_reg = card.ddr.sdr_car = 0x10000000u | 285257;
    fake_regs.hostctl2 = SDHCI_CTRL_TUNED_CLK;
    ntried = invalidations = 0;
    assert(sdr_guard(&card) && ntried == 0 && invalidations == 0);
    car_reg = 0xE0000008u;                       /* Horizon's 199.68 MHz */
    fake_regs.hostctl2 &= ~SDHCI_CTRL_TUNED_CLK; /* and its tuning gone */
    guard_mode = true;
    host.deadline_us = 0;
    assert(sdr_guard(&card));
    assert(ntried == 1 && tried[0] == 285257 && invalidations == 1);
    assert(card.ddr.sdr_car == (0x10000000u | 285257) && card.ddr.sdr104_trial_active);
    assert(override_row.count == 1 && override_row.car == 0xE0000008u && override_row.restored);
    assert(host.deadline_us == 0);
    puts("  Horizon resets the clock           -> 285257 restored");

    /* Restoring fails: step down instead. */
    card_model.max_khz = 249600;
    card_model.tuning_fails_above = true;
    fake_regs.hostctl2 &= ~SDHCI_CTRL_TUNED_CLK;
    ntried = natives = reads = 0;
    host.deadline_us = 400000;
    assert(sdr_guard(&card));
    guard_mode = false;
    assert(card.ddr.sdr104_trial_active && card.ddr.sdr_khz == 249600 && host.divisor == 249600);
    assert(override_row.count == 2 && override_row.restored);
    puts("  restore fails at 285.3 MHz         -> 272000 249600, 249600 accepted");
    card.ddr.ready = false;
    card.ddr.sdr104_trial_active = false;
    puts("SDR104 ladder accepts the fastest verified step, steps down, stops when the card is lost, restores DMA");
}
