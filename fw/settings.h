#ifndef SETTINGS_H
#define SETTINGS_H

#include "flash_journal.h"

#define MAC_ADDRESS_SIZE 6

struct settings {
    bool valid;
    uint8_t mac_address[MAC_ADDRESS_SIZE];

    // Sized so that settings + the flash journal record header adds up
    // to 256 bytes, which is the flash page programming size.
    uint8_t reserved[225]; 
};

_Static_assert(sizeof(struct settings) + FLASH_JOURNAL_HEADER_SIZE == 256,
               "Settings and journal header must fill one 256-byte flash page");

struct settings settings_load(struct flash_journal *journal);
bool settings_save(struct flash_journal *journal, const struct settings *settings);
void settings_print(const struct settings *settings);

#endif
