#include "core/esp_cockpit_osal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/platform_util.h"
#else
#include <openssl/rand.h>
#include <pthread.h>

static pthread_mutex_t s_mock_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_mock_mono_enabled = false;
static int64_t s_mock_mono_us = 0;
static bool s_mock_utc_enabled = false;
static int64_t s_mock_utc_sec = 0;
#endif

esp_err_t cockpit_mutex_init(cockpit_mutex_t *m)
{
    if (m == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    *m = xSemaphoreCreateMutex();
    return (*m != NULL) ? ESP_OK : ESP_ERR_NO_MEM;
#else
    if (pthread_mutex_init(&m->mu, NULL) != 0) {
        m->initialized = false;
        return ESP_ERR_NO_MEM;
    }
    m->initialized = true;
    return ESP_OK;
#endif
}

void cockpit_mutex_destroy(cockpit_mutex_t *m)
{
    if (m == NULL) {
        return;
    }
#ifdef ESP_PLATFORM
    if (*m != NULL) {
        vSemaphoreDelete(*m);
        *m = NULL;
    }
#else
    if (m->initialized) {
        pthread_mutex_destroy(&m->mu);
        m->initialized = false;
    }
#endif
}

void cockpit_mutex_lock(cockpit_mutex_t *m)
{
#ifdef ESP_PLATFORM
    (void)xSemaphoreTake(*m, portMAX_DELAY);
#else
    (void)pthread_mutex_lock(&m->mu);
#endif
}

void cockpit_mutex_unlock(cockpit_mutex_t *m)
{
#ifdef ESP_PLATFORM
    (void)xSemaphoreGive(*m);
#else
    (void)pthread_mutex_unlock(&m->mu);
#endif
}

void *cockpit_alloc_psram_preferred(size_t size)
{
    const size_t alloc_sz = (size == 0u) ? 1u : size;
#ifdef ESP_PLATFORM
    return heap_caps_malloc_prefer(
        alloc_sz,
        2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    return malloc(alloc_sz);
#endif
}

void *cockpit_calloc_psram_preferred(size_t count, size_t size)
{
    if (count == 0u || size == 0u) {
        void *p = cockpit_alloc_psram_preferred(1u);
        if (p != NULL) {
            memset(p, 0, 1u);
        }
        return p;
    }
    if (count > SIZE_MAX / size) {
        return NULL;
    }
    const size_t total = count * size;
    void *p = cockpit_alloc_psram_preferred(total);
    if (p != NULL) {
        memset(p, 0, total);
    }
    return p;
}

void cockpit_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
#ifdef ESP_PLATFORM
    heap_caps_free(ptr);
#else
    free(ptr);
#endif
}

char *cockpit_strdup(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    const size_t len = strlen(s);
    char *copy = (char *)cockpit_alloc_psram_preferred(len + 1u);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1u);
    return copy;
}

uint8_t *cockpit_memdup(const void *src, size_t len)
{
    if (src == NULL || len == 0u) {
        return NULL;
    }
    uint8_t *copy = (uint8_t *)cockpit_alloc_psram_preferred(len);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, src, len);
    return copy;
}

int64_t cockpit_time_us(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time();
#else
    pthread_mutex_lock(&s_mock_clock_lock);
    const bool mocked = s_mock_mono_enabled;
    const int64_t mock_val = s_mock_mono_us;
    pthread_mutex_unlock(&s_mock_clock_lock);
    if (mocked) {
        return mock_val;
    }
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((int64_t)ts.tv_sec * 1000000LL) + ((int64_t)ts.tv_nsec / 1000LL);
#endif
}

int64_t cockpit_time_utc_sec(void)
{
#ifndef ESP_PLATFORM
    pthread_mutex_lock(&s_mock_clock_lock);
    const bool mocked = s_mock_utc_enabled;
    const int64_t mock_val = s_mock_utc_sec;
    pthread_mutex_unlock(&s_mock_clock_lock);
    if (mocked) {
        return mock_val;
    }
#endif
    const time_t now = time(NULL);
    return (now == (time_t)-1) ? 0 : (int64_t)now;
}

#ifndef ESP_PLATFORM
void cockpit_osal_host_set_mock_time_us(bool enable, int64_t now_us)
{
    pthread_mutex_lock(&s_mock_clock_lock);
    s_mock_mono_enabled = enable;
    s_mock_mono_us = now_us;
    pthread_mutex_unlock(&s_mock_clock_lock);
}

void cockpit_osal_host_advance_time_us(int64_t delta_us)
{
    pthread_mutex_lock(&s_mock_clock_lock);
    s_mock_mono_us += delta_us;
    pthread_mutex_unlock(&s_mock_clock_lock);
}

void cockpit_osal_host_set_mock_utc_sec(bool enable, int64_t utc_sec)
{
    pthread_mutex_lock(&s_mock_clock_lock);
    s_mock_utc_enabled = enable;
    s_mock_utc_sec = utc_sec;
    pthread_mutex_unlock(&s_mock_clock_lock);
}
#endif

void cockpit_zeroize(void *buf, size_t len)
{
    if (buf == NULL || len == 0u) {
        return;
    }
#ifdef ESP_PLATFORM
    mbedtls_platform_zeroize(buf, len);
#else
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len-- > 0u) {
        *p++ = 0u;
    }
#endif
}

int cockpit_ct_memcmp(const void *a, const void *b, size_t len)
{
    if (len == 0u) {
        return 0;
    }
#ifdef ESP_PLATFORM
    return mbedtls_ct_memcmp(a, b, len);
#else
    const volatile uint8_t *pa = (const volatile uint8_t *)a;
    const volatile uint8_t *pb = (const volatile uint8_t *)b;
    uint8_t diff = 0u;
    for (size_t i = 0u; i < len; i++) {
        diff |= (uint8_t)(pa[i] ^ pb[i]);
    }
    return (int)diff;
#endif
}

esp_err_t cockpit_random_bytes(uint8_t *out, size_t len)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return ESP_OK;
    }
#ifdef ESP_PLATFORM
    esp_fill_random(out, len);
    return ESP_OK;
#else
    if (len > (size_t)0x7FFFFFFF) {
        return ESP_ERR_INVALID_ARG;
    }
    return (RAND_bytes(out, (int)len) == 1) ? ESP_OK : ESP_FAIL;
#endif
}
