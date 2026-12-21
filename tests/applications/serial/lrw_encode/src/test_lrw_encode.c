/*
 * Copyright (c) 2026 HARDWARIO a.s.
 *
 * SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
 *
 * The LoRaWAN uplink of a three-phase meter as the real encoder (app_lrw.c) builds it.
 *
 * The device slots hold known meter values, the encoder builds the message, and the test
 * compares it byte by byte with the expected frame. The same frames are decoded by
 * applications/serial/codec/test_meters.js ("Frames from the firmware encoder"), so encoder
 * and decoder are checked against one another.
 *
 * The frames assume the committed feature.h of the application (FEATURE_SUBSYSTEM_POWER, so
 * battery and BACKUP come from ctr_power, faked here) and no CONFIG_CTR_ACCEL / CONFIG_CTR_THERM
 * in this test (orientation and thermometer are sent as 0).
 */

#include "app_config.h"
#include "app_device.h"
#include "app_lrw.h"
#include "drivers/drv_em1xx.h"
#include "drivers/drv_em5xx.h"
#include "drivers/drv_flowt_ft201.h"
#include "drivers/drv_iem3000.h"
#include "drivers/drv_interface.h"
#include "drivers/drv_microsens_180hs.h"
#include "drivers/drv_or_we_504.h"
#include "drivers/drv_or_we_516.h"
#include "drivers/drv_piketronic_rpp.h"
#include "drivers/drv_piketronic_rppu.h"
#include "drivers/drv_promag_mf7s.h"
#include "drivers/drv_sdm630mct.h"
#include "drivers/drv_solax_g3.h"

#include <chester/ctr_buf.h>
#include <chester/ctr_power.h>

#include <zephyr/ztest.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Fakes of what app_lrw.c takes from the rest of the application */

struct app_config g_app_config;

static struct app_driver_slot m_slots[APP_CONFIG_MAX_DEVICES];
static bool m_slot_used[APP_CONFIG_MAX_DEVICES];

struct app_driver_slot *app_device_get_slot(int device_idx)
{
	if (device_idx < 0 || device_idx >= APP_CONFIG_MAX_DEVICES || !m_slot_used[device_idx]) {
		return NULL;
	}

	return &m_slots[device_idx];
}

void app_data_lock(void)
{
}

void app_data_unlock(void)
{
}

static enum ctr_power_source m_power_source;

enum ctr_power_source ctr_power_get_source(void)
{
	return m_power_source;
}

/* Battery: rest 3555 mV, load 3540 mV, current 35 mA */
int ctr_power_lrw_encode(struct ctr_buf *buf)
{
	int ret = 0;

	ret |= ctr_buf_append_u16_le(buf, 3555);
	ret |= ctr_buf_append_u16_le(buf, 3540);
	ret |= ctr_buf_append_u8(buf, 35);

	return ret ? -ENOSPC : 0;
}

/* External line: 24000 mV, battery unknown, line present */
int ctr_power_lrw_encode_external(struct ctr_buf *buf)
{
	int ret = 0;

	ret |= ctr_buf_append_u16_le(buf, 24000);
	ret |= ctr_buf_append_u16_le(buf, 0xffff);
	ret |= ctr_buf_append_u8(buf, 1);

	return ret ? -ENOSPC : 0;
}

/* Data access of the drivers the encoder knows; their data is the slot context */
#define GET_DATA(name, type)                                                                       \
	const struct type *name##_get_data(const struct app_driver_slot *slot)                     \
	{                                                                                          \
		return slot->ctx;                                                                  \
	}

GET_DATA(sdm630mct, app_data_sdm630mct)
GET_DATA(em5xx, app_data_em5xx)

/* Types not configured in these tests: present only for the linker, with the real prototypes */
#define GET_DATA_UNUSED(name, type)                                                                \
	const struct type *name##_get_data(const struct app_driver_slot *slot)                     \
	{                                                                                          \
		ARG_UNUSED(slot);                                                                  \
		zassert_unreachable("%s not configured", #name);                                   \
		return NULL;                                                                       \
	}

GET_DATA_UNUSED(em1xx, app_data_em1xx)
GET_DATA_UNUSED(flowt_ft201, app_data_flowt_ft201)
GET_DATA_UNUSED(iem3000, app_data_iem3000)
GET_DATA_UNUSED(microsens, app_data_microsens)
GET_DATA_UNUSED(or_we_504, app_data_or_we_504)
GET_DATA_UNUSED(or_we_516, app_data_or_we_516)
GET_DATA_UNUSED(piketronic_rpp, app_data_piketronic_rpp)
GET_DATA_UNUSED(piketronic_rppu, drv_piketronic_rppu_data)
GET_DATA_UNUSED(promag_mf7s, app_data_promag_mf7s)
GET_DATA_UNUSED(solax_g3, app_data_solax_g3)

static const struct app_device_driver m_sdm_drv = {
	.name = "sdm630mct",
	.type = APP_DEVICE_TYPE_SDM630MCT,
};

static const struct app_device_driver m_em5xx_drv = {
	.name = "em5xx",
	.type = APP_DEVICE_TYPE_EM5XX,
};

/* Values as the SDM630MCT driver stores them (powers already in kW). Every value is exact in
 * Float16, so the expected bytes do not depend on rounding.
 */
CTR_BUF_DEFINE_STATIC(m_buf, 128);

static struct app_data_sdm630mct m_sdm[2];
static struct app_data_em5xx m_em;

static void fill_sdm(struct app_data_sdm630mct *d)
{
	memset(d, 0, sizeof(*d));
	d->voltage_l1 = 230.0f;
	d->voltage_l2 = 231.5f;
	d->voltage_l3 = 229.25f;
	d->current_l1 = 10.5f;
	d->current_l2 = 12.25f;
	d->current_l3 = 0.5f;
	d->power_l1 = 2.5f;
	d->power_l2 = 2.75f;
	d->power_l3 = -0.125f; /* L3 feeds back */
	d->power = 5.125f;
	d->frequency = 49.9375f;
	d->energy_in = 123456.789f; /* -> 123456789 Wh */
	d->energy_out = 4.321f;     /* -> 4321 Wh */
	d->power_factor = 0.875f;   /* not in the LoRaWAN block */
	d->valid = true;
}

static void add_slot(int idx, const struct app_device_driver *drv, uint8_t addr, void *ctx)
{
	g_app_config.devices[idx].type = drv->type;
	g_app_config.devices[idx].addr = addr;

	memset(&m_slots[idx], 0, sizeof(m_slots[idx]));
	m_slots[idx].idx = idx;
	m_slots[idx].addr = addr;
	m_slots[idx].drv = drv;
	m_slots[idx].ctx = ctx;
	k_mutex_init(&m_slots[idx].lock);
	m_slot_used[idx] = true;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(&g_app_config, 0, sizeof(g_app_config));
	memset(m_slot_used, 0, sizeof(m_slot_used));
	m_power_source = CTR_POWER_SOURCE_NONE;
	fill_sdm(&m_sdm[0]);
	fill_sdm(&m_sdm[1]);

	/* Stale bytes of an earlier message must not pass for new ones */
	ctr_buf_fill(&m_buf, 0xa5);
}

ZTEST_SUITE(lrw_encode, NULL, NULL, before, NULL, NULL);

/* One SDM630MCT at address 7: the frame codec/test_meters.js decodes */
static const uint8_t m_frame_sdm[] = {
	0x41,                               /* v4, 1 device */
	0xe3, 0x0d, 0xd4, 0x0d, 0x23,       /* battery 3555 / 3540 mV, 35 mA */
	0x00,                               /* orientation (no accelerometer in the test) */
	0x00, 0x00,                         /* thermometer (none in the test) */
	0x00,                               /* flags: no BACKUP block */
	0x12, 0x07, 0x01, 0x1e,             /* type 18, addr 7, valid, 30 bytes */
	0x30, 0x5b, 0x3c, 0x5b, 0x2a, 0x5b, /* V L1-3: 230, 231.5, 229.25 */
	0x40, 0x49, 0x20, 0x4a, 0x00, 0x38, /* I L1-3: 10.5, 12.25, 0.5 */
	0x00, 0x41, 0x80, 0x41, 0x00, 0xb0, /* P L1-3: 2.5, 2.75, -0.125 kW */
	0x20, 0x45,                         /* P total: 5.125 kW */
	0x3e, 0x52,                         /* f: 49.9375 Hz */
	0x15, 0xcd, 0x5b, 0x07,             /* energy in: 123456789 Wh */
	0xe1, 0x10, 0x00, 0x00,             /* energy out: 4321 Wh */
};

/* The same with the BACKUP block (external line 24000 mV, battery unknown, line present) */
static const uint8_t m_frame_sdm_backup[] = {
	0x41,                               /* v4, 1 device */
	0xe3, 0x0d, 0xd4, 0x0d, 0x23,       /* battery 3555 / 3540 mV, 35 mA */
	0x00,                               /* orientation */
	0x00, 0x00,                         /* thermometer */
	0x01,                               /* flags: BACKUP block follows */
	0xc0, 0x5d, 0xff, 0xff, 0x01,       /* BACKUP: line 24000 mV, battery n/a, line present */
	0x12, 0x07, 0x01, 0x1e,             /* type 18, addr 7, valid, 30 bytes */
	0x30, 0x5b, 0x3c, 0x5b, 0x2a, 0x5b, /* V L1-3 */
	0x40, 0x49, 0x20, 0x4a, 0x00, 0x38, /* I L1-3 */
	0x00, 0x41, 0x80, 0x41, 0x00, 0xb0, /* P L1-3 */
	0x20, 0x45,                         /* P total */
	0x3e, 0x52,                         /* f */
	0x15, 0xcd, 0x5b, 0x07,             /* energy in */
	0xe1, 0x10, 0x00, 0x00,             /* energy out */
};

static void print_frame(const char *what)
{
	TC_PRINT("%s (%zu B):", what, ctr_buf_get_used(&m_buf));
	for (size_t i = 0; i < ctr_buf_get_used(&m_buf); i++) {
		TC_PRINT(" %02x", ctr_buf_get_mem(&m_buf)[i]);
	}
	TC_PRINT("\n");
}

ZTEST(lrw_encode, test_sdm630mct_frame)
{
	int next_idx = -1;
	uint8_t mask = 0;
	bool backup = false;

	add_slot(0, &m_sdm_drv, 7, &m_sdm[0]);

	int packed = app_lrw_encode_multi(&m_buf, 0, &next_idx, &mask, &backup);

	print_frame("sdm630mct");
	zassert_equal(packed, 1);
	zassert_equal(next_idx, APP_CONFIG_MAX_DEVICES);
	zassert_equal(mask, BIT(0));
	zassert_false(backup);
	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm));
	zassert_mem_equal(ctr_buf_get_mem(&m_buf), m_frame_sdm, sizeof(m_frame_sdm));
	zassert_true(ctr_buf_get_used(&m_buf) <= APP_LRW_MTU);
}

ZTEST(lrw_encode, test_sdm630mct_not_valid)
{
	int next_idx;

	m_sdm[0].valid = false;
	add_slot(0, &m_sdm_drv, 7, &m_sdm[0]);

	zassert_equal(app_lrw_encode_multi(&m_buf, 0, &next_idx, NULL, NULL), 1);
	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm));

	const uint8_t *data = ctr_buf_get_mem(&m_buf) + 14;

	/* 11 Float16 NaN (exponent all ones, mantissa not zero), then two 0xFFFFFFFF energies */
	for (int i = 0; i < 11; i++) {
		uint16_t v = data[2 * i] | (data[2 * i + 1] << 8);

		zassert_equal(v & 0x7c00, 0x7c00, "value %d: 0x%04x", i, v);
		zassert_not_equal(v & 0x03ff, 0, "value %d: 0x%04x", i, v);
	}

	for (int i = 22; i < 30; i++) {
		zassert_equal(data[i], 0xff, "energy byte %d", i - 22);
	}
}

ZTEST(lrw_encode, test_sdm630mct_with_backup_block)
{
	int next_idx;
	bool backup = true;

	m_power_source = CTR_POWER_SOURCE_CTR_Z;
	add_slot(0, &m_sdm_drv, 7, &m_sdm[0]);

	zassert_equal(app_lrw_encode_multi(&m_buf, 0, &next_idx, NULL, &backup), 1);
	print_frame("sdm630mct + backup");
	zassert_true(backup, "BACKUP block sent with the meter");

	/* 10 B header + system + flags, 5 B BACKUP, 34 B device = 49 B, fits 51 */
	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm_backup));
	zassert_mem_equal(ctr_buf_get_mem(&m_buf), m_frame_sdm_backup, sizeof(m_frame_sdm_backup));
	zassert_true(ctr_buf_get_used(&m_buf) <= APP_LRW_MTU);
}

ZTEST(lrw_encode, test_two_meters_two_messages)
{
	int next_idx;
	uint8_t mask;

	add_slot(0, &m_sdm_drv, 7, &m_sdm[0]);
	add_slot(1, &m_sdm_drv, 8, &m_sdm[1]);

	/* Two blocks (2 x 34 B) do not fit 51 B: the second meter is rolled back and goes in the
	 * next message
	 */
	zassert_equal(app_lrw_encode_multi(&m_buf, 0, &next_idx, &mask, NULL), 1);
	zassert_equal(next_idx, 1);
	zassert_equal(mask, BIT(0));
	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm), "rolled back to one meter");
	zassert_mem_equal(ctr_buf_get_mem(&m_buf), m_frame_sdm, sizeof(m_frame_sdm));

	zassert_equal(app_lrw_encode_multi(&m_buf, next_idx, &next_idx, &mask, NULL), 1);
	zassert_equal(next_idx, APP_CONFIG_MAX_DEVICES);
	zassert_equal(mask, BIT(1));
	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm));

	const uint8_t *mem = ctr_buf_get_mem(&m_buf);

	/* Same frame, only the address differs */
	zassert_mem_equal(mem, m_frame_sdm, 11);
	zassert_equal(mem[11], 8, "second message carries address 8");
	zassert_mem_equal(mem + 12, m_frame_sdm + 12, sizeof(m_frame_sdm) - 12);
}

ZTEST(lrw_encode, test_same_block_as_em5xx)
{
	int next_idx;

	/* The same values in an EM5XX slot */
	memset(&m_em, 0, sizeof(m_em));
	m_em.voltage_l1 = m_sdm[0].voltage_l1;
	m_em.voltage_l2 = m_sdm[0].voltage_l2;
	m_em.voltage_l3 = m_sdm[0].voltage_l3;
	m_em.current_l1 = m_sdm[0].current_l1;
	m_em.current_l2 = m_sdm[0].current_l2;
	m_em.current_l3 = m_sdm[0].current_l3;
	m_em.power_l1 = m_sdm[0].power_l1;
	m_em.power_l2 = m_sdm[0].power_l2;
	m_em.power_l3 = m_sdm[0].power_l3;
	m_em.power = m_sdm[0].power;
	m_em.frequency = m_sdm[0].frequency;
	m_em.energy_in = m_sdm[0].energy_in;
	m_em.energy_out = m_sdm[0].energy_out;
	m_em.valid = true;

	add_slot(0, &m_em5xx_drv, 7, &m_em);

	zassert_equal(app_lrw_encode_multi(&m_buf, 0, &next_idx, NULL, NULL), 1);

	const uint8_t *mem = ctr_buf_get_mem(&m_buf);

	zassert_equal(ctr_buf_get_used(&m_buf), sizeof(m_frame_sdm));
	zassert_mem_equal(mem, m_frame_sdm, 10);
	zassert_equal(mem[10], APP_DEVICE_TYPE_EM5XX);
	zassert_equal(mem[13], 30, "EM5XX block length");
	/* Everything but the type byte is the same as the SDM630MCT frame */
	zassert_mem_equal(mem + 11, m_frame_sdm + 11, sizeof(m_frame_sdm) - 11);
}
