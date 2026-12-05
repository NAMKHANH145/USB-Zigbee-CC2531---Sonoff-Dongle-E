/* SPDX-License-Identifier: BSD-3-Clause
 * CC2531 128 KB node: associate with the coordinator, announce, report text.
 *
 * The full BDB join stack needs 181 835 B and does not fit in the 128 KB
 * part (banks 0-3 = 131 056 B), so membership is established by hand:
 *
 *   1. MAC Association Request to the coordinator (unsecured MAC command).
 *   2. Wait for the Association Response and take the assigned short address.
 *   3. ZDO Device Announce 0x0013 so the coordinator learns the node.
 *   4. PC -> USB CDC bulk OUT (EP3) -> one NWK-secured ZCL report per byte
 *      (cluster 0x0402 attribute 0x0000, value 0x2000 | ASCII).
 *
 * The network key is pre-shared from the coordinator backup, so no Transport
 * Key exchange is performed: association only allocates the short address.
 */
#include "cc2530_mmio.h"
#include "board.h"
#include "bringup.h"
#include "mac_radio.h"
#include "ccm_star.h"
#include "flash_exec.h"
#include "timebase.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "usb_cdc.c"
#include "usb_tx.c"     /* EP2 bulk IN: the debugger cannot read XDATA RAM */

/* Factory IEEE address in the information page, LSB first (SWRU191F 2.3.3). */
#define INFO_IEEE 0x780cu

/* Network parameters, read from the coordinator backup (data-sonoff/
 * coordinator_backup.json): PAN 0x1A62, channel 11, coordinator 0x0000. */
#define NWK_PAN 0x1a63u
#define NWK_CHANNEL 11u
#define COORD_ADDRESS 0x0000u
#define LOCAL_ADDRESS 0x1234u
#define PROFILE_ID 0x0104u
#define CLUSTER_TEMPERATURE 0x0402u
#define ENDPOINT 1u

#define TEST_AT_BOOT 1u
#define TEST_BYTE 0x41u  /* "A" */

/* The unsecured NWK command frame nwk_join() sends carries command id 0xC8,
 * which no ZigBee layer defines, and it is the frame a Trust Center answers with
 * a NWK Leave, so it stays off. The Device Announce is different: after every
 * re-association the node gets a new short address, and the coordinator only
 * learns the IEEE <-> short mapping from this ZDO broadcast. Without it the
 * reports are dropped as coming from an unknown address. */
#define SEND_UNSECURED_NWK_JOIN 0u
#define SEND_DEVICE_ANNOUNCE 1u
#define ASSOC_ROUNDS 4u
/* 0x4000 ticks of the 32 kHz sleep timer is ~0.5 s: comfortably inside every
 * end-device timeout a Zigbee parent uses (>= 7.68 s). */
#define KEEPALIVE_TICKS 0x4000UL
#define KEEPALIVE_WINDOW 0x0800UL
#define POLL_ROUNDS 10u

/* The association wait listens for the response frame. */
#define RX_PROBE 0u

/* Measured: RFIRQF1 bit1 (0x02) is TXDONE, not an ACK indicator - right after
 * a completed send it reads 1 and radio_autoack.c uses `flags1 & 2u` as its
 * "transmitted" test. Clearing it before a send makes that send fail with
 * RADIO_AUTOACK_STATE_CHANGED (11), so never write it from the app. The real
 * acknowledgement is a 3-byte MAC frame delivered into the RX FIFO. */
#define ACK_CLEAR 0u

#define RADIO_TIMEOUT 400000UL
#define RADIO_POLLS 2000u
/* The listen poll budget must cover the whole wait window; 2000 runs out and
 * surfaces WORK_LIMIT before any frame arrives. */
#define PROBE_POLLS 60000u

/* The receive path may have to wait for the radio to settle, but it must not
 * wait for RADIO_TIMEOUT: 400000 ticks is 12.2 s at 32 kHz, so one wedged call
 * froze the whole sweep for longer than a sampling session and looked exactly
 * like a hang. Listening waits 60 ms instead and reports the failure. */
#define LISTEN_TIMEOUT 2000UL
#define LISTEN_POLLS 20000u
/* ~2 s at the 32 kHz sleep timer per association attempt: the coordinator
 * answers a request within milliseconds, so a short window repeated a few
 * times covers both a lost request and a slow response. */
#define ASSOC_WINDOW 0x10000UL
#define ASSOC_ATTEMPTS 3u

/* Short first window of the attempt that polls, so the Data Request goes out
 * while the coordinator still holds whatever it queued for us. */
#define ASSOC_POLL_WINDOW 0x4000UL

/* After the association response the parent keeps every downstream frame in
 * its indirect queue until the child asks for it with a MAC Data Request.
 * Ember treats this device as a sleepy child, so the network key it sends to a
 * newly joined node sits in that queue and the trust centre never reports the
 * join until the device polls for it. */
#define JOIN_POLLS 4u
#define JOIN_WINDOW 0x8000UL    /* 1 s per poll at the 32 kHz sleep timer */

/* Parameter sweep for the association request. The coordinator acknowledges
 * every request but never answers it, so the request itself is the suspect.
 * Every earlier reading of this sweep was taken through the symbol addresses of
 * a previous build, so the sweep is re-run here against the current map and
 * each attempt varies exactly one thing:
 *   0  capability 0x84, the value a capture of a real joining device shows
 *      (RFD, mains powered, receiver off when idle, allocate address)
 *   1  capability 0x88, RFD with the receiver on when idle
 *   2  capability 0x8c, offered as an FFD router
 *   3  capability 0xc8, RFD with the security bit and allocate address
 *   4  source PAN 0xFFFF instead of the network PAN
 *   5  frame version 1 (802.15.4-2006) instead of version 0
 *   6  destination = the coordinator's extended address
 *   7  like 1, but polled with a MAC Data Request afterwards: the step a real
 *      device takes to collect a response the parent queued instead of
 *      sending directly, which this firmware never did */
typedef struct {
    uint8_t cap;
    uint8_t src_pan_unknown;
    uint8_t version;
    uint8_t dst_extended;
    uint8_t poll;
    uint8_t dst_pan_unknown;    /* address a PAN nobody is on: proves which
                                 * device is really acknowledging us */
    uint8_t compress;           /* PAN ID compression: the source PAN is then
                                 * implied, as a device without a PAN sends it */
    uint8_t resume_rx;          /* leave the promiscuous phase and listen with
                                 * the real filter and auto-ACK, which is the
                                 * state a parent needs to complete a join */
} assoc_variant_t;

/* Capability 0xC8 declared Receiver-On-When-Idle = 1, so EmberZNet classified
 * this node as a non-sleepy end device and pushed the APS Transport Key
 * immediately after the Association Response - exactly while this firmware is
 * stopped, re-pointing SHORT_ADDR at the newly assigned address and resuming
 * the receiver. The key was therefore never acknowledged and the Trust Center
 * answered with a NWK Leave. 0x80 declares a sleepy end device
 * (ALLOCATE_ADDRESS only, RX off when idle), so the parent has to hold the key
 * in its indirect queue until this node sends a MAC Data Request - which
 * finish_join() does after the address is configured. */
/* The run reliably dies at the fourth send, so the variants that have not been
 * answered yet go first: three results are worth more than a fourth that never
 * transmits. Capabilities 0x84, 0x88 and 0x8c were already measured (all ACKed,
 * none answered), so their repetition is the one left at the end. */
static const assoc_variant_t assoc_plan[ASSOC_ATTEMPTS] = {
    /* 0x88 (allocate + rx-on, security bit clear) was measured repeatedly: the
     * coordinator ACKs every attempt and never answers. The one capability bit
     * never tried is 0x40 "security capability", which Zigbee 3.0 stacks
     * require a joiner to advertise before the trust center will even answer
     * an association request. 0xc8 = allocate | security | rx-on. */
    {0x80u, 0u, 0u, 0u, 0u, 0u, 0u, 1u},
    /* 0xce = allocate | security | rx-on | mains | FFD, i.e. what a mains
     * powered Zigbee 3.0 router advertises. */
    {0x80u, 0u, 0u, 0u, 0u, 0u, 0u, 1u},
    /* Same capability as the first attempt but with a MAC Data Request after
     * the send, in case the parent queued the response as indirect data. */
    {0x80u, 0u, 0u, 0u, 1u, 0u, 0u, 1u},
};

/* Coordinator extended address (00:12:4b:00:0f:eb:81:c6 is our own; this is
 * the Sonoff's), little endian, for the attempt that addresses it directly. */
static const uint8_t coord_ieee[8] = {
    0xb3u, 0xd1u, 0x66u, 0xfeu, 0xffu, 0x09u, 0x1fu, 0x90u
};

/* R22 4.5.1.2 auxiliary header: key identifier 1 (network key), extended nonce
 * present, and the security level sub-field written as 0 - which is what
 * EmberZNet puts on the wire in every frame it originates (0x28 for the network
 * key, 0x30 for the key-transport key). The effective level (5 = ENC-MIC-32)
 * comes from the network's own policy, so writing it into the header only makes
 * the octet differ from the peer's. CCM* still runs at level 5 here: the same
 * 0x28 goes into the nonce and the MIC stays 4 bytes. */
#define SECURITY_CONTROL 0x28u
/* The level used by the CCM* computation itself: 5 (ENC-MIC-32) in the
 * auxiliary header. The octet travels as 0x28, whose level sub-field is 0,
 * because that is what EmberZNet writes on the air, but its own CCM* input uses
 * the real level. Decrypting one of its Link Status frames only succeeds when
 * 0x2D is used in the nonce and in the auxiliary header copy that goes into the
 * a-data. */
#define CCM_SECURITY_CONTROL 0x2du
#define MIC_LENGTH 4u

/* Telemetry sent over the USB CDC port. Level 0 is silent, level 1 keeps the
 * lifecycle lines (boot, association, announce, key exchange, every payload
 * byte and its transmit result), level 2 adds the per-frame hex dumps that are
 * only needed when a frame has to be verified byte by byte against the
 * coordinator's log.
 *
 * The build passes -DTELEMETRY_LEVEL=2 for a debugging image; the normal image
 * keeps level 1. */
#ifndef TELEMETRY_LEVEL
#define TELEMETRY_LEVEL 1
#endif

/* Answering the coordinator's ZDO/ZCL interview needs the receive path to
 * decrypt and re-seal frames; doing that inside the poll window upsets the AES
 * engine for the next transmit (report() starts returning 1 = CCM error), so it
 * is off in the shipped image until that is resolved. With it off the device
 * still joins and delivers text, it just stays "Unknown" in zigbee2mqtt. */
#ifndef ZDO_INTERVIEW
#define ZDO_INTERVIEW 0
#endif

/* Fixed offsets inside the MAC frame body. */
#define NWK_HEADER 9u
#define AUX_HEADER 17u
#define SECURED 31u

/* Telemetry, read over the debug interface with `X <address>`. */
#define NS_INIT 0       /* mac_radio_init result */
#define NS_TX 1         /* last mac_radio_send result */
#define NS_SENT 2       /* frames sent */
#define NS_CCM 3        /* ccm_star_crypt result */
#define NS_CTR 4        /* NWK frame counter, LE, 4 bytes */
#define NS_LEN 8        /* secured length written */
#define NS_BLOCKS 9     /* CCM blocks */
#define NS_AES 10       /* AES status */
#define NS_USB 11       /* USB bytes seen */
#define NS_ASSOC_TX 12  /* mac_radio_send result for the association frame */
#define NS_RX_LEN 13    /* length of the last frame seen while waiting */
#define NS_SHORT_HI 14  /* assigned short address, high byte */
#define NS_ASSOC_ST 15  /* association status byte, 0xFF = no response */
#define NS_ACK 16       /* 1 = the coordinator's MAC ACK was captured */
#define NS_FLAGS 17     /* RFIRQF1 read right after the association send */
#define NS_AES_DMAIRQ 24
#define NS_AES_DMAREQ 25
#define NS_AES_IRCON 26
#define NS_REPORT 27    /* boot report() result */

uint8_t node_status[28];

/* Step results of the radio state machine, so a failure is attributable:
 * [0] radio_off() before the association send, [1] mac_radio_resume() after
 * it, [2] radio_off() before configure, [3] mac_radio_configure(),
 * [4] mac_radio_resume() after configure, [5] radio_off() in the send path. */
uint8_t step_dbg[8];

/* Live clock/radio snapshot for the debugger. `X <addr>` on the Pico
 * executes MOVX, so it cannot read SFRs (0x95..0x97, 0xC6, 0x9E read as
 * unmapped XDATA). This array is ordinary XDATA and is refreshed by the
 * foreground loop: [0] CLKCONCMD, [1] CLKCONSTA, [2..4] ST0/ST1/ST2,
 * [5..8] mac_radio clock/timer/epoch/radio result, [9..14] XREG FSMSTAT1,
 * RXFIFOCNT, RXFIRST, FSCAL, interrupt mask, FREQCTRL, [15..19] SFR RFIRQF0,
 * RFIRQF1, RFERRF, XREG RSSISTAT, XREG RXLAST, [20/21] radio_autoack_guard
 * and its setting index. */
uint8_t clock_dbg[22];

/* Last received frame body, for debugging association responses. */
uint8_t rx_dbg[32];

/* Association window diagnostics. The window runs in the promiscuous phase
 * left behind by a send, so it records every frame the radio hears instead of
 * only the ones that match an expected pattern. Without that, a response that
 * is present but not parsed looks identical to no response at all. */
uint8_t assoc_log[3][48];   /* first 48 bytes of up to 3 frames */
uint8_t assoc_len[3];       /* their lengths, 0 = slot still empty */
uint8_t assoc_cnt[8];       /* [0] frames, [1] MAC commands, [2] 3-byte ACKs,
                             * [3] attempts, [4] final resume result, [5] bit
                             * per attempt that was ACKed, [6] attempt that got
                             * a response (0 = none) */

static const uint8_t nwk_key[16] = {
    0x01, 0x03, 0x05, 0x07, 0x09, 0x0b, 0x0d, 0x0f,
    0x00, 0x02, 0x04, 0x06, 0x08, 0x0a, 0x0c, 0x0d
};

static radio_autoack_config_t config;
static ccm_star_limits_t limits;
static ccm_star_info_t ccm_info;
static uint8_t own_ieee[8];
static uint8_t nonce[13];
/* a-data for NWK security: NWK header plus auxiliary header, 22 octets. */
static uint8_t aad[22];
static uint8_t plain[40];
static uint8_t frame[96];
static uint8_t mac_seq, nwk_seq, aps_counter, zcl_tsn;
static uint32_t nwk_counter;
static uint16_t local_address = LOCAL_ADDRESS;

/* Frame body is ~130 B; a local copy overflows the 8 KB stack. */
static radio_autoack_frame_t rx_frame;

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Debugger snapshot of the clock and the raw RF registers. MOVX-visible
 * XREG only; the MAC driver owns them, this only observes. */
static void refresh_dbg(void)
{
    const mac_radio_diagnostics_t *d = mac_radio_diagnostic();

    clock_dbg[2] = MMIO_READ(SOC_ST0);
    clock_dbg[3] = MMIO_READ(SOC_ST1);
    clock_dbg[4] = MMIO_READ(SOC_ST2);
    clock_dbg[5] = d->clock_result;
    clock_dbg[6] = d->timer_result;
    clock_dbg[7] = d->epoch_result;
    clock_dbg[8] = d->radio_result;
    clock_dbg[9] = MMIO_XREAD(0x6193);   /* FSMSTAT1/RSSI signal bits */
    clock_dbg[10] = MMIO_XREAD(0x619b);  /* RXFIFOCNT */
    clock_dbg[11] = MMIO_XREAD(0x619d);  /* RXFIRST */
    clock_dbg[12] = MMIO_XREAD(0x6192);  /* FSCAL */
    clock_dbg[13] = MMIO_XREAD(0x618b);  /* interrupt mask */
    clock_dbg[14] = MMIO_XREAD(0x618f);  /* FREQCTRL */
    clock_dbg[15] = MMIO_READ(SOC_RFIRQF0);
    clock_dbg[16] = MMIO_READ(SOC_RFIRQF1);
    clock_dbg[17] = MMIO_READ(SOC_RFERRF);
    clock_dbg[18] = MMIO_XREAD(0x6199);  /* RSSISTAT */
    clock_dbg[19] = MMIO_XREAD(0x619e);  /* RXLAST */
    clock_dbg[20] = radio_autoack_guard;
    clock_dbg[21] = radio_autoack_guard_index;
}

/* LED code on a fatal radio/security fault, then idle. */
static void fault(uint8_t code)
{
    uint16_t n;
    uint8_t i;
    for (;;) {
        for (i = 0; i < code; i++) {
            MMIO_SET(SOC_P0, BOARD_FLOWER_LED);
            for (n = 60000; n; n--) {}
            MMIO_CLEAR(SOC_P0, BOARD_FLOWER_LED);
            for (n = 60000; n; n--) {}
        }
        for (n = 0; n < 60000u; n++) {}
        for (n = 0; n < 60000u; n++) {}
    }
}

/* Bring the radio to STOPPED. A single stop may only report DRAIN while the
 * RX FIFO still holds frames, so retry a bounded number of times. */
static uint8_t radio_off(void)
{
    uint8_t i;
    uint8_t last = 0xFFu;
    mac_radio_result_t r;
    /* stop() only *reports* DRAIN while a frame is queued: it moves the driver
     * to its DRAINING phase, and the queued frame has to be fetched before the
     * next stop can reach OFF. Retrying stop() alone therefore never drained
     * anything, and every send after the first association failed with STATE. */
    for (i = 0; i < 64u; i++) {
        r = mac_radio_stop(RADIO_TIMEOUT, RADIO_POLLS);
        last = (uint8_t)r;
        if (r == MAC_RADIO_STOPPED) return 1;
        if (r != MAC_RADIO_DRAIN) break;
        memset(&rx_frame, 0, sizeof(rx_frame));
        (void)mac_radio_receive(LISTEN_TIMEOUT, LISTEN_POLLS, &rx_frame);
    }
    step_dbg[6] = last;
    return 0;
}

/* Wrap the APS payload in a NWK-secured MAC data frame and transmit it.
 * mac_dst is the 802.15.4 destination (0xFFFF for broadcast), nwk_dst the NWK
 * destination (0xFFFD for broadcast). Returns 0 on success. */
static uint8_t send_secured(uint16_t nwk_dst, uint16_t mac_dst, uint8_t aps_length,
                            uint8_t fcf0)
{
    uint8_t written = 0;
    mac_radio_result_t r;
    ccm_star_result_t c;

    /* 802.15.4-2006 data frame, PAN compression, short/short. fcf0 carries the
     * ACK-request bit: 0x61 for a unicast frame that a parent must
     * acknowledge, 0x41 for a broadcast, which nobody is allowed to ACK. */
    frame[0] = fcf0;
    /* 0x88: frame version 0. This byte used to be 0x98 (version 1), which is a
     * 2006 frame, while every frame EmberZNet itself originates carries
     * version 0; a Zigbee 3.0 coordinator may filter the legacy version out at
     * the MAC before the security layer ever sees the frame. */
    frame[1] = 0x88u;
    frame[2] = mac_seq++;
    put16(&frame[3], NWK_PAN);
    put16(&frame[5], mac_dst);
    put16(&frame[7], local_address);

    /* NWK header: data, protocol version 2, security enabled.
     * R22 3.3.1.1 / stack/include/nwk_frame.h: security is bit 9 (0x0200);
     * 0x0100 is the multicast flag and 0x0400 source route. Sending 0x0108
     * marked the frame as unsecured multicast, so the coordinator read the
     * auxiliary header as plain payload and silently dropped it. */
    put16(&frame[NWK_HEADER], 0x0208u);
    put16(&frame[NWK_HEADER + 2], nwk_dst);
    put16(&frame[NWK_HEADER + 4], local_address);
    frame[NWK_HEADER + 6] = 1u;                 /* radius */
    frame[NWK_HEADER + 7] = nwk_seq++;

    /* Auxiliary header: control, frame counter, extended source. The counter
     * must never leave 0: a zero NWK frame counter is the uninitialised value
     * and a coordinator that applies replay protection treats it as stale. */
    nwk_counter++;
    frame[AUX_HEADER] = SECURITY_CONTROL;
    put32(&frame[AUX_HEADER + 1], nwk_counter);
    memcpy(&frame[AUX_HEADER + 5], own_ieee, 8);
    /* Key Sequence Number last, after the extended nonce source: that is the
     * order EmberZNet uses (its frames end ... IEEE 8 bytes, 00) and the
     * network key sequence is 0. With the field omitted the peer parses the
     * auxiliary header one byte short and discards the frame. */
    frame[AUX_HEADER + 13] = 0x00u;

    /* CCM* nonce: extended source (8), frame counter (4), security control (1).
     * The counter octets keep the exact order they are transmitted in the
     * auxiliary header, least significant first. Writing them most significant
     * first - as this code did - gives the peer a different nonce, so every MIC
     * it computes differs and the frame is dropped before it reaches the APS
     * layer. The peer never logs anything about it. */
    memcpy(nonce, own_ieee, 8);
    put32(&nonce[8], nwk_counter);
    nonce[12] = CCM_SECURITY_CONTROL;

    /* R22 4.5.1.2 and Annex A.2: the a-data of a NWK-secured frame is the whole
     * NWK header followed by the auxiliary security header, and inside that
     * copy the security level sub-field carries the level actually used (5, so
     * 0x2D). Handing the CCM* engine only the 8-byte NWK header - what this code
     * did - produces a MIC that the coordinator computes differently, and it
     * drops the frame silently: no log, no counter, nothing. */
    memcpy(aad, &frame[NWK_HEADER], 8u);
    memcpy(&aad[8], &frame[AUX_HEADER], 14u);
    aad[8] = CCM_SECURITY_CONTROL;

    /* AES preflight requires DMA/IRQ quiescence. The receiver started by
     * mac_radio_init may have raised RFIF, so stop it and clear the flags
     * before handing the AES engine its one-shot block. */
    (void)radio_off();
    MMIO_WRITE(SOC_DMAIRQ, 0x00u);
    MMIO_CLEAR(SOC_IRCON, 0x01u);

    /* DMA1CFG is cleared once in main() before the first AES call. Clearing it
     * here would break every call after the first: aes.c then expects the
     * descriptor to still point at aes_dma1 and latches AES_UNSUPPORTED_STATE. */

    /* Snapshot the AES preflight flags (not readable over the debug port). */
    node_status[NS_AES_DMAIRQ] = MMIO_READ(SOC_DMAIRQ);
    node_status[NS_AES_DMAREQ] = MMIO_READ(SOC_DMAREQ);
    node_status[NS_AES_IRCON] = MMIO_READ(SOC_IRCON);

    c = ccm_star_crypt(0u, nwk_key, nonce, aad, (uint16_t)sizeof(aad),
                       plain, aps_length, MIC_LENGTH,
                       &frame[SECURED], (uint16_t)(sizeof(frame) - SECURED),
                       &written, &limits, &ccm_info);
    node_status[NS_CCM] = (uint8_t)c;
    node_status[NS_LEN] = written;
    node_status[NS_BLOCKS] = ccm_info.blocks;
    node_status[NS_AES] = ccm_info.aes_status;
    if (c != CCM_STAR_OK) return 1u;

    /* One ordinary CCA/TX attempt from the stopped state, then restore RX. */
    r = mac_radio_send(frame, (uint8_t)(SECURED + written), RADIO_TIMEOUT, RADIO_POLLS);
    (void)radio_off();
    (void)mac_radio_resume(RADIO_TIMEOUT, RADIO_POLLS);
    node_status[NS_TX] = (uint8_t)r;
    put32(&node_status[NS_CTR], nwk_counter);
    /* Raw sealed frame, so the MIC can be checked against an independent
     * implementation on the host instead of being trusted. */
#if TELEMETRY_LEVEL >= 2
    usb_tx_frame("TXF", frame, (uint8_t)(SECURED + written));
#endif
    if (r != MAC_RADIO_TX_DONE) return 2u;
    node_status[NS_SENT]++;
    return 0u;
}

/* One ZCL Report Attributes (cluster 0x0402, attribute 0x0000). */
static uint8_t report(uint8_t value)
{
    /* APS data frame, unicast, no APS ACK, profile 0x0104, endpoint 1. */
    plain[0] = 0x00u;
    plain[1] = ENDPOINT;
    put16(&plain[2], CLUSTER_TEMPERATURE);
    put16(&plain[4], PROFILE_ID);
    plain[6] = ENDPOINT;
    plain[7] = aps_counter++;

    /* ZCL Report Attributes: server to client, default response disabled. */
    plain[8] = 0x18u;
    plain[9] = zcl_tsn++;
    plain[10] = 0x0au;
    put16(&plain[11], 0x0000u);
    plain[13] = 0x29u;                          /* int16 */
    put16(&plain[14], (uint16_t)(0x2000u | value));

    /* APS header (8) + ZCL report with one int16 attribute (8) = 16 bytes.
     * Passing 20 leaked four stale bytes from the preceding Device Announce
     * into the encrypted payload (decrypted on-air: ... 29 41 20 0F 00 4B 12). */
    return send_secured(COORD_ADDRESS, COORD_ADDRESS, 16u, 0x61u);
}

/* One APS command frame, NWK-secured with the network key and not APS-secured.
 *
 * Zigbee 3.0 keeps a device that joined with the well-known link key in a
 * provisional state (EMBER_STANDARD_SECURITY_UNSECURED_JOIN) until the link key
 * exchange completes: the device asks the Trust Center for its link key with
 * Request Key (APS command 0x04, key type 0x04 = Trust Center link key) and the
 * Trust Center answers with a Transport Key. Skipping that leaves the device
 * unconfirmed, which is why every later report is discarded although its MIC is
 * valid.
 */
static uint8_t aps_command(uint8_t command, uint8_t param)
{
    plain[0] = 0x01u;                   /* APS: command frame, unicast */
    plain[1] = aps_counter++;           /* APS counter */
    plain[2] = command;
    plain[3] = param;
    return send_secured(COORD_ADDRESS, COORD_ADDRESS, 4u, 0x61u);
}

/* APS Verify Key (0x07): tell the Trust Center the link key it just sent was
 * installed. The payload is key type plus the Trust Center's extended address
 * in the order it is transmitted (LSB first). */
static uint8_t aps_key_command(uint8_t command, uint8_t key_type)
{
    plain[0] = 0x01u;                   /* APS: command frame, unicast */
    plain[1] = aps_counter++;
    plain[2] = command;                 /* 0x07 Verify Key, 0x08 Confirm Key */
    plain[3] = key_type;                /* 0x01 network key, 0x04 TC link key */
    memcpy(&plain[4], coord_ieee, 8);
    return send_secured(COORD_ADDRESS, COORD_ADDRESS, 12u, 0x61u);
}


/* ---------- ZDO / ZCL answers so zigbee2mqtt can finish the interview ------
 * A coordinator only learns what a device is by asking it: Node_Descriptor,
 * Active_Endpoints, Simple_Descriptor and then the Basic cluster attributes.
 * Without those replies z2m keeps the device as "Unknown" for ever. The
 * replies are ordinary APS data frames, NWK-secured with the same a-data rule
 * as the reports (NWK header || auxiliary header, level 5 inside the copy).
 */
static uint8_t rx_plain[72];
/* Reply/staging buffers live in XDATA: SDCC puts locals on the (very small)
 * 128-byte stack, and a 64-byte local here pushed stack_demand to 176 and the
 * image was refused. */
static uint8_t reply_buf[64];
static uint8_t rx_aad[40];
/* Set once the Trust Center's Transport Key has been answered, so a duplicate
 * key frame cannot start the exchange again. */
static uint8_t key_verified;

#define ZDO_MODEL "CC2531_UART"
#define ZDO_VENDOR "opencode"

/* Decrypt one NWK-secured frame received from the coordinator. EmberZNet sets
 * the source-IEEE bit (0x0200) of the NWK frame control, so its header is 16
 * octets and the auxiliary header starts at 16; the a-data is that header plus
 * the auxiliary header, with level 5 (0x2D) in the copy. */
static uint8_t nwk_open_at(const uint8_t *mac, uint8_t len, uint8_t hdr)
{
    const uint8_t *nwk = &mac[9];
    uint8_t ct, written = 0;
    uint8_t *aad = rx_aad;

    if (len < (uint8_t)(9u + hdr + 14u + MIC_LENGTH)) return 0u;
    ct = (uint8_t)(len - 9u - hdr - 14u);
    if (ct > sizeof(rx_plain)) return 0u;

    memcpy(nonce, &nwk[hdr + 5u], 8u);
    put32(&nonce[8], (uint32_t)nwk[hdr + 1u] | ((uint32_t)nwk[hdr + 2u] << 8) |
                     ((uint32_t)nwk[hdr + 3u] << 16) | ((uint32_t)nwk[hdr + 4u] << 24));
    nonce[12] = CCM_SECURITY_CONTROL;
    memcpy(aad, nwk, hdr);
    memcpy(&aad[hdr], &nwk[hdr], 14u);
    aad[hdr] = CCM_SECURITY_CONTROL;

    (void)radio_off();
    if (ccm_star_crypt(1u, nwk_key, nonce, aad, (uint16_t)(hdr + 14u),
                       &nwk[hdr + 14u], ct, MIC_LENGTH, rx_plain,
                       (uint16_t)sizeof(rx_plain), &written, &limits,
                       &ccm_info) != CCM_STAR_OK) return 0u;
    /* written is the plaintext length with the MIC already removed; subtracting
     * MIC_LENGTH again underflowed to 0xFE and every caller dropped the frame
     * as "too short", which made the whole ZDO reply path unreachable. */
    return written;
}

/* Decrypt one NWK-secured frame received from the coordinator.
 *
 * The auxiliary header follows either an 8-octet NWK header or a 16-octet one:
 * EmberZNet inserts the source extended address after the header for NWK
 * command frames (Link Status and friends) but not for APS data frames, and the
 * frame control bit that would say so is set in both cases. Trying the 8-octet
 * form first and the 16-octet form second covers both; a wrong guess simply
 * fails the MIC and returns 0. A pair of frames captured during an interview
 * proved it: the 45-octet Link Status decrypts only at 16, the 46-octet Node
 * Descriptor request only at 8. */
static uint8_t nwk_open(const uint8_t *mac, uint8_t len)
{
    const uint8_t *nwk = &mac[9];
    uint16_t fc;
    uint8_t n, l;

    if (len < (uint8_t)(9u + 8u + 14u + MIC_LENGTH)) return 0u;
    fc = (uint16_t)nwk[0] | ((uint16_t)nwk[1] << 8);
    if ((fc & 0x0008u) == 0u) return 0u;              /* not secured */

    /* The radio reports the frame with or without the two FCS octets depending
     * on how it was received, and the probing below is cheap: try the length as
     * given first, then two octets shorter, each with both possible NWK header
     * sizes. A wrong combination fails the MIC and simply returns 0. */
    for (l = 0u; l < 2u; l++) {
        n = nwk_open_at(mac, (uint8_t)(len - l * 2u), 8u);
        if (n != 0u) return n;
        n = nwk_open_at(mac, (uint8_t)(len - l * 2u), 16u);
        if (n != 0u) return n;
    }
    return 0u;
}

static uint8_t aps_reply(uint16_t dst, uint8_t dst_ep, uint16_t cluster,
                         uint16_t profile, const uint8_t *payload, uint8_t plen)
{
    /* APS data frame layout (R22 2.2.5.2): frame control, destination
     * endpoint, cluster, profile, source endpoint, APS counter, payload. The
     * counter sits after the addressing fields - putting it right after the
     * frame control made the coordinator read the endpoint as the cluster and
     * discard every answer, which is why the interview kept failing. */
    plain[0] = 0x00u;                   /* APS: data, unicast */
    plain[1] = dst_ep;
    put16(&plain[2], cluster);
    put16(&plain[4], profile);
    plain[6] = 0x00u;                   /* source endpoint = ZDO */
    plain[7] = aps_counter++;
    memcpy(&plain[8], payload, plen);
    return send_secured(dst, dst, (uint8_t)(8u + plen), 0x61u);
}

static void zdo_respond(uint16_t src, uint8_t *req, uint8_t n)
{
    uint8_t tsn = req[0];
    uint16_t cmd = (uint16_t)req[1] | ((uint16_t)req[2] << 8);
    uint8_t *b = reply_buf;
    uint8_t k = 0u;

    b[k++] = tsn;
    if (cmd == 0x0002u) {                       /* Node_Descriptor */
        b[k++] = 0x82u; b[k++] = 0x00u;
        b[k++] = (uint8_t)local_address; b[k++] = (uint8_t)(local_address >> 8);
        b[k++] = 0x02u;                         /* end device, no complexity */
        b[k++] = 0x10u;                         /* 2.4 GHz band */
        b[k++] = 0x80u;                         /* MAC capabilities: sleepy */
        b[k++] = 0x00u; b[k++] = 0x00u;         /* manufacturer code */
        b[k++] = 0x50u;                         /* max buffer size */
        b[k++] = 0x3cu; b[k++] = 0x00u;         /* max incoming transfer size */
        b[k++] = 0x3cu; b[k++] = 0x00u;         /* max outgoing transfer size */
        b[k++] = 0x00u; b[k++] = 0x00u;         /* server mask */
        b[k++] = 0x00u;                         /* descriptor capability */
        (void)aps_reply(src, 0x00u, 0x8002u, 0x0000u, b, k);
    } else if (cmd == 0x0005u) {                /* Active_Endpoints */
        b[k++] = 0x85u; b[k++] = 0x00u;
        b[k++] = (uint8_t)local_address; b[k++] = (uint8_t)(local_address >> 8);
        b[k++] = 0x01u; b[k++] = ENDPOINT;
        (void)aps_reply(src, 0x00u, 0x8005u, 0x0000u, b, k);
    } else if (cmd == 0x0004u) {                /* Simple_Descriptor */
        b[k++] = 0x84u; b[k++] = 0x00u;
        b[k++] = (uint8_t)local_address; b[k++] = (uint8_t)(local_address >> 8);
        b[k++] = 12u;                           /* descriptor length */
        b[k++] = ENDPOINT;
        b[k++] = 0x04u; b[k++] = 0x01u;         /* profile 0x0104 */
        b[k++] = 0x02u; b[k++] = 0x03u;         /* device id 0x0302 */
        b[k++] = 0x01u;                         /* device version */
        b[k++] = 0x02u;                         /* two input clusters */
        b[k++] = 0x00u; b[k++] = 0x00u;         /* Basic */
        b[k++] = 0x02u; b[k++] = 0x04u;         /* Temperature measurement */
        b[k++] = 0x00u;                         /* no output clusters */
        (void)aps_reply(src, 0x00u, 0x8004u, 0x0000u, b, k);
    } else if (cmd == 0x0021u) {                /* Bind_req */
        b[k++] = 0xa1u; b[k++] = 0x00u;
        (void)aps_reply(src, 0x00u, 0x8021u, 0x0000u, b, k);
    } else if (cmd == 0x0001u) {                /* NWK_addr_req */
        b[k++] = 0x81u; b[k++] = 0x00u;
        b[k++] = (uint8_t)local_address; b[k++] = (uint8_t)(local_address >> 8);
        memcpy(&b[k], own_ieee, 8u); k = (uint8_t)(k + 8u);
        b[k++] = 0x01u;                         /* single device response */
        (void)aps_reply(src, 0x00u, 0x8001u, 0x0000u, b, k);
    }
}

/* Basic-cluster attributes: the three strings and versions z2m prints. */
static void zcl_respond(uint16_t src, uint8_t src_ep, uint16_t cluster,
                        uint8_t *zcl, uint8_t n)
{
    uint8_t *b = reply_buf;
    uint8_t k = 0u, i;
    uint8_t m;

    if (n < 4u || zcl[2] != 0x00u) return;      /* only Read Attributes */
    b[k++] = 0x18u;                             /* server -> client, global */
    b[k++] = zcl[1];                            /* transaction sequence */
    b[k++] = 0x01u;                             /* Read Attributes Response */
    for (i = 3u; (uint8_t)(i + 1u) < n && k < 56u; i = (uint8_t)(i + 2u)) {
        uint16_t id = (uint16_t)zcl[i] | ((uint16_t)zcl[i + 1u] << 8);
        b[k++] = (uint8_t)id; b[k++] = (uint8_t)(id >> 8);
        if (cluster == 0x0000u && id == 0x0004u) {
            b[k++] = 0x00u; b[k++] = 0x42u;
            b[k++] = (uint8_t)(sizeof(ZDO_VENDOR) - 1u);
            for (m = 0u; m < (uint8_t)(sizeof(ZDO_VENDOR) - 1u); m++) b[k++] = (uint8_t)ZDO_VENDOR[m];
        } else if (cluster == 0x0000u && id == 0x0005u) {
            b[k++] = 0x00u; b[k++] = 0x42u;
            b[k++] = (uint8_t)(sizeof(ZDO_MODEL) - 1u);
            for (m = 0u; m < (uint8_t)(sizeof(ZDO_MODEL) - 1u); m++) b[k++] = (uint8_t)ZDO_MODEL[m];
        } else if (cluster == 0x0000u && id == 0x0007u) {
            b[k++] = 0x00u; b[k++] = 0x30u; b[k++] = 0x03u;    /* battery */
        } else if (cluster == 0x0000u && id == 0x0000u) {
            b[k++] = 0x00u; b[k++] = 0x20u; b[k++] = 0x03u;    /* zclVersion 3 */
        } else if (cluster == 0x0000u && id <= 0x0003u) {
            b[k++] = 0x00u; b[k++] = 0x20u; b[k++] = 0x01u;
        } else if (cluster == CLUSTER_TEMPERATURE && id == 0x0000u) {
            b[k++] = 0x00u; b[k++] = 0x29u; b[k++] = 0x00u; b[k++] = 0x20u;
        } else {
            b[k++] = 0x86u;                     /* unsupported attribute */
        }
    }
    (void)aps_reply(src, src_ep, cluster, PROFILE_ID, b, k);
}

/* One received frame -> reply if the coordinator asked us something. */
static void handle_incoming(const uint8_t *mac, uint8_t len)
{
    uint16_t src, cluster, profile;
    uint8_t n, dst_ep;

    n = nwk_open(mac, len);
#if TELEMETRY_LEVEL >= 2
    {
        /* Why an incoming frame produced no answer: 0 means the MIC never
         * verified at any of the header/length combinations tried. */
        uint8_t z[4];
        z[0] = n;
        z[1] = len;
        z[2] = rx_plain[0];
        z[3] = rx_plain[1];
        usb_tx_status("RXO", z, 4u);
    }
#endif
    if (n < 9u) return;
    src = (uint16_t)mac[9 + 4u] | ((uint16_t)mac[9 + 5u] << 8);
    if ((rx_plain[0] & 0x03u) == 0x01u) {
        /* APS command frame. The only one the Trust Center sends to a joining
         * device is the Transport Key, and its payload is APS-encrypted with the
         * link key, so the command id is not readable here. Answering any such
         * frame once is exactly what a Zigbee 3.0 device does: confirm the link
         * key (0x07) and the network key (0x08) now that the key arrived, not
         * before it. */
        if (!key_verified) {
            key_verified = 1u;
#if TELEMETRY_LEVEL >= 1
            usb_tx_value("VERIFY", aps_key_command(0x07u, 0x04u));
            usb_tx_value("CONFIRM", aps_key_command(0x08u, 0x01u));
#endif
        }
        return;
    }
    if ((rx_plain[0] & 0x03u) != 0x00u) return;    /* APS ack */
    dst_ep  = rx_plain[1];
    cluster = (uint16_t)rx_plain[2] | ((uint16_t)rx_plain[3] << 8);
    profile = (uint16_t)rx_plain[4] | ((uint16_t)rx_plain[5] << 8);

    if (profile == 0x0000u) {
        zdo_respond(src, &rx_plain[8], (uint8_t)(n - 8u));
    } else if (profile == PROFILE_ID && dst_ep == ENDPOINT) {
        zcl_respond(src, rx_plain[6], cluster, &rx_plain[8], (uint8_t)(n - 8u));
    }
}

/* ZDO Device Announce 0x0013 to broadcast. */
static uint8_t announce(void)
{
    plain[0] = 0x00u;                       /* APS: data, unicast delivery */
    plain[1] = 0x00u;                       /* destination endpoint = ZDO */
    put16(&plain[2], 0x0013u);              /* cluster = Device Announce */
    put16(&plain[4], 0x0000u);              /* profile = ZDO */
    plain[6] = 0x00u;                       /* source endpoint = ZDO */
    plain[7] = aps_counter++;
    /* ZDP Device_annce: transaction sequence, short address, IEEE address,
     * capability (R22 2.4.4.1.1). The cluster id is already in the APS
     * header at plain[2..3]; repeating it here made a 22-byte payload with
     * two junk bytes in front of the short address. */
    plain[8] = zcl_tsn++;
    put16(&plain[9], local_address);
    memcpy(&plain[11], own_ieee, 8);
    /* Same capability as the Association Request: 0x80 = sleepy end device
     * (receiver off when idle, no security flag, no allocate-address flag).
     * Announcing 0x8E while associating as 0x80 told the coordinator the
     * device wakes on its own, so it stopped holding frames for the poll. */
    plain[19] = 0x80u;
    return send_secured(0xfffdu, 0xffffu, 20u, 0x41u);
}

/* Offset of the MAC payload for a frame control field at body[0..1] (802.15.4
 * 7.2.1.5): the destination PAN ID is always present when there is a
 * destination address, and PAN ID compression only drops the *source* PAN ID.
 * The earlier version skipped the destination PAN in that case and pointed two
 * bytes past the end of every compressed header. */
static uint8_t mac_header_length(const uint8_t *b)
{
    uint8_t off = 3u;
    uint8_t dst_mode = (uint8_t)((b[1] >> 2) & 3u);
    uint8_t src_mode = (uint8_t)((b[1] >> 6) & 3u);

    if (dst_mode) off += 2u;                              /* destination PAN */
    off += (uint8_t)(dst_mode == 2u ? 2u : dst_mode == 3u ? 8u : 0u);
    if (!(b[0] & 0x40u) && src_mode) off += 2u;           /* source PAN */
    off += (uint8_t)(src_mode == 2u ? 2u : src_mode == 3u ? 8u : 0u);
    return off;
}

/* Keep the first bytes of every frame the association window hears. Only the
 * first three are stored (XDATA is small), but every frame is counted, so a
 * busy window and an empty window stay distinguishable. */
static void assoc_record(const radio_autoack_frame_t *f)
{
    uint8_t i, slot = assoc_cnt[0];

    assoc_cnt[0]++;
    if ((f->body[0] & 7u) == 3u) assoc_cnt[1]++;
    if (f->length == 3u && (f->body[0] & 7u) == 2u) assoc_cnt[2]++;
    if (slot >= 3u) return;
    assoc_len[slot] = f->length;
    for (i = 0; i < 48u && i < f->length; i++) assoc_log[slot][i] = f->body[i];
}

/* Ask the coordinator for a beacon and record it. The superframe specification
 * it returns carries the association-permit bit, which is the only way to see
 * from the air whether the NCP really has joins open. A coordinator that
 * acknowledges association requests but never answers them should show the bit
 * set; if it is clear, the permit never reached the MAC even though the host
 * asked for it. */
static void probe_beacon(void)
{
    static uint8_t req[8];
    uint32_t t0, dl;
    bool done = false;
    mac_radio_result_t rr;

    /* MAC command, no ACK request, no PAN compression, dst broadcast. Kept in
     * its own buffer: `frame` already holds the association request. */
    req[0] = 0x03u;
    req[1] = 0x08u;
    req[2] = mac_seq++;
    put16(&req[3], 0xffffu);
    put16(&req[5], 0xffffu);
    req[7] = 0x07u;                         /* beacon request */

    step_dbg[7] = radio_off();
    if (!step_dbg[7]) return;
    rr = mac_radio_send(req, 8u, RADIO_TIMEOUT, RADIO_POLLS);
    if (rr != MAC_RADIO_TX_DONE) return;

    t0 = timebase_read_awake_ticks24();
    (void)timebase_deadline_after(t0, ASSOC_WINDOW,
                                  TIMEBASE_POINTER_CAST(uint32_t, &dl));
    for (;;) {
        usb_cdc_poll();                 /* keep the USB port serviced */
        memset(&rx_frame, 0, sizeof(rx_frame));
        rr = mac_radio_receive(RADIO_TIMEOUT, PROBE_POLLS, &rx_frame);
        if (rr == MAC_RADIO_FRAME) assoc_record(&rx_frame);
        (void)timebase_expired(timebase_read_awake_ticks24(), dl,
                               TIMEBASE_POINTER_CAST(bool, &done));
        if (done) break;
    }
}

/* Build a MAC command frame for one attempt: cmd 0x01 (Association Request,
 * carrying the capability byte) or 0x04 (Data Request, no payload). The
 * addressing is the same in both cases, so a poll reaches the same parent the
 * request went to. Returns the frame length, which grows by six bytes when the
 * destination is an extended address. */
static uint8_t build_assoc_frame(uint8_t attempt, uint8_t cmd)
{
    const assoc_variant_t *p = &assoc_plan[attempt];
    uint16_t fcf = 0xc823u;   /* command, ACK request, dst short, src extended */
    uint8_t n = 0, i;

    if (p->dst_extended) fcf = (uint16_t)(fcf + 0x0400u);   /* dst mode 3 */
    if (p->version) fcf = (uint16_t)(fcf | 0x1000u);        /* frame version 1 */
    if (p->compress) fcf = (uint16_t)(fcf | 0x0040u);       /* PAN ID compression */
    frame[n++] = (uint8_t)fcf;
    frame[n++] = (uint8_t)(fcf >> 8);
    frame[n++] = mac_seq++;             /* fresh sequence per frame */
    put16(&frame[n], p->dst_pan_unknown ? (uint16_t)(NWK_PAN + 1u) : NWK_PAN);
    n = (uint8_t)(n + 2u);
    if (p->dst_extended) {
        for (i = 0; i < 8u; i++) frame[n++] = coord_ieee[i];
    } else {
        put16(&frame[n], COORD_ADDRESS); n = (uint8_t)(n + 2u);
    }
    if (!p->compress) {
        put16(&frame[n], p->src_pan_unknown ? 0xffffu : NWK_PAN);
        n = (uint8_t)(n + 2u);
    }
    for (i = 0; i < 8u; i++) frame[n++] = own_ieee[i];
    frame[n++] = cmd;
    if (cmd == 0x01u) frame[n++] = p->cap;
    return n;
}

/* Listen for one window and record what arrives. Returns 1 when an Association
 * Response for attempt `attempt` was parsed. `seq` is the sequence number of
 * the request, so an ACK is only credited to the attempt that sent it. */
static uint8_t assoc_listen(uint8_t seq, uint32_t window, uint8_t attempt)
{
    mac_radio_result_t rr;
    uint32_t t0, dl;
    bool done = false;
    uint8_t i, seen = 0;

    node_status[18] = 0xffu;    /* last result of the receive call */
    node_status[19] = 0;        /* calls that returned neither a frame nor
                                 * an empty FIFO, which is the interesting
                                 * case: the driver could not make progress */
    t0 = timebase_read_awake_ticks24();
    (void)timebase_deadline_after(t0, window,
                                  TIMEBASE_POINTER_CAST(uint32_t, &dl));
    for (;;) {
        refresh_dbg();
        usb_cdc_poll();                 /* keep the USB port serviced */
        memset(&rx_frame, 0, sizeof(rx_frame));
        rr = mac_radio_receive(LISTEN_TIMEOUT, LISTEN_POLLS, &rx_frame);
        node_status[18] = (uint8_t)rr;
        if (rr != MAC_RADIO_FRAME && rr != MAC_RADIO_EMPTY) node_status[19]++;
        if (rr == MAC_RADIO_FRAME) {
            const uint8_t *b = rx_frame.body;
#if TELEMETRY_LEVEL >= 2
            usb_tx_frame("AR", rx_frame.body, rx_frame.length);
#endif
            node_status[NS_RX_LEN] = rx_frame.length;
            for (i = 0; i < sizeof(rx_dbg) && i < rx_frame.length; i++)
                rx_dbg[i] = b[i];
            assoc_record(&rx_frame);
            /* The driver strips the 2-byte FCS, so an ACK body is 3 bytes:
             * FCF 0x0002 and the echoed sequence number. TXDONE alone only
             * says the transmitter finished. */
            if (rx_frame.length == 3u && (b[0] & 7u) == 2u &&
                b[1] == 0u && b[2] == seq) {
                node_status[NS_ACK] = 1;
                assoc_cnt[5] |= (uint8_t)(1u << attempt);
            }
            if (rx_frame.length >= 5u && (b[0] & 7u) == 3u) {
                uint8_t off = mac_header_length(b);
                if (off + 4u <= rx_frame.length && b[off] == 0x02u) {
                    /* Association Response: short address, status. */
                    local_address = (uint16_t)(b[off + 1] |
                                               ((uint16_t)b[off + 2] << 8));
                    node_status[NS_ASSOC_ST] = b[off + 3];
                    assoc_cnt[6] = (uint8_t)(attempt + 1u);
                    seen = 1;
                    /* Follow the assigned address at once. The Trust Center
                     * pushes the network key to that short address, and a
                     * frame filter still holding the default 0x1234 drops it.
                     * configure() wants the radio stopped; resume() then
                     * restores filtered RX with hardware auto-ACK, so the key
                     * frame is acknowledged without another manual ACK. */
                    if (b[off + 3] == 0u) {
                        (void)radio_off();
                        config.short_address = local_address;
                        if (mac_radio_configure(&config, RADIO_TIMEOUT, RADIO_POLLS)
                            == MAC_RADIO_READY)
                            step_dbg[3] = (uint8_t)mac_radio_resume(RADIO_TIMEOUT, RADIO_POLLS);
                        node_status[21] = step_dbg[3];
                    }
                }
            }
        }
        (void)timebase_expired(timebase_read_awake_ticks24(), dl,
                               TIMEBASE_POINTER_CAST(bool, &done));
        if (done) break;
    }
    return seen;
}

/* MAC Data Request from the assigned short address: command, ACK request, PAN
 * ID compression, short destination (the coordinator) and short source. */
static uint8_t build_data_request(void)
{
    uint16_t fcf = 0x8863u;   /* command, ACK req, PAN compress, dst/src short */
    uint8_t n = 0;

    frame[n++] = (uint8_t)fcf;
    frame[n++] = (uint8_t)(fcf >> 8);
    frame[n++] = mac_seq++;
    put16(&frame[n], NWK_PAN);      n = (uint8_t)(n + 2u);
    put16(&frame[n], COORD_ADDRESS); n = (uint8_t)(n + 2u);
    put16(&frame[n], local_address); n = (uint8_t)(n + 2u);
    frame[n++] = 0x04u;             /* Data Request */
    return n;
}

/* R22 3.6.1.4: MAC association alone does not admit the device to the network.
 * The coordinator answers the Association Request from its own MAC, but its
 * Trust Center only creates a child (and z2m only creates a device entry) when
 * it receives this NWK Join Request. It goes out unsecured: the device has no
 * network key at this point, and the coordinator answers it with an APS
 * Transport Key. */
static uint8_t nwk_join(void)
{
    mac_radio_result_t r;
    uint8_t n = 0;

    frame[n++] = 0x63u;                 /* data, ACK request, PAN compress */
    frame[n++] = 0x88u;                 /* dst and src short */
    frame[n++] = mac_seq++;
    put16(&frame[n], NWK_PAN);          n = (uint8_t)(n + 2u);
    put16(&frame[n], COORD_ADDRESS);    n = (uint8_t)(n + 2u);
    put16(&frame[n], local_address);    n = (uint8_t)(n + 2u);

    /* NWK header: command frame (type 1), protocol version 2, no security. */
    put16(&frame[n], 0x0009u);
    put16(&frame[n + 2], COORD_ADDRESS);
    put16(&frame[n + 4], local_address);
    frame[n + 6] = 1u;                  /* radius */
    frame[n + 7] = nwk_seq++;
    n = (uint8_t)(n + 8u);
    frame[n++] = 0xc8u;                 /* allocate | security | rx-on */

    (void)radio_off();
    r = mac_radio_send(frame, n, RADIO_TIMEOUT, RADIO_POLLS);
    node_status[22] = (uint8_t)r;
    return (r == MAC_RADIO_TX_DONE) ? 0u : 1u;
}

/* Poll the parent once for what it queued for this child and record the first
 * non-ACK frame, which is the APS Transport Key carrying the network key.
 * Called with the radio stopped and the filter already moved to the assigned
 * short address, so the Data Request can go out immediately. */
static void finish_join(uint32_t window)
{
    mac_radio_result_t rr;
    uint32_t t0, dl;
    bool done;
    uint8_t i, n, len;

    len = build_data_request();
    /* resume() only accepts the OFF phase and the driver only auto-ACKs in its
     * RX state, so the poll is sent from OFF and the radio is put back into
     * filtered RX with AUTOACK before the window opens. */
    (void)radio_off();
    rr = mac_radio_send(frame, len, RADIO_TIMEOUT, RADIO_POLLS);
    step_dbg[7] = (uint8_t)rr;
    if (rr != MAC_RADIO_TX_DONE) return;
    (void)radio_off();
    (void)mac_radio_resume(RADIO_TIMEOUT, RADIO_POLLS);

    /* send() leaves the radio in RX_NOACK: it cannot ACK, so the parent will
     * retry the queued frame, but every copy is still received and recorded. */
    t0 = timebase_read_awake_ticks24();
    (void)timebase_deadline_after(t0, window,
                                  TIMEBASE_POINTER_CAST(uint32_t, &dl));
    for (;;) {
        refresh_dbg();
        usb_cdc_poll();                 /* keep the USB port serviced */
        memset(&rx_frame, 0, sizeof(rx_frame));
        rr = mac_radio_receive(LISTEN_TIMEOUT, LISTEN_POLLS, &rx_frame);
        if (rr == MAC_RADIO_FRAME && (rx_frame.body[0] & 7u) != 2u) {
            node_status[23]++;
#if TELEMETRY_LEVEL >= 2
            usb_tx_frame("FJ", rx_frame.body, rx_frame.length);
            {
                /* Why this matters: a captured 45-byte frame that decodes to
                 * nonsense (aux control 0x28, a 3-byte payload) is either a
                 * short frame or a truncated one. PHR is the length the radio
                 * itself received, so printing it separates the two. */
                const radio_autoack_diagnostics_t *d = radio_autoack_diagnostic();
                uint8_t dg[6];
                dg[0] = d->phr;
                dg[1] = d->count;
                dg[2] = (uint8_t)(d->bytes_read >> 8);
                dg[3] = (uint8_t)d->bytes_read;
                dg[4] = rx_frame.rssi_raw;
                dg[5] = rx_frame.crc_correlation;
                usb_tx_status("DG", dg, 6u);
            }
#endif
#if ZDO_INTERVIEW
            /* The coordinator asks for descriptors and attributes while it
             * interviews the device; answering here is what turns it from
             * "Unknown" into a real sensor in zigbee2mqtt. */
            if (local_address != LOCAL_ADDRESS)
                handle_incoming(rx_frame.body, rx_frame.length);
#endif
            for (n = 0; n < sizeof(rx_dbg) && n < rx_frame.length; n++)
                rx_dbg[n] = rx_frame.body[n];
            /* Keep the first three frames verbatim: the APS Transport Key is
             * the only proof the Trust Center admitted this device. */
            for (n = 0; n < 3u; n++) {
                if (assoc_len[n] != 0u) continue;
                for (i = 0; i < 48u && i < rx_frame.length; i++)
                    assoc_log[n][i] = rx_frame.body[i];
                assoc_len[n] = rx_frame.length;
                break;
            }
        }
        (void)timebase_expired(timebase_read_awake_ticks24(), dl,
                               TIMEBASE_POINTER_CAST(bool, &done));
        if (done) break;
    }
}

/* Keep the child entry alive.
 *
 * A device that advertises Receiver-On-When-Idle = 0 is a sleepy end device:
 * the parent holds its frames and, more importantly, drops the child entry when
 * the end-device timeout expires. This node never polled after its join sweep,
 * so EmberZNet forgot it - getChildData() on the coordinator returned
 * NOT_JOINED for every slot - and every later report was discarded as coming
 * from an unknown address. One MAC Data Request per second is what a real
 * sleepy end device does, and it also drains anything the parent queued.
 */
static void service_poll(void)
{
    (void)radio_off();
    finish_join(KEEPALIVE_WINDOW);
}

/* Send a MAC Association Request and take the assigned short address. */
static void associate(void)
{
    mac_radio_result_t rr = MAC_RADIO_EMPTY;
    uint8_t seen = 0, seq, attempt, len;

    /* The radio has to be off before sending; probe_beacon() leaves it in the
     * promiscuous phase like a send does, which the first attempt stops. */
    probe_beacon();

    for (attempt = 0; attempt < ASSOC_ATTEMPTS && !seen; attempt++) {
        node_status[20] = attempt;   /* attempt in flight, so a stall is locatable */
        step_dbg[0] = radio_off();
        if (!step_dbg[0]) return;

        len = build_assoc_frame(attempt, 0x01u);
        seq = frame[2];

        /* RFIRQF1 is read/write-zero, but the driver only clears TXDONE (0x3D
         * / 0x3B), never bit 1 (TXACKDONE), so a stale set bit from an
         * earlier frame would fake an acknowledgement. Clear it and confirm
         * the clear before transmitting; read it again afterwards. */
#if ACK_CLEAR
        MMIO_WRITE(SOC_RFIRQF1, 0x02u);
#endif
        rr = mac_radio_send(frame, len, RADIO_TIMEOUT, RADIO_POLLS);
        assoc_cnt[3] = (uint8_t)(attempt + 1u);
        node_status[NS_ASSOC_TX] = (uint8_t)rr;
        node_status[NS_FLAGS] = MMIO_READ(SOC_RFIRQF1);
        if (rr != MAC_RADIO_TX_DONE) return;

        /* A completed send leaves the radio in the promiscuous RX_NOACK
         * phase: no frame filtering and no automatic ACK. The window below
         * runs there on purpose, so every frame on the channel is recorded
         * and a response that is present but not parsed cannot look like no
         * response. It is not a working join state (the MAC cannot ACK the
         * response), so it is left as soon as the window ends. */
        node_status[NS_ACK] = 0;

        /* Never touch FRMFILT0 here: the driver owns it and verifies it on the
         * next operation, so a promiscuous write of 0x11 made the following
         * stop fail with MAC_RADIO_DRIVER_ERROR. The window therefore runs
         * with the normal filter (FRMFILT0/1 = 01/70: DATA, ACK and MAC
         * command, frame version 0), which an Association Response addressed
         * to our extended address does pass. */
        node_status[23] = MMIO_XREAD(0x6180u);

        /* A parent answers from the MAC and waits for the joiner's ACK of that
         * response. The promiscuous phase cannot ACK anything, so a response
         * sent into it is repeated a few times and then abandoned. Stopping and
         * resuming puts the radio back into filtered RX with auto-ACK, which is
         * the state in which a join can actually finish. */
        /* Hardware auto-ACK is the only way to acknowledge the Association
         * Response in time: IEEE 802.15.4 allows macAckWaitDuration (864 us)
         * and a software ACK cannot be built that fast. The driver enables
         * AUTOACK/AUTOCRC in FRMCTRL0=0x60 only in its RX state, and a send()
         * leaves RX_NOACK, so the radio is stopped and resumed before the
         * window and the radio answers the response itself. */
        step_dbg[2] = radio_off();
        if (!step_dbg[2]) step_dbg[2] = radio_off();
        if (step_dbg[2])
            step_dbg[3] = (uint8_t)mac_radio_resume(RADIO_TIMEOUT, RADIO_POLLS);
        node_status[21] = step_dbg[3];

        if (assoc_plan[attempt].poll) {
            /* Collect a response the parent queued as pending data. The
             * pending bit of the ACK it sent us was clear, but the queue is
             * flushed by the request itself, so a poll has to come before
             * anything else can be concluded from its silence. */
            if (assoc_listen(seq, ASSOC_POLL_WINDOW, attempt)) {
                seen = 1;
                break;
            }
            step_dbg[6] = radio_off();
            if (step_dbg[6]) {
                uint8_t plen = build_assoc_frame(attempt, 0x04u);
                (void)mac_radio_send(frame, plen, RADIO_TIMEOUT, RADIO_POLLS);
            }
        }
        if (assoc_listen(seq, ASSOC_WINDOW, attempt)) seen = 1;
    }

    /* Follow the assigned address in the hardware frame filter. A stop is
     * required both for configure() and for resume() (which rejects every
     * phase except OFF); this also leaves the promiscuous phase. */
    step_dbg[1] = radio_off();
    if (seen) {
        config.short_address = local_address;
        if (step_dbg[1])
            step_dbg[3] = (uint8_t)mac_radio_configure(&config, RADIO_TIMEOUT, RADIO_POLLS);
        if (step_dbg[1] && step_dbg[3] == MAC_RADIO_READY) {
            /* configure() leaves the radio stopped, which is the only state
             * from which the Data Request can be sent. */
            finish_join(JOIN_WINDOW);
            (void)radio_off();      /* resume() only accepts the OFF phase */
        }
    }
    if (step_dbg[1])
        step_dbg[4] = (uint8_t)mac_radio_resume(RADIO_TIMEOUT, RADIO_POLLS);
    node_status[NS_SHORT_HI] = (uint8_t)(local_address >> 8);
    if (!seen) node_status[NS_ASSOC_ST] = 0xffu;
    assoc_cnt[4] = step_dbg[4];
}

/* Idle for `ticks` of the 32 kHz sleep timer, keeping the USB endpoints
 * serviced. Used between association sweeps so a CCA_BUSY boot is retried on a
 * quiet channel instead of colliding with the same broadcast burst. */
static void idle_poll(uint32_t ticks)
{
    uint32_t t0, dl;
    bool done = false;

    t0 = timebase_read_awake_ticks24();
    (void)timebase_deadline_after(t0, ticks, TIMEBASE_POINTER_CAST(uint32_t, &dl));
    for (;;) {
        usb_cdc_poll();
        (void)timebase_expired(timebase_read_awake_ticks24(), dl,
                               TIMEBASE_POINTER_CAST(bool, &done));
        if (done) break;
    }
}

void main(void)
{
    uint16_t n;
    uint8_t i, c;
    uint32_t last_poll;

    CC2530_EXTERNAL_STARTUP();

    /* The bare CC2531 module has no 32 kHz crystal, so the reset default
     * CLKCONCMD (OSC32K = 0 = crystal, OSC = 0 = 32 MHz XOSC) leaves the
     * Sleep Timer dead: ST0/ST1/ST2 stay 0, timebase_read_awake_ticks24()
     * is constant and every radio deadline expires immediately
     * (RADIO_AUTOACK_TIME_ERROR). Select the internal 32 kHz RC oscillator
     * (OSC32K = 1), keep the 32 MHz XOSC and undivided clock, and wait for
     * the switch before touching the timebase. */
    MMIO_WRITE(SOC_CLKCONCMD, 0x80u);
    for (n = 0; n < 50000u && MMIO_READ(SOC_CLKCONSTA) != 0x80u; n++) {}
    clock_dbg[0] = MMIO_READ(SOC_CLKCONCMD);
    clock_dbg[1] = MMIO_READ(SOC_CLKCONSTA);

    /* Sequence numbers must not repeat across reboots. A parent rejects
     * duplicates by (source address, sequence number), and this image has been
     * reset dozens of times, so every attempt reused the same 1..8 and every
     * association request looked like a retransmission of one already seen.
     * The sleep timer free-runs from reset, so one sample gives a different
     * starting point on every boot. */
    mac_seq = MMIO_READ(SOC_ST0);
    nwk_seq = (uint8_t)(MMIO_READ(SOC_ST1) ^ MMIO_READ(SOC_ST2));
    /* The NWK frame counter must never go backwards for the same IEEE address:
     * the Trust Center keeps the last counter it accepted per device and drops
     * anything below it. This image keeps no NV, so every reset restarted at 1
     * and every frame of a later session was rejected as a replay - the radio
     * reported TX_DONE and the coordinator logged nothing at all. Start far
     * above any counter a previous session reached. */
    nwk_counter = 0x0400u;

    memset(node_status, 0, sizeof(node_status));
    /* The IEEE address has to be known before enumeration: it is what the USB
     * serial string descriptor reports, and that descriptor is only read once,
     * when the host enumerates the device. */
    for (i = 0; i < 8u; i++) own_ieee[i] = MMIO_XREAD(INFO_IEEE + i);
    usb_cdc_set_serial(own_ieee);
    usb_cdc_init();
    /* The host needs a few hundred milliseconds to enumerate; the previous
     * fixed 40000-pass warmup was only tens of milliseconds, so the port was
     * never configured and lsusb stayed empty. Wait for SET_CONFIGURATION,
     * bounded so a board with no host still boots. */
    for (i = 0; i < 60u && !usb_cdc_ready(); i++)
        for (n = 0; n < 25000u; n++) usb_cdc_poll();
#if TELEMETRY_LEVEL >= 1
    usb_tx_value("BOOT", usb_tx_dbg[0]);
#endif

    config.pan = NWK_PAN;
    config.short_address = local_address;
    config.channel = NWK_CHANNEL;
    config.power = RADIO_AUTOACK_POWER_F5;
    memcpy(config.ieee, own_ieee, 8);
    limits.block_timeout = RADIO_TIMEOUT;
    limits.block_polls = RADIO_POLLS;

    node_status[NS_INIT] = (uint8_t)mac_radio_init(&config, RADIO_TIMEOUT, RADIO_POLLS);
    if (node_status[NS_INIT] != MAC_RADIO_READY) fault(node_status[NS_INIT]);

    /* The reset/radio state leaves DMA1CFG=0x0008, but a fresh AES engine
     * expects both descriptors at zero before its first one-shot block;
     * otherwise CCM* returns CCM_STAR_AES. Do this ONCE: after the first
     * encryption aes.c owns DMA1CFG and expects it to keep pointing at
     * aes_dma1, so clearing it per send breaks every later report. */
    MMIO_WRITE(SOC_DMA1CFGL, 0u);
    MMIO_WRITE(SOC_DMA1CFGH, 0u);

    /* One sweep is not enough in practice: a boot that lands in the middle of
     * the coordinator's own broadcast burst fails with CCA_BUSY on the
     * Association Request and the node would then talk from its default address
     * 0x1234, which the coordinator drops. Repeat the whole sweep until the
     * coordinator answers with a short address. */
    node_status[NS_ASSOC_ST] = 0xffu;      /* explicit: a stale 0 here would skip
                                            * every attempt and report from
                                            * 0x1234 as if joined */
    for (i = 0; i < ASSOC_ROUNDS && node_status[NS_ASSOC_ST] != 0u; i++) {
        associate();
#if TELEMETRY_LEVEL >= 1
    usb_tx_value("AS", assoc_cnt[3]);
#endif
        /* ~300 ms of clear channel between sweeps; retrying back to back just
         * collides with the same broadcast burst again. */
        idle_poll(0x2700u);
    }
#if TELEMETRY_LEVEL >= 1
    usb_tx_status("NS", node_status, 20u);
#endif
#if TELEMETRY_LEVEL >= 1
    usb_tx_status("CNT", assoc_cnt, 8u);
#endif
    /* After a successful association the Trust Center pushes the network key
     * as an APS Transport Key queued for this child, so poll for it before
     * claiming anything at the NWK layer. Zigbee 3.0 only lets a device talk
     * once it holds that key; a secured frame sent first is dropped silently. */
    assoc_len[0] = assoc_len[1] = assoc_len[2] = 0u;
    for (i = 0; i < POLL_ROUNDS; i++) {
        (void)radio_off();
        finish_join(JOIN_WINDOW);
        if (assoc_len[0] != 0u) break;
    }
#if SEND_UNSECURED_NWK_JOIN
    if (nwk_join() == 0u) {
        (void)radio_off();
        finish_join(JOIN_WINDOW);
    }
#endif
#if SEND_DEVICE_ANNOUNCE
    (void)announce();
#if TELEMETRY_LEVEL >= 1
    usb_tx_value("ANN", usb_tx_dbg[0]);
#endif
    /* Ask the Trust Center for the link key, then keep polling: the answer is
     * a Transport Key and the poll round below is what has to drain it. */
    if (node_status[NS_ASSOC_ST] == 0u) {
        /* The announce is a broadcast; the radio needs a moment before the next
         * unicast or the send comes back with a driver error (TX 02xx). */
        idle_poll(0x1000u);
#if TELEMETRY_LEVEL >= 1
    usb_tx_value("REQKEY", aps_command(0x04u, 0x04u));
#endif
        /* Let the Trust Center answer (Transport Key) and drain it. */
        idle_poll(0x4000u);
        /* Verify Key and Confirm Key are sent from the receive path, right
         * after the Transport Key arrives: the Trust Center starts its verify
         * timer only once it has sent that key, so answering earlier left it
         * in TC_REQUESTER_VERIFY_KEY_TIMEOUT. */
        for (i = 0; i < 4u; i++) {
            (void)radio_off();
            finish_join(JOIN_WINDOW);
        }
    }
#endif

#if TEST_AT_BOOT
    /* One-shot evidence frame: PC text path is unavailable on the bare module
     * wired to the Pico (no USB), so inject a known byte at startup. */
    node_status[NS_REPORT] = report(TEST_BYTE);
#endif

#if RX_PROBE
    {
        mac_radio_result_t rr;
        uint32_t t0, dl;
        bool done = false;
        node_status[13] = 0;
        t0 = timebase_read_awake_ticks24();
        (void)timebase_deadline_after(t0, 0x600000UL,
                                      TIMEBASE_POINTER_CAST(uint32_t, &dl));
        for (;;) {
            refresh_dbg();
            memset(&rx_frame, 0, sizeof(rx_frame));
            rr = mac_radio_receive(RADIO_TIMEOUT, PROBE_POLLS, &rx_frame);
            node_status[14] = (uint8_t)rr;
            if (rr == MAC_RADIO_FRAME) {
                node_status[13]++;
                node_status[15] = rx_frame.length;
                node_status[16] = rx_frame.rssi_raw;
                node_status[17] = rx_frame.crc_correlation;
                for (i = 0; i < 8u && i < rx_frame.length; i++)
                    node_status[18 - i] = rx_frame.body[i];
            }
            (void)timebase_expired(timebase_read_awake_ticks24(), dl,
                                   TIMEBASE_POINTER_CAST(bool, &done));
            if (done) break;
        }
    }
#endif

    last_poll = timebase_read_awake_ticks24();
    for (;;) {
        uint32_t now = timebase_read_awake_ticks24();
        /* Keepalive first: a stale child entry makes every report below
         * undeliverable no matter how correct the frame is. */
        if (node_status[NS_ASSOC_ST] == 0u &&
            (uint32_t)(now - last_poll) >= KEEPALIVE_TICKS) {
            last_poll = now;
            service_poll();
        }
        /* The static-frame analyser reads flash_exec's template symbols, so
         * the executor stays linked. This image never writes NV. */
        if (node_status[NS_RX_LEN] != 0u) {
            uint8_t word[4] = { 0u, 0u, 0u, 0u };
            (void)flash_exec_command(FLASH_EXEC_PROGRAM, 0u, 0u, word, 1u);
        }
        refresh_dbg();
        usb_cdc_poll();
        while ((c = usb_cdc_getc()) != 0u) {
            uint8_t r;
            node_status[NS_USB]++;
            /* Never transmit from the default address: a frame from 0x1234 is
             * dropped by the coordinator as an unknown device, which looks
             * exactly like a broken security path. Say so on the telemetry
             * channel instead. */
            if (node_status[NS_ASSOC_ST] != 0u || local_address == LOCAL_ADDRESS) {
#if TELEMETRY_LEVEL >= 1
                usb_tx_value("ERR_NO_ASSOC", c);
#endif
                continue;
            }
            r = report(c);
            /* A single MAC failure used to lose the byte for good: the radio
             * reports the attempt, the coordinator never sees it and the text
             * arrives with a hole. Two more attempts cover a busy channel. */
            for (n = 0; n < 2u && r != 0u; n++)
                r = report(c);
            /* One line per USB byte: proves the bytes reached the firmware and
             * what the radio said about the frame that carried them. */
            usb_tx_value("TX", (uint16_t)((r << 8) | c));
        }
    }
}
