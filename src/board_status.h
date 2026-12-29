#pragma once
#include "esp_err.h"

esp_err_t board_status_init(void);
void board_status_enable_controls(void);
void board_status_error(void);
void board_status_boot_error(void);
