/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "feature.h"

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_SUBSYSTEM_POWER)

#include "app_lrw_power.h"

/* CHESTER includes */
#include <chester/ctr_buf.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_power.h>
#include <chester/ctr_rtc.h>

/* Zephyr includes */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

/* Standard includes */
#include <errno.h>
#include <stdint.h>

LOG_MODULE_REGISTER(app_lrw_power, LOG_LEVEL_DBG);

/*
 * Power line event packet on fPort 3 (shares the port with the trigger event and counter
 * series packets, told apart by header bit 4). Sent once per line change, unconfirmed:
 *
 *   u8   header        bit1 = timestamp is unix seconds (RTC synced), else device seconds
 *                      bit4 = power line event packet (always set here)
 *   u32  timestamp     time of the change
 *   u8   line          0 = unknown, 1 = disconnected, 2 = connected (enum ctr_power_line)
 *   u16  line_voltage  external supply voltage in mV, 0xFFFF = unknown
 */

#define POWER_FPORT                3
#define POWER_HEADER_BIT_TIME_SYNC BIT(1)
#define POWER_HEADER_BIT_POWER     BIT(4)

int app_lrw_power_send_event(const struct ctr_power_event *event)
{
	int ret;

	/* Line voltage from the public 5-byte external block: u16 line_voltage first */
	CTR_BUF_DEFINE_STATIC(ext, 5);
	ctr_buf_reset(&ext);
	ret = ctr_power_lrw_encode_external(&ext);
	if (ret) {
		LOG_ERR("Call `ctr_power_lrw_encode_external` failed: %d", ret);
		return ret;
	}
	uint16_t line_mv = sys_get_le16(ctr_buf_get_mem(&ext));

	uint8_t header = POWER_HEADER_BIT_POWER;
	int64_t ts = event->timestamp;

	if (ts && ctr_rtc_is_synced()) {
		header |= POWER_HEADER_BIT_TIME_SYNC;
	} else {
		/* No wall time in the event: device time now, sent right away */
		ret = ctr_rtc_get_ts(&ts);
		if (ret) {
			LOG_ERR("Call `ctr_rtc_get_ts` failed: %d", ret);
			return ret;
		}
		header |= ctr_rtc_is_synced() ? POWER_HEADER_BIT_TIME_SYNC : 0;
	}

	CTR_BUF_DEFINE_STATIC(buf, 8);
	ctr_buf_reset(&buf);

	ret = 0;
	ret |= ctr_buf_append_u8(&buf, header);
	ret |= ctr_buf_append_u32_le(&buf, (uint32_t)ts);
	ret |= ctr_buf_append_u8(&buf, (uint8_t)event->line);
	ret |= ctr_buf_append_u16_le(&buf, line_mv);
	if (ret) {
		LOG_ERR("Call `ctr_buf_append` failed");
		return -EFAULT;
	}

	struct ctr_lrw_send_opts opts = CTR_LRW_SEND_OPTS_DEFAULTS;
	opts.port = POWER_FPORT;

	LOG_INF("Sending fPort %d power line event: line %d, %u mV", opts.port, (int)event->line,
		line_mv);

	ret = ctr_lrw_send(&opts, ctr_buf_get_mem(&buf), ctr_buf_get_used(&buf), NULL);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
		return ret;
	}

	return 0;
}

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_SUBSYSTEM_POWER */
