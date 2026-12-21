/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "drv_sdm630mct.h"
#include "drv_interface.h"
#include "../app_modbus.h"

#include <chester/ctr_rtc.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

LOG_MODULE_REGISTER(drv_sdm630mct, LOG_LEVEL_DBG);

/* SDM630MCT input register addresses (FC04, Float32, most significant register first).
 * Every value takes two registers; the meter refuses a read of an odd register count.
 */
#define REG_VOLTAGE_L1   0x0000 /* V */
#define REG_VOLTAGE_L2   0x0002 /* V */
#define REG_VOLTAGE_L3   0x0004 /* V */
#define REG_CURRENT_L1   0x0006 /* A */
#define REG_CURRENT_L2   0x0008 /* A */
#define REG_CURRENT_L3   0x000A /* A */
#define REG_POWER_L1     0x000C /* W */
#define REG_POWER_L2     0x000E /* W */
#define REG_POWER_L3     0x0010 /* W */
#define REG_PF_L1        0x001E /* PF, sign = direction of the current */
#define REG_PF_L2        0x0020 /* PF */
#define REG_PF_L3        0x0022 /* PF */
#define REG_POWER        0x0034 /* W, total system power */
#define REG_APPARENT     0x0038 /* VA, total system volt amps */
#define REG_REACTIVE     0x003C /* VAr, total system VAr */
#define REG_PF           0x003E /* PF, total system power factor */
#define REG_FREQUENCY    0x0046 /* Hz */
#define REG_ENERGY_IN    0x0048 /* kWh, total import */
#define REG_ENERGY_OUT   0x004A /* kWh, total export */

/* The meter gives powers in W / VA / VAr; the application reports kW / kVA / kvar like the
 * other meters. Float registers are not scaled by app_device_read_regs, so the powers are
 * divided after the read (the divisor in the table is not applied to float registers).
 */
#define W_PER_KW 1000.0f

/* clang-format off */
static const struct app_device_reg m_regs[] = {
	APP_DEVICE_REG(struct app_data_sdm630mct, voltage_l1, REG_VOLTAGE_L1, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, voltage_l2, REG_VOLTAGE_L2, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, voltage_l3, REG_VOLTAGE_L3, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, current_l1, REG_CURRENT_L1, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, current_l2, REG_CURRENT_L2, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, current_l3, REG_CURRENT_L3, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_l1, REG_POWER_L1, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_l2, REG_POWER_L2, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_l3, REG_POWER_L3, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_factor_l1, REG_PF_L1, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_factor_l2, REG_PF_L2, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_factor_l3, REG_PF_L3, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power, REG_POWER, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_apparent, REG_APPARENT, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_reactive, REG_REACTIVE, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, power_factor, REG_PF, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, frequency, REG_FREQUENCY, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, energy_in, REG_ENERGY_IN, APP_MODBUS_FLOAT_HI, 1.0f),
	APP_DEVICE_REG(struct app_data_sdm630mct, energy_out, REG_ENERGY_OUT, APP_MODBUS_FLOAT_HI, 1.0f),
};
/* clang-format on */

static int init(struct app_driver_slot *slot)
{
	struct app_data_sdm630mct *data = slot->ctx;

	LOG_INF("Initializing SDM630MCT driver");
	data->valid = false;
	data->error_count = 0;
	return 0;
}

static int sample(struct app_driver_slot *slot)
{
	struct app_data_sdm630mct *data = slot->ctx;
	struct app_data_sdm630mct values = *data;
	int ret;

	LOG_INF("Sampling SDM630MCT at address %d", slot->addr);

	ret = app_modbus_acquire();
	if (ret) {
		LOG_ERR("Failed to enable Modbus: %d", ret);
		data->error_count++;
		return ret;
	}

	/* All values are read; the data is updated only if every read succeeded */
	ret = app_device_read_regs(slot->addr, APP_MODBUS_FC_INPUT, m_regs, ARRAY_SIZE(m_regs),
				   &values, false);

	app_modbus_release();

	if (ret) {
		data->valid = false;
		data->error_count++;
		LOG_WRN("SDM630MCT: read errors");
		return -EIO;
	}

	values.power_l1 /= W_PER_KW;
	values.power_l2 /= W_PER_KW;
	values.power_l3 /= W_PER_KW;
	values.power /= W_PER_KW;
	values.power_apparent /= W_PER_KW;
	values.power_reactive /= W_PER_KW;

	values.valid = true;
	values.last_sample = k_uptime_get_32();
	values.error_count = 0;
	*data = values;

	int64_t ts;
	ctr_rtc_get_ts(&ts);

	struct sdm630mct_sample rec = {
		.timestamp = ts,
		.power = data->power,
		.power_apparent = data->power_apparent,
		.power_reactive = data->power_reactive,
		.power_factor = data->power_factor,
		.frequency = data->frequency,
		.energy_in = data->energy_in,
		.energy_out = data->energy_out,
		.voltage_l1 = data->voltage_l1,
		.voltage_l2 = data->voltage_l2,
		.voltage_l3 = data->voltage_l3,
		.current_l1 = data->current_l1,
		.current_l2 = data->current_l2,
		.current_l3 = data->current_l3,
		.power_l1 = data->power_l1,
		.power_l2 = data->power_l2,
		.power_l3 = data->power_l3,
		.power_factor_l1 = data->power_factor_l1,
		.power_factor_l2 = data->power_factor_l2,
		.power_factor_l3 = data->power_factor_l3,
	};

	app_driver_rec_push(slot, &rec);

	LOG_INF("SDM630MCT: P=%.4f kW, E_in=%.1f kWh, E_out=%.1f kWh", (double)data->power,
		(double)data->energy_in, (double)data->energy_out);

	return 0;
}

static int cmd_sample(const struct shell *shell, size_t argc, char **argv)
{
	if (argc < 2) {
		shell_error(shell, "Usage: device sdm630mct sample <addr>");
		return -EINVAL;
	}

	uint8_t addr = (uint8_t)strtol(argv[1], NULL, 0);
	if (addr < 1 || addr > 247) {
		shell_error(shell, "Invalid address (1-247)");
		return -EINVAL;
	}

	int ret = app_device_probe_sample(shell, &sdm630mct_driver, addr);
	if (ret) {
		shell_error(shell, "Sampling failed: %d", ret);
		return ret;
	}

	return 0;
}

static int cmd_config(const struct shell *shell, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(shell, "SDM630MCT: address, baud rate, parity and CT ratio are set on the meter");
	shell_print(shell, "Meter defaults: address 1, 9600 baud, no parity, 1 stop bit");
	shell_print(shell, "Set the address in the device configuration: app config device-N");
	shell_print(shell, "Set the matching serial settings: app config serial-baudrate,");
	shell_print(shell, "app config serial-parity");
	return 0;
}

static const struct shell_static_entry sdm630mct_subcmds[] = {
	SHELL_CMD_ARG(sample, NULL, "Read and print values <addr> (1-247).", cmd_sample, 2, 0),
	SHELL_CMD_ARG(config, NULL, "Print how to set the meter address and serial settings.",
		      cmd_config, 1, 0),
	SHELL_SUBCMD_SET_END};

const union shell_cmd_entry sdm630mct_shell_cmds = {
	.entry = sdm630mct_subcmds
};

static void print_data(const struct shell *shell, struct app_driver_slot *slot)
{
	const struct app_data_sdm630mct *data = slot->ctx;

	app_device_print_header(shell, slot, "SDM630MCT");
	shell_print(shell, "  voltage_l1:      %.1f V", (double)data->voltage_l1);
	shell_print(shell, "  voltage_l2:      %.1f V", (double)data->voltage_l2);
	shell_print(shell, "  voltage_l3:      %.1f V", (double)data->voltage_l3);
	shell_print(shell, "  current_l1:      %.3f A", (double)data->current_l1);
	shell_print(shell, "  current_l2:      %.3f A", (double)data->current_l2);
	shell_print(shell, "  current_l3:      %.3f A", (double)data->current_l3);
	shell_print(shell, "  frequency:       %.2f Hz", (double)data->frequency);
	shell_print(shell, "  power:           %.4f kW", (double)data->power);
	shell_print(shell, "  power_l1:        %.4f kW", (double)data->power_l1);
	shell_print(shell, "  power_l2:        %.4f kW", (double)data->power_l2);
	shell_print(shell, "  power_l3:        %.4f kW", (double)data->power_l3);
	shell_print(shell, "  power_apparent:  %.4f kVA", (double)data->power_apparent);
	shell_print(shell, "  power_reactive:  %.4f kvar", (double)data->power_reactive);
	shell_print(shell, "  power_factor:    %.3f", (double)data->power_factor);
	shell_print(shell, "  power_factor_l1: %.3f", (double)data->power_factor_l1);
	shell_print(shell, "  power_factor_l2: %.3f", (double)data->power_factor_l2);
	shell_print(shell, "  power_factor_l3: %.3f", (double)data->power_factor_l3);
	shell_print(shell, "  energy_in:       %.3f kWh", (double)data->energy_in);
	shell_print(shell, "  energy_out:      %.3f kWh", (double)data->energy_out);
}

const struct app_device_driver sdm630mct_driver = {
	.name = "sdm630mct",
	.type = APP_DEVICE_TYPE_SDM630MCT,
	.transport = APP_DEVICE_TRANSPORT_MODBUS,
	.ctx_size = sizeof(struct app_data_sdm630mct),
	.rec_size = sizeof(struct sdm630mct_sample),
	.init = init,
	.sample = sample,
	.print_data = print_data,
};

const struct app_data_sdm630mct *sdm630mct_get_data(const struct app_driver_slot *slot)
{
	return slot->ctx;
}
