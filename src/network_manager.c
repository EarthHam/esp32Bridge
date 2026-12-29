#include "network_manager.h"
#include "app_auth.h"
#include "app_config.h"
#include "cloudsat_bridge.h"
#include "network_address.h"

#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

static const char *TAG = "network";
static esp_netif_t *station_netif, *access_netif;
static EventGroupHandle_t events;
static esp_timer_handle_t reconnect_timer, close_ap_timer;
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static struct { bool connected, ap; char ip[16], ap_ip[16], ssid[33], ap_ssid[33]; int reason; } state;
static atomic_bool attempting, switching, paused, associating;
static atomic_bool static_address;
static atomic_uint retries;
static char current_ssid[33];
static app_network_t address_settings;

static esp_err_t configure_address(const app_network_t *network)
{
	bool fixed = !strcmp(network->ip_mode, "static");
	/* Clear the previous static address before associating. The connected
	 * handler then writes it to the live interface, including after a retry. */
	app_network_t automatic = {.ip_mode = "dhcp"};
	esp_err_t result = network_address_apply(station_netif, &automatic);
	if (result == ESP_OK) {
		portENTER_CRITICAL(&state_lock);
		address_settings = *network;
		memset(address_settings.password, 0, sizeof(address_settings.password));
		static_address = fixed;
		portEXIT_CRITICAL(&state_lock);
	}
	return result;
}

bool network_manager_pause_wifi(bool value)
{
	if (value == paused) return true;
	if (value) {
		paused = true;
		esp_timer_stop(reconnect_timer);
		esp_timer_stop(close_ap_timer);
		if (esp_wifi_stop() == ESP_OK) { cloudsat_set_link(false); return true; }
		paused = false;
		return false;
	}
	paused = false;
	if (esp_wifi_start() == ESP_OK) return true;
	paused = true;
	return false;
}

void network_manager_open_setup(void)
{
	if (paused && !network_manager_pause_wifi(false)) return;
	if (close_ap_timer) esp_timer_stop(close_ap_timer);
	wifi_mode_t mode;
	if (esp_wifi_get_mode(&mode) == ESP_OK && mode != WIFI_MODE_APSTA) esp_wifi_set_mode(WIFI_MODE_APSTA);
}

static void close_setup(void *arg)
{
	(void)arg;
	portENTER_CRITICAL(&state_lock); bool connected = state.connected; portEXIT_CRITICAL(&state_lock);
	/* Changing APSTA to STA can pause Wi-Fi even for an active STA socket.
	 * Defer this housekeeping transition while either forwarding route is live. */
	if (paused) return;
	if (connected && app_auth_initialized() && !attempting && !switching && !cloudsat_any_connected()) esp_wifi_set_mode(WIFI_MODE_STA);
	else if (connected) esp_timer_start_once(close_ap_timer, 60000000);
}

static esp_err_t connect_station(void)
{
	associating = true;
	esp_err_t result = esp_wifi_connect();
	if (result != ESP_OK) associating = false;
	return result;
}

static void reconnect(void *arg)
{
	(void)arg;
	if (!paused && current_ssid[0] && !attempting && !switching) {
		app_network_t automatic = {.ip_mode = "dhcp"};
		if (!static_address || network_address_apply(station_netif, &automatic) == ESP_OK) connect_station();
		else network_manager_open_setup();
	}
}

static void network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	(void)arg;
	if (base == WIFI_EVENT && (id == WIFI_EVENT_AP_START || id == WIFI_EVENT_AP_STOP)) {
		portENTER_CRITICAL(&state_lock); state.ap = id == WIFI_EVENT_AP_START; portEXIT_CRITICAL(&state_lock);
	}
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
		associating = false;
		portENTER_CRITICAL(&state_lock); state.connected = false; portEXIT_CRITICAL(&state_lock);
	}
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && current_ssid[0]) connect_station();
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED && static_address) {
		/* Match ESP-IDF's static_ip example: update the live interface after association. */
		app_network_t settings;
		portENTER_CRITICAL(&state_lock); settings = address_settings; portEXIT_CRITICAL(&state_lock);
		esp_err_t result = network_address_apply(station_netif, &settings);
		if (result != ESP_OK) {
			ESP_LOGE(TAG, "Static address setup failed: %s", esp_err_to_name(result));
			xEventGroupSetBits(events, 2); network_manager_open_setup(); esp_wifi_disconnect();
		}
	}
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
		associating = false;
		wifi_event_sta_disconnected_t *event = data;
		portENTER_CRITICAL(&state_lock); state.connected = false; state.ip[0] = 0; state.reason = event->reason; portEXIT_CRITICAL(&state_lock);
		if (attempting && !switching) xEventGroupSetBits(events, 2);
		else if (!paused && !switching && current_ssid[0]) {
			retries++;
			if (retries >= 3) network_manager_open_setup();
			esp_timer_stop(reconnect_timer);
			esp_timer_start_once(reconnect_timer, (retries < 4 ? retries * 2 : 10) * 1000000ULL);
		}
	}
	if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		ip_event_got_ip_t *event = data;
		portENTER_CRITICAL(&state_lock);
		bool stale = static_address && event->ip_info.ip.addr != esp_ip4addr_aton(address_settings.ip);
		portEXIT_CRITICAL(&state_lock);
		if (stale) return;
		associating = false;
		char ip[16]; snprintf(ip, sizeof(ip), IPSTR, IP2STR(&event->ip_info.ip));
		portENTER_CRITICAL(&state_lock);
		state.connected = true; state.reason = 0;
		snprintf(state.ip, sizeof(state.ip), "%s", ip);
		snprintf(state.ssid, sizeof(state.ssid), "%s", current_ssid);
		portEXIT_CRITICAL(&state_lock);
		retries = 0;
		esp_timer_stop(close_ap_timer); esp_timer_start_once(close_ap_timer, 60000000);
		/* Move the setup subnet if the user's LAN already uses 192.168.4.0/24. */
		if ((event->ip_info.ip.addr & event->ip_info.netmask.addr) == (esp_ip4addr_aton("192.168.4.1") & event->ip_info.netmask.addr)) {
			esp_netif_ip_info_t ap_info;
			ap_info.ip.addr = esp_ip4addr_aton("192.168.8.1"); ap_info.gw = ap_info.ip; ap_info.netmask.addr = esp_ip4addr_aton("255.255.255.0");
			esp_netif_dhcps_stop(access_netif); esp_netif_set_ip_info(access_netif, &ap_info); esp_netif_dhcps_start(access_netif);
			portENTER_CRITICAL(&state_lock); strcpy(state.ap_ip, "192.168.8.1"); portEXIT_CRITICAL(&state_lock);
		}
		xEventGroupSetBits(events, 1);
		ESP_LOGI(TAG, "NETWORK_READY ip=%s port=18080", ip);
	}
	portENTER_CRITICAL(&state_lock); bool online = state.connected || state.ap; portEXIT_CRITICAL(&state_lock);
	cloudsat_set_link(online && !paused);
}

esp_err_t network_manager_init(void)
{
	events = xEventGroupCreate();
	if (!events) return ESP_ERR_NO_MEM;
	ESP_ERROR_CHECK(esp_netif_init());
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	station_netif = esp_netif_create_default_wifi_sta();
	access_netif = esp_netif_create_default_wifi_ap();
	if (!station_netif || !access_netif) return ESP_ERR_NO_MEM;
	strcpy(state.ap_ip, "192.168.4.1");
	wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT(); init.nvs_enable = 0;
	ESP_ERROR_CHECK(esp_wifi_init(&init));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, network_event, NULL));
	ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, network_event, NULL));
	esp_timer_create_args_t timer = {.callback = reconnect, .name = "wifi_retry"};
	ESP_ERROR_CHECK(esp_timer_create(&timer, &reconnect_timer));
	timer.callback = close_setup; timer.name = "setup_expiry";
	ESP_ERROR_CHECK(esp_timer_create(&timer, &close_ap_timer));
	uint8_t mac[6]; esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
	snprintf(state.ap_ssid, sizeof(state.ap_ssid), "ESP32-AIOC-%02X%02X%02X", mac[3], mac[4], mac[5]);
	wifi_config_t ap = {.ap.password = SETUP_AP_PASSWORD};
	memcpy(ap.ap.ssid, state.ap_ssid, strlen(state.ap_ssid)); ap.ap.ssid_len = strlen(state.ap_ssid);
	ap.ap.channel = 1; ap.ap.max_connection = 4; ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
	ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
	app_network_t saved;
	if (app_config_network(&saved)) {
		wifi_config_t station = {0};
		snprintf(current_ssid, sizeof(current_ssid), "%s", saved.ssid);
		memcpy(station.sta.ssid, saved.ssid, strlen(saved.ssid));
		memcpy(station.sta.password, saved.password, strlen(saved.password));
		ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &station));
		ESP_ERROR_CHECK(configure_address(&saved));
		memset(&station, 0, sizeof(station));
	}
	ESP_ERROR_CHECK(esp_netif_set_hostname(station_netif, "esp32-aioc"));
	ESP_ERROR_CHECK(esp_wifi_start());
	ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
	memset(&saved, 0, sizeof(saved));
	ESP_LOGI(TAG, "SETUP_AP ssid=%s address=http://%s:18080/", state.ap_ssid, state.ap_ip);
	return ESP_OK;
}

wifi_indicator_t network_manager_indicator(void)
{
	if (paused) return WIFI_INDICATOR_OFF;
	portENTER_CRITICAL(&state_lock);
	bool online = state.connected, hotspot = state.ap;
	portEXIT_CRITICAL(&state_lock);
	if (online) return WIFI_INDICATOR_ONLINE;
	if (attempting || associating || (retries && !hotspot)) return WIFI_INDICATOR_CONNECTING;
	return hotspot ? WIFI_INDICATOR_HOTSPOT : WIFI_INDICATOR_OFF;
}

cJSON *network_manager_status(void)
{
	cJSON *json = cJSON_CreateObject();
	if (!json) return NULL;
	portENTER_CRITICAL(&state_lock);
	bool connected = state.connected, ap = state.ap; int reason = state.reason;
	char ip[16], ap_ip[16], ssid[33], ap_ssid[33];
	strcpy(ip, state.ip); strcpy(ap_ip, state.ap_ip); strcpy(ssid, state.ssid); strcpy(ap_ssid, state.ap_ssid);
	portEXIT_CRITICAL(&state_lock);
	cJSON_AddBoolToObject(json, "connected", connected); cJSON_AddBoolToObject(json, "apEnabled", ap);
	cJSON_AddStringToObject(json, "ip", ip); cJSON_AddStringToObject(json, "apIp", ap_ip);
	cJSON_AddStringToObject(json, "ssid", ssid); cJSON_AddStringToObject(json, "apSsid", ap_ssid);
	cJSON_AddNumberToObject(json, "reason", reason);
	cJSON_AddStringToObject(json, "ipMode", static_address ? "static" : "dhcp");
	if (connected) {
		esp_netif_ip_info_t info;
		if (esp_netif_get_ip_info(station_netif, &info) == ESP_OK) {
			char address[16];
			snprintf(address, sizeof(address), IPSTR, IP2STR(&info.netmask)); cJSON_AddStringToObject(json, "netmask", address);
			snprintf(address, sizeof(address), IPSTR, IP2STR(&info.gw)); cJSON_AddStringToObject(json, "gateway", address);
		}
		for (unsigned i = 0; i < 2; i++) {
			esp_netif_dns_info_t dns;
			if (esp_netif_get_dns_info(station_netif, i ? ESP_NETIF_DNS_BACKUP : ESP_NETIF_DNS_MAIN, &dns) == ESP_OK && dns.ip.type == ESP_IPADDR_TYPE_V4) {
				char address[16]; snprintf(address, sizeof(address), IPSTR, IP2STR(&dns.ip.u_addr.ip4));
				cJSON_AddStringToObject(json, i ? "dns2" : "dns", dns.ip.u_addr.ip4.addr ? address : "");
			}
		}
	}
	wifi_ap_record_t info;
	if (connected && esp_wifi_sta_get_ap_info(&info) == ESP_OK) cJSON_AddNumberToObject(json, "rssi", info.rssi);
	return json;
}

cJSON *network_manager_scan(void)
{
	wifi_scan_config_t scan = {.show_hidden = true};
	if (esp_wifi_scan_start(&scan, true) != ESP_OK) return NULL;
	uint16_t count = 20; wifi_ap_record_t records[20];
	if (esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) return NULL;
	cJSON *array = cJSON_CreateArray();
	for (unsigned i = 0; array && i < count; i++) {
		char ssid[33]; memcpy(ssid, records[i].ssid, 32); ssid[32] = 0;
		cJSON *item = cJSON_CreateObject();
		if (!item) continue;
		char bssid[18]; snprintf(bssid, sizeof(bssid), "%02x:%02x:%02x:%02x:%02x:%02x", records[i].bssid[0], records[i].bssid[1], records[i].bssid[2], records[i].bssid[3], records[i].bssid[4], records[i].bssid[5]);
		cJSON_AddStringToObject(item, "bssid", bssid); cJSON_AddStringToObject(item, "ssid", ssid); cJSON_AddNumberToObject(item, "rssi", records[i].rssi);
		cJSON_AddBoolToObject(item, "secure", records[i].authmode != WIFI_AUTH_OPEN);
		cJSON_AddNumberToObject(item, "channel", records[i].primary); cJSON_AddItemToArray(array, item);
	}
	return array;
}

bool network_manager_apply(const cJSON *settings, char *error, size_t capacity)
{
	app_network_t previous, candidate;
	app_config_network(&previous);
	if (!network_settings_parse(settings, &previous, &candidate, error, capacity)) {
		memset(&previous, 0, sizeof(previous)); memset(&candidate, 0, sizeof(candidate)); return false;
	}
	network_manager_open_setup();
	switching = true; esp_timer_stop(reconnect_timer); esp_wifi_disconnect(); vTaskDelay(pdMS_TO_TICKS(150));
	wifi_config_t station = {0}; memcpy(station.sta.ssid, candidate.ssid, strlen(candidate.ssid)); memcpy(station.sta.password, candidate.password, strlen(candidate.password));
	snprintf(current_ssid, sizeof(current_ssid), "%s", candidate.ssid);
	bool success = configure_address(&candidate) == ESP_OK;
	xEventGroupClearBits(events, 3); attempting = true; switching = false;
	if (success) success = esp_wifi_set_config(WIFI_IF_STA, &station) == ESP_OK && connect_station() == ESP_OK;
	if (success) success = (xEventGroupWaitBits(events, 3, true, false, pdMS_TO_TICKS(25000)) & 1) != 0;
	attempting = false;
	if (success && !app_config_set_network(&candidate)) { success = false; snprintf(error, capacity, "CONFIG_SAVE_FAILED"); }
	if (!success) {
		if (!error[0]) snprintf(error, capacity, "WIFI_CONNECTION_FAILED");
		switching = true; esp_wifi_disconnect(); vTaskDelay(pdMS_TO_TICKS(100));
		memset(&station, 0, sizeof(station));
		memcpy(station.sta.ssid, previous.ssid, strlen(previous.ssid)); memcpy(station.sta.password, previous.password, strlen(previous.password));
		strcpy(current_ssid, previous.ssid);
		esp_err_t restored = configure_address(&previous);
		if (restored == ESP_OK) restored = esp_wifi_set_config(WIFI_IF_STA, &station);
		switching = false;
		if (restored == ESP_OK && previous.ssid[0]) connect_station();
		else network_manager_open_setup();
	}
	memset(&previous, 0, sizeof(previous)); memset(&candidate, 0, sizeof(candidate)); memset(&station, 0, sizeof(station));
	return success;
}

bool network_manager_setup_socket(int socket_fd)
{
	struct sockaddr_storage local;
	socklen_t length = sizeof(local);
	esp_netif_ip_info_t info;
	if (getsockname(socket_fd, (struct sockaddr *)&local, &length) != 0 ||
		!esp_netif_is_netif_up(access_netif) || esp_netif_get_ip_info(access_netif, &info) != ESP_OK || !info.ip.addr) return false;
	if (local.ss_family == AF_INET)
		return ((struct sockaddr_in *)&local)->sin_addr.s_addr == info.ip.addr;
#if CONFIG_LWIP_IPV6
	if (local.ss_family == AF_INET6) {
		const struct in6_addr *addr = &((struct sockaddr_in6 *)&local)->sin6_addr;
		return IN6_IS_ADDR_V4MAPPED(addr) && !memcmp(&addr->s6_addr[12], &info.ip.addr, 4);
	}
#endif
	return false;
}

void network_manager_setup_info(void)
{
	printf("SETUP_NETWORK {\"ssid\":\"%s\",\"address\":\"http://%s:18080/\"}\n", state.ap_ssid, state.ap_ip);
	printf("SETUP_INFO {\"initialized\":%s,\"apPassword\":\"%s\"}\n", app_auth_initialized() ? "true" : "false", SETUP_AP_PASSWORD);
}
