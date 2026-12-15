#include "flash_journal.h"

#include <stdalign.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "hardware/sync.h"
#include "pico/platform.h"

#define RECORD_MAGIC    0x314c4e4au // "JNL1"
#define NO_RECORD       0xffffffff

// The blob starts at byte zero. The header sits at the end of the last page,
// so it can be programmed after the preceding data pages.
struct record_header {
    uint32_t magic;             // Unique number of identify journal version
    uint32_t format;            // Per-journal format identifier. E.g. settings, nvsram backup, ...
    uint64_t sequence;          // Identify the latest written blob. 64-bit should be enough. :o)
    uint32_t blob_size;
    uint32_t crc;
};

_Static_assert(sizeof(struct record_header) == FLASH_JOURNAL_HEADER_SIZE,
               "Unexpected flash journal header size");

static uint32_t crc_update(uint32_t crc, const uint8_t *bytes, size_t size)
{
    while (size--) {
        crc ^= *bytes++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t record_crc(const struct record_header *header, const uint8_t *blob)
{
    uint32_t crc = crc_update(UINT32_MAX, (const uint8_t *)header, offsetof(struct record_header, crc));
    return ~crc_update(crc, blob, header->blob_size);
}

static bool erased(const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (bytes[i] != 0xff)
            return false;
    }
    return true;
}

static bool valid_record(const struct flash_journal *journal, uint32_t offset, struct record_header *header)
{
    const uint8_t *record = (const uint8_t *)(journal->flash_address + offset);
    memcpy(header, record + journal->record_size - sizeof(*header), sizeof(*header));

    return     header->magic     == RECORD_MAGIC 
            && header->format    == journal->format 
            && header->blob_size == journal->blob_size 
            && header->crc       == record_crc(header, record);
}

// Find the most recent valid record in the journal
static void find_latest(struct flash_journal *journal)
{
    journal->latest_offset = NO_RECORD;
    journal->sequence      = 0;

    for (uint32_t sector_addr = 0; sector_addr < journal->region_size; sector_addr += FLASH_SECTOR_SIZE) {

        uint32_t sector_last_addr = sector_addr + FLASH_SECTOR_SIZE - journal->record_size;

        for (uint32_t offset = sector_addr; offset <= sector_last_addr; offset += journal->record_size) {

            struct record_header header;
            if (!valid_record(journal, offset, &header))
                continue;

            if (journal->latest_offset == NO_RECORD || header.sequence > journal->sequence) {
                journal->latest_offset = offset;
                journal->sequence      = header.sequence;
            }
        }
    }
}

// Define a journal.
bool flash_journal_open(
            struct flash_journal *  journal,
            uint32_t                flash_address,
            size_t                  region_size,        // Total flash size reserved for the journal
            uint32_t                format,
            size_t                  blob_size)
{
    if (!journal)
        return false;

    *journal = (struct flash_journal){0};

    // The record_header is stored *after* the blob data, to make sure that it gets
    // programmed last.
    uint32_t record_size = (blob_size + sizeof(struct record_header) + FLASH_PAGE_SIZE - 1) & ~(FLASH_PAGE_SIZE - 1u);

    journal->flash_address  = flash_address;
    journal->format         = format;
    journal->blob_size      = blob_size;
    journal->record_size    = record_size;
    journal->region_size    = region_size;

    find_latest(journal);
    return true;
}

static bool have_latest(struct flash_journal *journal)
{
    if (journal->latest_offset == NO_RECORD)
        return false;

    struct record_header header;
    if (!valid_record(journal, journal->latest_offset, &header) || header.sequence != journal->sequence)
        find_latest(journal);

    return journal->latest_offset != NO_RECORD;
}

bool flash_journal_load(struct flash_journal *journal, void *blob, size_t size)
{
    if (journal->flash_address == 0)
        return false;

    if (!have_latest(journal))
        return false;

    const uint8_t *record = (const uint8_t *)(journal->flash_address + journal->latest_offset);
    memcpy(blob, record, size);
    return true;
}

static bool erase_sector(uint32_t sector_address)
{
    const uint8_t *sector = (const uint8_t *)sector_address;
    if (erased(sector, FLASH_SECTOR_SIZE))
        return true;

    // Prevent interrupt handlers from accessing XIP during the erase.
    uint32_t irq_state = save_and_disable_interrupts();
    flash_range_erase(sector_address - XIP_BASE, FLASH_SECTOR_SIZE);
    restore_interrupts(irq_state);

    return erased(sector, FLASH_SECTOR_SIZE);
}

bool flash_journal_clear(struct flash_journal *journal)
{
    for (uint32_t offset = 0; offset < journal->region_size; offset += FLASH_SECTOR_SIZE) {
        if (!erase_sector(journal->flash_address + offset)) {
            // Some records may still be valid after a partial erase.
            find_latest(journal);
            return false;
        }
    }

    journal->latest_offset = NO_RECORD;
    journal->sequence      = 0;
    return true;
}

static uint32_t next_record(const struct flash_journal *journal)
{
    // Check if there is an empty record in the current sector
    uint32_t offset = 0;
    if (journal->latest_offset != NO_RECORD) {
        uint32_t sector_addr        = journal->latest_offset & ~(FLASH_SECTOR_SIZE - 1u);
        uint32_t sector_last_addr   = sector_addr + FLASH_SECTOR_SIZE - journal->record_size;

        for (offset = journal->latest_offset + journal->record_size;
             offset <= sector_last_addr; 
             offset += journal->record_size) 
        {
            const uint8_t *record = (const uint8_t *)(journal->flash_address + offset);
            if (erased(record, journal->record_size))
                // Empty record found. Done.
                return offset;
        }

        // Move to the next sector.
        offset = sector_addr + FLASH_SECTOR_SIZE;
        if (offset == journal->region_size)
            offset = 0;
    }

    // If the next sector isn't empty, then erase it. There should always
    // be at least 1 sector that is stale.
    if (!erase_sector(journal->flash_address + offset))
        return NO_RECORD;

    return offset;
}

enum flash_journal_result flash_journal_save(struct flash_journal *journal,
                                            const void *blob, size_t size)
{
    // Don't save to flash if the contents don't change.
    if (have_latest(journal) &&
        !memcmp((const uint8_t *)(journal->flash_address + journal->latest_offset), blob, size))
        return FLASH_JOURNAL_UNCHANGED;

    struct record_header header = {
        .magic      = RECORD_MAGIC,
        .format     = journal->format,
        .sequence   = journal->sequence + 1,
        .blob_size  = journal->blob_size,
    };
    header.crc = record_crc(&header, blob);

    uint32_t record_offset = next_record(journal);
    if (record_offset == NO_RECORD)
        return FLASH_JOURNAL_ERROR;

    uint32_t flash_offset = journal->flash_address - XIP_BASE + record_offset;

    // Erase happens with flash sectors, but writing with pages, which are smaller.
    // Split a record into pages and flash them one by one.
    for (uint32_t offset = 0; offset < journal->record_size; offset += FLASH_PAGE_SIZE) {
        alignas(uint32_t) uint8_t page[FLASH_PAGE_SIZE];
        memset(page, 0xff, FLASH_PAGE_SIZE);
        if (offset < size) {
            size_t count = size - offset;
            if (count > FLASH_PAGE_SIZE)
                count = FLASH_PAGE_SIZE;

            // Copy the blob data
            memcpy(page, (const uint8_t *)blob + offset, count);
        }

        if (offset + FLASH_PAGE_SIZE == journal->record_size)
            // Copy the record header
            memcpy(page + FLASH_PAGE_SIZE - sizeof(header), &header, sizeof(header));

        uint32_t irq_state = save_and_disable_interrupts();
        flash_range_program(flash_offset + offset, page, sizeof(page));
        restore_interrupts(irq_state);
    }

    // Check that the full blog + header has been written correctly.
    struct record_header saved;
    if (!valid_record(journal, record_offset, &saved) ||
        saved.sequence != header.sequence || saved.crc != header.crc)
        return FLASH_JOURNAL_ERROR;

    journal->latest_offset  = record_offset;
    journal->sequence       = header.sequence;
    return FLASH_JOURNAL_SAVED;
}
