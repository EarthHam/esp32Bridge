#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint8_t interface;
	uint8_t alternate;
	uint8_t address;
	uint16_t max_packet;
	uint8_t interval;
	uint8_t channels;
	uint8_t sample_bytes;
	uint8_t sample_bits;
	uint8_t terminal;
	uint8_t clock;
	bool rate_48000;
	bool frequency_control;
} aioc_endpoint_t;

typedef struct {
	uint16_t audio_version;
	uint8_t audio_control;
	uint8_t cdc_control;
	uint8_t cdc_data;
	aioc_endpoint_t microphone;
	aioc_endpoint_t speaker;
	aioc_endpoint_t feedback;
	aioc_endpoint_t serial_in;
	aioc_endpoint_t serial_out;
	uint8_t notification;
} aioc_layout_t;

bool aioc_parse_configuration(const uint8_t *data, size_t length, aioc_layout_t *layout);
size_t usb_string_utf8(const uint8_t *data, size_t length, char *output, size_t capacity);
