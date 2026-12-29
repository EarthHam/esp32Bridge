/* Read USB descriptors on the computer without claiming interfaces or changing configuration. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include <libusb.h>
#include "usb_descriptors.h"

int main(int argc, char **argv)
{
	if (argc != 2) { fprintf(stderr, "Usage: inspect-aioc OUTPUT-DESCRIPTOR.bin\n"); return 2; }
	libusb_context *context = NULL;
	int result = libusb_init(&context);
	if (result < 0) { fprintf(stderr, "USB init: %s\n", libusb_error_name(result)); return 1; }
	libusb_device **devices = NULL;
	ssize_t count = libusb_get_device_list(context, &devices);
	int status = 1;
	for (ssize_t i = 0; i < count; i++) {
		struct libusb_device_descriptor descriptor;
		if (libusb_get_device_descriptor(devices[i], &descriptor) < 0 || descriptor.idVendor != 0x1209 || descriptor.idProduct != 0x7388) continue;
		printf("AIOC vid=%04x pid=%04x USB=%04x speed=%d control_mps=%u\n",
			descriptor.idVendor, descriptor.idProduct, descriptor.bcdUSB, libusb_get_device_speed(devices[i]), descriptor.bMaxPacketSize0);
		libusb_device_handle *handle = NULL;
		result = libusb_open(devices[i], &handle);
		if (result < 0) { fprintf(stderr, "Open AIOC: %s\n", libusb_error_name(result)); break; }
		uint8_t bytes[4096];
		result = libusb_control_transfer(handle, 0x80, LIBUSB_REQUEST_GET_DESCRIPTOR, 2 << 8, 0, bytes, sizeof(bytes), 3000);
		libusb_close(handle);
		if (result < 0) { fprintf(stderr, "Read configuration: %s\n", libusb_error_name(result)); break; }
		aioc_layout_t layout;
		if (!aioc_parse_configuration(bytes, result, &layout)) { fprintf(stderr, "Invalid configuration\n"); break; }
		printf("Configuration bytes=%d UAC=%04x audio_control=%u\n", result, layout.audio_version, layout.audio_control);
		printf("MIC itf=%u alt=%u ep=%02x mps=%u interval=%u channels=%u bytes=%u bits=%u clock=%u\n",
			layout.microphone.interface, layout.microphone.alternate, layout.microphone.address, layout.microphone.max_packet,
			layout.microphone.interval, layout.microphone.channels, layout.microphone.sample_bytes, layout.microphone.sample_bits, layout.microphone.clock);
		printf("SPEAKER itf=%u alt=%u ep=%02x mps=%u interval=%u channels=%u bytes=%u bits=%u clock=%u\n",
			layout.speaker.interface, layout.speaker.alternate, layout.speaker.address, layout.speaker.max_packet,
			layout.speaker.interval, layout.speaker.channels, layout.speaker.sample_bytes, layout.speaker.sample_bits, layout.speaker.clock);
		printf("FEEDBACK ep=%02x mps=%u interval=%u\n", layout.feedback.address, layout.feedback.max_packet, layout.feedback.interval);
		printf("CDC control=%u data=%u IN=%02x OUT=%02x notification=%02x\n",
			layout.cdc_control, layout.cdc_data, layout.serial_in.address, layout.serial_out.address, layout.notification);
		FILE *output = fopen(argv[1], "wb");
		if (!output) { perror("Output descriptor"); break; }
		size_t written = fwrite(bytes, 1, result, output);
		int closed = fclose(output);
		if (written != (size_t)result || closed != 0) { fprintf(stderr, "Could not save complete descriptor\n"); break; }
		printf("COMPUTER_ENUMERATION_PASS; no configuration, interface, UART or PTT changes requested\n");
		status = 0;
		break;
	}
	if (count < 0) fprintf(stderr, "List USB devices: %s\n", libusb_error_name((int)count));
	if (devices) libusb_free_device_list(devices, 1);
	libusb_exit(context);
	return status;
}
