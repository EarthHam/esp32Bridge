#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED 0x5001
#define ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED 0x5002
#define ESP_IPADDR_TYPE_V4 0
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip, netmask, gw; } esp_netif_ip_info_t;
typedef struct { struct { int type; union { esp_ip4_addr_t ip4; } u_addr; } ip; } esp_netif_dns_info_t;
typedef enum { ESP_NETIF_DNS_MAIN, ESP_NETIF_DNS_BACKUP } esp_netif_dns_type_t;
typedef struct { bool dhcp; esp_netif_ip_info_t info; uint32_t dns[2]; } esp_netif_t;
uint32_t esp_ip4addr_aton(const char *address);
esp_err_t esp_netif_dhcpc_stop(esp_netif_t *station);
esp_err_t esp_netif_dhcpc_start(esp_netif_t *station);
esp_err_t esp_netif_set_ip_info(esp_netif_t *station, const esp_netif_ip_info_t *info);
esp_err_t esp_netif_set_dns_info(esp_netif_t *station, esp_netif_dns_type_t type, esp_netif_dns_info_t *dns);
