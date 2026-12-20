/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef CHESTER_INCLUDE_DRIVERS_CTR_X17_H_
#define CHESTER_INCLUDE_DRIVERS_CTR_X17_H_

/* Zephyr includes */
#include <zephyr/device.h>

/* Standard includes */
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup ctr_x17 ctr_x17
 * @{
 */

enum ctr_x17_output {
	/** 5 V output (PWR_ON) */
	CTR_X17_OUTPUT_5V = 0,
	/** 12 V output (EN_12V), made from the 5 V rail */
	CTR_X17_OUTPUT_12V = 1,
};

/** ADC full scale on VIN (2047 x 19 mV); a reading at this value is a lower bound */
#define CTR_X17_VIN_FULL_SCALE_MV 38893

enum ctr_x17_vin_state {
	/** No measurement: the call failed */
	CTR_X17_VIN_STATE_UNKNOWN = 0,
	/** VIN below `vin-line-threshold` (default 1.0 V): no line connected */
	CTR_X17_VIN_STATE_NO_LINE = 1,
	/** VIN from `vin-line-threshold` to below `vin-valid-min` (default 1.0-5.0 V): residual
	 * charge after unplugging, a supply below the 6 V rating, or the divider switch not fully
	 * on; not a line voltage
	 */
	CTR_X17_VIN_STATE_UNRELIABLE = 2,
	/** VIN from `vin-valid-min` to `vin-valid-max` (default 5.0-30 V): valid line voltage */
	CTR_X17_VIN_STATE_VALID = 3,
	/** VIN above `vin-valid-max` (default 30 V) or at ADC full scale: over-voltage, the module
	 * is outside its rating
	 */
	CTR_X17_VIN_STATE_OVERVOLTAGE = 4,
};

/** @private */
typedef int (*ctr_x17_api_set_output)(const struct device *dev, enum ctr_x17_output output,
				      bool is_on);
/** @private */
typedef int (*ctr_x17_api_get_output)(const struct device *dev, enum ctr_x17_output output,
				      bool *is_on);
/** @private */
typedef int (*ctr_x17_api_get_vin_voltage)(const struct device *dev, int *vin_voltage_mv,
					   enum ctr_x17_vin_state *state);

/** @private */
struct ctr_x17_driver_api {
	ctr_x17_api_set_output set_output;
	ctr_x17_api_get_output get_output;
	ctr_x17_api_get_vin_voltage get_vin_voltage;
};

/**
 * @brief Switch an output on or off.
 *
 * The 12 V converter is supplied from the 5 V rail, so the outputs depend on each other:
 * - switching the 12 V output on also switches the 5 V output on (when it is off, the 12 V
 *   output follows after the `output-12v-delay` of the devicetree node),
 * - switching the 5 V output off also switches the 12 V output off (12 V first),
 * - switching the 12 V output off leaves the 5 V output as it is.
 *
 * @retval 0 on success
 * @retval -EINVAL for an unknown output
 */
static inline int ctr_x17_set_output(const struct device *dev, enum ctr_x17_output output,
				     bool is_on)
{
	const struct ctr_x17_driver_api *api = (const struct ctr_x17_driver_api *)dev->api;

	return api->set_output(dev, output, is_on);
}

/**
 * @brief Read back the requested state of an output.
 *
 * @retval 0 on success
 * @retval -EINVAL for an unknown output
 */
static inline int ctr_x17_get_output(const struct device *dev, enum ctr_x17_output output,
				     bool *is_on)
{
	const struct ctr_x17_driver_api *api = (const struct ctr_x17_driver_api *)dev->api;

	return api->get_output(dev, output, is_on);
}

/**
 * @brief Measure VIN, the input voltage behind the input diode D1, and classify it.
 *
 * Connects the input divider (ADC_EN), waits `adc-settle-time`, reads the ADS1013 and
 * disconnects the divider again. The result is the +VIN terminal voltage less the D1 forward
 * voltage: about 0.3 V with only the module's own consumption, about 0.4 V with the CHESTER awake
 * and the outputs off, about 0.45 V with a 25 mA 12 V sensor and up to about 0.7 V at full output
 * load (PMEG6010ELR, 25 °C; 0.17-0.72 V over -40 to +85 °C). Below about 5 V, and for a while
 * after the line is removed, the value is not a line voltage.
 *
 * The state compares the reading with the thresholds of the devicetree node (`vin-line-threshold`,
 * `vin-valid-min`, `vin-valid-max`; defaults 1.0 V, 5.0 V and 30 V for hardware v1-rc2). They
 * apply to VIN behind D1. Each call classifies its own measurement, with no hysteresis: a caller
 * that polls should debounce, e.g. act on two equal states in a row.
 *
 * The ADS1013 full scale (2.048 V) behind the 180k / 10k divider limits the range to
 * CTR_X17_VIN_FULL_SCALE_MV (about 38.9 V) on VIN, above the 28 V input rating. A reading at
 * full scale is clipped, so it is a lower bound, and its state is CTR_X17_VIN_STATE_OVERVOLTAGE.
 *
 * The ADS1013 is set up by the first call, so the outputs work without it. When that fails (the
 * ADS1013 is missing or at the other I2C address), the function returns the error and tries
 * again on the next call.
 *
 * @param[out] vin_voltage_mv VIN behind D1 in millivolts, written for every completed measurement
 *             whatever the state
 * @param[out] state Line state of the measurement, CTR_X17_VIN_STATE_UNKNOWN when it failed; may
 *             be NULL
 *
 * @retval 0 the measurement completed; see @p state
 * @retval -ENODEV when the ADC device is not ready
 * @retval -errno other negative error code, e.g. when the ADS1013 does not answer
 */
static inline int ctr_x17_get_vin_voltage(const struct device *dev, int *vin_voltage_mv,
					  enum ctr_x17_vin_state *state)
{
	const struct ctr_x17_driver_api *api = (const struct ctr_x17_driver_api *)dev->api;

	return api->get_vin_voltage(dev, vin_voltage_mv, state);
}

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CHESTER_INCLUDE_DRIVERS_CTR_X17_H_ */
