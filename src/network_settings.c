#include "network_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static bool text(const cJSON *json, const char *key, const char *fallback, char *output, size_t capacity)
{
	const cJSON *value = cJSON_GetObjectItemCaseSensitive(json, key);
	if (value && !cJSON_IsString(value)) return false;
	const char *string = value ? value->valuestring : fallback;
	if (strlen(string) >= capacity) return false;
	memcpy(output, string, strlen(string) + 1);
	return true;
}

static bool ipv4(const char *string, uint32_t *address)
{
	uint32_t result = 0;
	for (unsigned i = 0; i < 4; i++) {
		const char *start = string;
		unsigned octet = 0, digits = 0;
		while (*string >= '0' && *string <= '9') {
			octet = octet * 10 + (*string++ - '0');
			if (++digits > 3 || octet > 255) return false;
		}
		if (!digits || (digits > 1 && *start == '0') || (i < 3 ? *string++ != '.' : *string != 0)) return false;
		result = (result << 8) | octet;
	}
	*address = result;
	return true;
}

static bool unicast(uint32_t address)
{
	return (address >> 24) != 0 && (address >> 24) != 127 && (address >> 24) < 224;
}

bool network_settings_parse(const cJSON *json, const app_network_t *previous, app_network_t *network, char *error, size_t capacity)
{
	memset(network, 0, sizeof(*network));
	if (!cJSON_IsObject(json) || !text(json, "ssid", "", network->ssid, sizeof(network->ssid)) || !network->ssid[0]) goto wifi_error;
	const char *saved_password = previous && !strcmp(previous->ssid, network->ssid) ? previous->password : "";
	if (!text(json, "password", saved_password, network->password, sizeof(network->password)) ||
		(network->password[0] && strlen(network->password) < 8)) goto wifi_error;
	if (!text(json, "ipMode", "dhcp", network->ip_mode, sizeof(network->ip_mode))) goto ip_error;
	if (!strcmp(network->ip_mode, "dhcp")) return true;
	if (strcmp(network->ip_mode, "static") ||
		!text(json, "ip", "", network->ip, sizeof(network->ip)) ||
		!text(json, "netmask", "", network->netmask, sizeof(network->netmask)) ||
		!text(json, "gateway", "", network->gateway, sizeof(network->gateway)) ||
		!text(json, "dns", "", network->dns, sizeof(network->dns)) ||
		!text(json, "dns2", "", network->dns2, sizeof(network->dns2))) goto ip_error;
	uint32_t ip, mask, gateway, dns;
	if (!ipv4(network->ip, &ip) || !unicast(ip) || !ipv4(network->netmask, &mask) ||
		!mask || ((uint32_t)(~mask + 1) & ~mask) || (uint32_t)~mask < 3 ||
		!(ip & ~mask) || (ip & ~mask) == (uint32_t)~mask ||
		!ipv4(network->gateway, &gateway) || !unicast(gateway) || gateway == ip ||
		(ip & mask) != (gateway & mask) || !(gateway & ~mask) || (gateway & ~mask) == (uint32_t)~mask ||
		!ipv4(network->dns, &dns) || !unicast(dns) ||
		(network->dns2[0] && (!ipv4(network->dns2, &dns) || !unicast(dns)))) goto ip_error;
	return true;
wifi_error:
	snprintf(error, capacity, "INVALID_WIFI_CONFIG"); return false;
ip_error:
	snprintf(error, capacity, "INVALID_STATIC_IP_CONFIG"); return false;
}

cJSON *network_settings_json(const app_network_t *network)
{
	cJSON *json = cJSON_CreateObject();
	if (!json) return NULL;
	cJSON_AddStringToObject(json, "ssid", network->ssid);
	cJSON_AddStringToObject(json, "password", network->password);
	cJSON_AddStringToObject(json, "ipMode", network->ip_mode);
	cJSON_AddStringToObject(json, "ip", network->ip);
	cJSON_AddStringToObject(json, "netmask", network->netmask);
	cJSON_AddStringToObject(json, "gateway", network->gateway);
	cJSON_AddStringToObject(json, "dns", network->dns);
	cJSON_AddStringToObject(json, "dns2", network->dns2);
	return json;
}
