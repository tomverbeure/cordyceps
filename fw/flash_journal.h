#ifndef FLASH_JOURNAL_H
#define FLASH_JOURNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FLASH_JOURNAL_HEADER_SIZE 24

enum flash_journal_result {
    FLASH_JOURNAL_ERROR,
    FLASH_JOURNAL_UNCHANGED,
    FLASH_JOURNAL_SAVED,
};

struct flash_journal {
    uint32_t            flash_address;
    uint32_t            format;
    uint32_t            blob_size;
    uint32_t            record_size;
    uint32_t            region_size;
    uint32_t            latest_offset;
    uint64_t            sequence;
};

bool                      flash_journal_open(struct flash_journal *journal, uint32_t flash_address, size_t region_size, uint32_t format, size_t blob_size);
bool                      flash_journal_load(struct flash_journal *journal, void *blob, size_t size);
bool                      flash_journal_clear(struct flash_journal *journal);
enum flash_journal_result flash_journal_save(struct flash_journal *journal, const void *blob, size_t size);

#endif
