/*
 * Copyright (c) 2023 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* CHESTER includes */
#include <chester/ctr_w1.h>

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/w1.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

/* Standard includes */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

LOG_MODULE_REGISTER(ctr_w1_shell, CONFIG_CTR_W1_LOG_LEVEL);

/*
 * Every enabled 1-Wire master the board describes: the on-board DS2484 and, with a
 * CHESTER-X1 shield, each DS2482-800 channel. A channel is named after its bridge as well,
 * since its own node name (`ch@0`) does not say which module it belongs to.
 */
struct master {
	const struct device *dev;
	const char *name;
	/* CHESTER-X1 terminal number, 0 if the channel is not on an X1. */
	int port;
};

/*
 * CHESTER-X1 does not wire its terminals in chip-channel order: ports 1..4 are ch@3, ch@2,
 * ch@1, ch@0 and ports 5..8 are ch@4..ch@7.
 */
#define X1_PORT(ch) ((ch) < 4 ? 4 - (ch) : (ch) + 1)

#define IS_X1_CHANNEL(node)                                                                        \
	(DT_SAME_NODE(DT_PARENT(node), DT_NODELABEL(ctr_x1_a)) ||                                  \
	 DT_SAME_NODE(DT_PARENT(node), DT_NODELABEL(ctr_x1_b)))

#define DS2484_ENTRY(node) {.dev = DEVICE_DT_GET(node), .name = DT_NODE_FULL_NAME(node)},

#define DS2482_800_CHANNEL_ENTRY(node)                                                             \
	{.dev = DEVICE_DT_GET(node),                                                               \
	 .name = DT_NODE_FULL_NAME(DT_PARENT(node)) "/" DT_NODE_FULL_NAME(node),                   \
	 .port = IS_X1_CHANNEL(node) ? X1_PORT(DT_REG_ADDR(node)) : 0},

static const struct master m_masters[] = {
	DT_FOREACH_STATUS_OKAY(maxim_ds2484, DS2484_ENTRY)
		DT_FOREACH_STATUS_OKAY(maxim_ds2482_800_channel, DS2482_800_CHANNEL_ENTRY)};

struct scan_shell_data {
	const struct shell *shell;
	int count;
};

static const char *family_name(uint8_t family)
{
	switch (family) {
	case 0x19:
		return "DS28E17 (machine/weight probe, soil sensor)";
	case 0x28:
		return "DS18B20 (thermometer)";
	default:
		return "unknown";
	}
}

static int scan_callback(struct w1_rom rom, void *user_data)
{
	struct scan_shell_data *data = user_data;

	data->count++;

	uint64_t serial = sys_get_le48(rom.serial);

	shell_print(data->shell, "  [%d] family: 0x%02x %s  serial: 0x%012llx  rom: 0x%016llx",
		    data->count, rom.family, family_name(rom.family), (unsigned long long)serial,
		    (unsigned long long)w1_rom_to_uint64(&rom));

	return 0;
}

static int scan_master(const struct shell *shell, const struct master *master)
{
	int ret;

	if (master->port) {
		shell_print(shell, "%s (X1 port %d):", master->name, master->port);
	} else {
		shell_print(shell, "%s:", master->name);
	}

	if (!device_is_ready(master->dev)) {
		shell_print(shell, "  not ready (module not fitted?)");
		return -ENODEV;
	}

	struct ctr_w1 w1;

	ret = ctr_w1_acquire(&w1, master->dev);
	if (ret) {
		LOG_ERR("Call `ctr_w1_acquire` failed (%s): %d", master->name, ret);
		shell_print(shell, "  acquire failed: %d", ret);
		return ret;
	}

	struct scan_shell_data data = {
		.shell = shell,
		.count = 0,
	};

	ret = ctr_w1_scan(&w1, master->dev, scan_callback, &data);
	if (ret) {
		LOG_ERR("Call `ctr_w1_scan` failed (%s): %d", master->name, ret);
		shell_print(shell, "  scan failed: %d", ret);
		ctr_w1_release(&w1, master->dev);
		return ret;
	}

	ret = ctr_w1_release(&w1, master->dev);
	if (ret) {
		LOG_ERR("Call `ctr_w1_release` failed (%s): %d", master->name, ret);
		shell_print(shell, "  release failed: %d", ret);
		return ret;
	}

	shell_print(shell, "  found %d device(s)", data.count);

	return 0;
}

static int cmd_w1_scan(const struct shell *shell, size_t argc, char **argv)
{
	int ret;
	int res = 0;

	/* A master that fails is reported and skipped; the others are still scanned. */
	for (size_t i = 0; i < ARRAY_SIZE(m_masters); i++) {
		ret = scan_master(shell, &m_masters[i]);
		if (ret) {
			res = res ? res : ret;
		}
	}

	if (res) {
		shell_error(shell, "command failed");
		return res;
	}

	shell_print(shell, "command succeeded");

	return 0;
}

static int print_help(const struct shell *shell, size_t argc, char **argv)
{
	if (argc > 1) {
		shell_error(shell, "command not found: %s", argv[1]);
		shell_help(shell);
		return -EINVAL;
	}

	shell_help(shell);

	return 0;
}

/* clang-format off */

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_w1,

	SHELL_CMD_ARG(scan, NULL,
	              "Scan every 1-Wire bus for devices.",
	              cmd_w1_scan, 1, 0),

	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(w1, &sub_w1, "1-Wire commands.", print_help);

/* clang-format on */
