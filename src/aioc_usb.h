#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "app_config.h"
#include "cJSON.h"

void aioc_usb_start(void);
void aioc_usb_print_status(void);
bool aioc_usb_command(const char *line);
bool aioc_usb_connected(void);
bool aioc_usb_network_audio_start(bool native_source);
void aioc_usb_network_audio_stop(void);
bool aioc_usb_network_serial_start(void);
void aioc_usb_network_serial_stop(void);
/* Takes ownership of data only on success, including reserved control commands. */
bool aioc_usb_network_serial_write(uint8_t *data, size_t length);
bool aioc_usb_serial_read_only(void);
bool aioc_usb_raw_serial_write(uint8_t *data, size_t length);
cJSON *aioc_usb_devices(void);
cJSON *aioc_usb_plan_profile(const app_device_t *profile);
bool aioc_usb_control_lines_allowed(const app_device_t *device);
unsigned aioc_usb_input_sample_rate(const app_device_t *device);
bool aioc_usb_suspend(void);
bool aioc_usb_route_ready(unsigned route);

bool aioc_usb_self_test(void);

cJSON *aioc_usb_stats(void);
