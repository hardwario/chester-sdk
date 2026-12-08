/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_LRW_SERIES_H_
#define APP_LRW_SERIES_H_

#include "feature.h"

#include <stdbool.h>

#if defined(FEATURE_SUBSYSTEM_LRW) && defined(FEATURE_HARDWARE_CHESTER_X0_A)

#ifdef __cplusplus
extern "C" {
#endif

/* Sends completed counter series blocks on fPort 3 (no-op unless `counter-series` is set) */
int app_lrw_series_send(void);

/* Result of a ctr_lrw send, from the LRW event handler */
void app_lrw_series_on_send(int corr_id, bool ok);

#ifdef __cplusplus
}
#endif

#endif /* FEATURE_SUBSYSTEM_LRW && FEATURE_HARDWARE_CHESTER_X0_A */

#endif /* APP_LRW_SERIES_H_ */
