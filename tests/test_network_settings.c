#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "network_settings.h"

static cJSON *candidate(void)
{
	return cJSON_Parse("{\"ssid\":\"test-wifi\",\"password\":\"test-password\",\"ipMode\":\"static\",\"ip\":\"192.168.10.113\",\"netmask\":\"255.255.255.0\",\"gateway\":\"192.168.10.1\",\"dns\":\"192.168.10.1\",\"dns2\":\"1.1.1.1\"}");
}

static void invalid(const char *key, const char *value)
{
	cJSON *json = candidate();
	cJSON_ReplaceItemInObject(json, key, cJSON_CreateString(value));
	app_network_t network; char error[64] = {0};
	assert(!network_settings_parse(json, NULL, &network, error, sizeof(error)));
	assert(!strcmp(error, "INVALID_STATIC_IP_CONFIG"));
	cJSON_Delete(json);
}

int main(void)
{
	char error[64]; app_network_t network, previous;
	cJSON *json = candidate();
	assert(network_settings_parse(json, NULL, &previous, error, sizeof(error)));
	cJSON *copy = network_settings_json(&previous);
	assert(network_settings_parse(copy, NULL, &network, error, sizeof(error)));
	assert(!memcmp(&previous, &network, sizeof(network))); cJSON_Delete(copy);
	cJSON_DeleteItemFromObject(json, "dns2");
	assert(network_settings_parse(json, NULL, &network, error, sizeof(error)) && !network.dns2[0]);
	cJSON_DeleteItemFromObject(json, "password");
	assert(network_settings_parse(json, &previous, &network, error, sizeof(error)) && !strcmp(network.password, previous.password));
	cJSON_ReplaceItemInObject(json, "ssid", cJSON_CreateString("open-network"));
	assert(network_settings_parse(json, &previous, &network, error, sizeof(error)) && !network.password[0]);
	cJSON_AddStringToObject(json, "password", "");
	assert(network_settings_parse(json, &previous, &network, error, sizeof(error)) && !network.password[0]);
	cJSON_Delete(json);
	const char *ips[] = {"", "192.168.10", "192.168.10.1.2", "192.168.10.256", "192.168.10.-1", "192.168.10.12 ", "0.0.0.0", "0.1.2.3", "127.0.0.1", "224.0.0.1", "255.255.255.255", "192.168.10.0", "192.168.10.255"};
	for (unsigned i = 0; i < sizeof(ips) / sizeof(ips[0]); i++) invalid("ip", ips[i]);
	const char *masks[] = {"0.0.0.0", "255.0.255.0", "255.255.255.255", "255.255.255.254", "255.255.255.256"};
	for (unsigned i = 0; i < sizeof(masks) / sizeof(masks[0]); i++) invalid("netmask", masks[i]);
	invalid("gateway", "192.168.11.1"); invalid("gateway", "192.168.10.113");
	invalid("gateway", "192.168.10.0"); invalid("gateway", "192.168.10.255");
	invalid("dns", ""); invalid("dns", "127.0.0.1"); invalid("dns2", "bad"); invalid("ipMode", "manual");
	invalid("ip", "192.168.010.113"); invalid("dns", "001.1.1.1");
	json = candidate(); cJSON_ReplaceItemInObject(json, "dns", cJSON_CreateNumber(42));
	assert(!network_settings_parse(json, NULL, &network, error, sizeof(error))); cJSON_Delete(json);
	json = cJSON_Parse("{\"ssid\":\"legacy-wifi\",\"password\":\"test-password\"}");
	assert(network_settings_parse(json, NULL, &network, error, sizeof(error)) && !strcmp(network.ip_mode, "dhcp"));
	cJSON_AddStringToObject(json, "ip", "unused-invalid");
	assert(network_settings_parse(json, NULL, &network, error, sizeof(error)) && !network.ip[0]); cJSON_Delete(json);
	puts("PASS: static IPv4 validation, optional DNS, DHCP compatibility and Wi-Fi password retention");
}
