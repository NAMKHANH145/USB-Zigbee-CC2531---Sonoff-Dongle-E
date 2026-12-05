/* SPDX-License-Identifier: BSD-3-Clause
 * This image has no ZCL server: the fixed-network transmitter builds its
 * report by hand in main.c. The stack still compiles join_smoke.c, which
 * references these entry points; the linker discards both.
 */
#include "zcl_sensor.h"

cc2531_app_state_t cc2531_app_state;

void zcl_sensor_tick(void) JOIN_FAR
{
    cc2531_app_state.sent = 0u;
}

uint8_t zcl_sensor_serve(void) JOIN_FAR
{
    return ZCL_SENSOR_IDLE;
}

uint8_t zcl_sensor_init(const security_keys_config_t MCU_XDATA *identity) JOIN_FAR
{
    (void)identity;
    return 0u;
}
