#include "board_status.h"
#include "board_patterns.h"
#include "app_auth.h"
#include "app_jobs.h"
#include "ble_bridge.h"
#include "cloudsat_bridge.h"
#include "network_manager.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static rmt_channel_handle_t channel;
static rmt_encoder_handle_t encoder;
static atomic_bool error_pending, boot_failed, services_ready;
static void worker(void *argument);

static esp_err_t show_rgb(uint32_t rgb)
{
	/* The single addressable LED takes GRB bytes, most significant bit first.
	 * Each frame ends low; even the fastest update leaves > 300 us to latch. */
	uint8_t grb[3] = {rgb >> 8, rgb >> 16, rgb};
	rmt_transmit_config_t config = {0};
	esp_err_t result = rmt_transmit(channel, encoder, grb, sizeof(grb), &config);
	if (result == ESP_OK) result = rmt_tx_wait_all_done(channel, -1);
	return result;
}

esp_err_t board_status_init(void)
{
	gpio_config_t key = {.pin_bit_mask = 1ULL << GPIO_NUM_0, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
	esp_err_t result = gpio_config(&key);
	if (result != ESP_OK) return result;
	rmt_tx_channel_config_t tx = {.gpio_num = GPIO_NUM_48, .clk_src = RMT_CLK_SRC_DEFAULT,
		.resolution_hz = 10000000, .mem_block_symbols = 48, .trans_queue_depth = 1};
	result = rmt_new_tx_channel(&tx, &channel);
	if (result != ESP_OK) return result;
	rmt_bytes_encoder_config_t bytes = {
		.bit0 = {.level0 = 1, .duration0 = 3, .duration1 = 9},
		.bit1 = {.level0 = 1, .duration0 = 9, .duration1 = 3}, .flags.msb_first = 1};
	result = rmt_new_bytes_encoder(&bytes, &encoder);
	if (result == ESP_OK) result = rmt_enable(channel);
	if (result == ESP_OK) result = show_rgb(0x101010);
	if (result != ESP_OK) return result;
	vTaskDelay(pdMS_TO_TICKS(150));
	result = show_rgb(0);
	if (result != ESP_OK) return result;
	return xTaskCreate(worker, "board_status", 3072, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void board_status_error(void) { error_pending = true; }

void board_status_boot_error(void)
{
	boot_failed = true;
	board_status_error();
	vTaskDelay(pdMS_TO_TICKS(1100));
}

static void worker(void *argument)
{
	(void)argument;
	boot_button_t button = {0};
	unsigned epoch = 0;
	board_light_t previous = LIGHT_OFF;
	uint32_t since = 0, last_rgb = UINT32_MAX;
	bool error = false;
	for (;;) {
		uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
		board_state_t state = {.initialized = true};
		if (services_ready) {
			unsigned current_epoch = app_jobs_ota_epoch();
			bool ota = (current_epoch & 1) || cloudsat_boot_pending();
			bool blocked = ota || boot_failed || epoch != current_epoch || cloudsat_restarting();
			epoch = current_epoch;
			if (boot_button_update(&button, gpio_get_level(GPIO_NUM_0) == 0, blocked, now))
				app_jobs_factory_reset(epoch);
			state = (board_state_t){
				.wifi = network_manager_indicator(), .initialized = app_auth_initialized(),
				.ota = ota && !boot_failed, .reset_ready = button.ready,
				.wifi_session = cloudsat_wifi_session(), .ble_session = ble_bridge_forwarding(),
				.advertising = ble_bridge_advertising()};
		}
		if (previous == LIGHT_ERROR && now - since >= 900) error = false;
		if (atomic_exchange(&error_pending, false)) {
			error = true;
			if (previous == LIGHT_ERROR) since = now;
		}
		state.error = error;
		board_light_t mode = board_select_light(state);
		if (mode != previous) { since = now; previous = mode; }
		uint32_t rgb = board_light_rgb(mode, now - since);
		if (rgb != last_rgb && show_rgb(rgb) == ESP_OK) last_rgb = rgb;
		vTaskDelay(pdMS_TO_TICKS(10));
	}
}

void board_status_enable_controls(void) { services_ready = true; }
