/*
 * Copyright (c) 2025 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */
#include "app_lrw.h"
#include "app_config.h"
#include "app_data.h"

#include <chester/ctr_encode_lrw.h>
#include <chester/ctr_power.h>

/* Standard includes */
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

LOG_MODULE_REGISTER(app_lrw, LOG_LEVEL_DBG);

#if defined(FEATURE_SUBSYSTEM_LRW)

int app_lrw_encode(struct ctr_buf *buf)
{
	int ret = 0;

	ctr_buf_reset(buf);

	app_data_lock();

	uint16_t header = 0;

	header |= IS_ENABLED(FEATURE_SUBSYSTEM_POWER) ? BIT(0) : 0;
	header |= IS_ENABLED(CONFIG_CTR_ACCEL) ? BIT(1) : 0;
	header |= IS_ENABLED(CONFIG_CTR_THERM) ? BIT(2) : 0;
	// TODO - not implemented yet FEATURE_HARDWARE_CHESTER_S1
	// header |= IS_ENABLED(FEATURE_HARDWARE_CHESTER_S1) ? BIT(3) : 0;
	header |= IS_ENABLED(FEATURE_HARDWARE_CHESTER_S2) ? BIT(4) : 0;
	header |= IS_ENABLED(FEATURE_SUBSYSTEM_DS18B20) ? BIT(5) : 0;
	header |= IS_ENABLED(FEATURE_HARDWARE_CHESTER_RTD_A) ||
				  IS_ENABLED(FEATURE_HARDWARE_CHESTER_RTD_B)
			  ? BIT(6)
			  : 0;
	// Bit 7 is reserved for extended header
	header |= IS_ENABLED(FEATURE_SUBSYSTEM_BLE_TAG) ? BIT(8) : 0;
	header |= IS_ENABLED(FEATURE_SUBSYSTEM_SOIL_SENSOR) ? BIT(9) : 0;
	header |= IS_ENABLED(FEATURE_HARDWARE_CHESTER_TC_A) ||
				  IS_ENABLED(FEATURE_HARDWARE_CHESTER_TC_B)
			  ? BIT(10)
			  : 0;
#if defined(FEATURE_SUBSYSTEM_POWER)
	/* Field BACKUP: external power line (CHESTER-Z), same block as push/current/control */
	header |= ctr_power_get_source() != CTR_POWER_SOURCE_NONE ? BIT(11) : 0;
#endif

	// If we used extended header
	if (header >= BIT(8)) {
		header |= BIT(7); // Set extended header flag
	}

	// Write standard header
	ret |= ctr_buf_append_u8(buf, header);

	// Write extended header if needed
	if (header & BIT(7)) {
		ret |= ctr_buf_append_u8(buf, 0xffff & (header >> 8));
	}

#if defined(FEATURE_SUBSYSTEM_POWER)
	ret |= ctr_power_lrw_encode(buf);
#endif

#if defined(CONFIG_CTR_ACCEL)
	CTR_ENCODE_LRW_ACCEL(buf);
#endif

#if defined(CONFIG_CTR_THERM)
	CTR_ENCODE_LRW_THERM(buf);
#endif

#if defined(FEATURE_HARDWARE_CHESTER_S1)
	// TODO - not implemented yet
	// CTR_ENCODE_LRW_S1(buf);
#endif

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	CTR_ENCODE_LRW_S2(buf);
#endif

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	CTR_ENCODE_LRW_W1_THERM(buf);
#endif

#if defined(FEATURE_HARDWARE_CHESTER_RTD_A) || defined(FEATURE_HARDWARE_CHESTER_RTD_B)
	CTR_ENCODE_LRW_RTD_THERM(buf);
#endif

#if defined(FEATURE_SUBSYSTEM_BLE_TAG)
	CTR_ENCODE_LRW_BLE_TAG(buf);
#endif

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	CTR_ENCODE_LRW_SOIL_SENSOR(buf);
#endif

#if defined(FEATURE_HARDWARE_CHESTER_TC_A) || defined(FEATURE_HARDWARE_CHESTER_TC_B)
	CTR_ENCODE_LRW_TC_THERM(buf);
#endif

#if defined(FEATURE_SUBSYSTEM_POWER)
	if (header & BIT(11)) {
		ret |= ctr_power_lrw_encode_external(buf);
	}
#endif

	app_data_unlock();

	if (ret) {
		return -EFAULT;
	}

	return 0;
}
#endif /* defined(FEATURE_SUBSYSTEM_LRW) */
