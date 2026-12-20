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
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

/* Standard includes */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#define DT_DRV_COMPAT hardwario_ctr_x17

LOG_MODULE_REGISTER(ctr_x17, CONFIG_CTR_X17_LOG_LEVEL);

/* Input divider R3 (top) / R4 (bottom), both 0.1 % (hardware v1-rc2) */
#define R_TOP_KOHM    180
#define R_BOTTOM_KOHM 10

/* ADS1013: 12-bit differential result, positive full scale */
#define ADC_RESOLUTION 12
#define ADC_RAW_MAX    ((1 << (ADC_RESOLUTION - 1)) - 1)

/* 1 LSB = 1 mV at the ADC input */
BUILD_ASSERT(CTR_X17_VIN_FULL_SCALE_MV ==
		     (R_TOP_KOHM + R_BOTTOM_KOHM) * ADC_RAW_MAX / R_BOTTOM_KOHM,
	     "CTR_X17_VIN_FULL_SCALE_MV does not match the divider");

struct ctr_x17_config {
	const struct gpio_dt_spec adc_en_spec;
	const struct gpio_dt_spec pwr_on_spec;
	const struct gpio_dt_spec en_12v_spec;
	const struct device *adc_dev;
	struct adc_channel_cfg adc_channel_cfg;
	int output_12v_delay;
	int adc_settle_time;
	int vin_line_threshold;
	int vin_valid_min;
	int vin_valid_max;
};

struct ctr_x17_data {
	struct k_mutex lock;
	struct adc_sequence adc_sequence;
	int16_t adc_buf[1];
	bool is_adc_ready;
	bool is_on_5v;
	bool is_on_12v;
};

static inline const struct ctr_x17_config *get_config(const struct device *dev)
{
	return dev->config;
}

static inline struct ctr_x17_data *get_data(const struct device *dev)
{
	return dev->data;
}

static int set_pin(const struct gpio_dt_spec *spec, bool is_on)
{
	int ret = gpio_pin_set_dt(spec, is_on ? 1 : 0);
	if (ret) {
		LOG_ERR("Call `gpio_pin_set_dt` failed: %d", ret);
		return ret;
	}

	return 0;
}

static int set_5v(const struct device *dev, bool is_on)
{
	int ret = set_pin(&get_config(dev)->pwr_on_spec, is_on);
	if (ret) {
		return ret;
	}

	get_data(dev)->is_on_5v = is_on;

	return 0;
}

static int set_12v(const struct device *dev, bool is_on)
{
	int ret = set_pin(&get_config(dev)->en_12v_spec, is_on);
	if (ret) {
		return ret;
	}

	get_data(dev)->is_on_12v = is_on;

	return 0;
}

static int ctr_x17_set_output_(const struct device *dev, enum ctr_x17_output output, bool is_on)
{
	int ret = 0;

	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);

	switch (output) {
	case CTR_X17_OUTPUT_5V:
		if (!is_on && get_data(dev)->is_on_12v) {
			/* The 12 V converter is fed from the 5 V rail: switch it off first */
			ret = set_12v(dev, false);
			if (ret) {
				break;
			}
		}

		ret = set_5v(dev, is_on);
		break;

	case CTR_X17_OUTPUT_12V:
		if (is_on && !get_data(dev)->is_on_5v) {
			ret = set_5v(dev, true);
			if (ret) {
				break;
			}

			/* Let the 5 V rail come up before its second load switch opens */
			k_msleep(get_config(dev)->output_12v_delay);
		}

		ret = set_12v(dev, is_on);
		break;

	default:
		LOG_ERR("Unknown output: %d", output);
		ret = -EINVAL;
		break;
	}

	k_mutex_unlock(&get_data(dev)->lock);

	return ret;
}

static int ctr_x17_get_output_(const struct device *dev, enum ctr_x17_output output, bool *is_on)
{
	int ret = 0;

	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);

	switch (output) {
	case CTR_X17_OUTPUT_5V:
		*is_on = get_data(dev)->is_on_5v;
		break;
	case CTR_X17_OUTPUT_12V:
		*is_on = get_data(dev)->is_on_12v;
		break;
	default:
		LOG_ERR("Unknown output: %d", output);
		ret = -EINVAL;
		break;
	}

	k_mutex_unlock(&get_data(dev)->lock);

	return ret;
}

static enum ctr_x17_vin_state classify_vin(const struct ctr_x17_config *config, int vin_mv,
					   bool clipped)
{
	if (clipped || vin_mv > config->vin_valid_max) {
		return CTR_X17_VIN_STATE_OVERVOLTAGE;
	}

	if (vin_mv >= config->vin_valid_min) {
		return CTR_X17_VIN_STATE_VALID;
	}

	if (vin_mv >= config->vin_line_threshold) {
		return CTR_X17_VIN_STATE_UNRELIABLE;
	}

	return CTR_X17_VIN_STATE_NO_LINE;
}

/* Called with the lock held */
static int setup_adc(const struct device *dev)
{
	if (get_data(dev)->is_adc_ready) {
		return 0;
	}

	if (!device_is_ready(get_config(dev)->adc_dev)) {
		LOG_ERR("ADC not ready");
		return -ENODEV;
	}

	/* The first bus access to the ADS1013: fails when it is missing or at the other address */
	int ret = adc_channel_setup(get_config(dev)->adc_dev, &get_config(dev)->adc_channel_cfg);
	if (ret) {
		LOG_ERR("Call `adc_channel_setup` failed: %d", ret);
		return ret;
	}

	get_data(dev)->is_adc_ready = true;

	return 0;
}

static int ctr_x17_get_vin_voltage_(const struct device *dev, int *vin_voltage_mv,
				    enum ctr_x17_vin_state *state)
{
	int ret;
	int res;

	if (state) {
		*state = CTR_X17_VIN_STATE_UNKNOWN;
	}

	k_mutex_lock(&get_data(dev)->lock, K_FOREVER);

	/* Set up on first use (and again after a failure), so the outputs never depend on it */
	ret = setup_adc(dev);
	if (ret) {
		k_mutex_unlock(&get_data(dev)->lock);
		return ret;
	}

	ret = set_pin(&get_config(dev)->adc_en_spec, true);
	if (ret) {
		k_mutex_unlock(&get_data(dev)->lock);
		return ret;
	}

	k_msleep(get_config(dev)->adc_settle_time);

	ret = adc_read(get_config(dev)->adc_dev, &get_data(dev)->adc_sequence);

	/* Disconnect the divider whatever the result of the measurement */
	res = set_pin(&get_config(dev)->adc_en_spec, false);

	if (ret) {
		LOG_ERR("Call `adc_read` failed: %d", ret);
		k_mutex_unlock(&get_data(dev)->lock);
		return ret;
	}

	if (res) {
		k_mutex_unlock(&get_data(dev)->lock);
		return res;
	}

	int16_t raw = get_data(dev)->adc_buf[0];
	int32_t valp = raw;

	/* Differential channel: the sign takes one bit of the 12-bit result (1 LSB = 1 mV) */
	ret = adc_raw_to_millivolts(adc_ref_internal(get_config(dev)->adc_dev),
				    get_config(dev)->adc_channel_cfg.gain, ADC_RESOLUTION - 1,
				    &valp);
	if (ret) {
		LOG_ERR("Call `adc_raw_to_millivolts` failed: %d", ret);
		k_mutex_unlock(&get_data(dev)->lock);
		return ret;
	}

	*vin_voltage_mv = valp * (R_TOP_KOHM + R_BOTTOM_KOHM) / R_BOTTOM_KOHM;

	if (state) {
		*state = classify_vin(get_config(dev), *vin_voltage_mv, raw >= ADC_RAW_MAX);
	}

	k_mutex_unlock(&get_data(dev)->lock);

	if (raw >= ADC_RAW_MAX) {
		LOG_WRN("VIN at or above the measurement range (%d mV)", *vin_voltage_mv);
	}

	return 0;
}

static int ctr_x17_init(const struct device *dev)
{
	int ret;

	LOG_INF("System initialization");

	k_mutex_init(&get_data(dev)->lock);

#define SETUP_OUTPUT(name)                                                                         \
	do {                                                                                       \
		if (!gpio_is_ready_dt(&get_config(dev)->name##_spec)) {                            \
			LOG_ERR("Device not ready");                                               \
			return -ENODEV;                                                            \
		}                                                                                  \
		ret = gpio_pin_configure_dt(&get_config(dev)->name##_spec, GPIO_OUTPUT_INACTIVE);  \
		if (ret) {                                                                         \
			LOG_ERR("Call `gpio_pin_configure_dt` failed: %d", ret);                   \
			return ret;                                                                \
		}                                                                                  \
	} while (0)

	/* Both outputs off and the divider disconnected until the application asks */
	SETUP_OUTPUT(en_12v);
	SETUP_OUTPUT(pwr_on);
	SETUP_OUTPUT(adc_en);

#undef SETUP_OUTPUT

	/* The ADC is set up by the first measurement */
	get_data(dev)->adc_sequence.buffer = get_data(dev)->adc_buf;
	get_data(dev)->adc_sequence.buffer_size = sizeof(get_data(dev)->adc_buf);

	return 0;
}

static const struct ctr_x17_driver_api ctr_x17_driver_api = {
	.set_output = ctr_x17_set_output_,
	.get_output = ctr_x17_get_output_,
	.get_vin_voltage = ctr_x17_get_vin_voltage_,
};

/* ADS1013: no multiplexer and no PGA - differential AIN0-AIN1 (AIN1 is grounded on the module),
 * gain 1, internal reference (full scale 2.048 V)
 */
#define CTR_X17_INIT(n)                                                                            \
	BUILD_ASSERT(DT_INST_PROP(n, vin_line_threshold) < DT_INST_PROP(n, vin_valid_min) &&       \
			     DT_INST_PROP(n, vin_valid_min) < DT_INST_PROP(n, vin_valid_max),      \
		     "CHESTER-X17: VIN thresholds out of order");                                  \
	static const struct ctr_x17_config inst_##n##_config = {                                   \
		.adc_en_spec = GPIO_DT_SPEC_INST_GET(n, adc_en_gpios),                             \
		.pwr_on_spec = GPIO_DT_SPEC_INST_GET(n, pwr_on_gpios),                             \
		.en_12v_spec = GPIO_DT_SPEC_INST_GET(n, en_12v_gpios),                             \
		.adc_dev = DEVICE_DT_GET(DT_INST_PHANDLE(n, adc)),                                 \
		.adc_channel_cfg = {.gain = ADC_GAIN_1,                                            \
				    .reference = ADC_REF_INTERNAL,                                 \
				    .acquisition_time = ADC_ACQ_TIME_DEFAULT,                      \
				    .channel_id = 0,                                               \
				    .differential = 1},                                            \
		.output_12v_delay = DT_INST_PROP(n, output_12v_delay),                             \
		.adc_settle_time = DT_INST_PROP(n, adc_settle_time),                               \
		.vin_line_threshold = DT_INST_PROP(n, vin_line_threshold),                         \
		.vin_valid_min = DT_INST_PROP(n, vin_valid_min),                                   \
		.vin_valid_max = DT_INST_PROP(n, vin_valid_max),                                   \
	};                                                                                         \
	static struct ctr_x17_data inst_##n##_data = {                                             \
		.adc_sequence = {.channels = BIT(0), .resolution = ADC_RESOLUTION},                \
	};                                                                                         \
	DEVICE_DT_INST_DEFINE(n, ctr_x17_init, NULL, &inst_##n##_data, &inst_##n##_config,         \
			      POST_KERNEL, CONFIG_CTR_X17_INIT_PRIORITY, &ctr_x17_driver_api);

DT_INST_FOREACH_STATUS_OKAY(CTR_X17_INIT)

/* Both slots point at the 0x4a ADS1013 unless the application moves one module to 0x49 */
#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(ctr_x17_a)) &&                                            \
	DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(ctr_x17_b))
BUILD_ASSERT(!DT_SAME_NODE(DT_PHANDLE(DT_NODELABEL(ctr_x17_a), adc),
			   DT_PHANDLE(DT_NODELABEL(ctr_x17_b), adc)),
	     "CHESTER-X17 in both slots needs two ADS1013 addresses: cut S1 on the module in "
	     "slot B and point ctr_x17_b at ctr_x17_ads1013_49 (see the ctr_x17_b shield)");
#endif
