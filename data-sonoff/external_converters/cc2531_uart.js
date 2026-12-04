// External converter for the hand-written CC2531 firmware in cc2531-node/.
//
// The firmware prints nothing on the Zigbee side but one ZCL attributeReport per
// byte typed on /dev/ttyACM1:
//
//     cluster   0x0402 (msTemperatureMeasurement)
//     attribute 0x000A
//     value     0x2000 | byte
//
// This converter turns that back into text: it appends every printable byte to
// a 64 character buffer and publishes the buffer as `text`, so the last thing
// written to the serial port shows up in the MQTT payload of the device.
//
// See HANDOFF.md for the whole chain (USB CDC -> CC2531 -> Sonoff Dongle-E ->
// zigbee2mqtt).
const exposes = require('zigbee-herdsman-converters/lib/exposes');
const e = exposes.presets;
const ea = exposes.access;

const fzText = {
    cluster: 'msTemperatureMeasurement',
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg, publish, options, meta) => {
        const value = msg.data['measuredValue'];
        if (typeof value !== 'number' || (value & 0x2000) === 0) return;

        const byte = value & 0xff;
        if (byte < 0x20 || byte > 0x7e) return { last_byte: byte };

        // The buffer lives on the device so it survives between reports.
        const device = meta.device;
        device.text = ((device.text || '') + String.fromCharCode(byte)).slice(-64);
        return { text: device.text, last_byte: byte };
    },
};

module.exports = {
    zigbeeModel: ['CC2531_UART'],
    model: 'CC2531_UART',
    vendor: 'opencode',
    description: 'CC2531 custom firmware: USB CDC to Zigbee text bridge',
    fromZigbee: [fzText],
    toZigbee: [],
    exposes: [e.text('text', ea.STATE), e.numeric('last_byte', ea.STATE)],
};
