#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint8_t buffer[1024];
	size_t length;
	size_t viewer_remaining;
	bool audio, info, subscribed, continuous, have_sample;
	uint32_t epoch, sequence, first, dropped, sampling_errors;
	uint32_t frames, crc_errors, gaps;
	bool native_pcm;
	float dc, previous;
	void (*pcm)(const uint8_t *, size_t);
	void (*serial)(const uint8_t *, size_t);
	void (*gap)(void);
} uvk1_cdc_t;

void uvk1_cdc_init(uvk1_cdc_t *state, void (*pcm)(const uint8_t *, size_t),
	void (*serial)(const uint8_t *, size_t), void (*gap)(void));
void uvk1_cdc_feed(uvk1_cdc_t *state, const uint8_t *data, size_t length);
void uvk1_cdc_audio(uvk1_cdc_t *state, bool enabled);
size_t uvk1_cdc_command(uint8_t *output, uint16_t id, const uint8_t *payload, size_t length);
