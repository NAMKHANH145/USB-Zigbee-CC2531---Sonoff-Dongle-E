/* SPDX-License-Identifier: BSD-3-Clause
 * Included by the stack's zcl_sensor.h for CC2530_APP. This image has no ZCL
 * server: it only declares what join_smoke.c compiles against, and stub.c
 * defines them. The linker discards both.
 */
#ifndef CC2531_APP128_ZCL_H
#define CC2531_APP128_ZCL_H

typedef struct {
    uint8_t sent;
} cc2531_app_state_t;

extern cc2531_app_state_t cc2531_app_state;
#define ZCL_SENSOR_STATE cc2531_app_state

void zcl_sensor_tick(void) JOIN_FAR;
uint8_t zcl_sensor_serve(void) JOIN_FAR;
uint8_t zcl_sensor_init(const security_keys_config_t MCU_XDATA *identity) JOIN_FAR;

#endif
