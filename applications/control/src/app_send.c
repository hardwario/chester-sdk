/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_cbor.h"
#include "app_codec.h"
#include "app_config.h"
#include "app_data.h"
#include "app_lrw.h"
#include "app_lrw_series.h"
#include "app_lrw_trigger.h"
#include "app_send.h"
#include "feature.h"

/* CHESTER includes */
#include <math.h>
#include <chester/ctr_buf.h>
#include <chester/ctr_cloud.h>
#include <chester/ctr_rtc.h>

#include <chester/ctr_lrw.h>

/* Zephyr includes */
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>

#include <zcbor_common.h>
#include <zcbor_decode.h>
#include <zcbor_encode.h>

/* Standard includes */
#include <stddef.h>
#include <stdint.h>

LOG_MODULE_REGISTER(app_send, LOG_LEVEL_DBG);

int app_send(void)
{
	int ret;

	switch (g_app_config.mode) {

	case APP_CONFIG_MODE_NONE:
		LOG_WRN("Application mode is set to none. Not sending data.");
		break;

#if defined(FEATURE_SUBSYSTEM_LRW)
	case APP_CONFIG_MODE_LRW:

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		/* Drain trigger events on fPort 3 first — events are priority over
		 * the periodic summary. Cap at 10 packets per cycle to bound the work. */
		for (int drained = 0;
		     drained < 10 && app_data_trigger_pending() > 0; drained++) {
			if (app_lrw_trigger_send() != 0) {
				break; /* v1: events were consumed; abort cycle */
			}
		}

		/* Completed counter series blocks; a failure keeps them for the next cycle */
		ret = app_lrw_series_send();
		if (ret) {
			LOG_ERR("Call `app_lrw_series_send` failed: %d", ret);
		}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

		CTR_BUF_DEFINE_STATIC(lrw_buf, 51);
		/* Second uplink, used only when the report does not fit one frame. */
		CTR_BUF_DEFINE_STATIC(lrw_buf_b, 51);

		ret = app_lrw_encode(&lrw_buf, &lrw_buf_b);
		if (ret) {
			LOG_ERR("Call `app_lrw_encode` failed: %d", ret);
			return ret;
		}

		struct ctr_lrw_send_opts lrw_opts = CTR_LRW_SEND_OPTS_DEFAULTS;
		ret = ctr_lrw_send(&lrw_opts, ctr_buf_get_mem(&lrw_buf), ctr_buf_get_used(&lrw_buf),
				   NULL);
		if (ret) {
			LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
			return ret;
		}

		if (ctr_buf_get_used(&lrw_buf_b)) {
			ret = ctr_lrw_send(&lrw_opts, ctr_buf_get_mem(&lrw_buf_b),
					   ctr_buf_get_used(&lrw_buf_b), NULL);
			if (ret) {
				LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
				return ret;
			}
		}
		break;
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */

#if defined(FEATURE_SUBSYSTEM_CLOUD)
	case APP_CONFIG_MODE_LTE: {
		CTR_BUF_DEFINE_STATIC(buf, 8 * 1024);

		ctr_buf_reset(&buf);

		ZCBOR_STATE_E(zs, 8, ctr_buf_get_mem(&buf), ctr_buf_get_free(&buf), 1);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		/* Snapshot trigger ring counts so we can commit them only on a
		 * successful ctr_cloud_send. k_mutex is re-entrant — encode
		 * re-acquires/releases inside the outer lock. */
		int pre_count[APP_DATA_NUM_CHANNELS];
		app_data_lock();
		app_data_trigger_snapshot_unlocked(pre_count);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

		ret = app_cbor_encode(zs);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		app_data_unlock();
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

		if (ret) {
			LOG_ERR("Call `app_cbor_encode` failed: %d", ret);
			return ret;
		}

		size_t len = zs[0].payload_mut - ctr_buf_get_mem(&buf);

		ret = ctr_buf_seek(&buf, len);
		if (ret) {
			LOG_ERR("Call `ctr_buf_seek` failed: %d", ret);
			return ret;
		}

		ret = ctr_cloud_send(ctr_buf_get_mem(&buf), ctr_buf_get_used(&buf));
		if (ret) {
			LOG_ERR("Call `ctr_cloud_send` failed: %d", ret);
			/* Events stay in the ring; next send re-encodes them. */
			return ret;
		}

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
		app_data_trigger_commit_snapshot(pre_count);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

		break;
	}
#endif /* defined(FEATURE_SUBSYSTEM_CLOUD) */
	}

	return 0;
}
