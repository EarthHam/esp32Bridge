#include "usb_descriptors.h"

#include <string.h>

static uint16_t read16(const uint8_t *data)
{
	return data[0] | (uint16_t)data[1] << 8;
}

bool aioc_parse_configuration(const uint8_t *data, size_t length, aioc_layout_t *layout)
{
	if (!data || !layout || length < 9 || data[0] != 9 || data[1] != 2) return false;
	size_t total = read16(data + 2);
	if (total < 9 || total > length) return false;
	memset(layout, 0, sizeof(*layout));
	layout->audio_control = layout->cdc_control = layout->cdc_data = UINT8_MAX;
	uint8_t interface = 0, alternate = 0, class = 0, subclass = 0;
	uint8_t terminal = 0, channels = 0, sample_bytes = 0, sample_bits = 0;
	bool rate_48000 = false, pcm_format = false;
	aioc_endpoint_t *last_audio_endpoint = NULL;
	uint8_t clocks[256] = {0};
	for (size_t offset = 9; offset < total;) {
		const uint8_t *desc = data + offset;
		uint8_t size = desc[0];
		if (total - offset < 2 || size < 2 || size > total - offset) return false;
		if (desc[1] == 4) {
			if (size < 9) return false;
			interface = desc[2]; alternate = desc[3]; class = desc[5]; subclass = desc[6];
			terminal = channels = sample_bytes = sample_bits = 0;
			rate_48000 = pcm_format = false; last_audio_endpoint = NULL;
			if (class == 1 && subclass == 1) layout->audio_control = interface;
			if (class == 2 && subclass == 2) layout->cdc_control = interface;
			if (class == 10) layout->cdc_data = interface;
		} else if (desc[1] == 0x24 && size >= 3) {
			if (class == 1 && subclass == 1) {
				if (desc[2] == 1 && size >= 5) layout->audio_version = read16(desc + 3);
				if (layout->audio_version == 0x0200 && desc[2] == 2 && size >= 8) clocks[desc[3]] = desc[7];
				if (layout->audio_version == 0x0200 && desc[2] == 3 && size >= 9) clocks[desc[3]] = desc[8];
			} else if (class == 1 && subclass == 2) {
				if (layout->audio_version == 0x0100) {
					if (desc[2] == 1 && size >= 7) { terminal = desc[3]; pcm_format = read16(desc + 5) == 1; }
					if (desc[2] == 2 && size >= 8 && desc[3] == 1) {
						channels = desc[4]; sample_bytes = desc[5]; sample_bits = desc[6];
						unsigned count = desc[7];
						if (count && size < 8 + count * 3) return false;
						for (unsigned i = 0; i < count; i++) {
							const uint8_t *rate = desc + 8 + i * 3;
							if ((rate[0] | (unsigned)rate[1] << 8 | (unsigned)rate[2] << 16) == 48000) rate_48000 = true;
						}
						if (!count && size >= 14) {
							unsigned low = desc[8] | (unsigned)desc[9] << 8 | (unsigned)desc[10] << 16;
							unsigned high = desc[11] | (unsigned)desc[12] << 8 | (unsigned)desc[13] << 16;
							rate_48000 = low <= 48000 && high >= 48000;
						}
					}
					goto next;
				}
				if (desc[2] == 1 && size >= 16) { terminal = desc[3]; channels = desc[10]; pcm_format = desc[5] == 1 && (desc[6] & 1); }
				if (desc[2] == 2 && size >= 6 && desc[3] == 1) {
					sample_bytes = desc[4]; sample_bits = desc[5];
				}
			}
		} else if (desc[1] == 0x25 && size >= 4 && last_audio_endpoint) {
			last_audio_endpoint->frequency_control = (desc[3] & 1) != 0;
		} else if (desc[1] == 5) {
			if (size < 7) return false;
			aioc_endpoint_t endpoint = {
				.interface = interface, .alternate = alternate, .address = desc[2],
				.max_packet = read16(desc + 4) & 0x7ff, .interval = desc[6],
				.channels = channels, .sample_bytes = sample_bytes,
				.sample_bits = sample_bits, .terminal = terminal,
				.rate_48000 = pcm_format && (layout->audio_version == 0x0200 || rate_48000)
			};
			uint8_t type = desc[3] & 3;
			if (class == 1 && subclass == 2 && alternate && type == 1) {
				if ((desc[3] & 0x30) == 0x10) layout->feedback = endpoint;
				else if (desc[2] & 0x80) { layout->microphone = endpoint; last_audio_endpoint = &layout->microphone; }
				else { layout->speaker = endpoint; last_audio_endpoint = &layout->speaker; }
			} else if ((class == 10 || class == 0xff) && type == 2) {
				layout->cdc_data = interface;
				if (desc[2] & 0x80) layout->serial_in = endpoint;
				else layout->serial_out = endpoint;
			} else if ((class == 2 || class == 0xff) && type == 3) layout->notification = desc[2];
		}
	next:
		offset += size;
	}
	layout->microphone.clock = clocks[layout->microphone.terminal];
	layout->speaker.clock = clocks[layout->speaker.terminal];
	return true;
}

size_t usb_string_utf8(const uint8_t *data, size_t length, char *output, size_t capacity)
{
	if (!output || !capacity) return 0;
	size_t written = 0;
	for (size_t i = 0; data && i + 1 < length; i += 2) {
		uint32_t point = read16(data + i);
		if (point >= 0xd800 && point <= 0xdbff) {
			uint32_t next = i + 3 < length ? read16(data + i + 2) : 0;
			if (next >= 0xdc00 && next <= 0xdfff) { point = 0x10000 + ((point - 0xd800) << 10) + next - 0xdc00; i += 2; }
			else point = 0xfffd;
		} else if (point >= 0xdc00 && point <= 0xdfff) point = 0xfffd;
		if (point < 32 || point == 127) point = '?';
		unsigned count = point < 0x80 ? 1 : point < 0x800 ? 2 : point < 0x10000 ? 3 : 4;
		if (written + count >= capacity) break;
		if (count == 1) output[written++] = point;
		else {
			output[written++] = (count == 2 ? 0xc0 : count == 3 ? 0xe0 : 0xf0) | (point >> ((count - 1) * 6));
			for (unsigned j = count - 1; j > 0; j--) output[written++] = 0x80 | ((point >> ((j - 1) * 6)) & 63);
		}
	}
	output[written] = 0;
	return written;
}
