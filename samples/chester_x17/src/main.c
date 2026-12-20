/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* CHESTER includes */
#include <chester/drivers/ctr_x17.h>

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_DBG);

static void measure(const struct device *dev)
{
	int vin_voltage_mv;
	int ret = ctr_x17_get_vin_voltage(dev, &vin_voltage_mv);
	if (ret == -ERANGE) {
		LOG_WRN("VIN (behind the input diode): >= %d mV (above the measurement range)",
			vin_voltage_mv);
	} else if (ret) {
		/* The outputs work without the ADC: keep going */
		LOG_ERR("Call `ctr_x17_get_vin_voltage` failed: %d", ret);
	} else {
		LOG_INF("VIN (behind the input diode): %d mV", vin_voltage_mv);
	}
}

static void set_output(const struct device *dev, enum ctr_x17_output output, bool is_on)
{
	int ret = ctr_x17_set_output(dev, output, is_on);
	if (ret) {
		LOG_ERR("Call `ctr_x17_set_output` failed: %d", ret);
		k_oops();
	}
}

int main(void)
{
	LOG_INF("Build time: " __DATE__ " " __TIME__);

	static const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(ctr_x17_a));

	if (!device_is_ready(dev)) {
		LOG_ERR("Device not ready");
		k_oops();
	}

	for (;;) {
		LOG_INF("Alive");

		measure(dev);

		LOG_INF("5 V on");
		set_output(dev, CTR_X17_OUTPUT_5V, true);
		k_sleep(K_SECONDS(5));

		LOG_INF("12 V on");
		set_output(dev, CTR_X17_OUTPUT_12V, true);
		k_sleep(K_SECONDS(5));

		LOG_INF("12 V off");
		set_output(dev, CTR_X17_OUTPUT_12V, false);
		k_sleep(K_SECONDS(5));

		LOG_INF("5 V off");
		set_output(dev, CTR_X17_OUTPUT_5V, false);
		k_sleep(K_SECONDS(5));
	}

	return 0;
}
