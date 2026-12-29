#include "factory_reset.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* One flash value per namespace. A handle's pending value is lost on close
 * unless committed. Reject writes outside the dedicated app partition. */
enum { CONFIG, BLE, BONDS, SECURITY, RECOVERY, OTHER, COUNT };
static const char *names[] = {"config", "ble", "nimble_bond", "security", "recovery", "preserved"};
static bool stored[COUNT], pending[COUNT], fail_next_write;
static int fail_commit = -1;

esp_err_t nvs_flash_init_partition(const char *name)
{
	assert(!strcmp(name, "app_cfg")); return ESP_OK;
}

esp_err_t nvs_open_from_partition(const char *part, const char *name, int mode, nvs_handle_t *out)
{
	assert(!strcmp(part, "app_cfg"));
	for (unsigned i = 0; i < COUNT; i++) {
		if (strcmp(name, names[i])) continue;
		if (mode == NVS_READONLY && !stored[i]) return ESP_ERR_NVS_NOT_FOUND;
		*out = (int)i; pending[i] = stored[i]; return ESP_OK;
	}
	return ESP_FAIL;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
	assert(h == RECOVERY && !strcmp(key, "pending") && value == 1);
	if (fail_next_write) { fail_next_write = false; return ESP_FAIL; }
	pending[h] = true; return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
	assert(h == RECOVERY && !strcmp(key, "pending"));
	if (!stored[h]) return ESP_ERR_NVS_NOT_FOUND;
	*out = 1; return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t h)
{
	assert(h != OTHER); pending[h] = false; return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
	if (h == fail_commit) { fail_commit = -1; return ESP_FAIL; }
	stored[h] = pending[h]; return ESP_OK;
}
void nvs_close(nvs_handle_t h) { pending[h] = stored[h]; }

int main(void)
{
	for (unsigned i = 0; i < COUNT; i++) stored[i] = i != RECOVERY;
	assert(factory_reset_on_boot() == ESP_OK && stored[SECURITY] && stored[CONFIG]);
	fail_next_write = true;
	assert(factory_reset_schedule() != ESP_OK && !stored[RECOVERY]);
	fail_commit = RECOVERY;
	assert(factory_reset_schedule() != ESP_OK && !stored[RECOVERY]);
	for (int fail = CONFIG; fail <= RECOVERY; fail++) {
		for (unsigned i = 0; i < COUNT; i++) stored[i] = i != RECOVERY;
		assert(factory_reset_schedule() == ESP_OK && stored[RECOVERY] && stored[SECURITY]);
		fail_commit = fail;
		assert(factory_reset_on_boot() != ESP_OK && stored[RECOVERY] && stored[OTHER]);
		assert(factory_reset_on_boot() == ESP_OK);
		for (unsigned i = 0; i < COUNT; i++) assert(stored[i] == (i == OTHER));
		stored[CONFIG] = stored[SECURITY] = true;
		assert(factory_reset_on_boot() == ESP_OK && stored[CONFIG] && stored[SECURITY]);
	}
	puts("PASS: reset persistence, untouched namespaces, write failure and restart at every cleanup boundary");
}
