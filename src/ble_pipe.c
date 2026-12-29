#include "ble_pipe.h"
#include <string.h>

bool ble_pipe_append(ble_pipe_t *pipe, const uint8_t *data, size_t length)
{
	if (length > pipe->capacity - pipe->length) return false;
	size_t tail = (pipe->head + pipe->length) % pipe->capacity;
	size_t first = pipe->capacity - tail;
	if (first > length) first = length;
	memcpy(pipe->bytes + tail, data, first);
	memcpy(pipe->bytes, data + first, length - first);
	pipe->length += length;
	return true;
}

size_t ble_pipe_peek(const ble_pipe_t *pipe, uint8_t *data, size_t limit)
{
	size_t length = pipe->length < limit ? pipe->length : limit;
	size_t first = pipe->capacity - pipe->head;
	if (first > length) first = length;
	memcpy(data, pipe->bytes + pipe->head, first);
	memcpy(data + first, pipe->bytes, length - first);
	return length;
}

void ble_pipe_consume(ble_pipe_t *pipe, size_t length)
{
	pipe->head = (pipe->head + length) % pipe->capacity;
	pipe->length -= length;
}
