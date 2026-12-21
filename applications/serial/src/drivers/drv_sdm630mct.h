/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef DRV_SDM630MCT_H_
#define DRV_SDM630MCT_H_

/**
 * @file drv_sdm630mct.h
 * @brief Eastron SDM630MCT 3-phase energy meter driver (CT connected)
 *
 * All values are input registers (FC04), Float32 with the most significant register
 * first (the meter's default register order). The meter reports primary values: the CT
 * ratio is set in the meter itself, the driver does not scale for it.
 * Communication: default 9600 baud, 8N1, address 1 (set on the meter).
 */

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SDM630MCT data structure (3-phase); powers in kW / kVA / kvar, energies in kWh */
struct app_data_sdm630mct {
	float power;
	float power_apparent; /* sum, kVA */
	float power_reactive; /* sum, kvar */
	float power_factor;   /* sum PF */
	float frequency;
	float energy_in;  /* total import kWh */
	float energy_out; /* total export kWh */
	float voltage_l1, current_l1, power_l1, power_factor_l1;
	float voltage_l2, current_l2, power_l2, power_factor_l2;
	float voltage_l3, current_l3, power_l3, power_factor_l3;
	uint32_t last_sample;
	uint32_t error_count;
	bool valid;
};

/* Sample record (slot record ring, encoded to CBOR) */
struct sdm630mct_sample {
	uint64_t timestamp;
	float power;
	float power_apparent;
	float power_reactive;
	float power_factor;
	float frequency;
	float energy_in;
	float energy_out;
	float voltage_l1, voltage_l2, voltage_l3;
	float current_l1, current_l2, current_l3;
	float power_l1, power_l2, power_l3;
	float power_factor_l1, power_factor_l2, power_factor_l3;
};

struct app_driver_slot;

/* Latest data of a slot (caller holds slot->lock) */
const struct app_data_sdm630mct *sdm630mct_get_data(const struct app_driver_slot *slot);

#ifdef __cplusplus
}
#endif

#endif /* DRV_SDM630MCT_H_ */
