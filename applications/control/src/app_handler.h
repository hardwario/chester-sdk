/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_HANDLER_H_
#define APP_HANDLER_H_

/* CHESTER includes */
#include <chester/ctr_button.h>
#include <chester/ctr_cloud.h>
#include <chester/ctr_edge.h>
#include <chester/ctr_lte.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_power.h>
#include <chester/ctr_rtc.h>

#ifdef __cplusplus
extern "C" {
#endif

void app_handler_cloud_event(enum ctr_cloud_event event, union ctr_cloud_event_data *data,
			     void *param);

void app_handler_edge_trigger_callback(struct ctr_edge *edge, enum ctr_edge_event edge_event,
				       void *user_data);
void app_handler_edge_counter_callback(struct ctr_edge *edge, enum ctr_edge_event edge_event,
				       void *user_data);

#if defined(FEATURE_SUBSYSTEM_POWER)
void app_handler_power_event(const struct ctr_power_event *event, void *user_data);
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
/* Request an immediate report for a state change detected outside the edge
 * callbacks (e.g. a sensor alarm). Subject to the same `event-report-delay` and
 * `event-report-rate` limits as trigger events, so a flapping input cannot
 * exhaust the airtime budget. */
void app_handler_report_event(void);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

void app_handler_ctr_button(enum ctr_button_channel chan, enum ctr_button_event ev, int val,
			    void *user_data);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
void app_handler_ctr_rtc_event(enum ctr_rtc_event event, void *user_data);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_SUBSYSTEM_LRW)
void app_handler_lrw(enum ctr_lrw_event event, union ctr_lrw_event_data *data, void *param);
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

#ifdef __cplusplus
}
#endif

#endif /* APP_HANDLER_H_ */
