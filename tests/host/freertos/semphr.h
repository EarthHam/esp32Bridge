#pragma once
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (void *)1; }
static inline void xSemaphoreTake(SemaphoreHandle_t value, int wait) { (void)value; (void)wait; }
static inline void xSemaphoreGive(SemaphoreHandle_t value) { (void)value; }
