#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#include "network_settings.h"

#define APP_LAYOUT_ID "s3-16m-v1"

typedef struct {
	char device_id[33], serial_type[8];
	char input[160], output[160], serial[160], channel[12], parity[8], controls[12];
	uint32_t baud;
	uint8_t data_bits, stop_bits;
	bool read_only, auth_enabled;
} app_device_t;

esp_err_t app_config_init(void);
cJSON *app_config_read(bool redact);
bool app_config_save(cJSON *candidate, char *error, size_t capacity);
bool app_config_device(app_device_t *profile);
bool app_config_candidate(const cJSON *candidate, app_device_t *device, char *error, size_t capacity);
bool app_config_credentials_match(const char *id, const char *secret);
bool app_config_network(app_network_t *network);
bool app_config_set_network(const app_network_t *network);
bool app_config_import_credentials(const char *id, const char *secret);
const char *app_json_string(const cJSON *object, const char *key, const char *fallback);
