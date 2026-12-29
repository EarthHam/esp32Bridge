#include "app_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

static SemaphoreHandle_t lock;
static nvs_handle_t storage;
static cJSON *configuration;

const char *app_json_string(const cJSON *object, const char *key, const char *fallback)
{
	const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
	return cJSON_IsString(value) ? value->valuestring : fallback;
}
static bool bounded(const char *value, size_t minimum, size_t maximum)
{
	return value && strlen(value) >= minimum && strlen(value) <= maximum;
}
static cJSON *defaults(void)
{
	cJSON *root = cJSON_Parse("{\"schemaVersion\":2,\"revision\":1,\"network\":{\"ssid\":\"\",\"password\":\"\",\"hostname\":\"esp32-aioc\"},\"device\":{\"deviceId\":\"esp32\",\"authEnabled\":true,\"audio\":{\"input\":\"none\",\"output\":\"none\",\"channel\":\"average\"},\"serial\":{\"device\":\"none\",\"type\":\"auto\",\"baudRate\":115200,\"dataBits\":8,\"stopBits\":1,\"parity\":\"none\",\"readOnly\":false,\"controls\":\"disabled\"}}}");
	if (!root) return NULL;
	char secret[49];
	for (unsigned i = 0; i < 6; i++) snprintf(secret + 8 * i, 9, "%08lx", (unsigned long)esp_random());
	cJSON_AddStringToObject(cJSON_GetObjectItem(root,"device"), "secret", secret);
	return root;
}
static bool persist(cJSON *next)
{
	char *text = cJSON_PrintUnformatted(next);
	if (!text) return false;
	bool valid = strlen(text) <= 16384 && nvs_set_str(storage,"active",text) == ESP_OK && nvs_commit(storage) == ESP_OK;
	free(text);
	if (!valid) return false;
	cJSON_Delete(configuration); configuration = next; return true;
}
esp_err_t app_config_init(void)
{
	lock = xSemaphoreCreateMutex();
	if (!lock) return ESP_ERR_NO_MEM;
	esp_err_t result = nvs_open_from_partition("app_cfg","config",NVS_READWRITE,&storage);
	if (result != ESP_OK) return result;
	size_t size = 0;
	if (nvs_get_str(storage,"active",NULL,&size) == ESP_OK && size <= 16385) {
		char *text = malloc(size);
		if (!text) return ESP_ERR_NO_MEM;
		if (nvs_get_str(storage,"active",text,&size) == ESP_OK) configuration = cJSON_Parse(text);
		free(text);
		if (!configuration) return ESP_ERR_INVALID_VERSION;
		int schema = cJSON_GetNumberValue(cJSON_GetObjectItem(configuration,"schemaVersion"));
		if (schema == 1) {
			cJSON *running = cJSON_GetObjectItem(configuration,"appliedProfile");
			if (!cJSON_IsObject(running)) return ESP_ERR_INVALID_VERSION;
			cJSON_AddItemToObject(configuration,"device",cJSON_Duplicate(running,true));
			cJSON_DeleteItemFromObject(configuration,"profiles");
			cJSON_DeleteItemFromObject(configuration,"appliedProfile");
			cJSON_DeleteItemFromObject(configuration,"activeProfileId");
			cJSON_SetNumberValue(cJSON_GetObjectItem(configuration,"schemaVersion"),2);
		} else if (schema != 2) return ESP_ERR_INVALID_VERSION;
	} else {
		cJSON *initial = defaults();
		if (!initial || !persist(initial)) { cJSON_Delete(initial); return ESP_FAIL; }
	}
	cJSON *device = cJSON_GetObjectItem(configuration,"device");
	if (!cJSON_IsObject(device)) return ESP_ERR_INVALID_VERSION;
	cJSON_DeleteItemFromObject(device,"id"); cJSON_DeleteItemFromObject(device,"name");
	if (!cJSON_HasObjectItem(device,"authEnabled")) cJSON_AddBoolToObject(device,"authEnabled",true);
	cJSON *serial = cJSON_GetObjectItem(device,"serial");
	if (!cJSON_HasObjectItem(serial,"type")) cJSON_AddStringToObject(serial,"type","auto");
	cJSON *network = cJSON_GetObjectItem(configuration,"network");
	const char *fields[] = {"ipMode","ip","netmask","gateway","dns","dns2"};
	for (unsigned i=0; i<sizeof(fields)/sizeof(fields[0]); i++)
		if (!cJSON_HasObjectItem(network,fields[i])) cJSON_AddStringToObject(network,fields[i],i?"":"dhcp");
	return ESP_OK;
}
cJSON *app_config_read(bool redact)
{
	xSemaphoreTake(lock,portMAX_DELAY); cJSON *copy = cJSON_Duplicate(configuration,true); xSemaphoreGive(lock);
	if (!copy || !redact) return copy;
	cJSON *network = cJSON_GetObjectItem(copy,"network"), *device = cJSON_GetObjectItem(copy,"device");
	bool present = strlen(app_json_string(network,"password","")) > 0;
	cJSON_DeleteItemFromObject(network,"password"); cJSON_AddBoolToObject(network,"hasPassword",present);
	present = strlen(app_json_string(device,"secret","")) > 0;
	cJSON_DeleteItemFromObject(device,"secret"); cJSON_AddBoolToObject(device,"hasSecret",present);
	return copy;
}
static void device_value(const cJSON *value, app_device_t *device)
{
	memset(device,0,sizeof(*device));
	#define COPY(field, object, key, fallback) snprintf(device->field,sizeof(device->field),"%s",app_json_string(object,key,fallback))
	COPY(device_id,value,"deviceId","");
	cJSON *audio = cJSON_GetObjectItem(value,"audio"), *serial = cJSON_GetObjectItem(value,"serial");
	COPY(input,audio,"input","none"); COPY(output,audio,"output","none"); COPY(channel,audio,"channel","average");
	COPY(serial,serial,"device","none"); COPY(serial_type,serial,"type","auto");
	COPY(parity,serial,"parity","none"); COPY(controls,serial,"controls","disabled");
	device->baud=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"baudRate"));
	device->data_bits=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"dataBits"));
	device->stop_bits=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"stopBits"));
	device->read_only=cJSON_IsTrue(cJSON_GetObjectItem(serial,"readOnly"));
	device->auth_enabled=!cJSON_IsFalse(cJSON_GetObjectItem(value,"authEnabled"));
	#undef COPY
}
static bool validate(cJSON *value, char *error, size_t capacity)
{
	const char *code = NULL;
	cJSON *audio=cJSON_GetObjectItem(value,"audio"), *serial=cJSON_GetObjectItem(value,"serial"), *auth=cJSON_GetObjectItem(value,"authEnabled"), *secret=cJSON_GetObjectItem(value,"secret");
	if (!cJSON_IsObject(value) || !cJSON_IsObject(audio) || !cJSON_IsObject(serial)) code="INVALID_DEVICE_CONFIG";
	else if (!bounded(app_json_string(value,"deviceId",""),1,32)) code="INVALID_DEVICE_ID";
	else if (!cJSON_IsBool(auth) || !cJSON_IsString(secret)) code="INVALID_AUTH_CONFIG";
	else if (cJSON_IsTrue(auth) && !secret->valuestring[0]) code="SECRET_REQUIRED";
	else if (!bounded(app_json_string(audio,"input",""),1,159) || !bounded(app_json_string(audio,"output",""),1,159) || !bounded(app_json_string(serial,"device",""),1,159)) code="INVALID_DEVICE_BINDING";
	else {
		const char *channel=app_json_string(audio,"channel",""), *type=app_json_string(serial,"type","auto"), *parity=app_json_string(serial,"parity",""), *controls=app_json_string(serial,"controls","");
		double baud=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"baudRate"));
		double bits=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"dataBits"));
		double stops=cJSON_GetNumberValue(cJSON_GetObjectItem(serial,"stopBits"));
		if (strcmp(channel,"average") && strcmp(channel,"left") && strcmp(channel,"right")) code="INVALID_AUDIO_CHANNEL";
		else if (strcmp(type,"auto") && strcmp(type,"serial") && strcmp(type,"uvk1")) code="INVALID_SERIAL_TYPE";
		else if (!(baud>=300 && baud<=921600 && baud==(uint32_t)baud) || (bits!=7 && bits!=8) || (stops!=1 && stops!=2) ||
			(strcmp(parity,"none") && strcmp(parity,"odd") && strcmp(parity,"even")) ||
			(strcmp(controls,"disabled") && strcmp(controls,"manual")) || !cJSON_IsBool(cJSON_GetObjectItem(serial,"readOnly"))) code="INVALID_SERIAL_PARAMETERS";
	}
	if (code) snprintf(error,capacity,"%s",code);
	return !code;
}
static cJSON *candidate_locked(const cJSON *candidate, char *error, size_t capacity)
{
	if (cJSON_GetNumberValue(cJSON_GetObjectItem(candidate,"revision")) != cJSON_GetNumberValue(cJSON_GetObjectItem(configuration,"revision"))) { snprintf(error,capacity,"CONFIG_CONFLICT"); return NULL; }
	cJSON *value=cJSON_Duplicate(cJSON_GetObjectItem(candidate,"device"),true);
	if (!value) { snprintf(error,capacity,"INVALID_DEVICE_CONFIG"); return NULL; }
	if (!cJSON_HasObjectItem(value,"secret")) cJSON_AddStringToObject(value,"secret",app_json_string(cJSON_GetObjectItem(configuration,"device"),"secret",""));
	cJSON_DeleteItemFromObject(value,"hasSecret");
	cJSON_DeleteItemFromObject(value,"id"); cJSON_DeleteItemFromObject(value,"name");
	if (!validate(value,error,capacity)) { cJSON_Delete(value); return NULL; }
	return value;
}
bool app_config_candidate(const cJSON *candidate, app_device_t *device, char *error, size_t capacity)
{
	xSemaphoreTake(lock,portMAX_DELAY); cJSON *value=candidate_locked(candidate,error,capacity);
	if (value) device_value(value,device);
	xSemaphoreGive(lock); cJSON_Delete(value); return value != NULL;
}
bool app_config_save(cJSON *candidate, char *error, size_t capacity)
{
	xSemaphoreTake(lock,portMAX_DELAY);
	cJSON *value=candidate_locked(candidate,error,capacity), *next=NULL;
	bool success=false;
	if (value) {
		next=cJSON_Duplicate(configuration,true);
		if (next) {
			cJSON_ReplaceItemInObject(next,"device",value); value=NULL;
			cJSON_SetNumberValue(cJSON_GetObjectItem(next,"revision"),cJSON_GetNumberValue(cJSON_GetObjectItem(next,"revision"))+1);
			char *text=cJSON_PrintUnformatted(next);
			if (!text || strlen(text)>16384) snprintf(error,capacity,"CONFIG_TOO_LARGE");
			else success=persist(next);
			free(text);
		}
	}
	if (!success) { cJSON_Delete(next); if (!error[0]) snprintf(error,capacity,"CONFIG_SAVE_FAILED"); }
	cJSON_Delete(value); xSemaphoreGive(lock); return success;
}
bool app_config_device(app_device_t *device)
{
	xSemaphoreTake(lock,portMAX_DELAY); cJSON *value=cJSON_GetObjectItem(configuration,"device");
	if (value) device_value(value,device);
	xSemaphoreGive(lock); return value != NULL;
}
bool app_config_network(app_network_t *network)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	char error[64];
	bool valid = network_settings_parse(cJSON_GetObjectItem(configuration, "network"), NULL, network, error, sizeof(error));
	xSemaphoreGive(lock);
	return valid;
}

bool app_config_set_network(const app_network_t *network)
{
	cJSON *value = network_settings_json(network);
	app_network_t checked; char error[64];
	if (!value || !network_settings_parse(value, NULL, &checked, error, sizeof(error))) { cJSON_Delete(value); return false; }
	xSemaphoreTake(lock, portMAX_DELAY);
	cJSON *next = cJSON_Duplicate(configuration, true);
	if (!next) { cJSON_Delete(value); xSemaphoreGive(lock); return false; }
	cJSON *old = cJSON_GetObjectItem(next, "network");
	if (cJSON_HasObjectItem(old, "hostname")) cJSON_AddStringToObject(value, "hostname", app_json_string(old, "hostname", "esp32-aioc"));
	cJSON_ReplaceItemInObject(next, "network", value);
	cJSON_SetNumberValue(cJSON_GetObjectItem(next, "revision"), cJSON_GetNumberValue(cJSON_GetObjectItem(next, "revision")) + 1);
	bool result = persist(next);
	if (!result) cJSON_Delete(next);
	xSemaphoreGive(lock);
	return result;
}


bool app_config_credentials_match(const char *id, const char *secret)
{
	xSemaphoreTake(lock,portMAX_DELAY);
	cJSON *value=cJSON_GetObjectItem(configuration,"device");
	bool valid=id && secret && !strcmp(id,app_json_string(value,"deviceId","")) && !strcmp(secret,app_json_string(value,"secret",""));
	xSemaphoreGive(lock); return valid;
}
bool app_config_import_credentials(const char *id, const char *secret)
{
	if (!bounded(id,1,32) || !secret || !secret[0]) return false;
	xSemaphoreTake(lock,portMAX_DELAY); cJSON *next=cJSON_Duplicate(configuration,true);
	cJSON *device=next?cJSON_GetObjectItem(next,"device"):NULL;
	bool success=false;
	if (device) {
		cJSON_ReplaceItemInObject(device,"deviceId",cJSON_CreateString(id));
		cJSON_ReplaceItemInObject(device,"secret",cJSON_CreateString(secret));
		success=persist(next);
	}
	if (!success) cJSON_Delete(next);
	xSemaphoreGive(lock); return success;
}
