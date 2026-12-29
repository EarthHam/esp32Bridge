#include "board_patterns.h"
#include <assert.h>
#include <stdio.h>

static void check_button(uint32_t start)
{
	boot_button_t b = {0};
	assert(!boot_button_update(&b, true, false, start));
	assert(!boot_button_update(&b, true, false, start + 8000) && !b.ready);
	assert(!boot_button_update(&b, false, false, start + 8100));
	assert(!boot_button_update(&b, false, false, start + 8130));
	uint32_t t = start + 8200;
	assert(!boot_button_update(&b, true, false, t));
	assert(!boot_button_update(&b, true, false, t + 30));
	assert(!boot_button_update(&b, false, false, t + 2999));
	assert(!boot_button_update(&b, false, false, t + 3030) && !b.ready);
	t += 3100;
	assert(!boot_button_update(&b, true, false, t));
	assert(!boot_button_update(&b, true, false, t + 30));
	assert(!boot_button_update(&b, true, false, t + 2999) && !b.ready);
	assert(!boot_button_update(&b, true, false, t + 3000) && b.ready);
	assert(!boot_button_update(&b, true, false, t + 8000) && b.ready);
	assert(!boot_button_update(&b, false, false, t + 8100));
	assert(!boot_button_update(&b, true, false, t + 8110));
	assert(!boot_button_update(&b, false, false, t + 8120));
	assert(boot_button_update(&b, false, false, t + 8150) && !b.ready);
	assert(!boot_button_update(&b, false, false, t + 8200));
	t += 8300;
	assert(!boot_button_update(&b, true, false, t));
	assert(!boot_button_update(&b, true, false, t + 3000) && b.ready);
	assert(!boot_button_update(&b, true, true, t + 3010) && !b.ready);
	assert(!boot_button_update(&b, true, false, t + 9000) && !b.ready);
	assert(!boot_button_update(&b, false, false, t + 9010));
	assert(!boot_button_update(&b, false, false, t + 9040));
	t += 9100;
	assert(!boot_button_update(&b, true, false, t));
	assert(!boot_button_update(&b, true, false, t + 100));
	assert(!boot_button_update(&b, false, false, t + 3000) && b.ready);
	assert(boot_button_update(&b, false, false, t + 3030));
}

int main(void)
{
	check_button(0); check_button(UINT32_MAX - 9000);
	board_state_t state = {.wifi = WIFI_INDICATOR_HOTSPOT};
	assert(board_select_light(state) == LIGHT_SETUP);
	state.initialized = true;
	assert(board_select_light(state) == LIGHT_HOTSPOT);
	state.wifi = WIFI_INDICATOR_CONNECTING;
	assert(board_select_light(state) == LIGHT_CONNECTING);
	state.wifi = WIFI_INDICATOR_ONLINE;
	assert(board_select_light(state) == LIGHT_ONLINE);
	state.advertising = true;
	assert(board_select_light(state) == LIGHT_ONLINE_BLE);
	state.wifi = WIFI_INDICATOR_HOTSPOT;
	assert(board_select_light(state) == LIGHT_ADVERTISING);
	state.wifi = WIFI_INDICATOR_OFF;
	assert(board_select_light(state) == LIGHT_ADVERTISING);
	state.initialized = false;
	assert(board_select_light(state) == LIGHT_SETUP);
	state.initialized = true;
	state.wifi_session = true;
	assert(board_select_light(state) == LIGHT_WIFI_SESSION);
	state.ble_session = true;
	assert(board_select_light(state) == LIGHT_BLE_SESSION);
	state.error = true;
	assert(board_select_light(state) == LIGHT_ERROR);
	state.reset_ready = true;
	assert(board_select_light(state) == LIGHT_RESET);
	state.ota = true;
	assert(board_select_light(state) == LIGHT_OTA);
	assert(board_light_rgb(LIGHT_RESET, 10000) == 0x200000);
	unsigned pulses[LIGHT_RESET + 1] = {0};
	for (board_light_t light = LIGHT_SETUP; light <= LIGHT_ERROR; light++) {
		uint32_t previous = 0;
		for (unsigned t = 0; t < 4000; t++) {
			uint32_t rgb = board_light_rgb(light, t);
			if (rgb && !previous) pulses[light]++;
			previous = rgb;
		}
	}
	assert(pulses[LIGHT_SETUP] == 4 && pulses[LIGHT_HOTSPOT] == 2);
	assert(pulses[LIGHT_CONNECTING] == 8 && pulses[LIGHT_OTA] == 2);
	assert(pulses[LIGHT_ERROR] == 3 && pulses[LIGHT_ADVERTISING] == 1);
	assert(board_light_rgb(LIGHT_SETUP, 0) == 0x001818 && board_light_rgb(LIGHT_HOTSPOT, 0) == 0x181800);
	assert(board_light_rgb(LIGHT_ONLINE_BLE, 0) == 0x18 && board_light_rgb(LIGHT_ONLINE_BLE, 3200) == 0x600);
	assert(board_light_rgb(LIGHT_WIFI_SESSION, 0) < board_light_rgb(LIGHT_WIFI_SESSION, 1000));
	assert(board_light_rgb(LIGHT_BLE_SESSION, 0) == board_light_rgb(LIGHT_BLE_SESSION, 2000));
	puts("PASS: GPIO48 patterns, priority, BOOT debounce, 3 s boundary, release, OTA lock and timer wrap");
}
