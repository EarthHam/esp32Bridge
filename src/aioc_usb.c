#include "aioc_usb.h"
#include "usb_descriptors.h"
#include "usb_resources.h"
#include "uvk1_cdc.h"
#include "cloudsat_bridge.h"

#include <inttypes.h>
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"
#include "usb/vcp_ch34x.h"

#define STREAM_TRANSFERS 4
#define ISO_PACKETS 8
#define MAX_TRANSFERS 10
#define RATE 48000

static const char *TAG = "aioc";
static usb_host_client_handle_t client;
static usb_device_handle_t device;
static uint8_t selected_address;
static aioc_layout_t layout;
static aioc_layout_t serial_layout;
typedef usb_resource_device_t usb_record_t;
static usb_record_t records[8];
static SemaphoreHandle_t registry_lock, command_lock;
static usb_record_t *input_record, *output_record, *serial_record;
static app_device_t running_audio, running_serial;
static atomic_bool audio_ready;
static QueueHandle_t commands;
static QueueHandle_t enumeration_queue;
static QueueHandle_t serial_writes;
static EventGroupHandle_t network_result;
static atomic_bool connected, serial_accepting, stop_audio_requested, stop_serial_requested;
static usb_transfer_t *serial_rx, *serial_tx;
static bool serial_running, serial_rx_pending;
static uint8_t control_lines;
typedef struct { uint8_t *data; size_t length, offset; } serial_write_t;
static serial_write_t raw_write, ch_write;
static bool disconnected;
static _Atomic(cdc_acm_dev_hdl_t) ch_port;
static SemaphoreHandle_t ch_lock;
static bool streaming;
static bool serial_ready;
static usb_transfer_t *transfers[MAX_TRANSFERS];
static unsigned transfer_count;
static unsigned pending;
static usb_transfer_t *control;
static bool control_done = true;
static uint64_t mic_bytes, mic_packets, speaker_bytes, feedback_packets, errors, skipped;
static uint64_t squares, samples;
static int peak;
static uint32_t feedback_q16 = 48 << 16;
static uint32_t fractional_samples;
static atomic_uint serial_tx_bytes, serial_rx_bytes;
static uvk1_cdc_t uvk1;
static bool uvk1_audio_running, uvk1_serial_requested, native_audio_requested;
static int64_t uvk1_heartbeat_at, uvk1_audio_at;
static uint8_t uvk1_serial_buffer[64];
static size_t uvk1_serial_length;
static atomic_uint uvk1_frames, uvk1_crc_errors, uvk1_gaps, uvk1_dropped, uvk1_sampling_errors;
static portMUX_TYPE metrics_lock = portMUX_INITIALIZER_UNLOCKED;
static struct { uint64_t microphone, speaker, errors, skipped; unsigned pending, control_lines; bool streaming; } metrics;
cJSON *aioc_usb_stats(void)
{
	cJSON *json = cJSON_CreateObject(); if (!json) return NULL;
	portENTER_CRITICAL(&metrics_lock);
	uint64_t microphone = metrics.microphone, speaker = metrics.speaker, failures = metrics.errors, missed = metrics.skipped;
	unsigned count = metrics.pending, lines = metrics.control_lines; bool running = metrics.streaming;
	portEXIT_CRITICAL(&metrics_lock);
	cJSON_AddNumberToObject(json, "captureBytes", microphone); cJSON_AddNumberToObject(json, "playbackBytes", speaker);
	cJSON_AddNumberToObject(json, "errors", failures); cJSON_AddNumberToObject(json, "skipped", missed);
	cJSON_AddNumberToObject(json, "pending", count); cJSON_AddNumberToObject(json, "controlLines", lines); cJSON_AddBoolToObject(json, "streaming", running);
	cJSON_AddNumberToObject(json, "serialTxBytes", atomic_load(&serial_tx_bytes)); cJSON_AddNumberToObject(json, "serialRxBytes", atomic_load(&serial_rx_bytes));
	cJSON_AddNumberToObject(json, "cdcAudioFrames", atomic_load(&uvk1_frames)); cJSON_AddNumberToObject(json, "cdcCrcErrors", atomic_load(&uvk1_crc_errors));
	cJSON_AddNumberToObject(json, "cdcSequenceGaps", atomic_load(&uvk1_gaps)); cJSON_AddNumberToObject(json, "cdcFirmwareDropped", atomic_load(&uvk1_dropped));
	cJSON_AddNumberToObject(json, "cdcSamplingErrors", atomic_load(&uvk1_sampling_errors)); return json;
}

enum {CMD_STATUS, CMD_CAPTURE, CMD_DUPLEX, CMD_STOP, CMD_SERIAL,
	CMD_NET_AUDIO_START, CMD_NET_AUDIO_NATIVE_START, CMD_NET_AUDIO_STOP, CMD_NET_SERIAL_START, CMD_NET_SERIAL_STOP,
	CMD_DTR0, CMD_DTR1, CMD_RTS0, CMD_RTS1, CMD_USB_LIST, CMD_SUSPEND, CMD_PING};
enum {MICROPHONE, SPEAKER, FEEDBACK};

static void stop_serial(void);
static bool start_serial_device(const app_device_t *profile);
static void stop_uvk1_audio(void);
static bool start_uvk1_audio(void);
static void maintain_uvk1_audio(void);

static usb_record_t *record_address(uint8_t address)
{
	for (unsigned i = 0; i < 8; i++) if (records[i].online && records[i].address == address) return &records[i];
	return NULL;
}

static bool is_aioc(const usb_record_t *record) { return usb_device_is_aioc(record); }
static bool is_ch34x(const usb_record_t *record) { return usb_device_is_ch34x(record); }
static bool is_uvk1(const usb_record_t *record) { return usb_device_is_uvk1_cdc(record); }
static bool pcm_supported(const aioc_endpoint_t *endpoint) { return usb_pcm_supported(endpoint); }
static void update_keys(void) { usb_devices_update_keys(records); }
static usb_record_t *resolve(const char *key) { return usb_devices_resolve(records, key); }
static cJSON *plan_profile_locked(const app_device_t *profile, bool audio, bool serial, bool current)
{
	return usb_profile_plan(records, profile, audio, serial, current);
}

cJSON *aioc_usb_plan_profile(const app_device_t *profile)
{
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	cJSON *json = plan_profile_locked(profile, true, true, false);
	xSemaphoreGive(registry_lock);
	return json;
}

cJSON *aioc_usb_devices(void)
{
	cJSON *array = cJSON_CreateArray();
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	for (unsigned i = 0; array && i < 8; i++) {
		usb_record_t *record = &records[i]; if (!record->online) continue;
		cJSON *item = cJSON_CreateObject(); if (!item) continue;
		cJSON_AddStringToObject(item, "key", record->key); cJSON_AddStringToObject(item, "uiKey", record->port_key);
		cJSON_AddStringToObject(item, "name", record->name[0] ? record->name : "USB");
		cJSON_AddStringToObject(item, "path", record->path); cJSON_AddStringToObject(item, "serial", record->serial);
		cJSON_AddNumberToObject(item, "vid", record->vid); cJSON_AddNumberToObject(item, "pid", record->pid);
		cJSON_AddBoolToObject(item, "hub", record->hub); cJSON_AddBoolToObject(item, "input", usb_device_is_uvk1(record) || pcm_supported(&record->layout.microphone));
		cJSON_AddBoolToObject(item, "inputPresent", usb_device_is_uvk1(record) || record->layout.microphone.address);
		cJSON_AddBoolToObject(item, "outputPresent", record->layout.speaker.address != 0);
		cJSON_AddBoolToObject(item, "output", pcm_supported(&record->layout.speaker));
		cJSON_AddBoolToObject(item, "serialPresent", record->layout.serial_in.address && record->layout.serial_out.address);
		cJSON_AddBoolToObject(item, "serialSupported", usb_device_is_cdc(record) || is_ch34x(record));
		cJSON_AddBoolToObject(item, "uvk1", is_uvk1(record));
		cJSON_AddBoolToObject(item, "cdcReceiveAudio", usb_device_is_uvk1(record));
		cJSON_AddNumberToObject(item, "audioVersion", record->layout.audio_version);
		cJSON_AddNumberToObject(item, "inputChannels", record->layout.microphone.channels);
		cJSON_AddNumberToObject(item, "outputChannels", record->layout.speaker.channels);
		cJSON_AddItemToArray(array, item);
	}
	xSemaphoreGive(registry_lock);
	return array;
}

bool aioc_usb_control_lines_allowed(const app_device_t *device)
{
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	usb_record_t *record = resolve(device->serial);
	bool allowed = record && !is_uvk1(record) && !device->read_only && !strcmp(device->controls, "manual");
	xSemaphoreGive(registry_lock);
	return allowed;
}

unsigned aioc_usb_input_sample_rate(const app_device_t *device)
{
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	usb_record_t *record = resolve(device->input);
	unsigned rate = record ? (usb_device_is_uvk1(record) ? 8000 : RATE) : 0;
	xSemaphoreGive(registry_lock);
	return rate;
}

static void client_event(const usb_host_client_event_msg_t *event, void *arg)
{
	(void)arg;
	if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
		uint8_t address = event->new_dev.address;
		if (!xQueueSend(enumeration_queue, &address, 0)) ESP_LOGE(TAG, "USB_INSPECTION_QUEUE_FULL addr=%u", address);
	}
	if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
		xSemaphoreTake(registry_lock, portMAX_DELAY);
		for (unsigned i = 0; i < 8; i++) {
		if (records[i].handle != event->dev_gone.dev_hdl) continue;
		records[i].gone = true;
		if (&records[i] == input_record || &records[i] == output_record) { streaming = false; atomic_store(&audio_ready, false); }
		if (&records[i] == serial_record) atomic_store(&serial_accepting, false);
	}
		xSemaphoreGive(registry_lock);
	}
}

static void control_complete(usb_transfer_t *transfer)
{
	(void)transfer;
	control_done = true;
}

static void put16(uint8_t *data, uint16_t value)
{
	data[0] = value; data[1] = value >> 8;
}

static bool request_to(usb_device_handle_t target, uint8_t type, uint8_t code, uint16_t value, uint16_t index,
	uint8_t *data, uint16_t length)
{
	if (!target || !control_done || length > 64) return false;
	if (!control && usb_host_transfer_alloc(72, 0, &control) != ESP_OK) return false;
	uint8_t *buffer = control->data_buffer;
	buffer[0] = type; buffer[1] = code;
	put16(buffer + 2, value); put16(buffer + 4, index); put16(buffer + 6, length);
	if (length && !(type & 0x80)) memcpy(buffer + 8, data, length);
	control->device_handle = target;
	control->bEndpointAddress = 0;
	control->callback = control_complete;
	control->num_bytes = 8 + length;
	control_done = false;
	esp_err_t result = usb_host_transfer_submit_control(client, control);
	if (result != ESP_OK) { control_done = true; ESP_LOGE(TAG, "Control submit: %s", esp_err_to_name(result)); return false; }
	int64_t deadline = esp_timer_get_time() + 3000000;
	while (!control_done && esp_timer_get_time() < deadline) {
		usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
	}
	if (!control_done) { ESP_LOGE(TAG, "Control timed out; reconnect AIOC before retry"); return false; }
	if (control->status != USB_TRANSFER_STATUS_COMPLETED) {
		ESP_LOGE(TAG, "Control request %02x/%02x value=%04x index=%04x status=%d",
			type, code, value, index, control->status);
		return false;
	}
	if (length && (type & 0x80)) {
		if (control->actual_num_bytes != 8 + length) return false;
		memcpy(data, buffer + 8, length);
	}
	return true;
}

static void print_endpoint(const char *name, const aioc_endpoint_t *endpoint)
{
	ESP_LOGI(TAG, "%s itf=%u alt=%u ep=%02x mps=%u interval=%u channels=%u bytes=%u bits=%u clock=%u",
		name, endpoint->interface, endpoint->alternate, endpoint->address, endpoint->max_packet,
		endpoint->interval, endpoint->channels, endpoint->sample_bytes, endpoint->sample_bits, endpoint->clock);
}

void aioc_usb_print_status(void)
{
	ESP_LOGI(TAG, "STATUS connected=%d streaming=%d serial_config=%d pending=%u heap=%lu",
		atomic_load(&connected), streaming, serial_ready, pending, (unsigned long)esp_get_free_heap_size());
	ESP_LOGI(TAG, "STATS mic_bytes=%"PRIu64" mic_packets=%"PRIu64" speaker_bytes=%"PRIu64
		" feedback_packets=%"PRIu64" errors=%"PRIu64" skipped=%"PRIu64" peak=%d mean_square=%"PRIu64" feedback_q16=%"PRIu32,
		mic_bytes, mic_packets, speaker_bytes, feedback_packets, errors, skipped, peak,
		samples ? squares / samples : 0, feedback_q16);
}

static bool claim(usb_record_t *record, uint8_t interface, uint8_t alternate)
{
	if (!record || record->gone || interface >= 16) return false;
	if (record->claimed[interface]) return record->alternates[interface] == alternate;
	esp_err_t result = usb_host_interface_claim(client, record->handle, interface, alternate);
	ESP_LOGI(TAG, "CLAIM itf=%u alt=%u result=%s", interface, alternate, esp_err_to_name(result));
	if (result != ESP_OK) return false;
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	record->claimed[interface] = true; record->alternates[interface] = alternate;
	xSemaphoreGive(registry_lock);
	return true;
}

static void release(usb_record_t *record, uint8_t interface)
{
	if (!record || interface >= 16 || !record->claimed[interface]) return;
	usb_host_interface_release(client, record->handle, interface);
	xSemaphoreTake(registry_lock, portMAX_DELAY); record->claimed[interface] = false; xSemaphoreGive(registry_lock);
}

static void print_usb_string(uint8_t address, const char *field, const usb_str_desc_t *descriptor)
{
	if (!descriptor || descriptor->bLength < 2) return;
	char text[96];
	size_t count = (descriptor->bLength - 2) / 2;
	if (count >= sizeof(text)) count = sizeof(text) - 1;
	for (size_t i = 0; i < count; i++) {
		uint16_t value = descriptor->wData[i];
		text[i] = value >= 32 && value < 127 ? value : '?';
	}
	text[count] = 0;
	ESP_LOGI(TAG, "USB_STRING addr=%u %s=%s", address, field, text);
	char hex[509];
	size_t bytes = (descriptor->bLength - 2) / 2 * 2;
	const uint8_t *raw = (const uint8_t *)descriptor + 2;
	for (size_t i = 0; i < bytes; i++) snprintf(hex + i * 2, 3, "%02x", raw[i]);
	hex[bytes * 2] = 0;
	ESP_LOGI(TAG, "USB_STRING_UTF16 addr=%u %s=%s", address, field, hex);
}

static void inspect_device(uint8_t address)
{
	bool verbose = !streaming && !serial_running;
	usb_record_t *existing = record_address(address);
	bool already_selected = existing && existing->handle;
	usb_device_handle_t candidate = already_selected ? existing->handle : NULL;
	esp_err_t result = already_selected ? ESP_OK : usb_host_device_open(client, address, &candidate);
	if (result != ESP_OK) { ESP_LOGW(TAG, "USB_OPEN_FAILED addr=%u result=%s", address, esp_err_to_name(result)); return; }
	const usb_device_desc_t *descriptor;
	const usb_config_desc_t *configuration;
	if (usb_host_get_device_descriptor(candidate, &descriptor) != ESP_OK ||
		usb_host_get_active_config_descriptor(candidate, &configuration) != ESP_OK) goto reject;
	usb_record_t snapshot = {0};
	if (existing) snapshot = *existing;
	snapshot.address = address; snapshot.vid = descriptor->idVendor; snapshot.pid = descriptor->idProduct;
	snapshot.hub = descriptor->bDeviceClass == 9;
	memset(snapshot.counts, 0, sizeof(snapshot.counts));
	if (verbose) ESP_LOGI(TAG, "DEVICE addr=%u vid=%04x pid=%04x bcd=%04x class=%02x config_bytes=%u",
		address, descriptor->idVendor, descriptor->idProduct, descriptor->bcdDevice, descriptor->bDeviceClass, configuration->wTotalLength);
	usb_device_info_t info;
	if (usb_host_device_info(candidate, &info) == ESP_OK) {
		if (verbose) ESP_LOGI(TAG, "USB_INFO addr=%u speed=%s parent_port=%u", address, info.speed == USB_SPEED_FULL ? "full" : "low", info.parent.port_num);
		usb_device_info_t parent;
		uint8_t parent_address = 0;
		if (info.parent.dev_hdl && usb_host_device_info(info.parent.dev_hdl, &parent) == ESP_OK) parent_address = parent.dev_addr;
		if (verbose) ESP_LOGI(TAG, "USB_PARENT addr=%u parent_addr=%u parent_port=%u", address, parent_address, info.parent.port_num);
		snapshot.parent = parent_address; snapshot.port = info.parent.port_num;
		if (info.str_desc_product && info.str_desc_product->bLength >= 2) usb_string_utf8((const uint8_t *)info.str_desc_product + 2, info.str_desc_product->bLength - 2, snapshot.name, sizeof(snapshot.name));
		if (info.str_desc_serial_num && info.str_desc_serial_num->bLength >= 2) usb_string_utf8((const uint8_t *)info.str_desc_serial_num + 2, info.str_desc_serial_num->bLength - 2, snapshot.serial, sizeof(snapshot.serial));
		if (verbose) print_usb_string(address, "manufacturer", info.str_desc_manufacturer);
		if (verbose) print_usb_string(address, "product", info.str_desc_product);
		if (verbose) print_usb_string(address, "serial", info.str_desc_serial_num);
	}
	const uint8_t *data = (const uint8_t *)configuration;
	for (size_t offset = 0; offset < configuration->wTotalLength; offset += 32) {
		char hex[65];
		size_t count = configuration->wTotalLength - offset;
		if (count > 32) count = 32;
		for (size_t i = 0; i < count; i++) snprintf(hex + i * 2, 3, "%02x", data[offset + i]);
		if (verbose) ESP_LOGI(TAG, "CONFIG_HEX addr=%u offset=%u %s", address, (unsigned)offset, hex);
	}
	uint8_t interface = 0, alternate = 0;
	for (size_t offset = 0; offset + 2 <= configuration->wTotalLength;) {
		uint8_t length = data[offset];
		if (length < 2 || offset + length > configuration->wTotalLength) break;
		if (data[offset + 1] == 4 && length >= 9) {
			interface = data[offset + 2]; alternate = data[offset + 3];
			if (interface < 16 && alternate < 8) snapshot.counts[interface][alternate] = data[offset + 4];
			if (data[offset + 5] == 9) snapshot.hub = true;
			if (verbose) ESP_LOGI(TAG, "USB_INTERFACE addr=%u itf=%u alt=%u eps=%u class=%02x subclass=%02x protocol=%02x",
				address, interface, alternate, data[offset + 4], data[offset + 5], data[offset + 6], data[offset + 7]);
		} else if (data[offset + 1] == 5 && length >= 7) {
			if (verbose) ESP_LOGI(TAG, "USB_ENDPOINT addr=%u itf=%u alt=%u ep=%02x attributes=%02x mps=%u interval=%u",
				address, interface, alternate, data[offset + 2], data[offset + 3],
				(data[offset + 4] | (unsigned)data[offset + 5] << 8) & 0x7ff, data[offset + 6]);
		}
		offset += length;
	}
	if (verbose) ESP_LOGI(TAG, "USB_INSPECTION_PASS addr=%u vid=%04x pid=%04x", address, descriptor->idVendor, descriptor->idProduct);
	if (!aioc_parse_configuration(data, configuration->wTotalLength, &snapshot.layout)) goto reject;
	snapshot.online = true; snapshot.gone = false; snapshot.handle = snapshot.hub ? NULL : candidate;
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	usb_record_t *record = existing;
	if (!record) for (unsigned i = 0; i < 8; i++) if (!records[i].online && !records[i].handle) { record = &records[i]; break; }
	if (record) { *record = snapshot; update_keys(); }
	bool any_supported = false;
	for (unsigned i = 0; i < 8; i++) if (records[i].online && (is_aioc(&records[i]) || is_ch34x(&records[i]) || pcm_supported(&records[i].layout.microphone) || pcm_supported(&records[i].layout.speaker))) any_supported = true;
	atomic_store(&connected, any_supported);
	xSemaphoreGive(registry_lock);
	if (!record) goto reject;
	if (snapshot.hub) { usb_host_device_close(client, candidate); return; }
	if (already_selected) return;
	if (descriptor->idVendor != 0x1209 || descriptor->idProduct != 0x7388 || device) {
		if (verbose) ESP_LOGI(TAG, "USB_INSPECT_ONLY addr=%u; application claims no interfaces and sends no payload", address);
		return;
	}
	device = candidate;
	selected_address = address;
	if (!streaming) layout = snapshot.layout;
	if (verbose) ESP_LOGI(TAG, "LAYOUT UAC=%04x AC=%u CDC_control=%u CDC_data=%u",
		layout.audio_version, layout.audio_control, layout.cdc_control, layout.cdc_data);
	if (verbose) print_endpoint("MIC", &layout.microphone);
	if (verbose) print_endpoint("SPEAKER", &layout.speaker);
	if (verbose) print_endpoint("FEEDBACK", &layout.feedback);
	if (verbose) print_endpoint("SERIAL_IN", &snapshot.layout.serial_in);
	if (verbose) print_endpoint("SERIAL_OUT", &snapshot.layout.serial_out);
	atomic_store(&connected, true);
	if (verbose) ESP_LOGI(TAG, "ENUMERATION_PASS; awaiting capture / duplex / serial-config command");
	return;
reject:
	if (!already_selected) usb_host_device_close(client, candidate);
}

static void inspect_all_devices(void)
{
	if (streaming || serial_running) { ESP_LOGW(TAG, "USB_LIST_BUSY; stop streams before descriptor inspection"); return; }
	uint8_t addresses[8];
	int count = 0;
	esp_err_t result = usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count);
	if (result != ESP_OK) { ESP_LOGW(TAG, "USB_LIST_FAILED result=%s", esp_err_to_name(result)); return; }
	for (int i = 0; i < count; i++) inspect_device(addresses[i]);
	ESP_LOGI(TAG, "USB_LIST_PASS count=%d", count);
}

static bool configure_clock(usb_record_t *record, const aioc_endpoint_t *endpoint)
{
	uint8_t rate[4] = {0x80, 0xbb, 0, 0};
	if (record->layout.audio_version == 0x0100) {
		if (!endpoint->frequency_control) return true;
		return request_to(record->handle, 0x22, 1, 0x0100, endpoint->address, rate, 3);
	}
	uint8_t clock = endpoint->clock;
	uint16_t index = (uint16_t)clock << 8 | record->layout.audio_control;
	if (!request_to(record->handle, 0x21, 1, 0x0100, index, rate, 4) || !request_to(record->handle, 0xa1, 1, 0x0100, index, rate, 4)) return false;
	uint32_t actual = rate[0] | (uint32_t)rate[1] << 8 | (uint32_t)rate[2] << 16 | (uint32_t)rate[3] << 24;
	ESP_LOGI(TAG, "CLOCK id=%u requested=%d actual=%"PRIu32, clock, RATE, actual);
	return actual == RATE;
}

static void fill_silence(usb_transfer_t *transfer)
{
	int bytes = 0;
	for (int i = 0; i < transfer->num_isoc_packets; i++) {
		fractional_samples += feedback_q16;
		unsigned count = fractional_samples >> 16;
		fractional_samples &= 0xffff;
		if (count > layout.speaker.max_packet / (2 * layout.speaker.channels)) count = layout.speaker.max_packet / (2 * layout.speaker.channels);
		transfer->isoc_packet_desc[i].num_bytes = count * 2 * layout.speaker.channels;
		bytes += count * 2 * layout.speaker.channels;
	}
	transfer->num_bytes = bytes;
	unsigned frames = bytes / (2 * layout.speaker.channels);
	cloudsat_playback_pcm(transfer->data_buffer, frames * 2);
	if (layout.speaker.channels == 2) for (int i = (int)frames - 1; i >= 0; i--) {
		uint8_t low = transfer->data_buffer[i * 2], high = transfer->data_buffer[i * 2 + 1];
		transfer->data_buffer[i * 4] = transfer->data_buffer[i * 4 + 2] = low;
		transfer->data_buffer[i * 4 + 1] = transfer->data_buffer[i * 4 + 3] = high;
	}
}

static bool submit(usb_transfer_t *transfer)
{
	esp_err_t result = usb_host_transfer_submit(transfer);
	if (result == ESP_OK) { pending++; return true; }
	ESP_LOGE(TAG, "Submit ep=%02x: %s", transfer->bEndpointAddress, esp_err_to_name(result));
	errors++;
	return false;
}

static void stream_complete(usb_transfer_t *transfer)
{
	pending--;
	unsigned kind = (uintptr_t)transfer->context;
	if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
		size_t offset = 0;
		for (int i = 0; i < transfer->num_isoc_packets; i++) {
			usb_isoc_packet_desc_t *packet = &transfer->isoc_packet_desc[i];
			const uint8_t *data = transfer->data_buffer + offset;
			if (packet->status == USB_TRANSFER_STATUS_COMPLETED) {
				if (kind == MICROPHONE) {
					mic_bytes += packet->actual_num_bytes; mic_packets++;
					uint8_t mono[312]; unsigned length = 0;
					for (int j = 0; j + 2 * layout.microphone.channels <= packet->actual_num_bytes; j += 2 * layout.microphone.channels) {
						int left = (int16_t)(data[j] | (uint16_t)data[j + 1] << 8), sample = left;
						if (layout.microphone.channels == 2) {
							int right = (int16_t)(data[j + 2] | (uint16_t)data[j + 3] << 8);
							sample = !strcmp(running_audio.channel, "left") ? left : !strcmp(running_audio.channel, "right") ? right : (left + right) / 2;
						}
						mono[length++] = sample; mono[length++] = (uint16_t)sample >> 8;
						int absolute = abs(sample);
						if (absolute > peak) peak = absolute;
						squares += (int64_t)sample * sample; samples++;
					}
					cloudsat_capture_pcm(mono, length);
				} else if (kind == SPEAKER) speaker_bytes += packet->actual_num_bytes;
				else if (packet->actual_num_bytes == 3 || packet->actual_num_bytes == 4) {
					uint32_t value = data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16;
					if (packet->actual_num_bytes == 3) value <<= 2;
					else value |= (uint32_t)data[3] << 24;
					if (value >= (47U << 16) && value <= (49U << 16)) feedback_q16 = value;
					feedback_packets++;
				}
			} else if (packet->status == USB_TRANSFER_STATUS_SKIPPED) skipped++;
			else errors++;
			offset += packet->num_bytes;
		}
	} else if (streaming) {
		errors++;
		ESP_LOGW(TAG, "Transfer ep=%02x status=%d", transfer->bEndpointAddress, transfer->status);
	}
	if (streaming && transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
		if (kind == SPEAKER) fill_silence(transfer);
		submit(transfer);
	}
}

static bool allocate_stream(const aioc_endpoint_t *endpoint, unsigned kind, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		if (transfer_count >= MAX_TRANSFERS) return false;
		usb_transfer_t *transfer;
		if (usb_host_transfer_alloc(endpoint->max_packet * ISO_PACKETS, ISO_PACKETS, &transfer) != ESP_OK) return false;
		transfers[transfer_count++] = transfer;
		transfer->device_handle = kind == MICROPHONE ? input_record->handle : output_record->handle;
		transfer->bEndpointAddress = endpoint->address;
		transfer->callback = stream_complete;
		transfer->context = (void *)(uintptr_t)kind;
		transfer->num_bytes = endpoint->max_packet * ISO_PACKETS;
		for (int packet = 0; packet < ISO_PACKETS; packet++) transfer->isoc_packet_desc[packet].num_bytes = endpoint->max_packet;
		if (kind == SPEAKER) fill_silence(transfer);
		if (!submit(transfer)) return false;
	}
	return true;
}

static void stop_stream(void)
{
	if (uvk1_audio_running) { stop_uvk1_audio(); return; }
	streaming = false;
	atomic_store(&audio_ready, false);
	uint8_t endpoints[] = {layout.microphone.address, layout.speaker.address, layout.feedback.address};
	uint8_t owners[] = {layout.microphone.interface, layout.speaker.interface, layout.feedback.interface};
	usb_record_t *devices[] = {input_record, output_record, output_record};
	for (unsigned i = 0; i < sizeof(endpoints); i++) {
		if (!devices[i] || !endpoints[i] || owners[i] >= 16 || !devices[i]->claimed[owners[i]]) continue;
		usb_host_endpoint_halt(devices[i]->handle, endpoints[i]);
		usb_host_endpoint_flush(devices[i]->handle, endpoints[i]);
	}
	int64_t deadline = esp_timer_get_time() + 2000000;
	while (pending && esp_timer_get_time() < deadline) usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
	if (pending) { ESP_LOGE(TAG, "Transfers still pending; restart board before retry"); return; }
	for (unsigned i = 0; i < transfer_count; i++) usb_host_transfer_free(transfers[i]);
	transfer_count = 0;
	uint8_t interfaces[] = {layout.microphone.interface, layout.speaker.interface};
	usb_record_t *sources[] = {input_record, output_record};
	for (unsigned i = 0; i < sizeof(interfaces); i++) {
		usb_record_t *source = sources[i];
		if (!source) continue;
		if (interfaces[i] < 16 && source->claimed[interfaces[i]]) {
			release(source, interfaces[i]);
			if (!source->gone) request_to(source->handle, 0x01, 11, 0, interfaces[i], NULL, 0);
		}
		release(source, source->layout.audio_control);
	}
	input_record = output_record = NULL;
	ESP_LOGI(TAG, "STREAM_STOPPED");
}

static void start_stream(bool duplex)
{
	if (streaming || transfer_count || !app_config_device(&running_audio)) return;
	app_device_t selected = running_audio;
	if (!duplex) strcpy(selected.output, "none");
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	cJSON *plan = plan_profile_locked(&selected, true, false, true);
	bool allowed = plan && cJSON_IsTrue(cJSON_GetObjectItem(plan, "allowed"));
	if (allowed) { input_record = resolve(selected.input); output_record = resolve(selected.output); }
	if (!allowed) ESP_LOGW(TAG, "AUDIO_START_REJECTED reason=%s", app_json_string(plan, "error", "NO_MEMORY"));
	cJSON_Delete(plan); xSemaphoreGive(registry_lock);
	if (!allowed || (!input_record && !output_record)) return;
	if (input_record && usb_device_is_uvk1(input_record)) {
		if (output_record || !start_uvk1_audio()) { input_record = output_record = NULL; return; }
		streaming = true; atomic_store(&audio_ready, true);
		ESP_LOGI(TAG, "STREAM_STARTED mode=uvk1-cdc source_rate=8000 rate=%d receive_only=1", native_audio_requested ? 8000 : RATE);
		return;
	}
	memset(&layout, 0, sizeof(layout));
	if (input_record) layout.microphone = input_record->layout.microphone;
	if (output_record) { layout.speaker = output_record->layout.speaker; layout.feedback = output_record->layout.feedback; }
	if (input_record && (!claim(input_record, input_record->layout.audio_control, 0) || !configure_clock(input_record, &layout.microphone))) goto failed;
	if (output_record && (!claim(output_record, output_record->layout.audio_control, 0) || !configure_clock(output_record, &layout.speaker))) goto failed;
	mic_bytes = mic_packets = speaker_bytes = feedback_packets = errors = skipped = squares = samples = 0;
	peak = 0; feedback_q16 = 48 << 16; fractional_samples = 0;
	cloudsat_reset_capture();
	if (input_record && !claim(input_record, layout.microphone.interface, layout.microphone.alternate)) goto failed;
	if (output_record && !claim(output_record, layout.speaker.interface, layout.speaker.alternate)) goto failed;
	/* Claim allocates host pipes; SET_INTERFACE separately enables the device's alternate setting. */
	if (input_record && !request_to(input_record->handle, 0x01, 11, layout.microphone.alternate, layout.microphone.interface, NULL, 0)) goto failed;
	if (output_record && !request_to(output_record->handle, 0x01, 11, layout.speaker.alternate, layout.speaker.interface, NULL, 0)) goto failed;
	streaming = true;
	if (input_record && !allocate_stream(&layout.microphone, MICROPHONE, STREAM_TRANSFERS)) goto failed;
	if (output_record && ((layout.feedback.address && !allocate_stream(&layout.feedback, FEEDBACK, 2)) || !allocate_stream(&layout.speaker, SPEAKER, STREAM_TRANSFERS))) goto failed;
	atomic_store(&audio_ready, true);
	ESP_LOGI(TAG, "STREAM_STARTED mode=%s rate=%d; playback uses network PCM or fills silence", duplex ? "duplex" : "capture", RATE);
	return;
failed:
	stop_stream();
}

static bool ch_receive(const uint8_t *data, size_t length, void *arg)
{
	(void)arg;
	if (atomic_load(&serial_accepting)) { atomic_fetch_add(&serial_rx_bytes, length); for (size_t offset = 0; offset < length; offset += 64) { size_t count = length - offset; if (count > 64) count = 64; cloudsat_capture_serial(data + offset, count); } }
	return true;
}

static void ch_event(const cdc_acm_host_dev_event_data_t *event, void *arg)
{
	(void)arg;
	if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED || event->type == CDC_ACM_HOST_ERROR) atomic_store(&serial_accepting, false);
}

static void configure_serial_for(const app_device_t *profile)
{
	if (serial_ready) return;
	running_serial = *profile;
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	cJSON *plan = plan_profile_locked(&running_serial, false, true, true);
	bool allowed = plan && cJSON_IsTrue(cJSON_GetObjectItem(plan, "allowed"));
	serial_record = allowed ? resolve(running_serial.serial) : NULL;
	unsigned duplicates = 0;
	if (serial_record) for (unsigned i = 0; i < 8; i++) if (records[i].online && records[i].vid == serial_record->vid && records[i].pid == serial_record->pid) duplicates++;
	cJSON_Delete(plan); xSemaphoreGive(registry_lock);
	if (!serial_record) return;
	serial_layout = serial_record->layout;
	uint8_t parity = !strcmp(running_serial.parity, "odd") ? 1 : !strcmp(running_serial.parity, "even") ? 2 : 0;
	uint8_t coding[] = {running_serial.baud, running_serial.baud >> 8, running_serial.baud >> 16, running_serial.baud >> 24,
		running_serial.stop_bits == 2 ? 2 : 0, parity, running_serial.data_bits};
	if (is_ch34x(serial_record)) {
		/* The official VCP wrapper selects by VID/PID; reject ambiguity rather than opening another binding. */
		if (duplicates != 1) { ESP_LOGW(TAG, "SERIAL_BINDING_AMBIGUOUS"); serial_record = NULL; return; }
		cdc_acm_host_device_config_t config = {.connection_timeout_ms = 1000, .out_buffer_size = 256, .in_buffer_size = 256,
			.data_cb = ch_receive, .event_cb = ch_event};
		cdc_acm_dev_hdl_t opened = NULL;
		if (ch34x_vcp_open(serial_record->pid, serial_layout.cdc_data, &config, &opened) != ESP_OK) goto failed;
		atomic_store(&ch_port, opened);
		cdc_acm_line_coding_t line; memcpy(&line, coding, sizeof(coding));
		if (cdc_acm_host_set_control_line_state(ch_port, false, false) != ESP_OK || cdc_acm_host_line_coding_set(ch_port, &line) != ESP_OK) goto failed;
		xSemaphoreTake(registry_lock, portMAX_DELAY); serial_record->claimed[serial_layout.cdc_data] = 1; xSemaphoreGive(registry_lock);
	} else {
		if (!claim(serial_record, serial_layout.cdc_control, 0) || !claim(serial_record, serial_layout.cdc_data, 0)) goto failed;
		/* Releasing/reclaiming a Host pipe resets its DATA toggle; the radio's
		 * endpoint survives the network disconnect. Reset both device toggles
		 * too, otherwise an acknowledged DATA0 may be discarded as a duplicate. */
		if (is_uvk1(serial_record) &&
			(!request_to(serial_record->handle, 0x02, 1, 0, serial_layout.serial_in.address, NULL, 0) ||
			 !request_to(serial_record->handle, 0x02, 1, 0, serial_layout.serial_out.address, NULL, 0))) goto failed;
		if (!request_to(serial_record->handle, 0x21, 0x22, is_uvk1(serial_record) ? 1 : 0, serial_layout.cdc_control, NULL, 0) ||
			!request_to(serial_record->handle, 0x21, 0x20, 0, serial_layout.cdc_control, coding, 7)) goto failed;
		uint8_t actual[7];
		/* UV-K1's CherryUSB CDC reports a fixed 2 Mbaud line coding and ignores
		 * SET_LINE_CODING: it is a native USB pipe, not a UART adapter. */
		if (!request_to(serial_record->handle, 0xa1, 0x21, 0, serial_layout.cdc_control, actual, 7) || (!is_uvk1(serial_record) && memcmp(coding, actual, 7))) goto failed;
	}
	serial_ready = true; control_lines = is_uvk1(serial_record) ? 1 : 0;
	if (is_uvk1(serial_record)) uvk1_cdc_init(&uvk1, NULL, NULL, NULL);
	ESP_LOGI(TAG, "SERIAL_CONFIG_PASS baud=%lu data=%u stop=%u parity=%s DTR=%u RTS=0; no payload sent",
		(unsigned long)running_serial.baud, running_serial.data_bits, running_serial.stop_bits, running_serial.parity, control_lines);
	return;
failed:
	stop_serial();
}

static void configure_serial(void)
{
	app_device_t profile;
	if (app_config_device(&profile)) configure_serial_for(&profile);
}

static void uvk1_serial(const uint8_t *data, size_t length)
{
	if (!uvk1_serial_requested) return;
	while (length) {
		size_t count = sizeof(uvk1_serial_buffer) - uvk1_serial_length; if (count > length) count = length;
		memcpy(uvk1_serial_buffer + uvk1_serial_length, data, count);
		uvk1_serial_length += count; data += count; length -= count;
		if (uvk1_serial_length == sizeof(uvk1_serial_buffer)) {
			cloudsat_capture_serial(uvk1_serial_buffer, uvk1_serial_length); uvk1_serial_length = 0;
		}
	}
}

static void uvk1_pcm(const uint8_t *data, size_t length)
{
	mic_bytes += length; mic_packets++; uvk1_audio_at = esp_timer_get_time();
	cloudsat_capture_pcm(data, length);
}

static void uvk1_discontinuity(void)
{
	cloudsat_reset_capture();
	/* The existing PCM wire format has no source-gap marker. End the session
	 * instead of presenting missing ADC samples as a continuous recording. */
	if (uvk1_audio_running && streaming) atomic_store(&audio_ready, false);
}

static void serial_rx_complete(usb_transfer_t *transfer)
{
	serial_rx_pending = false;
	if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
		if (transfer->actual_num_bytes) {
			atomic_fetch_add(&serial_rx_bytes, transfer->actual_num_bytes);
			if (serial_record && usb_serial_uses_uvk1(&running_serial, serial_record)) {
				uvk1_cdc_feed(&uvk1, transfer->data_buffer, transfer->actual_num_bytes);
				if (uvk1_serial_length) { cloudsat_capture_serial(uvk1_serial_buffer, uvk1_serial_length); uvk1_serial_length = 0; }
			}
			else cloudsat_capture_serial(transfer->data_buffer, transfer->actual_num_bytes);
		}
		if (serial_running && serial_record && !serial_record->gone && usb_host_transfer_submit(transfer) == ESP_OK) serial_rx_pending = true;
	} else if (serial_running && serial_record && !serial_record->gone) {
		ESP_LOGE(TAG, "SERIAL_RX_ERROR status=%d", transfer->status);
		atomic_store(&serial_accepting, false);
	}
}

static bool start_serial_device(const app_device_t *profile)
{
	if (serial_ready && resolve(profile->serial) != serial_record) return false;
	configure_serial_for(profile);
	if (!serial_ready || !serial_record || serial_record->gone) return false;
	if (serial_running) return true;
	if (is_uvk1(serial_record)) { uvk1.pcm = uvk1_pcm; uvk1.serial = uvk1_serial; uvk1.gap = uvk1_discontinuity; }
	if (ch_port) { serial_running = true; atomic_store(&serial_accepting, true); return true; }
	if (!serial_rx && usb_host_transfer_alloc(serial_layout.serial_in.max_packet, 0, &serial_rx) != ESP_OK) return false;
	serial_rx->device_handle = serial_record->handle; serial_rx->bEndpointAddress = serial_layout.serial_in.address;
	serial_rx->num_bytes = serial_layout.serial_in.max_packet; serial_rx->callback = serial_rx_complete;
	if (!serial_rx_pending && usb_host_transfer_submit(serial_rx) != ESP_OK) return false;
	serial_running = serial_rx_pending = true;
	atomic_store(&serial_accepting, true);
	ESP_LOGI(TAG, "SERIAL_NETWORK_READY");
	return true;
}

static bool start_serial(void)
{
	app_device_t profile;
	if (!app_config_device(&profile) || !start_serial_device(&profile)) return false;
	uvk1_serial_requested = serial_record && usb_serial_uses_uvk1(&profile, serial_record);
	return true;
}

static void serial_tx_complete(usb_transfer_t *transfer)
{
	if (transfer->status == USB_TRANSFER_STATUS_COMPLETED) {
		atomic_fetch_add(&serial_tx_bytes, transfer->actual_num_bytes); raw_write.offset += transfer->actual_num_bytes;
		if (raw_write.offset == raw_write.length) {
			ESP_LOGI(TAG, "SERIAL_TX_COMPLETE bytes=%u", (unsigned)raw_write.length);
			free(raw_write.data); memset(&raw_write, 0, sizeof(raw_write));
		}
	} else if (serial_running) atomic_store(&serial_accepting, false);
	serial_tx = NULL; usb_host_transfer_free(transfer);
}

static void process_serial_write(void)
{
	if (ch_port || serial_tx || !serial_running || !atomic_load(&serial_accepting)) return;
	if (!raw_write.data && !xQueueReceive(serial_writes, &raw_write, 0)) return;
	size_t count = raw_write.length - raw_write.offset; if (count > 256) count = 256;
	if (usb_host_transfer_alloc(count, 0, &serial_tx) == ESP_OK) {
		memcpy(serial_tx->data_buffer, raw_write.data + raw_write.offset, count);
		serial_tx->device_handle = serial_record->handle; serial_tx->bEndpointAddress = serial_layout.serial_out.address;
		serial_tx->num_bytes = count; serial_tx->callback = serial_tx_complete;
		if (usb_host_transfer_submit(serial_tx) == ESP_OK) return;
		usb_host_transfer_free(serial_tx); serial_tx = NULL;
	}
	atomic_store(&serial_accepting, false);
}

static void ch_transmit_task(void *arg)
{
	(void)arg;
	while (true) {
		if (xSemaphoreTake(ch_lock, pdMS_TO_TICKS(10))) {
			if (!ch_port || !atomic_load(&serial_accepting)) { free(ch_write.data); memset(&ch_write, 0, sizeof(ch_write)); }
			else {
				if (!ch_write.data) xQueueReceive(serial_writes, &ch_write, 0);
				if (ch_write.data) {
					size_t count = ch_write.length - ch_write.offset; if (count > 32) count = 32;
					if (cdc_acm_host_data_tx_blocking(ch_port, ch_write.data + ch_write.offset, count, 2000) != ESP_OK) atomic_store(&serial_accepting, false);
					else { atomic_fetch_add(&serial_tx_bytes, count); ch_write.offset += count; }
					if (ch_write.offset == ch_write.length) { free(ch_write.data); memset(&ch_write, 0, sizeof(ch_write)); }
				}
			}
			xSemaphoreGive(ch_lock);
		}
		vTaskDelay(pdMS_TO_TICKS(2));
	}
}

static void stop_serial(void)
{
	uvk1_serial_requested = false;
	if (uvk1_audio_running && serial_record && !serial_record->gone) return;
	atomic_store(&serial_accepting, false); serial_running = false;
	if (ch_port) {
		while (!xSemaphoreTake(ch_lock, 0)) usb_host_client_handle_events(client, pdMS_TO_TICKS(5));
		if (serial_record && !serial_record->gone) cdc_acm_host_set_control_line_state(ch_port, false, false);
		cdc_acm_host_close(ch_port); ch_port = NULL; free(ch_write.data); memset(&ch_write, 0, sizeof(ch_write));
		xSemaphoreGive(ch_lock);
		if (serial_record) { xSemaphoreTake(registry_lock, portMAX_DELAY); serial_record->claimed[serial_layout.cdc_data] = 0; xSemaphoreGive(registry_lock); }
	} else if (serial_record) {
		uint8_t endpoints[] = {serial_layout.serial_in.address, serial_layout.serial_out.address};
		if (serial_layout.cdc_data < 16 && serial_record->claimed[serial_layout.cdc_data]) for (unsigned i = 0; i < sizeof(endpoints); i++) {
			usb_host_endpoint_halt(serial_record->handle, endpoints[i]); usb_host_endpoint_flush(serial_record->handle, endpoints[i]);
		}
		int64_t deadline = esp_timer_get_time() + 2000000;
		while ((serial_rx_pending || serial_tx) && esp_timer_get_time() < deadline) usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
		if (serial_rx_pending || serial_tx) { ESP_LOGE(TAG, "SERIAL_STOP_TIMEOUT"); return; }
		if (serial_rx) usb_host_transfer_free(serial_rx);
		serial_rx = NULL;
		if (serial_ready && !serial_record->gone) request_to(serial_record->handle, 0x21, 0x22, 0, serial_layout.cdc_control, NULL, 0);
		release(serial_record, serial_layout.cdc_control); release(serial_record, serial_layout.cdc_data);
	}
	serial_write_t write; while (xQueueReceive(serial_writes, &write, 0)) free(write.data);
	free(raw_write.data); memset(&raw_write, 0, sizeof(raw_write));
	serial_ready = false; control_lines = 0; serial_record = NULL;
	uvk1_serial_length = 0;
	ESP_LOGI(TAG, "SERIAL_NETWORK_STOPPED DTR=0 RTS=0");
}

static bool uvk1_send(uint16_t id, const uint8_t *payload, size_t length)
{
	uint8_t *data = malloc(length + 12); if (!data) return false;
	size_t size = uvk1_cdc_command(data, id, payload, length);
	serial_write_t write = {.data = data, .length = size};
	if (!size || !xQueueSend(serial_writes, &write, 0)) { free(data); return false; }
	return true;
}

static void uvk1_poll(int milliseconds)
{
	int64_t deadline = esp_timer_get_time() + milliseconds * 1000;
	do { process_serial_write(); usb_host_client_handle_events(client, pdMS_TO_TICKS(2)); }
	while (esp_timer_get_time() < deadline && serial_record && !serial_record->gone);
}

static bool start_uvk1_audio(void)
{
	app_device_t profile = running_audio;
	snprintf(profile.serial, sizeof(profile.serial), "%s", profile.input);
	if (!start_serial_device(&profile)) return false;
	uvk1_audio_running = true; uvk1_cdc_audio(&uvk1, true);
	uvk1.native_pcm = native_audio_requested;
	mic_bytes = mic_packets = speaker_bytes = feedback_packets = errors = skipped = 0;
	cloudsat_reset_capture();
	/* Open the resident CAT V3 USB session before requesting audio. */
	uint8_t *hello = malloc(5);
	if (hello) {
		memcpy(hello, "RHI3;", 5); serial_write_t write = {.data = hello, .length = 5};
		if (!xQueueSend(serial_writes, &write, 0)) free(hello);
	}
	uvk1_poll(150);
	if (!uvk1_send(0x061b, NULL, 0)) goto failed;
	for (unsigned i = 0; i < 80 && !uvk1.info; i++) uvk1_poll(10);
	if (!uvk1.info) { ESP_LOGW(TAG, "UVK1_AUDIO_INFO_UNSUPPORTED; leave overlay app or upgrade radio firmware"); goto failed; }
	uint8_t on = 1;
	if (!uvk1_send(0x061d, &on, 1)) goto failed;
	for (unsigned i = 0; i < 80 && !uvk1.subscribed; i++) uvk1_poll(10);
	if (!uvk1.subscribed) goto failed;
	uvk1_heartbeat_at = uvk1_audio_at = esp_timer_get_time();
	return true;
failed:
	stop_uvk1_audio(); return false;
}

static void stop_uvk1_audio(void)
{
	if (serial_record && !serial_record->gone) { uint8_t off = 0; uvk1_send(0x061d, &off, 1); uvk1_poll(50); }
	uvk1_audio_running = false; streaming = false; atomic_store(&audio_ready, false);
	uvk1_cdc_audio(&uvk1, false); input_record = output_record = NULL;
	if (!uvk1_serial_requested) stop_serial();
	ESP_LOGI(TAG, "UVK1_AUDIO_STOPPED");
}

static void maintain_uvk1_audio(void)
{
	if (!uvk1_audio_running) return;
	int64_t now = esp_timer_get_time();
	if (now - uvk1_heartbeat_at >= 250000) {
		uint8_t on = 1;
		if (!uvk1_send(uvk1.subscribed ? 0x0620 : 0x061d, uvk1.subscribed ? NULL : &on, uvk1.subscribed ? 0 : 1)) atomic_store(&audio_ready, false);
		uvk1_heartbeat_at = now;
	}
	if (now - uvk1_audio_at > 2000000) atomic_store(&audio_ready, false);
	atomic_store(&uvk1_frames, uvk1.frames); atomic_store(&uvk1_crc_errors, uvk1.crc_errors);
	atomic_store(&uvk1_gaps, uvk1.gaps); atomic_store(&uvk1_dropped, uvk1.dropped); atomic_store(&uvk1_sampling_errors, uvk1.sampling_errors);
}

static void refresh_registry(void)
{
	uint8_t addresses[8]; int count = 0;
	if (usb_host_device_addr_list_fill(8, addresses, &count) != ESP_OK) return;
	xSemaphoreTake(registry_lock, portMAX_DELAY);
	for (unsigned i = 0; i < 8; i++) if (records[i].online) {
		bool present = false;
		for (int j = 0; j < count; j++) if (records[i].address == addresses[j]) present = true;
		if (!present) records[i].gone = true;
	}
	xSemaphoreGive(registry_lock);
	for (int i = 0; i < count; i++) if (!record_address(addresses[i])) inspect_device(addresses[i]);
}

static void usb_client_task(void *arg)
{
	(void)arg;
	const usb_host_client_config_t config = {
		.max_num_event_msg = 8,
		.async = {.client_event_callback = client_event}
	};
	ESP_ERROR_CHECK(usb_host_client_register(&config, &client));
	int64_t last_status = esp_timer_get_time(), last_scan = 0;
	while (true) {
		usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
		if (atomic_exchange(&stop_audio_requested, false)) stop_stream();
		if (atomic_exchange(&stop_serial_requested, false)) stop_serial();
		for (unsigned i = 0; i < 8; i++) if (records[i].online && records[i].gone) {
			usb_record_t *record = &records[i];
			if (record == input_record || record == output_record) stop_stream();
			if (record == serial_record) stop_serial();
			if (pending || serial_rx_pending || serial_tx || !control_done) continue;
			for (unsigned j = 0; j < 16; j++) release(record, j);
			if (record->handle) usb_host_device_close(client, record->handle);
			if (record->handle == device) { device = NULL; selected_address = 0; disconnected = false; }
			xSemaphoreTake(registry_lock, portMAX_DELAY); memset(record, 0, sizeof(*record)); update_keys(); xSemaphoreGive(registry_lock);
		}
		bool present = false;
		for (unsigned i = 0; i < 8; i++) if (records[i].online && !records[i].gone && !records[i].hub) present = true;
		atomic_store(&connected, present);
		if (esp_timer_get_time() - last_scan > 1000000) { refresh_registry(); last_scan = esp_timer_get_time(); }
		uint8_t address;
		if (xQueueReceive(enumeration_queue, &address, 0)) inspect_device(address);
		unsigned command;
		if (xQueueReceive(commands, &command, 0)) {
			switch (command) {
				case CMD_USB_LIST: inspect_all_devices(); break;
				case CMD_PING: xEventGroupSetBits(network_result, 1); break;
				case CMD_CAPTURE: start_stream(false); break;
				case CMD_DUPLEX: start_stream(true); break;
				case CMD_STOP: stop_stream(); break;
				case CMD_SERIAL: configure_serial(); break;
				case CMD_SUSPEND: stop_stream(); stop_serial(); xEventGroupSetBits(network_result, (!pending && !serial_rx_pending && !serial_tx && control_done) ? 1 : 2); break;
				case CMD_NET_AUDIO_START: case CMD_NET_AUDIO_NATIVE_START: {
					bool available = !streaming && !transfer_count;
					native_audio_requested = command == CMD_NET_AUDIO_NATIVE_START;
					if (available) start_stream(true);
					xEventGroupSetBits(network_result, available && streaming ? 1 : 2); break;
				}
				case CMD_NET_AUDIO_STOP: stop_stream(); break;
				case CMD_NET_SERIAL_START:
					xEventGroupSetBits(network_result, start_serial() ? 1 : 2); break;
				case CMD_NET_SERIAL_STOP: stop_serial(); break;
				case CMD_DTR0: case CMD_DTR1: case CMD_RTS0: case CMD_RTS1:
					if (serial_ready && serial_record && !serial_record->gone && !strcmp(running_serial.controls, "manual") && !running_serial.read_only) {
						if (command == CMD_DTR0) control_lines &= ~1;
						if (command == CMD_DTR1) control_lines |= 1;
						if (command == CMD_RTS0) control_lines &= ~2;
						if (command == CMD_RTS1) control_lines |= 2;
						if (ch_port ? cdc_acm_host_set_control_line_state(ch_port, control_lines & 1, control_lines & 2) != ESP_OK : !request_to(serial_record->handle, 0x21, 0x22, control_lines, serial_layout.cdc_control, NULL, 0)) atomic_store(&serial_accepting, false);
					} break;
				default: aioc_usb_print_status(); break;
			}
		}
		process_serial_write();
		maintain_uvk1_audio();
		portENTER_CRITICAL(&metrics_lock);
		metrics.microphone = mic_bytes; metrics.speaker = speaker_bytes; metrics.errors = errors; metrics.skipped = skipped;
		metrics.pending = pending; metrics.control_lines = control_lines; metrics.streaming = streaming;
		portEXIT_CRITICAL(&metrics_lock);
		if (esp_timer_get_time() - last_status > 5000000) {
			aioc_usb_print_status(); last_status = esp_timer_get_time();
		}
	}
}

static void usb_daemon_task(void *arg)
{
	(void)arg;
	while (true) {
		uint32_t flags;
		usb_host_lib_handle_events(portMAX_DELAY, &flags);
	}
}

void aioc_usb_start(void)
{
	commands = xQueueCreate(8, sizeof(unsigned));
	enumeration_queue = xQueueCreate(16, sizeof(uint8_t));
	serial_writes = xQueueCreate(8, sizeof(serial_write_t));
	network_result = xEventGroupCreate();
	registry_lock = xSemaphoreCreateMutex(); command_lock = xSemaphoreCreateMutex(); ch_lock = xSemaphoreCreateMutex();
	assert(commands && enumeration_queue && serial_writes && network_result && registry_lock && command_lock && ch_lock);
	const usb_host_config_t config = {.intr_flags = ESP_INTR_FLAG_LEVEL1, .fifo_settings_custom = {.rx_fifo_lines = USB_RX_FIFO_WORDS, .nptx_fifo_lines = USB_NPTX_FIFO_WORDS, .ptx_fifo_lines = USB_PTX_FIFO_WORDS}};
	ESP_ERROR_CHECK(usb_host_install(&config));
	const cdc_acm_host_driver_config_t cdc = {.driver_task_stack_size = 4096, .driver_task_priority = 20, .xCoreID = tskNO_AFFINITY};
	ESP_ERROR_CHECK(cdc_acm_host_install(&cdc));
	assert(xTaskCreate(ch_transmit_task, "ch34x_tx", 3072, NULL, 6, NULL) == pdPASS);
	assert(xTaskCreate(usb_daemon_task, "usb_events", 4096, NULL, 20, NULL) == pdPASS);
	assert(xTaskCreate(usb_client_task, "aioc_client", 6144, NULL, 19, NULL) == pdPASS);
	ESP_LOGI(TAG, "USB_HOST_READY GPIO19=D- GPIO20=D+; board must supply VBUS=5V");
}

bool aioc_usb_command(const char *line)
{
	unsigned command;
	if (!strcmp(line, "status")) command = CMD_STATUS;
	else if (!strcmp(line, "capture")) command = CMD_CAPTURE;
	else if (!strcmp(line, "duplex")) command = CMD_DUPLEX;
	else if (!strcmp(line, "stop")) command = CMD_STOP;
	else if (!strcmp(line, "serial-config")) command = CMD_SERIAL;
	else if (!strcmp(line, "usb-list")) command = CMD_USB_LIST;
	else if (!strcmp(line, "help")) {
		ESP_LOGI(TAG, "status | usb-list (descriptors only) | capture | duplex (digital silence) | stop | serial-config (no data/PTT)");
		return true;
	} else return false;
	return xQueueSend(commands, &command, 0) == pdPASS;
}

bool aioc_usb_connected(void)
{
	return atomic_load(&connected);
}

static bool network_start(unsigned command)
{
	if (command != CMD_SUSPEND && command != CMD_PING && !aioc_usb_connected()) return false;
	if (!xSemaphoreTake(command_lock, pdMS_TO_TICKS(10000))) return false;
	xEventGroupClearBits(network_result, 3);
	bool success = xQueueSend(commands, &command, pdMS_TO_TICKS(100)) == pdPASS;
	if (success) success = (xEventGroupWaitBits(network_result, 3, true, false, pdMS_TO_TICKS(8000)) & 1) != 0;
	xSemaphoreGive(command_lock);
	return success;
}

bool aioc_usb_self_test(void) { return network_start(CMD_PING); }
bool aioc_usb_suspend(void) { return network_start(CMD_SUSPEND); }
bool aioc_usb_route_ready(unsigned route) { return atomic_load(route ? &serial_accepting : &audio_ready); }

bool aioc_usb_network_audio_start(bool native_source) { return network_start(native_source ? CMD_NET_AUDIO_NATIVE_START : CMD_NET_AUDIO_START); }
bool aioc_usb_network_serial_start(void) { return network_start(CMD_NET_SERIAL_START); }
void aioc_usb_network_audio_stop(void) { atomic_store(&stop_audio_requested, true); }
void aioc_usb_network_serial_stop(void) { atomic_store(&stop_serial_requested, true); }

static bool serial_write(uint8_t *data, size_t length, bool controls_allowed)
{
	if (!atomic_load(&serial_accepting) || running_serial.read_only || !length || length > 65536) return false;
	const char *controls[] = {"dtr0", "dtr1", "rts0", "rts1"};
	if (controls_allowed && length == 4) {
		for (unsigned i = 0; i < 4; i++) {
			if (!memcmp(data, controls[i], 4)) {
				/* UV-K1 needs DTR for both consumers; no manual line toggles. */
				if (serial_record && is_uvk1(serial_record)) return false;
				if (strcmp(running_serial.controls, "manual")) return false;
				unsigned command = CMD_DTR0 + i;
				bool queued = xQueueSend(commands, &command, 0) == pdPASS;
				if (queued) free(data);
				return queued;
			}
		}
	}
	serial_write_t write = {.data = data, .length = length};
	if (!xQueueSend(serial_writes, &write, 0)) return false;
	return true;
}

bool aioc_usb_network_serial_write(uint8_t *data, size_t length)
{
	return serial_write(data, length, true);
}

bool aioc_usb_serial_read_only(void)
{
	return running_serial.read_only;
}

bool aioc_usb_raw_serial_write(uint8_t *data, size_t length)
{
	return serial_write(data, length, false);
}
