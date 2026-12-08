/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_config.h"
#include "app_data.h"
#include "feature.h"

/* CHESTER includes */

/* Zephyr includes */
#include <zephyr/kernel.h>

/* Standard includes */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/*
 * Keep `g_app_data` zero-initialized so it is placed in `.bss` (RAM only).
 * Non-zero initializers (NAN, INT_MAX) would move the whole structure to
 * `.data`, which occupies the same amount of FLASH and is copied on boot.
 * Non-zero defaults are set at runtime in `app_data_init()` instead.
 */
struct app_data g_app_data;

static K_MUTEX_DEFINE(m_lock);

int app_data_init(void)
{
	app_data_lock();

	g_app_data.accel_acceleration_x = NAN;
	g_app_data.accel_acceleration_y = NAN;
	g_app_data.accel_acceleration_z = NAN;
	g_app_data.accel_orientation = INT_MAX;
	g_app_data.therm_temperature = NAN;

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	g_app_data.hygro.last_sample_temperature = NAN;
	g_app_data.hygro.last_sample_humidity = NAN;
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_BLE_TAG)
	for (int i = 0; i < CTR_BLE_TAG_COUNT; i++) {
		g_app_data.ble_tag.sensor[i].last_sample_temperature = NAN;
		g_app_data.ble_tag.sensor[i].last_sample_humidity = NAN;
	}
#endif /* defined(FEATURE_SUBSYSTEM_BLE_TAG) */

	app_data_unlock();

	return 0;
}

void app_data_lock(void)
{
	k_mutex_lock(&m_lock, K_FOREVER);
}

void app_data_unlock(void)
{
	k_mutex_unlock(&m_lock);
}

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

static enum app_config_channel_mode channel_mode_of(int ch_idx)
{
	switch (ch_idx) {
	case 0:
		return g_app_config.channel_mode_1;
	case 1:
		return g_app_config.channel_mode_2;
	case 2:
		return g_app_config.channel_mode_3;
	case 3:
		return g_app_config.channel_mode_4;
#if defined(FEATURE_HARDWARE_CHESTER_X0_B)
	case 4:
		return g_app_config.channel_mode_5;
	case 5:
		return g_app_config.channel_mode_6;
	case 6:
		return g_app_config.channel_mode_7;
	case 7:
		return g_app_config.channel_mode_8;
#endif
	default:
		return APP_CONFIG_CHANNEL_MODE_DISABLED;
	}
}

uint16_t app_data_trigger_tail(const struct app_data_trigger *t)
{
	return ((uint16_t)t->head - t->count + APP_DATA_MAX_TRIGGER_EVENTS) %
	       APP_DATA_MAX_TRIGGER_EVENTS;
}

uint16_t app_data_trigger_idx(const struct app_data_trigger *t, uint16_t i)
{
	return (app_data_trigger_tail(t) + i) % APP_DATA_MAX_TRIGGER_EVENTS;
}

int app_data_trigger_pending_unlocked(void)
{
	int total = 0;
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		if (!t) {
			continue;
		}
		if (channel_mode_of(i) != APP_CONFIG_CHANNEL_MODE_TRIGGER) {
			continue;
		}
		total += t->count;
	}
	return total;
}

int app_data_trigger_pending(void)
{
	app_data_lock();
	int n = app_data_trigger_pending_unlocked();
	app_data_unlock();
	return n;
}

void app_data_trigger_commit(struct app_data_trigger *t, int n)
{
	if (n > 0) {
		t->count -= n;
	}
}

void app_data_trigger_snapshot_unlocked(int pre_count[APP_DATA_NUM_CHANNELS])
{
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		pre_count[i] = t ? t->count : 0;
	}
}

void app_data_trigger_commit_snapshot(const int pre_count[APP_DATA_NUM_CHANNELS])
{
	app_data_lock();
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		if (!t) {
			continue;
		}
		int n = pre_count[i];
		if (n > t->count) {
			n = t->count;
		}
		app_data_trigger_commit(t, n);
	}
	app_data_unlock();
}

void app_data_trigger_reset_unlocked(void)
{
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		if (!t) {
			continue;
		}
		t->head = 0;
		t->count = 0;
	}
}

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

void app_data_counter_consume_unlocked(struct app_data_counter *counter, int count)
{
	if (count <= 0) {
		return;
	}

	if (count > counter->measurement_count) {
		count = counter->measurement_count;
	}

	memmove(&counter->measurements[0], &counter->measurements[count],
		(counter->measurement_count - count) * sizeof(counter->measurements[0]));

	counter->measurement_count -= count;
	/* The first remaining window now starts `count` windows later */
	counter->timestamp += (int64_t)count * g_app_config.counter_interval_aggreg;
}

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */
