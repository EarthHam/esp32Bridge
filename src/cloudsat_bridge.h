#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void cloudsat_bridge_init(void);
bool cloudsat_network_command(const char *line);
void cloudsat_capture_pcm(const uint8_t *data, size_t length);
void cloudsat_reset_capture(void);
void cloudsat_playback_pcm(uint8_t *data, size_t length);
void cloudsat_capture_serial(const uint8_t *data, size_t length);

#include "cJSON.h"
void cloudsat_set_link(bool online);
void cloudsat_set_maintenance(bool value);
bool cloudsat_suspend(void);
bool cloudsat_any_connected(void);
cJSON *cloudsat_status(void);

void cloudsat_prepare_restart(bool value);

void cloudsat_set_boot_pending(bool value);

bool cloudsat_in_maintenance(void);
bool cloudsat_serial_claim(void);
void cloudsat_serial_release(void);
bool cloudsat_audio_connected(void);
bool cloudsat_wifi_session(void);
bool cloudsat_boot_pending(void);
bool cloudsat_restarting(void);
