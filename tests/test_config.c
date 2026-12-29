#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "nvs.h"
static char *committed, *pending;
static bool fail_commit;
esp_err_t nvs_open_from_partition(const char *partition,const char *space,int mode,nvs_handle_t *handle) { (void)mode;assert(!strcmp(partition,"app_cfg")&&!strcmp(space,"config"));*handle=1;return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t handle,const char *key,char *value,size_t *length) { (void)handle;(void)key;if(!committed)return ESP_FAIL;if(value)memcpy(value,committed,strlen(committed)+1);*length=strlen(committed)+1;return ESP_OK; }
esp_err_t nvs_set_str(nvs_handle_t handle,const char *key,const char *value) { (void)handle;(void)key;free(pending);pending=strdup(value);return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void)handle;if(fail_commit)return ESP_FAIL;free(committed);committed=pending;pending=NULL;return ESP_OK; }
static cJSON *device(cJSON *root) { return cJSON_GetObjectItem(root,"device"); }
static void save(cJSON *root) { char error[96]={0};assert(app_config_save(root,error,sizeof(error)));cJSON_Delete(root); }
static void rejected(cJSON *root,const char *expected) { char error[96]={0};assert(!app_config_save(root,error,sizeof(error)));assert(!strcmp(error,expected));cJSON_Delete(root); }
int main(void)
{
 assert(app_config_init()==ESP_OK);app_device_t running;
 assert(app_config_device(&running)&&running.auth_enabled&&!running.read_only&&!strcmp(running.serial,"none"));
 cJSON *cfg=app_config_read(true);assert(!cJSON_HasObjectItem(cfg,"profiles")&&!cJSON_HasObjectItem(device(cfg),"secret"));
 assert(!cJSON_HasObjectItem(cJSON_GetObjectItem(cfg,"network"),"password"));
 cJSON_AddStringToObject(device(cfg),"secret","x");cJSON_ReplaceItemInObject(device(cfg),"deviceId",cJSON_CreateString("saved-immediately"));save(cfg);
 assert(app_config_device(&running)&&!strcmp(running.device_id,"saved-immediately"));assert(app_config_credentials_match("saved-immediately","x"));
 cfg=app_config_read(true);save(cfg);assert(app_config_credentials_match("saved-immediately","x"));
 char long_secret[4097];memset(long_secret,'s',sizeof(long_secret)-1);long_secret[4096]=0;
 cfg=app_config_read(true);cJSON_AddStringToObject(device(cfg),"secret",long_secret);save(cfg);assert(app_config_credentials_match("saved-immediately",long_secret));
 cfg=app_config_read(true);cJSON_AddStringToObject(device(cfg),"secret","");rejected(cfg,"SECRET_REQUIRED");
 cfg=app_config_read(true);cJSON_SetNumberValue(cJSON_GetObjectItem(cfg,"revision"),0);rejected(cfg,"CONFIG_CONFLICT");
 cfg=app_config_read(true);cJSON_ReplaceItemInObject(cJSON_GetObjectItem(device(cfg),"serial"),"baudRate",cJSON_CreateNumber(38400.5));rejected(cfg,"INVALID_SERIAL_PARAMETERS");
 cfg=app_config_read(true);cJSON_ReplaceItemInObject(cJSON_GetObjectItem(device(cfg),"serial"),"type",cJSON_CreateString("unknown"));rejected(cfg,"INVALID_SERIAL_TYPE");
 cfg=app_config_read(true);cJSON_ReplaceItemInObject(device(cfg),"deviceId",cJSON_CreateString("must-not-apply"));fail_commit=true;rejected(cfg,"CONFIG_SAVE_FAILED");fail_commit=false;
 assert(app_config_device(&running)&&!strcmp(running.device_id,"saved-immediately")&&app_config_credentials_match("saved-immediately",long_secret));
 cfg=app_config_read(true);cJSON_ReplaceItemInObject(device(cfg),"authEnabled",cJSON_CreateBool(false));cJSON_AddStringToObject(device(cfg),"secret","");save(cfg);assert(app_config_device(&running)&&!running.auth_enabled);
 cfg=app_config_read(true);cJSON_ReplaceItemInObject(device(cfg),"authEnabled",cJSON_CreateBool(true));rejected(cfg,"SECRET_REQUIRED");
 app_network_t network={.ssid="test-wifi",.password="test-password",.ip_mode="static",.ip="192.168.10.113",.netmask="255.255.255.0",.gateway="192.168.10.1",.dns="192.168.10.1"},saved;
 assert(app_config_set_network(&network));assert(app_config_network(&saved)&&!memcmp(&network,&saved,sizeof(saved)));
 assert(app_config_init()==ESP_OK);assert(app_config_network(&saved)&&!strcmp(saved.ip_mode,"static"));
 strcpy(network.ip,"192.168.10.114");fail_commit=true;assert(!app_config_set_network(&network));fail_commit=false;
 assert(app_config_network(&saved)&&!strcmp(saved.ip,"192.168.10.113"));
 /* Schema-1 migration keeps the running snapshot, not an unactivated draft. */
 cfg=app_config_read(false);cJSON *legacy=cJSON_Duplicate(device(cfg),true);
 cJSON_AddStringToObject(legacy,"id","old");cJSON_AddStringToObject(legacy,"name","Old group");
 cJSON_ReplaceItemInObject(legacy,"deviceId",cJSON_CreateString("legacy-running"));cJSON_ReplaceItemInObject(legacy,"secret",cJSON_CreateString("legacy-key"));
 cJSON_DeleteItemFromObject(legacy,"authEnabled");cJSON_DeleteItemFromObject(cJSON_GetObjectItem(legacy,"serial"),"type");
 cJSON_AddItemToObject(cfg,"appliedProfile",legacy);cJSON *list=cJSON_AddArrayToObject(cfg,"profiles");cJSON_AddItemToArray(list,cJSON_Duplicate(legacy,true));
 cJSON_AddStringToObject(cfg,"activeProfileId","old");cJSON_DeleteItemFromObject(cfg,"device");cJSON_SetNumberValue(cJSON_GetObjectItem(cfg,"schemaVersion"),1);
 free(committed);committed=cJSON_PrintUnformatted(cfg);cJSON_Delete(cfg);
 assert(app_config_init()==ESP_OK);assert(app_config_device(&running)&&running.auth_enabled&&!strcmp(running.device_id,"legacy-running"));
 assert(app_config_credentials_match("legacy-running","legacy-key"));assert(app_config_network(&saved)&&!strcmp(saved.ip,"192.168.10.113"));
 cfg=app_config_read(true);assert(!cJSON_HasObjectItem(cfg,"profiles")&&!cJSON_HasObjectItem(device(cfg),"name"));save(cfg);
 /* The recovery boot clears the config namespace before loading fresh defaults. */
 free(committed);committed=NULL;assert(app_config_init()==ESP_OK);
 assert(app_config_device(&running)&&running.auth_enabled&&!strcmp(running.serial,"none"));
 assert(!app_config_credentials_match("esp32","legacy-key"));
 free(committed);free(pending);puts("PASS: single settings, immediate save, nonempty/long secrets, auth switch, write failure, static IP and legacy running-state migration");
}
