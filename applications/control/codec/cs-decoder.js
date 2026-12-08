var cursor = 0;
var buffer;

// Chirpstack v4
function decodeUplink(input) {

	// Keep for repeated unit tests
	cursor = 0;

	buffer = input.bytes || input;
	var data = {};

	// The status uplink (commands, heartbeat, events) has a layout of its own
	if (input.fPort === STATUS_PORT) {
		if (buffer.length !== 7 && buffer.length !== 10) {
			return { errors: ['status uplink must be 7 or 10 bytes, got ' + buffer.length] };
		}
		decode_status(data);
		return { data: data };
	}

	// Trigger events with ms timestamps and channel series have a layout of their own
	if (input.fPort === 3) {
		// Header bit 2 tells a counter series packet from a trigger event packet
		if (buffer[0] & BIT(2)) {
			decode_counter_series(data, input.recvTime);
		} else if (buffer[0] & BIT(4)) {
			decode_power_event(data);
		} else {
			decode_trigger_events(data);
		}
		return { data: data };
	}

	var header = u8();

	if (header & BIT(0)) {
		decode_batt(data);
	}

	if (header & BIT(1)) {
		decode_accel(data);
	}

	if ((header & BIT(2))) {
		decode_therm(data);
	}

	if (header & BIT(3)) {
		decode_backup(data);
	}

	if (header & BIT(4)) {
		decode_w1(data);
	}

	if (header & BIT(5)) {
		decode_ble_tags(data);
	}

	if (header & BIT(6)) {
		decode_x0_inputs(data, 'inputs_a', 4);
	}

	// A frame with only this bit set is the second uplink of an 8-channel report
	// that did not fit one frame: it carries channels 5-8 and nothing else.
	if (header & BIT(7)) {
		decode_x0_inputs(data, 'inputs_b', 4);
	}

	// The sensors group rides on the X0-A header bit; the header byte is full so
	// there is no bit of its own available.
	if (header & BIT(6)) {
		decode_sensors(data);
	}

	return { data: data };
}

// fPort 3 — trigger event packet
// Layout: header u8 | timestamp_base u32_le | trigger_channel_mask u8 |
//         trigger_states u8 | event_count u8 | N × (offset_ms u24_le, ch_idx:4 | ev_type:4)
function decode_trigger_events(data) {
	var header = u8();
	data.header = header;
	data.time_synced = (header & BIT(1)) ? true : false;

	data.timestamp_base = u32();
	data.trigger_channel_mask = u8();

	var states = u8();
	data.trigger_states = [];
	for (var ch = 0; ch < 8; ch++) {
		if (data.trigger_channel_mask & BIT(ch)) {
			data.trigger_states.push((states & BIT(ch)) ? 1 : 0);
		} else {
			data.trigger_states.push(null);
		}
	}

	var count = u8();
	data.events = [];

	for (var i = 0; i < count; i++) {
		var b0 = u8();
		var b1 = u8();
		var b2 = u8();
		var offset_ms = b0 | (b1 << 8) | (b2 << 16);
		var packed = u8();
		var ch_idx = (packed >> 4) & 0x0f;
		var ev_type = packed & 0x0f;
		data.events.push({
			offset_ms: offset_ms,
			channel: ch_idx + 1,
			type: ev_type === 1 ? 'active' : 'inactive'
		});
	}
}

// fPort 3 counter series packet (header bit 2). Layout:
//   u8 header (bit1 time synced, bit2 series, bit3 u16 deltas)
//   u32 ts_base (end of the first window), u32 ts_now (device time at encoding)
//   u16 aggreg_s, u8 n, u8 channel_mask
//   per set bit: u32 value (counter at the end of the last window) + n deltas
// Window k ends at ts_base + k * aggreg_s (device time). Without RTC sync the device
// time is mapped to wall time through the receive time: rx - (ts_now - ts).
function decode_counter_series(data, recvTime) {
	var header = u8();
	var wide = (header & BIT(3)) ? true : false;

	data.header = header;
	data.time_synced = (header & BIT(1)) ? true : false;

	var ts_base = u32();
	var ts_now = u32();
	var aggreg = u16();
	var n = u8();
	var mask = u8();

	data.counter_series = {
		timestamp_base: ts_base,
		timestamp_now: ts_now,
		interval_aggreg: aggreg,
		channels: []
	};

	// Wall-clock seconds of device time `ts`, or null when it cannot be resolved
	var rx = recvTime ? Math.floor(new Date(recvTime).getTime() / 1000) : null;
	function wall(ts) {
		if (data.time_synced) {
			return ts;
		}
		return rx === null ? null : rx - (ts_now - ts);
	}

	for (var ch = 0; ch < 8; ch++) {
		if (!(mask & BIT(ch))) {
			continue;
		}

		var value = u32();
		var points = [];
		for (var k = 0; k < n; k++) {
			var delta = wide ? u16() : u8();
			var end = ts_base + k * aggreg;
			points.push({ timestamp: wall(end), delta: delta });
		}

		data.counter_series.channels.push({ channel: ch + 1, totalizer: value, series: points });
	}
}

// fPort 3 power line event packet (header bit 4), sent on every line change. Layout:
//   header u8 (bit1 = unix time, bit4 = power event) | timestamp u32_le |
//   line u8 (0 unknown, 1 disconnected, 2 connected) | line_voltage_mv u16_le (0xffff unknown)
function decode_power_event(data) {
	var header = u8();
	data.time_synced = (header & BIT(1)) ? true : false;
	data.timestamp = u32();
	var line = u8();
	var mv = u16();
	data.backup = {
		line_voltage: mv !== 0xffff ? mv / 1000 : null,
		backup_state: line === 2 ? 'connected' : (line === 1 ? 'disconnected' : null)
	};
}

// Common parser functions
// Do not touch unless needed
// Keep in sync with other catalog apps

// The Things Network
function Decoder(bytes, port) {
	var decoded = decodeUplink({ bytes: bytes, fPort: port });
	return decoded.data;
}

// Chirpstack v3
function Decode(fPort, bytes) {
	var decoded = decodeUplink({ fPort: fPort, bytes: bytes });
	return decoded.data;
}

/* A value the device could not measure is left OUT of the output rather than
 * reported as null. A key that is absent reads as "no reading this uplink",
 * whereas a wall of `voltage_rest: null` style entries is noise that has to be
 * filtered downstream. The one deliberate exception is `flooded`, which stays
 * three-state (yes / no / null) because null there means "state unknown" and
 * consumers are expected to distinguish that from dry. */
function set_if_valid(data, key, value) {
	if (value !== null) {
		data[key] = value;
	}
}

function decode_batt(data) {
	var voltage_rest = u16();
	var voltage_load = u16();
	var current_load = u8();

	set_if_valid(data, 'voltage_rest', voltage_rest === 0xffff ? null : voltage_rest / 1000);
	set_if_valid(data, 'voltage_load', voltage_load === 0xffff ? null : voltage_load / 1000);
	set_if_valid(data, 'current_load', current_load === 0xff ? null : current_load);
}

function decode_accel(data) {
	var orientation = u8();

	set_if_valid(data, 'orientation', orientation === 0xff ? null : orientation);
}

function decode_therm(data) {
	var temperature = s16();

	set_if_valid(data, 'therm_temperature', temperature === 0x7fff ? null : temperature / 100);
}

// External power line (CHESTER-Z or X4), same block and output as push/current
function decode_backup(data) {
	var line_mv = u16();
	var battery_mv = u16();
	var state = u8();

	data.backup = {
		line_voltage: line_mv !== 0xffff ? line_mv / 1000 : null,
		battery_voltage: battery_mv !== 0xffff ? battery_mv / 1000 : null,
		backup_state: state !== 0 ? 'connected' : 'disconnected'
	};
}

function decode_w1(data) {
	data.w1_thermometers = [];

	var count = u8();

	for (var i = 0; i < count; i++) {
		var t = s16();

		if (t === 0x7fff) {
			t = null;
		} else {
			t = t / 100;
		}

		data.w1_thermometers.push(t);
	}
}

function decode_ble_tags(data) {
	data.ble_tags = [];

	var count = u8();

	for (var i = 0; i < count; i++) {
		var tag = {};

		var t = s16();
		var h = u8();

		if (t === 0x7fff) {
			t = null;
		} else {
			t = t / 100;
		}

		if (h === 0xff) {
			h = null;
		} else {
			h = h / 2;
		}

		tag.temperature = t;
		tag.humidity = h;

		data.ble_tags.push(tag);
	}
}

function decode_x0_inputs(data, key, count) {
	data[key] = [];
	for (var i = 0; i < count; i++) {
		var type = u8();
		var input;
		switch (type) {
			case 1: // trigger
				var val = u8();
				input = {
					type: 'trigger',
					state: val & 0x01 ? true : false,
					trigger_active: (val & 0x02) ? true : false,
					trigger_inactive: (val & 0x04) ? true : false
				};
				break;
			case 2: // counter
				input = {
					type: 'counter',
					count: u32(),
					delta: u16()
				};
				break;
			case 3: // voltage
				var value = u16();
				input = { type: 'voltage' };
				/* A sensor's measure channel reports the type with no value at
				 * all: its reading belongs to data.sensors, so 0xffff means
				 * "nothing to report here" and the key is left out entirely
				 * rather than shown as null. */
				set_if_valid(input, 'voltage', value === 0xffff ? null : value / 100);
				break;
			case 4: // current
				var value = u16();
				input = { type: 'current' };
				set_if_valid(input, 'current', value === 0xffff ? null : value / 100);
				break;
			case 5: // power - driven by the sensor layer, no payload
				// Readings for this channel live in data.sensors, not here.
				input = { type: 'power' };
				break;
			default: // disabled or unknown - skip
				input = { type: 'disabled' };
				break;
		}
		data[key].push(input);
	}
}

// Pluggable SENSORS group, appended after the X0 blocks. Layout:
//   [u8 count] then per sensor [u8 type][u8 status][u8 data_len][data]
//   status: bit0 = valid, bits 4-5 = slot (0-based), so `index` matches the CBOR
//   `index` and the `sensor-N` config key even when a lower slot is empty
// Each sensor's data is length-prefixed so an unknown type can be skipped whole.
// Guarded on there being at least one byte left, which makes this safe for stock
// firmware that emits nothing here.
function decode_sensors(data) {
	if ((buffer.length - cursor) < 1) {
		return;
	}

	var count = u8();
	data.sensors = [];

	for (var i = 0; i < count; i++) {
		var type = u8();
		var status = u8();
		var valid = !!(status & 0x01);
		var len = u8();
		var end = cursor + len;
		var sensor = { index: ((status >> 4) & 0x03) + 1, type: type, valid: valid, data: {} };

		if (end > buffer.length) {
			break; // truncated frame: never read past the end
		}

		if (type === 1 && len >= 3) { // LD-81 flood detector
			var mv = u16(); // 0xffff = invalid
			var flooded = u8();
			// volts, matching the CBOR codec (cbor-decoder.yaml $div 1000 /
			// $fpp 2); omitted entirely when there is no reading
			set_if_valid(sensor.data, 'sensor_voltage',
				     (valid && mv !== 0xffff) ? mv / 1000 : null);
			/* Three-state on purpose: "yes" flooded / "no" dry / null unknown.
			 * Unlike the others this one is NOT omitted — null here means the
			 * state could not be determined, which a consumer must be able to
			 * tell apart from dry. */
			sensor.data.flooded = valid ? (flooded ? 'yes' : 'no') : null;
		}

		cursor = end; // skip anything unread, including unknown types
		data.sensors.push(sensor);
	}
}

/* Status uplink on fPort 4, 7 bytes, or 10 with the firmware version (layout in
 * src/app_lrw_cmd.c). Sent after every output command, when a pulse ends and when the
 * fail-safe trips, and with `app config lrw-report status` also as the heartbeat and on input
 * change, boot, power loss and power return. */
var STATUS_PORT = 4;

var STATUS_REASONS = {
	0: 'heartbeat',
	1: 'input_change',
	2: 'command_done',
	3: 'command_rejected',
	4: 'status_request',
	5: 'boot',
	6: 'power_lost',
	7: 'power_back',
	8: 'failsafe',
	9: 'pulse_finished'
};

function decode_status(data) {
	var flags = u8();
	var inputs = u8();
	var outputs = u8();
	var line_voltage = u8();
	var battery = u8();
	var temperature = s8();
	var last_command = u8();

	var reason = flags >> 4;

	data.reason = STATUS_REASONS[reason] || reason;

	// The voltage byte is 0xff without a CHESTER-X4 (nothing measured) or when its voltage read
	// failed; the 24 V flag is left out then
	if (line_voltage !== 0xff) {
		data.line_present = (flags & BIT(0)) !== 0;
	}

	data.class_c = (flags & BIT(1)) !== 0;
	data.failsafe_tripped = (flags & BIT(2)) !== 0;

	for (var i = 0; i < 4; i++) {
		data['input_' + (i + 1) + '_active'] = (inputs & BIT(i)) !== 0;
		data['input_' + (i + 1) + '_changed'] = (inputs & BIT(i + 4)) !== 0;
		data['output_' + (i + 1) + '_state'] = (outputs & BIT(i)) !== 0;
		data['output_' + (i + 1) + '_pulse'] = (outputs & BIT(i + 4)) !== 0;
	}

	set_if_valid(data, 'line_voltage', line_voltage === 0xff ? null : line_voltage / 5);
	// Only measured on battery, after the 24 V supply was lost
	set_if_valid(data, 'battery_voltage', battery === 0xff ? null : battery / 50);
	set_if_valid(data, 'therm_temperature', temperature === -128 ? null : temperature);
	data.last_command = last_command;

	if (buffer.length === 10) {
		data.firmware_version = u8() + '.' + u8() + '.' + u8();
	}
}

/* Output commands, downlink on fPort 4 (ChirpStack v4 ignores the returned fPort: enqueue the
 * downlink on fPort 4 there). input.data takes one of:
 *   { "set": { "output_1": true, "output_3": false } }    named outputs on/off, the others untouched
 *   { "toggle": ["output_2", "output_4"] }
 *   { "pulse": { "outputs": ["output_1"], "seconds": 10 } }  on for 1 to 255 s, then off
 *   { "status": true }                                      status request */
function encodeDownlink(input) {
	var d = input.data || {};
	var mask;

	if (d.set !== undefined) {
		mask = 0;
		var states = 0;
		for (var name in d.set) {
			var bit = output_bit(name);
			if (bit < 0) {
				return { errors: ['unknown output: ' + name] };
			}
			if (d.set[name] !== true && d.set[name] !== false) {
				return { errors: [name + ' must be true or false'] };
			}
			mask |= BIT(bit);
			if (d.set[name]) {
				states |= BIT(bit);
			}
		}
		if (mask === 0) {
			return { errors: ['set names no output'] };
		}
		return { fPort: STATUS_PORT, bytes: [0x01, mask, states] };
	}

	if (d.toggle !== undefined) {
		mask = outputs_mask(d.toggle);
		if (mask < 0) {
			return { errors: ['toggle needs a list of known outputs'] };
		}
		return { fPort: STATUS_PORT, bytes: [0x02, mask] };
	}

	if (d.pulse !== undefined) {
		if (!d.pulse || typeof d.pulse !== 'object') {
			return { errors: ['pulse needs outputs and seconds'] };
		}
		mask = outputs_mask(d.pulse.outputs);
		var seconds = d.pulse.seconds;
		if (mask < 0) {
			return { errors: ['pulse needs a list of known outputs'] };
		}
		if (typeof seconds !== 'number' || seconds < 1 || seconds > 255 || seconds % 1 !== 0) {
			return { errors: ['pulse seconds must be 1 to 255'] };
		}
		return { fPort: STATUS_PORT, bytes: [0x03, mask, seconds] };
	}

	if (d.status) {
		return { fPort: STATUS_PORT, bytes: [0x10] };
	}

	return { errors: ['expected set, toggle, pulse or status'] };
}

function output_bit(name) {
	var m = /^output_([1-4])$/.exec(name);
	return m ? parseInt(m[1], 10) - 1 : -1;
}

function outputs_mask(list) {
	if (!Array.isArray(list) || list.length === 0) {
		return -1;
	}
	var mask = 0;
	for (var i = 0; i < list.length; i++) {
		var bit = output_bit(list[i]);
		if (bit < 0) {
			return -1;
		}
		mask |= BIT(bit);
	}
	return mask;
}

function BIT(index) {
	return (1 << index);
}

function s8() {
	var value = buffer.slice(cursor)[0];
	cursor += 1;
	return value > 0x7F ? value - 0x100 : value;
}

function u8() {
	var value = buffer.slice(cursor)[0];
	cursor += 1;
	return value;
}

function s16() {
	var value = buffer.slice(cursor);
	value = value[0] | (value[1] << 8);
	cursor += 2;
	return value > 0x7FFF ? value - 0x10000 : value;
}

function u16() {
	var value = buffer.slice(cursor);
	value = value[0] | (value[1] << 8);
	cursor += 2;
	return value;
}

function u32() {
	var value = buffer.slice(cursor);
	value = value[0] | (value[1] << 8) | (value[2] << 16) | (value[3] << 24);
	cursor += 4;
	return value >>> 0; // convert to unsigned 32-bit
}

function s32() {
	var value = buffer.slice(cursor);
	value =
		(buffer[0]) |
		(buffer[1] << 8) |
		(buffer[2] << 16) |
		(buffer[3] << 24);
	cursor += 4;
	return value;
}

// Used for testing
function setBuffer(buf) {
	buffer = buf;
	cursor = 0;
}

if (typeof module !== "undefined") {
	module.exports = {
		decodeUplink,
		Decoder,
		Decode,
		s8,
		u8,
		s16,
		u16,
		s32,
		u32,
		setBuffer
	};

}
