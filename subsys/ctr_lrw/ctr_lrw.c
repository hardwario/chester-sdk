/*
 * Copyright (c) 2023 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

/* TODO Implement retries settings parameter */

#include "ctr_lrw_talk.h"

#include <chester/ctr_config.h>
#include <chester/ctr_lrw.h>
#include <chester/ctr_util.h>
#include <chester/drivers/ctr_lrw_if.h>
#include <chester/drivers/ctr_rfmux.h>

/* Zephyr includes */
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

/* Standard includes */
#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

LOG_MODULE_REGISTER(ctr_lrw, CONFIG_CTR_LRW_LOG_LEVEL);

#define SETTINGS_PFX "lrw"

#define BOOT_RETRY_COUNT     3
#define BOOT_RETRY_DELAY     K_SECONDS(10)
#define SETUP_RETRY_COUNT    3
#define SETUP_RETRY_DELAY    K_SECONDS(10)
#define JOIN_TIMEOUT         K_SECONDS(120)
#define JOIN_RETRY_COUNT     3
#define JOIN_RETRY_DELAY     K_SECONDS(30)
#define SEND_TIMEOUT         K_SECONDS(120)
#define SEND_RETRY_COUNT     3
#define SEND_RETRY_DELAY     K_SECONDS(30)
#define SEND_BUSY_MAX_MSGS   5
#define CLASS_RETRY_COUNT    8
#define CLASS_RETRY_DELAY    K_SECONDS(2)
#define REQ_INTRA_DELAY_MSEC 8000

#define CMD_MSGQ_MAX_ITEMS  16
#define SEND_MSGQ_MAX_ITEMS 16

enum cmd_msgq_req {
	CMD_MSGQ_REQ_START = 0,
	CMD_MSGQ_REQ_JOIN = 1,
	CMD_MSGQ_REQ_CLASS = 2,
};

struct cmd_msgq_item {
	int corr_id;
	enum cmd_msgq_req req;
};

struct send_msgq_data {
	int64_t ttl;
	bool confirmed;
	int port;
	size_t short_len;
	void *buf;
	size_t len;
};

struct send_msgq_item {
	int corr_id;
	struct send_msgq_data data;
};

enum state {
	STATE_ERROR = -1,
	STATE_INIT = 0,
	STATE_READY = 1,
};

enum antenna {
	ANTENNA_INT = 0,
	ANTENNA_EXT = 1,
};

enum band {
	BAND_AS923 = 0,
	BAND_AU915 = 1,
	BAND_EU868 = 5,
	BAND_KR920 = 6,
	BAND_IN865 = 7,
	BAND_US915 = 8,
};

enum class {
	CLASS_A = 0,
	CLASS_C = 2,
};

enum mode {
	MODE_ABP = 0,
	MODE_OTAA = 1,
};

enum nwk {
	NWK_PRIVATE = 0,
	NWK_PUBLIC = 1,
};

struct config {
	bool test;
	enum antenna antenna;
	enum band band;
	char chmask[24 + 1];
	enum class class;
	enum mode mode;
	enum nwk nwk;
	bool adr;
	int datarate;
	bool dutycycle;
	uint8_t devaddr[4];
	uint8_t deveui[8];
	uint8_t joineui[8];
	uint8_t appkey[16];
	uint8_t nwkskey[16];
	uint8_t appskey[16];
};

static const struct device *dev_lrw_if = DEVICE_DT_GET(DT_CHOSEN(ctr_lrw_if));
static const struct device *dev_rfmux = DEVICE_DT_GET(DT_NODELABEL(ctr_rfmux));

static enum state m_state = STATE_INIT;

static struct config m_config_interim = {
	.antenna = ANTENNA_INT,
	.band = BAND_EU868,
	.class = CLASS_A,
	.mode = MODE_OTAA,
	.nwk = NWK_PUBLIC,
	.adr = true,
	.datarate = 0,
	.dutycycle = true,
};

static struct config m_config;

static const char *m_enum_antenna_items[] = {"int", "ext"};
static const char *m_enum_band_items[] = {
	"AS923", "AU915", "", "", "", "EU868", "KR920", "IN865", "US915",
};
static const char *m_enum_class_items[] = {"A", "", "C"};
static const char *m_enum_mode_items[] = {"abp", "otaa"};
static const char *m_enum_nwk_items[] = {"private", "public"};

static const struct ctr_config_item m_config_items[] = {
	CTR_CONFIG_ITEM_BOOL("test", m_config_interim.test, "LRW test mode", false),
	CTR_CONFIG_ITEM_ENUM("antenna", m_config_interim.antenna, m_enum_antenna_items,
			     "antenna mode", ANTENNA_INT),
	CTR_CONFIG_ITEM_ENUM("band", m_config_interim.band, m_enum_band_items, "radio band",
			     BAND_EU868),
	CTR_CONFIG_ITEM_STRING("chmask", m_config_interim.chmask,
			       "channel mask (format: <N hexadecimal digits>)", ""),
	CTR_CONFIG_ITEM_ENUM("class", m_config_interim.class, m_enum_class_items, "device class",
			     CLASS_A),
	CTR_CONFIG_ITEM_ENUM("mode", m_config_interim.mode, m_enum_mode_items, "operation mode",
			     MODE_OTAA),
	CTR_CONFIG_ITEM_ENUM("nwk", m_config_interim.nwk, m_enum_nwk_items, "network type",
			     NWK_PUBLIC),
	CTR_CONFIG_ITEM_BOOL("adr", m_config_interim.adr, "adaptive data rate", true),
	CTR_CONFIG_ITEM_INT("datarate", m_config_interim.datarate, 0, 15, "data rate", 0),
	CTR_CONFIG_ITEM_BOOL("dutycycle", m_config_interim.dutycycle, "duty cycle", true),
	CTR_CONFIG_ITEM_HEX("devaddr", m_config_interim.devaddr,
			    "DevAddr (format: <8 hexadecimal digits>)", ((const uint8_t[8]){0})),
	CTR_CONFIG_ITEM_HEX("deveui", m_config_interim.deveui,
			    "DevEUI (format: <16 hexadecimal digits>)", ((const uint8_t[16]){0})),
	CTR_CONFIG_ITEM_HEX("joineui", m_config_interim.joineui,
			    "JoinEUI (format: <16 hexadecimal digits>)", ((const uint8_t[16]){0})),
	CTR_CONFIG_ITEM_HEX("appkey", m_config_interim.appkey,
			    "AppKey (format: <32 hexadecimal digits>)", ((const uint8_t[32]){0})),
	CTR_CONFIG_ITEM_HEX("nwkskey", m_config_interim.nwkskey,
			    "NwkSKey (format: <32 hexadecimal digits>)", ((const uint8_t[32]){0})),
	CTR_CONFIG_ITEM_HEX("appskey", m_config_interim.appskey,
			    "AppSKey (format: <32 hexadecimal digits>)", ((const uint8_t[32]){0})),
};

static struct k_poll_signal m_boot_sig;
static struct k_poll_signal m_join_sig;
static struct k_poll_signal m_send_sig;

K_MSGQ_DEFINE(m_cmd_msgq, sizeof(struct cmd_msgq_item), CMD_MSGQ_MAX_ITEMS, 4);
K_MSGQ_DEFINE(m_send_msgq, sizeof(struct send_msgq_item), SEND_MSGQ_MAX_ITEMS, 4);

static ctr_lrw_event_cb m_callback;
static void *m_param;

/* Serializes the event callback: CTR_LRW_EVENT_RECV comes from the system work queue, the
 * other events from the dispatcher thread, and the application sees them one at a time */
static K_MUTEX_DEFINE(m_callback_mut);
static atomic_t m_corr_id;
static int64_t m_last_req;

/* Set once the modem is set up in Class C, or switched to it (ctr_lrw_set_class). A Class C
 * downlink (+RECV) can arrive at any time and the modem does not keep it, so from then on the
 * UART receiver stays on instead of being switched off after each operation. Cleared when the
 * modem is booted again or switched to Class A. Only touched from the dispatcher thread. */
static bool m_rx_always_on;

/* The class asked for with ctr_lrw_set_class(), -1 for the configured one. Set from any thread,
 * read by the dispatcher (setup, class requests). */
static atomic_t m_class_req = ATOMIC_INIT(-1);

/* Messages in a row the modem refused as busy (-7) or without a channel (-19). After
 * SEND_BUSY_MAX_MSGS of them the modem is rebooted after all: a LoRaMac stuck in busy, or with
 * no channel left for the data rate, does not recover on its own. Duty-cycle refusals don't
 * count (they pass with time, and a reboot and rejoin would only cost more airtime), nor do
 * too-long ones. A send that ends any other way, or a modem boot, resets it. Only touched
 * from the dispatcher thread. */
static int m_send_busy_msgs;

static enum class get_class(void)
{
	atomic_val_t lrw_class = atomic_get(&m_class_req);

	return lrw_class < 0 ? m_config.class : (enum class)lrw_class;
}

static void notify(enum ctr_lrw_event event, union ctr_lrw_event_data *data)
{
	if (m_callback == NULL) {
		return;
	}

	k_mutex_lock(&m_callback_mut, K_FOREVER);
	m_callback(event, data, m_param);
	k_mutex_unlock(&m_callback_mut);
}

/* Ends an operation's use of the modem UART: switches the receiver off, unless it has to
 * stay on for Class C downlinks. */
static int talk_release(void)
{
	if (m_rx_always_on) {
		return 0;
	}

	return ctr_lrw_talk_disable();
}

static void talk_recv_handler(int port, const void *buf, size_t len)
{
	union ctr_lrw_event_data data = {0};
	data.recv.port = port;
	data.recv.buf = buf;
	data.recv.len = len;
	notify(CTR_LRW_EVENT_RECV, &data);
}

static void talk_handler(enum ctr_lrw_talk_event event)
{
	switch (event) {
	case CTR_LRW_TALK_EVENT_BOOT:
		LOG_DBG("Event `CTR_LRW_TALK_EVENT_BOOT`");
		k_poll_signal_raise(&m_boot_sig, 0);
		break;
	case CTR_LRW_TALK_EVENT_JOIN_OK:
		LOG_DBG("Event `CTR_LRW_TALK_EVENT_JOIN_OK`");
		k_poll_signal_raise(&m_join_sig, 0);
		break;
	case CTR_LRW_TALK_EVENT_JOIN_ERR:
		LOG_DBG("Event `CTR_LRW_TALK_EVENT_JOIN_ERR`");
		k_poll_signal_raise(&m_join_sig, 1);
		break;
	case CTR_LRW_TALK_EVENT_SEND_OK:
		LOG_DBG("Event `CTR_LRW_TALK_EVENT_SEND_OK`");
		k_poll_signal_raise(&m_send_sig, 0);
		break;
	case CTR_LRW_TALK_EVENT_SEND_ERR:
		LOG_DBG("Event `CTR_LRW_TALK_EVENT_SEND_ERR`");
		k_poll_signal_raise(&m_send_sig, 1);
		break;
	default:
		LOG_WRN("Unknown event: %d", event);
	}
}

static int boot_once(void)
{
	int ret;

	/* TODO Address critical timing between m_boot_sig and reset? */
	k_poll_signal_reset(&m_boot_sig);

	ret = ctr_lrw_if_reset(dev_lrw_if);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_if_reset` failed: %d", ret);
		return ret;
	}

	struct k_poll_event events[] = {
		K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &m_boot_sig),
	};

	ret = k_poll(events, ARRAY_SIZE(events), K_MSEC(1000));

	if (ret == -EAGAIN) {
		LOG_WRN("Boot message timed out");
		return -ETIMEDOUT;
	}

	if (ret < 0) {
		LOG_ERR("Call `k_poll` failed: %d", ret);
		return ret;
	}

	return 0;
}

static int boot(int retries, k_timeout_t delay)
{
	int ret;

	LOG_INF("Operation BOOT started");

	/* The modem is reset below; setup decides again whether the receiver stays on */
	m_rx_always_on = false;
	m_send_busy_msgs = 0;

	while (retries-- > 0) {
		ret = ctr_lrw_talk_enable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
			return ret;
		}

		ret = boot_once();

		if (ret == 0) {
			ret = ctr_lrw_talk_disable();

			if (ret < 0) {
				LOG_ERR("Call `ctr_lrw_talk_disable` failed: %d", ret);
				return ret;
			}

			LOG_INF("Operation BOOT succeeded");
			return 0;
		}

		if (ret < 0) {
			LOG_WRN("Call `boot_once` failed: %d", ret);
		}

		ret = ctr_lrw_talk_disable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_disable` failed: %d", ret);
			return ret;
		}

		if (retries > 0) {
			k_sleep(delay);
			LOG_WRN("Repeating BOOT operation (retries left: %d)", retries);
		}
	}

	LOG_ERR("Operation BOOT failed");
	return -ENOLINK;
}

static int send_chmask(void)
{
	char chmask[sizeof(m_config.chmask)];

	strcpy(chmask, m_config.chmask);

	size_t len = strlen(chmask);

	for (size_t i = 0; i < len; i++) {
		chmask[i] = toupper(chmask[i]);
	}

	return ctr_lrw_talk_at_chmask(chmask);
}

static int setup_once(void)
{
	int ret;

	/* The band goes first: a band change reboots the modem (the wait is in
	 * ctr_lrw_talk_at_band), and the modem does not store the data format, so any
	 * reboot sets it back to binary (Murata modem firmware 1.1.06: AT+DFORMAT? reads 0
	 * after AT+BAND=<other band>). In binary the hex payloads of +RECV and of the
	 * AT+UTX/AT+PUTX family are misread. Nothing that can reboot the modem may follow
	 * AT+DFORMAT. */
	ret = ctr_lrw_talk_at_band((uint8_t)m_config.band);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_band` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_dformat(1);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_dformat` failed: %d", ret);
		return ret;
	}

	if (strlen(m_config.chmask)) {
		ret = send_chmask();

		if (ret < 0) {
			LOG_ERR("Call `send_chmask` failed: %d", ret);
			return ret;
		}
	}

	ret = ctr_lrw_talk_at_class((uint8_t)get_class());

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_class` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_mode((uint8_t)m_config.mode);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_mode` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_nwk((uint8_t)m_config.nwk);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_nwk` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_adr(m_config.adr ? 1 : 0);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_adr` failed: %d", ret);
		return ret;
	}

	if (!m_config.adr) {
		ret = ctr_lrw_talk_at_dr(m_config.datarate);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_dr` failed: %d", ret);
			return ret;
		}
	}

	if (m_config.band == BAND_EU868) {
		ret = ctr_lrw_talk_at_dutycycle(m_config.dutycycle ? 1 : 0);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_dutycycle` failed: %d", ret);
			return ret;
		}
	}

	if (m_config.mode != MODE_ABP && m_config.band != BAND_AU915 &&
	    m_config.band != BAND_US915) {
		ret = ctr_lrw_talk_at_joindc(m_config.dutycycle ? 1 : 0);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_joindc` failed: %d", ret);
			return ret;
		}
	}

	ret = ctr_lrw_talk_at_devaddr(m_config.devaddr, sizeof(m_config.devaddr));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_devaddr` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_deveui(m_config.deveui, sizeof(m_config.deveui));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_deveui` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_appeui(m_config.joineui, sizeof(m_config.joineui));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_appeui` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_appkey(m_config.appkey, sizeof(m_config.appkey));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_appkey` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_nwkskey(m_config.nwkskey, sizeof(m_config.nwkskey));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_nwkskey` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_talk_at_appskey(m_config.appskey, sizeof(m_config.appskey));

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_appskey` failed: %d", ret);
		return ret;
	}

	return 0;
}

static int setup(int retries, k_timeout_t delay)
{
	int ret;

	LOG_INF("Operation SETUP started");

	while (retries-- > 0) {
		ret = ctr_lrw_talk_enable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
			return ret;
		}

		ret = setup_once();

		if (ret == 0) {
			m_rx_always_on = get_class() == CLASS_C;

			ret = talk_release();

			if (ret < 0) {
				LOG_ERR("Call `talk_release` failed: %d", ret);
				return ret;
			}

			LOG_INF("Operation SETUP succeeded");
			return 0;
		}

		if (ret < 0) {
			LOG_WRN("Call `setup_once` failed: %d", ret);
		}

		ret = ctr_lrw_talk_disable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_disable` failed: %d", ret);
			return ret;
		}

		if (retries > 0) {
			k_sleep(delay);
			LOG_WRN("Repeating SETUP operation (retries left: %d)", retries);
		}
	}

	LOG_ERR("Operation SETUP failed");
	return -EPIPE;
}

static int join_once(void)
{
	int ret;

	k_poll_signal_reset(&m_join_sig);

	ret = ctr_lrw_talk_at_join();

	/* MAC busy: usually the modem is still running an earlier join (it repeats the join
	 * request on its own), and its result comes as +EVENT just like for a new one, so wait
	 * for it. LoRaMac also says busy while a delayed uplink is pending; then no +EVENT
	 * comes and the wait ends after JOIN_TIMEOUT. A duty-cycle refusal shares -EBUSY but
	 * starts nothing: that one fails here and join() retries after its delay. */
	if (ret == -EBUSY && ctr_lrw_talk_get_modem_err() == CTR_LRW_TALK_MODEM_ERR_BUSY) {
		LOG_WRN("Modem still joining, waiting for its result");

	} else if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_join` failed: %d", ret);
		return ret;
	}

	struct k_poll_event events[] = {
		K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &m_join_sig),
	};

	ret = k_poll(events, ARRAY_SIZE(events), JOIN_TIMEOUT);

	if (ret == -EAGAIN) {
		LOG_WRN("Join response timed out");
		return -ETIMEDOUT;
	}

	if (ret < 0) {
		LOG_ERR("Call `k_poll` failed: %d", ret);
		return ret;
	}

	unsigned int signaled;
	int result;

	k_poll_signal_check(&m_join_sig, &signaled, &result);

	if (signaled == 0 || result != 0) {
		return -ENOTCONN;
	}

	return 0;
}

static int join(int retries, k_timeout_t delay)
{
	int ret;

	LOG_INF("Operation JOIN started");

	while (retries-- > 0) {
		ret = ctr_lrw_talk_enable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
			return ret;
		}

		ret = join_once();

		/* The join resets the channel mask: Murata modem firmware 1.1.06 turns all 72
		 * US915/AU915 channels on again (AT+CHMASK? read before and after AT+JOIN), so a
		 * gateway listening on one sub-band hears only part of the uplinks. Give it again,
		 * in the same order as setup (mask, then data rate). The configured mask is meant
		 * to match the network's sub-band. */
		if (ret == 0 && strlen(m_config.chmask)) {
			/* A failure here does not undo the join; the modem keeps all channels on
			 * then */
			int err_chmask = send_chmask();

			if (err_chmask < 0) {
				LOG_WRN("Call `send_chmask` failed: %d", err_chmask);
			}
		}

		/* The join also sets the data rate back to the join data rate, so the fixed data
		 * rate that setup gave the modem is lost. Give it again. */
		if (ret == 0 && !m_config.adr) {
			/* A failure here does not undo the join either; the modem keeps the join
			 * data rate then */
			int err_dr = ctr_lrw_talk_at_dr(m_config.datarate);

			if (err_dr < 0) {
				LOG_WRN("Call `ctr_lrw_talk_at_dr` failed: %d", err_dr);
			}
		}

		if (ret == 0) {
			ret = talk_release();

			if (ret < 0) {
				LOG_ERR("Call `talk_release` failed: %d", ret);
				return ret;
			}

			LOG_INF("Operation JOIN succeeded");
			return 0;
		}

		if (ret < 0) {
			LOG_WRN("Call `join_once` failed: %d", ret);
		}

		ret = talk_release();

		if (ret < 0) {
			LOG_ERR("Call `talk_release` failed: %d", ret);
			return ret;
		}

		if (retries > 0) {
			k_sleep(delay);
			LOG_WRN("Repeating JOIN operation (retries left: %d)", retries);
		}
	}

	LOG_WRN("Operation JOIN failed");
	return -ENOTCONN;
}

static int send_once(const struct send_msgq_data *data)
{
	int ret;

	size_t len = data->len;

	/* A payload with an optional tail asks for the space first: with the dwell limit and MAC
	 * answers pending it can be less than the data rate allows. A modem firmware without
	 * AT+MSIZE gets the whole payload, as do all other sends (a refusal is retried). */
	if (data->short_len != 0 && data->short_len < len) {
		int msize;

		ret = ctr_lrw_talk_at_msize(&msize);

		if (ret == 0 && len > (size_t)msize) {
			LOG_INF("Payload %zu B does not fit (%d B): sending the first %zu B", len,
				msize, data->short_len);
			len = data->short_len;
		}
	}

	if (!data->confirmed && data->port < 0) {
		ret = ctr_lrw_talk_at_utx(data->buf, len);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_utx` failed: %d", ret);
			return ret;
		}

		k_poll_signal_raise(&m_send_sig, 0);

	} else if (data->confirmed && data->port < 0) {
		/* Reset before the command: when the receive work runs late (system work queue
		 * busy), +OK and +ACK are handled back to back, and a reset after +OK would drop
		 * the ACK and wait out SEND_TIMEOUT */
		k_poll_signal_reset(&m_send_sig);

		ret = ctr_lrw_talk_at_ctx(data->buf, len);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_ctx` failed: %d", ret);
			return ret;
		}

	} else if (!data->confirmed && data->port >= 0) {
		ret = ctr_lrw_talk_at_putx(data->port, data->buf, len);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_putx` failed: %d", ret);
			return ret;
		}

		k_poll_signal_raise(&m_send_sig, 0);

	} else {
		/* Reset before the command, see above */
		k_poll_signal_reset(&m_send_sig);

		ret = ctr_lrw_talk_at_pctx(data->port, data->buf, len);

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_at_pctx` failed: %d", ret);
			return ret;
		}
	}

	struct k_poll_event events[] = {
		K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &m_send_sig),
	};

	ret = k_poll(events, ARRAY_SIZE(events), SEND_TIMEOUT);

	if (ret == -EAGAIN) {
		LOG_WRN("Send response timed out");

		/* Return positive error code intentionally */
		return ETIMEDOUT;
	}

	if (ret < 0) {
		LOG_ERR("Call `k_poll` failed: %d", ret);
		return ret;
	}

	unsigned int signaled;
	int result;

	k_poll_signal_check(&m_send_sig, &signaled, &result);

	if (signaled == 0 || result != 0) {
		/* Return positive error code intentionally */
		return ENOMSG;
	}

	return 0;
}

static int send(int retries, k_timeout_t delay, const struct send_msgq_data *data)
{
	int ret;
	int err = 0;
	bool too_long_retried = false;

	LOG_INF("Operation SEND started");

	while (retries-- > 0) {
		ret = ctr_lrw_talk_enable();

		if (ret < 0) {
			LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
			return ret;
		}

		ret = send_once(data);
		err = ret;

		if (ret == 0) {
			ret = talk_release();

			if (ret < 0) {
				LOG_ERR("Call `talk_release` failed: %d", ret);
				return ret;
			}

			m_send_busy_msgs = 0;

			LOG_INF("Operation SEND succeeded");
			return 0;
		}

		if (ret < 0) {
			LOG_WRN("Call `send_once` failed: %d", ret);
		}

		ret = talk_release();

		if (ret < 0) {
			LOG_ERR("Call `talk_release` failed: %d", ret);
			return ret;
		}

		/* Not joined: a retry cannot change that, go to the reboot (and rejoin) at once.
		 * Other errors (an unknown +ERR code, no answer, the interface off) are retried as
		 * before; only when all retries fail does the error state reboot the modem. */
		if (err == -ENOTCONN) {
			break;
		}

		/* Too long: the modem has just sent its pending MAC answers in an empty frame, so
		 * one retry can fit. Refused again, the frame is too long for the data rate (or
		 * MAC answers that only a downlink clears still take the room), and more retries
		 * would only send more empty frames. */
		if (err == -EMSGSIZE) {
			if (too_long_retried) {
				break;
			}

			too_long_retried = true;
		}

		if (retries > 0) {
			k_sleep(delay);
			LOG_WRN("Repeating SEND operation (retries left: %d)", retries);
		}
	}

	LOG_WRN("Operation SEND failed");

	/* The modem refused the frame for a reason that usually passes on its own (duty cycle,
	 * busy) or that a reboot cannot fix (frame too long for the data rate). The send then
	 * fails without the error state, which would reboot the modem and rejoin and, in Class
	 * C, miss downlinks meanwhile. Positive on purpose, like the other soft failures of the
	 * send path. A busy or no-channel refusal that goes on for SEND_BUSY_MAX_MSGS messages
	 * gets the reboot after all. */
	if (err == -EBUSY && ctr_lrw_talk_get_modem_err() == CTR_LRW_TALK_MODEM_ERR_DUTYCYCLE) {
		return EBUSY;
	}

	if (err == -EBUSY && ++m_send_busy_msgs < SEND_BUSY_MAX_MSGS) {
		return EBUSY;
	}

	if (err == -EBUSY) {
		LOG_ERR("Modem busy or without a channel for %d messages in a row",
			m_send_busy_msgs);
		m_send_busy_msgs = 0;
		return err;
	}

	if (err == -EMSGSIZE) {
		return EMSGSIZE;
	}

	m_send_busy_msgs = 0;

	return err;
}

static int start(void)
{
	int ret;

	static bool initialized;

	if (!initialized) {
		ret = ctr_rfmux_acquire(dev_rfmux);
		if (ret) {
			LOG_ERR("Call `ctr_rfmux_acquire` failed: %d", ret);
			return ret;
		}

		ret = ctr_rfmux_set_antenna(dev_rfmux, m_config.antenna == ANTENNA_EXT
							       ? CTR_RFMUX_ANTENNA_EXT
							       : CTR_RFMUX_ANTENNA_INT);

		if (ret < 0) {
			LOG_ERR("Call `ctr_rfmux_set_antenna` failed: %d", ret);
			return ret;
		}

		ret = ctr_rfmux_set_interface(dev_rfmux, CTR_RFMUX_INTERFACE_LRW);

		if (ret < 0) {
			LOG_ERR("Call `ctr_rfmux_set_interface` failed: %d", ret);
			return ret;
		}

		initialized = true;
	}

	ret = boot(BOOT_RETRY_COUNT, BOOT_RETRY_DELAY);

	if (ret < 0) {
		LOG_ERR("Call `boot` failed: %d", ret);
		return ret;
	}

	ret = setup(SETUP_RETRY_COUNT, SETUP_RETRY_DELAY);

	if (ret < 0) {
		LOG_ERR("Call `setup` failed: %d", ret);
		return ret;
	}

	return 0;
}

static int process_req_start(const struct cmd_msgq_item *item)
{
	int ret;

	union ctr_lrw_event_data data = {0};

	ret = start();

	if (ret < 0) {
		LOG_ERR("Call `start` failed: %d", ret);

		data.start_err.corr_id = item->corr_id;

		notify(CTR_LRW_EVENT_START_ERR, &data);

		return ret;
	}

	m_state = STATE_READY;

	data.start_ok.corr_id = item->corr_id;

	notify(CTR_LRW_EVENT_START_OK, &data);

	return 0;
}

static int process_req_join(const struct cmd_msgq_item *item)
{
	int ret;

	union ctr_lrw_event_data data = {0};

	ret = join(JOIN_RETRY_COUNT, JOIN_RETRY_DELAY);

	if (ret < 0) {
		LOG_ERR("Call `join` failed: %d", ret);

		data.join_err.corr_id = item->corr_id;

		notify(CTR_LRW_EVENT_JOIN_ERR, &data);

		return ret;
	}

	data.join_ok.corr_id = item->corr_id;

	notify(CTR_LRW_EVENT_JOIN_OK, &data);

	return 0;
}

static int process_req_class(const struct cmd_msgq_item *item)
{
	int ret;

	enum class lrw_class = get_class();

	ret = ctr_lrw_talk_enable();

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
		return ret;
	}

	/* No answer at all usually means the modem lines are not being read for a while (the
	 * system work queue, which carries them, is blocked). Ask again for a while rather than
	 * end in a modem reboot and rejoin; a late +OK of an earlier try is dropped as stale
	 * (see ctr_lrw_talk.c) and the next try gets its own answer. */
	for (int i = 0;; i++) {
		ret = ctr_lrw_talk_at_class((uint8_t)lrw_class);

		if (ret != -EAGAIN || i >= CLASS_RETRY_COUNT) {
			break;
		}

		LOG_WRN("No answer to AT+CLASS - trying again");
		k_sleep(CLASS_RETRY_DELAY);
	}

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_talk_at_class` failed: %d", ret);

		int err = talk_release();

		if (err < 0) {
			LOG_ERR("Call `talk_release` failed: %d", err);
		}

		return ret;
	}

	/* From Class C to A the receiver goes off here, from A to C it stays on from now */
	m_rx_always_on = lrw_class == CLASS_C;

	ret = talk_release();

	if (ret < 0) {
		LOG_ERR("Call `talk_release` failed: %d", ret);
		return ret;
	}

	LOG_INF("Class %c active (correlation id: %d)", lrw_class == CLASS_C ? 'C' : 'A',
		item->corr_id);

	return 0;
}

static int process_req_send(const struct send_msgq_item *item)
{
	int ret;

	union ctr_lrw_event_data data = {0};

	if (item->data.ttl != 0) {
		if (k_uptime_get() > item->data.ttl) {
			LOG_WRN("Message TTL expired");

			k_free(item->data.buf);

			/* Return positive error code intentionally */
			return ECANCELED;
		}
	}

	ret = send(SEND_RETRY_COUNT, SEND_RETRY_DELAY, &item->data);

	k_free(item->data.buf);

	if (ret != 0) {
		LOG_ERR("Call `send` failed: %d", ret);

		data.send_err.corr_id = item->corr_id;

		notify(CTR_LRW_EVENT_SEND_ERR, &data);

		return ret;
	}

	data.send_ok.corr_id = item->corr_id;

	notify(CTR_LRW_EVENT_SEND_OK, &data);

	return 0;
}

static void wait_intra_req_delay(void)
{
	int64_t delta = k_uptime_get() - m_last_req;

	if (delta < REQ_INTRA_DELAY_MSEC) {
		delta = REQ_INTRA_DELAY_MSEC - delta;

		LOG_INF("Waiting %lld millisecond(s)", delta);

		while ((delta = k_msleep(delta))) {
			continue;
		}
	}
}

static void process_cmd_msgq(void)
{
	int ret;

	struct cmd_msgq_item item;

	ret = k_msgq_get(&m_cmd_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_get` failed: %d", ret);
		return;
	}

	wait_intra_req_delay();

	if (item.req == CMD_MSGQ_REQ_START) {
		LOG_INF("Dequeued START command (correlation id: %d)", item.corr_id);

		if (m_state != STATE_INIT && m_state != STATE_ERROR) {
			LOG_WRN("No reason for START operation - ignoring");

		} else {
			ret = process_req_start(&item);

			m_state = ret < 0 ? STATE_ERROR : STATE_READY;

			if (m_state == STATE_ERROR) {
				LOG_ERR("Error - flushing all control commands from queue");

				k_msgq_purge(&m_cmd_msgq);

				notify(CTR_LRW_EVENT_FAILURE, NULL);
			}
		}

	} else if (item.req == CMD_MSGQ_REQ_JOIN) {
		LOG_INF("Dequeued JOIN command (correlation id: %d)", item.corr_id);

		if (m_state != STATE_READY) {
			LOG_WRN("Not ready for JOIN command - ignoring");

		} else {
			ret = process_req_join(&item);

			m_state = ret < 0 ? STATE_ERROR : STATE_READY;

			if (m_state == STATE_ERROR) {
				LOG_ERR("Error - flushing all control commands from queue");

				k_msgq_purge(&m_cmd_msgq);

				notify(CTR_LRW_EVENT_FAILURE, NULL);
			}
		}

	} else if (item.req == CMD_MSGQ_REQ_CLASS) {
		LOG_INF("Dequeued CLASS command (correlation id: %d)", item.corr_id);

		if (m_state != STATE_READY) {
			/* setup applies it */
			LOG_INF("Modem not set up - class applied at the next setup");

		} else {
			ret = process_req_class(&item);

			m_state = ret < 0 ? STATE_ERROR : STATE_READY;

			if (m_state == STATE_ERROR) {
				LOG_ERR("Error - flushing all control commands from queue");

				k_msgq_purge(&m_cmd_msgq);

				notify(CTR_LRW_EVENT_FAILURE, NULL);
			}
		}

	} else {
		LOG_ERR("Unknown message: %d", (int)item.req);
	}

	m_last_req = k_uptime_get();
}

static void process_send_msgq(void)
{
	int ret;

	struct send_msgq_item item;

	ret = k_msgq_get(&m_send_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_get` failed: %d", ret);
		return;
	}

	wait_intra_req_delay();

	LOG_INF("Dequeued SEND command (correlation id: %d)", item.corr_id);

	ret = process_req_send(&item);

	m_state = ret < 0 ? STATE_ERROR : STATE_READY;

	if (m_state == STATE_ERROR) {
		LOG_ERR("Error - flushing all control commands from queue");

		k_msgq_purge(&m_cmd_msgq);

		notify(CTR_LRW_EVENT_FAILURE, NULL);
	}

	m_last_req = k_uptime_get();
}

static void dispatcher_thread(void)
{
	int ret;

	for (;;) {
		struct k_poll_event events[] = {
			K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
						 K_POLL_MODE_NOTIFY_ONLY, &m_cmd_msgq),
			K_POLL_EVENT_INITIALIZER(K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
						 K_POLL_MODE_NOTIFY_ONLY, &m_send_msgq),
		};

		ret = k_poll(events, m_state != STATE_READY ? 1 : 2, K_FOREVER);

		if (ret < 0) {
			LOG_ERR("Call `k_poll` failed: %d", ret);
			k_sleep(K_SECONDS(5));
			continue;
		}

		if (events[0].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE) {
			process_cmd_msgq();
		}

		if (events[1].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE) {
			if (m_state == STATE_READY) {
				process_send_msgq();
			}
		}
	}
}

K_THREAD_DEFINE(ctr_lrw, CONFIG_CTR_LRW_THREAD_STACK_SIZE, dispatcher_thread, NULL, NULL, NULL,
		CONFIG_CTR_LRW_THREAD_PRIORITY, 0, 0);

int ctr_lrw_init(ctr_lrw_event_cb callback, void *param)
{
	m_callback = callback;
	m_param = param;

	return 0;
}

int ctr_lrw_start(int *corr_id)
{
	int ret;

	if (m_config.test) {
		LOG_WRN("Test mode activated - ignoring");
		return 0;
	}

	struct cmd_msgq_item item = {
		.corr_id = (int)atomic_inc(&m_corr_id),
		.req = CMD_MSGQ_REQ_START,
	};

	LOG_INF("Enqueing START command (correlation id: %d)", item.corr_id);

	if (corr_id != NULL) {
		*corr_id = item.corr_id;
	}

	ret = k_msgq_put(&m_cmd_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_put` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_join(int *corr_id)
{
	int ret;

	if (m_config.test) {
		LOG_WRN("Test mode activated - ignoring");
		return 0;
	}

	if (m_config.mode != MODE_OTAA) {
		LOG_WRN("Not in OTAA mode - ignoring");
		return 0;
	}

	struct cmd_msgq_item item = {
		.corr_id = (int)atomic_inc(&m_corr_id),
		.req = CMD_MSGQ_REQ_JOIN,
	};

	if (corr_id != NULL) {
		*corr_id = item.corr_id;
	}

	LOG_INF("Enqueing JOIN command (correlation id: %d)", item.corr_id);

	ret = k_msgq_put(&m_cmd_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_put` failed: %d", ret);
		return ret;
	}

	return 0;
}

bool ctr_lrw_is_abp(void)
{
	return m_config.mode == MODE_ABP;
}

enum ctr_lrw_class ctr_lrw_get_class(void)
{
	return get_class() == CLASS_C ? CTR_LRW_CLASS_C : CTR_LRW_CLASS_A;
}

int ctr_lrw_set_class(enum ctr_lrw_class lrw_class)
{
	int ret;

	if (lrw_class != CTR_LRW_CLASS_A && lrw_class != CTR_LRW_CLASS_C) {
		return -EINVAL;
	}

	atomic_set(&m_class_req, (atomic_val_t)lrw_class);

	if (m_config.test) {
		LOG_WRN("Test mode activated - class applied at the next setup");
		return 0;
	}

	struct cmd_msgq_item item = {
		.corr_id = (int)atomic_inc(&m_corr_id),
		.req = CMD_MSGQ_REQ_CLASS,
	};

	LOG_INF("Enqueing CLASS command (correlation id: %d)", item.corr_id);

	ret = k_msgq_put(&m_cmd_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_put` failed: %d", ret);
		return ret;
	}

	return 0;
}

int ctr_lrw_send(const struct ctr_lrw_send_opts *opts, const void *buf, size_t len, int *corr_id)
{
	int ret;

	if (m_config.test) {
		LOG_WRN("Test mode activated - ignoring");
		return 0;
	}

	void *p = k_malloc(len);

	if (p == NULL) {
		LOG_ERR("Call `k_malloc` failed");
		return -ENOMEM;
	}

	memcpy(p, buf, len);

	struct send_msgq_item item = {
		.corr_id = (int)atomic_inc(&m_corr_id),
		.data = {.ttl = opts->ttl,
			 .confirmed = opts->confirmed,
			 .port = opts->port,
			 .short_len = opts->short_len,
			 .buf = p,
			 .len = len},
	};

	LOG_INF("Enqueing SEND command (correlation id: %d)", item.corr_id);

	if (corr_id != NULL) {
		*corr_id = item.corr_id;
	}

	ret = k_msgq_put(&m_send_msgq, &item, K_NO_WAIT);

	if (ret < 0) {
		LOG_ERR("Call `k_msgq_put` failed: %d", ret);
		k_free(p);
		return ret;
	}

	return 0;
}

static int cmd_config_show(const struct shell *shell, size_t argc, char **argv)
{
	for (int i = 0; i < ARRAY_SIZE(m_config_items); i++) {
		ctr_config_show_item(shell, &m_config_items[i]);
	}

	return 0;
}

static int cmd_config(const struct shell *shell, size_t argc, char **argv)
{
	return ctr_config_cmd_config(m_config_items, ARRAY_SIZE(m_config_items), shell, argc, argv);
}

CTR_CONFIG_SUBCMD_GET_DEFINE(ctr_lrw_config_subcmd_get, m_config_items, cmd_config)

static int h_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	return ctr_config_h_set(m_config_items, ARRAY_SIZE(m_config_items), key, len, read_cb,
				cb_arg);
}

static int h_commit(void)
{
	LOG_DBG("Loaded settings in full");
	memcpy(&m_config, &m_config_interim, sizeof(struct config));
	return 0;
}

static int h_export(int (*export_func)(const char *name, const void *val, size_t val_len))
{
	return ctr_config_h_export(m_config_items, ARRAY_SIZE(m_config_items), export_func);
}

static int cmd_start(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	if (argc > 1) {
		shell_error(shell, "command not found: %s", argv[1]);
		shell_help(shell);
		return -EINVAL;
	}

	int corr_id;

	ret = ctr_lrw_start(&corr_id);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_start` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "correlation id: %d", corr_id);

	return 0;
}

static int cmd_join(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	if (argc > 1) {
		shell_error(shell, "command not found: %s", argv[1]);
		shell_help(shell);
		return -EINVAL;
	}

	int corr_id;

	ret = ctr_lrw_join(&corr_id);

	if (ret < 0) {
		LOG_ERR("Call `ctr_lrw_join` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	shell_print(shell, "correlation id: %d", corr_id);

	return 0;
}

static int cmd_test_uart(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	if (argc == 2 && strcmp(argv[1], "enable") == 0) {
		ret = ctr_lrw_talk_enable();
		if (ret) {
			LOG_ERR("Call `ctr_lrw_talk_enable` failed: %d", ret);
			shell_error(shell, "command failed");
			return ret;
		}

		return 0;
	}

	if (argc == 2 && strcmp(argv[1], "disable") == 0) {
		ret = ctr_lrw_talk_disable();
		if (ret) {
			LOG_ERR("Call `ctr_lrw_talk_disable` failed: %d", ret);
			shell_error(shell, "command failed");
			return ret;
		}

		return 0;
	}

	shell_help(shell);
	return -EINVAL;
}

static int cmd_test_reset(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	if (argc > 1) {
		shell_error(shell, "command not found: %s", argv[1]);
		shell_help(shell);
		return -EINVAL;
	}

	if (!m_config.test) {
		shell_error(shell, "test mode is not activated");
		return -ENOEXEC;
	}

	ret = ctr_lrw_if_reset(dev_lrw_if);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_if_reset` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

static int cmd_test_cmd(const struct shell *shell, size_t argc, char **argv)
{
	int ret;

	if (argc > 2) {
		shell_error(shell, "only one argument is accepted (use quotes?)");
		shell_help(shell);
		return -EINVAL;
	}

	if (!m_config.test) {
		shell_error(shell, "test mode is not activated");
		return -ENOEXEC;
	}

	ret = ctr_lrw_talk_(argv[1]);
	if (ret) {
		LOG_ERR("Call `lrw_talk_` failed: %d", ret);
		shell_error(shell, "command failed");
		return ret;
	}

	return 0;
}

static int print_help(const struct shell *shell, size_t argc, char **argv)
{
	if (argc > 1) {
		shell_error(shell, "command not found: %s", argv[1]);
		shell_help(shell);
		return -EINVAL;
	}

	shell_help(shell);

	return 0;
}

/* clang-format off */

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_lrw_test,
	SHELL_CMD_ARG(uart, NULL, "Enable/disable UART interface <enable|disable>.",
		      cmd_test_uart, 2, 0),
	SHELL_CMD_ARG(reset, NULL, "Reset modem.", cmd_test_reset, 1, 0),
	SHELL_CMD_ARG(cmd, NULL, "Send command to modem <command>.", cmd_test_cmd, 2, 0),
	SHELL_SUBCMD_SET_END);

SHELL_DYNAMIC_CMD_CREATE(sub_lrw_config, ctr_lrw_config_subcmd_get);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_lrw,
			       SHELL_CMD_ARG(config, &sub_lrw_config, "Configuration commands.",
					     cmd_config, 1, 3),
			       SHELL_CMD_ARG(start, NULL, "Start interface.", cmd_start, 1, 0),
			       SHELL_CMD_ARG(join, NULL, "Join network.", cmd_join, 1, 0),
			       SHELL_CMD_ARG(test, &sub_lrw_test, "Test commands.", print_help, 1,
					     0),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(lrw, &sub_lrw, "LoRaWAN commands.", print_help);

/* clang-format on */

static int init(void)
{
	int ret;

	LOG_INF("System initialization");

	k_poll_signal_init(&m_boot_sig);
	k_poll_signal_init(&m_join_sig);
	k_poll_signal_init(&m_send_sig);

	for (int i = 0; i < ARRAY_SIZE(m_config_items); i++) {
		ctr_config_init_item(&m_config_items[i]);
	}

	static struct settings_handler sh = {
		.name = SETTINGS_PFX,
		.h_set = h_set,
		.h_commit = h_commit,
		.h_export = h_export,
	};

	ret = settings_register(&sh);
	if (ret) {
		LOG_ERR("Call `settings_register` failed: %d", ret);
		return ret;
	}

	ret = settings_load_subtree(SETTINGS_PFX);
	if (ret) {
		LOG_ERR("Call `settings_load_subtree` failed: %d", ret);
		return ret;
	}

	ctr_config_append_show(SETTINGS_PFX, cmd_config_show);

	ret = ctr_lrw_talk_init(talk_handler, talk_recv_handler);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_talk_init` failed: %d", ret);
		return ret;
	}

	ret = ctr_lrw_if_reset(dev_lrw_if);
	if (ret) {
		LOG_ERR("Call `ctr_lrw_if_reset` failed: %d", ret);
		return ret;
	}

	return 0;
}

SYS_INIT(init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
