/* SPDX-License-Identifier: BSD-3-Clause
 * CC2531 128 KB node: fixed-network text pipe, same ZCL identity as the
 * 256 KB build so the same zigbee2mqtt converter matches.
 */
#ifndef CC2531_APP128_CONFIG_H
#define CC2531_APP128_CONFIG_H

#define BOARD_MANUFACTURER "opencode"
#define BOARD_MODEL "CC2531_UART"
#define BOARD_MODEL_LENGTH 11u

/* CCACTRL0 raw; same value the 256 KB image uses for this dongle. */
#define BOARD_CCA_THRESHOLD_RAW 0xfeu

/* CC2531EMK: green LED P0.0, USB pull-up P1.0. */
#define BOARD_FLOWER_LED 0x01u
#define BOARD_FLOWER_BUTTON 0x04u
#define BOARD_FLOWER_RAIL 0x01u
#define BOARD_FLOWER_PWM 0x00u
#define BOARD_FLOWER_SOIL 0x10u
#define BOARD_FLOWER_LIGHT 0x80u
#define BOARD_FLOWER_SCL 0x20u
#define BOARD_FLOWER_SDA 0x40u
#define BOARD_FLOWER_ONEWIRE 0x08u

/* No UART in this image; the USB CDC path is polled from the main loop.
 * USB is reached through XREG addresses only, so no extra SFR is owned. */
#define UART_RX_BIT 0x10u
#define UART_TX_BIT 0x20u

#endif
