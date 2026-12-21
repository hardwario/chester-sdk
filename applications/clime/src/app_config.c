/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_config.h"

/* CHESTER includes */
#include <chester/ctr_config.h>

/* Zephyr includes */
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

/* Standard includes */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ### Preserved code "includes" (begin) */
/* ^^^ Preserved code "includes" (end) */

LOG_MODULE_REGISTER(app_config, LOG_LEVEL_DBG);

#define SETTINGS_PFX "app-clime"

struct app_config g_app_config;

static struct app_config m_config_interim;

/* clang-format off */
const struct ctr_config_item items[] = {
	CTR_CONFIG_ITEM_INT("interval-sample", m_config_interim.interval_sample, 1, 86400, "Get/Set sample interval in seconds.", 60),
	CTR_CONFIG_ITEM_INT("interval-aggreg", m_config_interim.interval_aggreg, 1, 86400, "Get/Set aggregate interval in seconds .", 300),
	CTR_CONFIG_ITEM_INT("interval-report", m_config_interim.interval_report, 30, 86400, "Get/Set report interval in seconds.", 1800),
	CTR_CONFIG_ITEM_INT("interval-poll", m_config_interim.interval_poll, 0, 86400, "Get/Set poll interval in seconds (disabled if 0).", 0),
	CTR_CONFIG_ITEM_INT("downlink-wdg-interval", m_config_interim.downlink_wdg_interval, 0, 1209600, "Get/Set downlink watchdog interval in seconds (disabled if 0).", 129600),
	CTR_CONFIG_ITEM_INT("send-timeout", m_config_interim.send_timeout, 1, 3600, "Get/Set send timeout in seconds.", 120),

#if defined(FEATURE_HARDWARE_CHESTER_S1)
	CTR_CONFIG_ITEM_FLOAT("iaq-led-thr-warning", m_config_interim.iaq_led_thr_warning, -40.0f, 5000.0f, "Get/Set IAQ LED warning threshold.", 800.0f),
	CTR_CONFIG_ITEM_FLOAT("iaq-led-thr-alarm", m_config_interim.iaq_led_thr_alarm, -40.0f, 5000.0f, "Get/Set IAQ LED hysteresis.", 1600.0f),
	CTR_CONFIG_ITEM_FLOAT("iaq-led-hst", m_config_interim.iaq_led_hst, -40.0f, 125.0f, "Get/Set hygro high temperature alarm threshold.", 50.0f),
#endif /* defined(FEATURE_HARDWARE_CHESTER_S1) */

#if defined(FEATURE_HARDWARE_CHESTER_S2) || defined(FEATURE_SUBSYSTEM_POWER) || defined(FEATURE_CHESTER_APP_TAMPER)
	CTR_CONFIG_ITEM_INT("event-report-delay", m_config_interim.event_report_delay, 1, 86400, "Get/Set event report delay in seconds.", 1),
	CTR_CONFIG_ITEM_INT("event-report-rate", m_config_interim.event_report_rate, 1, 3600, "Get/Set event report rate in reports per hour.", 30),
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) || defined(FEATURE_SUBSYSTEM_POWER) || defined(FEATURE_CHESTER_APP_TAMPER) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	CTR_CONFIG_ITEM_BOOL("hygro-t-alarm-hi-report", m_config_interim.hygro_t_alarm_hi_report, "Get/Set report when hygro high temperature alarm is crossed.", false),
	CTR_CONFIG_ITEM_BOOL("hygro-t-alarm-lo-report", m_config_interim.hygro_t_alarm_lo_report, "Get/Set report when hygro low temperature alarm is crossed.", false),
	CTR_CONFIG_ITEM_FLOAT("hygro-t-alarm-hi-thr", m_config_interim.hygro_t_alarm_hi_thr, -40.0f, 125.0f, "Get/Set hygro high temperature alarm threshold.", 0.0f),
	CTR_CONFIG_ITEM_FLOAT("hygro-t-alarm-hi-hst", m_config_interim.hygro_t_alarm_hi_hst, 0.0f, 100.0f, "Get/Set hygro high temperature alarm hysteresis.", 0.0f),
	CTR_CONFIG_ITEM_FLOAT("hygro-t-alarm-lo-thr", m_config_interim.hygro_t_alarm_lo_thr, -40.0f, 125.0f, "Get/Set hygro low temperature alarm threshold.", 0.0f),
	CTR_CONFIG_ITEM_FLOAT("hygro-t-alarm-lo-hst", m_config_interim.hygro_t_alarm_lo_hst, 0.0f, 100.0f, "Get/Set hygro low temperature alarm hysteresis.", 0.0f),
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_HARDWARE_CHESTER_RTD_A)
	CTR_CONFIG_ITEM_ENUM("rtd-type-a1", m_config_interim.rtd_type_a_1, ((const char*[]){"disabled", "pt100", "pt1000"}), "Get/Set RTD sensor type on channel A1 (disabled, pt100, pt1000)", APP_CONFIG_RTD_TYPE_A_PT1000),
	CTR_CONFIG_ITEM_ENUM("rtd-type-a2", m_config_interim.rtd_type_a_2, ((const char*[]){"disabled", "pt100", "pt1000"}), "Get/Set RTD sensor type on channel A2 (disabled, pt100, pt1000)", APP_CONFIG_RTD_TYPE_A_PT1000),
#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_A) */

#if defined(FEATURE_HARDWARE_CHESTER_RTD_B)
	CTR_CONFIG_ITEM_ENUM("rtd-type-b1", m_config_interim.rtd_type_b_1, ((const char*[]){"disabled", "pt100", "pt1000"}), "Get/Set RTD sensor type on channel B1 (disabled, pt100, pt1000)", APP_CONFIG_RTD_TYPE_B_PT1000),
	CTR_CONFIG_ITEM_ENUM("rtd-type-b2", m_config_interim.rtd_type_b_2, ((const char*[]){"disabled", "pt100", "pt1000"}), "Get/Set RTD sensor type on channel B2 (disabled, pt100, pt1000)", APP_CONFIG_RTD_TYPE_B_PT1000),
#endif /* defined(FEATURE_HARDWARE_CHESTER_RTD_B) */

	CTR_CONFIG_ITEM_ENUM("mode", m_config_interim.mode, ((const char*[]){"none", "lte", "lrw"}), "Set communication mode", APP_CONFIG_MODE_NONE),

	/* ### Preserved code "config" (begin) */
	/* ^^^ Preserved code "config" (end) */

};
/* clang-format on */

/* ### Preserved code "function" (begin) */
/* ^^^ Preserved code "function" (end) */

int app_config_cmd_config_show(const struct shell *shell, size_t argc, char **argv)
{
	/* ### Preserved code "app_config_cmd_config_show start" (begin) */
	/* ^^^ Preserved code "app_config_cmd_config_show start" (end) */

	for (int i = 0; i < ARRAY_SIZE(items); i++) {
		ctr_config_show_item(shell, &items[i]);
	}

	/* ### Preserved code "app_config_cmd_config_show end" (begin) */
	/* ^^^ Preserved code "app_config_cmd_config_show end" (end) */

	return 0;
}

int app_config_cmd_config(const struct shell *shell, size_t argc, char **argv)
{
	/* ### Preserved code "app_config_cmd_config" (begin) */
	/* ^^^ Preserved code "app_config_cmd_config" (end) */
	return ctr_config_cmd_config(items, ARRAY_SIZE(items), shell, argc, argv);
}

CTR_CONFIG_SUBCMD_GET_DEFINE(app_config_subcmd_get, items, app_config_cmd_config)

static int h_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	/* ### Preserved code "h_set" (begin) */
	/* ^^^ Preserved code "h_set" (end) */

	return ctr_config_h_set(items, ARRAY_SIZE(items), key, len, read_cb, cb_arg);
}

static int h_commit(void)
{
	LOG_DBG("Loaded settings in full");

	/* ### Preserved code "h_commit" (begin) */
	/* ^^^ Preserved code "h_commit" (end) */

	memcpy(&g_app_config, &m_config_interim, sizeof(g_app_config));
	return 0;
}

static int h_export(int (*export_func)(const char *name, const void *val, size_t val_len))
{
	/* ### Preserved code "h_export" (begin) */
	/* ^^^ Preserved code "h_export" (end) */

	return ctr_config_h_export(items, ARRAY_SIZE(items), export_func);
}

static int init(void)
{
	int ret;

	LOG_INF("System initialization");

	for (int i = 0; i < ARRAY_SIZE(items); i++) {
		ctr_config_init_item(&items[i]);
	}

	static struct settings_handler sh = {
		.name = SETTINGS_PFX,
		.h_set = h_set,
		.h_commit = h_commit,
		.h_export = h_export,
	};

	ret = settings_register(&sh);
	if (ret) {
		LOG_ERR("Call `settings_register` failed: %d", ret);
		return ret;
	}

	ret = settings_load_subtree(SETTINGS_PFX);
	if (ret) {
		LOG_ERR("Call `settings_load_subtree` failed: %d", ret);
		return ret;
	}

	/* ### Preserved code "init" (begin) */
	/* ^^^ Preserved code "init" (end) */

	ctr_config_append_show(SETTINGS_PFX, app_config_cmd_config_show);

	return 0;
}

SYS_INIT(init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
