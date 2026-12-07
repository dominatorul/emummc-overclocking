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

/* Sectors below the first partition, for the boot record. */
static u8 low[64][512];
static u32 low_base;          /* card sector of low[0] */
static unsigned record_writes;
static bool record_write_fails;

int sdmmc_storage_transfer(sdmmc_storage_t *storage, u32 *done, u32 sector,
    u32 count, void *buffer, u32 write)
{
    assert(storage == &card && buffer == window);
    if (count == 1) {
        u8 *at = sector < 64 ? low[sector] : sector >= low_base && sector < low_base + 64 ? low[sector - low_base] : NULL;
        assert(at && (!write || sector >= low_base));
        if (write) {
            if (record_write_fails)
                return 0;
            ++record_writes;
            memcpy(at, window, 512);
        } else {
            memcpy(window, at, 512);
        }
        *done = 1;
        return 1;
    }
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

/* Ladder steps this build tries above khz: the offset for cases that
   start at the top. */
static unsigned above(u32 khz)
{
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof(sdr_ladder) / sizeof(sdr_ladder[0]); ++i)
        n += sdr_ladder[i] <= EMUMMC_SDR_MAX_KHZ && sdr_ladder[i] > khz;
    return n;
}

/* MBR with FAT32 at 32768 (hekate's layout) and an emuMMC partition. */
static void fresh_card(void)
{
    memset(low, 0, sizeof(low));
    low_base = 32768 - 32;
    low[0][510] = 0x55;
    low[0][511] = 0xAA;
    u8 *e = &low[0][446];
    e[4] = 0x0C; e[9] = 0x80;                         /* FAT32 at 32768 */
    e += 16; e[4] = 0xE0; e[10] = 0x6D; e[11] = 0x3A; /* emuMMC further in */
    memset(&sdr_boot, 0, sizeof(sdr_boot));
}

static const sdr_record_t *record(void) { return (const sdr_record_t *)low[31]; }

/* One boot: the ladder from the cap on a card good to max_khz. */
static u32 boot(u32 max_khz)
{
    sdr_boot.state = RecordUnread;
    sdr_boot.pending = false;
    card_model = (typeof(card_model)){.max_khz = max_khz};
    card.ddr.sdr_khz = 0;
    host.divisor = NativeClock;
    host.deadline_us = 160000;
    memset(window, 0x77, sizeof(window));
    reads = power_sets = natives = ntried = 0;
    u8 status[64];
    enum SdrResult result = try_sdr104(&card, status);
    for (unsigned j = 0; j < sizeof(window); ++j)
        assert(window[j] == 0x77);
    return result == SdrAccepted ? card.ddr.sdr_khz : 0;
}

static void test_boot_record(void)
{
    host.regs = &fake_regs;
    fresh_card();
    u32 top = MIN((u32)EMUMMC_SDR_MAX_KHZ, 332800u);
    /* Boot 1 runs at the top step and writes it down as unconfirmed. */
    assert(boot(332800) == top && sdr_boot.state == RecordOn && sdr_boot.sector == 32767);
    assert(record()->magic == SDR_RECORD_MAGIC && record()->trying == top && !record()->confirmed);
    /* It hangs: boot 2 stays below it. */
    u32 below = sdr_step_below(top);
    assert(boot(332800) == below && record()->ceiling == below && record()->trying == below);
    printf("  boot hung at %u kHz            -> next boot %u kHz\n", top, below);
    /* Boot 2 lives long enough: confirmed, and the ceiling stays. */
    card.ddr.ready = card.ddr.sdr104_trial_active = true;
    card.ddr.sdr104_trial_rejected = false;
    car_reg = card.ddr.sdr_car;
    fake_regs.hostctl2 = SDHCI_CTRL_TUNED_CLK;
    unsigned writes = record_writes;
    now_us += SdrConfirmUs / 2;
    assert(sdr_guard(&card, true) && record_writes == writes);
    now_us += SdrConfirmUs;
    assert(sdr_guard(&card, false) && record_writes == writes); /* waits for a write */
    memset(window, 0x55, sizeof(window));
    assert(sdr_guard(&card, true) && record_writes == writes + 1);
    for (unsigned j = 0; j < sizeof(window); ++j)
        assert(window[j] == 0x55); /* Horizon's write data put back */
    assert(record()->confirmed == below && !record()->trying && !sdr_boot.pending);
    assert(sdr_guard(&card, true) && record_writes == writes + 1);
    assert(boot(332800) == below && record()->ceiling == below);
    puts("  confirmed boot                     -> record kept, ceiling stays");
    /* A sector that isn't blank or ours: record off, stay at the safe step. */
    fresh_card();
    low[31][7] = 0x42;
    assert(boot(332800) == MIN(top, (u32)SdrSafeKhz) && sdr_boot.state == RecordOff && low[31][7] == 0x42);
    /* Partition right after the MBR: no room. */
    fresh_card();
    low[0][446 + 9] = 0x08; /* FAT32 at 2048 */
    assert(boot(332800) == MIN(top, (u32)SdrSafeKhz) && sdr_boot.state == RecordOff);
    puts("  record sector in use or no gap     -> record off, at most 285257 kHz");
    /* Another card in the slot: its own record. */
    fresh_card();
    assert(boot(332800) == top);
    card.raw_cid[0] ^= 1;
    assert(boot(332800) == top && record()->card == sdr_card_id(&card));
    card.raw_cid[0] ^= 1;
    /* Even the lowest step hung: stock SDR104 from then on. */
    fresh_card();
    for (u32 k = boot(332800); k; k = boot(332800))
        ;
    assert(record()->ceiling == 1);
    /* The record write fails: that step isn't used. */
    fresh_card();
    record_write_fails = true;
    assert(boot(332800) == 0);
    record_write_fails = false;
    card.ddr.ready = card.ddr.sdr104_trial_active = false;
    memset(&sdr_boot, 0, sizeof(sdr_boot));
    sdr_boot.state = RecordBypassed;
    now_us = 100000;
    puts("SDR boot record drops a step that hung the boot, confirms after 2 minutes, stays off a used sector");
}

int main(void)
{
    printf("cap %u kHz\n", EMUMMC_SDR_MAX_KHZ);
#ifndef EMUMMC_SDR_PROBE
    test_boot_record();
#endif
    sdr_boot.state = RecordBypassed;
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
    assert(sdr_guard(&card, false) && ntried == 0 && invalidations == 0);
    car_reg = 0xE0000008u;                       /* Horizon's 199.68 MHz */
    fake_regs.hostctl2 &= ~SDHCI_CTRL_TUNED_CLK; /* and its tuning gone */
    guard_mode = true;
    host.deadline_us = 0;
    assert(sdr_guard(&card, false));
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
    assert(sdr_guard(&card, false));
    guard_mode = false;
    assert(card.ddr.sdr104_trial_active && card.ddr.sdr_khz == 249600 && host.divisor == 249600);
    assert(override_row.count == 2 && override_row.restored);
    puts("  restore fails at 285.3 MHz         -> 272000 249600, 249600 accepted");
    card.ddr.ready = false;
    card.ddr.sdr104_trial_active = false;
    puts("SDR104 ladder accepts the fastest verified step, steps down, stops when the card is lost, restores DMA");
}
