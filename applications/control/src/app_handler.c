/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_cbor.h"
#include "app_codec.h"
#include "app_config.h"
#include "app_data.h"
#include "app_handler.h"
#include "app_init.h"
#include "app_lrw_cmd.h"
#include "app_lrw_power.h"
#include "app_lrw_series.h"
#include "app_output.h"
#include "app_totalizer.h"
#include "app_work.h"
#include "feature.h"

/* CHESTER includes */
#include <chester/ctr_cloud.h>
#include <chester/ctr_led.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_power.h>
#include <chester/ctr_rtc.h>
#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
#include <chester/drivers/ctr_x4.h>
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */
#if defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B)
#include <chester/drivers/ctr_x9.h>
#endif /* defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B) */

/* Zephyr includes */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include <zcbor_common.h>
#include <zcbor_decode.h>
#include <zcbor_encode.h>

/* Standard includes */
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

LOG_MODULE_REGISTER(app_handler, LOG_LEVEL_DBG);

static atomic_t m_report_rate_hourly_counter = 0;
static atomic_t m_report_rate_timer_is_active = false;
static atomic_t m_report_delay_timer_is_active = false;

static void report_delay_timer_handler(struct k_timer *timer)
{
	app_work_send();
	atomic_inc(&m_report_rate_hourly_counter);
	atomic_set(&m_report_delay_timer_is_active, false);
}

static K_TIMER_DEFINE(m_report_delay_timer, report_delay_timer_handler, NULL);

static void report_rate_timer_handler(struct k_timer *timer)
{
	atomic_set(&m_report_rate_hourly_counter, 0);
	atomic_set(&m_report_rate_timer_is_active, false);
}

static K_TIMER_DEFINE(m_report_rate_timer, report_rate_timer_handler, NULL);

static void send_with_rate_limit(void)
{
	if (!atomic_get(&m_report_rate_timer_is_active)) {
		k_timer_start(&m_report_rate_timer, K_HOURS(1), K_NO_WAIT);
		atomic_set(&m_report_rate_timer_is_active, true);
	}

	LOG_INF("Hourly counter state: %d/%d", (int)atomic_get(&m_report_rate_hourly_counter),
		g_app_config.event_report_rate);

	if (atomic_get(&m_report_rate_hourly_counter) < g_app_config.event_report_rate) {
		if (!atomic_get(&m_report_delay_timer_is_active)) {
			LOG_INF("Starting delay timer");
			k_timer_start(&m_report_delay_timer,
				      K_SECONDS(g_app_config.event_report_delay), K_NO_WAIT);
			atomic_set(&m_report_delay_timer_is_active, true);
		} else {
			LOG_INF("Delay timer already running");
		}
	} else {
		LOG_WRN("Hourly counter exceeded");
	}
}

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

void app_handler_report_event(void)
{
	send_with_rate_limit();
}


/* LED blink: yellow on for 50ms, turned off by a one-shot timer (non-blocking) */
static void led_off_timer_handler(struct k_timer *timer)
{
	ctr_led_set(CTR_LED_CHANNEL_Y, false);
}

static K_TIMER_DEFINE(m_led_off_timer, led_off_timer_handler, NULL);

/* Rate limit: max 5 blinks/s (200ms cooldown) */
static atomic_t m_led_rate_suppressed = false;

static void led_rate_timer_handler(struct k_timer *timer)
{
	atomic_set(&m_led_rate_suppressed, false);
}

static K_TIMER_DEFINE(m_led_rate_timer, led_rate_timer_handler, NULL);

/* 30-min activity window */
static atomic_t m_led_blink_enabled = true;
static atomic_t m_led_window_active = false;
static int64_t m_led_last_event_uptime;

static void led_window_timer_handler(struct k_timer *timer)
{
	atomic_set(&m_led_blink_enabled, false);
}

static K_TIMER_DEFINE(m_led_window_timer, led_window_timer_handler, NULL);

static void led_blink_event(void)
{
	int64_t now = k_uptime_get();

	if (!atomic_get(&m_led_blink_enabled)) {
		/* Re-enable after 30 min of silence */
		if ((now - m_led_last_event_uptime) >= (30 * 60 * 1000)) {
			atomic_set(&m_led_blink_enabled, true);
			atomic_set(&m_led_window_active, false);
		}
	}

	m_led_last_event_uptime = now;

	if (!atomic_get(&m_led_blink_enabled)) {
		return;
	}

	/* Start 30-min window on first event in this period */
	if (atomic_cas(&m_led_window_active, false, true)) {
		k_timer_start(&m_led_window_timer, K_MINUTES(30), K_NO_WAIT);
	}

	/* Rate limit: skip if still in cooldown */
	if (atomic_cas(&m_led_rate_suppressed, false, true)) {
		ctr_led_set(CTR_LED_CHANNEL_Y, true);
		k_timer_start(&m_led_off_timer, K_MSEC(50), K_NO_WAIT);
		k_timer_start(&m_led_rate_timer, K_MSEC(200), K_NO_WAIT);
	}
}

void app_handler_edge_trigger_callback(struct ctr_edge *edge, enum ctr_edge_event edge_event,
				       void *user_data)
{
	int ret;

	struct app_data_trigger *trigger = CONTAINER_OF(edge, struct app_data_trigger, edge);

	bool report = (g_app_config.trigger_report_active &&
		       edge_event == CTR_EDGE_EVENT_ACTIVE) ||
		      (g_app_config.trigger_report_inactive &&
		       edge_event == CTR_EDGE_EVENT_INACTIVE);

	app_data_lock();

#if defined(FEATURE_SUBSYSTEM_LRW)
	/* Before the event ring: a full ring must not hold back the status */
	for (int i = 0; i < 4; i++) {
		if (g_app_data.trigger[i] == trigger) {
			app_lrw_cmd_input_changed(i);
			break;
		}
	}
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

	/* trigger_active mirrors live edge state regardless of report flags so
	 * fPort 2 / `channel show` always reflect the input. */
	trigger->trigger_active = edge_event == CTR_EDGE_EVENT_ACTIVE;

	bool flush = false;
	if (report) {
		int64_t ts_ms;
		ret = ctr_rtc_get_ts_ms(&ts_ms);
		if (ret) {
			LOG_ERR("Call `ctr_rtc_get_ts_ms` failed: %d", ret);
			app_data_unlock();
			led_blink_event();
			return;
		}

		struct app_data_trigger_event *slot = &trigger->events[trigger->head];
		uint32_t offset_ms;

		if (trigger->count == 0) {
			trigger->base_ms = ts_ms;
			offset_ms = 0;
		} else {
			int64_t off = ts_ms - trigger->base_ms;
			if (off < 0 || off > UINT32_MAX) {
				/* Time domain shifted (e.g. RTC sync jump or backwards
				 * step). The sync-acquired hook resets rings on the
				 * usual transition; this guards the rest. */
				LOG_WRN("Trigger event dropped: offset_ms=%lld out of range",
					(long long)off);
				app_data_unlock();
				led_blink_event();
				return;
			}
			offset_ms = (uint32_t)off;
		}

		slot->offset_ms = offset_ms;
		slot->is_active = edge_event == CTR_EDGE_EVENT_ACTIVE;

		trigger->head = (trigger->head + 1) % APP_DATA_MAX_TRIGGER_EVENTS;
		if (trigger->count < APP_DATA_MAX_TRIGGER_EVENTS) {
			trigger->count++;
		} else {
			/* Ring full — oldest event was just overwritten silently. */
			LOG_WRN("Trigger ring full; oldest event dropped");
		}

		LOG_INF("Event count: %u", (unsigned)trigger->count);

		flush = app_data_trigger_pending_unlocked() >=
			g_app_config.trigger_buffer_threshold;
	}

	LOG_INF("Input: %d, 0x%08x", (int)trigger->trigger_active, (uint32_t)trigger);

	app_data_unlock();

#if defined(FEATURE_SUBSYSTEM_LRW)
	/* In status mode the input-change status is the report */
	if (app_lrw_cmd_status_mode()) {
		flush = false;
	}
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

	if (flush) {
		send_with_rate_limit();
	}

	led_blink_event();
}

void app_handler_edge_counter_callback(struct ctr_edge *edge, enum ctr_edge_event edge_event,
				       void *user_data)
{
	if (edge_event == CTR_EDGE_EVENT_ACTIVE) {
		app_data_lock();

		struct app_data_counter *counter =
			CONTAINER_OF(edge, struct app_data_counter, edge);

		counter->value++;
		counter->delta++;
		LOG_INF("Counter: %llu", counter->value);

		app_data_unlock();

		app_totalizer_notify();

		led_blink_event();
	}
}

void app_handler_ctr_rtc_event(enum ctr_rtc_event event, void *user_data)
{
	if (event != CTR_RTC_EVENT_SYNC_ACQUIRED) {
		return;
	}

	/* Drop everything queued in the uptime-ms domain so the next insert
	 * re-seeds base_ms from the now-synced unix-ms domain. Per-packet wire
	 * format only flags time_sync at encode time, so a single ring must
	 * never mix domains. */
	app_data_lock();
	app_data_trigger_reset_unlocked();
	app_data_unlock();

	LOG_INF("RTC sync acquired; trigger rings reset");
}

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_SUBSYSTEM_POWER)
void app_handler_power_event(const struct ctr_power_event *event, void *user_data)
{
	LOG_INF("Power line: %d", (int)event->line);

#if defined(FEATURE_SUBSYSTEM_LRW)
	/* app_lrw_cmd handles the CHESTER-X4 line itself (Class A/C, outputs); in status mode its
	 * power status replaces the regular report */
	if (app_lrw_cmd_status_mode() && ctr_power_get_source() == CTR_POWER_SOURCE_CTR_X4_B &&
	    (event->line == CTR_POWER_LINE_CONNECTED ||
	     event->line == CTR_POWER_LINE_DISCONNECTED)) {
		return;
	}

	/* The moment of the change on fPort 3; the report below carries the state on fPort 2 */
	if (g_app_config.mode == APP_CONFIG_MODE_LRW) {
		int ret = app_lrw_power_send_event(event);
		if (ret) {
			LOG_ERR("Call `app_lrw_power_send_event` failed: %d", ret);
		}
	}
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

	/*
	 * `ctr_power` already filters on `report-connected`/`report-disconnected` before
	 * invoking this callback, so no further gating is needed here.
	 */
	send_with_rate_limit();
}
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

#if defined(FEATURE_SUBSYSTEM_LRW)

void app_handler_lrw(enum ctr_lrw_event event, union ctr_lrw_event_data *data, void *param)
{
	int ret;

	switch (event) {
	case CTR_LRW_EVENT_FAILURE:
		LOG_INF("Event `CTR_LRW_EVENT_FAILURE`");
		ret = ctr_lrw_start(NULL);
		if (ret) {
			LOG_ERR("Call `ctr_lrw_start` failed: %d", ret);
		}
		break;
	case CTR_LRW_EVENT_START_OK:
		LOG_INF("Event `CTR_LRW_EVENT_START_OK`");
		app_lrw_cmd_started();
		ret = ctr_lrw_join(NULL);
		if (ret) {
			LOG_ERR("Call `ctr_lrw_join` failed: %d", ret);
		}
		break;
	case CTR_LRW_EVENT_START_ERR:
		LOG_INF("Event `CTR_LRW_EVENT_START_ERR`");
		break;
	case CTR_LRW_EVENT_JOIN_OK:
		LOG_INF("Event `CTR_LRW_EVENT_JOIN_OK`");
		app_lrw_cmd_joined();
		break;
	case CTR_LRW_EVENT_JOIN_ERR:
		LOG_INF("Event `CTR_LRW_EVENT_JOIN_ERR`");
		break;
	case CTR_LRW_EVENT_SEND_OK:
		LOG_INF("Event `CTR_LRW_EVENT_SEND_OK`");
#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		app_lrw_series_on_send(data->send_ok.corr_id, true);
#endif
		break;
	case CTR_LRW_EVENT_SEND_ERR:
		LOG_INF("Event `CTR_LRW_EVENT_SEND_ERR`");
#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		app_lrw_series_on_send(data->send_err.corr_id, false);
#endif
		break;
	case CTR_LRW_EVENT_RECV:
		LOG_INF("Event `CTR_LRW_EVENT_RECV`");
		app_lrw_cmd_recv(data->recv.port, data->recv.buf, data->recv.len);
		break;
	default:
		LOG_WRN("Unknown event: %d", event);
	}
}

#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

#if defined(FEATURE_SUBSYSTEM_BUTTON)

static void app_load_timer_handler(struct k_timer *timer)
{
	ctr_led_set(CTR_LED_CHANNEL_LOAD, 0);
}

K_TIMER_DEFINE(app_load_timer, app_load_timer_handler, NULL);

static void enable_outputs(void)
{
	int ret;

	/* Without an output module there is nothing to switch */
	if (!app_output_is_available()) {
		return;
	}

	/* Through app_output, so the output state it keeps for the status uplink stays right */
	ret = app_output_set(APP_OUTPUT_MASK, APP_OUTPUT_MASK);
	if (ret) {
		LOG_ERR("Call `app_output_set` failed: %d", ret);
	}
}

void app_handler_ctr_button(enum ctr_button_channel chan, enum ctr_button_event ev, int val,
			    void *user_data)
{
	int ret;

	if (chan != CTR_BUTTON_CHANNEL_INT) {
		return;
	}

	if (ev == CTR_BUTTON_EVENT_CLICK) {
		for (int i = 0; i < val; i++) {
			ret = ctr_led_set(CTR_LED_CHANNEL_Y, true);
			if (ret) {
				LOG_ERR("Call `ctr_led_set` failed: %d", ret);
				return;
			}

			k_sleep(K_MSEC(50));
			ret = ctr_led_set(CTR_LED_CHANNEL_Y, false);
			if (ret) {
				LOG_ERR("Call `ctr_led_set` failed: %d", ret);
				return;
			}

			k_sleep(K_MSEC(200));
		}

		switch (val) {
		case 1:
			app_work_send();
			break;
		case 2:
			app_work_poll();
			break;
		case 3:
			app_work_sample();
			app_work_aggreg();
			app_work_send();
			break;
		case 4:
			sys_reboot(SYS_REBOOT_COLD);
			break;
		case 5:
			ret = ctr_led_set(CTR_LED_CHANNEL_LOAD, 1);
			if (ret) {
				LOG_ERR("Call `ctr_led_set` failed: %d", ret);
				return;
			}
			k_timer_start(&app_load_timer, K_MINUTES(2), K_FOREVER);
			break;
		case 6:
			enable_outputs();
			break;
		}
	}
}

#endif /* defined(FEATURE_SUBSYSTEM_BUTTON) */

void app_handler_cloud_event(enum ctr_cloud_event event, union ctr_cloud_event_data *data,
			     void *param)
{
	if (event != CTR_CLOUD_EVENT_RECV) {
		return;
	}

	LOG_HEXDUMP_INF(data->recv.buf, data->recv.len, "Received:");

	if (data->recv.len < 8) {
		LOG_ERR("Missing encoder hash");
		return;
	}

#if defined(FEATURE_HARDWARE_CHESTER_X4_B) || defined(FEATURE_HARDWARE_CHESTER_X9_A) ||            \
	defined(FEATURE_HARDWARE_CHESTER_X9_B)
	int ret;
	uint8_t *buf = (uint8_t *)data->recv.buf + 8;
	size_t len = data->recv.len - 8;

	ZCBOR_STATE_D(zs, 1, buf, len, 1, 0);

	struct app_cbor_received received;

	ret = app_cbor_decode(zs, &received);
	if (ret) {
		LOG_ERR("Call `app_cbor_decode` failed: %d", ret);
		return;
	}

	LOG_INF("Decode ok");
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) || defined(FEATURE_HARDRWARE_CHESTER_X9_A) ||     \
	  defined(FEATURE_HARDWARE_CHESTER_X9_B) */

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x4_b));

	if (!device_is_ready(dev)) {
		LOG_ERR("Device not ready");
		return;
	}

	if (received.has_output_1_state) {
		LOG_DBG("Received output_1_state: %d", received.output_1_state);
		if (received.output_1_state < 0 || received.output_1_state > 2) {
			LOG_ERR("Invalid output_1_state value");
			return;
		}
		ret = ctr_x4_set_output(dev, CTR_X4_OUTPUT_1, received.output_1_state);
	}

	if (received.has_output_2_state) {
		LOG_DBG("Received output_2_state: %d", received.output_2_state);
		if (received.output_2_state < 0 || received.output_2_state > 2) {
			LOG_ERR("Invalid output_2_state value");
			return;
		}
		ret = ctr_x4_set_output(dev, CTR_X4_OUTPUT_2, received.output_2_state);
	}

	if (received.has_output_3_state) {
		LOG_DBG("Received output_3_state: %d", received.output_3_state);
		if (received.output_3_state < 0 || received.output_3_state > 2) {
			LOG_ERR("Invalid output_3_state value");
			return;
		}
		ret = ctr_x4_set_output(dev, CTR_X4_OUTPUT_3, received.output_3_state);
	}

	if (received.has_output_4_state) {
		LOG_DBG("Received output_4_state: %d", received.output_4_state);
		if (received.output_4_state < 0 || received.output_4_state > 2) {
			LOG_ERR("Invalid output_3_state value");
			return;
		}
		ret = ctr_x4_set_output(dev, CTR_X4_OUTPUT_4, received.output_4_state);
	}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

#if defined(FEATURE_HARDWARE_CHESTER_X9_A)
	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x9_a));
#elif defined(FEATURE_HARDWARE_CHESTER_X9_B)
	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x9_b));
#endif /* defined(FEATURE_HARDWARE_CHESTER_X9_A) */

#if defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B)
	if (received.has_output_1_state) {
		LOG_DBG("Received output_1_state: %d", received.output_1_state);
		if (received.output_1_state < 0 || received.output_1_state > 2) {
			LOG_ERR("Invalid output_1_state value");
			return;
		}
		ret = ctr_x9_set_output(dev, CTR_X9_OUTPUT_1, received.output_1_state);
	}

	if (received.has_output_2_state) {
		LOG_DBG("Received output_2_state: %d", received.output_2_state);
		if (received.output_2_state < 0 || received.output_2_state > 2) {
			LOG_ERR("Invalid output_2_state value");
			return;
		}
		ret = ctr_x9_set_output(dev, CTR_X9_OUTPUT_2, received.output_2_state);
	}

	if (received.has_output_3_state) {
		LOG_DBG("Received output_3_state: %d", received.output_3_state);
		if (received.output_3_state < 0 || received.output_3_state > 2) {
			LOG_ERR("Invalid output_3_state value");
			return;
		}
		ret = ctr_x9_set_output(dev, CTR_X9_OUTPUT_3, received.output_3_state);
	}

	if (received.has_output_4_state) {
		LOG_DBG("Received output_4_state: %d", received.output_4_state);
		if (received.output_4_state < 0 || received.output_4_state > 2) {
			LOG_ERR("Invalid output_4_state value");
			return;
		}
		ret = ctr_x9_set_output(dev, CTR_X9_OUTPUT_4, received.output_4_state);
	}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B) */
}
