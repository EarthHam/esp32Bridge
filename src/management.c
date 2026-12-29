#include "management.h"
#include "board_status.h"
#include "ble_bridge.h"
#include "app_auth.h"
#include "app_config.h"
#include "app_jobs.h"
#include "network_manager.h"
#include "aioc_usb.h"
#include "cloudsat_bridge.h"
#include "web_assets.h"

#include <stdlib.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_image_format.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static bool registered;
static esp_err_t reply(httpd_req_t *req, cJSON *json, const char *status)
{
	if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NO_MEMORY");
	char *text = cJSON_PrintUnformatted(json); cJSON_Delete(json);
	if (!text) return ESP_ERR_NO_MEM;
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	httpd_resp_set_status(req, status ? status : "200 OK");
	esp_err_t result = httpd_resp_sendstr(req, text); free(text); return result;
}
static esp_err_t failure(httpd_req_t *req, const char *code, const char *status)
{
	cJSON *json = cJSON_CreateObject(); cJSON_AddStringToObject(json, "error", code); return reply(req, json, status);
}
static cJSON *body(httpd_req_t *req)
{
	char type[64];
	if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK || strncmp(type, "application/json", 16) || req->content_len > 16384) return NULL;
	char *text = calloc(1, req->content_len + 1);
	if (!text) return NULL;
	size_t done = 0;
	while (done < req->content_len) {
		int n = httpd_req_recv(req, text + done, req->content_len - done);
		if (n <= 0) { free(text); return NULL; } done += n;
	}
	cJSON *json = cJSON_Parse(text); memset(text, 0, req->content_len); free(text); return json;
}
static esp_err_t page(httpd_req_t *req)
{
	httpd_resp_set_type(req, "text/html; charset=utf-8");
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
	httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
	httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'");
	/* Keep each write below a TCP segment even when BLE shares the heap. */
	for (size_t offset = 0; offset < sizeof(web_assets); ) {
		size_t bytes = sizeof(web_assets) - offset;
		if (bytes > 1400) bytes = 1400;
		esp_err_t result = httpd_resp_send_chunk(req, (const char *)web_assets + offset, bytes);
		if (result != ESP_OK) return result;
		offset += bytes;
	}
	return httpd_resp_send_chunk(req, NULL, 0);
}
static void reboot_task(void *arg) { (void)arg; vTaskDelay(pdMS_TO_TICKS(1800)); esp_restart(); }
static bool reboot_job(const char *id, void *arg, char *error, size_t capacity)
{
	(void)id; (void)arg;
	cloudsat_prepare_restart(true);
	bool ok = xTaskCreate(reboot_task, "reboot", 2048, NULL, 3, NULL) == pdPASS;
	if (!ok) { cloudsat_prepare_restart(false); snprintf(error, capacity, "NO_MEMORY"); }
	return ok;
}
static bool scan_job(const char *id, void *arg, char *error, size_t capacity)
{
	(void)arg;
	cJSON *scan = network_manager_scan();
	if (!scan) { snprintf(error, capacity, "SCAN_FAILED"); return false; }
	app_job_result(id, scan); return true;
}
static bool network_job(const char *id, void *arg, char *error, size_t capacity)
{
	app_job_progress(id, 15, "connecting");
	bool ok = network_manager_apply(arg, error, capacity);
	if (ok) app_job_result(id, network_manager_status());
	return ok;
}
static bool validate_device(cJSON *json, char *error, size_t capacity)
{
	app_device_t profile;
	if (!app_config_candidate(json, &profile, error, capacity)) return false;
	cJSON *plan = aioc_usb_plan_profile(&profile);
	bool ok = plan && cJSON_IsTrue(cJSON_GetObjectItem(plan, "allowed"));
	if (!ok) snprintf(error, capacity, "%s", app_json_string(plan, "error", "NO_MEMORY"));
	cJSON_Delete(plan);
	return ok;
}
static bool save_job(const char *id, void *arg, char *error, size_t capacity)
{
	bool ok = validate_device(arg, error, capacity) && app_config_save(arg, error, capacity);
	if (ok) app_job_result(id, app_config_read(true));
	return ok;
}
static void delete_json(void *arg) { cJSON_Delete(arg); }
static esp_err_t start_job(httpd_req_t *req, const char *type, bool maintenance, app_job_function_t function, void *arg, void (*dispose)(void *))
{
	char id[17];
	if (!app_job_reserve(type, maintenance, id)) { if (dispose) dispose(arg); return failure(req, "BUSY", "409 Conflict"); }
	if (!app_job_submit(id, function, arg, dispose)) {
		if (dispose) dispose(arg);
		app_job_fail(id, "QUEUE_FAILED"); return failure(req, "QUEUE_FAILED", "503 Service Unavailable");
	}
	cJSON *json = cJSON_CreateObject(); cJSON_AddStringToObject(json, "jobId", id); return reply(req, json, "202 Accepted");
}

typedef struct { httpd_req_t *request; bool replied; } upload_t;
static void dispose_upload(void *arg)
{
	upload_t *upload = arg;
	if (!upload->replied) failure(upload->request, "UPLOAD_ABORTED", "503 Service Unavailable");
	httpd_req_async_handler_complete(upload->request); free(upload);
}
static bool ota_job(const char *id, void *arg, char *error, size_t capacity)
{
	upload_t *upload = arg; httpd_req_t *req = upload->request;
	const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
	esp_ota_handle_t handle = 0;
	bool ok = target && req->content_len > sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t) && req->content_len <= target->size;
	uint8_t *buffer = malloc(4096); size_t total = 0; bool begun = false;
	if (!buffer) ok = false;
	while (ok && total < req->content_len) {
		size_t wanted = req->content_len - total; if (wanted > 4096) wanted = 4096;
		/* Keep enough of the first segment to validate the signed application metadata. */
		size_t got = 0;
		while (got < wanted) { int n = httpd_req_recv(req, (char *)buffer + got, wanted - got); if (n <= 0) { ok = false; break; } got += n; }
		if (!ok) break;
		if (!total) {
			const esp_image_header_t *header = (const void *)buffer;
			const esp_app_desc_t *desc = (const void *)(buffer + sizeof(*header) + sizeof(esp_image_segment_header_t));
			ok = header->magic == ESP_IMAGE_HEADER_MAGIC && header->chip_id == ESP_CHIP_ID_ESP32S3 && desc->magic_word == ESP_APP_DESC_MAGIC_WORD &&
				!strncmp(desc->version, APP_LAYOUT_ID ".", strlen(APP_LAYOUT_ID) + 1) && !strncmp(desc->project_name, "cloudsat_aioc_validation", sizeof(desc->project_name));
			if (!ok) { snprintf(error, capacity, "FIRMWARE_TARGET_OR_LAYOUT_INVALID"); break; }
			ok = esp_ota_begin(target, req->content_len, &handle) == ESP_OK; begun = ok;
		}
		if (ok) ok = esp_ota_write(handle, buffer, got) == ESP_OK;
		total += got; app_job_progress(id, (unsigned)(total * 90 / req->content_len), "uploading");
	}
	free(buffer);
	if (ok) { app_job_progress(id, 95, "verifying-signature"); ok = esp_ota_end(handle) == ESP_OK; begun = false; }
	if (begun) esp_ota_abort(handle);
	if (ok) ok = esp_ota_set_boot_partition(target) == ESP_OK;
	if (!ok && !error[0]) snprintf(error, capacity, "UPLOAD_OR_SIGNATURE_INVALID");
	if (ok) ok = reboot_job(id, NULL, error, capacity);
	if (ok) { cJSON *json = cJSON_CreateObject(); cJSON_AddBoolToObject(json, "rebooting", true); reply(req, json, "202 Accepted"); }
	else failure(req, error, "400 Bad Request");
	upload->replied = true; return ok;
}
typedef struct { httpd_req_t *request; cJSON *json; bool setup; } login_t;
static atomic_bool authenticating;
static void login_task(void *arg)
{
	login_t *login = arg; httpd_req_t *req = login->request;
	const char *password = app_json_string(login->json, "password", "");
	bool ok = !login->setup || app_auth_setup(password);
	char token[65], csrf[65], cookie[160];
	ok = ok && app_auth_login(password, token, csrf); cJSON_Delete(login->json);
	if (ok) {
		snprintf(cookie, sizeof(cookie), "session=%s; HttpOnly; SameSite=Strict; Path=/", token);
		httpd_resp_set_hdr(req, "Set-Cookie", cookie);
		cJSON *json = cJSON_CreateObject(); cJSON_AddStringToObject(json, "csrf", csrf); reply(req, json, NULL);
	} else failure(req, "AUTH_FAILED", "401 Unauthorized");
	httpd_req_async_handler_complete(req); free(login); atomic_store(&authenticating, false); vTaskDelete(NULL);
}

static esp_err_t api(httpd_req_t *req)
{
	char path[sizeof(req->uri)]; snprintf(path, sizeof(path), "%s", req->uri); char *query = strchr(path, '?'); if (query) *query = 0;
	bool write = req->method != HTTP_GET;
	if (!strcmp(path, "/api/auth/status") && !write) {
		char csrf[65]; bool authenticated = app_auth_csrf(req, csrf);
		cJSON *json = cJSON_CreateObject(); cJSON_AddBoolToObject(json, "initialized", app_auth_initialized());
		cJSON_AddBoolToObject(json, "authenticated", authenticated); if (authenticated) cJSON_AddStringToObject(json, "csrf", csrf);
		return reply(req, json, NULL);
	}
	if ((!strcmp(path, "/api/auth/setup") || !strcmp(path, "/api/auth/login")) && req->method == HTTP_POST) {
		if (!app_auth_origin(req)) return failure(req, "ORIGIN_INVALID", "403 Forbidden");
		bool setup = !strcmp(path, "/api/auth/setup");
		if (setup && app_auth_initialized()) return failure(req, "ALREADY_INITIALIZED", "409 Conflict");
		if (setup && !network_manager_setup_socket(httpd_req_to_sockfd(req))) return failure(req, "SETUP_AP_REQUIRED", "403 Forbidden");
		cJSON *json = body(req); if (!json) return failure(req, "INVALID_JSON", "400 Bad Request");
		if (setup) {
			const char *password = app_json_string(json, "password", "");
			size_t length = strlen(password);
			if (length < 8 || length > 96 || !strcmp(password, SETUP_AP_PASSWORD)) {
				cJSON_Delete(json); return failure(req, "INVALID_ADMIN_PASSWORD", "400 Bad Request");
			}
		}
		if (atomic_exchange(&authenticating, true)) { cJSON_Delete(json); return failure(req, "BUSY", "503 Service Unavailable"); }
		login_t *login = calloc(1, sizeof(*login));
		if (!login) { cJSON_Delete(json); atomic_store(&authenticating, false); return failure(req, "NO_MEMORY", "503 Service Unavailable"); }
		login->json = json; login->setup = setup;
		if (httpd_req_async_handler_begin(req, &login->request) != ESP_OK) { cJSON_Delete(json); free(login); atomic_store(&authenticating, false); return ESP_FAIL; }
		if (xTaskCreate(login_task, "admin_login", 6144, login, 3, NULL) != pdPASS) {
			failure(login->request, "NO_MEMORY", "503 Service Unavailable"); httpd_req_async_handler_complete(login->request);
			cJSON_Delete(json); free(login); atomic_store(&authenticating, false);
		}
		return ESP_OK;
	}
	if (!app_auth_check(req, write)) return failure(req, "AUTH_REQUIRED", "401 Unauthorized");
	if (req->method == HTTP_GET) {
		if (!strcmp(path, "/api/config")) return reply(req, app_config_read(true), NULL);
		if (!strcmp(path, "/api/devices")) return reply(req, aioc_usb_devices(), NULL);
		if (!strcmp(path, "/api/status")) {
			cJSON *json = cloudsat_status(); app_device_t profile; app_config_device(&profile);
			cJSON_AddItemToObject(json, "ble", ble_bridge_status());
			cJSON_AddItemToObject(json, "network", network_manager_status()); cJSON_AddStringToObject(json, "version", esp_app_get_description()->version);
			cJSON_AddStringToObject(json, "layout", APP_LAYOUT_ID);
			cJSON_AddItemToObject(json, "resources", aioc_usb_plan_profile(&profile));
			cJSON_AddNumberToObject(json, "minimumHeap", esp_get_minimum_free_heap_size()); cJSON_AddNumberToObject(json, "uptime", esp_timer_get_time() / 1000000);
			esp_ota_img_states_t ota_state;
			cJSON_AddStringToObject(json, "otaState", esp_ota_get_state_partition(esp_ota_get_running_partition(), &ota_state) == ESP_OK ? (ota_state == ESP_OTA_IMG_VALID ? "valid" : ota_state == ESP_OTA_IMG_PENDING_VERIFY ? "pending" : "other") : "factory");
			cJSON_AddStringToObject(json, "partition", esp_ota_get_running_partition()->label); return reply(req, json, NULL);
		}
		if (!strncmp(path, "/api/jobs/", 10)) { cJSON *job = app_job_read(path + 10); return job ? reply(req, job, NULL) : failure(req, "JOB_NOT_FOUND", "404 Not Found"); }
		return failure(req, "NOT_FOUND", "404 Not Found");
	}
	if (!strcmp(path, "/api/ota/upload") && req->method == HTTP_POST) {
		char params[96], id[17];
		if (httpd_req_get_url_query_str(req, params, sizeof(params)) != ESP_OK || httpd_query_key_value(params, "id", id, sizeof(id)) != ESP_OK) return failure(req, "UPLOAD_ID_REQUIRED", "400 Bad Request");
		cJSON *job = app_job_read(id);
		bool valid = job && !strcmp(app_json_string(job, "type", ""), "ota") && !strcmp(app_json_string(job, "state", ""), "queued"); cJSON_Delete(job);
		const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
		if (!valid) return failure(req, "UPLOAD_INVALID", "400 Bad Request");
		if (!target || req->content_len > target->size || req->content_len < 4096) {
			app_job_fail(id, "UPLOAD_INVALID"); return failure(req, "UPLOAD_INVALID", "400 Bad Request");
		}
		upload_t *upload = calloc(1, sizeof(*upload));
		if (!upload) { app_job_fail(id, "NO_MEMORY"); return failure(req, "NO_MEMORY", "503 Service Unavailable"); }
		if (httpd_req_async_handler_begin(req, &upload->request) != ESP_OK) { free(upload); app_job_fail(id, "UPLOAD_ABORTED"); return ESP_FAIL; }
		if (!app_job_submit(id, ota_job, upload, dispose_upload)) { dispose_upload(upload); app_job_fail(id, "QUEUE_FAILED"); }
		return ESP_OK;
	}
	if (req->content_len > 16384) return failure(req, "CONFIG_TOO_LARGE", "413 Payload Too Large");
	cJSON *json = body(req); if (!json) return failure(req, "INVALID_JSON", "400 Bad Request");
	char error[96] = {0};
	if (!strcmp(path, "/api/ble") && req->method == HTTP_POST) {
		cJSON *result = cJSON_CreateObject();
		const char *reason = !result ? "NO_MEMORY" : app_jobs_busy() || cloudsat_in_maintenance() ? "BUSY" :
			ble_bridge_command(app_json_string(json, "action", ""));
		cJSON_Delete(json);
		if (reason) { cJSON_Delete(result); return failure(req, reason, "409 Conflict"); }
		return reply(req, result, NULL);
	}
	if (!strcmp(path, "/api/auth/logout")) {
		app_auth_logout(req); httpd_resp_set_hdr(req, "Set-Cookie", "session=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0"); cJSON_Delete(json); return reply(req, cJSON_CreateObject(), NULL);
	}
	if (!strcmp(path, "/api/config") && req->method == HTTP_PUT) {
		if (app_jobs_busy()) { cJSON_Delete(json); return failure(req, "BUSY", "409 Conflict"); }
		if (!validate_device(json, error, sizeof(error))) { cJSON_Delete(json); return failure(req, error, "400 Bad Request"); }
		return start_job(req, "config", true, save_job, json, delete_json);
	}
	if (!strcmp(path, "/api/network/apply")) return start_job(req, "network", true, network_job, json, delete_json);
	double requested_size = cJSON_GetNumberValue(cJSON_GetObjectItem(json, "size"));
	cJSON_Delete(json);
	if (!strcmp(path, "/api/network/scan")) {
		if (cloudsat_any_connected()) return failure(req, "STOP_FORWARDING_TO_SCAN", "409 Conflict");
		return start_job(req, "scan", false, scan_job, NULL, NULL);
	}
	if (!strcmp(path, "/api/network/setup")) { network_manager_open_setup(); return reply(req, cJSON_CreateObject(), NULL); }
	if (!strcmp(path, "/api/system/reboot")) return start_job(req, "reboot", true, reboot_job, NULL, NULL);
	if (!strcmp(path, "/api/ota/prepare")) {
		if (!(requested_size >= 4096 && requested_size <= 0x200000 && requested_size == (size_t)requested_size)) return failure(req, "UPLOAD_INVALID", "400 Bad Request");
		char id[17]; if (!app_job_reserve("ota", true, id)) return failure(req, "BUSY", "409 Conflict");
		cJSON *result = cJSON_CreateObject(); cJSON_AddStringToObject(result, "jobId", id); cJSON_AddNumberToObject(result, "maxSize", 0x200000); return reply(req, result, "202 Accepted");
	}
	char id[33], action[16];
	if (sscanf(path, "/api/jobs/%32[^/]/%15s", id, action) == 2 && !strcmp(action, "cancel")) return app_job_cancel(id) ? reply(req, cJSON_CreateObject(), NULL) : failure(req, "BUSY", "409 Conflict");
	return failure(req, "NOT_FOUND", "404 Not Found");
}

esp_err_t management_register(httpd_handle_t server)
{
	const httpd_uri_t routes[] = {
		{.uri = "/", .method = HTTP_GET, .handler = page},
		{.uri = "/api/*", .method = HTTP_GET, .handler = api},
		{.uri = "/api/*", .method = HTTP_POST, .handler = api},
		{.uri = "/api/*", .method = HTTP_PUT, .handler = api}
	};
	for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) { esp_err_t result = httpd_register_uri_handler(server, &routes[i]); if (result != ESP_OK) return result; }
	registered = true; return ESP_OK;
}
static void boot_check(void *arg)
{
	(void)arg; vTaskDelay(pdMS_TO_TICKS(10000));
	app_device_t profile;
	esp_ota_img_states_t state;
	if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
		#ifdef APP_TEST_BOOT_FAILURE
		esp_restart(); /* Signed test fixture: boot again without confirming the pending image. */
#endif
		if (registered && app_config_device(&profile) && aioc_usb_self_test() && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) cloudsat_set_boot_pending(false);
		else { board_status_boot_error(); esp_ota_mark_app_invalid_rollback_and_reboot(); }
	}
	vTaskDelete(NULL);
}
void management_boot_check(void)
{
	esp_ota_img_states_t state;
	bool pending = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
	cloudsat_set_boot_pending(pending);
	if (xTaskCreate(boot_check, "boot_check", 3072, NULL, 3, NULL) != pdPASS && pending) {
		board_status_boot_error(); esp_ota_mark_app_invalid_rollback_and_reboot();
	}
}
