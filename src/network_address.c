#include "network_address.h"

#include <string.h>

esp_err_t network_address_apply(esp_netif_t *station, const app_network_t *network)
{
	esp_err_t result = esp_netif_dhcpc_stop(station);
	if (result != ESP_OK && result != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return result;
	if (strcmp(network->ip_mode, "static")) {
		result = esp_netif_dhcpc_start(station);
		return result == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED ? ESP_OK : result;
	}
	esp_netif_ip_info_t info = {0};
	info.ip.addr = esp_ip4addr_aton(network->ip);
	info.netmask.addr = esp_ip4addr_aton(network->netmask);
	info.gw.addr = esp_ip4addr_aton(network->gateway);
	result = esp_netif_set_ip_info(station, &info);
	if (result != ESP_OK) return result;
	/* set_ip_info clears main/backup DNS in this SDK. Do not pass zero to
	 * set_dns_info: ESP-IDF 5.5 rejects it, including an omitted backup DNS. */
	for (unsigned i = 0; i < 2; i++) {
		const char *address = i ? network->dns2 : network->dns;
		if (!address[0]) continue;
		esp_netif_dns_info_t dns = {0};
		dns.ip.type = ESP_IPADDR_TYPE_V4;
		dns.ip.u_addr.ip4.addr = esp_ip4addr_aton(address);
		result = esp_netif_set_dns_info(station, i ? ESP_NETIF_DNS_BACKUP : ESP_NETIF_DNS_MAIN, &dns);
		if (result != ESP_OK) return result;
	}
	return ESP_OK;
}
