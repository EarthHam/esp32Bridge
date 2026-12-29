#include "uvk1_cdc.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
static void put16(uint8_t *p, uint16_t value) { p[0] = value; p[1] = value >> 8; }
static uint16_t crc16(const uint8_t *data, size_t length)
{
	uint16_t crc = 0;
	for (size_t i = 0; i < length; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (unsigned bit = 0; bit < 8; bit++) crc = crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1;
	}
	return crc;
}

size_t uvk1_cdc_command(uint8_t *output, uint16_t id, const uint8_t *payload, size_t length)
{
	if (!output || length > 1008 || (length && !payload)) return 0;
	output[0] = 0xab; output[1] = 0xcd; put16(output + 2, length + 4);
	put16(output + 4, id); put16(output + 6, length);
	if (length) memcpy(output + 8, payload, length);
	put16(output + 8 + length, crc16(output + 4, length + 4));
	output[10 + length] = 0xdc; output[11 + length] = 0xba;
	return length + 12;
}

static void discontinuity(uvk1_cdc_t *s)
{
	s->continuous = s->have_sample = false;
	if (s->gap) s->gap();
}

void uvk1_cdc_init(uvk1_cdc_t *s, void (*pcm)(const uint8_t *, size_t),
	void (*serial)(const uint8_t *, size_t), void (*gap)(void))
{
	memset(s, 0, sizeof(*s)); s->pcm = pcm; s->serial = serial; s->gap = gap;
}

void uvk1_cdc_audio(uvk1_cdc_t *s, bool enabled)
{
	/* Discard incomplete audio, but retain a screen header/payload already
	 * in flight. Both audio and screen mirroring share the same CDC stream. */
	if (s->length && (s->buffer[0] & 0xf0) != 0xf0) s->length = 0;
	s->audio = enabled; s->info = s->subscribed = false;
	if (enabled) s->frames = s->crc_errors = s->gaps = s->dropped = s->sampling_errors = 0;
	discontinuity(s);
}

static bool message(uvk1_cdc_t *s, uint16_t id, const uint8_t *p, size_t n)
{
	if (id == 0x061c) {
		s->info = n == 16 && !p[0] && p[1] == 1 && p[2] == 12 && p[3] == 1 && u32(p + 4) == 8000 && u16(p + 8) == 80;
		return true;
	}
	if (id == 0x061e || id == 0x0621) { s->subscribed = n == 2 && !p[0] && p[1] == 1; return true; }
	if (id == 0x0622) { if (n != 16 || p[4] != 1) discontinuity(s); return true; }
	if (id != 0x061f) return false;
	if (n != 180) { s->gaps++; discontinuity(s); return true; }
	for (unsigned i = 0; i < 80; i++) if (u16(p + 20 + i * 2) > 4095) { s->gaps++; discontinuity(s); return true; }
	uint32_t epoch = u32(p), seq = u32(p + 4), first = u32(p + 8), dropped = u32(p + 12), errors = u32(p + 16);
	if (s->continuous && (epoch != s->epoch || seq != s->sequence + 1 || first != s->first + 80 || dropped != s->dropped || errors != s->sampling_errors)) {
		s->gaps++; discontinuity(s);
	}
	s->epoch = epoch; s->sequence = seq; s->first = first; s->dropped = dropped; s->sampling_errors = errors;
	s->continuous = true; s->frames++;
	/* Native subscribers receive the 8 kHz ADC clock without interpolation.
	 * Older clients retain their 48 kHz PCM16 contract. */
	uint8_t pcm[960];
	unsigned factor = s->native_pcm ? 1 : 6;
	for (unsigned i = 0; i < 80; i++) {
		float raw = u16(p + 20 + i * 2);
		if (!s->have_sample) s->dc = raw;
		s->dc += .002f * (raw - s->dc);
		float current = (raw - s->dc) * 16;
		if (!s->have_sample) s->previous = current;
		for (unsigned j = 0; j < factor; j++) {
			float value = factor == 1 ? current : s->previous + (current - s->previous) * (j + 1) / factor;
			if (value > 32767) value = 32767;
			if (value < -32768) value = -32768;
			put16(pcm + (i * factor + j) * 2, (uint16_t)(int16_t)value);
		}
		s->previous = current; s->have_sample = true;
	}
	if (s->pcm) s->pcm(pcm, 80 * factor * 2);
	return true;
}

void uvk1_cdc_feed(uvk1_cdc_t *s, const uint8_t *data, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		if (s->viewer_remaining) {
			size_t count = length - i;
			if (count > s->viewer_remaining) count = s->viewer_remaining;
			if (s->serial) s->serial(data + i, count);
			s->viewer_remaining -= count; i += count - 1;
			continue;
		}
		s->buffer[s->length++] = data[i];
		while (s->length) {
			size_t consume = 0;
			/* K5Viewer: F<flags> AA 55 type lengthBE payload LF. Bitmap bytes
			 * are opaque, even if they happen to encode a valid audio packet.
			 * Track this framing while audio is off too, so enabling audio in
			 * the middle of a screen frame cannot reinterpret its pixels. */
			if ((s->buffer[0] & 0xf0) == 0xf0 &&
				(s->length < 2 || s->buffer[1] == 0xaa) &&
				(s->length < 3 || s->buffer[2] == 0x55)) {
				if (s->length < 6) break;
				size_t payload = (size_t)s->buffer[4] << 8 | s->buffer[5];
				if (payload <= 1152) {
					if (s->serial) s->serial(s->buffer, 6);
					s->viewer_remaining = payload + 1; consume = 6;
				} else { if (s->serial) s->serial(s->buffer, 1); consume = 1; }
			} else if (!s->audio || s->buffer[0] != 0xab || (s->length > 1 && s->buffer[1] != 0xcd)) {
				if (s->serial) s->serial(s->buffer, 1);
				consume = 1;
			} else if (s->length < 4) break;
			else {
				size_t body = u16(s->buffer + 2), total = body + 8;
				if (body < 4 || total > sizeof(s->buffer)) { consume = 1; s->gaps++; discontinuity(s); }
				else if (s->length < total) break;
				else {
					const uint8_t *b = s->buffer;
					bool valid = b[total - 2] == 0xdc && b[total - 1] == 0xba && u16(b + 6) == body - 4 && u16(b + 4 + body) == crc16(b + 4, body);
					if (!valid) { s->crc_errors++; discontinuity(s); }
					else if (!message(s, u16(b + 4), b + 8, body - 4) && s->serial) s->serial(b, total);
					consume = total;
				}
			}
			s->length -= consume;
			memmove(s->buffer, s->buffer + consume, s->length);
		}
	}
}
