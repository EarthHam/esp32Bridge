#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ble_pipe.h"
#include "uvk1_cdc.h"

static uint8_t buffer[1231];
static ble_pipe_t pipe = {.bytes = buffer, .capacity = sizeof(buffer)};
static void capture(const uint8_t *bytes, size_t n) { assert(ble_pipe_append(&pipe, bytes, n)); }

int main(void)
{
	uint8_t source[1159] = {0xf6, 0xaa, 0x55, 2, 4, 0x80};
	for (int i = 0; i < 128; i++) {
		source[6 + i * 9] = i;
		memcpy(source + 7 + i * 9, "dtr1\xab\xcd\xc0\xdb", 8);
	}
	source[1158] = 10;
	const uint8_t tail[] = {'R','H','I','3',';',0xc0,0,0xdb,0xdc,0xdb,0xdd,0xc0};
	uint8_t result[sizeof(source) + sizeof(tail)], retry[244];
	for (size_t size = 20; size <= 244; size++) {
		uvk1_cdc_t state;
		uvk1_cdc_init(&state, NULL, capture, NULL);
		for (size_t j = 0; j < sizeof(source); j += 64)
			uvk1_cdc_feed(&state, source + j, sizeof(source) - j < 64 ? sizeof(source) - j : 64);
		uvk1_cdc_feed(&state, tail, sizeof(tail));
		assert(pipe.length == sizeof(result));
		assert(!ble_pipe_append(&pipe, source, 100));
		assert(pipe.length == sizeof(result));
		for (size_t offset = 0; offset < sizeof(result); ) {
			size_t n = ble_pipe_peek(&pipe, retry, size);
			assert(n && n <= size && n == ble_pipe_peek(&pipe, result + offset, size));
			assert(!memcmp(retry, result + offset, n));
			ble_pipe_consume(&pipe, n);
			offset += n;
		}
		assert(!pipe.length && !memcmp(result, source, sizeof(source)));
		assert(!memcmp(result + sizeof(source), tail, sizeof(tail)));
	}
	puts("BLE: all MTUs 23..247, UV-K1 screen, CAT, KISS, wrap, congestion and atomic overflow passed");
}
