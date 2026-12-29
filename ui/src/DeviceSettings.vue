<script setup>
import { computed, ref } from 'vue';
import { options } from './model.mjs';
const props = defineProps({
	device: Object,
	devices: Array,
	text: Object,
	busy: Boolean,
});
const emit = defineEmits(['save']);
const showSecret = ref(false);
const inputOptions = computed(() =>
	options(props.devices, 'input', props.device.audio.input, props.text),
);
const outputOptions = computed(() =>
	options(props.devices, 'output', props.device.audio.output, props.text),
);
const serialOptions = computed(() =>
	options(
		props.devices,
		'serialSupported',
		props.device.serial.device,
		props.text,
	),
);
const uvk1Serial = computed(
	() =>
		props.device.serial.type === 'uvk1' ||
		props.devices.some(
			(d) =>
				d.key === props.device.serial.device &&
				(d.uvk1 || d.cdcReceiveAudio),
		),
);
function serialTypeChanged() {
	if (uvk1Serial.value) props.device.serial.controls = 'disabled';
}
</script>
<template>
	<div>
		<div class="two-columns">
			<section class="card">
				<h2>{{ text.connection }}</h2>
				<label
					>{{ text.deviceId
					}}<input v-model="device.deviceId" maxlength="32"
				/></label>
				<label class="check"
					><input v-model="device.authEnabled" type="checkbox" />{{
						text.cloudsatAuth
					}}</label
				>
				<template v-if="device.authEnabled">
					<label
						>{{ text.secret
						}}<input
							v-model="device.secret"
							:type="showSecret ? 'text' : 'password'"
							:placeholder="
								device.hasSecret
									? text.keepSecret
									: text.secretNew
							"
							autocomplete="new-password"
					/></label>
					<label class="check"
						><input v-model="showSecret" type="checkbox" />{{
							text.showNewSecret
						}}</label
					>
					<p class="muted">{{ text.secretHint }}</p>
				</template>
				<p class="muted" v-else>{{ text.authDisabledHint }}</p>
			</section>
			<section class="card">
				<h2>{{ text.input }} / {{ text.output }}</h2>
				<label
					>{{ text.input
					}}<select v-model="device.audio.input">
						<option
							v-for="item in inputOptions"
							:key="item.key"
							:value="item.key"
							:disabled="item.disabled"
						>
							{{ item.label
							}}{{ item.reason ? ' · ' + item.reason : '' }}
						</option>
					</select></label
				>
				<label
					>{{ text.output
					}}<select v-model="device.audio.output">
						<option
							v-for="item in outputOptions"
							:key="item.key"
							:value="item.key"
							:disabled="item.disabled"
						>
							{{ item.label
							}}{{ item.reason ? ' · ' + item.reason : '' }}
						</option>
					</select></label
				>
				<label
					>{{ text.channel
					}}<select v-model="device.audio.channel">
						<option value="average">{{ text.average }}</option>
						<option value="left">{{ text.left }}</option>
						<option value="right">{{ text.right }}</option>
					</select></label
				>
				<p class="muted">{{ text.audioHint }}</p>
			</section>
			<section class="card">
				<h2>{{ text.serial }}</h2>
				<label
					>{{ text.serial
					}}<select
						v-model="device.serial.device"
						@change="serialTypeChanged"
					>
						<option
							v-for="item in serialOptions"
							:key="item.key"
							:value="item.key"
							:disabled="item.disabled"
						>
							{{ item.label
							}}{{ item.reason ? ' · ' + item.reason : '' }}
						</option>
					</select></label
				>
				<label
					>{{ text.serialType
					}}<select
						v-model="device.serial.type"
						@change="serialTypeChanged"
					>
						<option value="auto">{{ text.serialAuto }}</option>
						<option value="serial">{{ text.serialPlain }}</option>
						<option value="uvk1">{{ text.uvk1Cdc }}</option>
					</select></label
				>
				<div class="field-grid">
					<label
						>{{ text.baud
						}}<input
							v-model.number="device.serial.baudRate"
							type="number"
					/></label>
					<label
						>{{ text.bits
						}}<select v-model.number="device.serial.dataBits">
							<option :value="7">7</option>
							<option :value="8">8</option>
						</select></label
					>
					<label
						>{{ text.stops
						}}<select v-model.number="device.serial.stopBits">
							<option :value="1">1</option>
							<option :value="2">2</option>
						</select></label
					>
					<label
						>{{ text.parity
						}}<select v-model="device.serial.parity">
							<option value="none">{{ text.none }}</option>
							<option value="odd">{{ text.odd }}</option>
							<option value="even">{{ text.even }}</option>
						</select></label
					>
				</div>
				<label class="check"
					><input
						v-model="device.serial.readOnly"
						type="checkbox"
					/>{{ text.readOnly }}</label
				>
				<label class="check"
					><input
						v-model="device.serial.controls"
						type="checkbox"
						true-value="manual"
						false-value="disabled"
						:disabled="uvk1Serial"
					/>{{ text.controls }}</label
				>
				<p class="muted" v-if="uvk1Serial">
					{{ text.uvk1ControlHint }}
				</p>
			</section>
		</div>
		<p class="muted">{{ text.saveHint }}</p>
		<div class="sticky-actions">
			<div
				class="action primary"
				role="button"
				tabindex="0"
				:aria-disabled="busy"
				@click="!busy && emit('save')"
				@keydown.enter="!busy && emit('save')"
				@keydown.space.prevent="!busy && emit('save')"
			>
				{{ text.save }}
			</div>
		</div>
	</div>
</template>
