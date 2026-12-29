#pragma once

#include "esp_netif.h"
#include "network_settings.h"

/* DHCP can be enabled before association; apply static settings once connected. */
esp_err_t network_address_apply(esp_netif_t *station, const app_network_t *network);
