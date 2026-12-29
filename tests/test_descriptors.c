#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "usb_descriptors.h"

/* Minimal UAC2 + CDC composite configuration; deliberately non-default interface IDs. */
static uint8_t configuration[] = {
	9, 2, 0, 0, 5, 1, 0, 0x80, 50,
	9, 4, 3, 0, 0, 1, 1, 0x20, 0,
	9, 0x24, 1, 0, 2, 0, 0, 0, 0,
	8, 0x24, 2, 1, 1, 1, 0, 8,
	9, 0x24, 3, 0x13, 1, 1, 0, 0x12, 0x18,
	9, 4, 4, 1, 2, 1, 2, 0x20, 0,
	16, 0x24, 1, 1, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
	6, 0x24, 2, 1, 2, 16,
	7, 5, 2, 5, 98, 0, 1,
	7, 5, 0x82, 0x11, 3, 0, 1,
	9, 4, 5, 1, 1, 1, 2, 0x20, 0,
	16, 0x24, 1, 0x13, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
	6, 0x24, 2, 1, 2, 16,
	7, 5, 0x81, 5, 98, 0, 1,
	9, 4, 7, 0, 1, 2, 2, 1, 0,
	7, 5, 0x85, 3, 8, 0, 16,
	9, 4, 8, 0, 2, 10, 0, 0, 0,
	7, 5, 4, 2, 64, 0, 0,
	7, 5, 0x84, 2, 64, 0, 0
};

int main(void)
{
	configuration[2] = sizeof(configuration) & 255;
	configuration[3] = sizeof(configuration) >> 8;
	aioc_layout_t layout;
	assert(aioc_parse_configuration(configuration, sizeof(configuration), &layout));
	assert(layout.audio_version == 0x0200 && layout.audio_control == 3);
	assert(layout.speaker.address == 2 && layout.speaker.interface == 4);
	assert(layout.speaker.clock == 8 && layout.speaker.max_packet == 98);
	assert(layout.microphone.address == 0x81 && layout.microphone.interface == 5);
	assert(layout.microphone.clock == 0x18 && layout.microphone.sample_bits == 16);
	assert(layout.microphone.channels == 1 && layout.microphone.sample_bytes == 2);
	assert(layout.feedback.address == 0x82 && layout.feedback.max_packet == 3);
	assert(layout.cdc_control == 7 && layout.cdc_data == 8 && layout.notification == 0x85);
	assert(layout.serial_in.address == 0x84 && layout.serial_out.address == 4);
	for (size_t length = 0; length < sizeof(configuration); length++) {
		assert(!aioc_parse_configuration(configuration, length, &layout));
	}
	uint8_t malformed[sizeof(configuration)];
	memcpy(malformed, configuration, sizeof(configuration));
	malformed[9] = 0;
	assert(!aioc_parse_configuration(malformed, sizeof(malformed), &layout));
	malformed[9] = 255;
	assert(!aioc_parse_configuration(malformed, sizeof(malformed), &layout));
	assert(!aioc_parse_configuration(NULL, 0, &layout));
	assert(!aioc_parse_configuration(configuration, sizeof(configuration), NULL));
	uint8_t headset[] = {
		9,2,0,0,3,1,0,0x80,50,
		9,4,0,0,0,1,1,0,0, 9,0x24,1,0,1,0,0,0,0,
		9,4,1,1,1,1,2,0,0, 7,0x24,1,1,1,1,0,
		11,0x24,2,1,2,2,16,1,0x80,0xbb,0,
		9,5,3,0x0d,0x80,1,1,0,0,
		9,4,2,1,1,1,2,0,0, 7,0x24,1,2,1,1,0,
		11,0x24,2,1,2,2,16,1,0x80,0xbb,0,
		9,5,0x83,0x0d,208,0,1,0,0, 7,0x25,1,1,0,0,0
	};
	headset[2] = sizeof(headset); headset[3] = sizeof(headset) >> 8;
	assert(aioc_parse_configuration(headset, sizeof(headset), &layout));
	assert(layout.audio_version == 0x100 && layout.speaker.channels == 2);
	assert(layout.speaker.max_packet == 384 && layout.microphone.max_packet == 208);
	assert(layout.microphone.rate_48000 && layout.microphone.frequency_control);
	for (size_t i = 0; i < sizeof(headset); i++) assert(!aioc_parse_configuration(headset, i, &layout));
	/* Declaring two rates while only supplying one must reject the descriptor. */
	headset[9+9+9+9+7+7] = 2;
	assert(!aioc_parse_configuration(headset, sizeof(headset), &layout));
	char utf8[32]; uint8_t chinese[] = {0x0f,0x5c,0x73,0x7c,0x3d,0xd8,0x00,0xde};
	assert(usb_string_utf8(chinese, sizeof(chinese), utf8, sizeof(utf8)) == 10);
	assert(!strcmp(utf8, "小米😀"));
	assert(usb_string_utf8(chinese, sizeof(chinese), utf8, 6) == 3 && !strcmp(utf8,"小"));
	uint8_t invalid[] = {0x00,0xdc};
	assert(usb_string_utf8(invalid, 2, utf8, sizeof(utf8)) == 3 && !strcmp(utf8,"�"));
	puts("PASS: UAC1 stereo, UAC2 clocks, CDC, malformed descriptors, UTF-16 conversion");
	return 0;
}
