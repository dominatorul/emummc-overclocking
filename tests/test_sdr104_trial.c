/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "../source/emmc/sdmmc_ddr200.c"

enum { NativeClock = 199680, TrialClock = 204000 };
static sdmmc_t host;
static sdmmc_storage_t card = {.sdmmc = &host, .has_sector_access = true, .sec_cnt = 4096};
static char window[1024];
static mmc_obj_t dma = {.dmaBuffers = {{
    .device_addr_buffer = window,
    .device_addr_buffer_size = sizeof(window),
    .device_addr_buffer_masked = window,
}}};
static sdmmc_accessor_t accessor = {.parent = &dma};
sdmmc_accessor_t *_current_accessor = &accessor;

enum Scenario { Match, WrongAccessMode, ShortReference, TuningFailure, Mismatch };
static enum Scenario scenario;
static unsigned reads, trial_clocks, restores, flushes;
static bool ready;

u64 get_tmr_us(void) { return 100000; }

void armDCacheFlush(void *address, size_t size)
{
    assert(address == window && size == sizeof(window));
    ++flushes;
}

int sdmmc_calculate_fitting_dma_index(sdmmc_accessor_t *target, unsigned int blocks)
{
    assert(target == &accessor && blocks == 2);
    return 0;
}

int sdmmc_sd_switch(sdmmc_storage_t *storage, u8 *status, u32 argument)
{
    assert(storage == &card && argument == 0x00ffffff && host.divisor == NativeClock);
    assert(host.deadline_us == 160000);
    memset(status, 0, 64);
    status[16] = scenario == WrongAccessMode ? UHS_SDR50_BUS_SPEED : UHS_SDR104_BUS_SPEED;
    memset(window, 0, 64);
    return 1;
}

int sdmmc_storage_transfer(sdmmc_storage_t *storage, u32 *done, u32 sector,
    u32 count, void *buffer, u32 write)
{
    assert(storage == &card && sector == 0 && count == 2 && buffer == window && !write);
    assert(host.divisor == (reads ? TrialClock : NativeClock));
    assert(!reads || ready);
    ++reads;
    memset(window, 0x33, sizeof(window));
    if (reads == 2 && scenario == Mismatch)
        window[sizeof(window) - 1] = 0x55;
    *done = scenario == ShortReference ? 1 : count;
    return 1;
}

static unsigned power_sets;

void ddr_trace_functions(u16 drive, u16 power, u8 selected_drive, u8 selected_power)
{
    (void)drive; (void)power; (void)selected_drive; (void)selected_power;
}

void sdmmc_sd_set_current_limit(sdmmc_storage_t *storage, u16 current_limit, u8 *buf)
{
    /* Runs at Horizon's clock, after the reference copy: clobber the window
       the way a real CMD6 would. */
    assert(storage == &card && host.divisor == NativeClock && reads == 1 && buf);
    ++power_sets;
    memset(window, 0xCC, 64);
}

int sdmmc_setup_sdr104_trial_clock(sdmmc_t *target)
{
    assert(target == &host && host.divisor == NativeClock && reads == 1);
    ++trial_clocks;
    host.divisor = TrialClock;
    return 1;
}

int sdmmc_tuning_execute(sdmmc_t *target, u32 type, u32 command)
{
    assert(target == &host && host.divisor == TrialClock);
    assert(type == SDHCI_TIMING_UHS_SDR104 && command == MMC_SEND_TUNING_BLOCK);
    return scenario != TuningFailure;
}

bool sdmmc_storage_wait_ready(sdmmc_storage_t *storage, u64 deadline)
{
    assert(storage == &card && deadline == 150000 && host.divisor == TrialClock);
    ready = true;
    return true;
}

int sdmmc_setup_clock(sdmmc_t *target, u32 type)
{
    assert(target == &host && host.divisor == TrialClock && type == SDHCI_TIMING_UHS_SDR104);
    ++restores;
    host.divisor = NativeClock;
    return 1;
}

int main(void)
{
    static const struct {
        enum Scenario scenario;
        unsigned reads, trial_clocks, restores;
    } cases[] = {
        {Match, 2, 1, 0},
        {WrongAccessMode, 0, 0, 0},
        {ShortReference, 1, 0, 0},
        {TuningFailure, 1, 1, 1},
        {Mismatch, 2, 1, 1},
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        scenario = cases[i].scenario;
        reads = trial_clocks = restores = flushes = power_sets = 0;
        ready = false;
        host.divisor = NativeClock;
        host.deadline_us = 160000;
        memset(window, 0x77, sizeof(window));
        u8 status[64];

        assert(try_sdr104(&card, status) == (scenario == Match));
        assert(reads == cases[i].reads && trial_clocks == cases[i].trial_clocks &&
               restores == cases[i].restores);
        assert(host.divisor == (scenario == Match ? TrialClock : NativeClock));
        assert(power_sets == (cases[i].reads >= 1 && scenario != ShortReference));
        assert(host.deadline_us == 160000 && flushes == 2);
        for (unsigned j = 0; j < sizeof(window); ++j)
            assert(window[j] == 0x77);
    }
    puts("SDR104 handoff trial verifies matching reads, rejects failed trials and restores DMA contents");
}
