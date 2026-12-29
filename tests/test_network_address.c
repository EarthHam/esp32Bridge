#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include "network_address.h"

static bool fail_dns;
uint32_t esp_ip4addr_aton(const char *address)
{
	struct in_addr value; assert(inet_pton(AF_INET, address, &value) == 1); return value.s_addr;
}
esp_err_t esp_netif_dhcpc_stop(esp_netif_t *station)
{
	if (!station->dhcp) return ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED;
	station->dhcp = false; return ESP_OK;
}
esp_err_t esp_netif_dhcpc_start(esp_netif_t *station)
{
	if (station->dhcp) return ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED;
	station->dhcp = true;
	memset(&station->info, 0, sizeof(station->info)); memset(station->dns, 0, sizeof(station->dns));
	return ESP_OK;
}
esp_err_t esp_netif_set_ip_info(esp_netif_t *station, const esp_netif_ip_info_t *info)
{
	assert(!station->dhcp); station->info = *info;
	memset(station->dns, 0, sizeof(station->dns)); return ESP_OK;
}
esp_err_t esp_netif_set_dns_info(esp_netif_t *station, esp_netif_dns_type_t type, esp_netif_dns_info_t *dns)
{
	assert(!station->dhcp && dns->ip.type == ESP_IPADDR_TYPE_V4);
	/* Match the SDK's zero-address rejection that caused an OTA boot rollback. */
	assert(dns->ip.u_addr.ip4.addr != 0);
	if (fail_dns) return ESP_FAIL;
	station->dns[type] = dns->ip.u_addr.ip4.addr; return ESP_OK;
}
int main(void)
{
	esp_netif_t station = {0};
	app_network_t automatic = {.ip_mode = "dhcp"};
	app_network_t fixed = {.ip_mode = "static", .ip = "192.168.10.113", .netmask = "255.255.255.0", .gateway = "192.168.10.1", .dns = "192.168.10.1", .dns2 = "1.1.1.1"};
	assert(network_address_apply(&station, &automatic) == ESP_OK && station.dhcp);
	assert(network_address_apply(&station, &fixed) == ESP_OK && !station.dhcp);
	assert(station.info.ip.addr == esp_ip4addr_aton(fixed.ip));
	assert(station.info.netmask.addr == esp_ip4addr_aton(fixed.netmask));
	assert(station.info.gw.addr == esp_ip4addr_aton(fixed.gateway));
	assert(station.dns[0] == esp_ip4addr_aton(fixed.dns) && station.dns[1] == esp_ip4addr_aton(fixed.dns2));
	fixed.dns2[0] = 0;
	assert(network_address_apply(&station, &fixed) == ESP_OK && !station.dhcp && !station.dns[1]);
	assert(network_address_apply(&station, &automatic) == ESP_OK && station.dhcp);
	assert(!station.info.ip.addr && !station.dns[0] && !station.dns[1]);
	fail_dns = true; assert(network_address_apply(&station, &fixed) == ESP_FAIL);
	fail_dns = false; assert(network_address_apply(&station, &automatic) == ESP_OK && station.dhcp && !station.dns[0]);
	assert(network_address_apply(&station, &fixed) == ESP_OK && !station.dhcp);
	puts("PASS: DHCP/static transitions, address application, stale DNS removal and SDK DNS rejection regression");
}
