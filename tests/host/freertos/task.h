#pragma once
#include <stddef.h>
#define pdPASS 1
#define pdMS_TO_TICKS(milliseconds) (milliseconds)
int xTaskCreate(void (*function)(void *), const char *name, unsigned stack_size, void *argument, unsigned priority, void *handle);
void vTaskDelay(unsigned ticks);
