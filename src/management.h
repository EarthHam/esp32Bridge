#pragma once
#include "esp_http_server.h"
esp_err_t management_register(httpd_handle_t server);
void management_boot_check(void);
