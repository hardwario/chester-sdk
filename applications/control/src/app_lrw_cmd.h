/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_LRW_CMD_H_
#define APP_LRW_CMD_H_

/* Standard includes */
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the command work queue; call before LoRaWAN can deliver a downlink */
int app_lrw_cmd_init(void);

/* Takes a LoRaWAN downlink (CTR_LRW_EVENT_RECV). Commands are on fPort 4, other ports are
 * ignored. Copies the payload and returns at once; the command runs on the command work
 * queue and is answered with a status uplink. */
void app_lrw_cmd_recv(int port, const void *buf, size_t len);

/* True with `app config mode lrw` and `lrw-report status`: the status replaces the regular
 * report (heartbeat, input change, boot, power events) */
bool app_lrw_cmd_status_mode(void);

/* Each successful join: boot status (first join) or heartbeat, in status mode */
void app_lrw_cmd_joined(void);

/* Each successful modem start; in ABP (no join) it stands in for the join */
void app_lrw_cmd_started(void);

/* The periodic report in status mode */
void app_lrw_cmd_heartbeat(void);

/* A trigger input (channel 0-3) changed; queues an input-change status in status mode */
void app_lrw_cmd_input_changed(int channel);

#ifdef __cplusplus
}
#endif

#endif /* APP_LRW_CMD_H_ */
