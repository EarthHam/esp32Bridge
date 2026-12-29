<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { messages, describeError } from './i18n.mjs';
import DeviceSettings from './DeviceSettings.vue';
import {
	bindDevice,
	firmwareValid,
	redactedExport,
	networkForm,
	networkPayload,
} from './model.mjs';
const lang = ref(localStorage.getItem('aioc-language') || 'zh'),
	t = computed(() => messages[lang.value]);
const pages = [
	'overview',
	'network',
	'bluetooth',
	'devices',
	'device',
	'firmware',
	'diagnostics',
];
const page = ref('overview'),
	menu = ref(false),
	ready = ref(false),
	authenticated = ref(false),
	initialized = ref(true),
	csrf = ref(''),
	busy = ref(false),
	notice = ref(''),
	error = ref('');
const ble = computed(() => status.value.ble || {});
const bleActions = computed(() => {
	const b = ble.value;
	if (!b.enabled) return ['enable'];
	const actions = ['disable'];
	if (b.ready && b.connected && !status.value.audioConnected)
		actions.push('offline');
	return actions;
});
function changeBle(action) {
	if (busy.value) return;
	const run = async () => {
		await api('ble', 'POST', { action });
		if (action === 'offline') notice.value = t.value.blePaused;
		else await refresh();
	};
	const confirm = {
		disable: 'bleDisableConfirm',
		offline: 'bleOfflineConfirm',
	}[action];
	if (confirm) ask(confirm, run);
	else perform(run);
}
const errorDialog = ref('');
const networkAccess = ref('');
const auth = ref({ password: '', confirm: '' }),
	status = ref({ network: {} }),
	devices = ref([]),
	config = ref(null),
	net = ref(networkForm()),
	networks = ref([]),
	scanned = ref(false),
	job = ref(null),
	file = ref(null),
	uploadProgress = ref(0),
	confirmAction = ref(null);
let interval,
	disposed = false;
const selected = computed(() => config.value?.device);
function languageChanged() {
	localStorage.setItem('aioc-language', lang.value);
	document.documentElement.lang = lang.value === 'zh' ? 'zh-CN' : 'en';
}
async function api(path, method = 'GET', data) {
	const response = await fetch(`/api/${path}`, {
		method,
		credentials: 'same-origin',
		cache: 'no-store',
		headers: {
			...(method === 'GET'
				? {}
				: {
						'Content-Type': 'application/json',
						'X-CSRF-Token': csrf.value,
					}),
		},
		body: method === 'GET' ? undefined : JSON.stringify(data || {}),
	});
	const json = await response.json();
	if (!response.ok) {
		if (json.error === 'ALREADY_INITIALIZED') {
			initialized.value = true;
			auth.value = { password: '', confirm: '' };
		}
		if (json.error === 'AUTH_REQUIRED') authenticated.value = false;
		throw new Error(json.error || response.statusText);
	}
	return json;
}
async function perform(action) {
	busy.value = true;
	error.value = '';
	notice.value = '';
	try {
		await action();
	} catch (e) {
		error.value = describeError(e.message, lang.value);
		errorDialog.value = error.value;
	} finally {
		busy.value = false;
	}
}
async function refresh(full = false) {
	const [s, d] = await Promise.all([api('status'), api('devices')]);
	status.value = s;
	devices.value = d;
	if (full) {
		config.value = await api('config');
		config.value.device = bindDevice(config.value.device, devices.value);
		net.value = networkForm(config.value.network);
	}
}
async function signIn() {
	await perform(async () => {
		if (!initialized.value && auth.value.password !== auth.value.confirm) {
			error.value = t.value.mismatch;
			return;
		}
		const result = await api(
			initialized.value ? 'auth/login' : 'auth/setup',
			'POST',
			{ password: auth.value.password },
		);
		csrf.value = result.csrf;
		authenticated.value = true;
		initialized.value = true;
		auth.value = { password: '', confirm: '' };
		await refresh(true);
	});
}
async function watchJob(id) {
	for (let i = 0; i < 180 && !disposed; i++) {
		job.value = await api(`jobs/${id}`);
		if (job.value.state === 'failed') throw new Error(job.value.error);
		if (job.value.state === 'completed') return job.value.result;
		await new Promise((r) => setTimeout(r, 800));
	}
	throw new Error('JOB_TIMEOUT');
}
async function scan() {
	await perform(async () => {
		const result = await api('network/scan', 'POST');
		networks.value = (await watchJob(result.jobId)) || [];
		networks.value = networks.value.map((n) => ({ ...n, key: n.bssid }));
		scanned.value = true;
	});
}
async function connect() {
	await perform(async () => {
		networkAccess.value = '';
		const result = await api(
			'network/apply',
			'POST',
			networkPayload(net.value, config.value.network),
		);
		networkAccess.value =
			net.value.ipMode === 'static'
				? `http://${net.value.ip}:18080/`
				: '';
		notice.value = t.value.networkSwitch;
		try {
			const network = await watchJob(result.jobId);
			networkAccess.value = network?.ip
				? `http://${network.ip}:18080/`
				: '';
			notice.value = t.value.networkSaved;
			net.value.password = '';
			await refresh(true);
		} catch (e) {
			// An address change closes the old HTTP connection; it is not proof of success or failure.
			if (!(e instanceof TypeError)) {
				networkAccess.value = '';
				throw e;
			}
			notice.value = t.value.networkSwitch;
		}
	});
}
function addressModeChanged() {
	if (net.value.ipMode !== 'static') return;
	for (const field of ['ip', 'netmask', 'gateway', 'dns', 'dns2'])
		if (!net.value[field])
			net.value[field] = status.value.network[field] || '';
}
async function save() {
	await perform(async () => {
		const candidate = JSON.parse(JSON.stringify(config.value));
		if (candidate.device.hasSecret && !candidate.device.secret)
			delete candidate.device.secret;
		const result = await api('config', 'PUT', candidate);
		await watchJob(result.jobId);
		await refresh(true);
		notice.value = t.value.saved;
	});
}
function ask(key, action) {
	confirmAction.value = { key, action };
}
async function confirmed() {
	const action = confirmAction.value.action;
	confirmAction.value = null;
	await perform(action);
}
async function restart() {
	await api('system/reboot', 'POST');
	notice.value = t.value.reconnect;
}
async function upload() {
	if (!firmwareValid(file.value)) throw new Error('UPLOAD_INVALID');
	const prepared = await api('ota/prepare', 'POST', {
		size: file.value.size,
	});
	uploadProgress.value = 0;
	const response = await new Promise((resolve, reject) => {
		const xhr = new XMLHttpRequest();
		xhr.open('POST', `/api/ota/upload?id=${prepared.jobId}`);
		xhr.setRequestHeader('Content-Type', 'application/octet-stream');
		xhr.setRequestHeader('X-CSRF-Token', csrf.value);
		xhr.upload.onprogress = (e) => {
			if (e.lengthComputable)
				uploadProgress.value = Math.round((e.loaded / e.total) * 100);
		};
		xhr.onload = () => {
			let data;
			try {
				data = JSON.parse(xhr.responseText);
			} catch {
				reject(new Error('UPLOAD_ABORTED'));
				return;
			}
			xhr.status < 300 ? resolve(data) : reject(new Error(data.error));
		};
		xhr.onerror = () => reject(new Error('UPLOAD_ABORTED'));
		xhr.timeout = 120000;
		xhr.ontimeout = xhr.onerror;
		xhr.send(file.value);
	});
	if (response.rebooting) notice.value = t.value.reconnect;
}
function download(value, name) {
	const blob = new Blob([JSON.stringify(value, null, 2)], {
			type: 'application/json',
		}),
		url = URL.createObjectURL(blob),
		a = document.createElement('a');
	a.href = url;
	a.download = name;
	a.click();
	setTimeout(() => URL.revokeObjectURL(url), 1000);
}
function selectPage(value) {
	page.value = value;
	menu.value = false;
}
async function logout() {
	await perform(async () => {
		await api('auth/logout', 'POST');
		authenticated.value = false;
		passkey.value = '';
		csrf.value = '';
	});
}
onMounted(async () => {
	languageChanged();
	try {
		const result = await api('auth/status');
		initialized.value = result.initialized;
		authenticated.value = result.authenticated;
		csrf.value = result.csrf || '';
		if (result.authenticated) await refresh(true);
	} catch (e) {
		error.value = describeError(e.message, lang.value);
		errorDialog.value = error.value;
	}
	ready.value = true;
	interval = setInterval(() => {
		if (authenticated.value && !busy.value) refresh().catch(() => {});
	}, 5000);
});
onUnmounted(() => {
	disposed = true;
	clearInterval(interval);
});
</script>
<template>
	<div class="shell">
		<header class="topbar">
			<div class="brand">
				<span class="brandmark">A</span>
				<div>
					<strong>{{ t.brand }}</strong
					><small>{{ t.tagline }}</small>
				</div>
			</div>
			<div class="top-actions">
				<select
					v-model="lang"
					aria-label="Language"
					@change="languageChanged"
				>
					<option value="zh">简体中文</option>
					<option value="en">English</option>
				</select>
				<div
					v-if="authenticated"
					class="action quiet mobile-menu"
					role="button"
					tabindex="0"
					@click="menu = !menu"
					@keydown.enter="menu = !menu"
				>
					{{ t.menu }}
				</div>
				<div
					v-if="authenticated"
					class="action quiet"
					role="button"
					tabindex="0"
					@click="logout"
					@keydown.enter="logout"
				>
					{{ t.logout }}
				</div>
			</div>
		</header>
		<div v-if="!ready" class="auth-card">{{ t.loading }}</div>
		<main v-else-if="!authenticated" class="auth-card">
			<span class="eyebrow">ESP32-S3 · AIOC</span>
			<h1>{{ initialized ? t.login : t.initialize }}</h1>
			<p>{{ initialized ? t.loginHint : t.setupHint }}</p>
			<form @submit.prevent="signIn">
				<label
					>{{ t.password
					}}<input
						v-model="auth.password"
						type="password"
						:autocomplete="
							initialized ? 'current-password' : 'new-password'
						"
						minlength="8"
						maxlength="96"
						required /></label
				><label v-if="!initialized"
					>{{ t.confirmPassword
					}}<input
						v-model="auth.confirm"
						type="password"
						autocomplete="new-password"
						minlength="8"
						required
				/></label>
				<div
					class="action primary"
					:aria-disabled="busy"
					role="button"
					tabindex="0"
					@click="!busy && signIn()"
					@keydown.enter="!busy && signIn()"
					@keydown.space.prevent="!busy && signIn()"
				>
					{{ initialized ? t.login : t.initialize }}
				</div>
			</form>
			<p v-if="error" class="error" role="alert">{{ error }}</p>
		</main>
		<div v-else class="workspace">
			<nav :class="{ open: menu }">
				<div
					v-for="item in pages"
					:key="item"
					class="nav-item"
					:class="{ selected: page === item }"
					role="button"
					tabindex="0"
					@click="selectPage(item)"
					@keydown.enter="selectPage(item)"
					@keydown.space.prevent="selectPage(item)"
				>
					{{ t[item] }}
				</div>
				<div class="sidebar-note">ESP32-S3 N16R8<br />cloudSat v2</div>
			</nav>
			<main class="content">
				<div class="page-heading">
					<div>
						<span class="eyebrow">ESP32-S3 / cloudSat</span>
						<h1>{{ t[page] }}</h1>
					</div>
					<div
						class="action outline"
						role="button"
						tabindex="0"
						:aria-disabled="busy"
						@click="!busy && perform(() => refresh())"
						@keydown.enter="!busy && perform(() => refresh())"
					>
						{{ t.refresh }}
					</div>
				</div>
				<div v-if="error" class="banner error" role="alert">
					{{ error }}
				</div>
				<div v-if="notice" class="banner success" role="status">
					{{ notice }}
				</div>
				<div v-if="busy && job" class="banner">
					<strong
						>{{ t.job }} · {{ t[job.state] || job.state }}</strong
					><progress :value="job.progress" max="100"></progress
					><span>{{ job.progress }}%</span>
				</div>
				<template v-if="page === 'overview'"
					><section class="hero card">
						<div>
							<span class="pill">{{
								status.maintenance
									? t.maintenance
									: status.network.connected
										? t.connected
										: t.offline
							}}</span>
							<h2>
								{{
									status.network.ssid ||
									status.network.apSsid ||
									'AIOC'
								}}
							</h2>
							<p>
								{{ t.host }} ·
								{{ status.network.ip || status.network.apIp }}
							</p>
						</div>
						<div class="connection-mark">↔</div>
					</section>
					<div class="stats">
						<section
							v-for="item in [
								{
									key: 'audioSession',
									value: status.audioConnected
										? t.connected
										: t.offline,
								},
								{
									key: 'serialSession',
									value:
										status.serialConnected ||
										status.ble?.connected
											? t.connected
											: t.offline,
								},
								{
									key: 'heap',
									value: `${Math.round((status.heap || 0) / 1024)} KB`,
								},
								{
									key: 'drops',
									value: status.captureFramesDropped || 0,
								},
								{
									key: 'minimumHeap',
									value: `${Math.round((status.minimumHeap || 0) / 1024)} KB`,
								},
								{
									key: 'playbackDrops',
									value: status.playbackBytesDropped || 0,
								},
							]"
							:key="item.key"
							class="card stat"
						>
							<small>{{ t[item.key] }}</small
							><strong>{{ item.value }}</strong>
						</section>
					</div>
					<div class="two-columns">
						<section class="card">
							<h2>{{ t.active }}</h2>
							<p>{{ config?.appliedProfile?.name }}</p>
							<p>{{ config?.appliedProfile?.deviceId }}</p>
							<p class="muted">{{ t.audioHint }}</p>
						</section>
						<section class="card">
							<h2>{{ t.resources }}</h2>
							<strong class="large"
								>{{
									(status.resources?.baseChannels || 0) +
									(status.resources?.endpointChannels || 0) +
									1
								}}
								/ 8</strong
							>
							<p>{{ t.reserved }}</p>
							<p
								:class="
									status.resources?.allowed
										? 'success'
										: 'error'
								"
							>
								{{
									status.resources?.allowed
										? t.available
										: describeError(
												status.resources?.error || '',
												lang,
											)
								}}
							</p>
						</section>
					</div></template
				>
				<template v-if="page === 'bluetooth'">
					<section class="card">
						<h2>{{ ble.name || t.bluetooth }}</h2>
						<p class="muted">{{ t.bleHint }}</p>
						<div v-if="ble.failed" class="banner error">
							{{ t.bleFailed }}
						</div>
						<dl>
							<dt>{{ t.bleStatus }}</dt>
							<dd>
								{{
									!ble.enabled
										? t.disabled
										: !ble.ready
											? t.bleStarting
											: ble.linkConnected
												? t.connected
												: ble.advertising
													? t.bleAdvertising
													: t.bleUnavailable
								}}
							</dd>
							<dt>{{ t.serialSession }}</dt>
							<dd>
								{{ ble.connected ? t.connected : t.offline }}
							</dd>
							<dt v-if="ble.linkConnected">ATT MTU</dt>
							<dd v-if="ble.linkConnected">{{ ble.mtu }}</dd>
							<dt>{{ t.bleBytes }}</dt>
							<dd>
								{{ ble.sent || 0 }} / {{ ble.received || 0 }}
							</dd>
							<dt>{{ t.bleErrors }}</dt>
							<dd>
								{{ ble.overflow || 0 }} /
								{{ ble.failures || 0 }}
							</dd>
						</dl>
						<div class="actions">
							<div
								v-for="action in bleActions"
								:key="action"
								class="action"
								:class="
									action === 'enable' ? 'primary' : 'outline'
								"
								role="button"
								tabindex="0"
								:aria-disabled="busy"
								@click="changeBle(action)"
								@keydown.enter="changeBle(action)"
								@keydown.space.prevent="changeBle(action)"
							>
								{{ t.bleActions[action] }}
							</div>
						</div>
					</section>
					<section class="card">
						<h2>{{ t.bleUse }}</h2>
						<p>{{ t.bleInstructions }}</p>
						<p class="muted">{{ t.bleKiss }}</p>
					</section>
				</template>
				<template v-if="page === 'network'"
					><div class="two-columns">
						<section class="card">
							<h2>{{ t.networkCurrent }}</h2>
							<dl>
								<dt>{{ t.ssid }}</dt>
								<dd>{{ status.network.ssid || '—' }}</dd>
								<dt>IP</dt>
								<dd>{{ status.network.ip || '—' }}</dd>
								<dt>{{ t.ipMode }}</dt>
								<dd>
									{{
										status.network.ipMode === 'static'
											? t.staticIp
											: t.dhcp
									}}
								</dd>
								<dt>{{ t.netmask }}</dt>
								<dd>{{ status.network.netmask || '—' }}</dd>
								<dt>{{ t.gateway }}</dt>
								<dd>{{ status.network.gateway || '—' }}</dd>
								<dt>{{ t.dns }}</dt>
								<dd>{{ status.network.dns || '—' }}</dd>
								<dt>{{ t.dns2 }}</dt>
								<dd>{{ status.network.dns2 || '—' }}</dd>
								<dt>{{ t.ap }}</dt>
								<dd>
									{{
										status.network.apEnabled
											? status.network.apSsid
											: t.disabled
									}}
								</dd>
								<dt>{{ t.host }}</dt>
								<dd>{{ status.network.apIp }}:18080</dd>
							</dl>
							<p>{{ t.wifiHint }}</p>
							<p>{{ t.networkSwitch }}</p>
							<p v-if="networkAccess">
								<a :href="networkAccess">{{ networkAccess }}</a>
							</p>
						</section>
						<section class="card">
							<h2>{{ t.network }}</h2>
							<form @submit.prevent="connect">
								<label
									>{{ t.ssid
									}}<input
										v-model="net.ssid"
										maxlength="32"
										autocomplete="off" /></label
								><label
									>{{ t.wifiPassword
									}}<input
										v-model="net.password"
										type="password"
										maxlength="63"
										:placeholder="
											net.ssid === config.network.ssid &&
											config.network.hasPassword
												? t.keepWifiPassword
												: ''
										"
										autocomplete="new-password"
								/></label>
								<label
									>{{ t.ipMode
									}}<select
										v-model="net.ipMode"
										@change="addressModeChanged"
									>
										<option value="dhcp">
											{{ t.dhcp }}
										</option>
										<option value="static">
											{{ t.staticIp }}
										</option>
									</select></label
								>
								<template v-if="net.ipMode === 'static'">
									<label
										>{{ t.ipAddress
										}}<input
											v-model="net.ip"
											maxlength="15"
											inputmode="decimal"
											placeholder="192.168.10.113"
											required
									/></label>
									<label
										>{{ t.netmask
										}}<input
											v-model="net.netmask"
											maxlength="15"
											inputmode="decimal"
											placeholder="255.255.255.0"
											required
									/></label>
									<label
										>{{ t.gateway
										}}<input
											v-model="net.gateway"
											maxlength="15"
											inputmode="decimal"
											placeholder="192.168.10.1"
											required
									/></label>
									<label
										>{{ t.dns
										}}<input
											v-model="net.dns"
											maxlength="15"
											inputmode="decimal"
											placeholder="192.168.10.1"
											required
									/></label>
									<label
										>{{ t.dns2
										}}<input
											v-model="net.dns2"
											maxlength="15"
											inputmode="decimal"
									/></label>
									<p class="muted">{{ t.staticIpHint }}</p>
								</template>
								<div
									class="action primary"
									role="button"
									tabindex="0"
									:aria-disabled="busy"
									@click="!busy && connect()"
									@keydown.enter="!busy && connect()"
								>
									{{ t.connect }}
								</div>
							</form>
						</section>
					</div>
					<section class="card">
						<div class="section-heading">
							<h2>{{ t.choose }}</h2>
							<div
								class="action outline"
								role="button"
								tabindex="0"
								:aria-disabled="busy"
								@click="!busy && scan()"
								@keydown.enter="!busy && scan()"
							>
								{{ t.scan }}
							</div>
						</div>
						<p class="muted">{{ t.stopForward }}</p>
						<div class="network-list">
							<div
								v-for="item in networks"
								:key="item.key"
								class="network-row"
								role="button"
								tabindex="0"
								@click="net.ssid = item.ssid"
								@keydown.enter="net.ssid = item.ssid"
							>
								<strong>{{ item.ssid || '—' }}</strong
								><span
									>{{ item.rssi }} dBm ·
									{{ item.channel }}</span
								>
							</div>
						</div>
						<p v-if="scanned && !networks.length">
							{{ t.noNetworks }}
						</p>
					</section></template
				>
				<template v-if="page === 'devices'"
					><p class="intro">{{ t.physical }}</p>
					<div class="two-columns">
						<section
							v-for="device in devices"
							:key="device.uiKey"
							class="card device-card"
						>
							<div class="section-heading">
								<h2>{{ device.name || device.key }}</h2>
								<span class="pill">{{ t.recognized }}</span>
							</div>
							<p class="device-id">{{ device.key }}</p>
							<dl>
								<dt>{{ t.topology }}</dt>
								<dd>{{ device.path }}</dd>
								<dt>VID : PID</dt>
								<dd>
									{{ device.vid.toString(16) }} :
									{{ device.pid.toString(16) }}
								</dd>
								<dt>{{ t.input }}</dt>
								<dd>
									{{
										device.input ? t.driver : t.unsupported
									}}
								</dd>
								<dt>{{ t.output }}</dt>
								<dd>
									{{
										device.output ? t.driver : t.unsupported
									}}
								</dd>
								<dt>{{ t.serial }}</dt>
								<dd>
									{{
										device.serialSupported
											? t.driver
											: t.unsupported
									}}
								</dd>
							</dl>
						</section>
					</div>
					<section v-if="!devices.length" class="card">
						{{ t.noDevices }}
					</section>
					<section class="card">
						<h2>{{ t.resources }}</h2>
						<p>
							{{
								status.resources?.allowed
									? t.available
									: describeError(
											status.resources?.error || '',
											lang,
										)
							}}
						</p>
						<p>{{ t.reserved }}</p>
					</section></template
				>
				<DeviceSettings
					v-if="page === 'device' && selected"
					:device="selected"
					:devices="devices"
					:text="t"
					:busy="busy"
					@save="save"
				/>
				<template v-if="page === 'firmware'"
					><div class="two-columns">
						<section class="card">
							<h2>{{ t.version }}</h2>
							<dl>
								<dt>{{ t.version }}</dt>
								<dd>{{ status.version }}</dd>
								<dt>{{ t.partition }}</dt>
								<dd>{{ status.partition }}</dd>
								<dt>{{ t.status }}</dt>
								<dd>{{ status.layout }}</dd>
							</dl>
						</section>
						<section class="card">
							<h2>{{ t.firmware }}</h2>
							<p>{{ t.otaHint }}</p>
							<label
								>{{ t.file
								}}<input
									type="file"
									accept=".bin"
									@change="file = $event.target.files[0]"
							/></label>
							<p v-if="file">
								{{ file.name }} ·
								{{ Math.round(file.size / 1024) }} KB
							</p>
							<progress
								v-if="uploadProgress"
								:value="uploadProgress"
								max="100"
							></progress>
							<div
								class="action primary"
								role="button"
								tabindex="0"
								:aria-disabled="busy || !firmwareValid(file)"
								@click="
									!busy &&
									firmwareValid(file) &&
									ask('uploadConfirm', upload)
								"
								@keydown.enter="
									!busy &&
									firmwareValid(file) &&
									ask('uploadConfirm', upload)
								"
							>
								{{ t.upload }}
							</div>
						</section>
					</div></template
				>
				<template v-if="page === 'diagnostics'"
					><section class="card">
						<h2>{{ t.diagnostics }}</h2>
						<dl>
							<dt>{{ t.uptime }}</dt>
							<dd>{{ status.uptime }}</dd>
							<dt>{{ t.minimumHeap }}</dt>
							<dd>{{ status.minimumHeap }} B</dd>
							<dt>{{ t.drops }}</dt>
							<dd>{{ status.captureFramesDropped }}</dd>
						</dl>
						<p>{{ t.sensitive }}</p>
						<div class="actions">
							<div
								class="action outline"
								role="button"
								tabindex="0"
								@click="
									download(
										redactedExport(config),
										'aioc-config.json',
									)
								"
								@keydown.enter="
									download(
										redactedExport(config),
										'aioc-config.json',
									)
								"
							>
								{{ t.export }}
							</div>
							<div
								class="action outline"
								role="button"
								tabindex="0"
								@click="
									download(
										{ status, devices },
										'aioc-diagnostics.json',
									)
								"
								@keydown.enter="
									download(
										{ status, devices },
										'aioc-diagnostics.json',
									)
								"
							>
								{{ t.exportStatus }}
							</div>
							<div
								class="action danger"
								role="button"
								tabindex="0"
								:aria-disabled="busy"
								@click="!busy && ask('rebootConfirm', restart)"
								@keydown.enter="
									!busy && ask('rebootConfirm', restart)
								"
							>
								{{ t.restart }}
							</div>
						</div>
					</section>
					<section class="card">
						<details>
							<summary>{{ t.more }}</summary>
							<pre>{{ JSON.stringify(status, null, 2) }}</pre>
						</details>
					</section></template
				>
				<footer>cloudSat v2 · ESP32-S3 · {{ status.version }}</footer>
			</main>
		</div>
		<div v-if="confirmAction" class="modal-backdrop">
			<section
				class="modal card"
				role="dialog"
				aria-modal="true"
				aria-labelledby="confirm-title"
			>
				<h2 id="confirm-title">{{ t.confirmTitle }}</h2>
				<p>{{ t[confirmAction.key] }}</p>
				<div class="actions">
					<div
						class="action outline"
						role="button"
						tabindex="0"
						@click="confirmAction = null"
						@keydown.enter="confirmAction = null"
					>
						{{ t.cancel }}
					</div>
					<div
						class="action primary"
						role="button"
						tabindex="0"
						@click="confirmed"
						@keydown.enter="confirmed"
					>
						{{ t.confirm }}
					</div>
				</div>
			</section>
		</div>
		<div v-if="errorDialog" class="modal-backdrop">
			<section
				class="modal card"
				role="alertdialog"
				aria-modal="true"
				aria-labelledby="error-title"
			>
				<h2 id="error-title">{{ t.error }}</h2>
				<p>{{ errorDialog }}</p>
				<div class="actions">
					<div
						class="action primary"
						role="button"
						tabindex="0"
						@click="errorDialog = ''"
						@keydown.enter="errorDialog = ''"
						@keydown.space.prevent="errorDialog = ''"
					>
						{{ t.confirm }}
					</div>
				</div>
			</section>
		</div>
	</div>
</template>
