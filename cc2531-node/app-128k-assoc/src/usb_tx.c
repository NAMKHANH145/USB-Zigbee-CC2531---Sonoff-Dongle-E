/* SPDX-License-Identifier: BSD-3-Clause
 * Bulk-IN telemetry on EP2 for the CC2531 CDC node.
 *
 * usb_cdc.c only implements the receive direction (EP3 OUT -> PC). Its
 * configuration descriptor already declares the bulk IN endpoint (0x82), so the
 * host creates a writable/readable /dev/ttyACM1, but nothing ever fills that
 * FIFO.
 *
 * That matters here because the Pico debugger cannot read this chip's RAM: it
 * executes `MOVX A,@DPTR`, which returns 0 for every XDATA address on this
 * CC2531 (only the XREG window at 0x6000+ answers), so chip_read.py printed
 * zeros for node_status/assoc_log no matter what the firmware did. Every
 * conclusion about the association frames therefore had to be inferred instead
 * of observed. This file adds the missing channel and leaves usb_cdc.c
 * untouched, because that driver is known good.
 *
 * EP registers (map documented in usb_cdc.c): the USBCSI and USBCNT pairs are
 * selected by USBCSIL_INDEX, and the selected endpoint's FIFO window is
 * USBF0 + 2*EP.
 */
#include "cc2530_mmio.h"
#include <stdint.h>

/* main.c includes usb_cdc.c before this file; redeclaring the two entry points
 * keeps this unit independent of the include order without duplicating the
 * driver's definitions. */
void usb_cdc_poll(void);
uint8_t usb_cdc_ready(void);

#define UT_INDEX 0x620Eu
#define UT_CSIL  0x6211u
#define UT_CNTL  0x6216u
#define UT_CNTH  0x6217u
#define UT_FIFO  0x6224u    /* USBF2 */
#define UT_EP    2u
#define UT_RDY   0x01u
#define UT_PACKET 64u
#define UT_TEXT  128u

/* [0] packets sent, [1] host-busy misses, [2] last packet length,
 * [3] frames queued but dropped, [4] 0xA5 once used, [5] last chunk count. */
uint8_t usb_tx_dbg[6];

static uint8_t ut_text[UT_TEXT];
static uint8_t ut_len;

/* Give up instead of spinning: the foreground loop must keep servicing EP0 and
 * the EP3 receive path, and a wedged IN bank must not freeze the radio. */
static uint8_t ut_free(void)
{
    uint8_t guard = 0;

    MMIO_XWRITE(UT_INDEX, UT_EP);
    while ((MMIO_XREAD(UT_CSIL) & UT_RDY) && guard++ < 100u) {
        usb_cdc_poll();          /* leaves USBCSIL_INDEX on EP0/EP3 */
        MMIO_XWRITE(UT_INDEX, UT_EP);
    }
    return (MMIO_XREAD(UT_CSIL) & UT_RDY) ? 0u : 1u;
}

static uint8_t ut_packet(const uint8_t *b, uint8_t n)
{
    uint8_t i;

    if (n == 0u || n > UT_PACKET) return 0u;
    if (!ut_free()) { usb_tx_dbg[1]++; return 0u; }
    for (i = 0; i < n; i++) MMIO_XWRITE(UT_FIFO, b[i]);
    MMIO_XWRITE(UT_CNTL, n);
    MMIO_XWRITE(UT_CNTH, 0u);
    MMIO_XWRITE(UT_CSIL, UT_RDY);          /* set INPKT_RDY */
    usb_tx_dbg[0]++;
    usb_tx_dbg[2] = n;
    usb_tx_dbg[4] = 0xA5u;
    return 1u;
}

static void ut_flush(void)
{
    uint8_t off = 0;

    if (!usb_cdc_ready()) { ut_len = 0; return; }
    usb_tx_dbg[5] = 0;
    while (off < ut_len) {
        uint8_t n = (uint8_t)(ut_len - off);
        if (n > UT_PACKET) n = (uint8_t)UT_PACKET;
        if (!ut_packet(&ut_text[off], n)) { usb_tx_dbg[3]++; break; }
        usb_tx_dbg[5]++;
        off = (uint8_t)(off + n);
    }
    ut_len = 0;
}

static void ut_putc(uint8_t c)
{
    if (ut_len >= UT_TEXT) ut_flush();     /* never silently truncate */
    ut_text[ut_len++] = c;
}

static void ut_str(const char *s)
{
    while (*s) ut_putc((uint8_t)*s++);
}

static const char ut_hex[] = "0123456789ABCDEF";

static void ut_hex8(uint8_t v)
{
    ut_putc((uint8_t)ut_hex[v >> 4]);
    ut_putc((uint8_t)ut_hex[v & 15u]);
}

static void ut_hex16(uint16_t v)
{
    ut_hex8((uint8_t)(v >> 8));
    ut_hex8((uint8_t)v);
}

/* One record: "<tag> <len> <hex>" or "<tag> <hex>", CR LF terminated. */
void usb_tx_frame(const char *tag, const uint8_t *b, uint8_t n)
{
    uint8_t i;

    usb_tx_dbg[4] = 0xA5u;
    ut_str(tag);
    ut_putc(' ');
    ut_hex8(n);
    ut_putc(' ');
    for (i = 0; i < n; i++) {
        ut_hex8(b[i]);
        if (ut_len >= UT_TEXT - 4u) ut_flush();
    }
    ut_putc('\r');
    ut_putc('\n');
    ut_flush();
}

/* "<tag> <u16> <u16> ..." for small numeric records. */
void usb_tx_status(const char *tag, const uint8_t *b, uint8_t n)
{
    uint8_t i;

    usb_tx_dbg[4] = 0xA5u;
    ut_str(tag);
    ut_putc(' ');
    for (i = 0; i < n; i++) {
        ut_hex8(b[i]);
        ut_putc(' ');
        if (ut_len >= UT_TEXT - 4u) ut_flush();
    }
    ut_putc('\r');
    ut_putc('\n');
    ut_flush();
}

void usb_tx_value(const char *tag, uint16_t v)
{
    usb_tx_dbg[4] = 0xA5u;
    ut_str(tag);
    ut_putc(' ');
    ut_hex16(v);
    ut_putc('\r');
    ut_putc('\n');
    ut_flush();
}
