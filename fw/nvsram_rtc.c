#include <stdbool.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/timer.h"
#include "rtc.h"
#include "nvsram_emu.h"
#include "nvsram_rtc.h"

// DS1743 datasheet - Table 2
enum {
    DS_CONTROL,      // RTC addr 0 -> 0x7F8
    DS_SECONDS,
    DS_MINUTES,
    DS_HOURS,
    DS_WEEKDAY,
    DS_DATE,
    DS_MONTH,
    DS_YEAR,
    DS_REGISTER_COUNT,
};

enum {
    // DS1742 bits in GPIO bit order.
    DS_CONTROL_W_GPIO   = 0x01,
    DS_CONTROL_R_GPIO   = 0x02,
    DS_WEEKDAY_BF_GPIO  = 0x01,

    // DS1742 bits in register bit order.
    DS_CONTROL_CENTURY  = 0x3f,
    DS_SECONDS_OSC      = 0x80,
    DS_WEEKDAY_DAY      = 0x07,
    DS_WEEKDAY_BF       = 0x80,
};

// PCF8563 datasheet - Table 4
enum {
    PCF_CONTROL_STATUS_1_STOP  = 0x20,
    PCF_VL_SECONDS_VL          = 0x80,
    PCF_CENTURY_MONTHS_CENTURY = 0x80,
};

// CPU0 hands off a PCF reading. CPU1 returns a scope write or an empty slot.
static struct {
    alignas(uint32_t) uint8_t       bytes[DS_REGISTER_COUNT]; // GPIO bit order.
    bool                            has_data;

    // Indicates whether CPU1 or CPU0 can read or write has_data and bytes
    atomic_bool                     cpu1_owns;
} rtc_mailbox;

// CPU1 keeps the latest commit until it gets the slot.
static alignas(uint32_t) uint8_t    scope_write_pending_data[DS_REGISTER_COUNT];
static bool                         scope_write_pending;

static uint64_t                     next_poll;

// CPU1 exchanges RTC data when the NVSRAM bus is idle.
void __not_in_flash_func(nvsram_rtc_refresh)(uint8_t regs[DS_REGISTER_COUNT])
{
    // When CPU1 doesn't own the mailbox, don't do anything.
    if (!atomic_load_explicit(&rtc_mailbox.cpu1_owns, memory_order_acquire))
        return;

    // When the scope and CPU1 had been writing data, it can now copy it to the mailbox.
    if (scope_write_pending) {
        memcpy(rtc_mailbox.bytes, scope_write_pending_data, sizeof(rtc_mailbox.bytes));
        rtc_mailbox.has_data    = true;
        scope_write_pending     = false;
    }
    else{
        // Don't refresh anything when R or W bits lock updates
        if (regs[DS_CONTROL] & (DS_CONTROL_R_GPIO | DS_CONTROL_W_GPIO))
            return;

        // Refresh the registers
        if (rtc_mailbox.has_data)
            memcpy(regs, rtc_mailbox.bytes, sizeof(rtc_mailbox.bytes));

        rtc_mailbox.has_data = false;
    }
    atomic_store_explicit(&rtc_mailbox.cpu1_owns, false, memory_order_release);
}

void __not_in_flash_func(nvsram_rtc_write)(uint8_t regs[DS_REGISTER_COUNT], unsigned index, uint8_t value)
{
    // First update "regs", this aliases to the nvsram array.

    if (index != DS_CONTROL) {
        // When the CONTROL_W flag isn't set, then writes to the RTC registers
        // are ignored.
        if (!(regs[DS_CONTROL] & DS_CONTROL_W_GPIO))
            return;

        // Don't overwrite the read-only status flags in the WEEKDAY register
        if (index == DS_WEEKDAY)
            value = (value & ~DS_WEEKDAY_BF_GPIO) | (regs[DS_WEEKDAY] & DS_WEEKDAY_BF_GPIO);
        regs[index] = value;
        return;
    }

    uint8_t         old     = regs[DS_CONTROL];
    // Switch from WRITE to not-WRITE
    bool            commit  = (old & DS_CONTROL_W_GPIO) && !(value & DS_CONTROL_W_GPIO);
    const unsigned  rw_mask = DS_CONTROL_R_GPIO | DS_CONTROL_W_GPIO;

    if (!commit){
        // Keep the old value except for the incoming RW bits
        regs[DS_CONTROL] = (old & ~rw_mask) | (value & rw_mask);
        return;
    }

    regs[DS_CONTROL] = value;

    memcpy(scope_write_pending_data, regs, sizeof(scope_write_pending_data));
    scope_write_pending = true;
}

static unsigned bcd_to_uint(uint8_t bcd)
{
    return (bcd >> 4) * 10 + (bcd & 15);
}

static bool valid_bcd(uint8_t bcd, unsigned low, unsigned high)
{
    unsigned n = bcd_to_uint(bcd);
    return (bcd & 15) <= 9 && (bcd >> 4) <= 9 && n >= low && n <= high;
}

static bool ds1742_calendar_valid(const uint8_t regs[DS_REGISTER_COUNT])
{
    uint8_t     century = regs[DS_CONTROL] & DS_CONTROL_CENTURY;
    unsigned    weekday = regs[DS_WEEKDAY] & DS_WEEKDAY_DAY;

    bool century_valid = century == 0x19 || century == 0x20;
    bool seconds_valid = valid_bcd(regs[DS_SECONDS] & ~DS_SECONDS_OSC, 0, 59);
    bool minutes_valid = valid_bcd(regs[DS_MINUTES], 0, 59);
    bool hours_valid   = valid_bcd(regs[DS_HOURS], 0, 23);
    bool weekday_valid = weekday != 0;
    bool date_valid    = valid_bcd(regs[DS_DATE], 1, 31);
    bool month_valid   = valid_bcd(regs[DS_MONTH], 1, 12);
    bool year_valid    = valid_bcd(regs[DS_YEAR], 0, 99);

    if (!(century_valid && seconds_valid && minutes_valid && hours_valid &&
          weekday_valid && date_valid && month_valid && year_valid))
        return false;

    static const unsigned days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    unsigned    year        = bcd_to_uint(century) * 100 + bcd_to_uint(regs[DS_YEAR]);
    unsigned    month       = bcd_to_uint(regs[DS_MONTH]);
    bool        leap_year   = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    unsigned    limit       = days[month - 1] + (month == 2 && leap_year);

    return bcd_to_uint(regs[DS_DATE]) <= limit;
}

static void program_pcf_datetime(const uint8_t ds[DS_REGISTER_COUNT])
{
    uint8_t century = ds[DS_CONTROL] & DS_CONTROL_CENTURY;

    // Set the STOP bit in the PCF before setting a new value.
    uint8_t control;
    if (rtc_read_registers(PCF_CONTROL_STATUS_1, &control, 1) != 1)
        return;

    control |= PCF_CONTROL_STATUS_1_STOP;
    rtc_write_register(PCF_CONTROL_STATUS_1, control);

    // Convert DS values to PCF and program.
    rtc_write_register(PCF_VL_SECONDS, ds[DS_SECONDS] & ~DS_SECONDS_OSC);
    rtc_write_register(PCF_MINUTES, ds[DS_MINUTES]);
    rtc_write_register(PCF_HOURS, ds[DS_HOURS]);
    rtc_write_register(PCF_DAYS, ds[DS_DATE]);
    rtc_write_register(PCF_WEEKDAYS, (ds[DS_WEEKDAY] & DS_WEEKDAY_DAY) - 1);
    rtc_write_register(PCF_CENTURY_MONTHS, ds[DS_MONTH] | (century == 0x19 ? PCF_CENTURY_MONTHS_CENTURY : 0));
    rtc_write_register(PCF_YEARS, ds[DS_YEAR]);

    // Clear the STOP bit.
    if (!(ds[DS_SECONDS] & DS_SECONDS_OSC))
        control &= ~PCF_CONTROL_STATUS_1_STOP;
    rtc_write_register(PCF_CONTROL_STATUS_1, control);
}

static bool read_pcf_datetime(uint8_t ds[DS_REGISTER_COUNT])
{
    uint8_t pcf[PCF_YEARS + 1];
    if (rtc_read_registers(PCF_CONTROL_STATUS_1, pcf, sizeof(pcf)) != sizeof(pcf))
        return false;

    bool stopped    = pcf[PCF_CONTROL_STATUS_1] & PCF_CONTROL_STATUS_1_STOP;
    bool time_valid = !(pcf[PCF_VL_SECONDS] & PCF_VL_SECONDS_VL);

    ds[DS_CONTROL] = (pcf[PCF_CENTURY_MONTHS] & PCF_CENTURY_MONTHS_CENTURY) ? 0x19 : 0x20;
    ds[DS_SECONDS] = (pcf[PCF_VL_SECONDS] & ~PCF_VL_SECONDS_VL) | (stopped ? DS_SECONDS_OSC : 0);
    ds[DS_MINUTES] = pcf[PCF_MINUTES] & 0x7f;
    ds[DS_HOURS]   = pcf[PCF_HOURS] & 0x3f;
    ds[DS_WEEKDAY] = ((pcf[PCF_WEEKDAYS] & 7) + 1) | (time_valid ? DS_WEEKDAY_BF : 0);
    ds[DS_DATE]    = pcf[PCF_DAYS] & 0x3f;
    ds[DS_MONTH]   = pcf[PCF_CENTURY_MONTHS] & 0x1f;
    ds[DS_YEAR]    = pcf[PCF_YEARS];

    return ds1742_calendar_valid(ds);
}

void nvsram_rtc_timestamp(char *buf, size_t size)
{
    uint8_t ds[DS_REGISTER_COUNT];
    if (!read_pcf_datetime(ds) || !(ds[DS_WEEKDAY] & DS_WEEKDAY_BF) || (ds[DS_SECONDS] & DS_SECONDS_OSC)) {
        snprintf(buf, size, "RTC unavailable");
        return;
    }

    // Each BCD nibble holds one decimal digit.
    snprintf(buf, size, "%02x%02x-%02x-%02x %02x:%02x:%02x",
             ds[DS_CONTROL], ds[DS_YEAR], ds[DS_MONTH], ds[DS_DATE],
             ds[DS_HOURS], ds[DS_MINUTES], ds[DS_SECONDS]);
}

static bool read_pcf_clock_snapshot(uint8_t bytes[DS_REGISTER_COUNT])
{
    uint8_t ds[DS_REGISTER_COUNT];
    if (!read_pcf_datetime(ds))
        return false;

    for (unsigned i = 0; i < DS_REGISTER_COUNT; ++i)
        bytes[i] = nvsram_reverse_byte(ds[i]);

    return true;
}

// This is periodically called by CPU0.
void nvsram_rtc_poll(void)
{
    if (atomic_load_explicit(&rtc_mailbox.cpu1_owns, memory_order_acquire))
        return;

    // Update the PCF with scope/CPU1 written data.
    if (rtc_mailbox.has_data) {
        uint8_t ds[DS_REGISTER_COUNT];
        for (unsigned i = 0; i < DS_REGISTER_COUNT; ++i)
            ds[i] = nvsram_reverse_byte(rtc_mailbox.bytes[i]);
        if (ds1742_calendar_valid(ds))
            program_pcf_datetime(ds);

        rtc_mailbox.has_data = false;
    }

    uint64_t now = time_us_64();
    if (now < next_poll)
        return;

    // Get latest PCF RTC data and stage it for CPU1 nvsram array copy.
    next_poll = now + 500000;
    rtc_mailbox.has_data = read_pcf_clock_snapshot(rtc_mailbox.bytes);
    atomic_store_explicit(&rtc_mailbox.cpu1_owns, true, memory_order_release);
}

void nvsram_rtc_init(uint8_t regs[DS_REGISTER_COUNT])
{
    // Valid fallback: 2000-01-01, Saturday, midnight; BF=0 means untrusted.
    const uint8_t initial[DS_REGISTER_COUNT] = {
        [DS_CONTROL] = 0x20,
        [DS_WEEKDAY] = 7,
        [DS_DATE]    = 1,
        [DS_MONTH]   = 1,
    };
    for (unsigned i = 0; i < DS_REGISTER_COUNT; ++i)
        regs[i] = nvsram_reverse_byte(initial[i]);

    next_poll = time_us_64() + 500000;

    // If this fails, then the initial values will be used.
    read_pcf_clock_snapshot(regs);
}
