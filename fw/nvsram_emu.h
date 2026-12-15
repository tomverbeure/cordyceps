#ifndef NVSRAM_EMU_H
#define NVSRAM_EMU_H

#include <stdbool.h>
#include <stdint.h>

#include "flash_journal.h"
#include "settings.h"

// Hacker's Delight: byte-sized bit reversal
static inline uint8_t nvsram_reverse_byte(uint8_t value)
{
    value = ((value & 0x55u) << 1) | ((value & 0xaau) >> 1);
    value = ((value & 0x33u) << 2) | ((value & 0xccu) >> 2);
    return  ((value & 0x0fu) << 4) | ((value & 0xf0u) >> 4);
}

void nvsram_emu_init(struct flash_journal *journal, const struct settings *settings);
void nvsram_emu_process(void);
bool nvsram_emu_patch_cs();

#endif
