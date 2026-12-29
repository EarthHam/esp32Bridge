#include <stdio.h>
#include <string.h>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "aioc_usb.h"
#include "ble_bridge.h"
#include "cloudsat_bridge.h"
#include "app_config.h"
#include "app_auth.h"
#include "network_manager.h"
#include "management.h"
#include "factory_reset.h"
#include "board_status.h"

void app_main(void)
{
	ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 2048, 0, 0, NULL, 0));
	uart_vfs_dev_use_driver(UART_NUM_0);
	uart_vfs_dev_port_set_rx_line_endings(UART_NUM_0, ESP_LINE_ENDINGS_LF);
	esp_chip_info_t chip;
	esp_chip_info(&chip);
	uint32_t flash_size = 0;
	esp_flash_get_size(NULL, &flash_size);
	ESP_LOGI("validation", "CloudSat AIOC validation: IDF %s cores=%d flash=%lu heap=%lu",
		esp_get_idf_version(), chip.cores, (unsigned long)flash_size,
		(unsigned long)esp_get_free_heap_size());
	ESP_LOGI("validation", "UART console; OTG is USB Host; PTT stays inactive");
	ESP_LOGI("validation", "Commands: status, capture, duplex, stop, serial-config, help");
	ESP_ERROR_CHECK(board_status_init());
	esp_err_t recovery = factory_reset_on_boot();
	if (recovery != ESP_OK) board_status_boot_error();
	ESP_ERROR_CHECK(recovery);
	ESP_ERROR_CHECK(app_config_init());
	ESP_ERROR_CHECK(app_auth_init());
	aioc_usb_start();
	ESP_ERROR_CHECK(network_manager_init());
	cloudsat_bridge_init();
	management_boot_check();
	ble_bridge_init();
	board_status_enable_controls();
	char line[768];
	size_t length = 0;
	while (true) {
		int ch = getchar();
		if (ch == EOF) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(20)); continue; }
		if (ch == '\r' || ch == '\n') {
			line[length] = 0;
			if (length && !cloudsat_network_command(line) && !aioc_usb_command(line)) ESP_LOGW("validation", "Unknown command");
			length = 0;
		} else if (length + 1 < sizeof(line)) line[length++] = ch;
	}
}
