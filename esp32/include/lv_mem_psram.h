// LVGL's memory goes to PSRAM. Plain malloc puts small blocks (< 16 KB) in internal RAM,
// and the pad's thousands of small LVGL objects would use up the internal RAM that Wi-Fi
// and the network sockets need ("PC not reachable" / Wi-Fi start failing with NO_MEM).
#pragma once
#include <stddef.h>
#include "esp_heap_caps.h"

static inline void *lv_psram_alloc(size_t n) {
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}
static inline void *lv_psram_realloc(void *p, size_t n) {
    void *q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return q ? q : heap_caps_realloc(p, n, MALLOC_CAP_8BIT);
}
static inline void lv_psram_free(void *p) { heap_caps_free(p); }
