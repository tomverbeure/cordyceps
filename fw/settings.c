#include <stdio.h>

#include "settings.h"
#include "nvsram_rtc.h"
#include "vxw_uart.h"

struct settings settings_load(struct flash_journal *journal)
{
    struct settings settings = {0};
    if (!flash_journal_load(journal, &settings, sizeof(settings))) {
        vxw_log(">>> Settings: flash journal empty.\n\r");
        return settings;
    }

    char timestamp[20];
    nvsram_rtc_timestamp(timestamp, sizeof(timestamp));

    char buf[256];
    snprintf(buf, sizeof(buf), ">>> Settings: flash journal load (sequence: %llu, %s).\n\r", journal->sequence, timestamp);
    vxw_log(buf);
    return settings;
}

bool settings_save(struct flash_journal *journal, const struct settings *settings)
{
    enum flash_journal_result result = flash_journal_save(journal, settings, sizeof(*settings));
    if (result == FLASH_JOURNAL_UNCHANGED)
        return true;

    char timestamp[20];
    nvsram_rtc_timestamp(timestamp, sizeof(timestamp));

    char buf[256];
    if (result == FLASH_JOURNAL_SAVED) {
        snprintf(buf, sizeof(buf), ">>> Settings: flash journal save (sequence: %llu, %s).\n\r", journal->sequence, timestamp);
    }
    else {
        snprintf(buf, sizeof(buf), "!!! Settings: flash journal save failed (sequence: %llu, %s).\n\r", journal->sequence + 1, timestamp);
    }
    vxw_log(buf);

    return result == FLASH_JOURNAL_SAVED;
}

void settings_print(const struct settings *settings)
{
    const uint8_t *mac = settings->mac_address;

    char buf[80];
    snprintf(buf, sizeof(buf), ">>> Settings: valid=%d, MAC=%02x:%02x:%02x:%02x:%02x:%02x\n\r",
             settings->valid, 
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    vxw_log(buf);
}
