/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_config.h"
#include "app_data.h"
#include "app_init.h"
#include "app_lrw_cmd.h"
#include "app_sensor_drv.h"
#include "app_lrw_trigger.h"
#include "app_send.h"
#include "app_sensor.h"
#include "app_work.h"
#include "feature.h"

/* CHESTER includes */
#include <chester/ctr_cloud.h>

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

/* Standard includes */
#include <math.h>
#include <stddef.h>
#include <stdint.h>

LOG_MODULE_REGISTER(app_work, LOG_LEVEL_DBG);

#define WORK_Q_STACK_SIZE 4096
#define WORK_Q_PRIORITY   K_LOWEST_APPLICATION_THREAD_PRIO

static struct k_work_q m_work_q;
static K_THREAD_STACK_DEFINE(m_work_q_stack, WORK_Q_STACK_SIZE);

static void send_work_handler(struct k_work *work)
{
	int ret;

	int64_t jitter = (int32_t)sys_rand32_get() % (g_app_config.interval_report * 1000 / 5);
	int64_t duration = g_app_config.interval_report * 1000 + jitter;

	LOG_INF("Scheduling next timeout in %lld second(s)", duration / 1000);

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work, K_MSEC(duration));

#if defined(FEATURE_SUBSYSTEM_LRW)
	static bool first_run = true;

	if (app_lrw_cmd_status_mode()) {
		/* The status is the report; the boot status follows the join instead of this first
		 * run, which would come before it */
		if (!first_run) {
			app_lrw_cmd_heartbeat();
		}
	} else {
		ret = app_send();
		if (ret) {
			LOG_ERR("Call `app_send` failed: %d", ret);
		}
	}

	first_run = false;
#else
	ret = app_send();
	if (ret) {
		LOG_ERR("Call `app_send` failed: %d", ret);
	}
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	/* Trigger ring is committed inside app_lrw_trigger_send (LRW) and
	 * app_send (LTE) only on a successful uplink. No unconditional clear
	 * here — un-encoded events survive across cycles, bounded by CAP via
	 * drop-oldest in the edge callback. */
	app_sensor_counter_clear();
	app_sensor_voltage_clear();
	app_sensor_current_clear();
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	app_sensor_hygro_clear();
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	app_sensor_w1_therm_clear();
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	app_sensor_soil_sensor_clear();
#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(CONFIG_CTR_BLE_TAG)
	app_sensor_ble_tag_clear();
#endif /* defined(CONFIG_CTR_BLE_TAG) */
}

static K_WORK_DELAYABLE_DEFINE(m_send_work, send_work_handler);

static void sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work, K_SECONDS(60));

	ret = app_sensor_sample();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_sample` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_sample_work, sample_work_handler);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

static void counter_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.counter_interval_aggreg));

	ret = app_sensor_counter_aggreg();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_counter_aggreg` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_counter_aggreg_work, counter_aggreg_work_handler);

static void analog_sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.analog_interval_sample));

	ret = app_sensor_voltage_sample();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_voltage_sample` failed: %d", ret);
	}

	ret = app_sensor_current_sample();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_current_sample` failed: %d", ret);
	}

	/* The pluggable sensor layer samples here rather than on the generic 60 s
	 * tick in `sample_work_handler`. That tick is hardcoded and runs on an
	 * independent phase from `send_work_handler`, so a state change could be
	 * reported a whole cycle late — on a long report interval, minutes late,
	 * which defeats a flood alarm. Riding `analog-interval-sample` instead
	 * removes the phase drift and lets the cadence be tuned down to a few
	 * seconds for tighter detection. */
	ret = app_sensor_drv_sample_all();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_drv_sample_all` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_analog_sample_work, analog_sample_work_handler);

static void analog_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.analog_interval_aggreg));

	ret = app_sensor_voltage_aggreg();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_voltage_aggreg` failed: %d", ret);
	}

	ret = app_sensor_current_aggreg();
	if (ret < 0) {
		LOG_ERR("Call `app_sensor_current_aggreg` failed: %d", ret);
	}
}
static K_WORK_DELAYABLE_DEFINE(m_analog_aggreg_work, analog_aggreg_work_handler);

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)

static void hygro_sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.hygro_interval_sample));

	ret = app_sensor_hygro_sample();
	if (ret) {
		LOG_ERR("Call `app_sensor_hygro_sample` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_hygro_sample_work, hygro_sample_work_handler);

static void hygro_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.hygro_interval_aggreg));

	ret = app_sensor_hygro_aggreg();
	if (ret) {
		LOG_ERR("Call `app_sensor_hygro_aggreg` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_hygro_aggreg_work, hygro_aggreg_work_handler);

#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)

static void w1_therm_sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.w1_therm_interval_sample));

	ret = app_sensor_w1_therm_sample();
	if (ret) {
		LOG_ERR("Call `app_sensor_w1_therm_sample` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_w1_therm_sample_work, w1_therm_sample_work_handler);

static void w1_therm_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.w1_therm_interval_aggreg));

	ret = app_sensor_w1_therm_aggreg();
	if (ret) {
		LOG_ERR("Call `app_sensor_w1_therm_aggreg` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_w1_therm_aggreg_work, w1_therm_aggreg_work_handler);

#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)

static void soil_sensor_sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.w1_therm_interval_sample));

	ret = app_sensor_soil_sensor_sample();
	if (ret) {
		LOG_ERR("Call `app_sensor_soil_sensor_sample` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_soil_sensor_sample_work, soil_sensor_sample_work_handler);

static void soil_sensor_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.w1_therm_interval_aggreg));

	ret = app_sensor_soil_sensor_aggreg();
	if (ret) {
		LOG_ERR("Call `app_sensor_soil_sensor_aggreg` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_soil_sensor_aggreg_work, soil_sensor_aggreg_work_handler);

#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(CONFIG_CTR_BLE_TAG)

static void ble_tag_sample_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.analog_interval_sample));

	ret = app_sensor_ble_tag_sample();
	if (ret) {
		LOG_ERR("Call `app_sensor_ble_tag_sample` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_ble_tag_sample_work, ble_tag_sample_work_handler);

static void ble_tag_aggreg_work_handler(struct k_work *work)
{
	int ret;

	k_work_schedule_for_queue(&m_work_q, (struct k_work_delayable *)work,
				  K_SECONDS(g_app_config.analog_interval_aggreg));

	ret = app_sensor_ble_tag_aggreg();
	if (ret) {
		LOG_ERR("Call `app_sensor_ble_tag_aggreg` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_ble_tag_aggreg_work, ble_tag_aggreg_work_handler);

#endif /* defined(CONFIG_CTR_BLE_TAG) */

/* Cloud poll trigger */

static void poll_trigger_work_handler(struct k_work *work)
{
	int ret;

	ret = ctr_cloud_poll_immediately();

	if (ret) {
		LOG_ERR("Call `ctr_cloud_poll_immediately` failed: %d", ret);
	}
}
static K_WORK_DELAYABLE_DEFINE(m_poll_trigger_work, poll_trigger_work_handler);

void app_work_poll(void)
{
	k_work_schedule_for_queue(&m_work_q, &m_poll_trigger_work, K_NO_WAIT);
}

int app_work_init(void)
{
	k_work_queue_start(&m_work_q, m_work_q_stack, K_THREAD_STACK_SIZEOF(m_work_q_stack),
			   WORK_Q_PRIORITY, NULL);

	k_thread_name_set(&m_work_q.thread, "app_work");

	/* Delay first report so ctr_z updates line_present */
	k_work_schedule_for_queue(&m_work_q, &m_send_work, K_SECONDS(10));
	k_work_schedule_for_queue(&m_work_q, &m_sample_work, K_NO_WAIT);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	k_work_schedule_for_queue(&m_work_q, &m_analog_sample_work, K_NO_WAIT);
	k_work_schedule_for_queue(&m_work_q, &m_counter_aggreg_work,
				  K_SECONDS(g_app_config.counter_interval_aggreg));
	k_work_schedule_for_queue(&m_work_q, &m_analog_aggreg_work,
				  K_SECONDS(g_app_config.analog_interval_aggreg));
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	k_work_schedule_for_queue(&m_work_q, &m_hygro_sample_work, K_NO_WAIT);
	k_work_schedule_for_queue(&m_work_q, &m_hygro_aggreg_work,
				  K_SECONDS(g_app_config.hygro_interval_aggreg));
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	k_work_schedule_for_queue(&m_work_q, &m_w1_therm_sample_work, K_NO_WAIT);
	k_work_schedule_for_queue(&m_work_q, &m_w1_therm_aggreg_work,
				  K_SECONDS(g_app_config.w1_therm_interval_aggreg));
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	k_work_schedule_for_queue(&m_work_q, &m_soil_sensor_sample_work, K_NO_WAIT);
	k_work_schedule_for_queue(&m_work_q, &m_soil_sensor_aggreg_work,
				  K_SECONDS(g_app_config.w1_therm_interval_aggreg));
#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(CONFIG_CTR_BLE_TAG)
	k_work_schedule_for_queue(&m_work_q, &m_ble_tag_sample_work, K_NO_WAIT);
	k_work_schedule_for_queue(&m_work_q, &m_ble_tag_aggreg_work,
				  K_SECONDS(g_app_config.analog_interval_aggreg));
#endif /* defined(CONFIG_CTR_BLE_TAG) */

	return 0;
}

void app_work_aggreg(void)
{
#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	k_work_reschedule_for_queue(&m_work_q, &m_counter_aggreg_work, K_NO_WAIT);
	k_work_reschedule_for_queue(&m_work_q, &m_analog_aggreg_work, K_NO_WAIT);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	k_work_reschedule_for_queue(&m_work_q, &m_hygro_aggreg_work, K_NO_WAIT);
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	k_work_reschedule_for_queue(&m_work_q, &m_w1_therm_aggreg_work, K_NO_WAIT);
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	k_work_reschedule_for_queue(&m_work_q, &m_soil_sensor_aggreg_work, K_NO_WAIT);
#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(CONFIG_CTR_BLE_TAG)
	k_work_reschedule_for_queue(&m_work_q, &m_ble_tag_aggreg_work, K_NO_WAIT);
#endif /* defined(CONFIG_CTR_BLE_TAG) */
}

void app_work_sample(void)
{
	k_work_reschedule_for_queue(&m_work_q, &m_sample_work, K_NO_WAIT);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	k_work_reschedule_for_queue(&m_work_q, &m_analog_sample_work, K_NO_WAIT);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	k_work_reschedule_for_queue(&m_work_q, &m_hygro_sample_work, K_NO_WAIT);
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	k_work_reschedule_for_queue(&m_work_q, &m_w1_therm_sample_work, K_NO_WAIT);
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	k_work_reschedule_for_queue(&m_work_q, &m_soil_sensor_sample_work, K_NO_WAIT);
#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(CONFIG_CTR_BLE_TAG)
	k_work_reschedule_for_queue(&m_work_q, &m_ble_tag_aggreg_work, K_NO_WAIT);
#endif /* defined(CONFIG_CTR_BLE_TAG) */
}

void app_work_send(void)
{
	k_work_reschedule_for_queue(&m_work_q, &m_send_work, K_NO_WAIT);
}
