#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

void ble_bridge_init(void);
void ble_capture_serial(const uint8_t *data, size_t length);
cJSON *ble_bridge_status(void);
const char *ble_bridge_command(const char *action);
bool ble_bridge_forwarding(void);
bool ble_bridge_advertising(void);
