/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* CHESTER includes */
#include <chester/drivers/ctr_x16.h>

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

/* Standard includes */
#include <errno.h>
#include <stdint.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_DBG);

/*
 * Example measurement block: the +VIN voltage and the uptime. The real layout is agreed with
 * the host (HPS.261005.01, Data Model).
 */
static void publish(const struct device *dev)
{
	uint8_t buf[6];
	int vin_voltage_mv = 0;

	int ret = ctr_x16_get_vin_voltage(dev, &vin_voltage_mv);
	if (ret && ret != -ERANGE) {
		LOG_ERR("Call `ctr_x16_get_vin_voltage` failed: %d", ret);
	} else {
		LOG_INF("+VIN voltage: %d mV", vin_voltage_mv);
	}

	sys_put_le16(MIN(MAX(vin_voltage_mv, 0), UINT16_MAX), &buf[0]);
	sys_put_le32(k_uptime_get() / MSEC_PER_SEC, &buf[2]);

	ret = ctr_x16_set_measurements(dev, buf, sizeof(buf));
	if (ret) {
		LOG_ERR("Call `ctr_x16_set_measurements` failed: %d", ret);
		k_oops();
	}
}

static void meas_request_cb(const struct device *dev, void *user_data)
{
	LOG_INF("Measurement requested by the host");

	publish(dev);
}

int main(void)
{
	int ret;

	LOG_INF("Build time: " __DATE__ " " __TIME__);

	/* The enabled CHESTER-X16, slot A or B (one per CHESTER) */
	static const struct device *dev = DEVICE_DT_GET_ONE(hardwario_ctr_x16);

	if (!device_is_ready(dev)) {
		LOG_ERR("Device not ready");
		k_oops();
	}

	ret = ctr_x16_set_meas_request_cb(dev, meas_request_cb, NULL);
	if (ret) {
		LOG_ERR("Call `ctr_x16_set_meas_request_cb` failed: %d", ret);
		k_oops();
	}

	for (;;) {
		LOG_INF("Alive");

		publish(dev);

		struct ctr_x16_status status;
		ret = ctr_x16_get_status(dev, &status);
		if (!ret) {
			LOG_INF("Bridge %s, %u transactions",
				status.bridge_awake ? "awake" : "asleep", status.transactions);
		}

		k_sleep(K_SECONDS(30));
	}

	return 0;
}
