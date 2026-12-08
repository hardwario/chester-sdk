/*
 * Copyright (c) 2024 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 */

#ifndef APP_DATA_H_
#define APP_DATA_H_

/* CHESTER includes */
#include <chester/ctr_edge.h>
#include <chester/ctr_ble_tag.h>
#include <chester/application/ctr_data.h>

/* Application includes */
#include "app_config.h"
#include "app_sensor_drv.h"

/* Standard includes */
#include <stdbool.h>
#include <stdint.h>

/* TODO Delete */
#include <zephyr/kernel.h>

#if defined(FEATURE_HARDWARE_CHESTER_X0_B)
#define APP_DATA_NUM_CHANNELS 8
#else
#define APP_DATA_NUM_CHANNELS 4
#endif

#define APP_DATA_MAX_MEASUREMENTS 32
#define APP_DATA_MAX_SAMPLES      32

#define APP_DATA_ANALOG_MAX_SAMPLES      64
#define APP_DATA_ANALOG_MAX_MEASUREMENTS 64

#define APP_DATA_COUNTER_MAX_MEASUREMENTS 64

#define APP_DATA_MAX_TRIGGER_EVENTS CONFIG_APP_TRIGGER_BUFFER_CAP

#define APP_DATA_HYGRO_MAX_SAMPLES      64
#define APP_DATA_HYGRO_MAX_MEASUREMENTS 64

#if defined(FEATURE_SUBSYSTEM_BLE_TAG)
#define APP_DATA_BLE_TAG_MAX_SAMPLES      16
#define APP_DATA_BLE_TAG_MAX_MEASUREMENTS 16
#endif /* defined(FEATURE_SUBSYSTEM_BLE_TAG) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
#define APP_DATA_W1_THERM_MAX_COUNT        5
#define APP_DATA_W1_THERM_MAX_SAMPLES      32
#define APP_DATA_W1_THERM_MAX_MEASUREMENTS 64
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#define APP_DATA_SOIL_SENSOR_MAX_COUNT 3

#ifdef __cplusplus
extern "C" {
#endif

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)

struct __packed app_data_trigger_event {
	uint32_t offset_ms; /* relative to enclosing app_data_trigger.base_ms; max ~49.7 days */
	bool is_active;
};

struct app_data_trigger {
	struct ctr_edge edge;
	bool trigger_active;
	/* Drop-oldest ring over events[]. head = next write index modulo CAP;
	 * count = live events in the ring (0..CAP). Tail is implicit:
	 * (head - count + CAP) % CAP. Each successful encode advances tail
	 * (count -= encoded). Send failures don't restore the events — v1
	 * semantics are "no retry on fail". */
	uint16_t head;
	uint16_t count;
	/* Reference timestamp (ms since UNIX epoch when ctr_rtc_is_synced(),
	 * else uptime ms). Set on the empty→non-empty transition; events[]
	 * carry uint32 offsets relative to this. The RTC sync-acquired hook
	 * resets the ring so a single ring never mixes time domains. */
	int64_t base_ms;
	struct app_data_trigger_event events[APP_DATA_MAX_TRIGGER_EVENTS];
};

struct app_data_counter_measurement {
	uint64_t value;
	uint64_t delta;
};

struct app_data_counter {
	struct ctr_edge edge;
	int64_t timestamp;
	uint64_t value;
	uint64_t last_value;
	uint64_t delta;
	int measurement_count;
	struct app_data_counter_measurement measurements[APP_DATA_COUNTER_MAX_MEASUREMENTS];
};

struct app_data_analog {
	int64_t timestamp;
	float last_sample;
	int sample_count;
	float samples[APP_DATA_ANALOG_MAX_SAMPLES];
	int measurement_count;
	struct ctr_data_aggreg measurements[APP_DATA_ANALOG_MAX_MEASUREMENTS];
};

#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)

struct app_data_hygro_measurement {
	struct ctr_data_aggreg temperature;
	struct ctr_data_aggreg humidity;
};

struct app_data_hygro {
	float last_sample_temperature;
	float last_sample_humidity;
	int64_t timestamp;
	int sample_count;
	float samples_temperature[APP_DATA_HYGRO_MAX_SAMPLES];
	float samples_humidity[APP_DATA_HYGRO_MAX_SAMPLES];
	int measurement_count;
	struct app_data_hygro_measurement measurements[APP_DATA_HYGRO_MAX_MEASUREMENTS];
};

#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
struct app_data_w1_therm_measurement {
	struct ctr_data_aggreg temperature;
};

struct app_data_w1_therm_sensor {
	uint64_t serial_number;

	float last_sample_temperature;

	int sample_count;
	float samples_temperature[APP_DATA_W1_THERM_MAX_SAMPLES];

	int measurement_count;
	struct app_data_w1_therm_measurement measurements[APP_DATA_W1_THERM_MAX_MEASUREMENTS];
};

struct app_data_w1_therm {
	struct app_data_w1_therm_sensor *sensor; /* heap-allocated array, length sensor_count */
	size_t sensor_count;

	int64_t timestamp;
	atomic_t sample;
	atomic_t aggreg;
};
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)

struct app_data_soil_sensor_measurement {
	struct ctr_data_aggreg temperature;
	struct ctr_data_aggreg moisture;
};

struct app_data_soil_sensor_sensor {
	uint64_t serial_number;

	int sample_count;
	float samples_temperature[APP_DATA_MAX_SAMPLES];
	float samples_moisture[APP_DATA_MAX_SAMPLES];

	int measurement_count;
	struct app_data_soil_sensor_measurement measurements[APP_DATA_MAX_MEASUREMENTS];
};

struct app_data_soil_sensor {
	struct app_data_soil_sensor_sensor *sensor; /* heap-allocated array, length sensor_count */
	size_t sensor_count;
	int64_t timestamp;
};

#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(FEATURE_SUBSYSTEM_BLE_TAG)

struct app_data_ble_tag_measurement {
	struct ctr_data_aggreg temperature;
	struct ctr_data_aggreg humidity;
};

struct app_data_ble_tag_sensor {
	uint8_t addr[BT_ADDR_SIZE];

	int8_t rssi;
	float voltage;

	float last_sample_temperature;
	float last_sample_humidity;

	int sample_count;
	float samples_temperature[APP_DATA_BLE_TAG_MAX_SAMPLES];
	float samples_humidity[APP_DATA_BLE_TAG_MAX_SAMPLES];

	int measurement_count;
	struct app_data_ble_tag_measurement measurements[APP_DATA_BLE_TAG_MAX_MEASUREMENTS];
};

struct app_data_ble_tag {
	struct app_data_ble_tag_sensor sensor[CTR_BLE_TAG_COUNT];

	int64_t timestamp;
	atomic_t sample;
	atomic_t aggreg;
};

#endif /* defined(FEATURE_SUBSYSTEM_BLE_TAG) */

struct app_data {
	float therm_temperature;
	float accel_acceleration_x;
	float accel_acceleration_y;
	float accel_acceleration_z;
	int accel_orientation;

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
	struct app_data_trigger *trigger[APP_DATA_NUM_CHANNELS];
	struct app_data_counter *counter[APP_DATA_NUM_CHANNELS];
	struct app_data_analog *voltage[APP_DATA_NUM_CHANNELS];
	struct app_data_analog *current[APP_DATA_NUM_CHANNELS];
	/* Channel is driven by the sensor layer and is not sampled by the raw X0
	 * block (channel-mode-N == power). A flag rather than a record, because
	 * the mode carries no data of its own; the sensor's readings are reported
	 * in the `sensors` section. */
	bool power[APP_DATA_NUM_CHANNELS];
	/* Slot bookkeeping only; decoded data lives privately in each driver
	 * (drv_<type>.c) and is read through the driver's getter. */
	struct app_data_sensor {
		bool configured;
		/* ADC input and driver are set up. A configured slot whose setup failed
		 * stays configured, reports invalid, and retries before each sample. */
		bool ready;
		uint8_t type_id;
		uint8_t ch_power;
		uint8_t ch_measure;
	} sensors[APP_SENSORS_MAX];
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#if defined(FEATURE_HARDWARE_CHESTER_S2)
	struct app_data_hygro hygro;
#endif /* defined(FEATURE_HARDWARE_CHESTER_S2) */

#if defined(FEATURE_SUBSYSTEM_DS18B20)
	struct app_data_w1_therm w1_therm;
#endif /* defined(FEATURE_SUBSYSTEM_DS18B20) */

#if defined(FEATURE_SUBSYSTEM_SOIL_SENSOR)
	struct app_data_soil_sensor soil_sensor;
#endif /* defined(FEATURE_SUBSYSTEM_SOIL_SENSOR) */

#if defined(FEATURE_SUBSYSTEM_BLE_TAG)
	struct app_data_ble_tag ble_tag;
#endif /* defined(FEATURE_SUBSYSTEM_BLE_TAG) */
};

extern struct app_data g_app_data;

int app_data_init(void);
void app_data_lock(void);
void app_data_unlock(void);

#if defined(FEATURE_HARDWARE_CHESTER_X0_A)
/* Trigger event ring helpers. tail/idx/commit are pure ring math over
 * struct app_data_trigger.events[]. pending* sums live events across
 * channels currently in TRIGGER mode. All read-only except commit(),
 * which advances tail by decrementing count. Caller holds app_data_lock
 * for the *_unlocked variants. */
uint16_t app_data_trigger_tail(const struct app_data_trigger *t);
uint16_t app_data_trigger_idx(const struct app_data_trigger *t, uint16_t i);
int app_data_trigger_pending_unlocked(void);
int app_data_trigger_pending(void);
void app_data_trigger_commit(struct app_data_trigger *t, int n);

/* Snapshot live count of every trigger channel — paired with
 * app_data_trigger_commit_snapshot for commit-after-success on the LTE path
 * (encode reads the ring, send may fail, commit only once cloud accepts).
 * Caller may release/re-acquire app_data_lock between the two calls. */
void app_data_trigger_snapshot_unlocked(int pre_count[APP_DATA_NUM_CHANNELS]);

/* Commit min(pre_count[i], current count[i]) on each channel — the cap
 * covers concurrent edges that arrived between snapshot and commit. */
void app_data_trigger_commit_snapshot(const int pre_count[APP_DATA_NUM_CHANNELS]);

/* Drop every queued event on every channel. base_ms is re-seeded by the
 * next insert. Caller holds app_data_lock. Used by the RTC sync-acquired
 * hook to avoid mixing uptime-ms and unix-ms in a single ring. */
void app_data_trigger_reset_unlocked(void);
/* Drops the oldest `count` aggregated windows and advances the series timestamp */
void app_data_counter_consume_unlocked(struct app_data_counter *counter, int count);
#endif /* defined(FEATURE_HARDWARE_CHESTER_X0_A) */

#ifdef __cplusplus
}
#endif

#endif /* APP_DATA_H_ */
