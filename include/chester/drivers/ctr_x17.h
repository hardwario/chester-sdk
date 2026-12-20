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

/** @private */
typedef int (*ctr_x17_api_set_output)(const struct device *dev, enum ctr_x17_output output,
				      bool is_on);
/** @private */
typedef int (*ctr_x17_api_get_output)(const struct device *dev, enum ctr_x17_output output,
				      bool *is_on);
/** @private */
typedef int (*ctr_x17_api_get_vin_voltage)(const struct device *dev, int *vin_voltage_mv);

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
 * @brief Measure VIN, the input voltage behind the input diode D1.
 *
 * Connects the input divider (ADC_EN), waits `adc-settle-time`, reads the ADS1013 and
 * disconnects the divider again. The result is the +VIN terminal voltage less the D1 forward
 * voltage: about 0.3 V with only the module's own consumption, about 0.4 V with the CHESTER awake
 * and the outputs off, about 0.45 V with a 25 mA 12 V sensor and up to about 0.7 V at full output
 * load (PMEG6010ELR, 25 °C; 0.17-0.72 V over -40 to +85 °C). Below about 5 V, and for a while
 * after the line is removed, the value is not a line voltage.
 *
 * The ADS1013 full scale (2.048 V) behind the 180k / 10k divider limits the range to about
 * 38.9 V on VIN, above the 28 V input rating; at full scale the function returns the clipped
 * value and -ERANGE.
 *
 * The ADS1013 is set up by the first call, so the outputs work without it. When that fails (the
 * ADS1013 is missing or at the other I2C address), the function returns the error and tries
 * again on the next call.
 *
 * @param[out] vin_voltage_mv VIN behind D1 in millivolts
 *
 * @retval 0 on success
 * @retval -ERANGE when VIN is at or above the measurement range (value still written)
 * @retval -ENODEV when the ADC device is not ready
 * @retval -errno other negative error code, e.g. when the ADS1013 does not answer
 */
static inline int ctr_x17_get_vin_voltage(const struct device *dev, int *vin_voltage_mv)
{
	const struct ctr_x17_driver_api *api = (const struct ctr_x17_driver_api *)dev->api;

	return api->get_vin_voltage(dev, vin_voltage_mv);
}

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CHESTER_INCLUDE_DRIVERS_CTR_X17_H_ */
