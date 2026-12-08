/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_TOTALIZER_H_
#define APP_TOTALIZER_H_

#ifdef __cplusplus
extern "C" {
#endif

/* Restore counter totalizers from flash into the allocated counter channels.
 * Call once after the counter channels are initialized. */
int app_totalizer_restore(void);

/* A counter changed: persist it right away when the last save is older than
 * the minimum save interval, otherwise once that interval has elapsed. */
void app_totalizer_notify(void);

/* Persist now (e.g. after a shell reset), bypassing the rate limit. */
void app_totalizer_save_now(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_TOTALIZER_H_ */
