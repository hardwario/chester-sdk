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
typedef int (*ctr_x17_api_get_line_voltage)(const struct device *dev, int *line_voltage_mv);

/** @private */
struct ctr_x17_driver_api {
	ctr_x17_api_set_output set_output;
	ctr_x17_api_get_output get_output;
	ctr_x17_api_get_line_voltage get_line_voltage;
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
 * @brief Measure the voltage of the input line.
 *
 * Connects the input divider (ADC_EN), waits `adc-settle-time`, reads the ADS1013 and
 * disconnects the divider again. The result is the voltage on VIN behind the input protection
 * diode, i.e. the +VIN terminal minus the diode drop (about 0.3-0.5 V); about 0 mV when no line
 * is connected.
 *
 * The ADS1013 full scale (2.048 V) behind the 180k / 10k divider limits the range to about
 * 38.9 V, above the 28 V input rating; at full scale the function returns the clipped value and
 * -ERANGE.
 *
 * The ADS1013 is set up by the first call, so the outputs work without it. When that fails (the
 * ADS1013 is missing or at the other I2C address), the function returns the error and tries
 * again on the next call.
 *
 * @retval 0 on success
 * @retval -ERANGE when the input is at or above the measurement range (value still written)
 * @retval -ENODEV when the ADC device is not ready
 * @retval -errno other negative error code, e.g. when the ADS1013 does not answer
 */
static inline int ctr_x17_get_line_voltage(const struct device *dev, int *line_voltage_mv)
{
	const struct ctr_x17_driver_api *api = (const struct ctr_x17_driver_api *)dev->api;

	return api->get_line_voltage(dev, line_voltage_mv);
}

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CHESTER_INCLUDE_DRIVERS_CTR_X17_H_ */
