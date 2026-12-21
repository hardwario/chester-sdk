/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_CONFIG_H_
#define APP_CONFIG_H_

/* Zephyr includes */
#include <zephyr/shell/shell.h>

/* Standard includes */
#include <stdbool.h>
#include <stddef.h>

/* ### Preserved code "includes" (begin) */
/* ^^^ Preserved code "includes" (end) */

#ifdef __cplusplus
extern "C" {
#endif

enum app_config_mode {
	APP_CONFIG_MODE_NONE = 0,
	APP_CONFIG_MODE_LTE = 1,
	APP_CONFIG_MODE_LRW = 2,
};

#if defined(FEATURE_HARDWARE_CHESTER_RTD_A)

enum app_config_rtd_type_a {
	APP_CONFIG_RTD_TYPE_A_DISABLED = 0,
	APP_CONFIG_RTD_TYPE_A_PT100 = 1,
	APP_CONFIG_RTD_TYPE_A_PT1000 = 2,
};

#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_A) */

#if defined(FEATURE_HARDWARE_CHESTER_RTD_B)

enum app_config_rtd_type_b {
	APP_CONFIG_RTD_TYPE_B_DISABLED = 0,
	APP_CONFIG_RTD_TYPE_B_PT100 = 1,
	APP_CONFIG_RTD_TYPE_B_PT1000 = 2,
};

#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_B) */

struct app_config {
	int interval_sample;
	int interval_aggreg;
	int interval_report;
	int interval_poll;
	int downlink_wdg_interval;
	int send_timeout;

#if defined(FEATURE_HARDWARE_CHESTER_S1)
	float iaq_led_thr_warning;
	float iaq_led_thr_alarm;
	float iaq_led_hst;
#endif /* defined(FEATURE_HARDWARE_CHESTER_S1) */

#if defined(FEATURE_HARDWARE_CHESTER_S2) || defined(FEATURE_SUBSYSTEM_POWER) ||                    \
	defined(FEATURE_CHESTER_APP_TAMPER)
	int event_report_delay;
	int event_report_rate;
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) || defined(FEATURE_SUBSYSTEM_POWER) ||              \
	  defined(FEATURE_CHESTER_APP_TAMPER) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	bool hygro_t_alarm_hi_report;
	bool hygro_t_alarm_lo_report;
	float hygro_t_alarm_hi_thr;
	float hygro_t_alarm_hi_hst;
	float hygro_t_alarm_lo_thr;
	float hygro_t_alarm_lo_hst;
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_HARDWARE_CHESTER_RTD_A)
	enum app_config_rtd_type_a rtd_type_a_1;
	enum app_config_rtd_type_a rtd_type_a_2;
#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_A) */

#if defined(FEATURE_HARDWARE_CHESTER_RTD_B)
	enum app_config_rtd_type_b rtd_type_b_1;
	enum app_config_rtd_type_b rtd_type_b_2;
#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_B) */

	enum app_config_mode mode;

	/* ### Preserved code "struct variables" (begin) */
	/* ^^^ Preserved code "struct variables" (end) */
};

extern struct app_config g_app_config;

int app_config_cmd_config_show(const struct shell *shell, size_t argc, char **argv);
int app_config_cmd_config_mode(const struct shell *shell, size_t argc, char **argv);

int app_config_cmd_config(const struct shell *shell, size_t argc, char **argv);
void app_config_subcmd_get(size_t idx, struct shell_static_entry *entry);

/* ### Preserved code "functions" (begin) */
/* ^^^ Preserved code "functions" (end) */

#ifdef __cplusplus
}
#endif

#endif /* APP_CONFIG_H_ */
