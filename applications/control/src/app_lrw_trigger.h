/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_LRW_TRIGGER_H_
#define APP_LRW_TRIGGER_H_

#include "feature.h"

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_HARDWARE_CHESTER_X0_A)

#include "app_data.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LRW_TRIGGER_MAX_EVENTS 10

int app_lrw_trigger_send(void);

#ifdef __cplusplus
}
#endif

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_HARDWARE_CHESTER_X0_A */

#endif /* APP_LRW_TRIGGER_H_ */
