#pragma once
#include "esp_err.h"

/* Store the request before restarting. Complete it before opening any services. */
esp_err_t factory_reset_schedule(void);
esp_err_t factory_reset_on_boot(void);
