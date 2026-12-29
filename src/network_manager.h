#pragma once

#include <stdbool.h>
#include "cJSON.h"
#include "board_patterns.h"
#include "esp_err.h"

#define SETUP_AP_PASSWORD "12345678"

bool network_manager_setup_socket(int socket_fd);
esp_err_t network_manager_init(void);
cJSON *network_manager_status(void);
wifi_indicator_t network_manager_indicator(void);
cJSON *network_manager_scan(void);
bool network_manager_apply(const cJSON *settings, char *error, size_t capacity);
void network_manager_setup_info(void);
void network_manager_open_setup(void);
bool network_manager_pause_wifi(bool paused);
