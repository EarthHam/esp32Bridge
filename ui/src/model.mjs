export function bindDevice(device, devices) {
	const copy = JSON.parse(JSON.stringify(device));
	for (const [object, field] of [
		[copy.audio, 'input'],
		[copy.audio, 'output'],
		[copy.serial, 'device'],
	]) {
		const key = object[field];
		if (key !== 'aioc' && key !== 'uvk1') continue;
		const matches = devices.filter(
			(d) =>
				!d.hub &&
				(key === 'uvk1'
					? d.uvk1 || d.vid === 0x36b7
					: d.vid === 0x1209 && d.pid === 0x7388),
		);
		if (matches.length === 1) object[field] = matches[0].key;
	}
	copy.serial.type ||= 'auto';
	return copy;
}
export function options(devices, kind, selected, text) {
	const list = [{ key: 'none', label: text.disabled }];
	const available = devices.filter(
		(d) =>
			!d.hub &&
			(kind === 'serialSupported'
				? d.serialPresent || d.serialSupported
				: d[kind + 'Present'] || d[kind]),
	);
	for (const d of available)
		list.push({
			key: d.key,
			label: `${d.uvk1 || d.cdcReceiveAudio ? text.uvk1Cdc + ' · ' : ''}${d.name || 'USB'} · ${d.path}`,
			disabled: !d[kind],
			reason: d[kind] ? '' : text.unsupported,
		});
	if (selected && !list.some((d) => d.key === selected))
		list.push({
			key: selected,
			label: text.selectedMissing,
			disabled: true,
		});
	return list;
}
export function firmwareValid(file) {
	return (
		!!file &&
		file.name.endsWith('.bin') &&
		file.size >= 4096 &&
		file.size <= 2097152
	);
}
export function redactedExport(config) {
	const copy = JSON.parse(JSON.stringify(config));
	delete copy.network?.password;
	delete copy.device?.secret;
	return copy;
}

export function networkForm(saved = {}) {
	return {
		ssid: saved.ssid || '',
		password: '',
		ipMode: saved.ipMode || 'dhcp',
		ip: saved.ip || '',
		netmask: saved.netmask || '',
		gateway: saved.gateway || '',
		dns: saved.dns || '',
		dns2: saved.dns2 || '',
	};
}

export function networkPayload(form, saved) {
	const result = { ...form };
	if (!result.password && result.ssid === saved.ssid && saved.hasPassword)
		delete result.password;
	return result;
}
