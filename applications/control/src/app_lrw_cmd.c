/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/*
 * LoRaWAN downlink commands for the outputs, and the status uplink that answers them.
 *
 * Needs `lrw config class C`: ctr_lrw receives downlinks only in Class C (see
 * struct ctr_lrw_data_recv).
 *
 * Commands (downlink on fPort 4; bit 0 of mask and states = output 1):
 *
 *   01 <mask> <states>    set: each output in mask takes its bit of states
 *   02 <mask>             toggle the outputs in mask
 *   03 <mask> <seconds>   pulse: outputs in mask on for 1 to 255 s, then off
 *   10                    status request
 *
 * Downlinks on other ports are ignored, so no other user of the downlink channel can
 * switch the outputs. An output outside the mask is never touched. A set or toggle stops a
 * pulse running on the same output. Every command that arrives is answered with a status
 * uplink, a malformed one too (reason "rejected"), and the end of a pulse sends one more.
 * The status is built when the command runs. ctr_lrw sends one message at a time (8 s apart,
 * 30 s between retries), so after a burst of commands a status can go out well after its
 * command; byte 6 tells which command it answers. A command is dropped without a status when
 * its queue (8) is full, and ctr_lrw drops a status after 3 failed tries (2 when too long, 1
 * when not joined or on a modem error) or when its send queue is full.
 *
 * With `app config lrw-report status` the status also replaces the regular report: it goes
 * out as the heartbeat every interval-report, after the first join (boot) and after every
 * rejoin (heartbeat), on an input change (event-report-delay after the first change), and
 * when the 24 V supply of CHESTER-X4 is lost or comes back. In ABP there is no join: the
 * first modem start stands in for it (boot status; later restarts send nothing). Input
 * change and power statuses together are limited to event-report-rate per hour; changes over
 * the limit wait for the next status. Input change, boot, power and fail-safe statuses are
 * confirmed uplinks, the others unconfirmed. trigger-report-active/-inactive have no effect
 * then, and the sensor and counter data of the regular report are not sent (other report
 * triggers such as the button send a heartbeat). No status goes out before the first join:
 * the boot status then reports the inputs, the supply and a tripped fail-safe as they are.
 * (In regular mode a status queued before the join, e.g. a fail-safe one, goes out after it.)
 *
 * Power, whatever lrw-report is: when the 24 V line is lost while the device runs in Class C,
 * it switches to Class A (ctr_lrw then switches the modem UART off between messages, so no
 * downlinks arrive) and back to Class C when the line returns; the outputs, dead without the
 * 24 V, are then written again from their last state. The line events come from CHESTER-X4
 * itself, whatever `power config report-connected` / `report-disconnected` say.
 *
 * Fail-safe (`app config failsafe-timeout`, 0 = off): when no accepted output command (set,
 * toggle, pulse) arrives for that long, counted from boot and from every such command, the
 * outputs in failsafe-mask take the states in failsafe-states and a status with reason
 * fail-safe goes out. It trips once until the next accepted output command. Status requests
 * and rejected commands do not restart it.
 *
 * Status uplink (fPort 4), 7 B; 10 B with the firmware version in the boot status and in the
 * answer to a status request, when the modem reports room for it (AT+MSIZE, see
 * ctr_lrw_send_opts.short_len). The payload limit at AU915 DR2 with the dwell time limit on
 * (lora-modem 1.4.1's default) is 11 B, and pending MAC answers ride in the same frame. When
 * they don't fit, the modem sends them alone first and the status follows on the retry.
 *
 *   byte 0    bits 0-3 flags: bit 0 = 24 V supply present (CHESTER-X4 line state),
 *                             bit 1 = Class C active,
 *                             bit 2 = fail-safe tripped since the last output command,
 *                             bit 3 reserved (0)
 *             bits 4-7 reason: 0 heartbeat, 1 input change, 2 command done, 3 command
 *                              rejected, 4 status request, 5 boot, 6 power lost, 7 power
 *                              back, 8 fail-safe, 9 pulse finished
 *   byte 1    inputs: bits 0-3 = channels 1-4 active (trigger channels; 0 otherwise),
 *             bits 4-7 = channels that changed since the previous status
 *   byte 2    outputs: bits 0-3 = output states, bits 4-7 = outputs with a pulse running
 *   byte 3    24 V supply voltage in 0.2 V steps (0xff = not measured)
 *   byte 4    backup battery voltage in 20 mV steps, measured after the 24 V supply was
 *             lost (0xff while the supply is present and until the first such measurement)
 *   byte 5    internal temperature in °C, signed (-128 = not measured)
 *   byte 6    last command byte received (0 = none since boot; 0x00 is not a command)
 *   bytes 7-9 firmware version: major, minor, patch (10-byte form only)
 */

#include "app_lrw_cmd.h"
#include "app_config.h"
#include "app_data.h"
#include "app_output.h"
#include "feature.h"

/* CHESTER includes */
#include <chester/ctr_buf.h>
#include <chester/ctr_lrw.h>

#if defined(FEATURE_SUBSYSTEM_POWER)
#include <chester/ctr_power.h>
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
#include <chester/drivers/ctr_x4.h>
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

/* Zephyr includes */
#include <zephyr/app_version.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

/* Standard includes */
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LOG_MODULE_REGISTER(app_lrw_cmd, LOG_LEVEL_DBG);

#if defined(FEATURE_SUBSYSTEM_LRW)

/* Port 2 carries the regular report (the modem's default port), port 3 is planned for the
 * input events (!813). Commands come in and the status goes out on port 4. */
#define CMD_PORT    4
#define STATUS_PORT 4

#define CMD_SET    0x01
#define CMD_TOGGLE 0x02
#define CMD_PULSE  0x03
#define CMD_STATUS 0x10

/* The longest command is 3 B; anything longer than this is rejected */
#define CMD_MAX_LEN        8
#define CMD_MSGQ_MAX_ITEMS 8

#define FLAG_LINE_PRESENT BIT(0)
#define FLAG_CLASS_C      BIT(1)
#define FLAG_FAILSAFE     BIT(2)

#define STATUS_LEN         7
#define STATUS_LEN_VERSION 10

#define WORK_Q_STACK_SIZE 2048
#define WORK_Q_PRIORITY   K_LOWEST_APPLICATION_THREAD_PRIO

enum reason {
	REASON_HEARTBEAT = 0,
	REASON_INPUT_CHANGE = 1,
	REASON_CMD_DONE = 2,
	REASON_CMD_REJECTED = 3,
	REASON_STATUS_REQUEST = 4,
	REASON_BOOT = 5,
	REASON_POWER_LOST = 6,
	REASON_POWER_BACK = 7,
	REASON_FAILSAFE = 8,
	REASON_PULSE_DONE = 9,
};

struct cmd_item {
	size_t len;
	bool too_long;
	uint8_t buf[CMD_MAX_LEN];
};

K_MSGQ_DEFINE(m_lrw_cmd_msgq, sizeof(struct cmd_item), CMD_MSGQ_MAX_ITEMS, 4);

static struct k_work_q m_work_q;
static K_THREAD_STACK_DEFINE(m_work_q_stack, WORK_Q_STACK_SIZE);

/* Only touched on m_work_q */
static uint8_t m_last_cmd;
static uint8_t m_reported_inputs;
static bool m_failsafe_tripped;
static bool m_boot_sent;
#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
static bool m_line_present = true;
static bool m_class_a_on_battery;
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */
static int64_t m_line_lost_ms = -1;
static bool m_joined;
/* Event statuses (input change, power) in the current hour, against event-report-rate */
static int m_event_statuses;
static int64_t m_event_hour_start;

/* Set from other threads, taken on m_work_q */
static atomic_t m_inputs_changed;

bool app_lrw_cmd_status_mode(void)
{
	return g_app_config.mode == APP_CONFIG_MODE_LRW &&
	       g_app_config.lrw_report == APP_CONFIG_LRW_REPORT_STATUS;
}

static uint8_t encode_temperature(float t)
{
	if (isnan(t)) {
		return (uint8_t)INT8_MIN;
	}

	long rounded = lroundf(t);

	return (uint8_t)(int8_t)CLAMP(rounded, -127, 127);
}

static uint8_t encode_battery(bool line_present)
{
#if defined(FEATURE_SUBSYSTEM_POWER)
	/* With the 24 V present the system runs from CHESTER-X4 and the cells cannot be told
	 * apart; a sample counts only once taken on battery */
	if (line_present || m_line_lost_ms < 0) {
		return 0xff;
	}

	float voltage;
	int64_t sample_ms;

	if (ctr_power_get_system_voltage(&voltage, &sample_ms) || sample_ms < m_line_lost_ms) {
		return 0xff;
	}

	long mv = lroundf(voltage * 1000.f);

	return (uint8_t)CLAMP((mv + 10) / 20, 0, 254);
#else
	ARG_UNUSED(line_present);

	return 0xff;
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */
}

/* Inputs 1-4 active, as bits; call with app_data_lock held */
static uint8_t read_inputs_locked(void)
{
	uint8_t inputs = 0;

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	for (int i = 0; i < 4; i++) {
		if (g_app_data.trigger[i] != NULL && g_app_data.trigger[i]->trigger_active) {
			inputs |= BIT(i);
		}
	}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

	return inputs;
}

static bool is_event(enum reason reason)
{
	switch (reason) {
	case REASON_INPUT_CHANGE:
	case REASON_BOOT:
	case REASON_POWER_LOST:
	case REASON_POWER_BACK:
	case REASON_FAILSAFE:
		return true;
	default:
		return false;
	}
}

static int send_status(enum reason reason)
{
	int ret;

	uint8_t flags = 0;
	uint8_t supply = 0xff;
	uint8_t inputs = 0;
	bool line_present = false;
	float temperature;

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
	static const struct device *dev_x4 = DEVICE_DT_GET(DT_NODELABEL(ctr_x4_b));

	if (device_is_ready(dev_x4)) {
		enum ctr_x4_line_state line_state;

		ret = ctr_x4_get_line_state(dev_x4, &line_state);
		if (ret) {
			LOG_WRN("Call `ctr_x4_get_line_state` failed: %d", ret);
		} else if (line_state == CTR_X4_LINE_STATE_CONNECTED) {
			flags |= FLAG_LINE_PRESENT;
			line_present = true;
		}

		int line_voltage_mv;

		ret = ctr_x4_get_line_voltage(dev_x4, &line_voltage_mv);
		if (ret) {
			LOG_WRN("Call `ctr_x4_get_line_voltage` failed: %d", ret);
		} else {
			supply = (uint8_t)CLAMP((line_voltage_mv + 100) / 200, 0, 254);
		}
	}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

	if (ctr_lrw_get_class() == CTR_LRW_CLASS_C) {
		flags |= FLAG_CLASS_C;
	}

	if (m_failsafe_tripped) {
		flags |= FLAG_FAILSAFE;
	}

	app_data_lock();

	inputs = read_inputs_locked();

	temperature = g_app_data.therm_temperature;

	/* Under the lock, so a change in between is not reported with the old state. An input
	 * that went and came back between two statuses still shows as changed. */
	uint8_t changed =
		((uint8_t)atomic_clear(&m_inputs_changed) | (inputs ^ m_reported_inputs)) & 0x0f;

	app_data_unlock();

	m_reported_inputs = inputs;

	uint8_t states;
	uint8_t pulsing;

	app_output_get(&states, &pulsing);

	uint8_t outputs = (states & APP_OUTPUT_MASK) | ((pulsing & APP_OUTPUT_MASK) << 4);

	bool with_version = reason == REASON_BOOT || reason == REASON_STATUS_REQUEST;

	CTR_BUF_DEFINE(buf, STATUS_LEN_VERSION);

	ret = 0;
	ret |= ctr_buf_append_u8(&buf, (uint8_t)(flags | (reason << 4)));
	ret |= ctr_buf_append_u8(&buf, (uint8_t)(inputs | (changed << 4)));
	ret |= ctr_buf_append_u8(&buf, outputs);
	ret |= ctr_buf_append_u8(&buf, supply);
	ret |= ctr_buf_append_u8(&buf, encode_battery(line_present));
	ret |= ctr_buf_append_u8(&buf, encode_temperature(temperature));
	ret |= ctr_buf_append_u8(&buf, m_last_cmd);

	if (with_version) {
		ret |= ctr_buf_append_u8(&buf, APP_VERSION_MAJOR);
		ret |= ctr_buf_append_u8(&buf, APP_VERSION_MINOR);
		ret |= ctr_buf_append_u8(&buf, APP_PATCHLEVEL);
	}

	if (ret) {
		LOG_ERR("Status does not fit its buffer");
		return -ENOSPC;
	}

	LOG_INF("Status: reason %d, flags 0x%x, outputs 0x%02x, inputs 0x%02x (changed 0x%x)",
		reason, flags, outputs, inputs, changed);

	struct ctr_lrw_send_opts opts = CTR_LRW_SEND_OPTS_DEFAULTS;
	opts.port = STATUS_PORT;
	opts.confirmed = is_event(reason);
	opts.short_len = with_version ? STATUS_LEN : 0;

	ret = ctr_lrw_send(&opts, ctr_buf_get_mem(&buf), ctr_buf_get_used(&buf), NULL);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_send` failed: %d", ret);
		return ret;
	}

	return 0;
}

static void send_status_logged(enum reason reason)
{
	/* In status mode the first status is the boot status, which reports everything as it is
	 * then; in regular mode a status queued before the join goes out after it */
	if (!m_joined && app_lrw_cmd_status_mode()) {
		LOG_INF("Status (reason %d) not sent: not joined yet", reason);
		return;
	}

	int ret = send_status(reason);
	if (ret) {
		LOG_ERR("Call `send_status` failed: %d", ret);
	}
}

static void failsafe_work_handler(struct k_work *work)
{
	int ret;

	LOG_WRN("No output command for %d s - fail-safe: outputs 0x%x to 0x%x",
		g_app_config.failsafe_timeout, g_app_config.failsafe_mask,
		g_app_config.failsafe_states);

	if (app_output_is_available() && g_app_config.failsafe_mask != 0) {
		ret = app_output_set((uint8_t)g_app_config.failsafe_mask,
				     (uint8_t)g_app_config.failsafe_states);
		if (ret) {
			LOG_ERR("Call `app_output_set` failed: %d", ret);
		}
	}

	m_failsafe_tripped = true;

	send_status_logged(REASON_FAILSAFE);
}

static K_WORK_DELAYABLE_DEFINE(m_failsafe_work, failsafe_work_handler);

static void restart_failsafe(void)
{
	if (g_app_config.failsafe_timeout > 0) {
		k_work_reschedule_for_queue(&m_work_q, &m_failsafe_work,
					    K_SECONDS(g_app_config.failsafe_timeout));
	}
}

static void pulse_status_work_handler(struct k_work *work)
{
	send_status_logged(REASON_PULSE_DONE);
}

static K_WORK_DEFINE(m_pulse_status_work, pulse_status_work_handler);

/* Called on the system work queue by app_output, once for all pulses that ended together */
static void pulse_done(uint8_t mask)
{
	LOG_INF("Pulse finished (mask 0x%02x)", mask);

	k_work_submit_to_queue(&m_work_q, &m_pulse_status_work);
}

static void input_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(m_input_work, input_work_handler);

static void reset_input_change(void)
{
	k_work_cancel_delayable(&m_input_work);
	atomic_clear(&m_inputs_changed);

	app_data_lock();
	m_reported_inputs = read_inputs_locked();
	app_data_unlock();
}

static void joined_work_handler(struct k_work *work)
{
	m_joined = true;

	if (!app_lrw_cmd_status_mode()) {
		return;
	}

	/* Changes before the first join are no input changes: the boot status reports the inputs
	 * as they are */
	if (!m_boot_sent) {
		reset_input_change();
	}

	/* After a rejoin a heartbeat tells the network the device is back */
	send_status_logged(m_boot_sent ? REASON_HEARTBEAT : REASON_BOOT);

	m_boot_sent = true;
}

static K_WORK_DEFINE(m_joined_work, joined_work_handler);

/* In ABP there is no join: the first successful modem start stands in for it. Later starts
 * send nothing, so a send error that restarts the modem cannot loop through a status. */
static void started_work_handler(struct k_work *work)
{
	if (!ctr_lrw_is_abp()) {
		return;
	}

	if (m_boot_sent) {
		m_joined = true;
		return;
	}

	joined_work_handler(work);
}

static K_WORK_DEFINE(m_started_work, started_work_handler);

static void heartbeat_work_handler(struct k_work *work)
{
	send_status_logged(REASON_HEARTBEAT);
}

static K_WORK_DEFINE(m_heartbeat_work, heartbeat_work_handler);

/* Input-change and power statuses together: at most event-report-rate per hour, so a
 * chattering input or a supply hovering around the X4 thresholds cannot flood the channel */
static bool event_status_allowed(void)
{
	int64_t now = k_uptime_get();

	if (now - m_event_hour_start >= 3600 * 1000) {
		m_event_hour_start = now;
		m_event_statuses = 0;
	}

	if (m_event_statuses >= g_app_config.event_report_rate) {
		LOG_WRN("Event status limit (%d per hour) reached", g_app_config.event_report_rate);
		return false;
	}

	m_event_statuses++;

	return true;
}

static void input_work_handler(struct k_work *work)
{
	/* Before the join the boot status reports the inputs */
	if (!m_joined) {
		return;
	}

	app_data_lock();
	uint8_t inputs = read_inputs_locked();
	app_data_unlock();

	/* Another status sent meanwhile already carried the change */
	if (atomic_get(&m_inputs_changed) == 0 && inputs == m_reported_inputs) {
		return;
	}

	/* Over the limit the changed bits wait for the next status */
	if (event_status_allowed()) {
		send_status_logged(REASON_INPUT_CHANGE);
	}
}

/* The power path (Class A/C, outputs, power statuses) needs the CHESTER-X4 line */
#if defined(FEATURE_HARDWARE_CHESTER_X4_B)

static void set_class(enum ctr_lrw_class lrw_class)
{
	int ret = ctr_lrw_set_class(lrw_class);
	if (ret) {
		/* The request is recorded all the same: the next setup applies it */
		LOG_ERR("Call `ctr_lrw_set_class` failed: %d", ret);
	}
}

/* Power statuses only once joined: before that the boot status shows the supply state */
static bool power_status_allowed(void)
{
	return app_lrw_cmd_status_mode() && m_joined && event_status_allowed();
}

/* The live CHESTER-X4 line state; -EAGAIN while X4 does not know it yet */
static int get_line_present(bool *line_present)
{
	static const struct device *dev_x4 = DEVICE_DT_GET(DT_NODELABEL(ctr_x4_b));
	enum ctr_x4_line_state line_state;

	if (!device_is_ready(dev_x4)) {
		return -ENODEV;
	}

	int ret = ctr_x4_get_line_state(dev_x4, &line_state);
	if (ret) {
		return ret;
	}

	if (line_state == CTR_X4_LINE_STATE_UNKNOWN) {
		return -EAGAIN;
	}

	*line_present = line_state == CTR_X4_LINE_STATE_CONNECTED;

	return 0;
}

static void power_work_handler(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(m_power_work, power_work_handler);

#if defined(FEATURE_SUBSYSTEM_POWER)
/* Measures the backup cells for the battery byte (a load test, so only where the status
 * reports it). Runs 30 s after the line loss: the power-lost status and its ACK are normally
 * done by then, and the test's load would add to the TX peak. Skipped when the line is back. */
static void battery_work_handler(struct k_work *work)
{
	if (m_line_present) {
		return;
	}

	int ret = ctr_power_sample_system(K_NO_WAIT);
	if (ret) {
		LOG_WRN("Call `ctr_power_sample_system` failed: %d", ret);
	}
}

static K_WORK_DELAYABLE_DEFINE(m_battery_work, battery_work_handler);
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

/* Line events and the start-up check both end here and read the live state, so a late event
 * cannot be overwritten by an older reading */
static void power_work_handler(struct k_work *work)
{
	int ret;
	bool line_present;

	if (get_line_present(&line_present)) {
		return;
	}

	if (line_present == m_line_present) {
		return;
	}

	m_line_present = line_present;

	if (!line_present) {
		m_line_lost_ms = k_uptime_get();

#if defined(FEATURE_SUBSYSTEM_POWER)
		if (app_lrw_cmd_status_mode()) {
			k_work_reschedule_for_queue(&m_work_q, &m_battery_work, K_SECONDS(30));
		}
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

		/* Class A first, so the power-lost status already goes out in it and says so:
		 * Class C listening would drain the backup cells within weeks */
		if (ctr_lrw_get_class() == CTR_LRW_CLASS_C) {
			set_class(CTR_LRW_CLASS_A);
			m_class_a_on_battery = true;
		}

		if (power_status_allowed()) {
			send_status_logged(REASON_POWER_LOST);
		}

		return;
	}

	m_line_lost_ms = -1;

#if defined(FEATURE_SUBSYSTEM_POWER)
	k_work_cancel_delayable(&m_battery_work);
#endif /* defined(FEATURE_SUBSYSTEM_POWER) */

	if (m_class_a_on_battery) {
		set_class(CTR_LRW_CLASS_C);
		m_class_a_on_battery = false;
	}

	if (app_output_is_available()) {
		ret = app_output_reapply();
		if (ret) {
			LOG_ERR("Call `app_output_reapply` failed: %d", ret);
		}
	}

	if (power_status_allowed()) {
		send_status_logged(REASON_POWER_BACK);
	}
}

#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

static void process_cmd(const struct cmd_item *item)
{
	int ret = -EINVAL;
	enum reason reason = REASON_CMD_DONE;
	const uint8_t *b = item->buf;

	m_last_cmd = b[0];

	LOG_INF("Command 0x%02x (%zu B)", b[0], item->len);

	bool is_output_cmd = b[0] == CMD_SET || b[0] == CMD_TOGGLE || b[0] == CMD_PULSE;

	if (is_output_cmd && !app_output_is_available()) {
		LOG_WRN("No output module in this variant");
		ret = -ENOTSUP;

	} else if (!item->too_long) {
		switch (b[0]) {
		case CMD_SET:
			if (item->len == 3) {
				ret = app_output_set(b[1], b[2]);
			}
			break;
		case CMD_TOGGLE:
			if (item->len == 2) {
				ret = app_output_toggle(b[1]);
			}
			break;
		case CMD_PULSE:
			if (item->len == 3) {
				ret = app_output_pulse(b[1], b[2], pulse_done);
			}
			break;
		case CMD_STATUS:
			if (item->len == 1) {
				ret = 0;
				reason = REASON_STATUS_REQUEST;
			}
			break;
		default:
			break;
		}
	}

	if (ret) {
		LOG_WRN("Command 0x%02x rejected: %d", b[0], ret);
		reason = REASON_CMD_REJECTED;

	} else if (is_output_cmd) {
		/* Only an accepted output command proves the server is in control: a status request
		 * (e.g. a periodic poll) or a rejected command must not keep the fail-safe away */
		m_failsafe_tripped = false;
		restart_failsafe();
	}

	send_status_logged(reason);
}

static void cmd_work_handler(struct k_work *work)
{
	struct cmd_item item;

	while (k_msgq_get(&m_lrw_cmd_msgq, &item, K_NO_WAIT) == 0) {
		process_cmd(&item);
	}
}

static K_WORK_DEFINE(m_cmd_work, cmd_work_handler);

#define INIT_LINE_CHECK_PERIOD K_MSEC(500)
#define INIT_LINE_CHECK_MAX    20

static void init_work_handler(struct k_work *work);

static K_WORK_DELAYABLE_DEFINE(m_init_work, init_work_handler);

/* Runs once at start and then until CHESTER-X4 knows its line state (its first measurement
 * comes about a second after boot): a unit that boots on the backup cells gets no line event
 * when that measurement comes before the handler is registered, so it is set up in Class A
 * from here */
static void init_work_handler(struct k_work *work)
{
	static int checks;

	if (checks == 0) {
		restart_failsafe();
	}

	checks++;

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
	bool line_present;
	int ret = get_line_present(&line_present);

	if (ret == -EAGAIN) {
		if (checks < INIT_LINE_CHECK_MAX) {
			k_work_reschedule_for_queue(&m_work_q, &m_init_work,
						    INIT_LINE_CHECK_PERIOD);
		} else {
			LOG_WRN("CHESTER-X4 line state still unknown - left to the line events");
		}
		return;
	}

	if (ret) {
		return;
	}

	/* Same path as a line event; before the join no power status goes out */
	power_work_handler(NULL);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */
}

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
/* Line events straight from CHESTER-X4, not filtered by the ctr_power report settings */
static void x4_handler(const struct device *dev, enum ctr_x4_event event, void *user_data)
{
	if (event == CTR_X4_EVENT_LINE_CONNECTED || event == CTR_X4_EVENT_LINE_DISCONNECTED) {
		k_work_reschedule_for_queue(&m_work_q, &m_power_work, K_NO_WAIT);
	}
}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

int app_lrw_cmd_init(void)
{
	k_work_queue_start(&m_work_q, m_work_q_stack, K_THREAD_STACK_SIZEOF(m_work_q_stack),
			   WORK_Q_PRIORITY, NULL);

	k_thread_name_set(&m_work_q.thread, "app_lrw_cmd");

	m_event_hour_start = k_uptime_get();

#if defined(FEATURE_HARDWARE_CHESTER_X4_B)
	static const struct device *dev_x4 = DEVICE_DT_GET(DT_NODELABEL(ctr_x4_b));

	if (device_is_ready(dev_x4)) {
		int ret = ctr_x4_set_handler(dev_x4, x4_handler, NULL);
		if (ret) {
			LOG_ERR("Call `ctr_x4_set_handler` failed: %d", ret);
		}
	}
#endif /* defined(FEATURE_HARDWARE_CHESTER_X4_B) */

	k_work_reschedule_for_queue(&m_work_q, &m_init_work, K_NO_WAIT);

	return 0;
}

void app_lrw_cmd_recv(int port, const void *buf, size_t len)
{
	if (port != CMD_PORT) {
		LOG_INF("Downlink on port %d ignored (commands are on port %d)", port, CMD_PORT);
		return;
	}

	if (len == 0) {
		return;
	}

	struct cmd_item item = {
		.len = MIN(len, CMD_MAX_LEN),
		.too_long = len > CMD_MAX_LEN,
	};

	memcpy(item.buf, buf, item.len);

	int ret = k_msgq_put(&m_lrw_cmd_msgq, &item, K_NO_WAIT);
	if (ret) {
		LOG_ERR("Command queue full, downlink dropped: %d", ret);
		return;
	}

	k_work_submit_to_queue(&m_work_q, &m_cmd_work);
}

void app_lrw_cmd_joined(void)
{
	k_work_submit_to_queue(&m_work_q, &m_joined_work);
}

void app_lrw_cmd_started(void)
{
	k_work_submit_to_queue(&m_work_q, &m_started_work);
}

void app_lrw_cmd_heartbeat(void)
{
	k_work_submit_to_queue(&m_work_q, &m_heartbeat_work);
}

void app_lrw_cmd_input_changed(int channel)
{
	if (channel < 0 || channel > 3 || !app_lrw_cmd_status_mode()) {
		return;
	}

	atomic_or(&m_inputs_changed, BIT(channel));

	/* The first change starts the delay; changes meanwhile ride along in the same status */
	k_work_schedule_for_queue(&m_work_q, &m_input_work,
				  K_SECONDS(g_app_config.event_report_delay));
}

#endif /* defined(FEATURE_SUBSYSTEM_LRW) */
