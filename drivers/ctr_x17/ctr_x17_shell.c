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
#include <zephyr/shell/shell.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

LOG_MODULE_DECLARE(ctr_x17, CONFIG_CTR_X17_LOG_LEVEL);

/* NULL for a slot whose node is not enabled */
static const struct device *m_dev_a = DEVICE_DT_GET_OR_NULL(DT_NODELABEL(ctr_x17_a));
static const struct device *m_dev_b = DEVICE_DT_GET_OR_NULL(DT_NODELABEL(ctr_x17_b));

/* The slot is the last optional argument; without it the first enabled slot is used */
static const struct device *get_dev(const struct shell *shell, size_t argc, char **argv,
				    size_t slot_arg)
{
	const struct device *dev;

	if (argc > slot_arg) {
		if (strcmp(argv[slot_arg], "a") == 0) {
			dev = m_dev_a;
		} else if (strcmp(argv[slot_arg], "b") == 0) {
			dev = m_dev_b;
		} else {
			shell_error(shell, "invalid slot (use a or b)");
			return NULL;
		}
	} else {
		dev = m_dev_a ? m_dev_a : m_dev_b;
	}

	if (!dev || !device_is_ready(dev)) {
		shell_error(shell, "CHESTER-X17 not enabled or not ready in this slot");
		return NULL;
	}

	return dev;
}

static int parse_output(const char *s, enum ctr_x17_output *output)
{
	if (strcmp(s, "5v") == 0) {
		*output = CTR_X17_OUTPUT_5V;
	} else if (strcmp(s, "12v") == 0) {
		*output = CTR_X17_OUTPUT_12V;
	} else {
		return -EINVAL;
	}

	return 0;
}

static const char *vin_state_str(enum ctr_x17_vin_state state)
{
	switch (state) {
	case CTR_X17_VIN_STATE_NO_LINE:
		return "no line";
	case CTR_X17_VIN_STATE_UNRELIABLE:
		return "unreliable (no valid line)";
	case CTR_X17_VIN_STATE_VALID:
		return "valid";
	case CTR_X17_VIN_STATE_OVERVOLTAGE:
		return "over-voltage (outside the module rating)";
	default:
		return "unknown";
	}
}

static int cmd_output(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	enum ctr_x17_output output;
	if (parse_output(argv[1], &output)) {
		shell_error(shell, "invalid output (use 5v or 12v)");
		shell_help(shell);
		return -EINVAL;
	}

	bool is_on;
	if (strcmp(argv[2], "on") == 0) {
		is_on = true;
	} else if (strcmp(argv[2], "off") == 0) {
		is_on = false;
	} else {
		shell_error(shell, "invalid state (use on or off)");
		shell_help(shell);
		return -EINVAL;
	}

	const struct device *dev = get_dev(shell, argc, argv, 3);
	if (!dev) {
		return -ENODEV;
	}

	ret = ctr_x17_set_output(dev, output, is_on);
	if (ret) {
		LOG_ERR("Call `ctr_x17_set_output` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

static int cmd_status(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell, argc, argv, 1);
	if (!dev) {
		return -ENODEV;
	}

	bool is_on_5v;
	ret = ctr_x17_get_output(dev, CTR_X17_OUTPUT_5V, &is_on_5v);
	if (ret) {
		shell_error(shell, "command failed");
		return ret;
	}

	bool is_on_12v;
	ret = ctr_x17_get_output(dev, CTR_X17_OUTPUT_12V, &is_on_12v);
	if (ret) {
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "output 5v: %s", is_on_5v ? "on" : "off");
	shell_print(shell, "output 12v: %s", is_on_12v ? "on" : "off");

	return 0;
}

static int cmd_measure(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	const struct device *dev = get_dev(shell, argc, argv, 1);
	if (!dev) {
		return -ENODEV;
	}

	int vin_voltage_mv;
	enum ctr_x17_vin_state state;
	ret = ctr_x17_get_vin_voltage(dev, &vin_voltage_mv, &state);
	if (ret) {
		LOG_ERR("Call `ctr_x17_get_vin_voltage` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "vin state: %s", vin_state_str(state));

	if (state == CTR_X17_VIN_STATE_VALID || state == CTR_X17_VIN_STATE_OVERVOLTAGE) {
		shell_print(shell, "vin voltage: %s%d millivolts (behind the input diode)",
			    vin_voltage_mv >= CTR_X17_VIN_FULL_SCALE_MV ? ">= " : "",
			    vin_voltage_mv);
	} else {
		shell_print(shell, "vin reading: %d millivolts (not a line voltage)",
			    vin_voltage_mv);
	}

	return 0;
}

/* clang-format off */

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_x17,

	SHELL_CMD_ARG(output, NULL, "Switch an output: output <5v|12v> <on|off> [a|b].",
		      cmd_output, 3, 1),
	SHELL_CMD_ARG(status, NULL, "Show the requested state of the outputs: status [a|b].",
		      cmd_status, 1, 1),
	SHELL_CMD_ARG(measure, NULL,
		      "Measure VIN (input voltage behind the input diode): measure [a|b].",
		      cmd_measure, 1, 1),

	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(x17, &sub_x17, "CHESTER-X17 commands.", NULL);

/* clang-format on */
