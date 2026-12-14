#ifndef NVSRAM_RTC_H
#define NVSRAM_RTC_H

#include <stddef.h>
#include <stdint.h>

#define NVSRAM_RTC_OFFSET 0x7f8

// The RTC backing bytes and mailboxes use GPIO bit order.
// Core 0: initialize before launching core 1; poll I2C from the main loop.
void nvsram_rtc_init(uint8_t regs[8]);
void nvsram_rtc_poll(void);
void nvsram_rtc_timestamp(char *buf, size_t size);

// Core 1: cached register operations only, without I2C or waiting.
void nvsram_rtc_refresh(uint8_t regs[8]);
void nvsram_rtc_write(uint8_t regs[8], unsigned index, uint8_t value);

#endif
