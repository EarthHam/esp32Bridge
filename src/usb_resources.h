#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "usb_descriptors.h"
#include "app_config.h"

#define USB_DEVICE_LIMIT 8
#define USB_RX_FIFO_WORDS 80
#define USB_NPTX_FIFO_WORDS 16
#define USB_PTX_FIFO_WORDS 96
#define USB_INPUT_PACKET_LIMIT ((USB_RX_FIFO_WORDS - 2) * 4)
#define USB_OUTPUT_PACKET_LIMIT (USB_PTX_FIFO_WORDS * 4)

typedef struct {
	void *handle; /* Owner-only USB handle; the planner never dereferences it. */
	bool online, gone, hub;
	uint8_t address, parent, port, counts[16][8], claimed[16], alternates[16];
	uint16_t vid, pid;
	char name[96], serial[96], path[64], key[160], port_key[128];
	aioc_layout_t layout;
} usb_resource_device_t;

bool usb_device_is_aioc(const usb_resource_device_t *record);
bool usb_device_is_ch34x(const usb_resource_device_t *record);
bool usb_device_is_uvk1(const usb_resource_device_t *record);
bool usb_device_is_uvk1_cdc(const usb_resource_device_t *record);
bool usb_device_is_cdc(const usb_resource_device_t *record);
bool usb_serial_uses_uvk1(const app_device_t *device, const usb_resource_device_t *record);
bool usb_pcm_supported(const aioc_endpoint_t *endpoint);
void usb_devices_update_keys(usb_resource_device_t records[USB_DEVICE_LIMIT]);
usb_resource_device_t *usb_devices_resolve(usb_resource_device_t records[USB_DEVICE_LIMIT], const char *key);
cJSON *usb_profile_plan(usb_resource_device_t records[USB_DEVICE_LIMIT], const app_device_t *profile, bool audio, bool serial, bool include_current);
