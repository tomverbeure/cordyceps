#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "bdm.h"
#include "vxw_uart.h"

#include "gdb.h"

#define GDBSTUB_ARCH_PPC
#define GDBSTUB_IMPLEMENTATION

#include "gdbstub/gdbstub.h"

struct gdb_state state;
bool waiting_for_stop;

void gdb_init()
{
}

static bool gdb_halt(void)
{
    if (bdm_wait_until_freeze(0) || bdm_halt_cpu())
        return true;

    vxw_log("!!! GDB halt failed.\n\r");
    return false;
}

// Callbacks that are used by gdbstub
void gdb_sys_init(void)
{
}

int gdb_sys_resume(void)
{
    if (bdm_wait_until_freeze(0) && !bdm_resume_cpu()) {
        vxw_log("!!! GDB resume failed.\n\r");
        return GDB_EOF;
    }

    return 0;
}

int gdb_sys_getc(struct gdb_state *state)
{
    while (tud_cdc_n_connected(GDB_USB_ID)) {
        int ch = tud_cdc_n_read_char(GDB_USB_ID);
        if (ch >= 0)
            return ch;

        // This is essential when a command from GDB is split over multiple
        // packets, otherwise you get into a hang loop from gdb_main to
        // gdb_sys_getc and back.
        tud_task();

        vxw_uart_process();

        // There's no point in doing scpi_uart_process because GDB shuts
        // down the target CPU when processing commands.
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

        // Needed for the same reason as gdb_sys_getc.
        tud_task();
    }

    return GDB_EOF;
}

int gdb_sys_mem_readb(struct gdb_state *state, address addr, char *val)
{
    uint8_t byte;
    if (!bdm_read_byte(addr, &byte))
        return GDB_EOF;

    *val = byte;
    return 0;
}

int gdb_sys_mem_writeb(struct gdb_state *state, address addr, char val)
{
    if (!bdm_write_byte(addr, val))
        return GDB_EOF;

    return 0;
}

int gdb_sys_continue(struct gdb_state *state)
{
    if (gdb_sys_resume() == GDB_EOF)
        return GDB_EOF;

    waiting_for_stop = true;
    return 0;
}

int gdb_sys_step(struct gdb_state *state)
{
    return GDB_EOF;
}

void gdb_process()
{
    if (!tud_cdc_n_connected(GDB_USB_ID)) {
        waiting_for_stop = false;
        return;
    }

    int signum = 5; // GDB SIGTRAP
    if (waiting_for_stop) {
        if (!bdm_wait_until_freeze(0)) {
            if (tud_cdc_n_read_char(GDB_USB_ID) != '\x03')
                return;

            if (!gdb_halt())
                return;

            signum = 2; // GDB SIGINT
        }
        waiting_for_stop = false;
    } else {
        if (tud_cdc_n_available(GDB_USB_ID) == 0)
            return;

        // Halt on attach when GDB sends its first command.
        if (!gdb_halt())
            return;
    }

    state.signum = signum;
    gdb_main(&state);
}

