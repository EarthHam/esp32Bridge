#include "app_jobs.h"
#include "board_status.h"
#include "factory_reset.h"
#include "cloudsat_bridge.h"
#include "esp_system.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static bool pending_boot, restarting, maintenance, queued, fail_queue, fail_reset;
static unsigned errors, reset_requests;
static int64_t clock_us;
static size_t queue_item_size;
static unsigned char queue_item[256];
static void (*job_worker)(void *);
static jmp_buf worker_done, restarted;

int64_t esp_timer_get_time(void) { return clock_us; }
bool cloudsat_boot_pending(void) { return pending_boot; }
bool cloudsat_restarting(void) { return restarting; }
void cloudsat_prepare_restart(bool value) { restarting = value; }
void cloudsat_set_maintenance(bool value) { maintenance = value; }
bool cloudsat_suspend(void) { return true; }
void board_status_error(void) { errors++; }
esp_err_t factory_reset_schedule(void)
{
	reset_requests++; return fail_reset ? ESP_FAIL : ESP_OK;
}
_Noreturn void esp_restart(void) { longjmp(restarted, 1); }
void app_random_hex(char *out, size_t bytes)
{
	static unsigned sequence;
	assert(bytes == 8);
	snprintf(out, bytes * 2 + 1, "%016x", ++sequence);
}
QueueHandle_t xQueueCreate(unsigned length, size_t item_size)
{
	assert(length == 1 && item_size <= sizeof(queue_item));
	queue_item_size = item_size; return queue_item;
}
int xQueueSend(QueueHandle_t queue, const void *item, unsigned ticks)
{
	(void)queue; (void)ticks;
	if (fail_queue || queued) return 0;
	memcpy(queue_item, item, queue_item_size); queued = true; return pdPASS;
}
int xQueueReceive(QueueHandle_t queue, void *item, unsigned ticks)
{
	(void)queue; (void)ticks;
	if (!queued) longjmp(worker_done, 1);
	memcpy(item, queue_item, queue_item_size); queued = false; return pdPASS;
}
int xTaskCreate(void (*function)(void *), const char *name, unsigned stack_size, void *argument, unsigned priority, void *handle)
{
	(void)name; (void)stack_size; (void)argument; (void)priority; (void)handle;
	job_worker = function; return pdPASS;
}
void vTaskDelay(unsigned ticks) { clock_us += (int64_t)ticks * 1000; }

static bool fail_upload(const char *id, void *arg, char *error, size_t capacity)
{
	(void)id; (void)arg;
	snprintf(error, capacity, "INVALID_IMAGE"); return false;
}
static void run_job(void)
{
	if (!setjmp(worker_done)) job_worker(NULL);
}

int main(void)
{
	assert(app_jobs_init() == ESP_OK);
	char id[17], other[17];
	unsigned epoch = app_jobs_ota_epoch();
	assert(!(epoch & 1));
	pending_boot = true;
	assert(app_jobs_factory_reset(epoch) == ESP_ERR_INVALID_STATE);
	assert(!app_job_reserve("ota", true, id));
	pending_boot = false;
	assert(app_job_reserve("ota", true, id) && maintenance);
	assert(app_jobs_factory_reset(epoch) == ESP_ERR_INVALID_STATE && reset_requests == 0);
	assert(app_jobs_ota_epoch() == epoch + 1);
	assert(app_job_cancel(id) && !maintenance);
	assert(!app_job_cancel(id) && app_jobs_ota_epoch() == epoch + 2);
	/* An OTA that started and ended between button samples invalidates the old hold. */
	assert(app_jobs_factory_reset(epoch) == ESP_ERR_INVALID_STATE && reset_requests == 0);

	assert(app_job_reserve("ota", true, id));
	fail_queue = true;
	assert(!app_job_submit(id, fail_upload, NULL, NULL));
	app_job_fail(id, "QUEUE_FAILED"); fail_queue = false;
	assert(!app_jobs_busy() && !maintenance && errors == 1);
	epoch = app_jobs_ota_epoch();
	app_job_fail(id, "QUEUE_FAILED");
	assert(app_jobs_ota_epoch() == epoch && errors == 1);
	assert(app_job_reserve("ota", true, id));
	assert(app_job_submit(id, fail_upload, NULL, NULL));
	/* A second HTTP upload cannot cancel a submitted OTA or release its guard. */
	app_job_fail(id, "UPLOAD_INVALID");
	assert(!app_job_cancel(id) && app_jobs_busy() && maintenance);
	assert(!app_job_reserve("ota", true, other));
	assert(app_jobs_factory_reset(app_jobs_ota_epoch()) == ESP_ERR_INVALID_STATE);
	run_job();
	assert(!app_jobs_busy() && !maintenance && !(app_jobs_ota_epoch() & 1) && errors == 2);

	fail_reset = true;
	assert(app_jobs_factory_reset(app_jobs_ota_epoch()) == ESP_FAIL);
	assert(reset_requests == 1 && errors == 3 && !restarting);
	fail_reset = false;
	if (!setjmp(restarted)) {
		app_jobs_factory_reset(app_jobs_ota_epoch());
		assert(false);
	}
	assert(reset_requests == 2 && restarting);
	assert(!app_job_reserve("ota", true, id));
	assert(app_jobs_factory_reset(app_jobs_ota_epoch()) == ESP_ERR_INVALID_STATE);
	puts("PASS: OTA reservation/cancel/failure, stale button holds, submitted upload ownership and durable reset before restart");
}
