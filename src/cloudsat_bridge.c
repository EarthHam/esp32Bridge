#include "cloudsat_bridge.h"
#include "ble_bridge.h"
#include "app_config.h"
#include "app_jobs.h"
#include "app_auth.h"
#include "network_manager.h"
#include "management.h"
#include "preserved_data.h"
#include "aioc_usb.h"

#include <stdatomic.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define PCM_BYTES 1920
#define PLAYBACK_BYTES 32768
#define MAX_FRAME 65536
#define SERIAL_ASSEMBLY_BYTES 4096
#define SERIAL_CAPTURE_BYTES 8192

static const char *TAG = "cloudsat";
static httpd_handle_t server;
static atomic_bool maintenance, restarting, boot_pending;
static atomic_bool serial_claimed;
bool cloudsat_in_maintenance(void) { return atomic_load(&maintenance) || atomic_load(&restarting) || atomic_load(&boot_pending); }
static int sockets[2] = {-1, -1};
static atomic_bool active[2], pump_queued, server_ready, link_up, output_enabled;
static QueueHandle_t microphone_queue;
/* USB CDC can deliver a whole screen as 130 tiny transfers in one burst.
 * Buffer bytes rather than exhausting one queue slot for each short packet. */
static StreamBufferHandle_t serial_capture;
static portMUX_TYPE playback_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t *playback, microphone[PCM_BYTES], discarded_microphone[PCM_BYTES];
static size_t playback_head, playback_length, microphone_length, playback_peak;
static atomic_uint playback_consumed, playback_dropped, capture_dropped, serial_dropped, playback_disabled;
static uint32_t sequence, sent_frames, received_bytes, serial_received_bytes;
static atomic_uint capture_frame_bytes = PCM_BYTES;
static uint8_t *serial_assembly;
static size_t serial_length;
static int64_t serial_last_received;

typedef struct {
	unsigned route;
	unsigned sample_rate;
	bool authenticated, async_read;
	char id[33], device_id[33];
	int64_t opened;
} session_t;

void cloudsat_reset_capture(void)
{
	microphone_length = 0;
}

void cloudsat_capture_pcm(const uint8_t *data, size_t length)
{
	if (!atomic_load(&active[0])) { microphone_length = 0; return; }
	size_t frame_bytes = atomic_load(&capture_frame_bytes);
	while (length) {
		size_t count = frame_bytes - microphone_length;
		if (count > length) count = length;
		memcpy(microphone + microphone_length, data, count);
		microphone_length += count; data += count; length -= count;
		if (microphone_length == frame_bytes) {
			if (!xQueueSend(microphone_queue, microphone, 0)) {
				xQueueReceive(microphone_queue, discarded_microphone, 0);
				xQueueSend(microphone_queue, microphone, 0);
				atomic_fetch_add(&capture_dropped, 1);
			}
			microphone_length = 0;
		}
	}
}

void cloudsat_playback_pcm(uint8_t *data, size_t length)
{
	memset(data, 0, length);
	if (!atomic_load(&active[0])) return;
	portENTER_CRITICAL(&playback_lock);
	size_t count = length < playback_length ? length : playback_length;
	size_t first = count < PLAYBACK_BYTES - playback_head ? count : PLAYBACK_BYTES - playback_head;
	memcpy(data, playback + playback_head, first);
	memcpy(data + first, playback, count - first);
	playback_head = (playback_head + count) % PLAYBACK_BYTES;
	playback_length -= count;
	portEXIT_CRITICAL(&playback_lock);
	atomic_fetch_add(&playback_consumed, count);
}

static void write_playback(const uint8_t *data, size_t length)
{
	if (!atomic_load(&output_enabled)) { atomic_fetch_add(&playback_disabled, length); return; }
	portENTER_CRITICAL(&playback_lock);
	if (length > PLAYBACK_BYTES) {
		atomic_fetch_add(&playback_dropped, length - PLAYBACK_BYTES);
		data += length - PLAYBACK_BYTES; length = PLAYBACK_BYTES;
	}
	if (length > PLAYBACK_BYTES - playback_length) {
		size_t discard = length - (PLAYBACK_BYTES - playback_length);
		playback_head = (playback_head + discard) % PLAYBACK_BYTES;
		playback_length -= discard;
		atomic_fetch_add(&playback_dropped, discard);
	}
	size_t tail = (playback_head + playback_length) % PLAYBACK_BYTES;
	size_t first = length < PLAYBACK_BYTES - tail ? length : PLAYBACK_BYTES - tail;
	memcpy(playback + tail, data, first);
	memcpy(playback, data + first, length - first);
	playback_length += length;
	if (playback_length > playback_peak) playback_peak = playback_length;
	portEXIT_CRITICAL(&playback_lock);
}

void cloudsat_capture_serial(const uint8_t *data, size_t length)
{
	if (!atomic_load(&active[1])) { ble_capture_serial(data, length); return; }
	if (xStreamBufferSend(serial_capture, data, length, 0) != length) atomic_fetch_add(&serial_dropped, 1);
}

static cJSON *message(const session_t *session, const char *type)
{
	app_device_t profile; app_config_device(&profile);
	cJSON *json = cJSON_CreateObject();
	if (!json) return NULL;
	cJSON_AddNumberToObject(json, "version", 2);
	cJSON_AddStringToObject(json, "type", type);
	cJSON_AddStringToObject(json, "deviceId", session && session->device_id[0] ? session->device_id : profile.device_id);
	cJSON_AddStringToObject(json, "sessionId", session ? session->id : "");
	return json;
}

/* ESP-IDF's WebSocket helper doesn't retry positive short socket writes. */
static int send_complete(httpd_handle_t handle, int fd, const char *data, size_t length, int flags)
{
	(void)handle;
	size_t offset = 0;
	while (offset < length) {
		int count = send(fd, data + offset, length - offset, flags);
		if (count < 0 && errno == EINTR) continue;
		if (count <= 0) {
			ESP_LOGW(TAG, "SOCKET_SEND_FAILED errno=%d sent=%u total=%u", errno, (unsigned)offset, (unsigned)length);
			return HTTPD_SOCK_ERR_FAIL;
		}
		if ((size_t)count < length - offset) ESP_LOGW(TAG, "SOCKET_SHORT_WRITE bytes=%d remaining=%u", count, (unsigned)(length - offset));
		offset += count;
	}
	return (int)offset;
}

static esp_err_t send_frame(int fd, httpd_ws_type_t type, const uint8_t *data, size_t length)
{
	if (length > MAX_FRAME) return ESP_ERR_INVALID_SIZE;
	size_t header = length < 126 ? 2 : length <= UINT16_MAX ? 4 : 10;
	uint8_t *wire = malloc(header + length);
	if (!wire) return ESP_ERR_NO_MEM;
	wire[0] = 0x80 | type;
	wire[1] = header == 2 ? length : header == 4 ? 126 : 127;
	if (header == 4) { wire[2] = length >> 8; wire[3] = length; }
	if (header == 10) {
		for (unsigned i = 0; i < 8; i++) wire[2 + i] = (uint64_t)length >> (56 - i * 8);
	}
	memcpy(wire + header, data, length);
	/* Queue header and PCM together, rather than a separate tiny TCP segment. */
	int sent = httpd_socket_send(server, fd, (char *)wire, header + length, 0);
	free(wire);
	return sent == (int)(header + length) ? ESP_OK : ESP_FAIL;
}

static esp_err_t send_json(int fd, cJSON *json)
{
	if (!json) return ESP_ERR_NO_MEM;
	char *text = cJSON_PrintUnformatted(json);
	cJSON_Delete(json);
	if (!text) return ESP_ERR_NO_MEM;
	esp_err_t result = send_frame(fd, HTTPD_WS_TYPE_TEXT, (uint8_t *)text, strlen(text));
	free(text);
	return result;
}

static void send_error(int fd, const session_t *session, const char *code)
{
	cJSON *json = message(session, "error");
	if (json) { cJSON_AddStringToObject(json, "code", code); cJSON_AddStringToObject(json, "message", code); }
	send_json(fd, json);
}

static void free_session(void *context)
{
	session_t *session = context;
	if (session->authenticated) {
		unsigned route = session->route;
		atomic_store(&active[route], false);
		sockets[route] = -1;
		if (!route) aioc_usb_network_audio_stop();
		else {
			aioc_usb_network_serial_stop();
			cloudsat_serial_release();
			free(serial_assembly); serial_assembly = NULL; serial_length = 0;
		}
	}
	free(session);
}

static void close_connection(int fd)
{
	session_t *session = httpd_sess_get_ctx(server, fd);
	/* Keep the socket/session allocated until an asynchronous receiver has returned. */
	if (session && session->async_read) shutdown(fd, SHUT_RDWR);
	else httpd_sess_trigger_close(server, fd);
}

static bool field_equals(cJSON *json, const char *key, const char *expected)
{
	cJSON *value = cJSON_GetObjectItemCaseSensitive(json, key);
	return cJSON_IsString(value) && !strcmp(value->valuestring, expected);
}

static bool session_reply(int fd, session_t *session, const app_device_t *profile)
{
	cJSON *response = message(session, "authenticated");
	cJSON *transport = response ? cJSON_AddObjectToObject(response, "serialCapabilities") : NULL;
	if (transport) {
		cJSON_AddBoolToObject(transport, "controlLines", aioc_usb_control_lines_allowed(profile));
		cJSON_AddBoolToObject(transport, "readOnly", profile->read_only);
		cJSON_AddStringToObject(transport, "type", profile->serial_type);
	}
	if (response && !session->route) {
		cJSON_AddStringToObject(response, "deviceStatus", "online");
		cJSON *info = cJSON_AddObjectToObject(response, "agentInfo");
		if (info) {
			cJSON_AddNumberToObject(info, "sampleRate", session->sample_rate);
			cJSON_AddNumberToObject(info, "outputSampleRate", 48000);
			cJSON_AddNumberToObject(info, "frameDurationMs", 20);
			cJSON_AddNumberToObject(info, "sourceSampleRate", aioc_usb_input_sample_rate(profile));
			cJSON_AddNumberToObject(info, "channels", 1);
			cJSON_AddBoolToObject(info, "inputEnabled", strcmp(profile->input, "none") != 0);
			cJSON_AddBoolToObject(info, "outputEnabled", strcmp(profile->output, "none") != 0);
		}
		cJSON *caps = cJSON_AddObjectToObject(response, "capabilities");
		if (caps) cJSON_AddBoolToObject(caps, "controlledPcm", false);
	}
	return send_json(fd, response) == ESP_OK;
}

static bool begin_session(int fd, session_t *session)
{
	app_device_t profile;
	if (cloudsat_in_maintenance() || !app_config_device(&profile)) { send_error(fd, session, "DEVICE_BUSY"); return false; }
	unsigned route = session->route;
	if (session->authenticated) return session_reply(fd, session, &profile);
	if (sockets[route] >= 0) { send_error(fd, session, "DEVICE_BUSY"); return false; }
	if (!aioc_usb_connected()) { send_error(fd, session, route ? "SERIAL_DEVICE_ERROR" : "AUDIO_DEVICE_ERROR"); return false; }
	if (!route) {
		if (!session->sample_rate) session->sample_rate = 48000;
		atomic_store(&capture_frame_bytes, session->sample_rate / 50 * 2);
		xQueueReset(microphone_queue);
		portENTER_CRITICAL(&playback_lock);
		playback_head = playback_length = playback_peak = 0;
		portEXIT_CRITICAL(&playback_lock);
		if (!aioc_usb_network_audio_start(session->sample_rate == aioc_usb_input_sample_rate(&profile))) { send_error(fd, session, "AUDIO_DEVICE_ERROR"); return false; }
		atomic_store(&output_enabled, strcmp(profile.output, "none") != 0); atomic_store(&playback_disabled, 0);
		sequence = sent_frames = received_bytes = 0;
		atomic_store(&capture_dropped, 0); atomic_store(&playback_consumed, 0); atomic_store(&playback_dropped, 0);
	} else {
		serial_assembly = malloc(SERIAL_ASSEMBLY_BYTES);
		if (!serial_assembly) { send_error(fd, session, "SERIAL_DEVICE_ERROR"); return false; }
		xStreamBufferReset(serial_capture); serial_length = 0; serial_received_bytes = 0; atomic_store(&serial_dropped, 0);
		if (!cloudsat_serial_claim()) {
			free(serial_assembly); serial_assembly = NULL;
			send_error(fd, session, "DEVICE_BUSY"); return false;
		}
		if (!aioc_usb_network_serial_start()) {
			cloudsat_serial_release();
			free(serial_assembly); serial_assembly = NULL;
			send_error(fd, session, "SERIAL_DEVICE_ERROR"); return false;
		}
	}
	for (unsigned i = 0; i < 4; i++) snprintf(session->id + i * 8, 9, "%08lx", (unsigned long)esp_random());
	session->authenticated = true; sockets[route] = fd; atomic_store(&active[route], true);
	return session_reply(fd, session, &profile);
}

static bool authenticate(int fd, session_t *session, cJSON *json)
{
	app_device_t profile;
	if (!app_config_device(&profile)) return false;
	cJSON *version = cJSON_GetObjectItemCaseSensitive(json, "version");
	if (!cJSON_IsNumber(version) || version->valuedouble != 2 || !field_equals(json, "type", "authenticate") ||
		!field_equals(json, "role", "controller") || (profile.auth_enabled &&
		!app_config_credentials_match(app_json_string(json, "deviceId", NULL), app_json_string(json, "secret", NULL)))) {
		send_error(fd, session, "AUTH_FAILED"); return false;
	}
	snprintf(session->device_id, sizeof(session->device_id), "%s", profile.auth_enabled ? profile.device_id : app_json_string(json, "deviceId", profile.device_id));
	if (!session->authenticated && !session->route) {
		/* The client advertises decodable receive rates. Prefer the physical
		 * source clock; absent/unsupported offers retain legacy 48 kHz. */
		session->sample_rate = 48000;
		unsigned source = aioc_usb_input_sample_rate(&profile);
		cJSON *rates = cJSON_GetObjectItemCaseSensitive(json, "receiveSampleRates"), *rate;
		if (rates) {
			bool source_supported = false, legacy_supported = false;
			if (cJSON_IsArray(rates)) cJSON_ArrayForEach(rate, rates) {
				if (!cJSON_IsNumber(rate)) continue;
				if (source && rate->valuedouble == source) source_supported = true;
				if (rate->valuedouble == 48000) legacy_supported = true;
			}
			if (source_supported) session->sample_rate = source;
			else if (!legacy_supported) { send_error(fd, session, "AUDIO_FORMAT_UNSUPPORTED"); return false; }
		}
	}
	return begin_session(fd, session);
}

typedef struct { httpd_req_t *request; httpd_ws_frame_t frame; esp_err_t result; } large_frame_t;
static void finish_large_frame(void *argument)
{
	large_frame_t *work = argument;
	int fd = httpd_req_to_sockfd(work->request);
	session_t *session = work->request->sess_ctx;
	bool accepted = work->result == ESP_OK && session && session->authenticated && !cloudsat_in_maintenance();
	if (accepted && session->route) {
		accepted = aioc_usb_network_serial_write(work->frame.payload, work->frame.len);
		if (accepted) work->frame.payload = NULL;
	} else if (accepted) {
		accepted = work->frame.len >= 10 && !memcmp(work->frame.payload, "AB\x01\x01", 4) && (work->frame.len - 8) % 2 == 0;
		if (accepted) { write_playback(work->frame.payload + 8, work->frame.len - 8); received_bytes += work->frame.len - 8; }
	}
	if (!accepted) send_error(fd, session, session && session->route ? "SERIAL_DEVICE_ERROR" : "PROTOCOL_MISMATCH");
	free(work->frame.payload);
	if (session) session->async_read = false;
	httpd_req_async_handler_complete(work->request); free(work);
	if (!accepted) close_connection(fd);
}
static void receive_large_frame(void *argument)
{
	large_frame_t *work = argument;
	work->result = httpd_ws_recv_frame(work->request, &work->frame, work->frame.len);
	while (httpd_queue_work(server, finish_large_frame, work) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(10));
	vTaskDelete(NULL);
}
static esp_err_t start_large_frame(httpd_req_t *request, const httpd_ws_frame_t *frame)
{
	large_frame_t *work = calloc(1, sizeof(*work));
	if (!work) return ESP_ERR_NO_MEM;
	work->frame = *frame; work->frame.payload = malloc(frame->len);
	if (!work->frame.payload) { free(work); return ESP_ERR_NO_MEM; }
	if (httpd_req_async_handler_begin(request, &work->request) != ESP_OK) { free(work->frame.payload); free(work); return ESP_FAIL; }
	session_t *session = request->sess_ctx; session->async_read = true;
	if (xTaskCreate(receive_large_frame, "ws_large_rx", 4096, work, 5, NULL) != pdPASS) {
		session->async_read = false; httpd_req_async_handler_complete(work->request); free(work->frame.payload); free(work); return ESP_ERR_NO_MEM;
	}
	return ESP_OK;
}

static esp_err_t websocket(httpd_req_t *req)
{
	app_device_t profile; app_config_device(&profile);
	int fd = httpd_req_to_sockfd(req);
	if (req->method == HTTP_GET) {
		int no_delay = 1;
		if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay))) return ESP_FAIL;
		if (httpd_sess_set_send_override(req->handle, fd, send_complete) != ESP_OK) return ESP_FAIL;
		session_t *session = calloc(1, sizeof(*session));
		if (!session) return ESP_ERR_NO_MEM;
		session->route = (uintptr_t)req->user_ctx;
		session->opened = esp_timer_get_time();
		req->sess_ctx = session; req->free_ctx = free_session;
		return ESP_OK;
	}
	session_t *session = req->sess_ctx;
	httpd_ws_frame_t frame = {0};
	esp_err_t result = httpd_ws_recv_frame(req, &frame, 0);
	if (result != ESP_OK) return result;
	if (!session || !frame.final || !frame.len || frame.len > MAX_FRAME) {
		send_error(fd, session, "PROTOCOL_MISMATCH"); return ESP_FAIL;
	}
	if (!session->authenticated && !profile.auth_enabled && frame.type == HTTPD_WS_TYPE_BINARY && !begin_session(fd, session)) return ESP_FAIL;
	if (session->authenticated && frame.type == HTTPD_WS_TYPE_BINARY && frame.len > 4096) return start_large_frame(req, &frame);
	uint8_t *payload = malloc(frame.len + 1);
	if (!payload) return ESP_ERR_NO_MEM;
	frame.payload = payload;
	result = httpd_ws_recv_frame(req, &frame, frame.len);
	payload[frame.len] = 0;
	if (result == ESP_OK && frame.type == HTTPD_WS_TYPE_TEXT) {
		cJSON *json = cJSON_ParseWithLength((char *)payload, frame.len);
		if (!session->authenticated || field_equals(json, "type", "authenticate")) result = authenticate(fd, session, json) ? ESP_OK : ESP_FAIL;
		else if (!field_equals(json, "deviceId", session->device_id[0] ? session->device_id : profile.device_id) || !field_equals(json, "sessionId", session->id)) {
			send_error(fd, session, "PROTOCOL_MISMATCH"); result = ESP_FAIL;
		} else {
			cJSON *version = cJSON_GetObjectItemCaseSensitive(json, "version");
			if (!cJSON_IsNumber(version) || version->valuedouble != 2) { send_error(fd, session, "SESSION_EXPIRED"); result = ESP_FAIL; }
			else if (field_equals(json, "type", "ping")) {
				cJSON *pong = message(session, "pong");
				cJSON *timestamp = cJSON_GetObjectItemCaseSensitive(json, "timestamp");
				if (pong && timestamp) cJSON_AddItemToObject(pong, "timestamp", cJSON_Duplicate(timestamp, true));
				result = send_json(fd, pong);
			} else if (field_equals(json, "type", "disconnect")) result = ESP_FAIL;
			else { send_error(fd, session, "PROTOCOL_MISMATCH"); result = ESP_FAIL; }
		}
		cJSON_Delete(json);
	} else if (result == ESP_OK && frame.type == HTTPD_WS_TYPE_BINARY) {
		if (!session->authenticated) { send_error(fd, session, "AUTH_FAILED"); result = ESP_FAIL; }
		else if (!session->route) {
			if (frame.len < 10 || memcmp(payload, "AB\x01\x01", 4) || (frame.len - 8) % 2) {
				send_error(fd, session, "PROTOCOL_MISMATCH"); result = ESP_FAIL;
			} else { write_playback(payload + 8, frame.len - 8); received_bytes += frame.len - 8; }
		} else if (frame.len == 4 && (!memcmp(payload, "dtr0", 4) || !memcmp(payload, "dtr1", 4) || !memcmp(payload, "rts0", 4) || !memcmp(payload, "rts1", 4)) &&
			!aioc_usb_control_lines_allowed(&profile)) {
			cJSON *warning = message(session, "warning");
			if (warning) cJSON_AddStringToObject(warning, "code", "CONTROL_LINES_DISABLED");
			result = send_json(fd, warning);
		} else if (profile.read_only) {
			send_error(fd, session, "SERIAL_READ_ONLY"); result = ESP_FAIL;
		} else if (!aioc_usb_network_serial_write(payload, frame.len)) {
			send_error(fd, session, "SERIAL_DEVICE_ERROR"); result = ESP_FAIL;
		} else payload = NULL; /* USB queue owns the received frame; avoid a second large copy. */
	} else if (result == ESP_OK) result = ESP_FAIL;
	free(payload);
	return result;
}

cJSON *cloudsat_status(void)
{
	cJSON *json = cJSON_CreateObject();
	if (!json) return NULL;
	cJSON_AddBoolToObject(json, "usbConnected", aioc_usb_connected());
	cJSON_AddItemToObject(json, "usb", aioc_usb_stats());
	cJSON_AddBoolToObject(json, "audioConnected", atomic_load(&active[0]));
	cJSON_AddBoolToObject(json, "serialConnected", atomic_load(&active[1]));
	cJSON_AddNumberToObject(json, "audioFramesSent", sent_frames);
	cJSON_AddNumberToObject(json, "audioBytesReceived", received_bytes);
	portENTER_CRITICAL(&playback_lock); size_t buffered = playback_length, peak_buffered = playback_peak; portEXIT_CRITICAL(&playback_lock);
	cJSON_AddNumberToObject(json, "playbackBufferBytes", buffered); cJSON_AddNumberToObject(json, "playbackBufferPeak", peak_buffered);
	cJSON_AddNumberToObject(json, "playbackBufferCapacity", PLAYBACK_BYTES);
	cJSON_AddNumberToObject(json, "playbackBytesConsumed", atomic_load(&playback_consumed));
	cJSON_AddNumberToObject(json, "playbackDisabledBytes", atomic_load(&playback_disabled));
	cJSON_AddNumberToObject(json, "playbackBytesDropped", atomic_load(&playback_dropped));
	cJSON_AddNumberToObject(json, "captureFramesDropped", atomic_load(&capture_dropped));
	cJSON_AddNumberToObject(json, "serialPacketsDropped", atomic_load(&serial_dropped));
	cJSON_AddNumberToObject(json, "serialBytesReceived", serial_received_bytes);
	cJSON_AddNumberToObject(json, "heap", esp_get_free_heap_size());
	cJSON_AddBoolToObject(json, "maintenance", cloudsat_in_maintenance());
	return json;
}

static esp_err_t health(httpd_req_t *req)
{
	cJSON *json = cloudsat_status();
	char *text = cJSON_PrintUnformatted(json); cJSON_Delete(json);
	if (!text) return ESP_ERR_NO_MEM;
	httpd_resp_set_type(req, "application/json");
	esp_err_t result = httpd_resp_sendstr(req, text);
	free(text);
	return result;
}

static void pump(void *arg)
{
	(void)arg;
	uint8_t frame[PCM_BYTES + 8] = {'A', 'B', 1, 1};
	size_t frame_bytes = atomic_load(&capture_frame_bytes);
	if (sockets[0] >= 0 && xQueueReceive(microphone_queue, frame + 8, 0)) {
		frame[4] = sequence >> 24; frame[5] = sequence >> 16; frame[6] = sequence >> 8; frame[7] = sequence;
		if (send_frame(sockets[0], HTTPD_WS_TYPE_BINARY, frame, frame_bytes + 8) != ESP_OK) close_connection(sockets[0]);
		else { sequence++; sent_frames++; }
	}
	if (serial_assembly && serial_length < SERIAL_ASSEMBLY_BYTES) {
		size_t count = xStreamBufferReceive(serial_capture, serial_assembly + serial_length, SERIAL_ASSEMBLY_BYTES - serial_length, 0);
		serial_length += count; serial_received_bytes += count;
		if (count) serial_last_received = esp_timer_get_time();
	}
	if (sockets[1] >= 0 && serial_length && (serial_length >= SERIAL_ASSEMBLY_BYTES - 64 || esp_timer_get_time() - serial_last_received >= 30000)) {
		if (send_frame(sockets[1], HTTPD_WS_TYPE_BINARY, serial_assembly, serial_length) != ESP_OK) close_connection(sockets[1]);
		serial_length = 0;
	}
	int fds[7]; size_t count = 7;
	if (httpd_get_client_list(server, &count, fds) == ESP_OK) {
		for (size_t i = 0; i < count; i++) {
			session_t *session = httpd_sess_get_ctx(server, fds[i]);
			if (session && !session->authenticated && session->route) {
				app_device_t device; app_config_device(&device);
				if (!device.auth_enabled && !begin_session(fds[i], session)) { close_connection(fds[i]); continue; }
			}
			if (session && ((!session->authenticated && esp_timer_get_time() - session->opened > 10000000) ||
				(session->authenticated && (cloudsat_in_maintenance() || !aioc_usb_route_ready(session->route) || !atomic_load(&link_up))))) close_connection(fds[i]);
		}
	}
	atomic_store(&pump_queued, false);
}

static void pump_task(void *arg)
{
	(void)arg;
	while (true) {
		if (atomic_load(&server_ready) && !atomic_exchange(&pump_queued, true)) {
			if (httpd_queue_work(server, pump, NULL) != ESP_OK) atomic_store(&pump_queued, false);
		}
		vTaskDelay(pdMS_TO_TICKS(5));
	}
}

void cloudsat_set_link(bool online) { atomic_store(&link_up, online); }
void cloudsat_set_maintenance(bool value) { atomic_store(&maintenance, value); }
void cloudsat_set_boot_pending(bool value) { atomic_store(&boot_pending, value); }
void cloudsat_prepare_restart(bool value) { atomic_store(&restarting, value); }
bool cloudsat_serial_claim(void)
{
	if (atomic_exchange(&serial_claimed, true)) return false;
	if (!cloudsat_in_maintenance()) return true;
	cloudsat_serial_release();
	return false;
}
void cloudsat_serial_release(void) { atomic_store(&serial_claimed, false); }
bool cloudsat_audio_connected(void) { return atomic_load(&active[0]); }
bool cloudsat_wifi_session(void) { return active[0] || active[1]; }
bool cloudsat_boot_pending(void) { return boot_pending; }
bool cloudsat_restarting(void) { return restarting; }
bool cloudsat_any_connected(void) { return cloudsat_audio_connected() || atomic_load(&serial_claimed); }
bool cloudsat_suspend(void)
{
	int64_t deadline = esp_timer_get_time() + 5000000;
	while (cloudsat_any_connected() && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(20));
	return !cloudsat_any_connected() && aioc_usb_suspend();
}

void cloudsat_bridge_init(void)
{
	/* The ring is copied to USB buffers, never passed to the DMA engine. */
	playback = heap_caps_malloc_prefer(PLAYBACK_BYTES, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
	microphone_queue = xQueueCreate(8, PCM_BYTES);
	serial_capture = xStreamBufferCreate(SERIAL_CAPTURE_BYTES, 1);
	ESP_ERROR_CHECK(playback && microphone_queue && serial_capture ? ESP_OK : ESP_ERR_NO_MEM);
	httpd_config_t config = HTTPD_DEFAULT_CONFIG();
	config.server_port = 18080; config.max_open_sockets = 7; config.stack_size = 10240;
	config.max_uri_handlers = 16; config.uri_match_fn = httpd_uri_match_wildcard;
	config.send_wait_timeout = 2; config.recv_wait_timeout = 5; config.lru_purge_enable = true;
	ESP_ERROR_CHECK(httpd_start(&server, &config));
	httpd_uri_t media = {.uri = "/media", .method = HTTP_GET, .handler = websocket, .is_websocket = true};
	httpd_uri_t serial = {.uri = "/serial/radio", .method = HTTP_GET, .handler = websocket, .is_websocket = true, .user_ctx = (void *)1};
	httpd_uri_t status = {.uri = "/health", .method = HTTP_GET, .handler = health};
	ESP_ERROR_CHECK(httpd_register_uri_handler(server, &media));
	ESP_ERROR_CHECK(httpd_register_uri_handler(server, &serial));
	ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status));
	ESP_ERROR_CHECK(app_jobs_init());
	ESP_ERROR_CHECK(management_register(server));
	atomic_store(&server_ready, true);
	assert(xTaskCreate(pump_task, "cloudsat_pump", 4096, NULL, 5, NULL) == pdPASS);
}

static bool import_network(const char *id, void *argument, char *error, size_t capacity)
{
	(void)id;
	cJSON *json = argument;
	if (!app_config_import_credentials(app_json_string(json, "deviceId", ""), app_json_string(json, "secret", ""))) {
		snprintf(error, capacity, "INVALID_CREDENTIALS"); return false;
	}
	return network_manager_apply(json, error, capacity);
}
static void delete_json(void *value) { cJSON_Delete(value); }
/* Serialize physical COM management with the HTTP handlers. */
static void ble_console(void *arg)
{
	const char *action = arg;
	bool status = !strcmp(action, "status");
	cJSON *result = status ? ble_bridge_status() : cJSON_CreateObject();
	if (!result) { puts("BLE_ERROR NO_MEMORY"); return; }
	const char *reason = NULL;
	if (!status) reason = app_jobs_busy() || cloudsat_in_maintenance() ? "BUSY" : ble_bridge_command(action);
	if (reason) printf("BLE_ERROR %s\n", reason);
	else {
		if (status) {
			const esp_partition_t *running = esp_ota_get_running_partition();
			esp_ota_img_states_t state;
			cJSON_AddStringToObject(result, "slot", running->label);
			cJSON_AddBoolToObject(result, "valid", esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_VALID);
			cJSON_AddNumberToObject(result, "heap", esp_get_free_heap_size());
			cJSON_AddNumberToObject(result, "minHeap", esp_get_minimum_free_heap_size());
		}
		char *text = cJSON_PrintUnformatted(result);
		if (text) { printf("BLE_%s %s\n", status ? "STATUS" : "RESULT", text); free(text); }
	}
	cJSON_Delete(result);
}

bool cloudsat_network_command(const char *line)
{
	if (!strncmp(line, "ble-", 4)) {
		static const char *const actions[] = {"status", "enable", "disable"};
		for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
			if (strcmp(line + 4, actions[i])) continue;
			if (httpd_queue_work(server, ble_console, (void *)actions[i]) != ESP_OK) puts("BLE_ERROR BUSY");
			return true;
		}
		return false;
	}
	if (!strcmp(line, "preserve-check")) { if (!cloudsat_any_connected()) preserved_data_check(); return true; }
	if (!strcmp(line, "network-status")) { cJSON *state = network_manager_status(); char *text = cJSON_PrintUnformatted(state); if (text) { printf("NETWORK_STATUS %s\n", text); free(text); } cJSON_Delete(state); return true; }
	if (!strcmp(line, "setup-info")) { network_manager_setup_info(); return true; }
	if (!strcmp(line, "setup-ap")) { network_manager_open_setup(); return true; }
	if (!strcmp(line, "recover-config")) {
		if (app_jobs_factory_reset(app_jobs_ota_epoch()) != ESP_OK) puts("RECOVERY_BUSY_OR_FAILED");
		return true;
	}
	if (strncmp(line, "network ", 8)) return false;
	cJSON *json = cJSON_Parse(line + 8); char id[17];
	if (!json || !app_job_reserve("network", true, id)) { cJSON_Delete(json); ESP_LOGW(TAG, "NETWORK_BUSY_OR_INVALID"); return true; }
	if (!app_job_submit(id, import_network, json, delete_json)) { cJSON_Delete(json); app_job_fail(id, "QUEUE_FAILED"); }
	return true;
}
