#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { WIFI_INDICATOR_OFF, WIFI_INDICATOR_HOTSPOT, WIFI_INDICATOR_CONNECTING, WIFI_INDICATOR_ONLINE } wifi_indicator_t;
typedef struct {
	wifi_indicator_t wifi;
	bool initialized, ota, reset_ready, error, wifi_session, ble_session, advertising;
} board_state_t;

typedef enum {
	LIGHT_OFF, LIGHT_SETUP, LIGHT_HOTSPOT, LIGHT_CONNECTING, LIGHT_ONLINE, LIGHT_ONLINE_BLE,
	LIGHT_ADVERTISING, LIGHT_WIFI_SESSION, LIGHT_BLE_SESSION, LIGHT_OTA, LIGHT_ERROR, LIGHT_RESET
} board_light_t;

board_light_t board_select_light(board_state_t state);
uint32_t board_light_rgb(board_light_t light, uint32_t elapsed_ms);

typedef struct {
	bool released, raw_down, ready;
	uint32_t edge_ms, pressed_ms;
	bool holding;
} boot_button_t;

/* Zero-initialize at startup and after an OTA transition. Returns true once on release. */
bool boot_button_update(boot_button_t *button, bool down, bool blocked, uint32_t now_ms);
