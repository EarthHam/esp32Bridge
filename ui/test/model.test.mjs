import { test } from 'node:test';
import assert from 'node:assert/strict';
import { messages, errors } from '../src/i18n.mjs';
import {
	options,
	bindDevice,
	redactedExport,
	firmwareValid,
	networkForm,
	networkPayload,
} from '../src/model.mjs';
test('Both languages cover every label and error', () => {
	assert.deepEqual(
		Object.keys(messages.zh).sort(),
		Object.keys(messages.en).sort(),
	);
	for (const pair of Object.values(errors))
		assert(pair.length === 2 && pair.every(Boolean));
});
test('Selectors list actual audio/CDC devices and keep missing selections visible', () => {
	const devices = [
		{
			key: 'k1',
			name: 'PUYA',
			path: '1',
			uvk1: true,
			input: true,
			serialSupported: true,
		},
		{
			key: 'card',
			name: 'USB Audio',
			path: '2',
			input: true,
			output: true,
		},
		{
			key: 'port',
			name: 'CH340',
			path: '3',
			serialPresent: true,
			serialSupported: true,
		},
		{ key: 'other', name: 'Storage', path: '4' },
	];
	const input = options(devices, 'input', 'missing', messages.en);
	assert.deepEqual(
		input.map((d) => d.key),
		['none', 'k1', 'card', 'missing'],
	);
	assert.equal(input.find((d) => d.key === 'missing').disabled, true);
	assert.deepEqual(
		options(devices, 'output', 'none', messages.en).map((d) => d.key),
		['none', 'card'],
	);
	assert.deepEqual(
		options(devices, 'serialSupported', 'none', messages.en).map(
			(d) => d.key,
		),
		['none', 'k1', 'port'],
	);
	const bound = bindDevice(
		{
			audio: { input: 'uvk1', output: 'none' },
			serial: { device: 'uvk1' },
		},
		devices,
	);
	assert.equal(bound.audio.input, 'k1');
	assert.equal(bound.serial.device, 'k1');
});
test('Exports redact single-device secrets and Wi-Fi passwords', () => {
	const config = {
		network: { password: 'wifi' },
		device: { secret: 'secret value' },
	};
	const result = redactedExport(config);
	assert(!('password' in result.network));
	assert(!('secret' in result.device));
	assert.equal(config.device.secret, 'secret value');
});
test('OTA size limits match the two MiB slots', () => {
	assert(firmwareValid({ name: 'signed.bin', size: 2097152 }));
	assert(!firmwareValid({ name: 'signed.bin', size: 2097153 }));
	assert(!firmwareValid({ name: 'bad.txt', size: 4096 }));
	assert(!firmwareValid({ name: 'bad.bin', size: 20 }));
});
test('Network form migrates legacy DHCP and retains static settings without loading secrets', () => {
	assert.equal(networkForm({ ssid: 'old' }).ipMode, 'dhcp');
	const saved = {
		ssid: 'wifi',
		password: 'hidden',
		hasPassword: true,
		ipMode: 'static',
		ip: '192.168.10.113',
		netmask: '255.255.255.0',
		gateway: '192.168.10.1',
		dns: '1.1.1.1',
		dns2: '',
	};
	const form = networkForm(saved);
	assert.equal(form.password, '');
	assert.equal(form.ip, saved.ip);
	assert.equal(form.ipMode, 'static');
	assert(!('password' in networkPayload(form, saved)));
	assert.equal(
		networkPayload({ ...form, password: 'new-password' }, saved).password,
		'new-password',
	);
	assert.equal(
		networkPayload({ ...form, ssid: 'open-network' }, saved).password,
		'',
	);
	assert.equal(
		networkPayload(form, { ...saved, hasPassword: false }).password,
		'',
	);
});
