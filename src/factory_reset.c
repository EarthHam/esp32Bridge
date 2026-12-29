#include "factory_reset.h"
#include "nvs.h"
#include "nvs_flash.h"

esp_err_t factory_reset_schedule(void)
{
	nvs_handle_t handle;
	esp_err_t result = nvs_open_from_partition("app_cfg", "recovery", NVS_READWRITE, &handle);
	if (result != ESP_OK) return result;
	result = nvs_set_u8(handle, "pending", 1);
	if (result == ESP_OK) result = nvs_commit(handle);
	nvs_close(handle);
	return result;
}

esp_err_t factory_reset_on_boot(void)
{
	esp_err_t result = nvs_flash_init_partition("app_cfg");
	if (result != ESP_OK) return result;
	nvs_handle_t marker;
	result = nvs_open_from_partition("app_cfg", "recovery", NVS_READONLY, &marker);
	if (result == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
	if (result != ESP_OK) return result;
	uint8_t pending = 0;
	result = nvs_get_u8(marker, "pending", &pending);
	nvs_close(marker);
	if (result == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
	if (result != ESP_OK || !pending) return result;

	/* Leave the marker until every namespace is committed. Power loss or an
	 * error repeats the cleanup on boot before Wi-Fi, login or BLE can start. */
	const char *names[] = {"config", "ble", "nimble_bond", "security", "recovery"};
	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		nvs_handle_t handle;
		result = nvs_open_from_partition("app_cfg", names[i], NVS_READWRITE, &handle);
		if (result != ESP_OK) return result;
		result = nvs_erase_all(handle);
		if (result == ESP_OK) result = nvs_commit(handle);
		nvs_close(handle);
		if (result != ESP_OK) return result;
	}
	return ESP_OK;
}
