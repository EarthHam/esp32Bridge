#include "board_patterns.h"

board_light_t board_select_light(board_state_t state)
{
	if (state.ota) return LIGHT_OTA;
	if (state.reset_ready) return LIGHT_RESET;
	if (state.error) return LIGHT_ERROR;
	if (state.ble_session) return LIGHT_BLE_SESSION;
	if (state.wifi_session) return LIGHT_WIFI_SESSION;
	if (!state.initialized) return LIGHT_SETUP;
	switch (state.wifi) {
	case WIFI_INDICATOR_ONLINE: return state.advertising ? LIGHT_ONLINE_BLE : LIGHT_ONLINE;
	case WIFI_INDICATOR_CONNECTING: return LIGHT_CONNECTING;
	case WIFI_INDICATOR_HOTSPOT: return state.advertising ? LIGHT_ADVERTISING : LIGHT_HOTSPOT;
	default: return state.advertising ? LIGHT_ADVERTISING : LIGHT_OFF;
	}
}

uint32_t board_light_rgb(board_light_t light, uint32_t elapsed_ms)
{
	uint32_t phase = elapsed_ms % 2000;
	switch (light) {
	case LIGHT_SETUP: return (phase < 140 || (phase >= 280 && phase < 420)) ? 0x001818 : 0;
	case LIGHT_HOTSPOT: return phase < 300 ? 0x181800 : 0;
	case LIGHT_CONNECTING: return elapsed_ms % 500 < 180 ? 0x001800 : 0;
	case LIGHT_ONLINE: return 0x000600;
	case LIGHT_ONLINE_BLE: return elapsed_ms % 4000 < 160 ? 0x000018 : 0x000600;
	case LIGHT_ADVERTISING: return elapsed_ms % 4000 < 160 ? 0x000018 : 0;
	case LIGHT_WIFI_SESSION:
	case LIGHT_BLE_SESSION: {
		uint32_t ramp = phase < 1000 ? phase : 2000 - phase;
		uint32_t brightness = 2 + ramp * 24 / 1000;
		return light == LIGHT_WIFI_SESSION ? brightness << 8 : brightness;
	}
	case LIGHT_OTA: return phase < 650 ? 0x180018 : 0;
	case LIGHT_ERROR: return elapsed_ms < 900 && elapsed_ms % 300 < 150 ? 0x200000 : 0;
	case LIGHT_RESET: return 0x200000;
	default: return 0;
	}
}

bool boot_button_update(boot_button_t *button, bool down, bool blocked, uint32_t now_ms)
{
	if (blocked) {
		*button = (boot_button_t){.raw_down = down, .edge_ms = now_ms};
		return false;
	}
	if (down != button->raw_down) {
		if (!down && button->holding && now_ms - button->pressed_ms >= 3000) button->ready = true;
		button->raw_down = down;
		button->edge_ms = now_ms;
	}
	if (now_ms - button->edge_ms < 30) return false;
	if (!down) {
		bool execute = button->ready;
		button->released = true;
		button->holding = button->ready = false;
		return execute;
	}
	if (!button->released) return false;
	if (!button->holding) {
		button->holding = true;
		button->pressed_ms = button->edge_ms;
	}
	button->ready = now_ms - button->pressed_ms >= 3000;
	return false;
}
