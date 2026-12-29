#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "usb_resources.h"

static usb_resource_device_t devices[USB_DEVICE_LIMIT];
static app_device_t profile;
static void reset(void)
{
	memset(devices, 0, sizeof(devices)); memset(&profile, 0, sizeof(profile));
	strcpy(profile.input, "aioc"); strcpy(profile.output, "aioc"); strcpy(profile.serial, "aioc");
}
static void aioc(unsigned index, uint8_t address, uint8_t parent, uint8_t port)
{
	usb_resource_device_t *d = &devices[index];
	d->online = true; d->address = address; d->parent = parent; d->port = port; d->vid = 0x1209; d->pid = 0x7388;
	snprintf(d->serial, sizeof(d->serial), "fixture-%u", index);
	d->layout.audio_version = 0x200;
	d->layout.microphone = (aioc_endpoint_t){.interface=2,.alternate=1,.address=0x81,.max_packet=98,.interval=1,.channels=1,.sample_bytes=2,.sample_bits=16,.rate_48000=true,.clock=24};
	d->layout.speaker = d->layout.microphone; d->layout.speaker.interface = 1; d->layout.speaker.address = 2; d->layout.speaker.clock = 8;
	d->counts[2][1] = 1; d->counts[1][1] = 2;
	d->layout.cdc_control = 4; d->layout.cdc_data = 5; d->counts[4][0] = 1; d->counts[5][0] = 2;
	d->layout.serial_in = (aioc_endpoint_t){.interface=5,.address=0x84,.max_packet=64};
	d->layout.serial_out = (aioc_endpoint_t){.interface=5,.address=4,.max_packet=64};
}
static void hub(unsigned index, uint8_t address, uint8_t parent, uint8_t port)
{
	devices[index].online = devices[index].hub = true; devices[index].address = address; devices[index].parent = parent; devices[index].port = port;
}
static void expect(bool allowed, const char *error, unsigned base, unsigned extra, bool current)
{
	usb_devices_update_keys(devices);
	cJSON *result = usb_profile_plan(devices, &profile, true, true, current);
	assert(result); if(cJSON_IsTrue(cJSON_GetObjectItem(result,"allowed")) != allowed) fprintf(stderr,"Expected allowed=%d error=%s actual=%s\n",allowed,error,cJSON_GetObjectItem(result,"error")->valuestring); assert(cJSON_IsTrue(cJSON_GetObjectItem(result,"allowed")) == allowed);
	const char *actual = cJSON_GetObjectItem(result,"error")->valuestring;
	if (strcmp(actual,error)) fprintf(stderr,"Expected %s, actual %s\n",error,actual);
	assert(!strcmp(actual,error));
	assert(cJSON_GetNumberValue(cJSON_GetObjectItem(result,"baseChannels")) == base);
	assert(cJSON_GetNumberValue(cJSON_GetObjectItem(result,"endpointChannels")) == extra);
	assert(cJSON_GetNumberValue(cJSON_GetObjectItem(result,"reservedChannels")) == 1);
	cJSON_Delete(result);
}
int main(void)
{
	reset(); aioc(0,1,0,1); expect(true,"",1,6,false);
	devices[0].claimed[1] = 1; devices[0].alternates[1] = 1; expect(true,"",1,6,true);
	reset(); hub(0,1,0,1); aioc(1,2,1,1); expect(false,"USB_CHANNELS_INSUFFICIENT",3,6,false);
	strcpy(profile.output,"none"); expect(true,"",3,4,false);
	reset(); hub(0,1,0,1); hub(1,2,1,1); aioc(2,3,1,2);
	for(unsigned i=3;i<6;i++){devices[i].online=true;devices[i].address=i+1;devices[i].parent=2;devices[i].port=i;}
	expect(false,"USB_CHANNELS_INSUFFICIENT",8,6,false);
	strcpy(profile.input,"none");strcpy(profile.output,"none");strcpy(profile.serial,"none");expect(false,"USB_CHANNELS_INSUFFICIENT",8,0,false);
	reset(); aioc(0,1,0,1); aioc(1,2,0,2); usb_devices_update_keys(devices);assert(!usb_devices_resolve(devices,"aioc"));
	strcpy(devices[1].serial,devices[0].serial);usb_devices_update_keys(devices);assert(strcmp(devices[0].key,devices[1].key));assert(strstr(devices[0].key,":port:"));
	strcpy(profile.input,devices[0].key);strcpy(profile.output,"none");strcpy(profile.serial,"none");expect(true,"",2,1,false);
	devices[0].gone=true;expect(false,"INPUT_DEVICE_MISSING",2,0,false);
	reset(); aioc(0,1,0,1);devices[0].layout.speaker.channels=2;devices[0].layout.speaker.max_packet=384;expect(true,"",1,6,false);
	devices[0].layout.speaker.max_packet=385;expect(false,"OUTPUT_FORMAT_UNSUPPORTED",1,4,false);
	reset();aioc(0,1,0,1);devices[0].layout.microphone.max_packet=313;expect(false,"INPUT_FORMAT_UNSUPPORTED",1,5,false);
	reset();aioc(0,1,0,1);strcpy(profile.input,"none");strcpy(profile.output,"none");devices[0].layout.cdc_control=255;expect(false,"SERIAL_ENDPOINTS_UNSUPPORTED",1,0,false);
	reset();aioc(0,1,0,1);devices[0].claimed[1]=1;devices[0].alternates[1]=255;expect(false,"USB_INTERFACE_STATE_INVALID",1,6,true);
	/* UV-K1's single CDC pipe serves receive audio and KISS/CAT once. */
	reset();aioc(0,1,0,1);devices[0].vid=0x36b7;devices[0].pid=0xffff;
	strcpy(profile.input,"uvk1");strcpy(profile.output,"none");strcpy(profile.serial,"uvk1");
	expect(true,"",1,3,false);
	strcpy(profile.serial,"missing");expect(false,"SERIAL_DEVICE_MISSING",1,3,false);strcpy(profile.serial,"uvk1");
	strcpy(profile.serial_type,"serial");expect(false,"UVK1_SERIAL_TYPE_REQUIRED",1,3,false);strcpy(profile.serial_type,"auto");
	devices[0].claimed[4]=1;devices[0].claimed[5]=1;expect(true,"",1,3,true);
	strcpy(profile.serial,"none");expect(true,"",1,3,false);
	strcpy(profile.output,"uvk1");expect(false,"OUTPUT_FORMAT_UNSUPPORTED",1,5,false);
	strcpy(profile.output,"none");devices[0].layout.cdc_control=255;expect(false,"SERIAL_ENDPOINTS_UNSUPPORTED",1,0,false);
	devices[0].layout.cdc_control=4;strcpy(profile.serial,"aioc");aioc(1,2,0,2);expect(false,"UVK1_SHARED_DEVICE_REQUIRED",2,6,false);
	reset();aioc(0,1,0,1);devices[0].vid=0x36b7;devices[0].pid=1;
	memset(&devices[0].layout.microphone,0,sizeof(devices[0].layout.microphone));
	memset(&devices[0].layout.speaker,0,sizeof(devices[0].layout.speaker));
	assert(!usb_device_is_uvk1(&devices[0]) && usb_device_is_uvk1_cdc(&devices[0]));
	strcpy(profile.input,"none");strcpy(profile.output,"none");strcpy(profile.serial,"uvk1");expect(true,"",1,3,false);
	strcpy(profile.input,"uvk1");expect(false,"INPUT_FORMAT_UNSUPPORTED",1,3,false);
	reset();aioc(0,1,0,1);devices[0].vid=0x9999;devices[0].pid=0x1234;
	strcpy(profile.input,"none");strcpy(profile.output,"none");strcpy(profile.serial,devices[0].key);
	usb_devices_update_keys(devices);strcpy(profile.serial,devices[0].key);expect(true,"",1,3,false);
	strcpy(profile.serial_type,"uvk1");expect(false,"SERIAL_TYPE_MISMATCH",1,0,false);
	puts("PASS: direct AIOC, Hub topology, six-device exhaustion, reserved channel, shared claims, stable bindings and FIFO/interface bounds");
}
