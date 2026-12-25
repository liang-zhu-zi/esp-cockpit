#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
typedef SemaphoreHandle_t cockpit_mutex_t;
#else
#include <pthread.h>
typedef struct {
    pthread_mutex_t mu;
    bool initialized;
} cockpit_mutex_t;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Mutex helpers (non-recursive). */
esp_err_t cockpit_mutex_init(cockpit_mutex_t *m);
void cockpit_mutex_destroy(cockpit_mutex_t *m);
void cockpit_mutex_lock(cockpit_mutex_t *m);
void cockpit_mutex_unlock(cockpit_mutex_t *m);

/* Memory allocation helpers (PSRAM-preferred on ESP-IDF targets). */
void *cockpit_alloc_psram_preferred(size_t size);
void *cockpit_calloc_psram_preferred(size_t count, size_t size);
void cockpit_free(void *ptr);
char *cockpit_strdup(const char *s);
uint8_t *cockpit_memdup(const void *src, size_t len);

/* Monotonic and UTC clocks. */
int64_t cockpit_time_us(void);
int64_t cockpit_time_utc_sec(void);

#ifndef ESP_PLATFORM
/* Deterministic mock clocks for Linux host unit tests. */
void cockpit_osal_host_set_mock_time_us(bool enable, int64_t now_us);
void cockpit_osal_host_advance_time_us(int64_t delta_us);
void cockpit_osal_host_set_mock_utc_sec(bool enable, int64_t utc_sec);
#endif

/* Security primitives. */
void cockpit_zeroize(void *buf, size_t len);
int cockpit_ct_memcmp(const void *a, const void *b, size_t len);
esp_err_t cockpit_random_bytes(uint8_t *out, size_t len);

/* Unaligned-safe little-endian helpers (zero UB on 1-byte aligned binary embeds). */
static inline uint16_t cockpit_read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t cockpit_read_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t cockpit_read_le64(const uint8_t *p)
{
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static inline void cockpit_write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void cockpit_write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void cockpit_write_le64(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
    p[4] = (uint8_t)((v >> 32) & 0xFFu);
    p[5] = (uint8_t)((v >> 40) & 0xFFu);
    p[6] = (uint8_t)((v >> 48) & 0xFFu);
    p[7] = (uint8_t)((v >> 56) & 0xFFu);
}

#ifdef __cplusplus
}
#endif
