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
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

/* Standard includes */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LOG_MODULE_DECLARE(ctr_x16, CONFIG_CTR_X16_LOG_LEVEL);

/* One CHESTER-X16 per CHESTER: NULL for a slot whose node is not enabled */
static const struct device *m_dev_a = DEVICE_DT_GET_OR_NULL(DT_NODELABEL(ctr_x16_a));
static const struct device *m_dev_b = DEVICE_DT_GET_OR_NULL(DT_NODELABEL(ctr_x16_b));

static const struct device *get_dev(const struct shell *shell)
{
	const struct device *dev = m_dev_a ? m_dev_a : m_dev_b;

	if (!dev || !device_is_ready(dev)) {
		shell_error(shell, "CHESTER-X16 not enabled or not ready");
		return NULL;
	}

	return dev;
}

static const char *power_source_str(enum ctr_x16_power_source power_source)
{
	switch (power_source) {
	case CTR_X16_POWER_SOURCE_BATTERY:
		return "battery";
	case CTR_X16_POWER_SOURCE_VIN:
		return "+VIN";
	default:
		return "unknown";
	}
}

static int cmd_status(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	struct ctr_x16_status status;
	ret = ctr_x16_get_status(dev, &status);
	if (ret) {
		LOG_ERR("Call `ctr_x16_get_status` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "power source: %s", power_source_str(status.power_source));
	shell_print(shell, "vin voltage: %d millivolts", status.vin_voltage_mv);
	shell_print(shell, "bridge: %s", status.bridge_awake ? "awake" : "asleep");
	shell_print(shell, "s1 (wake on bus): %s",
		    status.wake_on_bus ? "closed" : "not seen closed");
	shell_print(shell, "sleep timeout: %d milliseconds", status.sleep_timeout_ms);
	shell_print(shell, "transactions: %u", status.transactions);

	if (status.last_transaction_age_ms < 0) {
		shell_print(shell, "last transaction: none");
	} else {
		shell_print(shell, "last transaction: %lld milliseconds ago",
			    status.last_transaction_age_ms);
	}

	shell_print(shell, "error flags: 0x%04x", status.error_flags);

	return 0;
}

static int cmd_measure(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	int vin_voltage_mv;
	ret = ctr_x16_get_vin_voltage(dev, &vin_voltage_mv);
	if (ret == -ERANGE) {
		shell_warn(shell, "vin voltage: >= %d millivolts (above the measurement range)",
			   vin_voltage_mv);
		return 0;
	}

	if (ret) {
		LOG_ERR("Call `ctr_x16_get_vin_voltage` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "vin voltage: %d millivolts", vin_voltage_mv);

	return 0;
}

static int cmd_wake(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	ret = ctr_x16_wake(dev);
	if (ret == -ENOTSUP) {
		shell_error(shell, "s1 closed: only the host's bus wakes the bridge");
		return ret;
	}

	if (ret) {
		LOG_ERR("Call `ctr_x16_wake` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

static int cmd_sleep(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	ret = ctr_x16_sleep(dev);
	if (ret) {
		LOG_ERR("Call `ctr_x16_sleep` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

static int cmd_map(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	static uint8_t map[CTR_X16_MAP_SIZE];
	ret = ctr_x16_get_map(dev, map, sizeof(map));
	if (ret) {
		LOG_ERR("Call `ctr_x16_get_map` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	/* Identity, status, measurements and the used part of the command block */
	shell_hexdump(shell, map, CTR_X16_REG_MEAS_REQUEST + 1);

	return 0;
}

static int cmd_publish(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell);
	if (!dev) {
		return -ENODEV;
	}

	uint8_t buf[CTR_X16_MEAS_DATA_MAX];
	size_t len = hex2bin(argv[1], strlen(argv[1]), buf, sizeof(buf));
	if (!len && strlen(argv[1])) {
		shell_error(shell, "invalid data (use up to %d bytes in hex)",
			    CTR_X16_MEAS_DATA_MAX);
		return -EINVAL;
	}

	ret = ctr_x16_set_measurements(dev, buf, len);
	if (ret) {
		LOG_ERR("Call `ctr_x16_set_measurements` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

/* clang-format off */

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_x16,

	SHELL_CMD_ARG(status, NULL, "Show the state of the module and the bridge.",
		      cmd_status, 1, 0),
	SHELL_CMD_ARG(measure, NULL, "Measure the +VIN voltage.",
		      cmd_measure, 1, 0),
	SHELL_CMD_ARG(wake, NULL, "Wake the bridge (WAKEUP pulse).",
		      cmd_wake, 1, 0),
	SHELL_CMD_ARG(sleep, NULL, "Put the bridge to sleep (SLEEP pulse).",
		      cmd_sleep, 1, 0),
	SHELL_CMD_ARG(map, NULL, "Dump the register map as the host reads it.",
		      cmd_map, 1, 0),
	SHELL_CMD_ARG(publish, NULL, "Publish measurement data: publish <hex>.",
		      cmd_publish, 2, 0),

	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(x16, &sub_x16, "CHESTER-X16 commands.", NULL);

/* clang-format on */
