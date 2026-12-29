#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_http_server.h"

esp_err_t app_auth_init(void);
bool app_auth_initialized(void);
bool app_auth_setup(const char *password);
bool app_auth_login(const char *password, char token[65], char csrf[65]);
bool app_auth_check(httpd_req_t *request, bool write);
void app_auth_logout(httpd_req_t *request);
bool app_auth_origin(httpd_req_t *request);
void app_random_hex(char *destination, size_t bytes);

bool app_auth_csrf(httpd_req_t *request, char csrf[65]);
