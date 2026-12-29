#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "esp_err.h"

typedef bool (*app_job_function_t)(const char *id, void *argument, char *error, size_t capacity);
esp_err_t app_jobs_init(void);
bool app_job_reserve(const char *type, bool maintenance, char id[17]);
bool app_job_submit(const char *id, app_job_function_t function, void *argument, void (*dispose)(void *));
void app_job_progress(const char *id, unsigned progress, const char *phase);
void app_job_result(const char *id, cJSON *result);
void app_job_fail(const char *id, const char *error);
cJSON *app_job_read(const char *id);
bool app_jobs_busy(void);
/* Odd from OTA reservation until cancellation/failure or reboot. */
unsigned app_jobs_ota_epoch(void);
esp_err_t app_jobs_factory_reset(unsigned expected_ota_epoch);

bool app_job_cancel(const char *id);
