#include "ble_bridge.h"
#include "ble_pipe.h"
#include "aioc_usb.h"
#include "cloudsat_bridge.h"
#include "network_manager.h"
#include "app_jobs.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#if CONFIG_BT_NIMBLE_NVS_PERSIST || CONFIG_BT_NIMBLE_MAX_CONNECTIONS != 1 || CONFIG_BT_NIMBLE_SM_LVL != 1 || CONFIG_BT_NIMBLE_SM_SC_ONLY
#error Regenerate sdkconfig.esp32s3 from sdkconfig.defaults for this firmware
#endif

void ble_store_config_init(void);

#define NO_LINK BLE_HS_CONN_HANDLE_NONE
#define MAX_DATA 244
static char name[24];
static nvs_handle_t settings;
static uint8_t address_type;
static uint16_t value_handle;
static atomic_bool enabled, synced, subscribed, closing, forwarding;
static atomic_uint link = NO_LINK, mtu = 23, sent, received, overflow, failures;
static atomic_uint connected_at, offline_at;
static bool started, failed;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static ble_pipe_t to_phone, to_usb;

static unsigned seconds(void) { return (unsigned)(esp_timer_get_time() / 1000000); }
static bool available(void) { return enabled && !cloudsat_in_maintenance(); }

static bool clear_legacy_bonds(void)
{
	/* Previous firmware persisted pairing keys in app_cfg. Only clear that namespace. */
	nvs_handle_t handle;
	if (nvs_open_from_partition("app_cfg", "nimble_bond", NVS_READWRITE, &handle) != ESP_OK) return false;
	bool ok = nvs_erase_all(handle) == ESP_OK && nvs_commit(handle) == ESP_OK;
	nvs_close(handle);
	return ok;
}

static void reject(void)
{
	if (!atomic_exchange(&closing, true)) failures++;
}

static int write_serial(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
	(void)arg;
	if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || attr != value_handle) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
	if (conn != link || !subscribed || closing || !available()) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
	if (forwarding && aioc_usb_serial_read_only()) { reject(); return BLE_ATT_ERR_WRITE_NOT_PERMITTED; }
	uint8_t bytes[MAX_DATA];
	uint16_t length = OS_MBUF_PKTLEN(ctx->om);
	if (!length || length > sizeof(bytes) || os_mbuf_copydata(ctx->om, 0, length, bytes)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
	portENTER_CRITICAL(&lock);
	bool ok = ble_pipe_append(&to_usb, bytes, length);
	portEXIT_CRITICAL(&lock);
	if (!ok) { overflow++; reject(); return BLE_ATT_ERR_INSUFFICIENT_RES; }
	return 0;
}

static const struct ble_gatt_svc_def services[] = {
	{ .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0xfff0),
	  .characteristics = (const struct ble_gatt_chr_def[]) {
		{ .uuid = BLE_UUID16_DECLARE(0xfff1), .access_cb = write_serial, .val_handle = &value_handle,
		  .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP },
		{0}
	  } },
	{0}
};

static int gap_event(struct ble_gap_event *event, void *arg)
{
	(void)arg;
	switch (event->type) {
	case BLE_GAP_EVENT_CONNECT:
		if (event->connect.status) break;
		connected_at = seconds();
		link = event->connect.conn_handle;
		/* Connectable advertising ends when NimBLE accepts a connection. */
		if (!available() || closing) reject();
		break;
	case BLE_GAP_EVENT_MTU:
		if (event->mtu.value >= 23) mtu = event->mtu.value;
		break;
	case BLE_GAP_EVENT_SUBSCRIBE:
		if (event->subscribe.attr_handle == value_handle) {
			if (subscribed && !event->subscribe.cur_notify) closing = true;
			subscribed = event->subscribe.cur_notify;
		}
		break;
	case BLE_GAP_EVENT_DISCONNECT:
		closing = true; subscribed = false; link = NO_LINK;
		break;
	}
	return 0;
}

static void on_reset(int reason)
{
	(void)reason;
	synced = false; closing = true; subscribed = false; link = NO_LINK;
}

static void on_sync(void)
{
	if (ble_hs_id_infer_auto(0, &address_type)) return;
	synced = true;
}

static void advertise(void)
{
	if (!available() || link != NO_LINK || closing) return;
	ble_uuid16_t uuid = BLE_UUID16_INIT(0xfff0);
	struct ble_hs_adv_fields fields = {
		.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
		.name = (uint8_t *)name, .name_len = strlen(name), .name_is_complete = 1,
		.uuids16 = &uuid, .num_uuids16 = 1, .uuids16_is_complete = 1
	};
	struct ble_gap_adv_params params = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
	if (!ble_gap_adv_set_fields(&fields)) ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
}

void ble_capture_serial(const uint8_t *data, size_t length)
{
	if (!forwarding) return;
	portENTER_CRITICAL(&lock);
	bool ok = !forwarding || ble_pipe_append(&to_phone, data, length);
	portEXIT_CRITICAL(&lock);
	if (!ok) { overflow++; reject(); }
}

/* Only this worker owns the USB session. Never block NimBLE or USB callbacks.
 * Do not advertise again until the old queues and pending notification are gone. */
static bool transfer(uint16_t conn)
{
	uint8_t bytes[512];
	portENTER_CRITICAL(&lock);
	size_t count = ble_pipe_peek(&to_usb, bytes, sizeof(bytes));
	portEXIT_CRITICAL(&lock);
	if (count) {
		if (aioc_usb_serial_read_only()) { reject(); return false; }
		uint8_t *copy = malloc(count);
		if (!copy) { reject(); return false; }
		memcpy(copy, bytes, count);
		if (closing || !available()) { free(copy); return false; }
		// Leave bytes in the pipe while the USB write queue is full.
		// The worker bounds congestion without replaying accepted writes.
		if (!aioc_usb_raw_serial_write(copy, count)) { free(copy); return false; }
		portENTER_CRITICAL(&lock);
		ble_pipe_consume(&to_usb, count);
		portEXIT_CRITICAL(&lock);
		received += count;
	}
	unsigned size = mtu;
	if (size > MAX_DATA + 3) size = MAX_DATA + 3;
	for (int i = 0; i < 6 && !closing; i++) {
		portENTER_CRITICAL(&lock);
		count = ble_pipe_peek(&to_phone, bytes, size - 3);
		portEXIT_CRITICAL(&lock);
		if (!count) return true;
		struct os_mbuf *packet = ble_hs_mbuf_from_flat(bytes, count);
		if (!packet) return false;
		int rc = ble_gatts_notify_custom(conn, value_handle, packet);
		if (rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY || rc == BLE_HS_EAGAIN) return false;
		if (rc) { reject(); return false; }
		portENTER_CRITICAL(&lock);
		ble_pipe_consume(&to_phone, count);
		portEXIT_CRITICAL(&lock);
		sent += count;
	}
	return true;
}

static void worker(void *arg)
{
	(void)arg;
	unsigned blocked = 0;
	bool offline = false;
	while (true) {
		vTaskDelay(pdMS_TO_TICKS(forwarding ? 4 : 40));
		uint16_t conn = link;
		if (conn == NO_LINK || closing || !available()) {
			offline_at = 0;
			if (offline && network_manager_pause_wifi(false)) offline = false;
			if (forwarding) {
				forwarding = false;
				aioc_usb_network_serial_stop();
				cloudsat_serial_release();
			}
			if (!synced) continue;
			if (conn != NO_LINK) {
				closing = true;
				ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
				continue;
			}
			if (closing) {
				portENTER_CRITICAL(&lock);
				to_phone.head = to_phone.length = to_usb.head = to_usb.length = 0;
				portEXIT_CRITICAL(&lock);
				mtu = 23; blocked = 0; closing = false;
			}
			bool advertising = ble_gap_adv_active();
			if (!available()) {
				if (advertising) ble_gap_adv_stop();
			} else if (!advertising) advertise();
			continue;
		}
		if (!subscribed) {
			if (seconds() - connected_at > 35) reject();
			continue;
		}
		if (!forwarding) {
			if (!cloudsat_serial_claim()) { reject(); continue; }
			if (!aioc_usb_network_serial_start()) { cloudsat_serial_release(); reject(); continue; }
			forwarding = true;
			continue;
		}
		if (!aioc_usb_route_ready(1)) { reject(); continue; }
		if (offline_at && seconds() >= offline_at) {
			offline_at = 0;
			if (!cloudsat_audio_connected() && !app_jobs_busy()) offline = network_manager_pause_wifi(true);
		}
		if (transfer(conn)) blocked = 0;
		else if (++blocked > 250) reject();
	}
}

static void host(void *arg)
{
	(void)arg;
	nimble_port_run();
	nimble_port_freertos_deinit();
}

static bool start(void)
{
	if (started || failed) return started;
	failed = true;
	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_BT);
	snprintf(name, sizeof(name), "Star-S3-%02X%02X%02X", mac[3], mac[4], mac[5]);
	to_phone.capacity = 8192; to_usb.capacity = 2048;
	to_phone.bytes = heap_caps_malloc_prefer(to_phone.capacity + to_usb.capacity, 2,
		MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
	if (!to_phone.bytes) return false;
	to_usb.bytes = to_phone.bytes + to_phone.capacity;
	if (nimble_port_init() != ESP_OK) return false;
	ble_hs_cfg.sync_cb = on_sync;
	ble_hs_cfg.reset_cb = on_reset;
	ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
	ble_hs_cfg.sm_bonding = 0;
	ble_hs_cfg.sm_mitm = 0;
	ble_hs_cfg.sm_sc_only = 0;
	ble_hs_cfg.sm_our_key_dist = 0;
	ble_hs_cfg.sm_their_key_dist = 0;
	ble_svc_gap_init(); ble_svc_gatt_init();
	if (ble_svc_gap_device_name_set(name) || ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return false;
	ble_store_config_init();
	if (xTaskCreate(worker, "ble_serial", 4096, NULL, 5, NULL) != pdPASS) return false;
	nimble_port_freertos_init(host);
	started = true; failed = false;
	return true;
}

void ble_bridge_init(void)
{
	uint8_t saved = 0;
	if (nvs_open_from_partition("app_cfg", "ble", NVS_READWRITE, &settings) != ESP_OK || !clear_legacy_bonds()) {
		failed = true;
		return;
	}
	if (nvs_get_u8(settings, "enabled", &saved) == ESP_OK && saved) enabled = start();
}

const char *ble_bridge_command(const char *action)
{
	if (!strcmp(action, "enable") || !strcmp(action, "disable")) {
		bool value = !strcmp(action, "enable");
		if (value && !started && cloudsat_any_connected()) return "BUSY";
		if (value && !start()) return "BLE_START_FAILED";
		if (nvs_set_u8(settings, "enabled", value) != ESP_OK || nvs_commit(settings) != ESP_OK) return "CONFIG_SAVE_FAILED";
		enabled = value;
		if (!value && link != NO_LINK) closing = true;
		return NULL;
	}
	if (strcmp(action, "offline")) return "NOT_FOUND";
	if (!available() || !synced || !forwarding || cloudsat_audio_connected()) return "BUSY";
	offline_at = seconds() + 2;
	return NULL;
}

bool ble_bridge_forwarding(void) { return forwarding; }
bool ble_bridge_advertising(void) { return synced && link == NO_LINK && ble_gap_adv_active(); }

cJSON *ble_bridge_status(void)
{
	cJSON *json = cJSON_CreateObject();
	if (!json) return NULL;
	cJSON_AddStringToObject(json, "name", name);
	cJSON_AddBoolToObject(json, "enabled", enabled);
	cJSON_AddBoolToObject(json, "ready", synced);
	cJSON_AddBoolToObject(json, "advertising", ble_bridge_advertising());
	cJSON_AddBoolToObject(json, "failed", failed);
	cJSON_AddBoolToObject(json, "linkConnected", link != NO_LINK);
	cJSON_AddBoolToObject(json, "connected", forwarding);
	cJSON_AddNumberToObject(json, "mtu", mtu);
	cJSON_AddNumberToObject(json, "sent", sent);
	cJSON_AddNumberToObject(json, "received", received);
	cJSON_AddNumberToObject(json, "overflow", overflow);
	cJSON_AddNumberToObject(json, "failures", failures);
	return json;
}
