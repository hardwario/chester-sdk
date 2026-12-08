/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* Counter totalizers survive a reboot: they are kept in a small LittleFS file.
 *
 * A save is rate limited to one per APP_TOTALIZER_SAVE_INTERVAL_MS. With slow
 * pulses (less than one per interval) every pulse is saved immediately; with
 * faster pulses the value is saved at most once per interval, so a power loss
 * loses at most the pulses of the last interval. */

#include "feature.h"
#include "app_data.h"
#include "app_totalizer.h"

/* Zephyr includes */
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/crc.h>

/* Standard includes */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LOG_MODULE_REGISTER(app_totalizer, LOG_LEVEL_INF);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

#define APP_TOTALIZER_SAVE_INTERVAL_MS 60000
#define APP_TOTALIZER_PATH	       "/lfs1/totalizer"
#define APP_TOTALIZER_PATH_TMP	       "/lfs1/totalizer.tmp"
#define APP_TOTALIZER_MAGIC	       0x544f5431 /* "TOT1" */

struct app_totalizer_file {
	uint32_t magic;
	uint64_t values[APP_DATA_NUM_CHANNELS];
	uint32_t crc;
} __packed;

static int64_t m_last_save_ms = -APP_TOTALIZER_SAVE_INTERVAL_MS;

static uint32_t file_crc(const struct app_totalizer_file *f)
{
	return crc32_ieee((const uint8_t *)f, offsetof(struct app_totalizer_file, crc));
}

static int write_file(const struct app_totalizer_file *f)
{
	int ret;
	struct fs_file_t file;

	fs_file_t_init(&file);

	/* Write a temporary file and rename it, so a power loss mid-write never
	 * leaves a torn totalizer file behind */
	ret = fs_open(&file, APP_TOTALIZER_PATH_TMP, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		LOG_ERR("Call `fs_open` failed: %d", ret);
		return ret;
	}

	ssize_t n = fs_write(&file, f, sizeof(*f));

	ret = fs_close(&file);
	if (n != sizeof(*f)) {
		LOG_ERR("Call `fs_write` failed: %d", (int)n);
		return n < 0 ? (int)n : -EIO;
	}
	if (ret) {
		LOG_ERR("Call `fs_close` failed: %d", ret);
		return ret;
	}

	ret = fs_rename(APP_TOTALIZER_PATH_TMP, APP_TOTALIZER_PATH);
	if (ret) {
		LOG_ERR("Call `fs_rename` failed: %d", ret);
		return ret;
	}

	return 0;
}

static void save(void)
{
	struct app_totalizer_file f = {.magic = APP_TOTALIZER_MAGIC};
	bool any = false;

	app_data_lock();
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		if (g_app_data.counter[i]) {
			f.values[i] = g_app_data.counter[i]->value;
			any = true;
		}
	}
	app_data_unlock();

	if (!any) {
		return;
	}

	f.crc = file_crc(&f);

	m_last_save_ms = k_uptime_get();

	if (!write_file(&f)) {
		LOG_DBG("Totalizers saved");
	}
}

static void save_work_handler(struct k_work *work)
{
	save();
}

static K_WORK_DELAYABLE_DEFINE(m_save_work, save_work_handler);

int app_totalizer_restore(void)
{
	int ret;
	struct fs_file_t file;
	struct app_totalizer_file f;

	fs_file_t_init(&file);

	ret = fs_open(&file, APP_TOTALIZER_PATH, FS_O_READ);
	if (ret == -ENOENT) {
		LOG_INF("No stored totalizers");
		return 0;
	} else if (ret) {
		LOG_ERR("Call `fs_open` failed: %d", ret);
		return ret;
	}

	ssize_t n = fs_read(&file, &f, sizeof(f));

	fs_close(&file);

	if (n != sizeof(f) || f.magic != APP_TOTALIZER_MAGIC || f.crc != file_crc(&f)) {
		LOG_WRN("Stored totalizers invalid, ignoring");
		return 0;
	}

	app_data_lock();
	for (int i = 0; i < APP_DATA_NUM_CHANNELS; i++) {
		struct app_data_counter *c = g_app_data.counter[i];

		if (c) {
			/* Pulses counted before restore (none expected) stay on top */
			c->value += f.values[i];
			c->last_value += f.values[i];
			LOG_INF("Channel %d totalizer restored: %llu", i + 1, c->value);
		}
	}
	app_data_unlock();

	return 0;
}

void app_totalizer_notify(void)
{
	int64_t due = m_last_save_ms + APP_TOTALIZER_SAVE_INTERVAL_MS;
	int64_t now = k_uptime_get();

	/* k_work_schedule keeps an already pending deadline, so a burst of pulses
	 * collapses into a single save at the end of the interval */
	k_work_schedule(&m_save_work, now >= due ? K_NO_WAIT : K_MSEC(due - now));
}

void app_totalizer_save_now(void)
{
	k_work_reschedule(&m_save_work, K_NO_WAIT);
}

#else

int app_totalizer_restore(void)
{
	return 0;
}

void app_totalizer_notify(void)
{
}

void app_totalizer_save_now(void)
{
}

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */
