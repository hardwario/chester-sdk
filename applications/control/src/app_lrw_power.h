/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_LRW_POWER_H_
#define APP_LRW_POWER_H_

#include "feature.h"

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_SUBSYSTEM_POWER)

#include <chester/ctr_power.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sends a power line change (external supply on/off) as an fPort 3 event packet */
int app_lrw_power_send_event(const struct ctr_power_event *event);

#ifdef __cplusplus
}
#endif

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_SUBSYSTEM_POWER */

#endif /* APP_LRW_POWER_H_ */
