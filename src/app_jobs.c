#include "app_jobs.h"
#include "board_status.h"
#include "factory_reset.h"
#include "esp_system.h"
#include <stdatomic.h>
#include "app_auth.h"
#include "cloudsat_bridge.h"
#include "aioc_usb.h"

#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

typedef struct {
	char id[17], type[24], state[16], phase[48], error[96];
	unsigned progress;
	bool maintenance, submitted;
	int64_t created;
	cJSON *result;
} job_t;
typedef struct { char id[17]; app_job_function_t function; void *argument; void (*dispose)(void *); } work_t;
static job_t jobs[8];
static unsigned cursor;
static atomic_uint ota_epoch;
static int active = -1;
static SemaphoreHandle_t lock;
static QueueHandle_t queue;

static job_t *find(const char *id)
{
	for (unsigned i = 0; i < 8; i++) if (jobs[i].id[0] && !strcmp(jobs[i].id, id)) return &jobs[i];
	return NULL;
}

static void finish(const char *id, bool success, const char *error)
{
	bool maintenance = false;
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	if (job && active >= 0 && &jobs[active] == job) {
		strcpy(job->state, success ? "completed" : "failed");
		if (success) job->progress = 100;
		snprintf(job->error, sizeof(job->error), "%s", error ? error : "");
		maintenance = job->maintenance;
		if (!strcmp(job->type, "ota") && !success) {
			board_status_error();
			ota_epoch++;
		}
		active = -1;
	}
	if (maintenance) cloudsat_set_maintenance(false);
	xSemaphoreGive(lock);
}

static bool cancel_queued(const char *id, const char *error)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	bool allowed = job && active >= 0 && &jobs[active] == job && !job->submitted;
	bool maintenance = allowed && job->maintenance;
	if (allowed) {
		if (!strcmp(job->type, "ota")) {
			if (strcmp(error, "CANCELLED")) board_status_error();
			ota_epoch++;
		}
		strcpy(job->state, "failed"); snprintf(job->error, sizeof(job->error), "%s", error); active = -1;
	}
	if (maintenance) cloudsat_set_maintenance(false);
	xSemaphoreGive(lock);
	return allowed;
}

void app_job_fail(const char *id, const char *error) { cancel_queued(id, error); }

static void worker(void *argument)
{
	(void)argument;
	while (true) {
		work_t work;
		if (!xQueueReceive(queue, &work, pdMS_TO_TICKS(1000))) {
			char expired[17] = {0};
			xSemaphoreTake(lock, portMAX_DELAY);
			if (active >= 0 && !jobs[active].submitted && esp_timer_get_time() - jobs[active].created > 120000000) strcpy(expired, jobs[active].id);
			xSemaphoreGive(lock);
			if (expired[0]) cancel_queued(expired, "UPLOAD_EXPIRED");
			continue;
		}
		vTaskDelay(pdMS_TO_TICKS(150)); /* Allow the initiating response to leave before changing network state. */
		char error[96] = {0};
		xSemaphoreTake(lock, portMAX_DELAY);
		job_t *job = find(work.id);
		bool maintenance = job && job->maintenance;
		if (job) strcpy(job->state, "running");
		xSemaphoreGive(lock);
		bool success = job != NULL;
		if (success && maintenance) success = cloudsat_suspend();
		if (!success) strcpy(error, "SESSION_STOP_FAILED");
		if (success) success = work.function(work.id, work.argument, error, sizeof(error));
		if (work.dispose) work.dispose(work.argument);
		finish(work.id, success, error);
	}
}

esp_err_t app_jobs_init(void)
{
	lock = xSemaphoreCreateMutex(); queue = xQueueCreate(1, sizeof(work_t));
	if (!lock || !queue) return ESP_ERR_NO_MEM;
	return xTaskCreate(worker, "management_jobs", 12288, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool app_job_reserve(const char *type, bool maintenance, char id[17])
{
	xSemaphoreTake(lock, portMAX_DELAY);
	if (active >= 0 || cloudsat_restarting() || (!strcmp(type, "ota") && cloudsat_boot_pending())) { xSemaphoreGive(lock); return false; }
	if (!strcmp(type, "ota")) ota_epoch++;
	unsigned slot = cursor++ % 8;
	cJSON_Delete(jobs[slot].result); memset(&jobs[slot], 0, sizeof(jobs[slot]));
	app_random_hex(jobs[slot].id, 8); strcpy(id, jobs[slot].id);
	snprintf(jobs[slot].type, sizeof(jobs[slot].type), "%s", type);
	strcpy(jobs[slot].state, "queued");
	jobs[slot].created = esp_timer_get_time(); jobs[slot].maintenance = maintenance; active = slot;
	if (maintenance) cloudsat_set_maintenance(true);
	xSemaphoreGive(lock);
	return true;
}

bool app_job_submit(const char *id, app_job_function_t function, void *argument, void (*dispose)(void *))
{
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	if (!job || active < 0 || &jobs[active] != job || job->submitted) { xSemaphoreGive(lock); return false; }
	work_t work = {.function = function, .argument = argument, .dispose = dispose}; strcpy(work.id, id);
	bool success = xQueueSend(queue, &work, 0) == pdPASS;
	if (success) job->submitted = true;
	xSemaphoreGive(lock);
	return success;
}

void app_job_progress(const char *id, unsigned progress, const char *phase)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	if (job) { job->progress = progress > 100 ? 100 : progress; snprintf(job->phase, sizeof(job->phase), "%s", phase); }
	xSemaphoreGive(lock);
}

void app_job_result(const char *id, cJSON *result)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	if (job) { cJSON_Delete(job->result); job->result = result; }
	else cJSON_Delete(result);
	xSemaphoreGive(lock);
}

cJSON *app_job_read(const char *id)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	job_t *job = find(id);
	cJSON *json = job ? cJSON_CreateObject() : NULL;
	if (json) {
		cJSON_AddStringToObject(json, "id", job->id); cJSON_AddStringToObject(json, "type", job->type);
		cJSON_AddStringToObject(json, "state", job->state); cJSON_AddStringToObject(json, "phase", job->phase);
		cJSON_AddStringToObject(json, "error", job->error); cJSON_AddNumberToObject(json, "progress", job->progress);
		if (job->result) cJSON_AddItemToObject(json, "result", cJSON_Duplicate(job->result, true));
	}
	xSemaphoreGive(lock);
	return json;
}

unsigned app_jobs_ota_epoch(void) { return ota_epoch; }

esp_err_t app_jobs_factory_reset(unsigned expected_ota_epoch)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	bool allowed = expected_ota_epoch == ota_epoch && !(expected_ota_epoch & 1) &&
		!cloudsat_boot_pending() && !cloudsat_restarting();
	esp_err_t result = allowed ? factory_reset_schedule() : ESP_ERR_INVALID_STATE;
	if (result == ESP_OK) cloudsat_prepare_restart(true);
	xSemaphoreGive(lock);
	if (result == ESP_OK) esp_restart();
	if (allowed) board_status_error();
	return result;
}

bool app_jobs_busy(void)
{
	xSemaphoreTake(lock, portMAX_DELAY); bool busy = active >= 0; xSemaphoreGive(lock); return busy;
}

bool app_job_cancel(const char *id) { return cancel_queued(id, "CANCELLED"); }
