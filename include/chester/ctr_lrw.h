/*
 * Copyright (c) 2023 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef CHESTER_INCLUDE_CTR_LRW_H_
#define CHESTER_INCLUDE_CTR_LRW_H_

/* Standard includes */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup ctr_lrw ctr_lrw
 * @{
 */

enum ctr_lrw_event {
	CTR_LRW_EVENT_FAILURE = -1,
	CTR_LRW_EVENT_START_OK = 0,
	CTR_LRW_EVENT_START_ERR = 1,
	CTR_LRW_EVENT_JOIN_OK = 2,
	CTR_LRW_EVENT_JOIN_ERR = 3,
	CTR_LRW_EVENT_SEND_OK = 4,
	CTR_LRW_EVENT_SEND_ERR = 5,
	/* A downlink with a payload arrived (see struct ctr_lrw_data_recv) */
	CTR_LRW_EVENT_RECV = 6,
};

struct ctr_lrw_data_start_ok {
	int corr_id;
};

struct ctr_lrw_data_start_err {
	int corr_id;
};

struct ctr_lrw_data_join_ok {
	int corr_id;
};

struct ctr_lrw_data_join_err {
	int corr_id;
};

struct ctr_lrw_data_send_ok {
	int corr_id;
};

struct ctr_lrw_data_send_err {
	int corr_id;
};

/**
 * Downlink payload of CTR_LRW_EVENT_RECV.
 *
 * The event is delivered from the system work queue, so the callback must not block, and
 * @p buf is valid only while the callback runs: copy what you need. The payload is binary
 * and may contain zero bytes; use @p len, never strlen().
 *
 * Downlinks need Class C: the modem link then stays open once the modem is set up, so a
 * downlink is received whenever the network sends one. In Class A an unconfirmed send closes
 * the link as soon as the modem accepts it, before the receive windows open; a confirmed send
 * keeps it open until +ACK/+NOACK, and a downlink that comes with the ACK is received only if
 * its lines arrive before the link closes. Not reliable: keeping the link open through the
 * windows is not implemented.
 *
 * Payloads longer than 127 bytes are not received (the modem's hex line would exceed the
 * interface line buffer).
 */
struct ctr_lrw_data_recv {
	int port;
	const void *buf;
	size_t len;
};

union ctr_lrw_event_data {
	struct ctr_lrw_data_start_ok start_ok;
	struct ctr_lrw_data_start_err start_err;
	struct ctr_lrw_data_join_ok join_ok;
	struct ctr_lrw_data_join_err join_err;
	struct ctr_lrw_data_send_ok send_ok;
	struct ctr_lrw_data_send_err send_err;
	struct ctr_lrw_data_recv recv;
};

/**
 * Event callback. CTR_LRW_EVENT_RECV comes from the system work queue, every other event from
 * the ctr_lrw thread. Calls are serialized (never two at once), so a callback that blocks also
 * holds up the other context: keep it short.
 */
typedef void (*ctr_lrw_event_cb)(enum ctr_lrw_event event, union ctr_lrw_event_data *data,
				 void *param);

enum ctr_lrw_class {
	CTR_LRW_CLASS_A = 0,
	CTR_LRW_CLASS_C = 2,
};

struct ctr_lrw_send_opts {
	int64_t ttl;
	bool confirmed;
	int port;
	/* When not 0, ctr_lrw asks the modem for the space of the next uplink (AT+MSIZE) and, when
	 * the whole payload does not fit, sends only its first short_len bytes */
	size_t short_len;
};

#define CTR_LRW_SEND_OPTS_DEFAULTS                                                                 \
	{                                                                                          \
		.ttl = 0,                                                                          \
		.confirmed = false,                                                                \
		.port = -1,                                                                        \
		.short_len = 0,                                                                    \
	}

int ctr_lrw_init(ctr_lrw_event_cb callback, void *param);
int ctr_lrw_start(int *corr_id);
int ctr_lrw_join(int *corr_id);
int ctr_lrw_send(const struct ctr_lrw_send_opts *opts, const void *buf, size_t len, int *corr_id);

/**
 * Switch the device class at runtime, e.g. to Class A while on battery and back to Class C.
 *
 * Queued like the other operations. If the modem is not set up yet, the class is applied at the
 * next setup; it also outlives a modem reboot. With Class A the UART receiver goes off between
 * operations again, so no downlinks are received (see struct ctr_lrw_data_recv).
 */
int ctr_lrw_set_class(enum ctr_lrw_class lrw_class);

/** The class the modem is (or will be) set up with: the configured one or the last
 * ctr_lrw_set_class(). */
enum ctr_lrw_class ctr_lrw_get_class(void);

/** True when the device is set up for ABP: there is no join then, and the network can be used
 * once ctr_lrw_start() has succeeded. */
bool ctr_lrw_is_abp(void);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* CHESTER_INCLUDE_CTR_LRW_H_ */
