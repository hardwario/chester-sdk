/*
 * Copyright (c) 2023 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#include "ctr_lrw_talk.h"

#include <chester/ctr_util.h>
#include <chester/drivers/ctr_lrw_if.h>

/* Zephyr includes */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

/* Standard includes */
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

LOG_MODULE_REGISTER(ctr_lrw_talk, CONFIG_CTR_LRW_LOG_LEVEL);

#define SEND_GUARD_TIME    K_MSEC(50)
#define BAND_CHANGE_TIME   K_MSEC(5000)
#define RESPONSE_TIMEOUT_S K_MSEC(1000)
#define RESPONSE_TIMEOUT_L K_SECONDS(10)

/* Longest downlink payload that can be received. The modem sends it as one hex line
 * (AT+DFORMAT=1), and ctr_lrw_if drops lines longer than 255 characters. */
#define RECV_MAX_LEN 127

typedef bool (*handler_cb)(const char *s, void *param);

static const struct device *dev = DEVICE_DT_GET(DT_CHOSEN(ctr_lrw_if));

static handler_cb m_handler_cb;
static ctr_lrw_talk_event_cb m_event_cb;
static ctr_lrw_talk_downlink_cb m_recv_cb;
static K_MUTEX_DEFINE(m_handler_mut);
static K_MUTEX_DEFINE(m_talk_mut);
static struct k_poll_signal m_response_sig;
static void *m_handler_param;

/* A downlink arrives as two lines: `+RECV=<port>,<len>`, then the payload in hex. The
 * header is held here until its payload line comes. All lines are processed in the
 * ctr_lrw_if receive work, one at a time; only the flag is also cleared from another thread
 * (ctr_lrw_talk_disable), hence atomic. */
static atomic_t m_recv_pending;
static int m_recv_port;
static size_t m_recv_len;

/* How long after a command timed out a final answer (`+OK`, `+OK=`, `+ERR=`) is taken as that
 * command's late answer and dropped, instead of ending the next command */
#define STALE_RESP_WINDOW_MS 15000

/* Uptime until which one late final answer is dropped, -1 for none. Set when a command times
 * out (dispatcher thread), cleared by the dropped line (ctr_lrw_if receive work). */
static int64_t m_stale_resp_until = -1;
static struct k_spinlock m_stale_resp_lock;
/* Lines dropped as stale so far, to tell whether the command that just timed out lost its own
 * answer to the drop (then its answer was not late, and no window is set: no cascade) */
static atomic_t m_stale_resp_drops;

/* `+ERR` code of the last command (see ctr_lrw_talk_get_modem_err). Only touched by
 * talk_cmd_resp() and its caller, the ctr_lrw dispatcher thread. */
static int m_modem_err;

static void process_recv_header(const char *s)
{
	const char *p = s + strlen("+RECV=");
	char *end;

	long port = strtol(p, &end, 10);

	if (end == p || *end != ',' || port < 0 || port > 255) {
		LOG_WRN("Malformed downlink header: %s", s);
		return;
	}

	p = end + 1;

	long len = strtol(p, &end, 10);

	if (end == p || *end != '\0' || len < 0) {
		LOG_WRN("Malformed downlink header: %s", s);
		return;
	}

	/* An empty payload is sent as an empty line, which ctr_lrw_if skips, so no payload
	 * line follows; a payload over RECV_MAX_LEN never arrives either. Waiting for one
	 * would take the next URC as the payload. */
	if (len == 0) {
		LOG_DBG("Empty downlink on port %ld", port);
		return;
	}

	if (len > RECV_MAX_LEN) {
		LOG_WRN("Downlink too long (port %ld, %ld B, max %d B): ignored", port, len,
			RECV_MAX_LEN);
		return;
	}

	m_recv_port = (int)port;
	m_recv_len = (size_t)len;
	atomic_set(&m_recv_pending, true);
}

static void process_recv_payload(const char *s)
{
	static uint8_t buf[RECV_MAX_LEN];

	int ret = ctr_hex2buf(s, buf, m_recv_len, false);

	if (ret < 0) {
		LOG_WRN("Downlink payload does not match its header (port %d, %zu B)", m_recv_port,
			m_recv_len);
		return;
	}

	LOG_INF("Downlink on port %d (%zu B)", m_recv_port, m_recv_len);
	LOG_HEXDUMP_DBG(buf, m_recv_len, "Downlink payload:");

	if (m_recv_cb != NULL) {
		m_recv_cb(m_recv_port, buf, m_recv_len);
	}
}

static void process_urc(const char *s)
{
	if (atomic_cas(&m_recv_pending, true, false)) {
		/* The payload line is hex only. A line starting with '+' means the payload
		 * line got lost, so this line is processed as the URC it is. */
		if (s[0] != '+') {
			process_recv_payload(s);
			return;
		}

		LOG_WRN("Downlink payload line missing (port %d, %zu B)", m_recv_port, m_recv_len);
	}

	if (strncmp(s, "+RECV=", strlen("+RECV=")) == 0) {
		process_recv_header(s);
		return;
	}

	if (strcmp(s, "+ACK") == 0) {
		if (m_event_cb != NULL) {
			m_event_cb(CTR_LRW_TALK_EVENT_SEND_OK);
		}

		return;
	}

	if (strcmp(s, "+NOACK") == 0) {
		if (m_event_cb != NULL) {
			m_event_cb(CTR_LRW_TALK_EVENT_SEND_ERR);
		}

		return;
	}

	if (strcmp(s, "+EVENT=1,1") == 0) {
		if (m_event_cb != NULL) {
			m_event_cb(CTR_LRW_TALK_EVENT_JOIN_OK);
		}

		return;
	}

	if (strcmp(s, "+EVENT=1,0") == 0) {
		if (m_event_cb != NULL) {
			m_event_cb(CTR_LRW_TALK_EVENT_JOIN_ERR);
		}

		return;
	}

	if (strcmp(s, "+EVENT=0,0") == 0) {
		/* A rebooted modem answers nothing from before */
		k_spinlock_key_t key = k_spin_lock(&m_stale_resp_lock);
		m_stale_resp_until = -1;
		k_spin_unlock(&m_stale_resp_lock, key);

		if (m_event_cb != NULL) {
			m_event_cb(CTR_LRW_TALK_EVENT_BOOT);
		}

		return;
	}
}

static bool is_final_resp(const char *s)
{
	return strcmp(s, "+OK") == 0 || strncmp(s, "+OK=", strlen("+OK=")) == 0 ||
	       strncmp(s, "+ERR=", strlen("+ERR=")) == 0;
}

/* A final answer that comes after its command timed out would otherwise end the next command
 * with the wrong result (wrong +ERR code, busy counter, error state). Drops the first such
 * line within STALE_RESP_WINDOW_MS of the timeout. */
static bool drop_stale_resp(const char *s)
{
	if (!is_final_resp(s)) {
		return false;
	}

	k_spinlock_key_t key = k_spin_lock(&m_stale_resp_lock);
	int64_t until = m_stale_resp_until;
	m_stale_resp_until = -1;
	k_spin_unlock(&m_stale_resp_lock, key);

	if (until < 0 || k_uptime_get() > until) {
		return false;
	}

	atomic_inc(&m_stale_resp_drops);
	LOG_WRN("Late answer of a timed-out command dropped: %s", s);
	return true;
}

static void recv_cb(const char *s)
{
	if (drop_stale_resp(s)) {
		return;
	}

	k_mutex_lock(&m_handler_mut, K_FOREVER);

	if (m_handler_cb != NULL && m_handler_cb(s, m_handler_param)) {
		/* The first response line ends the command, so the result does not depend on
		 * whether the waiting thread runs before a further line of the same chunk; that
		 * line goes to process_urc(). Seen: `+OK` and `+ERR=-1` in one chunk from a modem
		 * left in binary data format (see setup_once() in ctr_lrw.c), where the `+OK` was
		 * itself wrong: the first characters of the hex payload went out as the payload. */
		m_handler_cb = NULL;
		m_handler_param = NULL;
		k_mutex_unlock(&m_handler_mut);
		LOG_INF("RSP: %s", s);
		k_poll_signal_raise(&m_response_sig, 0);

	} else {
		k_mutex_unlock(&m_handler_mut);
		LOG_INF("URC: %s", s);
		process_urc(s);
	}
}

static int wait_response(k_timeout_t timeout, handler_cb cb, void *param)
{
	int ret;

	k_poll_signal_reset(&m_response_sig);

	k_mutex_lock(&m_handler_mut, K_FOREVER);
	m_handler_cb = cb;
	m_handler_param = param;
	k_mutex_unlock(&m_handler_mut);

	struct k_poll_event events[] = {
		K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY,
					 &m_response_sig),
	};

	ret = k_poll(events, ARRAY_SIZE(events), timeout);

	k_mutex_lock(&m_handler_mut, K_FOREVER);
	m_handler_cb = NULL;
	m_handler_param = NULL;
	k_mutex_unlock(&m_handler_mut);

	if (ret < 0) {
		LOG_ERR("Call `k_poll` failed: %d", ret);
		return ret;
	}

	return 0;
}

struct ok_resp {
	/* 0 for `+OK`, the code of `+ERR=<code>`, INT_MIN for a malformed answer */
	int modem_err;
	/* NULL for a command; for a query, takes the number of `+OK=<number>` */
	int *value;
};

/* Takes the command's final answer: `+OK` (`+OK=<number>` for a query), or `+ERR=<code>` */
static bool ok_handler(const char *s, void *param)
{
	struct ok_resp *resp = param;

	if (resp->value == NULL && strcmp(s, "+OK") == 0) {
		resp->modem_err = 0;
		return true;
	}

	if (resp->value != NULL && strncmp(s, "+OK=", strlen("+OK=")) == 0) {
		char *end;
		long value = strtol(s + strlen("+OK="), &end, 10);

		if (end != s + strlen("+OK=") && *end == '\0') {
			*resp->value = (int)value;
			resp->modem_err = 0;
		} else {
			resp->modem_err = INT_MIN;
		}

		return true;
	}

	if (strncmp(s, "+ERR=", strlen("+ERR=")) == 0) {
		char *end;
		long code = strtol(s + strlen("+ERR="), &end, 10);

		/* A malformed code still ends the command, as an error */
		resp->modem_err = (end != s + strlen("+ERR=") && *end == '\0' && code < 0)
					  ? (int)code
					  : INT_MIN;
		return true;
	}

	return false;
}

static int modem_err_to_errno(int modem_err)
{
	switch (modem_err) {
	case CTR_LRW_TALK_MODEM_ERR_BUSY:
	case CTR_LRW_TALK_MODEM_ERR_DUTYCYCLE:
	case CTR_LRW_TALK_MODEM_ERR_NO_CHANNEL:
		return -EBUSY;
	case CTR_LRW_TALK_MODEM_ERR_PAYLOAD_LONG:
		return -EMSGSIZE;
	case CTR_LRW_TALK_MODEM_ERR_NO_JOIN:
		return -ENOTCONN;
	default:
		return -EIO;
	}
}

static int talk_cmd(const char *fmt, ...)
{
	int ret;

	/* TODO Do not block long operation by mutex but return -EBUSY instead */
	k_mutex_lock(&m_talk_mut, K_FOREVER);
	k_sleep(SEND_GUARD_TIME);

	va_list ap;

	va_start(ap, fmt);
	ret = ctr_lrw_if_send(dev, fmt, ap);
	va_end(ap);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_if_send` failed: %d", ret);
		k_mutex_unlock(&m_talk_mut);
		return ret;
	}

	k_mutex_unlock(&m_talk_mut);
	return 0;
}

/* Sends a command and waits for its final answer; with a non-NULL value it is a query whose
 * `+OK=<number>` lands in *value */
static int talk_cmd_resp(k_timeout_t timeout, int *value, const char *fmt, va_list ap)
{
	int ret;

	/* TODO Do not block long operation by mutex but return -EBUSY instead */
	k_mutex_lock(&m_talk_mut, K_FOREVER);
	k_sleep(SEND_GUARD_TIME);

	m_modem_err = 0;

	ret = ctr_lrw_if_send(dev, fmt, ap);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_if_send` failed: %d", ret);
		k_mutex_unlock(&m_talk_mut);
		/* -EBUSY here means the interface is off, not that the modem is busy */
		return ret == -EBUSY ? -EIO : ret;
	}

	struct ok_resp resp = {.modem_err = 0, .value = value};

	atomic_val_t drops = atomic_get(&m_stale_resp_drops);

	ret = wait_response(timeout, ok_handler, &resp);

	if (ret == -EAGAIN && atomic_get(&m_stale_resp_drops) == drops) {
		k_spinlock_key_t key = k_spin_lock(&m_stale_resp_lock);
		m_stale_resp_until = k_uptime_get() + STALE_RESP_WINDOW_MS;
		k_spin_unlock(&m_stale_resp_lock, key);
	}

	if (ret < 0) {
		LOG_ERR("Call `wait_response` failed: %d", ret);
		k_mutex_unlock(&m_talk_mut);
		return ret;
	}

	m_modem_err = resp.modem_err;

	k_mutex_unlock(&m_talk_mut);

	if (resp.modem_err != 0) {
		ret = modem_err_to_errno(resp.modem_err);
		LOG_WRN("Modem error: %d (%d)", resp.modem_err, ret);
		return ret;
	}

	return 0;
}

static int talk_cmd_ok(k_timeout_t timeout, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	int ret = talk_cmd_resp(timeout, NULL, fmt, ap);
	va_end(ap);

	return ret;
}

static int talk_query(k_timeout_t timeout, int *value, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	int ret = talk_cmd_resp(timeout, value, fmt, ap);
	va_end(ap);

	return ret;
}

int ctr_lrw_talk_get_modem_err(void)
{
	return m_modem_err;
}

int ctr_lrw_talk_init(ctr_lrw_talk_event_cb event_cb, ctr_lrw_talk_downlink_cb downlink_cb)
{
	int ret;

	m_event_cb = event_cb;
	m_recv_cb = downlink_cb;

	k_poll_signal_init(&m_response_sig);

	ret = ctr_lrw_if_init(dev, recv_cb);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_if_init` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_enable(void)
{
	int ret;

	ret = ctr_lrw_if_enable(dev);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_if_enable` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_disable(void)
{
	int ret;

	ret = ctr_lrw_if_disable(dev);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_if_disable` failed: %d", ret);
		return ret;
	}

	/* A downlink header still waiting has lost its payload line with the receiver. Cleared
	 * here and not on enable: in Class C the receiver stays on across operations, and an
	 * operation starting between the two lines must not drop the downlink. */
	atomic_set(&m_recv_pending, false);

	return 0;
}

int ctr_lrw_talk_(const char *s)
{
	int ret;

	ret = talk_cmd("%s", s);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at(void)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT");

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_dformat(uint8_t df)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+DFORMAT=%u", df);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_msize(int *size)
{
	int value;

	int ret = talk_query(RESPONSE_TIMEOUT_S, &value, "AT+MSIZE?");

	if (ret < 0) {
		LOG_DBG("Call `talk_query` failed: %d", ret);
		return ret;
	}

	if (value < 0) {
		return -EIO;
	}

	*size = value;

	return 0;
}

int ctr_lrw_talk_at_band(uint8_t band)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+BAND=%u", band);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	k_sleep(BAND_CHANGE_TIME);

	return 0;
}

int ctr_lrw_talk_at_class(uint8_t class)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+CLASS=%u", class);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_dr(uint8_t dr)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+DR=%u", dr);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_mode(uint8_t mode)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+MODE=%u", mode);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_nwk(uint8_t network)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+NWK=%u", network);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_adr(uint8_t adr)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+ADR=%u", adr);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_dutycycle(uint8_t dc)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+DUTYCYCLE=%u", dc);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_joindc(uint8_t jdc)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+JOINDC=%u", jdc);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_join(void)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_L, "AT+JOIN");

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_devaddr(const uint8_t *devaddr, size_t devaddr_size)
{
	int ret;

	size_t hex_size = devaddr_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(devaddr, devaddr_size, hex, hex_size, true);

	if (ret != devaddr_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+DEVADDR=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_deveui(const uint8_t *deveui, size_t deveui_size)
{
	int ret;

	size_t hex_size = deveui_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(deveui, deveui_size, hex, hex_size, true);

	if (ret != deveui_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+DEVEUI=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_appeui(const uint8_t *appeui, size_t appeui_size)
{
	int ret;

	size_t hex_size = appeui_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(appeui, appeui_size, hex, hex_size, true);

	if (ret != appeui_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+APPEUI=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_appkey(const uint8_t *appkey, size_t appkey_size)
{
	int ret;

	size_t hex_size = appkey_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(appkey, appkey_size, hex, hex_size, true);

	if (ret != appkey_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+APPKEY=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_nwkskey(const uint8_t *nwkskey, size_t nwkskey_size)
{
	int ret;

	size_t hex_size = nwkskey_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(nwkskey, nwkskey_size, hex, hex_size, true);

	if (ret != nwkskey_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+NWKSKEY=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_appskey(const uint8_t *appskey, size_t appskey_size)
{
	int ret;

	size_t hex_size = appskey_size * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(appskey, appskey_size, hex, hex_size, true);

	if (ret != appskey_size * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+APPSKEY=%s", hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_chmask(const char *chmask)
{
	int ret;

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_S, "AT+CHMASK=%s", chmask);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_talk_at_utx(const void *payload, size_t payload_len)
{
	int ret;

	if (payload_len < 1 || payload_len > 242) {
		return -EINVAL;
	}

	size_t hex_size = payload_len * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(payload, payload_len, hex, hex_size, true);

	if (ret != payload_len * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_L, "AT+UTX %u\r%s", payload_len, hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_ctx(const void *payload, size_t payload_len)
{
	int ret;

	if (payload_len < 1 || payload_len > 242) {
		return -EINVAL;
	}

	size_t hex_size = payload_len * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(payload, payload_len, hex, hex_size, true);

	if (ret != payload_len * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_L, "AT+CTX %u\r%s", payload_len, hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_putx(uint8_t port, const void *payload, size_t payload_len)
{
	int ret;

	if (payload_len < 1 || payload_len > 242) {
		return -EINVAL;
	}

	size_t hex_size = payload_len * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(payload, payload_len, hex, hex_size, true);

	if (ret != payload_len * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_L, "AT+PUTX %u,%u\r%s", port, payload_len, hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}

int ctr_lrw_talk_at_pctx(uint8_t port, const void *payload, size_t payload_len)
{
	int ret;

	if (payload_len < 1 || payload_len > 242) {
		return -EINVAL;
	}

	size_t hex_size = payload_len * 2 + 1;
	char *hex = k_malloc(hex_size);

	if (hex == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	ret = ctr_buf2hex(payload, payload_len, hex, hex_size, true);

	if (ret != payload_len * 2) {
		LOG_ERR("Call `ctr_buf2hex` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	ret = talk_cmd_ok(RESPONSE_TIMEOUT_L, "AT+PCTX %u,%u\r%s", port, payload_len, hex);

	if (ret < 0) {
		LOG_ERR("Call `talk_cmd_ok` failed: %d", ret);
		k_free(hex);
		return ret;
	}

	k_free(hex);
	return 0;
}
