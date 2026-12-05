#pragma once

#include <stdint.h>

typedef void (*esp_timer_cb_t)(void *arg);
typedef struct esp_timer *esp_timer_handle_t;

typedef struct {
    esp_timer_cb_t callback;
    const char *name;
} esp_timer_create_args_t;

int esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
int esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us);
int esp_timer_delete(esp_timer_handle_t timer);
int64_t esp_timer_get_time(void);
