// Inline the Pico GPIO helpers in the SRAM-only CPU1 loop, even in -O0 builds.
#if defined(__GNUC__) && !defined(__clang__) && !defined(__OPTIMIZE__)
#pragma GCC optimize("O2", "inline")
#endif

#include <stdalign.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"

#include "nvsram_emu.h"
#include "nvsram_rtc.h"
#include "settings.h"

#include "bdm.h"
#include "pins.h"
#include "vxw_uart.h"

#define NVSRAM_SIZE             2048
#define NVSRAM_DATA_MASK        0xff
#define NVSRAM_ADDRESS_MASK     ((NVSRAM_SIZE - 1) << A19)
#define NVSRAM_SAVE_QUIET_US    1000000
#define NVSRAM_MAC_OFFSET       0x6f0

static struct flash_journal *nvsram_journal;
static atomic_bool nvsram_dirty;

// NVSRAM backing storage. Use inverted bit ordering so that no
// time is wasted with a lookup in the critical loop.
alignas(uint32_t) uint8_t nvsram_ram[NVSRAM_SIZE];

// Core 1 serves the bus without waiting for core 0.
// Force the performance critical code in SRAM instead of XIP.
// FIXME: move this over to PIO later?
static void __not_in_flash_func(nvsram_observer_core1)(void)
{
    save_and_disable_interrupts();

    uint32_t prev_bus_state = 0;
    uint32_t prev_pins      = 0;

    while (true) {
        uint32_t pins      = gpio_get_all();
        uint32_t controls  = pins & ((1u << nCS7) | (1u << nOE) | (1u << nWE));
        bool     ram_read  = controls == (1u << nWE);   // nCS7 and nOE low, nWE high.
        bool     ram_write = controls == (1u << nOE);   // nCS7 and nWE low, nOE high.
        uint32_t bus_state = 0;

        // Record the bus state (cs/read/write/address) during an active cycle
        if (ram_read || ram_write)
            bus_state = controls | (pins & NVSRAM_ADDRESS_MASK);

        if (!ram_read)
            gpio_set_dir_in_masked(NVSRAM_DATA_MASK);

        // Write trigger at the end of the bus cycle.
        // It's possible that we don't detect a nWE deassertion on write bursts,
        // so include addresses in bus_state comparison to detect the end
        // of a write.
        if (bus_state != prev_bus_state && (prev_bus_state & (1u << nOE))) {
            unsigned address = (prev_pins >> A19) & (NVSRAM_SIZE - 1);
            uint8_t  data    = (uint8_t)prev_pins;

            if (address >= NVSRAM_RTC_OFFSET)
                nvsram_rtc_write(nvsram_ram + NVSRAM_RTC_OFFSET, address - NVSRAM_RTC_OFFSET, data);
            else if (nvsram_ram[address] != data) {
                nvsram_ram[address] = data;
                atomic_store(&nvsram_dirty, true);
            }
        }

        if (ram_read) {
            unsigned address = (pins >> A19) & (NVSRAM_SIZE - 1);
            uint8_t  data    = nvsram_ram[address];

            gpio_put_masked(NVSRAM_DATA_MASK, data);
            gpio_set_dir_out_masked(NVSRAM_DATA_MASK);
        }

        if (!bus_state && !prev_bus_state)
            nvsram_rtc_refresh(nvsram_ram + NVSRAM_RTC_OFFSET);

        prev_bus_state = bus_state;
        prev_pins      = pins;
    }
}

void nvsram_emu_init(struct flash_journal *journal, const struct settings *settings)
{
    nvsram_journal = journal;

    // By default, pins have a pulldown enabled. Disable that for all
    // bus pins.
    for (int pin = D0; pin <= A9; ++pin) {
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
    }

    const int control_pins[] = {RnW, nCS7, nTA, nOE, nWE};
    for (int i = 0; i < sizeof(control_pins) / sizeof(control_pins[0]); ++i) {
        int pin = control_pins[i];
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
    }

    // nvSramStartupDisplayFlag: 1 selects the normal startup border.
    nvsram_ram[0x7f1] = nvsram_reverse_byte(0x01);

    if (nvsram_journal) {
        if (flash_journal_load(nvsram_journal, nvsram_ram, NVSRAM_RTC_OFFSET)) {
            char timestamp[20];
            nvsram_rtc_timestamp(timestamp, sizeof(timestamp));
            char buf[256];
            snprintf(buf, sizeof(buf), ">>> NVSRAM: flash journal load (sequence: %llu, %s).\n\r",
                     nvsram_journal->sequence, timestamp);
            vxw_log(buf);
        }
        else {
            vxw_log(">>> NVSRAM: flash journal empty.\n\r");
        }
    }

    for (unsigned i = 0; i < sizeof(settings->mac_address); ++i)
        nvsram_ram[NVSRAM_MAC_OFFSET + i] = nvsram_reverse_byte(settings->mac_address[i]);

    nvsram_rtc_init(nvsram_ram + NVSRAM_RTC_OFFSET);

    // CPU1 is reserved exclusively for NVSRAM transaction handling.
    multicore_launch_core1(nvsram_observer_core1);

    vxw_log(">>> NVSRAM: CPU1 doing NVSRAM transaction handling.\n\r");
}

void nvsram_emu_process(void)
{
    nvsram_rtc_poll();

    if (!nvsram_journal)
        return;

    static uint64_t save_to_flash_timestamp;
    static uint8_t snapshot[NVSRAM_RTC_OFFSET];     // static to avoid stressing the stack.

    // If nvsram_dirty is true, set it to false and restart the expiration counter.
    // In theory, if there's a write to NVSRAM every less than 1 second, then nothing will
    // ever be written to flash. However, in practice, the scope only writes to NVSRAM if the
    // user changes a parameter or if uptime counters increase (which happens every minute), so
    // this shouldn't be a problem.
    if (atomic_exchange(&nvsram_dirty, false)) {
        save_to_flash_timestamp = time_us_64() + NVSRAM_SAVE_QUIET_US;
        return;
    }

    if (!save_to_flash_timestamp || time_us_64() < save_to_flash_timestamp)
        return;

    memcpy(snapshot, nvsram_ram, sizeof(snapshot));

    // If CPU1 wrote to NVSRAM during the copy, wait for another quiet period.
    if (atomic_load(&nvsram_dirty))
        return;

    save_to_flash_timestamp = 0;

    enum flash_journal_result result = flash_journal_save(nvsram_journal, snapshot, sizeof(snapshot));
    if (result == FLASH_JOURNAL_UNCHANGED)
        return;

    char timestamp[20];
    nvsram_rtc_timestamp(timestamp, sizeof(timestamp));

    if (result == FLASH_JOURNAL_SAVED) {
        char buf[256];
        snprintf(buf, sizeof(buf), ">>> NVSRAM: flash journal save (sequence: %llu, %s).\n\r",
                 nvsram_journal->sequence, timestamp);
        vxw_log(buf);
    }
    // This really shouldn't trigger unless something is terminally wrong with the flash.
    else if (result == FLASH_JOURNAL_ERROR) {
        char buf[256];
        snprintf(buf, sizeof(buf), "!!! NVSRAM: flash journal save failed (sequence: %llu, %s).\n\r",
                 nvsram_journal->sequence, timestamp);
        vxw_log(buf);
        save_to_flash_timestamp = time_us_64() + NVSRAM_SAVE_QUIET_US;
    }
}

// By default, CS2 is assigned the range form 0x0280_0000 to 0x0280_7FFF
// and connected to the Dallas DS1742W.
// Disable CS2 and assign this address range to CS7, which reaches the RP2350 GPIO21
// This way, the RP2350 will see all memory transactions that are supposed
// to go to DS1742W and it can emulate it.
bool nvsram_emu_patch_cs()
{
    // This code assumes that the CPU is already halted...
    // Programming of the memory map registers is done by the boot loader, so
    // this code can be called when the main application starts at address
    // 0x6000.

    const uint32_t BR2 = 0xFF000110;
    const uint32_t OR2 = 0xFF000114;

    const uint32_t BR7 = 0xFF000138;
    const uint32_t OR7 = 0xFF00013C;

    // On my TDS3052, the programmed values of these 2 registers are:
    // BR2 = 0x02800401
    // OR2 = 0xFFFF8D24
    // But we can't rely on that: other B scopes have different wait cycles.
    // This doesn't matter for CS2 because that one simply need to be disabled.

    // Simply disable bit 31 (bit 0 for little endian) - Valid
    // The other bits don't matter...
    vxw_log(">>> Disabling CS2...\n\r");

    const char *error = "!!! Disabling CS2 failed.";
    bool ret = bdm_write_mmio(BR2, 0x02800400);
    if (!ret)
        goto fail;

    vxw_log(">>> Reprogramming CS2 to CS7...\n\r");
    error = "!!! Reprogramming CS7 failed.";

    // Use 0xFFFF8DF4 instead of 0xFFFF8D24. 
    // SCY=15:  Number of wait cycles 
    // TRLX=1:  Timing relax -> double the number of wait states and increase setup and hold times for CS and OE/WE.
    // So right now, we're lookig at 30 wait cycles or 150 CPU cycles to handle NVSRAM accesses.
    ret =        bdm_write_mmio(OR7, 0xFFFF8DF4);
    ret = ret && bdm_write_mmio(BR7, 0x02800401);
    if (!ret)
        goto fail;

    return true;

fail:
    return false;

}


