/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "app_output.h"
#include "feature.h"

/* CHESTER includes */
#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
#include <chester/drivers/ctr_x4.h>
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

#if defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B)
#include <chester/drivers/ctr_x9.h>
#endif /* defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B) */

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

LOG_MODULE_REGISTER(app_output, LOG_LEVEL_DBG);

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
static const struct device *m_dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x4_b));
#elif defined(FEATURE_HARDWARE_CHESTER_X9_A)
static const struct device *m_dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x9_a));
#elif defined(FEATURE_HARDWARE_CHESTER_X9_B)
static const struct device *m_dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x9_b));
#else
/* No output module in this variant: every call fails with -ENOTSUP */
static const struct device *m_dev;
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

static K_MUTEX_DEFINE(m_lock);
static uint8_t m_states;
/* Uptime in ms when the pulse of each output ends, 0 = no pulse */
static int64_t m_pulse_end[APP_OUTPUT_COUNT];
static app_output_pulse_done_cb m_pulse_done_cb;

static void pulse_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(m_pulse_work, pulse_work_handler);

/* Called with m_lock held */
static int write_output(int index, bool is_on)
{
	int ret;

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
	ret = ctr_x4_set_output(m_dev, (enum ctr_x4_output)(CTR_X4_OUTPUT_1 + index), is_on);
#elif defined(FEATURE_HARDWARE_CHESTER_X9_A) || defined(FEATURE_HARDWARE_CHESTER_X9_B)
	ret = ctr_x9_set_output(m_dev, (enum ctr_x9_output)(CTR_X9_OUTPUT_1 + index), is_on);
#else
	ret = -ENOTSUP;
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

	if (ret) {
		LOG_ERR("Setting output %d failed: %d", index + 1, ret);
		return ret;
	}

	WRITE_BIT(m_states, index, is_on);

	LOG_INF("Output %d: %s", index + 1, is_on ? "on" : "off");

	return 0;
}

/* Switches off the outputs whose pulse has ended and runs again at the next end. Being the
 * only timer, a pulse that was stopped or restarted meanwhile needs no cancelling. */
static void pulse_work_handler(struct k_work *work)
{
	uint8_t ended = 0;
	int64_t next = 0;

	k_mutex_lock(&m_lock, K_FOREVER);

	int64_t now = k_uptime_get();

	for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
		if (m_pulse_end[i] && m_pulse_end[i] <= now) {
			if (write_output(i, false)) {
				/* Try again in a second (write_output logged the failure) */
				m_pulse_end[i] = now + 1000;
			} else {
				m_pulse_end[i] = 0;
				ended |= BIT(i);
			}
		}

		if (m_pulse_end[i] && (!next || m_pulse_end[i] < next)) {
			next = m_pulse_end[i];
		}
	}

	if (next) {
		k_work_reschedule(&m_pulse_work, K_MSEC(next - now));
	}

	app_output_pulse_done_cb done_cb = m_pulse_done_cb;

	k_mutex_unlock(&m_lock);

	if (ended && done_cb != NULL) {
		done_cb(ended);
	}
}

static int check_args(uint8_t mask)
{
	if (m_dev == NULL) {
		return -ENOTSUP;
	}

	if (mask == 0 || (mask & ~APP_OUTPUT_MASK)) {
		return -EINVAL;
	}

	if (!device_is_ready(m_dev)) {
		LOG_ERR("Device not ready");
		return -ENODEV;
	}

	return 0;
}

bool app_output_is_available(void)
{
	return m_dev != NULL;
}

int app_output_set(uint8_t mask, uint8_t states)
{
	int ret = check_args(mask);
	if (ret) {
		return ret;
	}

	k_mutex_lock(&m_lock, K_FOREVER);

	for (int i = 0; i < APP_OUTPUT_COUNT && !ret; i++) {
		if (mask & BIT(i)) {
			/* A failed write leaves a running pulse in charge of the output */
			ret = write_output(i, (states & BIT(i)) != 0);
			if (!ret) {
				m_pulse_end[i] = 0;
			}
		}
	}

	k_mutex_unlock(&m_lock);

	return ret;
}

int app_output_toggle(uint8_t mask)
{
	int ret = check_args(mask);
	if (ret) {
		return ret;
	}

	k_mutex_lock(&m_lock, K_FOREVER);

	for (int i = 0; i < APP_OUTPUT_COUNT && !ret; i++) {
		if (mask & BIT(i)) {
			ret = write_output(i, !(m_states & BIT(i)));
			if (!ret) {
				m_pulse_end[i] = 0;
			}
		}
	}

	k_mutex_unlock(&m_lock);

	return ret;
}

int app_output_pulse(uint8_t mask, uint8_t seconds, app_output_pulse_done_cb done_cb)
{
	int ret = check_args(mask);
	if (ret) {
		return ret;
	}

	if (seconds == 0) {
		return -EINVAL;
	}

	k_mutex_lock(&m_lock, K_FOREVER);

	m_pulse_done_cb = done_cb;

	for (int i = 0; i < APP_OUTPUT_COUNT && !ret; i++) {
		if (mask & BIT(i)) {
			ret = write_output(i, true);
			if (!ret) {
				m_pulse_end[i] = k_uptime_get() + (int64_t)seconds * 1000;
			}
		}
	}

	/* Let the timer pick the next end */
	k_work_reschedule(&m_pulse_work, K_NO_WAIT);

	k_mutex_unlock(&m_lock);

	return ret;
}

int app_output_reapply(void)
{
	if (m_dev == NULL) {
		return -ENOTSUP;
	}

	if (!device_is_ready(m_dev)) {
		return -ENODEV;
	}

	int ret = 0;

	k_mutex_lock(&m_lock, K_FOREVER);

	/* Running pulses stay in charge of their outputs and end as planned */
	for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
		int err = write_output(i, (m_states & BIT(i)) != 0);

		if (err && !ret) {
			ret = err;
		}
	}

	k_mutex_unlock(&m_lock);

	return ret;
}

void app_output_get(uint8_t *states, uint8_t *pulsing)
{
	k_mutex_lock(&m_lock, K_FOREVER);

	*states = m_states;
	*pulsing = 0;

	for (int i = 0; i < APP_OUTPUT_COUNT; i++) {
		if (m_pulse_end[i]) {
			*pulsing |= BIT(i);
		}
	}

	k_mutex_unlock(&m_lock);
}
