#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "uvk1_cdc.h"

static uint8_t serial_data[4096], pcm_data[4096];
static size_t serial_length, pcm_length;
static unsigned gaps;
static void serial(const uint8_t *data, size_t n) { assert(serial_length + n <= sizeof(serial_data)); memcpy(serial_data + serial_length, data, n); serial_length += n; }
static void pcm(const uint8_t *data, size_t n) { assert(pcm_length + n <= sizeof(pcm_data)); memcpy(pcm_data + pcm_length, data, n); pcm_length += n; }
static void gap(void) { gaps++; }
static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; i++) p[i] = v >> (8 * i); }
static void viewer_passthrough(void)
{
	/* A bitmap may contain complete, valid audio frames as well as corrupt
	 * candidates. They are pixels, never nested CDC messages. */
	uint8_t viewer[1159] = {0xf6, 0xaa, 0x55, 2, 4, 0x80};
	uint8_t audio[180] = {0};
	for (unsigned i = 0; i < 80; i++) audio[21 + 2 * i] = 8;
	uvk1_cdc_command(viewer + 20, 0x061f, audio, sizeof(audio));
	uint8_t corrupt[] = {0xab, 0xcd, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	memcpy(viewer + 900, corrupt, sizeof(corrupt)); viewer[1158] = 10;
	for (unsigned split = 0; split <= sizeof(viewer); split++) {
		uvk1_cdc_t s; uvk1_cdc_init(&s, pcm, serial, gap);
		serial_length = pcm_length = 0; uvk1_cdc_audio(&s, true);
		uvk1_cdc_feed(&s, viewer, split); uvk1_cdc_feed(&s, viewer + split, sizeof(viewer) - split);
		assert(serial_length == sizeof(viewer) && !memcmp(serial_data, viewer, sizeof(viewer)));
		assert(!pcm_length && !s.frames && !s.crc_errors && !s.gaps);
		/* Switching audio in either direction must not truncate a screen frame. */
		for (unsigned enabled = 0; enabled < 2; enabled++) {
			uvk1_cdc_init(&s, pcm, serial, gap); serial_length = pcm_length = 0;
			uvk1_cdc_audio(&s, enabled); uvk1_cdc_feed(&s, viewer, split);
			uvk1_cdc_audio(&s, !enabled); uvk1_cdc_feed(&s, viewer + split, sizeof(viewer) - split);
			assert(serial_length == sizeof(viewer) && !memcmp(serial_data, viewer, sizeof(viewer)));
			assert(!pcm_length);
		}
	}
	uvk1_cdc_t s; uvk1_cdc_init(&s, pcm, serial, gap); uvk1_cdc_audio(&s, true);
	serial_length = pcm_length = 0;
	uint8_t frame[192]; size_t n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio));
	/* Real audio before/after a maximum screen delta still gets separated. */
	uvk1_cdc_feed(&s, frame, n);
	for (unsigned i = 0; i < sizeof(viewer); i++) uvk1_cdc_feed(&s, viewer + i, 1);
	uvk1_cdc_feed(&s, frame, n);
	assert(s.frames == 2 && pcm_length == 1920);
	assert(serial_length == sizeof(viewer) && !memcmp(serial_data, viewer, sizeof(viewer)));
}
int main(void)
{
	viewer_passthrough(); serial_length = pcm_length = gaps = 0;
	uvk1_cdc_t s; uvk1_cdc_init(&s, pcm, serial, gap);
	uint8_t kiss[] = {0xc0, 0, 0xab, 0xcd, 0, 0xff, 0xdb, 0xdc, 0xdb, 0xdd, 0xc0};
	uvk1_cdc_feed(&s, kiss, sizeof(kiss));
	assert(serial_length == sizeof(kiss) && !memcmp(serial_data, kiss, sizeof(kiss)));
	uvk1_cdc_audio(&s, true); serial_length = 0;
	uint8_t info[16] = {0,1,12,1,0x40,0x1f,0,0,80,0,0xe8,3,250,0,0,0}, frame[1024];
	size_t n = uvk1_cdc_command(frame, 0x061c, info, sizeof(info));
	for (size_t i = 0; i < n; i++) uvk1_cdc_feed(&s, frame + i, 1);
	assert(s.info && !serial_length);
	uint8_t on[] = {0,1}; n = uvk1_cdc_command(frame, 0x061e, on, 2); uvk1_cdc_feed(&s, frame, n); assert(s.subscribed);
	uint8_t audio[180] = {0}; put32(audio, 1);
	for (unsigned i = 0; i < 80; i++) { audio[20 + i * 2] = 0; audio[21 + i * 2] = 8; }
	n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio)); assert(n == 192);
	for (size_t i = 0; i < n; i += 7) uvk1_cdc_feed(&s, frame + i, n - i < 7 ? n - i : 7);
	assert(s.frames == 1 && pcm_length == 960);
	for (size_t i = 0; i < pcm_length; i++) assert(!pcm_data[i]);
	/* Native mode emits exactly 80 PCM16 samples per 10 ms ADC packet. */
	uvk1_cdc_t native = s; native.native_pcm = true; pcm_length = 0;
	put32(audio + 4, 1); put32(audio + 8, 80);
	audio[20] = 0xff; audio[21] = 0x0f;
	n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio)); uvk1_cdc_feed(&native, frame, n);
	assert(pcm_length == 160 && native.frames == 2);
	assert((int16_t)(pcm_data[0] | pcm_data[1] << 8) > 32000);
	pcm_length = 960; audio[20] = 0; audio[21] = 8;
	put32(audio + 4, 1); put32(audio + 8, 80); n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio));
	uvk1_cdc_feed(&s, frame, n); assert(s.frames == 2 && !s.gaps);
	put32(audio + 4, 3); put32(audio + 8, 240); n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio));
	uvk1_cdc_feed(&s, frame, n); assert(s.frames == 3 && s.gaps == 1);
	frame[50] ^= 1; unsigned old_gaps = gaps; uvk1_cdc_feed(&s, frame, n);
	assert(s.crc_errors == 1 && s.frames == 3 && gaps > old_gaps);
	/* Out-of-range ADC samples must never produce PCM. */
	audio[21] = 0x10; n = uvk1_cdc_command(frame, 0x061f, audio, sizeof(audio)); uvk1_cdc_feed(&s, frame, n); assert(s.frames == 3);
	uint8_t other[] = {4,5,6}; n = uvk1_cdc_command(frame, 0x0611, other, 3);
	uvk1_cdc_feed(&s, frame, n); assert(serial_length == n && !memcmp(serial_data, frame, n));
	/* Hostile length cannot overflow; parser recovers at the next header. */
	uint8_t bad[] = {0xab,0xcd,0xff,0xff}; uvk1_cdc_feed(&s, bad, sizeof(bad));
	n = uvk1_cdc_command(frame, 0x061c, info, sizeof(info)); uvk1_cdc_feed(&s, frame, n); assert(s.info);
	serial_length = 0; uvk1_cdc_feed(&s, frame, 10);
	uvk1_cdc_audio(&s, false); assert(!serial_length);
	uvk1_cdc_feed(&s, kiss, sizeof(kiss)); assert(serial_length == sizeof(kiss) && !memcmp(serial_data, kiss, sizeof(kiss)));
	assert(!uvk1_cdc_command(frame, 0, NULL, 1));
	puts("PASS: UV-K1 fragmented CDC, CRC, sequence gaps, ADC range, 48 kHz conversion and byte-exact KISS passthrough");
}
