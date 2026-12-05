/* Minimal USB CDC-ACM for CC2531 — only what is needed to receive text.
 * Based on the CC2531 USB register map from Contiki 2.7 (BSD-3-Clause,
 * cpu/cc253x/usb), rewritten for faronov/cc2530-zigbee LLVM stack.
 * No Contiki process/event layer: one P2 ISR + a foreground getc().
 */
#include "cc2530_mmio.h"
#include <stdint.h>
#include <string.h>

/* --- CC2531 USB XREG map (0x6200..) --- */
#define U_ADDR   0x6200u
#define U_POW    0x6201u
#define U_IIF    0x6202u
#define U_OIF    0x6204u
#define U_CIF    0x6206u
#define U_IIE    0x6207u
#define U_OIE    0x6209u
#define U_CIE    0x620Bu
#define U_INDEX  0x620Eu
#define U_CTRL   0x620Fu
#define U_MAXI   0x6210u
#define U_CS0    0x6211u
#define U_CSIL   0x6211u
#define U_CSIH   0x6212u
#define U_MAXO   0x6213u
#define U_CSOL   0x6214u
#define U_CSOH   0x6215u
#define U_CNT0   0x6216u
#define U_CNTL   0x6216u
#define U_CNTH   0x6217u
#define U_F0     0x6220u
#define U_F3     0x6226u

#define UR(a)  MMIO_XREAD((a))
#define UW(a,v) MMIO_XWRITE((a),(uint8_t)(v))

#define CS0_CLR_SETUP_END 0x80u
#define CS0_CLR_OUTPKT    0x40u
#define CS0_SEND_STALL    0x20u
#define CS0_SETUP_END     0x10u
#define CS0_DATA_END      0x08u
#define CS0_INPKT_RDY     0x02u
#define CS0_OUTPKT_RDY    0x01u
#define CSIL_INPKT_RDY    0x01u
#define CSOL_OUTPKT_RDY   0x01u
#define USBIF_BIT         0x20u   /* P2IFG.5 = USBIF */

/* 0x1209 is the pid.codes vendor id for open source projects; 0xCC31 stands
 * for CC2531. The previous 0x1234:0x5678 pair belongs to no one in particular
 * but is the classic "unspecified vendor" value, so it collides with other
 * hobby hardware in lsusb and in /dev/serial/by-id. */
#define VID_LO 0x09u
#define VID_HI 0x12u
#define PID_LO 0x31u
#define PID_HI 0xccu

/* --- Descriptors --- */
/* No string descriptors: iManufacturer/iProduct/iSerial are 0. Advertising
 * indexes 1..3 while only the LANGID descriptor existed made the host read a
 * malformed string descriptor during enumeration. */
static const MCU_CODE uint8_t dev_desc[] = {
  18, 0x01, 0x00, 0x02, 0x02, 0x00, 0x00, 0x20,
  VID_LO, VID_HI, PID_LO, PID_HI, 0x00, 0x01, 0x01, 0x02, 0x03, 0x01
};

/* 63 bytes total, i.e. one full-speed control packet. EP0 has a single 64-byte
 * FIFO here, so a descriptor longer than 64 bytes cannot be sent without a
 * chunked data stage; the 4-byte ACM functional descriptor was dropped to stay
 * under that limit (cdc_acm binds on class/subclass/protocol alone). */
static const MCU_CODE uint8_t cfg_desc[] = {
  9, 0x02, 63, 0x00, 2, 1, 0, 0x80, 250,
  /* interface 0: CDC control */
  9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
  5, 0x24, 0x00, 0x10, 0x01,             /* header */
  5, 0x24, 0x01, 0x00, 0x01,             /* call management */
  5, 0x24, 0x06, 0x00, 0x01,             /* union */
  7, 0x05, 0x81, 0x03, 16, 0, 255,       /* notification EP */
  /* interface 1: CDC data */
  9, 0x04, 1, 0, 2, 0x0a, 0x00, 0x00, 0,
  7, 0x05, 0x82, 0x02, 64, 0, 0,         /* bulk IN (declared only) */
  7, 0x05, 0x03, 0x02, 64, 0, 0          /* bulk OUT (PC -> CC2531) */
};

static const MCU_CODE uint8_t str0[] = {4, 0x03, 0x09, 0x04};

/* Manufacturer and product strings. Both boards carry the same product name -
 * "TI CC2531 Zigbee" plus an easy four digit tag - so they are recognisable in
 * a device list without being mistaken for one specific unit; the per-unit
 * difference is the serial number below, which carries the IEEE address. */
static const MCU_CODE uint8_t str1[] = {0x12u, 0x03u, 0x6fu, 0x00u, 0x70u, 0x00u, 0x65u, 0x00u, 0x6eu, 0x00u, 0x63u, 0x00u, 0x6fu, 0x00u, 0x64u, 0x00u, 0x65u, 0x00u};
static const MCU_CODE uint8_t str2[] = {0x2cu, 0x03u, 0x54u, 0x00u, 0x49u, 0x00u, 0x20u, 0x00u, 0x43u, 0x00u, 0x43u, 0x00u, 0x32u, 0x00u, 0x35u, 0x00u, 0x33u, 0x00u, 0x31u, 0x00u, 0x20u, 0x00u, 0x5au, 0x00u, 0x69u, 0x00u, 0x67u, 0x00u, 0x62u, 0x00u, 0x65u, 0x00u, 0x65u, 0x00u, 0x20u, 0x00u, 0x31u, 0x00u, 0x32u, 0x00u, 0x30u, 0x00u, 0x39u, 0x00u};

/* Serial number string: the device's own IEEE address as 16 upper case hex
 * digits. Two boards running this firmware then differ in /dev/serial/by-id
 * (usb-1209_CC31_00124B0009F0BD63-if00), which the previous firmware could not
 * offer because it advertised no serial descriptor at all. */
static uint8_t MCU_XDATA serial_desc[34];

void usb_cdc_set_serial(const uint8_t *ieee)
{
  uint8_t i;
  serial_desc[0] = 34u;
  serial_desc[1] = 0x03u;
  for (i = 0; i < 8u; i++) {
    uint8_t byte = ieee[7u - i];          /* IEEE is stored least significant first */
    uint8_t hi = (uint8_t)(byte >> 4), lo = (uint8_t)(byte & 0x0fu);
    serial_desc[2u + i * 4u] = (uint8_t)(hi < 10u ? '0' + hi : 'A' + hi - 10u);
    serial_desc[3u + i * 4u] = 0u;
    serial_desc[4u + i * 4u] = (uint8_t)(lo < 10u ? '0' + lo : 'A' + lo - 10u);
    serial_desc[5u + i * 4u] = 0u;
  }
}

/* --- State (XDATA, tiny) --- */
static uint8_t MCU_XDATA rx_buf[64];
static uint8_t MCU_XDATA rx_head, rx_tail;
static uint8_t MCU_XDATA setup[8];
static uint8_t MCU_XDATA line_coding[7];
static volatile uint8_t MCU_XDATA configured;
static uint8_t MCU_XDATA ep0_data_stage;   /* 1 = doi DATA OUT cua SET_LINE_CODING */
static volatile uint8_t MCU_XDATA usb_reset_seen;
static uint8_t MCU_XDATA pending_addr;
static uint8_t MCU_XDATA have_pending_addr;
static uint16_t MCU_XDATA addr_hold;

/* Diagnostics, read through the Pico debugger (chip_read.py). Kept in one
 * global so the addresses stay easy to find with llvm-nm.
 *   [0] bus resets seen      [1] SETUP packets received
 *   [2..5] last SETUP bmRequestType/bRequest/wValue
 *   [6] stalls sent          [7] 0xA5 once usb_cdc_init ran
 *   [8] USBCNT0 of the last OUTPKT_RDY (8 = setup, 0 = status stage) */
uint8_t usb_dbg[12];

#ifndef USB_PULLUP_BIT
#define USB_PULLUP_BIT 0x01u               /* P1.0 (mac dinh, CC2531EMK) */
#endif
#ifndef USB_PULLUP_PORT
#define USB_PULLUP_PORT SOC_P1
#endif
#ifndef USB_PULLUP_SEL
#define USB_PULLUP_SEL SOC_P1SEL
#endif
#ifndef USB_PULLUP_DIR
#define USB_PULLUP_DIR SOC_P1DIR
#endif

/* The endpoint FIFO is a window at one fixed address, not an array: each read
 * or write of USBF0 pops/pushes the next byte and the controller advances its
 * internal pointer. Reading USBF0+1..+7 touches USBPOW, USBF1, USBF2, USBF3
 * instead (the FIFO windows are 2 bytes apart), which is why only the first
 * two bytes of the setup packet ever looked right and wValue came back as
 * 0xEEEE. Same for the IN direction when loading a descriptor. */
#define FIFO_PUSH(b)  UW(U_F0, (b))
#define FIFO_POP()    UR(U_F0)

/* EP0 moves at most 32 bytes per packet on this controller (Contiki's cc253x
 * driver refuses to build with a control endpoint larger than that), so a
 * descriptor is copied into a buffer and handed to the host one packet at a
 * time, driven from the poll loop. Sending 63 bytes as a single packet made the
 * host receive 32 of them and fail the configuration read with -ENODATA. */
#define EP0_PACKET 32u

static uint8_t MCU_XDATA tx_buf[64];
static uint8_t MCU_XDATA tx_len, tx_pos;
static volatile uint8_t MCU_XDATA tx_busy;

static void MCU_COMMON_CODE ep0_chunk(void)
{
  uint8_t i, n = (uint8_t)(tx_len - tx_pos);
  uint8_t cs = CS0_INPKT_RDY;

  if (n > (uint8_t)EP0_PACKET) n = (uint8_t)EP0_PACKET;
  if ((uint8_t)(tx_pos + n) >= tx_len) cs |= CS0_DATA_END;
  UW(U_INDEX, 0);
  for (i = 0; i < n; i++) FIFO_PUSH(tx_buf[tx_pos + i]);
  UW(U_CNT0, n);
  tx_pos = (uint8_t)(tx_pos + n);
  UW(U_CS0, cs);
}

/* Send the data stage of a control transfer. The device must never return more
 * bytes than wLength asked for. */
static void MCU_COMMON_CODE ep0_send_n(const MCU_CODE uint8_t *code,
                                       const uint8_t MCU_XDATA *ram,
                                       uint8_t len, uint16_t wlen)
{
  uint8_t i, n = len;
  if (wlen < (uint16_t)n) n = (uint8_t)wlen;
  for (i = 0; i < n; i++) tx_buf[i] = code ? code[i] : ram[i];
  tx_len = n;
  tx_pos = 0;
  tx_busy = 1;
  ep0_chunk();
}

static void MCU_COMMON_CODE ep0_send(const MCU_CODE uint8_t *data, uint8_t len,
                                     uint16_t wlen)
{
  ep0_send_n(data, 0, len, wlen);
}

static void MCU_COMMON_CODE ep0_send_ram(const uint8_t MCU_XDATA *data, uint8_t len,
                                         uint16_t wlen)
{
  ep0_send_n(0, data, len, wlen);
}

static void MCU_COMMON_CODE ep0_zlp(void)
{
  /* The controller builds the zero-length status packet itself when DATA_END is
   * raised: loading CNT0=0 with INPKT_RDY leaves the packet stuck in the FIFO
   * and the host retries the status stage forever ("Device not responding to
   * setup address"). Contiki's cc253x driver does exactly this write. */
  UW(U_INDEX, 0);
  UW(U_CS0, (uint8_t)(CS0_CLR_OUTPKT | CS0_DATA_END));
}

static void MCU_COMMON_CODE ep0_stall(void)
{
  usb_dbg[6]++;
  UW(U_INDEX, 0);
  UW(U_CS0, CS0_SEND_STALL);
}

static void MCU_COMMON_CODE ep0_setup(void)
{
  uint8_t i;
  uint16_t value, wlen;

  UW(U_INDEX, 0);
  for (i = 0; i < 8; i++) setup[i] = FIFO_POP();
  UW(U_CS0, CS0_CLR_OUTPKT);
  usb_dbg[1]++;
  usb_dbg[2] = setup[0];
  usb_dbg[3] = setup[1];
  usb_dbg[4] = setup[2];
  usb_dbg[5] = setup[3];
  /* wValue, not wIndex: for GET_DESCRIPTOR the descriptor type lives in the
   * high byte of wValue and wIndex is the language id (0). Testing wIndex made
   * every GET_DESCRIPTOR miss and fall through to a STALL, which is exactly
   * what the host reported as "device descriptor read/64, error -32". */
  value = (uint16_t)setup[2] | ((uint16_t)setup[3] << 8);
  wlen = (uint16_t)setup[6] | ((uint16_t)setup[7] << 8);

  if (setup[0] & 0x80) {                 /* device -> host */
    if (setup[1] == 0x06) {              /* GET_DESCRIPTOR */
      if (value == 0x0100u) { ep0_send(dev_desc, sizeof(dev_desc), wlen); return; }
      if (value == 0x0200u) { ep0_send(cfg_desc, sizeof(cfg_desc), wlen); return; }
      if (value == 0x0301u) { ep0_send(str1, sizeof(str1), wlen); return; }
      if (value == 0x0302u) { ep0_send(str2, sizeof(str2), wlen); return; }
      if (value == 0x0303u) { ep0_send_ram(serial_desc, serial_desc[0], wlen); return; }
      if ((value & 0xff00u) == 0x0300u) { ep0_send(str0, sizeof(str0), wlen); return; }
    }
    if (setup[0] == 0xa1 && setup[1] == 0x21) { /* GET_LINE_CODING */
      ep0_send_ram(line_coding, 7, wlen); return;
    }
    ep0_stall();
    return;
  }

  /* host -> device */
  if (setup[1] == 0x05) {                /* SET_ADDRESS */
    /* The address must only take effect after the status stage has been
     * transmitted: the host still sends its IN token to the old address. */
    ep0_zlp();
    pending_addr = (uint8_t)value & 0x7fu;
    have_pending_addr = 1;
    addr_hold = 2000u;
    return;
  }
  if (setup[1] == 0x09) {                /* SET_CONFIGURATION */
    configured = value;
    UW(U_INDEX, 3);
    UW(U_MAXO, 8u);                     /* MAXO counts 8-byte units: 64 B */
    UW(U_CSOL, 0);
    UW(U_OIE, UR(U_OIE) | 0x08u);       /* EP3 OUT interrupt */
    ep0_zlp();
    return;
  }
  if (setup[0] == 0x21 && setup[1] == 0x20 && wlen == 7) {
    /* SET_LINE_CODING: du lieu den o DATA OUT sau, khong phai trong SETUP. */
    ep0_data_stage = 1;
    return;
  }
  if (setup[0] == 0x21 && setup[1] == 0x22) { ep0_zlp(); return; }
  ep0_stall();
}

/* Foreground poll — LLVM build has no ISR support in this stack.
 * Dongle is USB-powered, so we poll every main-loop pass. */
void usb_cdc_poll(void)
{
  uint8_t i, cif, iif, oif, n, b;

  cif = UR(U_CIF);
  if (cif) {
    if (cif & 0x01u) {               /* bus reset */
      usb_reset_seen = 1;
      usb_dbg[0]++;
      configured = 0;
      /* The controller keeps USBADDR across a bus reset. If it is left at the
       * address of a failed enumeration the device stops answering address 0
       * and can never be enumerated again until it is power cycled. */
      UW(U_ADDR, 0);
      ep0_data_stage = 0;
    }
    UW(U_CIF, cif);                  /* write 1 to clear */
  }

  iif = UR(U_IIF);
  oif = UR(U_OIF);
  if (iif) UW(U_IIF, iif);
  if (oif) UW(U_OIF, oif);

  /* EP0 is driven from its own endpoint state instead of an interrupt flag: a
   * SETUP packet arrives on the OUT side, and looking only at the IN flag left
   * every control request unanswered, so enumeration failed before the host
   * ever read a descriptor. */
  UW(U_INDEX, 0);
  if (UR(U_CS0) & CS0_SETUP_END) UW(U_CS0, CS0_CLR_SETUP_END);
  if (UR(U_CS0) & CS0_OUTPKT_RDY) {
    uint8_t cnt = UR(U_CNT0);
    usb_dbg[8] = cnt;
    if (cnt == 0u) {
      /* Status stage of a control-IN transfer: an empty OUT packet. It is not
       * a new request; reading the FIFO here returned stale bytes and the
       * request was misparsed, which made the host see a babble (-EPROTO). */
      UW(U_CS0, CS0_CLR_OUTPKT);
    } else if (ep0_data_stage) {
      uint8_t k = cnt;
      if (k > 7) k = 7;
      for (i = 0; i < k; i++) line_coding[i] = FIFO_POP();
      UW(U_CS0, CS0_CLR_OUTPKT);
      ep0_data_stage = 0;
      ep0_zlp();
    } else {
      ep0_setup();
    }
  }

  /* Feed the next packet of a multi-packet data stage as soon as the host has
   * taken the previous one. */
  if (tx_busy && !(UR(U_CS0) & CS0_INPKT_RDY)) {
    if (tx_pos >= tx_len) tx_busy = 0;
    else ep0_chunk();
  }

  /* A SET_ADDRESS queued its status packet on the previous pass. The new
   * address becomes valid only after that packet has left, which the
   * controller signals by clearing DATA_END; the counter is a safety net for a
   * host that never completes the status stage. */
  if (have_pending_addr) {
    if (!(UR(U_CS0) & CS0_DATA_END) || --addr_hold == 0u) {
      UW(U_ADDR, pending_addr);
      have_pending_addr = 0;
    }
  }

  if (oif & 0x08u) {
    UW(U_INDEX, 3);
    n = UR(U_CNTL);
    for (i = 0; i < n; i++) {
      b = UR(U_F3);
      rx_buf[rx_head] = b;
      rx_head = (uint8_t)(rx_head + 1u) & 63u;
    }
    UW(U_CSOL, UR(U_CSOL) & (uint8_t)~CSOL_OUTPKT_RDY);
  }
}

/* 1 once the host has selected a configuration, i.e. the port is usable. */
uint8_t usb_cdc_ready(void)
{
  return configured;
}

void usb_cdc_init(void)
{
  /* P1.0 = USB pull-up (CC2531EMK wiring). */
  MMIO_CLEAR(USB_PULLUP_SEL, USB_PULLUP_BIT);
  MMIO_SET(USB_PULLUP_DIR, USB_PULLUP_BIT);
  MMIO_SET(USB_PULLUP_PORT, USB_PULLUP_BIT);

  rx_head = rx_tail = 0;
  configured = 0;
  line_coding[0] = 0x80; line_coding[1] = 0x25; /* 9600 */
  line_coding[2] = line_coding[3] = 0;
  line_coding[4] = 0; line_coding[5] = 0; line_coding[6] = 8;

  UW(U_POW, 0x01u);            /* USB enable, PLL off until control */
  UW(U_CTRL, 0x03u);           /* USB_EN | PLL_EN */
  while (!(UR(U_CTRL) & 0x80u)) { }   /* wait PLL lock */

  UW(U_IIE, 0x01u);            /* EP0 IN/control interrupt */
  UW(U_OIE, 0);
  UW(U_CIE, 0x07u);            /* RESET | RESUME | SUSPEND */

  usb_dbg[7] = 0xa5u;          /* usb_cdc_init reached this point */
}

uint8_t usb_cdc_getc(void)
{
  if (rx_head == rx_tail) return 0;
  {
    uint8_t b = rx_buf[rx_tail];
    rx_tail = (uint8_t)(rx_tail + 1u) & 63u;
    return b;
  }
}
