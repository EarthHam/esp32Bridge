import { test } from 'node:test';
import assert from 'node:assert/strict';
import { build } from 'vite';
import vue from '@vitejs/plugin-vue';
import { createRenderer } from 'vue';
import { messages } from '../src/i18n.mjs';

// Mount the actual management page with an in-memory Vue host. No device,
// network listener or browser permissions are needed.
const compiled = await build({
	configFile: false,
	logLevel: 'error',
	plugins: [vue()],
	build: {
		write: false,
		minify: false,
		rollupOptions: {
			input: 'src/App.vue',
			preserveEntrySignatures: 'strict',
			external: ['vue'],
			output: { paths: { vue: import.meta.resolve('vue') } },
		},
	},
});
const { default: App } = await import(
	'data:text/javascript;base64,' +
		Buffer.from(compiled.output[0].code).toString('base64')
);
const element = (tag) => ({
	tag,
	children: [],
	props: {},
	options: [],
	listeners: {},
	addEventListener(name, listener) {
		this.listeners[name] = listener;
	},
});
const renderer = createRenderer({
	createElement: element,
	createText: (text) => ({ ...element('text'), text }),
	createComment: () => element('comment'),
	setElementText: (el, text) => {
		el.text = text;
	},
	setText: (el, text) => {
		el.text = text;
	},
	patchProp: (el, key, prev, value) => {
		el.props[key] = value;
	},
	parentNode: (el) => el.parent,
	nextSibling: (el) => el.parent.children[el.parent.children.indexOf(el) + 1],
	insert(el, parent, anchor) {
		el.parent = parent;
		const at = anchor
			? parent.children.indexOf(anchor)
			: parent.children.length;
		parent.children.splice(at, 0, el);
	},
	remove(el) {
		el.parent.children.splice(el.parent.children.indexOf(el), 1);
	},
});
const flatten = (el) => [el, ...el.children.flatMap(flatten)];
const flush = () => new Promise((resolve) => setImmediate(resolve));

for (const lang of ['zh', 'en'])
	test('BLE management with authenticated API / ' + lang, async () => {
		const t = messages[lang],
			calls = [],
			ble = {
				enabled: false,
				ready: true,
				advertising: false,
				linkConnected: false,
				connected: false,
			};
		const routes = {
			'/api/auth/status': {
				authenticated: true,
				initialized: true,
				csrf: 'fixture',
			},
			'/api/status': { network: {}, ble, resources: { allowed: true } },
			'/api/config': { device: { audio: {}, serial: {} }, network: {} },
			'/api/devices': [],
		};
		globalThis.localStorage = { getItem: () => lang, setItem() {} };
		globalThis.document = { documentElement: {} };
		globalThis.fetch = async (path, options) => {
			if (path !== '/api/ble')
				return { ok: true, json: () => structuredClone(routes[path]) };
			assert.equal(options.method, 'POST');
			assert.equal(options.headers['X-CSRF-Token'], 'fixture');
			const { action } = JSON.parse(options.body);
			calls.push(action);
			if (action === 'enable') ble.enabled = ble.advertising = true;
			if (action === 'disable') {
				Object.assign(ble, {
					enabled: false,
					advertising: false,
					linkConnected: false,
					connected: false,
				});
			}
			return { ok: true, json: () => ({}) };
		};
		const app = renderer.createApp(App),
			root = element('root');
		const find = (text) => flatten(root).find((el) => el.text === text);
		const click = async (text) => {
			const item = find(text);
			assert.ok(item?.props.onClick, text);
			item.props.onClick();
			await flush();
		};
		try {
			app.mount(root);
			await flush();
			await click(t.bluetooth);
			assert.ok(find(t.disabled));
			await click(t.bleActions.enable);
			assert.ok(find(t.bleAdvertising));
			assert.ok(!find(t.bleActions.offline));
			Object.assign(ble, { advertising: false, linkConnected: true });
			await click(t.refresh);
			assert.ok(find(t.connected) && find(t.offline));
			assert.ok(!find(t.bleAdvertising) && !find(t.bleActions.offline));
			ble.connected = true;
			await click(t.refresh);
			await click(t.bleActions.offline);
			await click(t.cancel);
			assert.deepEqual(calls, ['enable']);
			await click(t.bleActions.offline);
			await click(t.confirm);
			assert.deepEqual(calls, ['enable', 'offline']);
			Object.assign(ble, {
				linkConnected: false,
				connected: false,
				advertising: true,
			});
			await click(t.refresh);
			assert.ok(find(t.bleAdvertising) && !find(t.bleActions.offline));
			ble.advertising = false;
			await click(t.refresh);
			assert.ok(find(t.bleUnavailable));
			await click(t.bleActions.disable);
			await click(t.confirm);
			assert.ok(find(t.disabled));
			assert.deepEqual(calls, ['enable', 'offline', 'disable']);
		} finally {
			app.unmount();
		}
	});

test('First visit creates an admin password, later visits require login', async () => {
	const t = messages.en;
	let initialized = false;
	const submissions = [];
	globalThis.localStorage = { getItem: () => 'en', setItem() {} };
	globalThis.document = { documentElement: {} };
	globalThis.fetch = async (path, options) => {
		const data = {
			'/api/auth/status': { initialized, authenticated: false },
			'/api/status': { network: {}, resources: {} },
			'/api/config': { network: {}, device: { audio: {}, serial: {} } },
			'/api/devices': [],
		};
		if (options.method === 'POST') {
			submissions.push({ path, body: JSON.parse(options.body) });
			initialized = true;
			return { ok: true, json: () => ({ csrf: 'fixture' }) };
		}
		assert.ok(path in data);
		return { ok: true, json: () => data[path] };
	};
	const password = 'my local admin password';
	const enter = (input, value) => {
		input.value = value;
		input.listeners.input({ target: input });
	};
	for (const firstVisit of [true, false]) {
		const app = renderer.createApp(App);
		const root = element('root');
		try {
			app.mount(root);
			await flush();
			const inputs = flatten(root).filter((el) => el.tag === 'input');
			assert.equal(inputs.length, firstVisit ? 2 : 1);
			const submit = flatten(root).find(
				(el) =>
					el.tag === 'div' &&
					el.text === (firstVisit ? t.initialize : t.login),
			);
			enter(inputs[0], password);
			if (firstVisit) {
				enter(inputs[1], 'mismatch');
				await submit.props.onClick();
				assert.equal(submissions.length, 0);
				assert.ok(flatten(root).some((el) => el.text === t.mismatch));
				enter(inputs[1], password);
			}
			await submit.props.onClick();
			assert.deepEqual(submissions.at(-1), {
				path: firstVisit ? '/api/auth/setup' : '/api/auth/login',
				body: { password },
			});
			assert.ok(flatten(root).some((el) => el.text === t.logout));
		} finally {
			app.unmount();
		}
	}
});
