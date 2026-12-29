#include "app_auth.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/pkcs5.h"
#include "nvs.h"

static nvs_handle_t storage;
static SemaphoreHandle_t lock;
static atomic_bool initialized;
static uint8_t salt[16], password_hash[32];
typedef struct { char token[65], csrf[65]; int64_t expires; } auth_session_t;
static auth_session_t sessions[4];
static int64_t next_login;

void app_random_hex(char *destination, size_t bytes)
{
	for (size_t i = 0; i < bytes; i++) {
		uint8_t value = esp_random();
		destination[2 * i] = "0123456789abcdef"[value >> 4];
		destination[2 * i + 1] = "0123456789abcdef"[value & 15];
	}
	destination[bytes * 2] = 0;
}

static bool equal(const void *left, const void *right, size_t length)
{
	const uint8_t *a = left, *b = right;
	unsigned difference = 0;
	for (size_t i = 0; i < length; i++) difference |= a[i] ^ b[i];
	return difference == 0;
}

static bool derive(const char *password, const uint8_t *key_salt, uint8_t output[32])
{
	if (!password || strlen(password) < 8 || strlen(password) > 96) return false;
	return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const uint8_t *)password,
		strlen(password), key_salt, 16, 100000, 32, output) == 0;
}

esp_err_t app_auth_init(void)
{
	lock = xSemaphoreCreateMutex();
	if (!lock) return ESP_ERR_NO_MEM;
	esp_err_t result = nvs_open_from_partition("app_cfg", "security", NVS_READWRITE, &storage);
	if (result != ESP_OK) return result;
	uint8_t record[48]; size_t length = sizeof(record);
	result = nvs_get_blob(storage, "admin", record, &length);
	if (result == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
	if (result != ESP_OK) return result;
	if (length != sizeof(record)) return ESP_ERR_INVALID_SIZE;
	memcpy(salt, record, 16); memcpy(password_hash, record + 16, 32);
	initialized = true;
	return ESP_OK;
}

bool app_auth_initialized(void) { return initialized; }

bool app_auth_setup(const char *password)
{
	if (initialized) return false;
	uint8_t record[48]; esp_fill_random(record, 16);
	bool derived = derive(password, record, record + 16), success = false;
	xSemaphoreTake(lock, portMAX_DELAY);
	if (derived && !initialized && nvs_set_blob(storage, "admin", record, sizeof(record)) == ESP_OK && nvs_commit(storage) == ESP_OK) {
		memcpy(salt, record, 16); memcpy(password_hash, record + 16, 32);
		initialized = true;
		success = true;
	}
	xSemaphoreGive(lock); memset(record, 0, sizeof(record)); return success;
}

bool app_auth_login(const char *password, char token[65], char csrf[65])
{
	uint8_t key_salt[16], expected[32], derived[32];
	xSemaphoreTake(lock, portMAX_DELAY);
	bool allowed = initialized && esp_timer_get_time() >= next_login;
	memcpy(key_salt, salt, 16); memcpy(expected, password_hash, 32);
	xSemaphoreGive(lock);
	if (!allowed) return false;
	bool valid = derive(password, key_salt, derived) && equal(derived, expected, 32), success = false;
	xSemaphoreTake(lock, portMAX_DELAY);
	if (valid && initialized && equal(salt, key_salt, 16) && equal(password_hash, expected, 32) && esp_timer_get_time() >= next_login) {
		unsigned slot = 0;
		for (unsigned i = 0; i < 4; i++) if (sessions[i].expires < sessions[slot].expires) slot = i;
		app_random_hex(sessions[slot].token, 32); app_random_hex(sessions[slot].csrf, 32);
		sessions[slot].expires = esp_timer_get_time() + 1800000000LL;
		strcpy(token, sessions[slot].token); strcpy(csrf, sessions[slot].csrf); success = true;
	} else next_login = esp_timer_get_time() + 2000000;
	xSemaphoreGive(lock);
	memset(derived, 0, sizeof(derived)); memset(expected, 0, sizeof(expected)); return success;
}

bool app_auth_origin(httpd_req_t *request)
{
	char host[128], origin[160], expected[144];
	if (httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) != ESP_OK || strchr(host, '/') || strchr(host, '@')) return false;
	/* Requests from the embedded UI are same-origin; JSON-only endpoints reject cross-origin writes. */
	if (!httpd_req_get_hdr_value_len(request, "Origin")) return true;
	if (httpd_req_get_hdr_value_str(request, "Origin", origin, sizeof(origin)) != ESP_OK) return false;
	snprintf(expected, sizeof(expected), "http://%s", host);
	return !strcmp(expected, origin);
}

static int find_session(httpd_req_t *request)
{
	char cookie[512];
	if (httpd_req_get_hdr_value_str(request, "Cookie", cookie, sizeof(cookie)) != ESP_OK) return -1;
	char *start = cookie;
	while (start && *start) {
		while (*start == ' ' || *start == ';') start++;
		if (!strncmp(start, "session=", 8)) {
			start += 8;
			size_t length = strcspn(start, "; ");
			if (length != 64) return -1;
			for (unsigned i = 0; i < 4; i++) if (sessions[i].expires > esp_timer_get_time() && equal(start, sessions[i].token, 64)) return i;
			return -1;
		}
		start = strchr(start, ';');
	}
	return -1;
}

bool app_auth_check(httpd_req_t *request, bool write)
{
	if (write && !app_auth_origin(request)) return false;
	xSemaphoreTake(lock, portMAX_DELAY);
	int slot = find_session(request);
	bool success = slot >= 0;
	if (success && write) {
		char csrf[65];
		success = httpd_req_get_hdr_value_str(request, "X-CSRF-Token", csrf, sizeof(csrf)) == ESP_OK && strlen(csrf) == 64 && equal(csrf, sessions[slot].csrf, 64);
	}
	if (success) sessions[slot].expires = esp_timer_get_time() + 1800000000LL;
	xSemaphoreGive(lock);
	return success;
}

void app_auth_logout(httpd_req_t *request)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	int slot = find_session(request);
	if (slot >= 0) memset(&sessions[slot], 0, sizeof(sessions[slot]));
	xSemaphoreGive(lock);
}

bool app_auth_csrf(httpd_req_t *request, char csrf[65])
{
	xSemaphoreTake(lock, portMAX_DELAY);
	int slot = find_session(request);
	if (slot >= 0) strcpy(csrf, sessions[slot].csrf);
	xSemaphoreGive(lock); return slot >= 0;
}
