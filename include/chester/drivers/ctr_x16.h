/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef CHESTER_INCLUDE_DRIVERS_CTR_X16_H_
#define CHESTER_INCLUDE_DRIVERS_CTR_X16_H_

/* Zephyr includes */
#include <zephyr/device.h>
#include <zephyr/sys/util.h>

/* Standard includes */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup ctr_x16 ctr_x16
 * @{
 *
 * The CHESTER-X16 makes the CHESTER a device on a host's 1-Wire bus. The host talks to the
 * DS28E17 bridge of the module, which reads and writes the CHESTER as an I2C target at 0x12 on
 * a dedicated bus (one CHESTER-X16 per CHESTER: the nRF52840 has one free TWIS instance). The
 * CHESTER answers with a register map of 256 bytes, little-endian, in four blocks (HPS.261005.01,
 * Data Model):
 *
 * - 0x00 identity, 0x20 status: kept by the driver,
 * - 0x40 measurements: filled by the application with ctr_x16_set_measurements(),
 * - 0x80 commands: written by the host.
 *
 * The host reads with Write, Read Data With Stop (DS28E17 command 2Dh): the register address,
 * then up to 255 bytes from it. It writes with Write Data With Stop (4Bh): the register address,
 * then the data; only the command block takes data. A read without a write (87h) starts at the
 * address of the last write. New fields are only appended and the map version is raised.
 *
 * Host requirements (HPS.261005.01, What the host must do). The remote 1-Wire host:
 *
 * - Repeats a reset that found no device. After the bridge has slept, the first reset may only
 *   wake it: the wake-up takes 300 us typical, with no maximum specified, and misses that reset's
 *   presence window. With the solder bridge S1 closed the host's reset pulse itself wakes the
 *   bridge; with S1 open the bridge answers again once the driver has pulsed WAKEUP, at its next
 *   power policy run (after the host's own Enable Sleep Mode, 1Eh, up to policy-interval later).
 * - Writes 00h with Write Configuration (D2h) after every power-up of the bridge: SPD 00b,
 *   100 kHz, the CHESTER standard. The DS28E17 starts at 400 kHz, and it runs from the CHESTER's
 *   VDD, so this means after every loss of the CHESTER's supply too. Until then the target also
 *   accepts 400 kHz.
 * - Never sets 900 kHz (SPD 10b): it is outside the DS28E17's I2C timing table and above the
 *   400 kHz that the TWIS target supports.
 */

/** Version of the register map */
#define CTR_X16_MAP_VERSION 1

/** Size of the register map in bytes */
#define CTR_X16_MAP_SIZE 256

/* Identity block */
/** u16: version of the register map (CTR_X16_MAP_VERSION) */
#define CTR_X16_REG_MAP_VERSION   0x00
/** u32: CHESTER serial number, 0 when unknown */
#define CTR_X16_REG_SERIAL_NUMBER 0x02
/** char[16]: firmware version, padded with NUL */
#define CTR_X16_REG_FW_VERSION    0x06
/** u32: uptime in seconds at the moment of the read */
#define CTR_X16_REG_UPTIME        0x16

/* Status block */
/** u8: power source, see enum ctr_x16_power_source */
#define CTR_X16_REG_POWER_SOURCE    0x20
/** u8: bridge flags, see CTR_X16_BRIDGE_FLAG_* */
#define CTR_X16_REG_BRIDGE_FLAGS    0x21
/** u16: battery voltage in millivolts, set by the application; 0 when unknown */
#define CTR_X16_REG_BATTERY_VOLTAGE 0x22
/** u16: +VIN terminal voltage in millivolts */
#define CTR_X16_REG_VIN_VOLTAGE     0x24
/** u16: error flags, see CTR_X16_ERROR_* */
#define CTR_X16_REG_ERROR_FLAGS     0x26
/** u32: age of the status block in seconds at the moment of the read */
#define CTR_X16_REG_STATUS_AGE      0x28

/* Measurement block */
/** u32: sequence counter of the measurements, 0 before the first one */
#define CTR_X16_REG_MEAS_SEQUENCE 0x40
/** u32: age of the measurements in seconds at the moment of the read */
#define CTR_X16_REG_MEAS_AGE      0x44
/** u8: length of the measurement data in bytes */
#define CTR_X16_REG_MEAS_LENGTH   0x48
/** u8[CTR_X16_MEAS_DATA_MAX]: measurement data of the application */
#define CTR_X16_REG_MEAS_DATA     0x49
/** Maximum length of the measurement data in bytes */
#define CTR_X16_MEAS_DATA_MAX     (0x80 - CTR_X16_REG_MEAS_DATA)

/* Command block (written by the host) */
/**
 * u16: sleep timeout of the bridge in milliseconds on battery with S1 closed; 0 = awake. A
 * non-zero value below 250 counts as 250: the bridge may still be sending the data of its last
 * I2C read to the host.
 */
#define CTR_X16_REG_SLEEP_TIMEOUT 0x80
/** u8: write non-zero to ask the application for a measurement; reads 1 until it is handled */
#define CTR_X16_REG_MEAS_REQUEST  0x82

/** Bridge flag: S1 is closed (seen on GP3), the host's bus activity wakes the bridge */
#define CTR_X16_BRIDGE_FLAG_WAKE_ON_BUS BIT(0)
/** Bridge flag: the bridge is put to sleep after the sleep timeout (battery and S1 closed) */
#define CTR_X16_BRIDGE_FLAG_SLEEPS      BIT(1)

/** Error flag: the ADS1013 does not answer at its devicetree address */
#define CTR_X16_ERROR_ADC_NOT_FOUND  BIT(0)
/** Error flag: the last +VIN measurement failed */
#define CTR_X16_ERROR_ADC_READ       BIT(1)
/** Error flag: +VIN at or above the measurement range */
#define CTR_X16_ERROR_VIN_RANGE      BIT(2)
/**
 * Error flag: the last write of the host with data went outside the command block and was
 * dropped; the next write with data sets or clears it (a register address alone leaves it)
 */
#define CTR_X16_ERROR_WRITE_REJECTED BIT(3)

enum ctr_x16_power_source {
	/** Not measured yet */
	CTR_X16_POWER_SOURCE_UNKNOWN = 0,
	/** No voltage on +VIN, the CHESTER runs on its battery */
	CTR_X16_POWER_SOURCE_BATTERY = 1,
	/** External supply on +VIN */
	CTR_X16_POWER_SOURCE_VIN = 2,
};

struct ctr_x16_status {
	/** Power source from the last +VIN measurement */
	enum ctr_x16_power_source power_source;
	/** Last +VIN voltage in millivolts */
	int vin_voltage_mv;
	/** The bridge is (as far as the driver knows) awake */
	bool bridge_awake;
	/** S1 is closed (seen on GP3): the host's bus activity wakes the bridge */
	bool wake_on_bus;
	/** Sleep timeout in use in milliseconds (0 = awake, otherwise at least 250) */
	int sleep_timeout_ms;
	/** Number of transactions on the dedicated bus since start */
	uint32_t transactions;
	/** Time since the last transaction in milliseconds, -1 before the first one */
	int64_t last_transaction_age_ms;
	/** Error flags of the status block (CTR_X16_ERROR_*) */
	uint16_t error_flags;
};

/**
 * @brief Callback for a measurement request of the host.
 *
 * Called from the system work queue after the host has written the measurement request of the
 * command block. The application measures and calls ctr_x16_set_measurements().
 */
typedef void (*ctr_x16_meas_request_cb)(const struct device *dev, void *user_data);

/** @private */
typedef int (*ctr_x16_api_set_measurements)(const struct device *dev, const void *data, size_t len);
/** @private */
typedef int (*ctr_x16_api_set_battery_voltage)(const struct device *dev, int battery_voltage_mv);
/** @private */
typedef int (*ctr_x16_api_set_meas_request_cb)(const struct device *dev, ctr_x16_meas_request_cb cb,
					       void *user_data);
/** @private */
typedef int (*ctr_x16_api_get_vin_voltage)(const struct device *dev, int *vin_voltage_mv);
/** @private */
typedef int (*ctr_x16_api_get_status)(const struct device *dev, struct ctr_x16_status *status);
/** @private */
typedef int (*ctr_x16_api_wake)(const struct device *dev);
/** @private */
typedef int (*ctr_x16_api_sleep)(const struct device *dev);
/** @private */
typedef int (*ctr_x16_api_get_map)(const struct device *dev, uint8_t *buf, size_t len);

/** @private */
struct ctr_x16_driver_api {
	ctr_x16_api_set_measurements set_measurements;
	ctr_x16_api_set_battery_voltage set_battery_voltage;
	ctr_x16_api_set_meas_request_cb set_meas_request_cb;
	ctr_x16_api_get_vin_voltage get_vin_voltage;
	ctr_x16_api_get_status get_status;
	ctr_x16_api_wake wake;
	ctr_x16_api_sleep sleep;
	ctr_x16_api_get_map get_map;
};

/**
 * @brief Publish the measurements of the application in the measurement block.
 *
 * Copies the data, raises the sequence counter and restarts the age of the block. The layout of
 * the data is the application's (to be agreed with the host).
 *
 * @retval 0 on success
 * @retval -EINVAL when the data is longer than CTR_X16_MEAS_DATA_MAX
 */
static inline int ctr_x16_set_measurements(const struct device *dev, const void *data, size_t len)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->set_measurements(dev, data, len);
}

/**
 * @brief Set the battery voltage of the status block (0 = unknown).
 *
 * While the power source is CTR_X16_POWER_SOURCE_VIN, write 0 or keep the last value measured on
 * battery. On a CHESTER-M the battery measurement (ctr_batt) reads the +V rail, which the
 * CHESTER-X16 drives at about 4.0 to 4.5 V while +VIN is present, and its load test loads the
 * output of the module, not the cells.
 *
 * @retval 0 on success
 * @retval -EINVAL for a negative voltage or one above 65535 mV
 */
static inline int ctr_x16_set_battery_voltage(const struct device *dev, int battery_voltage_mv)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->set_battery_voltage(dev, battery_voltage_mv);
}

/**
 * @brief Register the callback for measurement requests of the host (NULL removes it).
 *
 * @retval 0 on success
 */
static inline int ctr_x16_set_meas_request_cb(const struct device *dev, ctr_x16_meas_request_cb cb,
					      void *user_data)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->set_meas_request_cb(dev, cb, user_data);
}

/**
 * @brief Measure the +VIN terminal voltage now.
 *
 * Reads the ADS1013 that io-channels points at (0x4a with the address bridge S2 connected, as
 * delivered; 0x49 with S2 cut, set in the application overlay) through the 330k / 22k divider,
 * which covers 0 to about 32.7 V with 16 mV per step. A failed read is retried once at the same
 * address; no other address is tried, because it may belong to another module. The divider sits
 * ahead of the input diode, so the value is the terminal voltage. Also updates the status block.
 *
 * Accuracy: about +-1 % over temperature at the top of the range (divider ratio +-0.19 %, the
 * different temperature coefficients of its two resistors up to about +-0.5 % at -20 and +60 C,
 * ADS1013 gain error up to 0.25 %). The driver applies the nominal ratio 1/16 without correction.
 *
 * @retval 0 on success
 * @retval -EIO when the ADS1013 does not answer or the read fails
 * @retval -ERANGE when +VIN is at or above the measurement range (value still written)
 */
static inline int ctr_x16_get_vin_voltage(const struct device *dev, int *vin_voltage_mv)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->get_vin_voltage(dev, vin_voltage_mv);
}

/**
 * @brief Get the state of the module.
 *
 * @retval 0 on success
 */
static inline int ctr_x16_get_status(const struct device *dev, struct ctr_x16_status *status)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->get_status(dev, status);
}

/**
 * @brief Wake the bridge with a rising edge on WAKEUP.
 *
 * The edge comes from the internal pull-up of GP3, which is never driven. GP3 is read first: when
 * it reads high, S1 is closed and the call returns -ENOTSUP.
 *
 * @retval 0 on success
 * @retval -ENOTSUP when S1 is closed: WAKEUP is part of the host's bus, only the host wakes the
 *         bridge
 */
static inline int ctr_x16_wake(const struct device *dev)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->wake(dev);
}

/**
 * @brief Put the bridge to sleep with a falling edge on SLEEP.
 *
 * With S1 open the power policy wakes the bridge again at its next run, unless the application
 * has disabled the policy (CONFIG_CTR_X16_POWER_POLICY).
 *
 * @retval 0 on success
 */
static inline int ctr_x16_sleep(const struct device *dev)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->sleep(dev);
}

/**
 * @brief Copy the register map as the host would read it now.
 *
 * @retval 0 on success
 */
static inline int ctr_x16_get_map(const struct device *dev, uint8_t *buf, size_t len)
{
	const struct ctr_x16_driver_api *api = (const struct ctr_x16_driver_api *)dev->api;

	return api->get_map(dev, buf, len);
}

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CHESTER_INCLUDE_DRIVERS_CTR_X16_H_ */
