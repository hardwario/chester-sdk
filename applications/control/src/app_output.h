/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_OUTPUT_H_
#define APP_OUTPUT_H_

/* Standard includes */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The four switched outputs of the output module (CHESTER-X4 in slot B, or CHESTER-X9).
 * Masks and states are bit fields, bit 0 = output 1. app_output keeps the state it last wrote
 * (the driver cannot read it back), so a status report can carry the real output state.
 *
 * Callers: the LoRaWAN downlink commands (app_lrw_cmd.c) and the button (app_handler.c). The
 * LTE downlink handler still drives the module directly, so in LTE mode the state kept
 * here is not complete; nothing reports it in that mode. */

#define APP_OUTPUT_COUNT 4
#define APP_OUTPUT_MASK  0x0f

/* Called on the system work queue when pulses end; `mask` = the outputs switched off */
typedef void (*app_output_pulse_done_cb)(uint8_t mask);

/* True when the variant has an output module; without one, every call fails with -ENOTSUP */
bool app_output_is_available(void);

/* Outputs in `mask` take the matching bit of `states`; a pulse running on them is stopped */
int app_output_set(uint8_t mask, uint8_t states);

/* Outputs in `mask` change state; a pulse running on them is stopped */
int app_output_toggle(uint8_t mask);

/* Outputs in `mask` switch on now and off after `seconds` (1 to 255); a pulse already
 * running on them restarts with the new duration. `done_cb` (may be NULL) is used for every
 * pulse from then on. */
int app_output_pulse(uint8_t mask, uint8_t seconds, app_output_pulse_done_cb done_cb);

/* Writes every output again with the state it last got, e.g. once the 24 V supply of
 * CHESTER-X4 is back; tries all four and returns the first error */
int app_output_reapply(void);

/* Output states as last written, and the outputs with a pulse running, read together */
void app_output_get(uint8_t *states, uint8_t *pulsing);

#ifdef __cplusplus
}
#endif

#endif /* APP_OUTPUT_H_ */
