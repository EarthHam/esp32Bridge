#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

typedef struct {
	char ssid[33], password[64], ip_mode[8];
	char ip[16], netmask[16], gateway[16], dns[16], dns2[16];
} app_network_t;

bool network_settings_parse(const cJSON *json, const app_network_t *previous, app_network_t *network, char *error, size_t capacity);
cJSON *network_settings_json(const app_network_t *network);
