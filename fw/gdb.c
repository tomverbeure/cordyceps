#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "vxw_uart.h"

#include "gdb.h"

#define GDBSTUB_ARCH_PPC
#define GDBSTUB_IMPLEMENTATION

#include "gdbstub/gdbstub.h"

struct gdb_state state;

void gdb_init()
{
}

// Callbacks that are used by gdbstub

void gdb_sys_init(void)
{
}

int gdb_sys_getc(struct gdb_state *state)
{
    // FIXME: for now, everything is blocking which kill other RP2350 processes...
    while (tud_cdc_n_connected(GDB_USB_ID)) {
        int ch = tud_cdc_n_read_char(GDB_USB_ID);
        if (ch >= 0)
            return ch;

        tud_task();
    }

    return GDB_EOF;
}

int gdb_sys_putchar(struct gdb_state *state, int ch)
{
    uint8_t byte = (uint8_t)ch;

    while (tud_cdc_n_connected(GDB_USB_ID)) {
        if (tud_cdc_n_write_char(GDB_USB_ID, (char)byte) == 1) {
            tud_cdc_n_write_flush(GDB_USB_ID);
            return byte;
        }

        tud_cdc_n_write_flush(GDB_USB_ID);
        tud_task();
    }

    return GDB_EOF;
}

int gdb_sys_mem_readb(struct gdb_state *state, address addr, char *val)
{
    return GDB_EOF;
}

int gdb_sys_mem_writeb(struct gdb_state *state, address addr, char val)
{
    return GDB_EOF;
}

int gdb_sys_continue(struct gdb_state *state)
{
    return GDB_EOF;
}

int gdb_sys_step(struct gdb_state *state)
{
    return GDB_EOF;
}

void gdb_process()
{
    uint8_t buf[64];

    int usb_rx_count    = tud_cdc_n_available(GDB_USB_ID);
    if (usb_rx_count > 0){
        gdb_main(&state);
    }
}

