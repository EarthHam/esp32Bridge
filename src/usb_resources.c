#include "usb_resources.h"
#include <stdio.h>
#include <string.h>

static usb_resource_device_t *find_address(usb_resource_device_t records[USB_DEVICE_LIMIT], uint8_t address)
{
	for (unsigned i = 0; i < USB_DEVICE_LIMIT; i++) if (records[i].online && records[i].address == address) return &records[i];
	return NULL;
}

bool usb_device_is_aioc(const usb_resource_device_t *record) { return record->vid == 0x1209 && record->pid == 0x7388; }
bool usb_device_is_ch34x(const usb_resource_device_t *record) { return record->vid == 0x1a86 && (record->pid == 0x7523 || record->pid == 0x7522); }
bool usb_device_is_uvk1(const usb_resource_device_t *record) { return record->vid == 0x36b7 && record->pid == 0xffff; }
bool usb_device_is_uvk1_cdc(const usb_resource_device_t *record) { return usb_device_is_uvk1(record) || (record->vid == 0x36b7 && record->pid == 1); }
bool usb_device_is_cdc(const usb_resource_device_t *record) { return record->layout.cdc_control < 16 && record->layout.cdc_data < 16 && record->layout.serial_in.address && record->layout.serial_out.address; }
bool usb_serial_uses_uvk1(const app_device_t *device, const usb_resource_device_t *record) { return usb_device_is_uvk1_cdc(record) && strcmp(device->serial_type, "serial"); }

bool usb_pcm_supported(const aioc_endpoint_t *endpoint)
{
	return endpoint->address && endpoint->max_packet >= 48 * endpoint->channels * endpoint->sample_bytes && endpoint->rate_48000 && endpoint->sample_bits == 16 && endpoint->sample_bytes == 2 &&
		(endpoint->channels == 1 || endpoint->channels == 2) && endpoint->interval == 1 && endpoint->interface < 16 && endpoint->alternate < 8;
}

void usb_devices_update_keys(usb_resource_device_t records[USB_DEVICE_LIMIT])
{
	for (unsigned i = 0; i < 8; i++) {
		usb_resource_device_t *record = &records[i];
		if (!record->online) continue;
		uint8_t ports[8]; unsigned count = 0;
		usb_resource_device_t *cursor = record;
		while (cursor && count < 8) { ports[count++] = cursor->port; cursor = find_address(records, cursor->parent); }
		size_t length = 0;
		for (unsigned j = count; j > 0; j--) length += snprintf(record->path + length, sizeof(record->path) - length, "%s%u", length ? "." : "", ports[j - 1]);
		snprintf(record->port_key, sizeof(record->port_key), "usb:%04x:%04x:port:%s", record->vid, record->pid, record->path);
		unsigned duplicates = 0;
		for (unsigned j = 0; j < 8; j++) if (records[j].online && records[j].vid == record->vid && records[j].pid == record->pid && !strcmp(records[j].serial, record->serial)) duplicates++;
		if (record->serial[0] && duplicates == 1) snprintf(record->key, sizeof(record->key), "usb:%04x:%04x:serial:%s", record->vid, record->pid, record->serial);
		else snprintf(record->key, sizeof(record->key), "%s", record->port_key);
	}
}

usb_resource_device_t *usb_devices_resolve(usb_resource_device_t records[USB_DEVICE_LIMIT], const char *key)
{
	if (!strcmp(key, "none")) return NULL;
	usb_resource_device_t *found = NULL;
	for (unsigned i = 0; i < 8; i++) {
		usb_resource_device_t *record = &records[i];
		if (!record->online || record->gone) continue;
		if ((!strcmp(key, "aioc") && usb_device_is_aioc(record)) || (!strcmp(key, "uvk1") && usb_device_is_uvk1_cdc(record)) || !strcmp(record->key, key)) {
			if (found) return NULL;
			found = record;
		}
	}
	return found;
}

static bool ambiguous_binding(usb_resource_device_t records[USB_DEVICE_LIMIT], const char *key)
{
	unsigned count = 0;
	for (unsigned i = 0; i < USB_DEVICE_LIMIT; i++) {
		usb_resource_device_t *record = &records[i];
		if (record->online && !record->gone && ((!strcmp(key, "aioc") && usb_device_is_aioc(record)) ||
			(!strcmp(key, "uvk1") && usb_device_is_uvk1_cdc(record)) || !strcmp(key, record->key))) count++;
	}
	return count > 1;
}

static bool serial_endpoints_supported(const usb_resource_device_t *record)
{
	const aioc_layout_t *layout = &record->layout;
	return layout->cdc_data < 16 && layout->serial_in.interface == layout->cdc_data && layout->serial_out.interface == layout->cdc_data &&
		(layout->serial_in.address & 0x80) && layout->serial_out.address && !(layout->serial_out.address & 0x80) &&
		layout->serial_in.max_packet && layout->serial_in.max_packet <= USB_NPTX_FIFO_WORDS * 4 &&
		layout->serial_out.max_packet && layout->serial_out.max_packet <= USB_NPTX_FIFO_WORDS * 4 &&
		!layout->serial_in.alternate && !layout->serial_out.alternate && (!(usb_device_is_aioc(record) || usb_device_is_uvk1_cdc(record)) || layout->cdc_control < 16);
}

static bool add_interface(usb_resource_device_t records[USB_DEVICE_LIMIT], uint8_t wanted[8][16], usb_resource_device_t *record, uint8_t interface, uint8_t alternate)
{
	if (!record || interface >= 16 || alternate >= 8) return false;
	unsigned index = record - records;
	if (wanted[index][interface] && wanted[index][interface] != alternate + 1) return false;
	wanted[index][interface] = alternate + 1;
	return true;
}

cJSON *usb_profile_plan(usb_resource_device_t records[USB_DEVICE_LIMIT], const app_device_t *profile, bool audio, bool serial, bool include_current)
{
	unsigned base = 0, extra = 0;
	uint8_t wanted[8][16] = {{0}};
	const char *error = "";
	for (unsigned i = 0; i < 8; i++) if (records[i].online) {
		base += 1 + records[i].hub;
		if (include_current) for (unsigned j = 0; j < 16; j++) if (records[i].claimed[j]) {
			if (records[i].alternates[j] >= 8) error = "USB_INTERFACE_STATE_INVALID";
			else wanted[i][j] = records[i].alternates[j] + 1;
		}
	}
	usb_resource_device_t *input = usb_devices_resolve(records, profile->input), *output = usb_devices_resolve(records, profile->output), *port = usb_devices_resolve(records, profile->serial);
	if (audio && strcmp(profile->input, "none")) {
		if (!input) error = ambiguous_binding(records, profile->input) ? "INPUT_BINDING_AMBIGUOUS" : "INPUT_DEVICE_MISSING";
		else if (usb_device_is_uvk1(input)) {
			if (!serial_endpoints_supported(input)) error = "SERIAL_ENDPOINTS_UNSUPPORTED";
			else { add_interface(records, wanted, input, input->layout.cdc_control, 0); add_interface(records, wanted, input, input->layout.cdc_data, 0); }
		}
		else if (!usb_pcm_supported(&input->layout.microphone) || input->layout.microphone.max_packet > USB_INPUT_PACKET_LIMIT ||
			!add_interface(records, wanted, input, input->layout.microphone.interface, input->layout.microphone.alternate)) error = "INPUT_FORMAT_UNSUPPORTED";
	}
	if (audio && strcmp(profile->output, "none")) {
		if (!output) error = ambiguous_binding(records, profile->output) ? "OUTPUT_BINDING_AMBIGUOUS" : "OUTPUT_DEVICE_MISSING";
		else if (!usb_pcm_supported(&output->layout.speaker) || output->layout.speaker.max_packet > USB_OUTPUT_PACKET_LIMIT ||
			!add_interface(records, wanted, output, output->layout.speaker.interface, output->layout.speaker.alternate)) error = "OUTPUT_FORMAT_UNSUPPORTED";
	}
	if (serial && strcmp(profile->serial, "none")) {
		if (!port) error = ambiguous_binding(records, profile->serial) ? "SERIAL_BINDING_AMBIGUOUS" : "SERIAL_DEVICE_MISSING";
		else if (!strcmp(profile->serial_type, "uvk1") && !usb_device_is_uvk1_cdc(port)) error = "SERIAL_TYPE_MISMATCH";
		else if ((usb_device_is_cdc(port) || usb_device_is_aioc(port) || usb_device_is_uvk1_cdc(port) || usb_device_is_ch34x(port)) && !serial_endpoints_supported(port)) error = "SERIAL_ENDPOINTS_UNSUPPORTED";
		else if (usb_device_is_cdc(port)) {
			add_interface(records, wanted, port, port->layout.cdc_control, 0); add_interface(records, wanted, port, port->layout.cdc_data, 0);
		} else if (usb_device_is_ch34x(port)) {
			unsigned matches = 0;
			for (unsigned i = 0; i < 8; i++) if (records[i].online && records[i].vid == port->vid && records[i].pid == port->pid) matches++;
			if (matches != 1) error = "CH34X_BINDING_AMBIGUOUS";
			add_interface(records, wanted, port, port->layout.cdc_data, 0);
		}
		else error = "SERIAL_DRIVER_UNSUPPORTED";
	}
	if (!error[0] && audio && input && usb_device_is_uvk1(input) && strcmp(profile->serial, "none") && port != input) error = "UVK1_SHARED_DEVICE_REQUIRED";
	if (!error[0] && audio && input && usb_device_is_uvk1(input) && strcmp(profile->output, "none")) error = "OUTPUT_FORMAT_UNSUPPORTED";
	if (!error[0] && audio && input && usb_device_is_uvk1(input) && !strcmp(profile->serial_type, "serial") && strcmp(profile->serial, "none")) error = "UVK1_SERIAL_TYPE_REQUIRED";
	for (unsigned i = 0; i < 8; i++) for (unsigned j = 0; j < 16; j++) if (wanted[i][j]) extra += records[i].counts[j][wanted[i][j] - 1];
	if (!error[0] && base + extra + 1 > 8) error = "USB_CHANNELS_INSUFFICIENT";
	cJSON *json = cJSON_CreateObject();
	if (json) {
		cJSON_AddBoolToObject(json, "allowed", !error[0]); cJSON_AddStringToObject(json, "error", error);
		cJSON_AddNumberToObject(json, "baseChannels", base); cJSON_AddNumberToObject(json, "endpointChannels", extra);
		cJSON_AddNumberToObject(json, "reservedChannels", 1); cJSON_AddNumberToObject(json, "totalChannels", 8);
	}
	return json;
}
