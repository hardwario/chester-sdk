/**
 * LoRaWAN decoding tests for the three-phase meter block of payload v4 (EM5XX, SDM630MCT).
 *
 * The frames are built byte by byte as app_lrw.c encodes them: header (version 4, device
 * count), system data (8 B), flags (1 B, since v3), then per device a header
 * [type][addr][status][len] (4 B) and 11x Float16 + 2x U32 Wh (30 B).
 *
 * Run: node test_meters.js
 */

var decoder = require("./cs-decoder.js");

var passed = 0;
var failed = 0;

function check(name, actual, expected, tolerance) {
  var ok;

  if (expected === null) {
    ok = actual === null;
  } else {
    ok = actual !== null && actual !== undefined && Math.abs(actual - expected) <= (tolerance || 0);
  }

  if (ok) {
    passed++;
  } else {
    failed++;
    console.log("FAIL " + name + ": got " + actual + ", expected " + expected);
  }
}

/* Float16 bit patterns of values exactly representable in Float16 */
var F16 = {
  230: 0x5b30,
  231.5: 0x5b3c,
  229.25: 0x5b2a,
  10.5: 0x4940,
  12.25: 0x4a20,
  0.5: 0x3800,
  2.5: 0x4100,
  2.75: 0x4180,
  "-0.125": 0xb000,
  5.25: 0x4540,
  49.9375: 0x523e,
  NaN: 0x7e00
};

function le(raw, size) {
  var bytes = [];

  for (var i = 0; i < size; i++) {
    bytes.push((raw >>> (8 * i)) & 0xff);
  }

  return bytes;
}

/* Meter block data: 11x Float16 (V L1-3, I L1-3, P L1-3, P total, f) + energy in/out U32 Wh */
function meter_data(f16s, wh_in, wh_out) {
  var bytes = [];

  f16s.forEach(function (v) {
    bytes = bytes.concat(le(F16[v], 2));
  });

  return bytes.concat(le(wh_in, 4), le(wh_out, 4));
}

function block(type, addr, status, bytes) {
  return [type, addr, status, bytes.length].concat(bytes);
}

/* v4 message: header, system data (8 B), flags (no BACKUP block), device blocks */
function message(blocks) {
  var bytes = [0x40 | blocks.length, 0, 0, 0, 0, 0, 0, 0, 0, 0x00];

  blocks.forEach(function (b) {
    bytes = bytes.concat(b);
  });

  return bytes;
}

/* Decoded as ChirpStack outputs it: through JSON, so a Float16 NaN becomes null */
function decode(bytes) {
  return JSON.parse(JSON.stringify(decoder.decodeUplink({ bytes: bytes }).data));
}

var values = ["230", "231.5", "229.25", "10.5", "12.25", "0.5", "2.5", "2.75", "-0.125", "5.25",
  "49.9375"];

/* SDM630MCT (type 18), valid */
var sdm = message([block(18, 7, 0x01, meter_data(values, 123456789, 4321))]);

check("sdm630mct frame length (fits 51 B)", sdm.length, 44);

var m = decode(sdm);
var d = m.devices[0];

check("sdm630mct version", m.version, 4);
check("sdm630mct device_count", m.device_count, 1);
check("sdm630mct type", d.type, 18);
check("sdm630mct addr", d.addr, 7);
check("sdm630mct valid", d.valid ? 1 : 0, 1);
if (d.type_name !== "sdm630mct") {
  failed++;
  console.log("FAIL sdm630mct type_name: got " + d.type_name);
} else {
  passed++;
}
check("sdm630mct voltage_l1", d.data.voltage_l1, 230);
check("sdm630mct voltage_l2", d.data.voltage_l2, 231.5);
check("sdm630mct voltage_l3", d.data.voltage_l3, 229.25);
check("sdm630mct current_l1", d.data.current_l1, 10.5);
check("sdm630mct current_l2", d.data.current_l2, 12.25);
check("sdm630mct current_l3", d.data.current_l3, 0.5);
check("sdm630mct power_l1", d.data.power_l1, 2.5);
check("sdm630mct power_l2", d.data.power_l2, 2.75);
check("sdm630mct power_l3 (export, negative)", d.data.power_l3, -0.125);
check("sdm630mct power_total", d.data.power_total, 5.25);
check("sdm630mct frequency", d.data.frequency, 49.9375);
check("sdm630mct energy_in kWh", d.data.energy_in, 123456.789, 1e-9);
check("sdm630mct energy_out kWh", d.data.energy_out, 4.321, 1e-9);

/* SDM630MCT that did not answer: NaN values, energies not available */
var nan = [];
for (var i = 0; i < 11; i++) {
  nan.push("NaN");
}

d = decode(message([block(18, 7, 0x01, meter_data(nan, 0xffffffff, 0xffffffff))])).devices[0];

check("sdm630mct n/a voltage_l1", d.data.voltage_l1, null);
check("sdm630mct n/a power_total", d.data.power_total, null);
check("sdm630mct n/a energy_in", d.data.energy_in, null);
check("sdm630mct n/a energy_out", d.data.energy_out, null);

/* EM5XX (type 9) with the same data decodes to the same output keys and values */
var e = decode(message([block(9, 7, 0x01, meter_data(values, 123456789, 4321))])).devices[0];
var keys = ["voltage_l1", "voltage_l2", "voltage_l3", "current_l1", "current_l2", "current_l3",
  "power_l1", "power_l2", "power_l3", "power_total", "frequency", "energy_in", "energy_out"];

d = decode(sdm).devices[0];

check("em5xx and sdm630mct same key count", Object.keys(e.data).length, Object.keys(d.data).length);
keys.forEach(function (k) {
  check("em5xx == sdm630mct " + k, d.data[k], e.data[k], 1e-9);
});

/* An unknown type before the meter is skipped by its length */
var two = message([
  block(99, 1, 0x01, [1, 2, 3]),
  block(18, 7, 0x01, meter_data(values, 1000, 0))
]);

m = decode(two);

check("skip unknown: device_count", m.device_count, 2);
check("skip unknown: meter type", m.devices[1].type, 18);
check("skip unknown: meter energy_in", m.devices[1].data.energy_in, 1);

/* Frames from the firmware encoder: the bytes app_lrw.c builds in
 * tests/applications/serial/lrw_encode (m_frame_sdm, and the same with the BACKUP block) */
function hex(s) {
  return s.split(" ").map(function (x) {
    return parseInt(x, 16);
  });
}

var fw = hex("41 e3 0d d4 0d 23 00 00 00 00 12 07 01 1e 30 5b 3c 5b 2a 5b 40 49 20 4a 00 38 " +
  "00 41 80 41 00 b0 20 45 3e 52 15 cd 5b 07 e1 10 00 00");
var fw_backup = hex("41 e3 0d d4 0d 23 00 00 00 01 c0 5d ff ff 01 12 07 01 1e 30 5b 3c 5b 2a 5b " +
  "40 49 20 4a 00 38 00 41 80 41 00 b0 20 45 3e 52 15 cd 5b 07 e1 10 00 00");

/* The values the encoder test puts into the slot (powers in kW, energies in kWh) */
var fw_values = {
  voltage_l1: 230, voltage_l2: 231.5, voltage_l3: 229.25,
  current_l1: 10.5, current_l2: 12.25, current_l3: 0.5,
  power_l1: 2.5, power_l2: 2.75, power_l3: -0.125, power_total: 5.125,
  frequency: 49.9375, energy_in: 123456.789, energy_out: 4.321
};

[["firmware frame", fw], ["firmware frame + backup", fw_backup]].forEach(function (c) {
  var msg = decode(c[1]);
  var dev = msg.devices[0];

  check(c[0] + ": battery voltage_rest", msg.voltage_rest, 3.555, 1e-9);
  check(c[0] + ": battery voltage_load", msg.voltage_load, 3.54, 1e-9);
  check(c[0] + ": battery current_load", msg.current_load, 35);
  check(c[0] + ": type", dev.type, 18);
  check(c[0] + ": addr", dev.addr, 7);
  keys.forEach(function (k) {
    check(c[0] + ": " + k, dev.data[k], fw_values[k], 1e-9);
  });
});

var b = decode(fw_backup).backup;

check("firmware frame + backup: line_voltage", b && b.line_voltage, 24);
check("firmware frame + backup: battery_voltage n/a", b ? b.battery_voltage : 0, null);
if (!b || b.backup_state !== "connected") {
  failed++;
  console.log("FAIL firmware frame + backup: backup_state " + (b && b.backup_state));
} else {
  passed++;
}

console.log(passed + " passed, " + failed + " failed");
process.exit(failed ? 1 : 0);
