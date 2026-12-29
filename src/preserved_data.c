#include "preserved_data.h"
#include <stdio.h>
#include <stdlib.h>
#include "esp_flash.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Read-only COM diagnostic. Original NVS and VFS are never mounted or written. */
void preserved_data_check(void)
{
	const struct { const char *name; uint32_t address, length; } ranges[] = {
		{"nvs", 0x9000, 0x6000}, {"vfs", 0x200000, 0x600000}
	};
	uint8_t *buffer = malloc(4096);
	if (!buffer) { puts("PRESERVED_ERROR NO_MEMORY"); return; }
	for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
		mbedtls_sha256_context context; mbedtls_sha256_init(&context); mbedtls_sha256_starts(&context, 0);
		bool ok = true;
		for (uint32_t offset = 0; offset < ranges[i].length; offset += 4096) {
			if (esp_flash_read(NULL, buffer, ranges[i].address + offset, 4096) != ESP_OK) { ok = false; break; }
			mbedtls_sha256_update(&context, buffer, 4096); vTaskDelay(1);
		}
		uint8_t digest[32]; mbedtls_sha256_finish(&context, digest); mbedtls_sha256_free(&context);
		if (ok) { printf("PRESERVED_HASH %s ", ranges[i].name); for (unsigned j = 0; j < 32; j++) printf("%02x", digest[j]); puts(""); }
		else printf("PRESERVED_ERROR %s\n", ranges[i].name);
	}
	free(buffer);
}
