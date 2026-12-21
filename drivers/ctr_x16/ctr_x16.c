/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* CHESTER includes */
#include <chester/drivers/ctr_x16.h>

#if defined(CONFIG_CTR_INFO)
#include <chester/ctr_info.h>
#endif

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define DT_DRV_COMPAT hardwario_ctr_x16

LOG_MODULE_REGISTER(ctr_x16, CONFIG_CTR_X16_LOG_LEVEL);

/* +VIN divider R3 (top) / R4 (bottom), both 0.1 %: ratio 1/16 */
#define R_TOP_KOHM    330
#define R_BOTTOM_KOHM 22

/* ADS1013 channel (12-bit differential, see channel@0 of the ADC node): positive full scale */
#define ADC_RAW_MAX 0x7ff

/* DS28E17: SLEEP acts on a single falling edge, WAKEUP on a single rising edge while asleep;
 * wake-up time 300 us typical (tWAK). The data sheet gives no minimum pulse width.
 */
#define PULSE_US       10
#define WAKEUP_TIME_US 500

/* After a WAKEUP pulse through the pull-up, R9 (330k) needs 10-14 us (330k x 25-35 pF) to pull
 * GP3 below VIL again: read GP3 for the S1 detection before a pulse or at least 5 tau after it
 */
#define GP3_SETTLE_US 60

/* Floor of a non-zero sleep timeout: after its I2C read the bridge may still send the data over
 * 1-Wire to the host for a while (255 bytes take about 156 ms at standard speed)
 */
#define SLEEP_TIMEOUT_MIN_MS 250

/* Delay of the first run of the power policy after start */
#define POLICY_FIRST_RUN_MS 100

/* With S1 closed, one GP3 edge per this window marks the host's bus activity */
#define GP3_MUTE_MS 10

#define FW_VERSION_LEN 16

struct ctr_x16_config {
	const struct device *i2c_target_dev;
	uint16_t target_address;
	const struct gpio_dt_spec sleep_spec;
	const struct gpio_dt_spec wakeup_spec;
	const struct adc_dt_spec adc_spec;
	int sleep_timeout;
	int vin_threshold;
	int policy_interval;
};

struct ctr_x16_data {
	const struct device *dev;

	/* Serializes the ADC, the GPIOs and the policy among threads */
	struct k_mutex lock;

	/* Protects the register map and the transaction state shared with the TWIS interrupt */
	struct k_spinlock map_lock;
	uint8_t map[CTR_X16_MAP_SIZE];
	uint8_t pointer;
	int64_t status_timestamp;
	int64_t meas_timestamp;
	int64_t last_transaction;
	int64_t last_activity;
	uint32_t transactions;
	bool bridge_awake;

	/* Snapshot of the map for a read, taken in the read request; the TWIS shim copies it into
	 * its own DMA buffer
	 */
	uint8_t tx_buf[CTR_X16_MAP_SIZE];

	struct i2c_target_config target_cfg;

	struct k_work_delayable policy_work;
	struct k_work_delayable sleep_work;
	struct k_work meas_request_work;
	struct k_work_delayable gp3_work;
	struct gpio_callback gp3_cb;

	ctr_x16_meas_request_cb meas_request_cb;
	void *meas_request_user_data;

	struct adc_sequence adc_sequence;
	int16_t adc_buf[1];
	bool adc_failed;

	enum ctr_x16_power_source power_source;
	int vin_voltage_mv;
	bool identity_done;

	/* S1 (wake on bus activity) seen closed on GP3; latched, never cleared */
	bool s1_closed;
};

static inline const struct ctr_x16_config *get_config(const struct device *dev)
{
	return dev->config;
}

static inline struct ctr_x16_data *get_data(const struct device *dev)
{
	return dev->data;
}

static uint32_t age_s(int64_t timestamp, int64_t now)
{
	if (timestamp < 0 || now < timestamp) {
		return 0;
	}

	return (uint32_t)((now - timestamp) / MSEC_PER_SEC);
}

/* Called with the map lock held: the fields that change with the time of the read */
static void fill_dynamic(struct ctr_x16_data *data, uint8_t *map)
{
	int64_t now = k_uptime_get();

	sys_put_le32((uint32_t)(now / MSEC_PER_SEC), &map[CTR_X16_REG_UPTIME]);
	sys_put_le32(age_s(data->status_timestamp, now), &map[CTR_X16_REG_STATUS_AGE]);
	sys_put_le32(age_s(data->meas_timestamp, now), &map[CTR_X16_REG_MEAS_AGE]);
}

/* Called with the map lock held: the sleep timeout in use, 0 = keep the bridge awake */
static int read_sleep_timeout(struct ctr_x16_data *data)
{
	int timeout = sys_get_le16(&data->map[CTR_X16_REG_SLEEP_TIMEOUT]);

	return timeout ? MAX(timeout, SLEEP_TIMEOUT_MIN_MS) : 0;
}

static int get_sleep_timeout(struct ctr_x16_data *data)
{
	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	int timeout = read_sleep_timeout(data);
	k_spin_unlock(&data->map_lock, key);

	return timeout;
}

static bool policy_sleeps(const struct device *dev)
{
	if (!IS_ENABLED(CONFIG_CTR_X16_POWER_POLICY) || !get_data(dev)->s1_closed) {
		return false;
	}

	if (get_data(dev)->power_source != CTR_X16_POWER_SOURCE_BATTERY) {
		return false;
	}

	return get_sleep_timeout(get_data(dev)) > 0;
}

static void update_flag(struct ctr_x16_data *data, uint16_t flag, bool is_set)
{
	/* Called with the map lock held */
	uint16_t flags = sys_get_le16(&data->map[CTR_X16_REG_ERROR_FLAGS]);

	flags = is_set ? (flags | flag) : (flags & ~flag);
	sys_put_le16(flags, &data->map[CTR_X16_REG_ERROR_FLAGS]);
}

static void mark_transaction(struct ctr_x16_data *data)
{
	/* Called from the TWIS interrupt with the map lock held */
	data->last_transaction = k_uptime_get();
	data->transactions++;
	data->bridge_awake = true;
}

static void on_buf_write_received(struct i2c_target_config *config, uint8_t *ptr, uint32_t len)
{
	struct ctr_x16_data *data = CONTAINER_OF(config, struct ctr_x16_data, target_cfg);
	bool meas_request = false;
	bool timeout_written = false;
	int timeout;

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);

	mark_transaction(data);

	if (len > 0) {
		uint32_t reg = ptr[0];
		uint32_t n = len - 1;

		data->pointer = reg;

		if (n > 0) {
			bool rejected = reg < CTR_X16_REG_SLEEP_TIMEOUT ||
					reg + n > CTR_X16_REG_MEAS_REQUEST + 1;

			/* Reports the last write with data, so the host can check each write */
			update_flag(data, CTR_X16_ERROR_WRITE_REJECTED, rejected);

			if (!rejected) {
				for (uint32_t i = 0; i < n; i++) {
					uint32_t addr = reg + i;

					if (addr == CTR_X16_REG_MEAS_REQUEST) {
						if (ptr[1 + i]) {
							data->map[addr] = 1;
							meas_request = true;
						}
					} else {
						data->map[addr] = ptr[1 + i];
						timeout_written = true;
					}
				}
			}
		}
	}

	timeout = read_sleep_timeout(data);

	k_spin_unlock(&data->map_lock, key);

	if (timeout_written) {
		LOG_DBG("Sleep timeout set by the host: %d ms", timeout);
	}

	if (meas_request) {
		k_work_submit(&data->meas_request_work);
	}

	/* The bridge is awake: restart its sleep countdown (the work checks the policy) */
	k_work_reschedule(&data->sleep_work, K_MSEC(MAX(timeout, 1)));
}

static int on_buf_read_requested(struct i2c_target_config *config, uint8_t **ptr, uint32_t *len)
{
	struct ctr_x16_data *data = CONTAINER_OF(config, struct ctr_x16_data, target_cfg);
	uint32_t pointer;
	int timeout;

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);

	mark_transaction(data);
	memcpy(data->tx_buf, data->map, sizeof(data->tx_buf));
	fill_dynamic(data, data->tx_buf);
	pointer = data->pointer;
	timeout = read_sleep_timeout(data);

	k_spin_unlock(&data->map_lock, key);

	/* The TWIS sends its over-read character past the end of the map */
	*ptr = &data->tx_buf[pointer];
	*len = CTR_X16_MAP_SIZE - pointer;

	k_work_reschedule(&data->sleep_work, K_MSEC(MAX(timeout, 1)));

	return 0;
}

static const struct i2c_target_callbacks target_callbacks = {
	.buf_write_received = on_buf_write_received,
	.buf_read_requested = on_buf_read_requested,
};

/* Push-pull pulse, for SLEEP only: never for GP3, which is part of the host's bus with S1 closed */
static int pulse(const struct gpio_dt_spec *spec)
{
	int ret = gpio_pin_set_dt(spec, 1);
	if (ret) {
		LOG_ERR("Call `gpio_pin_set_dt` failed: %d", ret);
		return ret;
	}

	k_busy_wait(PULSE_US);

	ret = gpio_pin_set_dt(spec, 0);
	if (ret) {
		LOG_ERR("Call `gpio_pin_set_dt` failed: %d", ret);
		return ret;
	}

	return 0;
}

static void set_bridge_awake(struct ctr_x16_data *data, bool is_awake)
{
	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	data->bridge_awake = is_awake;
	k_spin_unlock(&data->map_lock, key);
}

/* WAKEUP rising edge through the internal pull-up (about 13k against R9 330k: 0.96 x VDD). GP3 is
 * never driven and never pulled down: should S1 be closed after all, the pull-up only sits beside
 * the 2k2 of the bridge side of the bus (1.88k, inside the DS28E17 pull-up range).
 */
static int pulse_wakeup(const struct gpio_dt_spec *spec)
{
	int ret = gpio_pin_configure_dt(spec, GPIO_INPUT | GPIO_PULL_UP);
	if (ret) {
		LOG_ERR("Call `gpio_pin_configure_dt` failed: %d", ret);
		return ret;
	}

	k_busy_wait(PULSE_US);

	ret = gpio_pin_configure_dt(spec, GPIO_INPUT);
	if (ret) {
		LOG_ERR("Call `gpio_pin_configure_dt` failed: %d", ret);
		return ret;
	}

	return 0;
}

/* With S1 closed, GP3 sees the bridge side of the host's bus: any edge is bus activity, which also
 * wakes the bridge (a reset that only finds devices, or traffic for another device on the bus,
 * never reaches the TWIS). The edge only senses the pin (GPIO SENSE, set in the shields), and one
 * per GP3_MUTE_MS is enough: the interrupt mutes itself until gp3_work turns it back on, so a
 * session of thousands of edges costs a few interrupts.
 */
static void gp3_handler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	struct ctr_x16_data *data = CONTAINER_OF(cb, struct ctr_x16_data, gp3_cb);

	(void)gpio_pin_interrupt_configure_dt(&get_config(data->dev)->wakeup_spec,
					      GPIO_INT_DISABLE);

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	data->last_activity = k_uptime_get();
	data->bridge_awake = true;
	int timeout = read_sleep_timeout(data);
	k_spin_unlock(&data->map_lock, key);

	/* Restart the sleep countdown (the work checks the policy) */
	k_work_reschedule(&data->sleep_work, K_MSEC(MAX(timeout, 1)));
	k_work_schedule(&data->gp3_work, K_MSEC(GP3_MUTE_MS));
}

static int arm_gp3(const struct device *dev)
{
	int ret =
		gpio_pin_interrupt_configure_dt(&get_config(dev)->wakeup_spec, GPIO_INT_EDGE_BOTH);
	if (ret) {
		LOG_ERR("Call `gpio_pin_interrupt_configure_dt` failed: %d", ret);
		return ret;
	}

	return 0;
}

static void gp3_work_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct ctr_x16_data *data = CONTAINER_OF(dwork, struct ctr_x16_data, gp3_work);

	(void)arm_gp3(data->dev);
}

/* Called with the lock held. GP3 is a plain input in both S1 states: with S1 open R9 holds it
 * low, with S1 closed it is joined to the bridge side of the host's bus, which R5 (2k2) holds
 * high while the bus idles. So a high reading means S1 is closed and latches it for good; a low
 * reading proves nothing, because the host's bus may be low at that moment. Read it only before
 * a WAKEUP pulse or GP3_SETTLE_US after one (callers keep WAKEUP_TIME_US after every pulse).
 */
static void detect_s1(const struct device *dev)
{
	struct ctr_x16_data *data = get_data(dev);

	if (data->s1_closed) {
		return;
	}

	int ret = gpio_pin_get_dt(&get_config(dev)->wakeup_spec);
	if (ret < 0) {
		LOG_ERR("Call `gpio_pin_get_dt` failed: %d", ret);
		return;
	}

	if (ret) {
		data->s1_closed = true;
		LOG_INF("S1 closed: the bridge wakes on bus activity");

		/* From now on GP3 only senses the bus activity */
		(void)arm_gp3(dev);
	}
}

/* Called with the lock held, from a thread (it sleeps) */
static int do_wake(const struct device *dev)
{
	BUILD_ASSERT(WAKEUP_TIME_US >= GP3_SETTLE_US, "GP3 must settle before the next detection");

	detect_s1(dev);

	if (get_data(dev)->s1_closed) {
		/* WAKEUP is joined to the host's bus: only the host wakes the bridge */
		return -ENOTSUP;
	}

	int ret = pulse_wakeup(&get_config(dev)->wakeup_spec);
	if (ret) {
		return ret;
	}

	/* Sleep, not spin: the policy runs this on the system work queue every interval */
	k_usleep(WAKEUP_TIME_US);

	set_bridge_awake(get_data(dev), true);

	return 0;
}

/* Called with the lock held */
static int do_sleep(const struct device *dev)
{
	/* SLEEP is active low: the pulse is the falling edge that sets the sleep mode */
	int ret = pulse(&get_config(dev)->sleep_spec);
	if (ret) {
		return ret;
	}

	set_bridge_awake(get_data(dev), false);

	LOG_DBG("Bridge put to sleep");

	return 0;
}

/* Called with the lock held. The channel setup writes the configuration register: it is the
 * first bus access to the ADS1013 and fails when nothing answers at its address.
 */
static int read_adc(const struct device *dev, int16_t *raw, bool *not_found)
{
	const struct adc_dt_spec *spec = &get_config(dev)->adc_spec;
	struct ctr_x16_data *data = get_data(dev);

	int ret = adc_channel_setup_dt(spec);
	*not_found = ret != 0;
	if (ret) {
		return ret;
	}

	ret = adc_read_dt(spec, &data->adc_sequence);
	if (ret) {
		return ret;
	}

	*raw = data->adc_buf[0];

	return 0;
}

/* Called with the lock held */
static int measure_vin(const struct device *dev, int *vin_voltage_mv)
{
	const struct ctr_x16_config *config = get_config(dev);
	struct ctr_x16_data *data = get_data(dev);
	bool not_found = true;
	bool over_range = false;
	int16_t raw = 0;
	int32_t valp;
	int ret = -ENODEV;

	/* The ADS1013 of the devicetree only, with one retry: another address may belong to a
	 * neighbour module or to the carrier, so the driver never tries one
	 */
	if (adc_is_ready_dt(&config->adc_spec)) {
		ret = read_adc(dev, &raw, &not_found);
		if (ret) {
			ret = read_adc(dev, &raw, &not_found);
		}
	}

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	update_flag(data, CTR_X16_ERROR_ADC_NOT_FOUND, not_found);
	update_flag(data, CTR_X16_ERROR_ADC_READ, ret != 0);
	k_spin_unlock(&data->map_lock, key);

	if (ret) {
		/* The policy measures every interval: log the change, not every failure */
		if (!data->adc_failed) {
			LOG_ERR("ADS1013 %s does not answer: %d", config->adc_spec.dev->name, ret);
			data->adc_failed = true;
		}

		return -EIO;
	}

	if (data->adc_failed) {
		LOG_INF("ADS1013 %s answers again", config->adc_spec.dev->name);
		data->adc_failed = false;
	}

	valp = MAX(raw, 0);

	/* Takes the sign bit off the resolution of the differential channel (1 LSB = 1 mV) */
	ret = adc_raw_to_millivolts_dt(&config->adc_spec, &valp);
	if (ret) {
		LOG_ERR("Call `adc_raw_to_millivolts_dt` failed: %d", ret);
		return ret;
	}

	*vin_voltage_mv = valp * (R_TOP_KOHM + R_BOTTOM_KOHM) / R_BOTTOM_KOHM;
	over_range = raw >= ADC_RAW_MAX;

	data->vin_voltage_mv = *vin_voltage_mv;
	data->power_source = *vin_voltage_mv >= config->vin_threshold
				     ? CTR_X16_POWER_SOURCE_VIN
				     : CTR_X16_POWER_SOURCE_BATTERY;

	key = k_spin_lock(&data->map_lock);
	data->map[CTR_X16_REG_POWER_SOURCE] = data->power_source;
	sys_put_le16(MIN(*vin_voltage_mv, UINT16_MAX), &data->map[CTR_X16_REG_VIN_VOLTAGE]);
	update_flag(data, CTR_X16_ERROR_VIN_RANGE, over_range);
	data->status_timestamp = k_uptime_get();
	k_spin_unlock(&data->map_lock, key);

	if (over_range) {
		LOG_WRN("+VIN at or above the measurement range (%d mV)", *vin_voltage_mv);
		return -ERANGE;
	}

	return 0;
}

/* Called with the lock held */
static void fill_identity(const struct device *dev)
{
	struct ctr_x16_data *data = get_data(dev);
	char fw_version[FW_VERSION_LEN] = {0};
	uint32_t serial_number = 0;

#if defined(CONFIG_CTR_INFO)
	char *ver;

	if (ctr_info_get_serial_number_uint32(&serial_number)) {
		serial_number = 0;
	}

	if (!ctr_info_get_fw_version(&ver) && ver) {
		strncpy(fw_version, ver, sizeof(fw_version) - 1);
	}
#endif

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	sys_put_le32(serial_number, &data->map[CTR_X16_REG_SERIAL_NUMBER]);
	memcpy(&data->map[CTR_X16_REG_FW_VERSION], fw_version, sizeof(fw_version));
	k_spin_unlock(&data->map_lock, key);

	data->identity_done = true;
}

static void policy_work_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct ctr_x16_data *data = CONTAINER_OF(dwork, struct ctr_x16_data, policy_work);
	const struct device *dev = data->dev;
	const struct ctr_x16_config *config = get_config(dev);
	int vin_voltage_mv;
	uint8_t flags = 0;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (!data->identity_done) {
		fill_identity(dev);
	}

	(void)measure_vin(dev, &vin_voltage_mv);

	detect_s1(dev);

	if (IS_ENABLED(CONFIG_CTR_X16_POWER_POLICY)) {
		if (policy_sleeps(dev)) {
			/* The sleep work puts the bridge to sleep after the timeout */
			k_work_reschedule(&data->sleep_work, K_NO_WAIT);
		} else if (!data->s1_closed) {
			/* Keep the bridge awake, also after an Enable Sleep Mode of the host; a
			 * rising edge is ignored while the bridge is awake
			 */
			(void)do_wake(dev);
		}
	}

	/* After the wake: it may have seen S1 closed */
	if (data->s1_closed) {
		flags |= CTR_X16_BRIDGE_FLAG_WAKE_ON_BUS;
	}

	if (policy_sleeps(dev)) {
		flags |= CTR_X16_BRIDGE_FLAG_SLEEPS;
	}

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	data->map[CTR_X16_REG_BRIDGE_FLAGS] = flags;
	k_spin_unlock(&data->map_lock, key);

	k_mutex_unlock(&data->lock);

	k_work_reschedule(&data->policy_work, K_MSEC(config->policy_interval));
}

static void sleep_work_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct ctr_x16_data *data = CONTAINER_OF(dwork, struct ctr_x16_data, sleep_work);
	const struct device *dev = data->dev;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (!policy_sleeps(dev)) {
		k_mutex_unlock(&data->lock);
		return;
	}

	int timeout = get_sleep_timeout(data);

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	int64_t since = MAX(MAX(data->last_transaction, data->last_activity), 0);
	bool is_awake = data->bridge_awake;
	k_spin_unlock(&data->map_lock, key);

	if (is_awake) {
		int64_t remaining = since + timeout - k_uptime_get();

		if (remaining > 0) {
			k_work_reschedule(&data->sleep_work, K_MSEC(remaining));
		} else {
			(void)do_sleep(dev);
		}
	}

	k_mutex_unlock(&data->lock);
}

static void meas_request_work_handler(struct k_work *work)
{
	struct ctr_x16_data *data = CONTAINER_OF(work, struct ctr_x16_data, meas_request_work);
	ctr_x16_meas_request_cb cb;
	void *user_data;

	k_mutex_lock(&data->lock, K_FOREVER);
	cb = data->meas_request_cb;
	user_data = data->meas_request_user_data;
	k_mutex_unlock(&data->lock);

	if (cb) {
		cb(data->dev, user_data);
	} else {
		LOG_WRN("Measurement requested by the host, no callback registered");
	}

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	data->map[CTR_X16_REG_MEAS_REQUEST] = 0;
	k_spin_unlock(&data->map_lock, key);
}

static int ctr_x16_set_measurements_(const struct device *dev, const void *buf, size_t len)
{
	struct ctr_x16_data *data = get_data(dev);

	if (len > CTR_X16_MEAS_DATA_MAX || (len && !buf)) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);

	uint32_t sequence = sys_get_le32(&data->map[CTR_X16_REG_MEAS_SEQUENCE]) + 1;

	/* 0 means no measurement yet */
	if (!sequence) {
		sequence = 1;
	}

	sys_put_le32(sequence, &data->map[CTR_X16_REG_MEAS_SEQUENCE]);
	data->map[CTR_X16_REG_MEAS_LENGTH] = len;
	memset(&data->map[CTR_X16_REG_MEAS_DATA], 0, CTR_X16_MEAS_DATA_MAX);
	if (len) {
		memcpy(&data->map[CTR_X16_REG_MEAS_DATA], buf, len);
	}
	data->meas_timestamp = k_uptime_get();

	k_spin_unlock(&data->map_lock, key);

	return 0;
}

static int ctr_x16_set_battery_voltage_(const struct device *dev, int battery_voltage_mv)
{
	struct ctr_x16_data *data = get_data(dev);

	if (battery_voltage_mv < 0 || battery_voltage_mv > UINT16_MAX) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	sys_put_le16(battery_voltage_mv, &data->map[CTR_X16_REG_BATTERY_VOLTAGE]);
	k_spin_unlock(&data->map_lock, key);

	return 0;
}

static int ctr_x16_set_meas_request_cb_(const struct device *dev, ctr_x16_meas_request_cb cb,
					void *user_data)
{
	struct ctr_x16_data *data = get_data(dev);

	k_mutex_lock(&data->lock, K_FOREVER);
	data->meas_request_cb = cb;
	data->meas_request_user_data = user_data;
	k_mutex_unlock(&data->lock);

	return 0;
}

static int ctr_x16_get_vin_voltage_(const struct device *dev, int *vin_voltage_mv)
{
	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);
	int ret = measure_vin(dev, vin_voltage_mv);
	k_mutex_unlock(&get_data(dev)->lock);

	return ret;
}

static int ctr_x16_get_status_(const struct device *dev, struct ctr_x16_status *status)
{
	struct ctr_x16_data *data = get_data(dev);

	k_mutex_lock(&data->lock, K_FOREVER);

	status->power_source = data->power_source;
	status->vin_voltage_mv = data->vin_voltage_mv;
	status->wake_on_bus = data->s1_closed;

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	status->bridge_awake = data->bridge_awake;
	status->sleep_timeout_ms = read_sleep_timeout(data);
	status->transactions = data->transactions;
	status->last_transaction_age_ms =
		data->last_transaction < 0 ? -1 : k_uptime_get() - data->last_transaction;
	status->error_flags = sys_get_le16(&data->map[CTR_X16_REG_ERROR_FLAGS]);
	k_spin_unlock(&data->map_lock, key);

	k_mutex_unlock(&data->lock);

	return 0;
}

static int ctr_x16_wake_(const struct device *dev)
{
	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);
	int ret = do_wake(dev);
	k_mutex_unlock(&get_data(dev)->lock);

	return ret;
}

static int ctr_x16_sleep_(const struct device *dev)
{
	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);
	int ret = do_sleep(dev);
	k_mutex_unlock(&get_data(dev)->lock);

	return ret;
}

static int ctr_x16_get_map_(const struct device *dev, uint8_t *buf, size_t len)
{
	struct ctr_x16_data *data = get_data(dev);
	uint8_t map[CTR_X16_MAP_SIZE];

	k_spinlock_key_t key = k_spin_lock(&data->map_lock);
	memcpy(map, data->map, sizeof(map));
	fill_dynamic(data, map);
	k_spin_unlock(&data->map_lock, key);

	memcpy(buf, map, MIN(len, sizeof(map)));

	return 0;
}

static int ctr_x16_init(const struct device *dev)
{
	const struct ctr_x16_config *config = get_config(dev);
	struct ctr_x16_data *data = get_data(dev);
	int ret;

	LOG_INF("System initialization");

	data->dev = dev;
	data->status_timestamp = -1;
	data->meas_timestamp = -1;
	data->last_transaction = -1;
	data->last_activity = -1;
	/* The bridge comes up awake with the supply */
	data->bridge_awake = true;

	k_mutex_init(&data->lock);
	k_work_init_delayable(&data->policy_work, policy_work_handler);
	k_work_init_delayable(&data->sleep_work, sleep_work_handler);
	k_work_init(&data->meas_request_work, meas_request_work_handler);
	k_work_init_delayable(&data->gp3_work, gp3_work_handler);

	sys_put_le16(CTR_X16_MAP_VERSION, &data->map[CTR_X16_REG_MAP_VERSION]);
	sys_put_le16(config->sleep_timeout, &data->map[CTR_X16_REG_SLEEP_TIMEOUT]);

	/* No bus access: the channel is set up by every measurement */
	ret = adc_sequence_init_dt(&config->adc_spec, &data->adc_sequence);
	if (ret) {
		LOG_ERR("Call `adc_sequence_init_dt` failed: %d", ret);
		return ret;
	}

	data->adc_sequence.buffer = data->adc_buf;
	data->adc_sequence.buffer_size = sizeof(data->adc_buf);

	/* SLEEP idles high (inactive): its 330k pull-up holds it there until now */
	if (!gpio_is_ready_dt(&config->sleep_spec) || !gpio_is_ready_dt(&config->wakeup_spec)) {
		LOG_ERR("Device not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&config->sleep_spec, GPIO_OUTPUT_INACTIVE);
	if (ret) {
		LOG_ERR("Call `gpio_pin_configure_dt` failed: %d", ret);
		return ret;
	}

	/* GP3 is a plain input whatever S1 is: with S1 closed it is part of the host's bus, and an
	 * output would hold the bus low or hide it from the bridge
	 */
	ret = gpio_pin_configure_dt(&config->wakeup_spec, GPIO_INPUT);
	if (ret) {
		LOG_ERR("Call `gpio_pin_configure_dt` failed: %d", ret);
		return ret;
	}

	gpio_init_callback(&data->gp3_cb, gp3_handler, BIT(config->wakeup_spec.pin));

	ret = gpio_add_callback_dt(&config->wakeup_spec, &data->gp3_cb);
	if (ret) {
		LOG_ERR("Call `gpio_add_callback_dt` failed: %d", ret);
		return ret;
	}

	detect_s1(dev);

	if (!device_is_ready(config->i2c_target_dev)) {
		LOG_ERR("I2C target bus not ready");
		return -ENODEV;
	}

	data->target_cfg.address = config->target_address;
	data->target_cfg.callbacks = &target_callbacks;

	ret = i2c_target_register(config->i2c_target_dev, &data->target_cfg);
	if (ret) {
		LOG_ERR("Call `i2c_target_register` failed: %d", ret);
		return ret;
	}

	/* With CONFIG_PM_DEVICE_RUNTIME the TWIS starts suspended (i2c1 is marked
	 * zephyr,pm-device-runtime-auto) and would never answer: the target must stay ready for the
	 * bridge at any time. Without runtime PM this is a no-op.
	 */
	ret = pm_device_runtime_get(config->i2c_target_dev);
	if (ret) {
		LOG_ERR("Call `pm_device_runtime_get` failed: %d", ret);
		return ret;
	}

	k_work_schedule(&data->policy_work, K_MSEC(POLICY_FIRST_RUN_MS));

	return 0;
}

static const struct ctr_x16_driver_api ctr_x16_driver_api = {
	.set_measurements = ctr_x16_set_measurements_,
	.set_battery_voltage = ctr_x16_set_battery_voltage_,
	.set_meas_request_cb = ctr_x16_set_meas_request_cb_,
	.get_vin_voltage = ctr_x16_get_vin_voltage_,
	.get_status = ctr_x16_get_status_,
	.wake = ctr_x16_wake_,
	.sleep = ctr_x16_sleep_,
	.get_map = ctr_x16_get_map_,
};

/* +1 for every enabled node on the bus of the ADS1013 that uses its I2C address. dtc cannot catch a
 * clash: the CHESTER board turns off its unique unit address check because of the SoC nodes.
 */
#define CTR_X16_SAME_ADDR(child, addr)                                                             \
	+COND_CODE_1(DT_REG_HAS_IDX(child, 0), ((DT_REG_ADDR(child) == (addr))), (0))
#define CTR_X16_ADC_ADDR_USERS(n)                                                                  \
	(0 DT_FOREACH_CHILD_STATUS_OKAY_VARGS(DT_BUS(DT_INST_IO_CHANNELS_CTLR(n)),                 \
					      CTR_X16_SAME_ADDR,                                   \
					      DT_REG_ADDR(DT_INST_IO_CHANNELS_CTLR(n))))

#define CTR_X16_INIT(n)                                                                            \
	BUILD_ASSERT(DT_NODE_HAS_STATUS_OKAY(DT_INST_IO_CHANNELS_CTLR(n)),                         \
		     "CHESTER-X16: enable the ADS1013 node its io-channels point at");             \
	BUILD_ASSERT(CTR_X16_ADC_ADDR_USERS(n) <= 1,                                               \
		     "CHESTER-X16: another enabled I2C device uses the address of its ADS1013 "    \
		     "(see the shield for the S2 cut)");                                           \
	BUILD_ASSERT(DT_INST_PROP(n, sleep_timeout) == 0 ||                                        \
			     IN_RANGE(DT_INST_PROP(n, sleep_timeout), SLEEP_TIMEOUT_MIN_MS,        \
				      UINT16_MAX),                                                 \
		     "CHESTER-X16: sleep-timeout must be 0 or 250 to 65535 ms");                   \
	static const struct ctr_x16_config inst_##n##_config = {                                   \
		.i2c_target_dev = DEVICE_DT_GET(DT_INST_PHANDLE(n, i2c_target)),                   \
		.target_address = DT_INST_PROP(n, target_address),                                 \
		.sleep_spec = GPIO_DT_SPEC_INST_GET(n, sleep_gpios),                               \
		.wakeup_spec = GPIO_DT_SPEC_INST_GET(n, wakeup_gpios),                             \
		.adc_spec = ADC_DT_SPEC_INST_GET(n),                                               \
		.sleep_timeout = DT_INST_PROP(n, sleep_timeout),                                   \
		.vin_threshold = DT_INST_PROP(n, vin_threshold),                                   \
		.policy_interval = DT_INST_PROP(n, policy_interval),                               \
	};                                                                                         \
	static struct ctr_x16_data inst_##n##_data;                                                \
	DEVICE_DT_INST_DEFINE(n, ctr_x16_init, NULL, &inst_##n##_data, &inst_##n##_config,         \
			      POST_KERNEL, CONFIG_CTR_X16_INIT_PRIORITY, &ctr_x16_driver_api);

DT_INST_FOREACH_STATUS_OKAY(CTR_X16_INIT)

/* One CHESTER-X16 per CHESTER: both slots use TWIS1, the one free TWIS instance of the nRF52840 */
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) <= 1,
	     "One CHESTER-X16 per CHESTER (ctr_x16_a or ctr_x16_b): the nRF52840 has one free TWIS "
	     "instance");

#if defined(CONFIG_I2C_NRFX_TWIS)
/* A read offers the map from the read address to its end; the TWIS shim drops a longer one */
BUILD_ASSERT(CONFIG_I2C_NRFX_TWIS_BUF_SIZE >= CTR_X16_MAP_SIZE,
	     "CHESTER-X16: CONFIG_I2C_NRFX_TWIS_BUF_SIZE must hold the register map (256 bytes)");
#endif
