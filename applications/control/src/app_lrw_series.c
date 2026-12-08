/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "feature.h"

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_HARDWARE_CHESTER_X0_A)

#include "app_config.h"
#include "app_data.h"
#include "app_lrw_series.h"

/* CHESTER includes */
#include <chester/ctr_buf.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_rtc.h>

/* Zephyr includes */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LOG_MODULE_REGISTER(app_lrw_series, LOG_LEVEL_DBG);

/*
 * Counter series packet on fPort 3 (shares the port with the trigger event packet,
 * told apart by header bit 2). One block is `n = interval-report / counter-interval-aggreg`
 * aggregation windows; the windows are fixed, only the uplink time carries jitter.
 *
 *   u8   header        bit1 = timestamps are unix seconds (RTC synced)
 *                      bit2 = counter series packet (always set here)
 *                      bit3 = deltas are u16 (else u8)
 *   u32  ts_base       end of the first window of the block (device seconds)
 *   u32  ts_now        device time when the packet was encoded (same time domain)
 *   u16  aggreg_s      window length in seconds
 *   u8   n             windows per channel
 *   u8   channel_mask  bit i = channel i+1 present in this packet
 *   per set bit, ascending:
 *     u32  value       counter at the end of the last window
 *     n×   delta       pulses per window (u8 or u16 LE, saturated)
 *
 * A block whose channels do not fit one 51 B frame is split by channel into several
 * packets with the same ts_base. Without RTC sync the receiver maps device time to
 * wall time as `rx_time - (ts_now - ts)`.
 */

#define SERIES_FPORT          3
#define SERIES_MTU            51
#define SERIES_HDR_LEN        13
#define SERIES_CH_FIXED_LEN   4
#define SERIES_MAX_BLOCKS     4
/* Packets handed to ctr_lrw per cycle; its send queue (16 items, non-blocking put) is shared
 * with trigger, status and periodic packets, so catch-up leaves room for them */
#define SERIES_MAX_PACKETS    8
/* In-flight blocks whose result never came (e.g. modem reset) are given up after this */
#define SERIES_INFLIGHT_TIMEOUT_MS (15 * 60 * 1000)

#define SERIES_HEADER_BIT_TIME_SYNC BIT(1)
#define SERIES_HEADER_BIT_SERIES    BIT(2)
#define SERIES_HEADER_BIT_U16       BIT(3)

/* A block handed to ctr_lrw, waiting for the result of its packets (confirmed uplinks) */
struct series_inflight {
	/* Correlation id of every packet of the block; ids are global to ctr_lrw and other
	 * packets may be interleaved, so they are matched exactly, never as a range */
	int corr[APP_DATA_NUM_CHANNELS];
	int pkt_count;
	/* bit p = packet p completed */
	uint32_t done;
	int n;
	uint8_t channels;
	/* Timestamp the channel must have when this block is the oldest, else it shifted */
	int64_t ts_first[APP_DATA_NUM_CHANNELS];
};

static struct series_inflight m_inflight[SERIES_MAX_BLOCKS];
static int m_inflight_count;
static int64_t m_inflight_since;
static K_MUTEX_DEFINE(m_inflight_lock);

static int send_packet(uint8_t header, uint32_t ts_base, uint32_t ts_now, int n, uint8_t mask,
		       const uint32_t *values, uint16_t deltas[][APP_DATA_COUNTER_MAX_MEASUREMENTS],
		       int *corr_id)
{
	int ret = 0;

	CTR_BUF_DEFINE_STATIC(buf, SERIES_MTU);
	ctr_buf_reset(&buf);

	ret |= ctr_buf_append_u8(&buf, header);
	ret |= ctr_buf_append_u32_le(&buf, ts_base);
	ret |= ctr_buf_append_u32_le(&buf, ts_now);
	ret |= ctr_buf_append_u16_le(&buf, g_app_config.counter_interval_aggreg);
	ret |= ctr_buf_append_u8(&buf, n);
	ret |= ctr_buf_append_u8(&buf, mask);

	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		if (!(mask & BIT(i))) {
			continue;
		}

		ret |= ctr_buf_append_u32_le(&buf, values[i]);

		for (int k = 0; k < n; k++) {
			if (header & SERIES_HEADER_BIT_U16) {
				ret |= ctr_buf_append_u16_le(&buf, deltas[i][k]);
			} else {
				ret |= ctr_buf_append_u8(&buf, deltas[i][k]);
			}
		}
	}

	if (ret) {
		LOG_ERR("Series packet does not fit %d B", SERIES_MTU);
		return -E2BIG;
	}

	struct ctr_lrw_send_opts opts = CTR_LRW_SEND_OPTS_DEFAULTS;
	opts.port = SERIES_FPORT;
	/* Confirmed only on request: an ACK for every packet would use up the gateway's
	 * downlink duty cycle. Unconfirmed packets complete when the modem transmitted them. */
	opts.confirmed = g_app_config.counter_series_confirmed;

	LOG_INF("Sending fPort %d series packet: mask 0x%02x, %d window(s), %zu bytes", opts.port,
		mask, n, ctr_buf_get_used(&buf));

	ret = ctr_lrw_send(&opts, ctr_buf_get_mem(&buf), ctr_buf_get_used(&buf), corr_id);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
		return ret;
	}

	return 0;
}

/* Sends the complete block starting at window `offset` (0 = oldest) without consuming it;
 * the block is consumed when all its packets are acknowledged (app_lrw_series_on_send).
 * Returns 1 when a block was handed over, 0 when there is none. */
static int send_block(int n, int offset, struct series_inflight *fl, int *budget)
{
	int ret;

	static uint16_t deltas[APP_DATA_NUM_CHANNELS][APP_DATA_COUNTER_MAX_MEASUREMENTS];
	uint32_t values[APP_DATA_NUM_CHANNELS] = {0};
	int64_t ts_block[APP_DATA_NUM_CHANNELS] = {0};
	uint8_t channels = 0;
	bool wide = false;
	int64_t ts_base = 0;

	app_data_lock();

	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_counter *c = g_app_data.counter[i];
		if (!c) {
			continue;
		}

		/* All counter channels share the aggregation timer; wait for every one */
		if (c->measurement_count < offset + n) {
			app_data_unlock();
			return 0;
		}

		int64_t ts_off = c->timestamp +
				 (int64_t)offset * g_app_config.counter_interval_aggreg;

		if (!channels) {
			ts_base = ts_off;
		}

		channels |= BIT(i);
		ts_block[i] = ts_off;
		values[i] = MIN(c->measurements[offset + n - 1].value, UINT32_MAX);

		for (int k = 0; k < n; k++) {
			uint64_t d = c->measurements[offset + k].delta;
			deltas[i][k] = MIN(d, UINT16_MAX);
			if (d > UINT8_MAX) {
				wide = true;
			}
		}
	}

	app_data_unlock();

	if (!channels) {
		return 0;
	}

	int ch_len = SERIES_CH_FIXED_LEN + n * (wide ? 2 : 1);
	int per_packet = (SERIES_MTU - SERIES_HDR_LEN) / ch_len;
	if (per_packet < 1) {
		LOG_ERR("One channel of %d window(s) does not fit %d B; lower interval-report or "
			"raise counter-interval-aggreg",
			n, SERIES_MTU);
		return -E2BIG;
	}

	int ch_count = 0;
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		ch_count += (channels & BIT(i)) ? 1 : 0;
	}

	int pkt_needed = (ch_count + per_packet - 1) / per_packet;
	if (pkt_needed > *budget) {
		/* Only whole blocks: a partly queued block would go again anyway */
		return 0;
	}

	uint8_t header = SERIES_HEADER_BIT_SERIES;
	header |= ctr_rtc_is_synced() ? SERIES_HEADER_BIT_TIME_SYNC : 0;
	header |= wide ? SERIES_HEADER_BIT_U16 : 0;

	int64_t ts_now;
	ret = ctr_rtc_get_ts(&ts_now);
	if (ret) {
		LOG_ERR("Call `ctr_rtc_get_ts` failed: %d", ret);
		return ret;
	}

	/* Split by channel; every part carries the same block header */
	fl->pkt_count = 0;
	fl->done = 0;
	uint8_t mask = 0;
	int in_packet = 0;

	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		if (!(channels & BIT(i))) {
			continue;
		}

		mask |= BIT(i);
		in_packet++;

		if (in_packet == per_packet || !(channels & ~BIT_MASK(i + 1))) {
			/* A failed part leaves the block unregistered; the parts already queued
			 * complete unmatched and the whole block goes again next cycle */
			ret = send_packet(header, ts_base, ts_now, n, mask, values, deltas,
					  &fl->corr[fl->pkt_count]);
			if (ret) {
				return ret;
			}
			fl->pkt_count++;
			(*budget)--;
			mask = 0;
			in_packet = 0;
		}
	}

	fl->n = n;
	fl->channels = channels;
	memcpy(fl->ts_first, ts_block, sizeof(fl->ts_first));

	return 1;
}

int app_lrw_series_send(void)
{
	if (!g_app_config.counter_series) {
		return 0;
	}

	int n = g_app_config.interval_report / g_app_config.counter_interval_aggreg;
	if (n < 1 || n > APP_DATA_COUNTER_MAX_MEASUREMENTS || n > UINT8_MAX) {
		LOG_ERR("Invalid series length %d (interval-report / counter-interval-aggreg)", n);
		return -EINVAL;
	}

	k_mutex_lock(&m_inflight_lock, K_FOREVER);

	if (m_inflight_count) {
		if (k_uptime_get() - m_inflight_since < SERIES_INFLIGHT_TIMEOUT_MS) {
			LOG_INF("%d block(s) still waiting for acknowledgement", m_inflight_count);
			k_mutex_unlock(&m_inflight_lock);
			return 0;
		}

		LOG_WRN("No result for %d block(s); sending them again", m_inflight_count);
		m_inflight_count = 0;
	}

	/* Catch up after failed uplinks, bounded per cycle. Blocks stay in the buffer until
	 * acknowledged, so every cycle starts again at the oldest one. */
	int ret = 0;
	int budget = SERIES_MAX_PACKETS;

	for (int blocks = 0; blocks < SERIES_MAX_BLOCKS; blocks++) {
		ret = send_block(n, blocks * n, &m_inflight[m_inflight_count], &budget);
		if (ret <= 0) {
			break;
		}

		m_inflight_count++;
	}

	if (m_inflight_count) {
		m_inflight_since = k_uptime_get();
	}

	k_mutex_unlock(&m_inflight_lock);

	return ret < 0 ? ret : 0;
}

void app_lrw_series_on_send(int corr_id, bool ok)
{
	k_mutex_lock(&m_inflight_lock, K_FOREVER);

	int idx = -1;
	int pkt = -1;
	for (int b = 0; b < m_inflight_count && idx < 0; b++) {
		for (int p = 0; p < m_inflight[b].pkt_count; p++) {
			if (m_inflight[b].corr[p] == corr_id) {
				idx = b;
				pkt = p;
				break;
			}
		}
	}

	if (idx < 0) {
		/* Not a series packet (trigger, status, ...) or a block given up already */
		k_mutex_unlock(&m_inflight_lock);
		return;
	}

	if (!ok) {
		/* Keep this and the newer blocks in the buffer; they go again next cycle */
		LOG_WRN("Series packet failed (correlation id: %d); blocks kept for next cycle",
			corr_id);
		m_inflight_count = 0;
		k_mutex_unlock(&m_inflight_lock);
		return;
	}

	m_inflight[idx].done |= BIT(pkt);

	/* Consume from the oldest block only, so the buffer offsets of the others hold */
	while (m_inflight_count &&
	       m_inflight[0].done == BIT_MASK(m_inflight[0].pkt_count)) {
		struct series_inflight *fl = &m_inflight[0];

		app_data_lock();

		for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
			struct app_data_counter *c = g_app_data.counter[i];
			/* A window dropped on overflow meanwhile shifts the timestamp; such a
			 * channel is left as it is */
			if (c && (fl->channels & BIT(i)) && c->timestamp == fl->ts_first[i]) {
				app_data_counter_consume_unlocked(c, fl->n);
			}
		}

		app_data_unlock();

		LOG_INF("Series block completed and consumed");

		m_inflight_count--;
		memmove(&m_inflight[0], &m_inflight[1], m_inflight_count * sizeof(m_inflight[0]));
	}

	k_mutex_unlock(&m_inflight_lock);
}

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_HARDWARE_CHESTER_X0_A */
