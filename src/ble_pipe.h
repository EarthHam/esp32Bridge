#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Caller holds the bridge lock. A failed append never leaves half a frame.
 * Peek before notifying so a congested controller can retry the same bytes. */
typedef struct {
	uint8_t *bytes;
	size_t capacity, head, length;
} ble_pipe_t;

bool ble_pipe_append(ble_pipe_t *pipe, const uint8_t *data, size_t length);
size_t ble_pipe_peek(const ble_pipe_t *pipe, uint8_t *data, size_t limit);
void ble_pipe_consume(ble_pipe_t *pipe, size_t length);
