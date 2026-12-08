/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "feature.h"

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_HARDWARE_CHESTER_X0_A)

#include "app_config.h"
#include "app_data.h"
#include "app_lrw_trigger.h"

/* CHESTER includes */
#include <chester/ctr_buf.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_rtc.h>

/* Zephyr includes */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

/* Standard includes */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LOG_MODULE_REGISTER(app_lrw_trigger, LOG_LEVEL_DBG);

#define LRW_TRIGGER_FPORT                3
#define LRW_TRIGGER_HEADER_BIT_EVT       BIT(0)
#define LRW_TRIGGER_HEADER_BIT_TIME_SYNC BIT(1) /* timestamp_base is unix sec; 0 = uptime sec */
#define LRW_TRIGGER_OFFSET_MAX_MS        0xFFFFFF /* u24 */

struct merged_event {
	int64_t ts_ms;
	uint8_t ch_idx;   /* 0..7 for wire format */
	uint8_t ev_type;  /* 0=inactive, 1=active */
	uint8_t src_ch;   /* g_app_data.trigger[] index */
};

static enum app_config_channel_mode channel_mode_of(int ch_idx)
{
	switch (ch_idx) {
	case 0: return g_app_config.channel_mode_1;
	case 1: return g_app_config.channel_mode_2;
	case 2: return g_app_config.channel_mode_3;
	case 3: return g_app_config.channel_mode_4;
#if defined(FEATURE_HARDWARE_CHESTER_X0_B)
	case 4: return g_app_config.channel_mode_5;
	case 5: return g_app_config.channel_mode_6;
	case 6: return g_app_config.channel_mode_7;
	case 7: return g_app_config.channel_mode_8;
#endif
	default: return APP_CONFIG_CHANNEL_MODE_DISABLED;
	}
}

int app_lrw_trigger_send(void)
{
	int ret;

	struct merged_event merged[LRW_TRIGGER_MAX_EVENTS];
	int n = 0;
	uint8_t trigger_channel_mask = 0;
	uint8_t trigger_states = 0;
	uint16_t cursor[APP_DATA_NUM_CHANNELS];   /* per-channel read index */
	uint16_t remaining[APP_DATA_NUM_CHANNELS]; /* per-channel events left to read */
	int consumed[APP_DATA_NUM_CHANNELS] = {0};
	uint32_t timestamp_base = 0;
	int64_t base_ms = 0;

	app_data_lock();

	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		cursor[i] = t ? app_data_trigger_tail(t) : 0;
		remaining[i] = t ? t->count : 0;

		if (channel_mode_of(i) == APP_CONFIG_CHANNEL_MODE_TRIGGER) {
			trigger_channel_mask |= BIT(i);
			if (t && t->trigger_active) {
				trigger_states |= BIT(i);
			}
		}
	}

	/* K-way merge over the ring's live region of each trigger channel. */
	while (n < LRW_TRIGGER_MAX_EVENTS) {
		int pick = -1;
		int64_t pick_ts = 0;

		for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
			struct app_data_trigger *t = g_app_data.trigger[i];
			if (!t || remaining[i] == 0) {
				continue;
			}
			if (channel_mode_of(i) != APP_CONFIG_CHANNEL_MODE_TRIGGER) {
				continue;
			}
			int64_t ts = t->base_ms + (int64_t)t->events[cursor[i]].offset_ms;
			if (pick < 0 || ts < pick_ts) {
				pick = i;
				pick_ts = ts;
			}
		}

		if (pick < 0) {
			break;
		}

		struct app_data_trigger *t = g_app_data.trigger[pick];
		struct app_data_trigger_event *ev = &t->events[cursor[pick]];
		int64_t ev_ts_ms = t->base_ms + (int64_t)ev->offset_ms;

		if (n == 0) {
			/* Truncate to seconds for the wire base; offsets carry ms. */
			timestamp_base = (uint32_t)(ev_ts_ms / 1000);
			base_ms = (int64_t)timestamp_base * 1000;
		}

		int64_t off_ms = ev_ts_ms - base_ms;
		if (off_ms < 0 || off_ms > LRW_TRIGGER_OFFSET_MAX_MS) {
			/* Out of u24 ms range — leave this and following events for
			 * the next packet; their tails stay un-consumed. */
			break;
		}

		merged[n].ts_ms = ev_ts_ms;
		merged[n].ch_idx = (uint8_t)pick;
		merged[n].ev_type = ev->is_active ? 1 : 0;
		merged[n].src_ch = (uint8_t)pick;
		n++;

		cursor[pick] = (cursor[pick] + 1) % APP_DATA_MAX_TRIGGER_EVENTS;
		remaining[pick]--;
		consumed[pick]++;
	}

	app_data_unlock();

	if (n == 0) {
		return 0;
	}

	CTR_BUF_DEFINE_STATIC(buf, 51);
	ctr_buf_reset(&buf);

	uint8_t header = LRW_TRIGGER_HEADER_BIT_EVT;
	if (ctr_rtc_is_synced()) {
		header |= LRW_TRIGGER_HEADER_BIT_TIME_SYNC;
	}
	ret = ctr_buf_append_u8(&buf, header);
	if (ret) {
		LOG_ERR("Call `ctr_buf_append_u8` (header) failed: %d", ret);
		return ret;
	}
	ret = ctr_buf_append_u32_le(&buf, timestamp_base);
	if (ret) {
		LOG_ERR("Call `ctr_buf_append_u32_le` (timestamp_base) failed: %d", ret);
		return ret;
	}
	ret = ctr_buf_append_u8(&buf, trigger_channel_mask);
	if (ret) {
		return ret;
	}
	ret = ctr_buf_append_u8(&buf, trigger_states);
	if (ret) {
		return ret;
	}
	ret = ctr_buf_append_u8(&buf, (uint8_t)n);
	if (ret) {
		return ret;
	}

	for (int i = 0; i < n; i++) {
		uint32_t off_ms = (uint32_t)(merged[i].ts_ms - base_ms);
		/* u24 little-endian */
		ret = ctr_buf_append_u8(&buf, (uint8_t)(off_ms & 0xff));
		if (ret) {
			return ret;
		}
		ret = ctr_buf_append_u8(&buf, (uint8_t)((off_ms >> 8) & 0xff));
		if (ret) {
			return ret;
		}
		ret = ctr_buf_append_u8(&buf, (uint8_t)((off_ms >> 16) & 0xff));
		if (ret) {
			return ret;
		}
		uint8_t packed = ((merged[i].ch_idx & 0x0f) << 4) | (merged[i].ev_type & 0x0f);
		ret = ctr_buf_append_u8(&buf, packed);
		if (ret) {
			return ret;
		}
	}

	struct ctr_lrw_send_opts opts = CTR_LRW_SEND_OPTS_DEFAULTS;
	opts.port = LRW_TRIGGER_FPORT;

	LOG_INF("Sending fPort %d event packet: %d event(s), %zu bytes", opts.port, n,
		ctr_buf_get_used(&buf));

	ret = ctr_lrw_send(&opts, ctr_buf_get_mem(&buf), ctr_buf_get_used(&buf), NULL);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
		/* Events stay in the ring; the next flush re-encodes them.
		 * Drop-oldest in the edge callback bounds growth at CAP. */
		return ret;
	}

	/* Send succeeded — advance tails by consumed[i]. New edges that may
	 * have raced in between unlock and now are not reflected in consumed[]
	 * so they stay live in the ring. */
	app_data_lock();
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_trigger *t = g_app_data.trigger[i];
		if (t) {
			app_data_trigger_commit(t, consumed[i]);
		}
	}
	app_data_unlock();

	return 0;
}

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_HARDWARE_CHESTER_X0_A */
