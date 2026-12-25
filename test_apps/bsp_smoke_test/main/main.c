#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_chip_info.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "mbedtls/constant_time.h"
#include "mbedtls/md.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_ciphersuites.h"
#include "mbedtls/x509.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"
#include "mdns.h"
#include "psa/crypto.h"

static const char *TAG = "BSP-SMOKE";

extern const uint8_t server_cert_pem_start[] asm("_binary_server_cert_pem_start");
extern const uint8_t server_cert_pem_end[] asm("_binary_server_cert_pem_end");
extern const uint8_t server_key_pem_start[] asm("_binary_server_key_pem_start");
extern const uint8_t server_key_pem_end[] asm("_binary_server_key_pem_end");

#define ETH_CONNECTED_BIT BIT0
#define ETH_GOT_IP_BIT    BIT1
#define STA_GOT_IP_BIT    BIT0
#define MAX_WS_CLIENTS    5
#define REC_AP_IF_KEY     "esp_cockpit_rec_ap"
#define REC_AP_SSID       "ESP-Cockpit-RecTest"
#define REC_AP_PASS       "CockpitSmoke#2026"
#define CASE4_CYCLES      20

static EventGroupHandle_t s_eth_events = NULL;
static esp_eth_handle_t s_eth_handle = NULL;
static esp_netif_t *s_eth_netif = NULL;
static volatile uint32_t s_eth_disconnects = 0;
static char s_eth_ip_str[32] = {0};
static volatile uint32_t s_echo_bytes = 0;
static volatile uint32_t s_echo_conns = 0;

static EventGroupHandle_t s_wifi_events = NULL;
static volatile bool s_sta_should_connect = false;
static char s_sta_ip_str[32] = {0};

/* Static ifreq so its lifetime outlives the port-80 recovery httpd instance. */
static struct ifreq s_rec_ifr;

/* Case 6 HTTPS/WSS state. */
static httpd_handle_t s_https_server = NULL;
static char s_https_ip_str[32] = {0};
static SemaphoreHandle_t s_ws_lock = NULL;
static int s_ws_fds[MAX_WS_CLIENTS];
static bool s_ws_client_closed[MAX_WS_CLIENTS];
static SemaphoreHandle_t s_sock_lock = NULL;
static int s_open_sockets = 0;
static int s_peak_open_sockets = 0;
static uint32_t s_total_opened = 0;
static uint32_t s_total_closed = 0;
static volatile uint32_t s_ws_evicted = 0;
static volatile uint32_t s_async_completed = 0;
static volatile uint32_t s_async_failed = 0;
static volatile uint32_t s_ws_sent = 0;
static volatile uint32_t s_ws_send_fail = 0;
static volatile uint32_t s_ws_pong_sent = 0;
static volatile uint32_t s_ctrl_queue_retries = 0;
static QueueHandle_t s_async_queue = NULL;
static QueueHandle_t s_async_ready_queue = NULL;
static QueueHandle_t s_async_reclaim_queue = NULL;
static SemaphoreHandle_t s_outbound_lock = NULL;
static bool s_outbound_drain_scheduled = false;

static const int k_cockpit_ciphersuites[] = {
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    0,
};

typedef struct {
    httpd_req_t *req;
    uint32_t seq;
} async_job_t;

static void log_heap_snapshot(const char *label)
{
    size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t int_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "[HEAP:%s] internal free=%u largest=%u min=%u | psram free=%u largest=%u",
             label,
             (unsigned)int_free,
             (unsigned)int_largest,
             (unsigned)int_min,
             (unsigned)psram_free,
             (unsigned)psram_largest);
}

/* ==========================================================================
 * Phase 0: Hardware Baseline
 * ========================================================================== */
static void run_phase0_baseline(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    size_t psram_size = esp_psram_get_size();

    ESP_LOGI(TAG, "=== PHASE 0: Hardware & IDF Baseline ===");
    ESP_LOGI(TAG, "IDF=%s chip_model=%d cores=%d rev=%d.%d",
             esp_get_idf_version(),
             (int)chip.model,
             chip.cores,
             chip.revision / 100,
             chip.revision % 100);
    ESP_LOGI(TAG, "Flash=%" PRIu32 " bytes (%u MB), PSRAM=%u bytes (%u MB)",
             flash_size,
             (unsigned)(flash_size / (1024u * 1024u)),
             (unsigned)psram_size,
             (unsigned)(psram_size / (1024u * 1024u)));
#ifdef CONFIG_NVS_ENCRYPTION
    ESP_LOGI(TAG, "eFuse burn policy: PHASE 2 HMAC Encrypted NVS (KEY_ID=%d, FLASH_ENC=off)",
             CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID);
#else
    ESP_LOGI(TAG, "eFuse burn policy: PHASE 1 ZERO eFuse burn (NVS_ENCRYPTION=off, FLASH_ENC=off)");
#endif
    log_heap_snapshot("boot");
}

/* ==========================================================================
 * Case 1: PSRAM Bandwidth, Stability & 5 TLS + 2 KDF Workspace Baseline
 * ========================================================================== */
static void run_case1_psram_and_tls_memory(void)
{
    ESP_LOGI(TAG, "=== CASE 1: PSRAM Bandwidth & 5-TLS + 2-KDF Memory Baseline ===");

    const size_t bench_bytes = 4u * 1024u * 1024u;
    uint32_t *buf = (uint32_t *)heap_caps_malloc(bench_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ESP_LOGE(TAG, "[CASE1] FAIL: 4 MiB PSRAM alloc failed");
        return;
    }

    const size_t words = bench_bytes / sizeof(uint32_t);
    int64_t t0 = esp_timer_get_time();
    for (size_t i = 0; i < words; i++) {
        buf[i] = (uint32_t)(i * 2654435761u);
    }
    int64_t t1 = esp_timer_get_time();
    uint32_t errors = 0;
    for (size_t i = 0; i < words; i++) {
        if (buf[i] != (uint32_t)(i * 2654435761u)) {
            errors++;
        }
    }
    int64_t t2 = esp_timer_get_time();
    heap_caps_free(buf);

    double wr_mb_s = (4.0) / (((double)(t1 - t0)) / 1e6);
    double rd_mb_s = (4.0) / (((double)(t2 - t1)) / 1e6);
    ESP_LOGI(TAG, "[CASE1] PSRAM 4 MiB write=%.1f MB/s read_verify=%.1f MB/s errors=%" PRIu32,
             wr_mb_s, rd_mb_s, errors);

    size_t int_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    mbedtls_ssl_context ssl_ctx[5];
    mbedtls_ssl_config ssl_cfg;
    void *tls_bufs[5] = {0};
    void *kdf_bufs[2] = {0};

    mbedtls_ssl_config_init(&ssl_cfg);
    int ret = mbedtls_ssl_config_defaults(&ssl_cfg,
                                          MBEDTLS_SSL_IS_SERVER,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        ESP_LOGE(TAG, "[CASE1] mbedtls_ssl_config_defaults failed: -0x%x", (unsigned)(-ret));
    }

    for (int i = 0; i < 5; i++) {
        mbedtls_ssl_init(&ssl_ctx[i]);
        (void)mbedtls_ssl_setup(&ssl_ctx[i], &ssl_cfg);
        /* Allocate simulated 16 KiB RX + 16 KiB TX TLS buffers via mbedtls_calloc to verify external alloc. */
        tls_bufs[i] = mbedtls_calloc(1, 32u * 1024u);
    }
    for (int i = 0; i < 2; i++) {
        kdf_bufs[i] = heap_caps_malloc(64u * 1024u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    size_t int_peak_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_peak_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "[CASE1] 5xTLS+2xKDF delta: internal=-%u B, psram=-%u B",
             (unsigned)(int_before - int_peak_free),
             (unsigned)(psram_before - psram_peak_free));

    for (int i = 0; i < 2; i++) {
        heap_caps_free(kdf_bufs[i]);
    }
    for (int i = 0; i < 5; i++) {
        mbedtls_free(tls_bufs[i]);
        mbedtls_ssl_free(&ssl_ctx[i]);
    }
    mbedtls_ssl_config_free(&ssl_cfg);

    size_t int_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "[CASE1] After free delta: internal=%+d B, psram=%+d B",
             (int)((int64_t)int_after - (int64_t)int_before),
             (int)((int64_t)psram_after - (int64_t)psram_before));
}

/* ==========================================================================
 * Case 5: PBKDF2-HMAC-SHA-256 (PSA SHA-256 + Periodic Yield, Dual-Core)
 * ========================================================================== */
typedef struct {
    uint32_t iterations;
    bool use_psram;
    int64_t elapsed_ms;
    UBaseType_t stack_hwm_bytes;
    psa_status_t status;
    uint8_t dk[32];
    SemaphoreHandle_t done;
} pbkdf2_job_t;

typedef struct {
    uint8_t key_block[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t salt_block[64];
    uint8_t inner_in[128];
    uint8_t inner_hash[32];
    uint8_t outer_in[96];
    uint8_t u[32];
    uint8_t next_u[32];
    uint8_t t[32];
} pbkdf2_psram_ws_t;

static psa_status_t hmac_sha256_psa_precomp(
    pbkdf2_psram_ws_t *ws,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t out[32])
{
    size_t hlen = 0;
    if (msg_len > 64) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }
    memcpy(ws->inner_in, ws->ipad, 64);
    memcpy(ws->inner_in + 64, msg, msg_len);
    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, ws->inner_in, 64 + msg_len, ws->inner_hash, 32, &hlen);
    if (st != PSA_SUCCESS || hlen != 32) {
        return st != PSA_SUCCESS ? st : PSA_ERROR_GENERIC_ERROR;
    }
    memcpy(ws->outer_in, ws->opad, 64);
    memcpy(ws->outer_in + 64, ws->inner_hash, 32);
    st = psa_hash_compute(PSA_ALG_SHA_256, ws->outer_in, 96, out, 32, &hlen);
    return (st == PSA_SUCCESS && hlen == 32) ? PSA_SUCCESS : (st != PSA_SUCCESS ? st : PSA_ERROR_GENERIC_ERROR);
}

static psa_status_t pbkdf2_hmac_sha256_psa_yield(
    const uint8_t *password, size_t password_len,
    const uint8_t *salt, size_t salt_len,
    uint32_t iterations,
    bool use_psram,
    uint8_t dk[32])
{
    if (salt_len + 4 > 64) {
        return PSA_ERROR_INVALID_ARGUMENT;
    }

    const uint32_t caps = use_psram
        ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    pbkdf2_psram_ws_t *ws = (pbkdf2_psram_ws_t *)heap_caps_calloc(1, sizeof(pbkdf2_psram_ws_t), caps);
    if (ws == NULL) {
        return PSA_ERROR_INSUFFICIENT_MEMORY;
    }

    psa_status_t st = PSA_SUCCESS;
    if (password_len <= 64) {
        memcpy(ws->key_block, password, password_len);
    } else {
        size_t hlen = 0;
        st = psa_hash_compute(PSA_ALG_SHA_256, password, password_len, ws->key_block, 32, &hlen);
        if (st != PSA_SUCCESS) {
            goto cleanup;
        }
    }

    for (int i = 0; i < 64; i++) {
        ws->ipad[i] = ws->key_block[i] ^ 0x36u;
        ws->opad[i] = ws->key_block[i] ^ 0x5Cu;
    }

    memcpy(ws->salt_block, salt, salt_len);
    ws->salt_block[salt_len + 0] = 0;
    ws->salt_block[salt_len + 1] = 0;
    ws->salt_block[salt_len + 2] = 0;
    ws->salt_block[salt_len + 3] = 1;

    st = hmac_sha256_psa_precomp(ws, ws->salt_block, salt_len + 4, ws->u);
    if (st != PSA_SUCCESS) {
        goto cleanup;
    }
    memcpy(ws->t, ws->u, 32);

    for (uint32_t c = 2; c <= iterations; c++) {
        st = hmac_sha256_psa_precomp(ws, ws->u, 32, ws->next_u);
        if (st != PSA_SUCCESS) {
            goto cleanup;
        }
        memcpy(ws->u, ws->next_u, 32);
        for (int j = 0; j < 32; j++) {
            ws->t[j] ^= ws->u[j];
        }
        /* Yield periodically so IDLE/TWDT and WSS tasks stay responsive. */
        if ((c % 2000u) == 0u) {
            vTaskDelay(1);
        }
    }

    memcpy(dk, ws->t, 32);

cleanup:
    mbedtls_platform_zeroize(ws, sizeof(*ws));
    heap_caps_free(ws);
    return st;
}

static psa_status_t pbkdf2_native_psa_kdf(
    const uint8_t *password, size_t password_len,
    const uint8_t *salt, size_t salt_len,
    uint32_t iterations,
    uint8_t dk[32])
{
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t st = psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256));
    if (st != PSA_SUCCESS) {
        goto cleanup;
    }
    st = psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, iterations);
    if (st != PSA_SUCCESS) {
        goto cleanup;
    }
    st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, salt_len);
    if (st != PSA_SUCCESS) {
        goto cleanup;
    }
    st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD, password, password_len);
    if (st != PSA_SUCCESS) {
        goto cleanup;
    }
    st = psa_key_derivation_output_bytes(&op, dk, 32);

cleanup:
    psa_key_derivation_abort(&op);
    return st;
}

static void pbkdf2_worker_task(void *arg)
{
    pbkdf2_job_t *job = (pbkdf2_job_t *)arg;
    const uint8_t password[] = "password";
    const uint8_t salt[] = "salt";

    int64_t t0 = esp_timer_get_time();
    psa_status_t st = pbkdf2_hmac_sha256_psa_yield(
        password, sizeof(password) - 1u,
        salt, sizeof(salt) - 1u,
        job->iterations,
        job->use_psram,
        job->dk);
    int64_t t1 = esp_timer_get_time();

    job->status = st;
    job->elapsed_ms = (t1 - t0) / 1000;
    job->stack_hwm_bytes = uxTaskGetStackHighWaterMark(NULL);
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

static void pbkdf2_native_worker_task(void *arg)
{
    pbkdf2_job_t *job = (pbkdf2_job_t *)arg;
    const uint8_t password[] = "password";
    const uint8_t salt[] = "salt";

    int64_t t0 = esp_timer_get_time();
    psa_status_t st = pbkdf2_native_psa_kdf(
        password, sizeof(password) - 1u,
        salt, sizeof(salt) - 1u,
        job->iterations,
        job->dk);
    int64_t t1 = esp_timer_get_time();

    job->status = st;
    job->elapsed_ms = (t1 - t0) / 1000;
    job->stack_hwm_bytes = uxTaskGetStackHighWaterMark(NULL);
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

static volatile bool s_jitter_running = false;
static volatile int64_t s_max_jitter_ms = 0;

static void jitter_monitor_task(void *arg)
{
    (void)arg;
    const TickType_t period = pdMS_TO_TICKS(100);
    int64_t last_us = esp_timer_get_time();
    while (s_jitter_running) {
        vTaskDelay(period);
        int64_t now_us = esp_timer_get_time();
        int64_t delta_ms = (now_us - last_us) / 1000;
        int64_t jitter = delta_ms - 100;
        if (jitter > s_max_jitter_ms) {
            s_max_jitter_ms = jitter;
        }
        last_us = now_us;
    }
    vTaskDelete(NULL);
}

static void run_case5_pbkdf2(void)
{
    ESP_LOGI(TAG, "=== CASE 5: PBKDF2-HMAC-SHA-256 (PSA SHA-256 Yielded, Dual-Core) ===");
    psa_status_t pst = psa_crypto_init();
    if (pst != PSA_SUCCESS) {
        ESP_LOGE(TAG, "[CASE5] psa_crypto_init failed: %d", (int)pst);
        return;
    }

    static const uint8_t k_exp_c1[32] = {
        0x12, 0x0f, 0xb6, 0xcf, 0xfc, 0xf8, 0xb3, 0x2c,
        0x43, 0xe7, 0x22, 0x52, 0x56, 0xc4, 0xf8, 0x37,
        0xa8, 0x65, 0x48, 0xc9, 0x2c, 0xcc, 0x35, 0x48,
        0x08, 0x05, 0x98, 0x7c, 0xb7, 0x0b, 0xe1, 0x7b,
    };
    static const uint8_t k_exp_c4096[32] = {
        0xc5, 0xe4, 0x78, 0xd5, 0x92, 0x88, 0xc8, 0x41,
        0xaa, 0x53, 0x0d, 0xb6, 0x84, 0x5c, 0x4c, 0x8d,
        0x96, 0x28, 0x93, 0xa0, 0x01, 0xce, 0x4e, 0x11,
        0xa4, 0x96, 0x38, 0x73, 0xaa, 0x98, 0x13, 0x4a,
    };

    pbkdf2_job_t chk1 = { .iterations = 1, .done = xSemaphoreCreateBinary() };
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_c1", 12288, &chk1, 2, NULL, 0);
    xSemaphoreTake(chk1.done, portMAX_DELAY);
    bool ok1 = (chk1.status == PSA_SUCCESS && memcmp(chk1.dk, k_exp_c1, 32) == 0);
    vSemaphoreDelete(chk1.done);

    pbkdf2_job_t chk4k = { .iterations = 4096, .done = xSemaphoreCreateBinary() };
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_c4k", 12288, &chk4k, 2, NULL, 0);
    xSemaphoreTake(chk4k.done, portMAX_DELAY);
    bool ok4k = (chk4k.status == PSA_SUCCESS && memcmp(chk4k.dk, k_exp_c4096, 32) == 0);
    vSemaphoreDelete(chk4k.done);

    ESP_LOGI(TAG, "[CASE5] Sanity vectors: c=1 %s, c=4096 %s (%" PRId64 " ms)",
             ok1 ? "PASS" : "FAIL", ok4k ? "PASS" : "FAIL", chk4k.elapsed_ms);

    static const uint8_t k_exp_c100k[32] = {
        0x03, 0x94, 0xa2, 0xed, 0xe3, 0x32, 0xc9, 0xa1,
        0x3e, 0xb8, 0x2e, 0x9b, 0x24, 0x63, 0x16, 0x04,
        0xc3, 0x1d, 0xf9, 0x78, 0xb4, 0xe2, 0xf0, 0xfb,
        0xd2, 0xc5, 0x49, 0x94, 0x4f, 0x9d, 0x79, 0xa5,
    };

    const uint32_t iter = 100000;
    /* Primary benchmark: tiny ~576 B workspace in internal SRAM (2.3x faster than PSRAM). */
    pbkdf2_job_t j1 = { .iterations = iter, .use_psram = false, .done = xSemaphoreCreateBinary() };
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_1w", 12288, &j1, 2, NULL, 0);
    xSemaphoreTake(j1.done, portMAX_DELAY);
    bool ok100k = (j1.status == PSA_SUCCESS && memcmp(j1.dk, k_exp_c100k, 32) == 0);
    vSemaphoreDelete(j1.done);

    s_max_jitter_ms = 0;
    s_jitter_running = true;
    xTaskCreate(jitter_monitor_task, "jit_mon", 3072, NULL, 6, NULL);

    pbkdf2_job_t c1 = { .iterations = iter, .use_psram = false, .done = xSemaphoreCreateBinary() };
    pbkdf2_job_t c2 = { .iterations = iter, .use_psram = false, .done = xSemaphoreCreateBinary() };
    int64_t wall0 = esp_timer_get_time();
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_core0", 12288, &c1, 2, NULL, 0);
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_core1", 12288, &c2, 2, NULL, 1);
    xSemaphoreTake(c1.done, portMAX_DELAY);
    xSemaphoreTake(c2.done, portMAX_DELAY);
    int64_t wall_ms = (esp_timer_get_time() - wall0) / 1000;
    s_jitter_running = false;
    vTaskDelay(pdMS_TO_TICKS(150));
    bool ok2w = (c1.status == PSA_SUCCESS && memcmp(c1.dk, k_exp_c100k, 32) == 0 &&
                 c2.status == PSA_SUCCESS && memcmp(c2.dk, k_exp_c100k, 32) == 0);
    vSemaphoreDelete(c1.done);
    vSemaphoreDelete(c2.done);

    ESP_LOGI(TAG, "[CASE5] PSA-yielded (SRAM ws) iter=%" PRIu32 " vec100k=%s vec2w=%s | 1-way=%" PRId64 " ms (st=%d hwm=%u B) | "
             "2-way dual-core wall=%" PRId64 " ms (core0=%" PRId64 " core1=%" PRId64 " max_jitter=%" PRId64 " ms)",
             iter, ok100k ? "PASS" : "FAIL", ok2w ? "PASS" : "FAIL",
             j1.elapsed_ms, (int)j1.status, (unsigned)j1.stack_hwm_bytes,
             wall_ms, c1.elapsed_ms, c2.elapsed_ms, s_max_jitter_ms);

    /* Compare 1-way with workspace placed in PSRAM to quantify cache-miss penalty. */
    pbkdf2_job_t jp = { .iterations = iter, .use_psram = true, .done = xSemaphoreCreateBinary() };
    xTaskCreatePinnedToCore(pbkdf2_worker_task, "pbkdf2_psram", 12288, &jp, 2, NULL, 0);
    xSemaphoreTake(jp.done, portMAX_DELAY);
    bool okp = (jp.status == PSA_SUCCESS && memcmp(jp.dk, k_exp_c100k, 32) == 0);
    vSemaphoreDelete(jp.done);
    ESP_LOGI(TAG, "[CASE5] PSA-yielded (PSRAM ws) iter=%" PRIu32 " vec100k=%s | 1-way=%" PRId64 " ms (st=%d hwm=%u B)",
             iter, okp ? "PASS" : "FAIL", jp.elapsed_ms, (int)jp.status, (unsigned)jp.stack_hwm_bytes);

    pbkdf2_job_t nat = { .iterations = iter, .done = xSemaphoreCreateBinary() };
    xTaskCreatePinnedToCore(pbkdf2_native_worker_task, "pbkdf2_nat", 12288, &nat, 2, NULL, 0);
    xSemaphoreTake(nat.done, portMAX_DELAY);
    bool ok_nat = (nat.status == PSA_SUCCESS && memcmp(nat.dk, k_exp_c100k, 32) == 0);
    vSemaphoreDelete(nat.done);
    ESP_LOGI(TAG, "[CASE5] Native psa_key_derivation iter=%" PRIu32 " vec100k=%s | 1-way=%" PRId64 " ms (st=%d hwm=%u B)",
             iter, ok_nat ? "PASS" : "FAIL", nat.elapsed_ms, (int)nat.status, (unsigned)nat.stack_hwm_bytes);
}

/* ==========================================================================
 * Case 7: Mbed TLS 4.1.1 (TF-PSA-Crypto) PKI API & mDNS Smoke Check
 * ========================================================================== */
static int case7_verify_filter_cb(void *data, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)data;
    (void)crt;
    (void)depth;
    /* Board UTC clock is unsynced at boot; ignore wall-clock expiry flags only. */
    *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    return 0;
}

static void run_case7_pki_mbedtls4(void)
{
    ESP_LOGI(TAG, "=== CASE 7: Mbed TLS 4.1.1 PKI (PSA->PK->CSR+SAN, EKU, CT) ===");
    size_t int_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    psa_status_t pst = psa_crypto_init();
    if (pst != PSA_SUCCESS) {
        ESP_LOGE(TAG, "[CASE7-PKI] FAIL: psa_crypto_init=%d", (int)pst);
        return;
    }

    psa_key_id_t key_id = 0;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);

    mbedtls_pk_context pk;
    mbedtls_x509write_csr req;
    mbedtls_x509_csr csr;
    mbedtls_x509_crt crt;
    mbedtls_pk_init(&pk);
    mbedtls_x509write_csr_init(&req);
    mbedtls_x509_csr_init(&csr);
    mbedtls_x509_crt_init(&crt);

    unsigned char *key_pem = (unsigned char *)calloc(1, 1024);
    unsigned char *csr_pem = (unsigned char *)calloc(1, 2048);
    if (key_pem == NULL || csr_pem == NULL) {
        free(key_pem);
        free(csr_pem);
        mbedtls_x509_crt_free(&crt);
        mbedtls_x509_csr_free(&csr);
        mbedtls_x509write_csr_free(&req);
        mbedtls_pk_free(&pk);
        ESP_LOGE(TAG, "[CASE7-PKI] FAIL: OOM allocating PEM buffers");
        return;
    }
    bool ok_key = false, ok_csr_write = false, ok_csr_parse = false, ok_san = false;
    bool ok_crt_parse = false, ok_crt_verify = false, ok_crt_neg = false;
    bool eku_ext_present = true, ok_ct = false;
    int eku_rc = -1;
    uint32_t verify_flags_pos = 0xFFFFFFFFu;
    uint32_t verify_flags_neg = 0u;

    pst = psa_generate_key(&attr, &key_id);
    if (pst == PSA_SUCCESS &&
        mbedtls_pk_copy_from_psa(key_id, &pk) == 0 &&
        mbedtls_pk_write_key_pem(&pk, key_pem, 1024) == 0) {
        ok_key = true;
    }

    if (ok_key) {
        static const char k_dns[] = "esp-smoke-test.local";
        mbedtls_x509_san_list san_entry;
        memset(&san_entry, 0, sizeof(san_entry));
        san_entry.node.type = MBEDTLS_X509_SAN_DNS_NAME;
        san_entry.node.san.unstructured_name.p = (unsigned char *)k_dns;
        san_entry.node.san.unstructured_name.len = sizeof(k_dns) - 1u;
        san_entry.next = NULL;

        mbedtls_x509write_csr_set_md_alg(&req, MBEDTLS_MD_SHA256);
        mbedtls_x509write_csr_set_key(&req, &pk);
        if (mbedtls_x509write_csr_set_subject_name(&req, "CN=esp-smoke-test.local") == 0 &&
            mbedtls_x509write_csr_set_subject_alternative_name(&req, &san_entry) == 0 &&
            mbedtls_x509write_csr_pem(&req, csr_pem, 2048) == 0) {
            ok_csr_write = true;
        }
    }

    if (ok_csr_write) {
        size_t csr_len = strlen((const char *)csr_pem) + 1u;
        if (mbedtls_x509_csr_parse(&csr, csr_pem, csr_len) == 0 &&
            mbedtls_pk_get_bitlen(&csr.pk) == 256u) {
            ok_csr_parse = true;
            for (const mbedtls_x509_sequence *cur = &csr.subject_alt_names; cur != NULL; cur = cur->next) {
                mbedtls_x509_subject_alternative_name san;
                if (cur->buf.p != NULL &&
                    mbedtls_x509_parse_subject_alt_name(&cur->buf, &san) == 0 &&
                    san.type == MBEDTLS_X509_SAN_DNS_NAME &&
                    san.san.unstructured_name.len == strlen("esp-smoke-test.local") &&
                    memcmp(san.san.unstructured_name.p, "esp-smoke-test.local", san.san.unstructured_name.len) == 0) {
                    ok_san = true;
                    break;
                }
            }
        }
    }

    size_t cert_len = (size_t)(server_cert_pem_end - server_cert_pem_start);
    if (mbedtls_x509_crt_parse(&crt, server_cert_pem_start, cert_len) == 0) {
        ok_crt_parse = true;
        eku_ext_present = (mbedtls_x509_crt_has_ext_type(&crt, MBEDTLS_X509_EXT_EXTENDED_KEY_USAGE) != 0);
        eku_rc = mbedtls_x509_crt_check_extended_key_usage(
            &crt, MBEDTLS_OID_SERVER_AUTH, sizeof(MBEDTLS_OID_SERVER_AUTH) - 1u);
        /* Positive: verify self-signed cert against itself with untrusted-time filter. */
        int vrc_pos = mbedtls_x509_crt_verify(
            &crt, &crt, NULL, NULL, &verify_flags_pos, case7_verify_filter_cb, NULL);
        ok_crt_verify = (vrc_pos == 0 && verify_flags_pos == 0u);
        /* Negative: mismatched CN must be rejected with MBEDTLS_X509_BADCERT_CN_MISMATCH. */
        int vrc_neg = mbedtls_x509_crt_verify(
            &crt, &crt, NULL, "wrong-host.invalid", &verify_flags_neg, case7_verify_filter_cb, NULL);
        ok_crt_neg = (vrc_neg != 0 && (verify_flags_neg & MBEDTLS_X509_BADCERT_CN_MISMATCH) != 0u);
    }

    static const uint8_t k_a[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    static const uint8_t k_b[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,17};
    ok_ct = (mbedtls_ct_memcmp(k_a, k_a, sizeof(k_a)) == 0 &&
             mbedtls_ct_memcmp(k_a, k_b, sizeof(k_a)) != 0);

    mbedtls_platform_zeroize(key_pem, 1024);
    mbedtls_platform_zeroize(csr_pem, 2048);
    free(key_pem);
    free(csr_pem);
    mbedtls_x509_crt_free(&crt);
    mbedtls_x509_csr_free(&csr);
    mbedtls_x509write_csr_free(&req);
    mbedtls_pk_free(&pk);
    if (key_id != 0) {
        psa_destroy_key(key_id);
    }
    psa_reset_key_attributes(&attr);

    size_t int_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    unsigned hwm_bytes = (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t));
    ESP_LOGI(TAG, "[CASE7-PKI] key=%s csr_write=%s csr_parse=%s san_dns=%s crt_parse=%s "
             "crt_verify=%s(flags=0x%lx) crt_neg=%s(flags=0x%lx) "
             "eku_ext_present=%d eku_check_rc=%d ct_memcmp=%s | stack_hwm=%u B | delta internal=%+d B psram=%+d B",
             ok_key ? "PASS" : "FAIL",
             ok_csr_write ? "PASS" : "FAIL",
             ok_csr_parse ? "PASS" : "FAIL",
             ok_san ? "PASS" : "FAIL",
             ok_crt_parse ? "PASS" : "FAIL",
             ok_crt_verify ? "PASS" : "FAIL",
             (unsigned long)verify_flags_pos,
             ok_crt_neg ? "PASS" : "FAIL",
             (unsigned long)verify_flags_neg,
             eku_ext_present ? 1 : 0,
             eku_rc,
             ok_ct ? "PASS" : "FAIL",
             hwm_bytes,
             (int)((int64_t)int_after - (int64_t)int_before),
             (int)((int64_t)psram_after - (int64_t)psram_before));
}

static void case7_pki_task(void *arg)
{
    SemaphoreHandle_t done = (SemaphoreHandle_t)arg;
    run_case7_pki_mbedtls4();
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

static void run_case7_pki_on_task(void)
{
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    xTaskCreate(case7_pki_task, "case7_pki", 8192, done, 4, NULL);
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
}

static void start_case7_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[CASE7-MDNS] FAIL: mdns_init err=0x%x", (unsigned)err);
        return;
    }
    ESP_ERROR_CHECK(mdns_hostname_set("esp-smoke-test"));
    ESP_ERROR_CHECK(mdns_instance_name_set("ESP-Cockpit BSP Smoke"));
    ESP_ERROR_CHECK(mdns_service_add(NULL, "_https", "_tcp", 443, NULL, 0));
    ESP_LOGI(TAG, "[CASE7-MDNS] advertised esp-smoke-test.local (_https._tcp:443)");
}

/* ==========================================================================
 * Case 3: RGMII Ethernet (YT8531 on ESP32-S31-Function-CoreBoard-1)
 * ========================================================================== */
static esp_err_t eth_phy_yt8531_specific_init(esp_eth_handle_t eth_handle)
{
    bool auto_nego_en = true;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_S_AUTONEGO, &auto_nego_en), TAG, "set auto nego failed");

    esp_eth_phy_reg_rw_data_t phy_reg = {0};
    uint32_t reg_val = 0;
    phy_reg.reg_value_p = &reg_val;

    /* RX ~2 ns coarse delay (EXT_CHIP_CONFIG 0xA001, bit[8]). */
    reg_val = 0xA001;
    phy_reg.reg_addr = 0x1E;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA001 addr failed");
    phy_reg.reg_addr = 0x1F;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_READ_PHY_REG, &phy_reg), TAG, "read 0xA001 failed");
    reg_val |= (1U << 8);
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA001 failed");

    /* TX ~2 ns delay (EXT_RGMII_CONFIG1 0xA003, bits[7:0]). */
    reg_val = 0xA003;
    phy_reg.reg_addr = 0x1E;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA003 addr failed");
    phy_reg.reg_addr = 0x1F;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_READ_PHY_REG, &phy_reg), TAG, "read 0xA003 failed");
    reg_val = (reg_val & ~0x00FFU) | (13U << 4) | (13U << 0);
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA003 failed");

    ESP_LOGI(TAG, "[CASE3] YT8531 RGMII delays configured (Rx ~2ns, Tx ~1.95ns)");
    return ESP_OK;
}

static void eth_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    if (event_id == ETHERNET_EVENT_CONNECTED) {
        esp_eth_handle_t h = *(esp_eth_handle_t *)event_data;
        eth_speed_t speed = ETH_SPEED_10M;
        eth_duplex_t duplex = ETH_DUPLEX_HALF;
        uint32_t phy_addr = 0;
        uint8_t mac[6] = {0};
        esp_eth_ioctl(h, ETH_CMD_G_MAC_ADDR, mac);
        esp_eth_ioctl(h, ETH_CMD_G_PHY_ADDR, &phy_addr);
        esp_eth_ioctl(h, ETH_CMD_G_SPEED, &speed);
        esp_eth_ioctl(h, ETH_CMD_G_DUPLEX_MODE, &duplex);
        ESP_LOGI(TAG, "[CASE3] ETH LINK UP: phy_addr=%" PRIu32 " mac=%02x:%02x:%02x:%02x:%02x:%02x speed=%s(%d) duplex=%s",
                 phy_addr, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 speed == ETH_SPEED_100M ? "100M" : (speed == ETH_SPEED_10M ? "10M" : "1000M"),
                 (int)speed,
                 duplex == ETH_DUPLEX_FULL ? "FULL" : "HALF");
        xEventGroupSetBits(s_eth_events, ETH_CONNECTED_BIT);
    } else if (event_id == ETHERNET_EVENT_DISCONNECTED) {
        s_eth_disconnects++;
        ESP_LOGW(TAG, "[CASE3] ETH LINK DOWN (count=%" PRIu32 ")", s_eth_disconnects);
        xEventGroupClearBits(s_eth_events, ETH_CONNECTED_BIT);
    }
}

static void got_ip_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    if (event_id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_eth_ip_str, sizeof(s_eth_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "[BSP-SMOKE] ETH_IP=%s", s_eth_ip_str);
        xEventGroupSetBits(s_eth_events, ETH_GOT_IP_BIT);
    }
}

static void case3_tcp_echo_task(void *arg)
{
    (void)arg;
    int srv_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (srv_fd < 0) {
        ESP_LOGE(TAG, "[CASE3-ECHO] socket() failed errno=%d", errno);
        vTaskDelete(NULL);
        return;
    }
    int opt = 1;
    setsockopt(srv_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(7000);
    if (bind(srv_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(srv_fd, 2) != 0) {
        ESP_LOGE(TAG, "[CASE3-ECHO] bind/listen failed errno=%d", errno);
        close(srv_fd);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "[CASE3-ECHO] TCP echo server listening on port 7000");

    uint8_t *buf = (uint8_t *)malloc(1460);
    while (buf != NULL) {
        struct sockaddr_in cli_addr = {0};
        socklen_t cli_len = sizeof(cli_addr);
        int cfd = accept(srv_fd, (struct sockaddr *)&cli_addr, &cli_len);
        if (cfd < 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        s_echo_conns++;
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        while (true) {
            int n = recv(cfd, buf, 1460, 0);
            if (n <= 0) {
                break;
            }
            int sent = 0;
            while (sent < n) {
                int w = send(cfd, buf + sent, (size_t)(n - sent), 0);
                if (w <= 0) {
                    goto close_client;
                }
                sent += w;
            }
            s_echo_bytes += (uint32_t)n;
        }
close_client:
        close(cfd);
    }
    free(buf);
    close(srv_fd);
    vTaskDelete(NULL);
}

static bool probe_one_host_header(const char *host_hdr, const char *if_name, const char *expect_status, char *out_line, size_t out_len)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) {
        snprintf(out_line, out_len, "socket_err=%d", errno);
        return false;
    }
    struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    int bind_rc = 0;
    if (if_name != NULL && if_name[0] != '\0') {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, if_name, sizeof(ifr.ifr_name) - 1);
        bind_rc = setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr));
    }

    struct sockaddr_in dst = {0};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(80);
    inet_pton(AF_INET, "192.168.4.1", &dst.sin_addr);

    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        snprintf(out_line, out_len, "connect_err=%d", errno);
        close(fd);
        return false;
    }

    char req[160];
    int rlen = snprintf(req, sizeof(req),
                        "GET / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n",
                        host_hdr);
    if (send(fd, req, (size_t)rlen, 0) != rlen) {
        snprintf(out_line, out_len, "send_err=%d", errno);
        close(fd);
        return false;
    }

    char resp[256] = {0};
    int total = 0;
    while (total < (int)sizeof(resp) - 1) {
        int n = recv(fd, resp + total, sizeof(resp) - 1 - (size_t)total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
    }
    close(fd);

    char *eol = strstr(resp, "\r\n");
    size_t line_len = (eol != NULL) ? (size_t)(eol - resp) : strlen(resp);
    if (line_len >= out_len) {
        line_len = out_len - 1;
    }
    memcpy(out_line, resp, line_len);
    out_line[line_len] = '\0';

    bool status_ok = (strstr(out_line, expect_status) != NULL);
    (void)bind_rc;
    if (strcmp(expect_status, " 200 ") == 0) {
        return status_ok && (strstr(resp, "ESP-Cockpit Recovery Smoke OK") != NULL);
    }
    return status_ok;
}

static void probe_recovery_http_on_ap(const char *tag_prefix, const char *if_name)
{
    char line_ok[96] = {0};
    char line_bad[96] = {0};
    bool ok200 = probe_one_host_header("192.168.4.1", if_name, " 200 ", line_ok, sizeof(line_ok));
    bool ok403 = probe_one_host_header("evil.example", if_name, " 403 ", line_bad, sizeof(line_bad));
    ESP_LOGI(TAG, "%s host_valid_200=%s (%s) host_spoof_403=%s (%s)",
             tag_prefix,
             ok200 ? "PASS" : "FAIL", line_ok,
             ok403 ? "PASS" : "FAIL", line_bad);
}

static bool run_case3_ethernet(void)
{
    ESP_LOGI(TAG, "=== CASE 3: RGMII Ethernet (YT8531) Init & DHCP ===");
    s_eth_events = xEventGroupCreate();

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&netif_cfg);

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = -1;
    phy_cfg.reset_gpio_num = 7;

    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = 5;
    emac_cfg.smi_gpio.mdio_num = 6;

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
    if (mac == NULL || phy == NULL) {
        ESP_LOGE(TAG, "[CASE3] FAIL: MAC/PHY create failed");
        return false;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&eth_cfg, &s_eth_handle));
    ESP_ERROR_CHECK(eth_phy_yt8531_specific_init(s_eth_handle));

    esp_eth_netif_glue_handle_t glue = esp_eth_new_netif_glue(s_eth_handle);
    ESP_ERROR_CHECK(esp_netif_attach(s_eth_netif, glue));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got_ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_eth_start(s_eth_handle));

    EventBits_t bits = xEventGroupWaitBits(s_eth_events, ETH_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
    if ((bits & ETH_GOT_IP_BIT) == 0) {
        ESP_LOGE(TAG, "[CASE3] FAIL: Timeout waiting for Ethernet DHCP IP");
        return false;
    }
    xTaskCreate(case3_tcp_echo_task, "tcp_echo", 4096, NULL, 4, NULL);
    return true;
}

/* ==========================================================================
 * Case 4 (Scenario 1): Config-B Ethernet + Isolated SoftAP 20-Cycle Switch
 * ========================================================================== */
static void case4_ap_wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_AP_STACONNECTED && data != NULL) {
        const wifi_event_ap_staconnected_t *ev = (const wifi_event_ap_staconnected_t *)data;
        ESP_LOGI(TAG, "[CASE4-AP-CLIENT] STACONNECTED aid=%d", (int)ev->aid);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED && data != NULL) {
        const wifi_event_ap_stadisconnected_t *ev = (const wifi_event_ap_stadisconnected_t *)data;
        ESP_LOGI(TAG, "[CASE4-AP-CLIENT] STADISCONNECTED aid=%d reason=%d", (int)ev->aid, (int)ev->reason);
    }
}

static void case4_ap_ip_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == IP_EVENT_AP_STAIPASSIGNED && data != NULL) {
        const ip_event_ap_staipassigned_t *ev = (const ip_event_ap_staipassigned_t *)data;
        ESP_LOGI(TAG, "[CASE4-AP-CLIENT] STAIPASSIGNED ip=" IPSTR, IP2STR(&ev->ip));
    }
}

static void format_peer_ipv4(int sockfd, char *out, size_t out_len)
{
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (out_len == 0u) {
        return;
    }
    if (getpeername(sockfd, (struct sockaddr *)&ss, &slen) != 0) {
        snprintf(out, out_len, "unknown");
        return;
    }
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)&ss;
        const uint8_t *b = (const uint8_t *)&s4->sin_addr.s_addr;
        snprintf(out, out_len, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    } else if (ss.ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&ss;
        const uint8_t *b = (const uint8_t *)&s6->sin6_addr.s6_addr;
        /* Unwrap IPv4-mapped IPv6 (::ffff:a.b.c.d) when LwIP uses dual-stack sockets. */
        snprintf(out, out_len, "%u.%u.%u.%u", b[12], b[13], b[14], b[15]);
    } else {
        snprintf(out, out_len, "fam%d", (int)ss.ss_family);
    }
}

static esp_err_t rec_root_get_handler(httpd_req_t *req)
{
    char host[64] = {0};
    char peer[32] = {0};
    format_peer_ipv4(httpd_req_to_sockfd(req), peer, sizeof(peer));
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
        strcmp(host, "192.168.4.1") != 0) {
        ESP_LOGI(TAG, "[CASE4-AP-HTTP] peer=%s host=%s status=403", peer, host[0] ? host : "(none)");
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "Forbidden: invalid Host header\n");
    }
    ESP_LOGI(TAG, "[CASE4-AP-HTTP] peer=%s host=%s status=200", peer, host);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, "<!doctype html><html><body><h1>ESP-Cockpit Recovery Smoke OK</h1></body></html>");
}

static void run_case4_softap_isolation_cycles(void)
{
    ESP_LOGI(TAG, "=== CASE 4 (Scenario 1): Config-B Ethernet + Isolated SoftAP (%d cycles) ===", CASE4_CYCLES);

    uint32_t disc_before = s_eth_disconnects;
    uint32_t echo_bytes_before = s_echo_bytes;
    uint32_t echo_conns_before = s_echo_conns;
    size_t int_ref = 0;
    size_t max_drift = 0;
    ESP_LOGI(TAG, "[CASE4] START eth_echo_bytes=%" PRIu32 " eth_echo_conns=%" PRIu32,
             echo_bytes_before, echo_conns_before);

    for (int cycle = 1; cycle <= CASE4_CYCLES; cycle++) {
        wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&wcfg));

        esp_netif_inherent_config_t inh = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
        inh.if_key = REC_AP_IF_KEY;
        /* Keep ESP_NETIF_FLAG_AUTOUP so esp_netif_action_start() brings ap_netif and DHCP server UP. */
        esp_netif_t *ap_netif = esp_netif_create_wifi(WIFI_IF_AP, &inh);
        if (ap_netif == NULL) {
            ESP_LOGE(TAG, "[CASE4] cycle %d FAIL: esp_netif_create_wifi returned NULL", cycle);
            esp_wifi_deinit();
            return;
        }
        ESP_ERROR_CHECK(esp_wifi_set_default_wifi_ap_handlers());
        esp_event_handler_instance_t ap_wifi_inst = NULL;
        esp_event_handler_instance_t ap_ip_inst = NULL;
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &case4_ap_wifi_event_handler, NULL, &ap_wifi_inst));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, &case4_ap_ip_event_handler, NULL, &ap_ip_inst));

        esp_netif_ip_info_t ip_info = {0};
        IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
        esp_netif_dhcps_stop(ap_netif);
        ESP_ERROR_CHECK(esp_netif_set_ip_info(ap_netif, &ip_info));
        ESP_ERROR_CHECK(esp_netif_dhcps_start(ap_netif));

        wifi_config_t ap_cfg = {0};
        strncpy((char *)ap_cfg.ap.ssid, REC_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
        ap_cfg.ap.ssid_len = (uint8_t)strlen(REC_AP_SSID);
        strncpy((char *)ap_cfg.ap.password, REC_AP_PASS, sizeof(ap_cfg.ap.password) - 1);
        ap_cfg.ap.channel = 6;
        ap_cfg.ap.max_connection = 2;
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
        ESP_ERROR_CHECK(esp_wifi_start());
        /* Default AP event handlers already call esp_netif_action_start(); wait briefly for AP netif up. */
        vTaskDelay(pdMS_TO_TICKS(100));

        memset(&s_rec_ifr, 0, sizeof(s_rec_ifr));
        ESP_ERROR_CHECK(esp_netif_get_netif_impl_name(ap_netif, s_rec_ifr.ifr_name));

        httpd_handle_t rec_srv = NULL;
        httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
        hcfg.server_port = 80;
        hcfg.ctrl_port = 32769;
        hcfg.if_name = &s_rec_ifr;
        hcfg.max_open_sockets = 4;
        esp_err_t hret = httpd_start(&rec_srv, &hcfg);
        if (hret != ESP_OK) {
            ESP_LOGE(TAG, "[CASE4] cycle %d FAIL: recovery httpd_start err=0x%x", cycle, (unsigned)hret);
        } else {
            httpd_uri_t root_uri = {
                .uri = "/",
                .method = HTTP_GET,
                .handler = rec_root_get_handler,
                .user_ctx = NULL,
            };
            ESP_ERROR_CHECK(httpd_register_uri_handler(rec_srv, &root_uri));
        }

        if (cycle == 1) {
            ESP_LOGI(TAG, "[CASE4-AP-STATE] cycle=%d ap_if=%s ap_netif_up=%d",
                     cycle, s_rec_ifr.ifr_name, esp_netif_is_netif_up(ap_netif) ? 1 : 0);
            if (hret == ESP_OK) {
                probe_recovery_http_on_ap("[CASE4-AP-PROBE]", s_rec_ifr.ifr_name);
            }
            ESP_LOGI(TAG, "[CASE4-HOLD] ETH_IP=%s AP_IF=%s AP_IP=192.168.4.1 HOLD=%ds",
                     s_eth_ip_str, s_rec_ifr.ifr_name, CONFIG_SMOKE_CASE4_HOLD_SECONDS);
            vTaskDelay(pdMS_TO_TICKS(CONFIG_SMOKE_CASE4_HOLD_SECONDS * 1000));
            ESP_LOGI(TAG, "[CASE4-HOLD-END]");
        } else if (cycle == CASE4_CYCLES) {
            ESP_LOGI(TAG, "[CASE4-AP-STATE] cycle=%d ap_if=%s ap_netif_up=%d",
                     cycle, s_rec_ifr.ifr_name, esp_netif_is_netif_up(ap_netif) ? 1 : 0);
            if (hret == ESP_OK) {
                probe_recovery_http_on_ap("[CASE4-AP-PROBE-C20]", s_rec_ifr.ifr_name);
            }
            vTaskDelay(pdMS_TO_TICKS(250));
        } else {
            vTaskDelay(pdMS_TO_TICKS(250));
        }

        if (rec_srv != NULL) {
            httpd_stop(rec_srv);
        }
        esp_netif_dhcps_stop(ap_netif);
        ESP_ERROR_CHECK(esp_wifi_stop());
        (void)esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, ap_wifi_inst);
        (void)esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, ap_ip_inst);
        esp_netif_destroy_default_wifi(ap_netif);
        ESP_ERROR_CHECK(esp_wifi_deinit());

        size_t int_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (cycle == 2) {
            /* Use cycle 2 as baseline after first-run lazy init allocations settle. */
            int_ref = int_now;
        } else if (cycle > 2) {
            size_t diff = (int_now > int_ref) ? (int_now - int_ref) : (int_ref - int_now);
            if (diff > max_drift) {
                max_drift = diff;
            }
        }
        ESP_LOGI(TAG, "[CASE4] cycle=%d/%d internal_free=%u eth_disc=%" PRIu32,
                 cycle, CASE4_CYCLES, (unsigned)int_now, s_eth_disconnects - disc_before);
    }

    ESP_LOGI(TAG, "[CASE4] SUMMARY: cycles=%d max_drift_after_c2=%u B (target <512 B) "
             "eth_disconnects=%" PRIu32 " eth_echo_delta_bytes=%" PRIu32 " eth_echo_delta_conns=%" PRIu32,
             CASE4_CYCLES, (unsigned)max_drift, s_eth_disconnects - disc_before,
             s_echo_bytes - echo_bytes_before, s_echo_conns - echo_conns_before);
}

/* ==========================================================================
 * Case 6: esp_https_server 5+5 Socket Capacity & Async Handler
 * ========================================================================== */
static void ws_add_client(int fd)
{
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] == fd) {
            s_ws_client_closed[i] = false;
            xSemaphoreGive(s_ws_lock);
            return;
        }
    }
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] < 0) {
            s_ws_fds[i] = fd;
            s_ws_client_closed[i] = false;
            break;
        }
    }
    xSemaphoreGive(s_ws_lock);
}

static void ws_mark_client_closed(int fd)
{
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] == fd) {
            s_ws_client_closed[i] = true;
            s_ws_fds[i] = -1;
            break;
        }
    }
    xSemaphoreGive(s_ws_lock);
}

static void ws_remove_client(int fd, bool from_close_fn)
{
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] == fd) {
            if (from_close_fn && !s_ws_client_closed[i]) {
                s_ws_evicted++;
            }
            s_ws_fds[i] = -1;
            s_ws_client_closed[i] = false;
        }
    }
    xSemaphoreGive(s_ws_lock);
}

static int ws_count_clients(void)
{
    int cnt = 0;
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] >= 0) {
            cnt++;
        }
    }
    xSemaphoreGive(s_ws_lock);
    return cnt;
}

static esp_err_t https_open_fn(httpd_handle_t hd, int sockfd)
{
    xSemaphoreTake(s_sock_lock, portMAX_DELAY);
    s_open_sockets++;
    s_total_opened++;
    if (s_open_sockets > s_peak_open_sockets) {
        s_peak_open_sockets = s_open_sockets;
    }
    xSemaphoreGive(s_sock_lock);

    int ws_fds[MAX_WS_CLIENTS];
    int ws_count = 0;
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] >= 0 && s_ws_fds[i] != sockfd) {
            ws_fds[ws_count++] = s_ws_fds[i];
        }
    }
    xSemaphoreGive(s_ws_lock);
    /* Refresh active WSS LRU counters on every accept so Keep-Alive floods evict HTTP first. */
    for (int i = 0; i < ws_count; i++) {
        (void)httpd_sess_update_lru_counter(hd, ws_fds[i]);
    }
    return ESP_OK;
}

static void https_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    ws_remove_client(sockfd, true);
    xSemaphoreTake(s_sock_lock, portMAX_DELAY);
    if (s_open_sockets > 0) {
        s_open_sockets--;
    }
    s_total_closed++;
    xSemaphoreGive(s_sock_lock);
    close(sockfd);
}

static esp_err_t ws_pre_handshake_cb(httpd_req_t *req)
{
    char origin[96] = {0};
    char expected[64] = {0};
    snprintf(expected, sizeof(expected), "https://%s", s_https_ip_str);
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
        strcmp(origin, expected) != 0) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "Connection", "close");
        (void)httpd_resp_send(req, "", 0);
        return ESP_FAIL;
    }

    char cookie[128] = {0};
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) != ESP_OK ||
        strstr(cookie, "smoke_auth=1") == NULL) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "Connection", "close");
        (void)httpd_resp_send(req, "", 0);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t ws_post_handshake_cb(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    ws_add_client(fd);
    ESP_LOGI(TAG, "[CASE6] WS connected fd=%d (clients=%d)", fd, ws_count_clients());
    return ESP_OK;
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        int fd = httpd_req_to_sockfd(req);
        ws_add_client(fd);
        return ESP_OK;
    }

    httpd_ws_frame_t pkt = {0};
    esp_err_t ret = httpd_ws_recv_frame(req, &pkt, 0);
    if (ret != ESP_OK) {
        return ret;
    }
    uint8_t *buf = NULL;
    if (pkt.len > 0) {
        buf = calloc(1, pkt.len + 1);
        if (buf == NULL) {
            return ESP_ERR_NO_MEM;
        }
        pkt.payload = buf;
        ret = httpd_ws_recv_frame(req, &pkt, pkt.len);
        if (ret != ESP_OK) {
            free(buf);
            return ret;
        }
    }
    if (pkt.type == HTTPD_WS_TYPE_PING) {
        httpd_ws_frame_t pong = {
            .type = HTTPD_WS_TYPE_PONG,
            .payload = buf,
            .len = pkt.len,
            .final = true,
        };
        if (httpd_ws_send_frame(req, &pong) == ESP_OK) {
            s_ws_pong_sent++;
        }
        (void)httpd_sess_update_lru_counter(s_https_server, httpd_req_to_sockfd(req));
    } else if (pkt.type == HTTPD_WS_TYPE_CLOSE) {
        ws_mark_client_closed(httpd_req_to_sockfd(req));
    }
    free(buf);
    return ESP_OK;
}

static void outbound_drain_work(void *arg)
{
    (void)arg;
    int budget = 8;
    async_job_t *job = NULL;
    while (budget-- > 0 && xQueueReceive(s_async_ready_queue, &job, 0) == pdTRUE) {
        char body[128];
        snprintf(body, sizeof(body), "{\"ok\":true,\"seq\":%" PRIu32 "}", job->seq);
        httpd_resp_set_type(job->req, "application/json");
        httpd_resp_set_hdr(job->req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(job->req, "Connection", "close");
        esp_err_t err = httpd_resp_send(job->req, body, HTTPD_RESP_USE_STRLEN);
        if (err == ESP_OK) {
            s_async_completed++;
        } else {
            s_async_failed++;
        }
        /* Reclaim async httpd_req_t strictly on non-httpd task to avoid ctrl_sock_semaphore deadlock. */
        if (xQueueSend(s_async_reclaim_queue, &job->req, 0) != pdTRUE) {
            ESP_LOGE(TAG, "[CASE6] async reclaim queue full; dropping request handle");
        }
        free(job);
    }

    bool more = false;
    xSemaphoreTake(s_outbound_lock, portMAX_DELAY);
    more = (uxQueueMessagesWaiting(s_async_ready_queue) > 0);
    if (!more) {
        s_outbound_drain_scheduled = false;
    }
    xSemaphoreGive(s_outbound_lock);

    if (more && s_https_server != NULL) {
        if (httpd_queue_work(s_https_server, outbound_drain_work, NULL) != ESP_OK) {
            s_ctrl_queue_retries++;
            xSemaphoreTake(s_outbound_lock, portMAX_DELAY);
            s_outbound_drain_scheduled = false;
            xSemaphoreGive(s_outbound_lock);
        }
    }
}

static void schedule_outbound_drain(void)
{
    bool need_kick = false;
    xSemaphoreTake(s_outbound_lock, portMAX_DELAY);
    if (!s_outbound_drain_scheduled && uxQueueMessagesWaiting(s_async_ready_queue) > 0) {
        s_outbound_drain_scheduled = true;
        need_kick = true;
    }
    xSemaphoreGive(s_outbound_lock);

    if (need_kick && s_https_server != NULL) {
        if (httpd_queue_work(s_https_server, outbound_drain_work, NULL) != ESP_OK) {
            s_ctrl_queue_retries++;
            xSemaphoreTake(s_outbound_lock, portMAX_DELAY);
            s_outbound_drain_scheduled = false;
            xSemaphoreGive(s_outbound_lock);
        }
    }
}

static void async_reclaim_task(void *arg)
{
    (void)arg;
    httpd_req_t *req = NULL;
    while (true) {
        if (xQueueReceive(s_async_reclaim_queue, &req, pdMS_TO_TICKS(10)) == pdTRUE) {
            httpd_req_async_handler_complete(req);
        }
        /* Retry coalesced outbound drain on 10 ms tick whenever ctrl_sock was full. */
        schedule_outbound_drain();
    }
}

static void async_worker_task(void *arg)
{
    (void)arg;
    async_job_t *job = NULL;
    while (xQueueReceive(s_async_queue, &job, portMAX_DELAY) == pdTRUE) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (xQueueSend(s_async_ready_queue, &job, portMAX_DELAY) != pdTRUE) {
            s_async_failed++;
            (void)xQueueSend(s_async_reclaim_queue, &job->req, portMAX_DELAY);
            free(job);
            continue;
        }
        schedule_outbound_drain();
    }
}

static uint32_t s_async_seq = 0;

static esp_err_t async_get_handler(httpd_req_t *req)
{
    httpd_req_t *copy = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &copy);
    if (err != ESP_OK) {
        s_async_failed++;
        return err;
    }
    async_job_t *job = (async_job_t *)calloc(1, sizeof(async_job_t));
    if (job == NULL) {
        httpd_req_async_handler_complete(copy);
        s_async_failed++;
        return ESP_ERR_NO_MEM;
    }
    job->req = copy;
    job->seq = ++s_async_seq;
    if (xQueueSend(s_async_queue, &job, 0) != pdTRUE) {
        s_async_failed++;
        httpd_resp_set_status(copy, "503 Service Unavailable");
        httpd_resp_sendstr(copy, "{\"error\":\"queue_full\"}");
        httpd_req_async_handler_complete(copy);
        free(job);
    }
    return ESP_OK;
}

static esp_err_t keepalive_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "keep-alive");
    return httpd_resp_sendstr(req, "{\"keepalive\":true}");
}

static esp_err_t stats_get_handler(httpd_req_t *req)
{
    int open_now = 0, peak = 0;
    uint32_t opened = 0, closed = 0;
    xSemaphoreTake(s_sock_lock, portMAX_DELAY);
    open_now = s_open_sockets;
    peak = s_peak_open_sockets;
    opened = s_total_opened;
    closed = s_total_closed;
    xSemaphoreGive(s_sock_lock);

    char body[448];
    snprintf(body, sizeof(body),
             "{\"internal_free\":%u,\"internal_min\":%u,\"psram_free\":%u,"
             "\"ws_clients\":%d,\"ws_sent\":%" PRIu32 ",\"ws_fail\":%" PRIu32 ","
             "\"ws_pong\":%" PRIu32 ",\"ws_evicted\":%" PRIu32 ","
             "\"async_ok\":%" PRIu32 ",\"async_fail\":%" PRIu32 ","
             "\"ctrl_retries\":%" PRIu32 ","
             "\"open_sockets\":%d,\"peak_open_sockets\":%d,"
             "\"total_opened\":%" PRIu32 ",\"total_closed\":%" PRIu32 ","
             "\"eth_disc\":%" PRIu32 "}",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
             ws_count_clients(),
             s_ws_sent, s_ws_send_fail,
             s_ws_pong_sent, s_ws_evicted,
             s_async_completed, s_async_failed,
             s_ctrl_queue_retries,
             open_now, peak, opened, closed,
             s_eth_disconnects);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, body);
}

static volatile uint32_t s_ws_tick = 0;
static volatile bool s_ws_push_scheduled = false;

static void ws_push_work_cb(void *arg)
{
    (void)arg;
    s_ws_push_scheduled = false;
    if (s_https_server == NULL) {
        return;
    }

    uint32_t tick = ++s_ws_tick;
    char payload[96];
    int n = snprintf(payload, sizeof(payload), "{\"seq\":%" PRIu32 ",\"type\":\"hb\"}", tick);

    int fds[MAX_WS_CLIENTS];
    xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    memcpy(fds, s_ws_fds, sizeof(fds));
    xSemaphoreGive(s_ws_lock);

    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (fds[i] < 0) {
            continue;
        }
        if (httpd_ws_get_fd_info(s_https_server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fds[i], false);
            continue;
        }
        httpd_ws_frame_t frame = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)payload,
            .len = (size_t)n,
            .final = true,
        };
        if (httpd_ws_send_frame_async(s_https_server, fds[i], &frame) == ESP_OK) {
            s_ws_sent++;
            /* Refresh LRU counter on every server push so idle-receive WSS survives LRU purge. */
            (void)httpd_sess_update_lru_counter(s_https_server, fds[i]);
        } else {
            s_ws_send_fail++;
            ws_remove_client(fds[i], false);
        }
    }
}

static void ws_push_task(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (s_https_server == NULL || s_ws_push_scheduled) {
            continue;
        }
        s_ws_push_scheduled = true;
        if (httpd_queue_work(s_https_server, ws_push_work_cb, NULL) != ESP_OK) {
            s_ws_push_scheduled = false;
        }
    }
}

static void run_case6_https_server(const char *ip_str)
{
    ESP_LOGI(TAG, "=== CASE 6: esp_https_server TLS1.3 + Frozen Ciphers + 5+5 + Keep-Alive LRU ===");
    strncpy(s_https_ip_str, ip_str, sizeof(s_https_ip_str) - 1);
    s_ws_lock = xSemaphoreCreateMutex();
    s_sock_lock = xSemaphoreCreateMutex();
    s_outbound_lock = xSemaphoreCreateMutex();
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        s_ws_fds[i] = -1;
        s_ws_client_closed[i] = false;
    }
    s_async_queue = xQueueCreate(32, sizeof(async_job_t *));
    s_async_ready_queue = xQueueCreate(32, sizeof(async_job_t *));
    s_async_reclaim_queue = xQueueCreate(32, sizeof(httpd_req_t *));

    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
    conf.servercert = server_cert_pem_start;
    conf.servercert_len = (size_t)(server_cert_pem_end - server_cert_pem_start);
    conf.prvtkey_pem = server_key_pem_start;
    conf.prvtkey_len = (size_t)(server_key_pem_end - server_key_pem_start);
    conf.tls_version = ESP_TLS_VER_ANY;
    conf.ciphersuites_list = k_cockpit_ciphersuites;
    conf.session_tickets = false;
    conf.httpd.max_open_sockets = 12;
    conf.httpd.max_resp_headers = 16;
    conf.httpd.max_uri_handlers = 8;
    conf.httpd.send_wait_timeout = 2;
    conf.httpd.recv_wait_timeout = 5;
    conf.httpd.lru_purge_enable = true;
    conf.httpd.stack_size = 10240;
    conf.httpd.open_fn = https_open_fn;
    conf.httpd.close_fn = https_close_fn;

    ESP_ERROR_CHECK(httpd_ssl_start(&s_https_server, &conf));

    httpd_uri_t ws_uri = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = ws_handler,
        .user_ctx = NULL,
        .is_websocket = true,
        .handle_ws_control_frames = true,
        .ws_pre_handshake_cb = ws_pre_handshake_cb,
        .ws_post_handshake_cb = ws_post_handshake_cb,
    };
    httpd_uri_t async_uri = {
        .uri = "/async",
        .method = HTTP_GET,
        .handler = async_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t ka_uri = {
        .uri = "/keepalive",
        .method = HTTP_GET,
        .handler = keepalive_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t stats_uri = {
        .uri = "/stats",
        .method = HTTP_GET,
        .handler = stats_get_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_https_server, &ws_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_https_server, &async_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_https_server, &ka_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_https_server, &stats_uri));

    xTaskCreate(async_worker_task, "async_wrk", 4096, NULL, 4, NULL);
    xTaskCreate(async_reclaim_task, "async_rcl", 4096, NULL, 5, NULL);
    xTaskCreate(ws_push_task, "ws_push", 4096, NULL, 4, NULL);

    log_heap_snapshot("case6_ready");
    ESP_LOGI(TAG, "[CASE6-READY] https://%s:443 (TLS1.3=on max_open_sockets=12 LWIP_MAX_SOCKETS=%d)",
             ip_str, CONFIG_LWIP_MAX_SOCKETS);
}

/* ==========================================================================
 * Case 4 (Scenario 2): Config-A Wi-Fi STA <-> Isolated SoftAP 20-Cycle Switch
 * ========================================================================== */
#ifdef CONFIG_SMOKE_MODE_CONFIG_A_WIFI
static void wifi_sta_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (s_sta_should_connect) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_sta_should_connect) {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_sta_ip_str, sizeof(s_sta_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(s_wifi_events, STA_GOT_IP_BIT);
    }
}

static bool run_case4_scenario2_wifi_sta_softap(void)
{
    ESP_LOGI(TAG, "=== CASE 4 (Scenario 2): Config-A Wi-Fi STA <-> Isolated SoftAP (%d cycles) ===", CASE4_CYCLES);

    if (strlen(CONFIG_SMOKE_WIFI_STA_SSID) == 0) {
        ESP_LOGE(TAG, "[CASE4-S2] FAIL: CONFIG_SMOKE_WIFI_STA_SSID is empty");
        return false;
    }

    s_wifi_events = xEventGroupCreate();
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    if (sta_netif == NULL) {
        ESP_LOGE(TAG, "[CASE4-S2] FAIL: esp_netif_create_default_wifi_sta returned NULL");
        return false;
    }

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, &wifi_sta_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &wifi_sta_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_sta_event_handler, NULL));

    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, CONFIG_SMOKE_WIFI_STA_SSID, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, CONFIG_SMOKE_WIFI_STA_PASS, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = (strlen(CONFIG_SMOKE_WIFI_STA_PASS) > 0)
        ? WIFI_AUTH_WPA_WPA2_PSK
        : WIFI_AUTH_OPEN;
    sta_cfg.sta.pmf_cfg.capable = true;
    sta_cfg.sta.pmf_cfg.required = false;

    s_sta_should_connect = true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_wifi_events, STA_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
    if ((bits & STA_GOT_IP_BIT) == 0) {
        ESP_LOGE(TAG, "[CASE4-S2] FAIL: Initial STA connection timeout");
        return false;
    }
    ESP_LOGI(TAG, "[CASE4-S2] Initial STA_IP=%s", s_sta_ip_str);

    int ok_count = 0;
    int fail_count = 0;
    size_t int_ref = 0;
    size_t max_drift = 0;
    int64_t sum_reconnect_ms = 0;
    int64_t max_reconnect_ms = 0;

    for (int cycle = 1; cycle <= CASE4_CYCLES; cycle++) {
        /* 1. Host stops STA while preserving sta_netif and initialized Wi-Fi driver. */
        s_sta_should_connect = false;
        xEventGroupClearBits(s_wifi_events, STA_GOT_IP_BIT);
        (void)esp_wifi_disconnect();
        ESP_ERROR_CHECK(esp_wifi_stop());

        /* 2. Recovery creates isolated SoftAP and binds port-80 HTTP server strictly to it. */
        esp_netif_inherent_config_t inh = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
        inh.if_key = REC_AP_IF_KEY;
        /* Keep ESP_NETIF_FLAG_AUTOUP so esp_netif_action_start() brings ap_netif and DHCP server UP. */
        esp_netif_t *ap_netif = esp_netif_create_wifi(WIFI_IF_AP, &inh);
        if (ap_netif == NULL) {
            ESP_LOGE(TAG, "[CASE4-S2] cycle %d FAIL: esp_netif_create_wifi returned NULL", cycle);
            fail_count++;
            continue;
        }
        /* esp_netif_create_wifi() does not register default AP handlers on ESP-IDF v6.1.1. */
        ESP_ERROR_CHECK(esp_wifi_set_default_wifi_ap_handlers());
        esp_event_handler_instance_t ap_wifi_inst = NULL;
        esp_event_handler_instance_t ap_ip_inst = NULL;
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &case4_ap_wifi_event_handler, NULL, &ap_wifi_inst));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, &case4_ap_ip_event_handler, NULL, &ap_ip_inst));

        esp_netif_ip_info_t ip_info = {0};
        IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
        esp_netif_dhcps_stop(ap_netif);
        ESP_ERROR_CHECK(esp_netif_set_ip_info(ap_netif, &ip_info));
        ESP_ERROR_CHECK(esp_netif_dhcps_start(ap_netif));

        wifi_config_t ap_cfg = {0};
        strncpy((char *)ap_cfg.ap.ssid, REC_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
        ap_cfg.ap.ssid_len = (uint8_t)strlen(REC_AP_SSID);
        strncpy((char *)ap_cfg.ap.password, REC_AP_PASS, sizeof(ap_cfg.ap.password) - 1);
        ap_cfg.ap.channel = 6;
        ap_cfg.ap.max_connection = 2;
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
        ESP_ERROR_CHECK(esp_wifi_start());
        vTaskDelay(pdMS_TO_TICKS(100));

        memset(&s_rec_ifr, 0, sizeof(s_rec_ifr));
        ESP_ERROR_CHECK(esp_netif_get_netif_impl_name(ap_netif, s_rec_ifr.ifr_name));

        httpd_handle_t rec_srv = NULL;
        httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
        hcfg.server_port = 80;
        hcfg.ctrl_port = 32769;
        hcfg.if_name = &s_rec_ifr;
        hcfg.max_open_sockets = 4;
        esp_err_t hret = httpd_start(&rec_srv, &hcfg);
        if (hret != ESP_OK) {
            ESP_LOGE(TAG, "[CASE4-S2] cycle %d FAIL: recovery httpd_start err=0x%x", cycle, (unsigned)hret);
            fail_count++;
        } else {
            httpd_uri_t root_uri = {
                .uri = "/",
                .method = HTTP_GET,
                .handler = rec_root_get_handler,
                .user_ctx = NULL,
            };
            ESP_ERROR_CHECK(httpd_register_uri_handler(rec_srv, &root_uri));
            if (cycle == 1) {
                ESP_LOGI(TAG, "[CASE4-S2-AP-STATE] cycle=%d ap_if=%s ap_netif_up=%d",
                         cycle, s_rec_ifr.ifr_name, esp_netif_is_netif_up(ap_netif) ? 1 : 0);
                probe_recovery_http_on_ap("[CASE4-S2-AP-PROBE]", s_rec_ifr.ifr_name);
            } else if (cycle == CASE4_CYCLES) {
                ESP_LOGI(TAG, "[CASE4-S2-AP-STATE] cycle=%d ap_if=%s ap_netif_up=%d",
                         cycle, s_rec_ifr.ifr_name, esp_netif_is_netif_up(ap_netif) ? 1 : 0);
                probe_recovery_http_on_ap("[CASE4-S2-AP-PROBE-C20]", s_rec_ifr.ifr_name);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(200));

        /* 3. Recovery teardown: destroy ONLY ap_netif; keep sta_netif and Wi-Fi driver intact. */
        if (rec_srv != NULL) {
            httpd_stop(rec_srv);
        }
        esp_netif_dhcps_stop(ap_netif);
        ESP_ERROR_CHECK(esp_wifi_stop());
        esp_netif_destroy_default_wifi(ap_netif);

        /* 4. Host restores STA mode and reconnects. */
        int64_t t0 = esp_timer_get_time();
        s_sta_ip_str[0] = '\0';
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
        s_sta_should_connect = true;
        ESP_ERROR_CHECK(esp_wifi_start());

        bits = xEventGroupWaitBits(s_wifi_events, STA_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
        int64_t reconnect_ms = (esp_timer_get_time() - t0) / 1000;
        if ((bits & STA_GOT_IP_BIT) == 0) {
            ESP_LOGE(TAG, "[CASE4-S2] cycle %d FAIL: STA reconnect timeout (%" PRId64 " ms)", cycle, reconnect_ms);
            fail_count++;
            continue;
        }
        if (hret == ESP_OK) {
            ok_count++;
        }
        sum_reconnect_ms += reconnect_ms;
        if (reconnect_ms > max_reconnect_ms) {
            max_reconnect_ms = reconnect_ms;
        }

        size_t int_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (cycle == 2) {
            int_ref = int_now;
        } else if (cycle > 2) {
            size_t diff = (int_now > int_ref) ? (int_now - int_ref) : (int_ref - int_now);
            if (diff > max_drift) {
                max_drift = diff;
            }
        }
        ESP_LOGI(TAG, "[CASE4-S2] cycle=%d/%d sta_ip=%s ap_if=%s reconnect_ms=%" PRId64 " internal_free=%u",
                 cycle, CASE4_CYCLES, s_sta_ip_str, s_rec_ifr.ifr_name, reconnect_ms, (unsigned)int_now);
    }

    int64_t avg_reconnect_ms = (ok_count > 0) ? (sum_reconnect_ms / ok_count) : -1;
    ESP_LOGI(TAG, "[CASE4-S2] SUMMARY: cycles=%d ok=%d fail=%d max_drift_after_c2=%u B (target <512 B) avg_reconnect_ms=%" PRId64 " max_reconnect_ms=%" PRId64,
             CASE4_CYCLES, ok_count, fail_count, (unsigned)max_drift, avg_reconnect_ms, max_reconnect_ms);
    return (fail_count == 0 && s_sta_ip_str[0] != '\0');
}
#endif /* CONFIG_SMOKE_MODE_CONFIG_A_WIFI */

/* ==========================================================================
 * Case 2: Encrypted NVS (HMAC scheme, Flash Encryption OFF) 3-Boot Verification
 * ========================================================================== */
#ifdef CONFIG_NVS_ENCRYPTION
#define CASE2_NS      "cockpit_sec"
#define CASE2_META_NS "smoke_meta"

static const char s_case2_pem[] =
    "-----BEGIN EC PRIVATE KEY-----\n"
    "COCKPIT_SMOKE_SECRET_PEM_MARKER_2026_LINE1\n"
    "MHcCAQEEIPfakeKeyMaterialForBspSmokeTestOnly0123456789ABCDEF\n"
    "-----END EC PRIVATE KEY-----\n";

static const uint8_t s_case2_kdf[] = {
    /* 4-byte version header: algo=PBKDF2(1), ver=1, iter_hi/lo placeholder */
    0x01, 0x00, 0x01, 0x86,
    /* 16-byte salt */
    0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
    0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F,
    /* 32-byte derived hash placeholder */
    0xDE, 0xAD, 0xBE, 0xEF, 0xCA, 0xFE, 0xBA, 0xBE,
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    /* ASCII canary for raw-flash plaintext scan */
    'C', 'O', 'C', 'K', 'P', 'I', 'T', '_', 'K', 'D', 'F', '_',
    'C', 'A', 'N', 'A', 'R', 'Y', '_', '9', '8', '7', '6', '5', '4',
};

static bool buf_contains_bytes(const uint8_t *haystack, size_t hay_len,
                               const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hay_len) {
        return false;
    }
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        if (memcmp(haystack + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static int scan_raw_nvs_for_plaintext(size_t *out_part_size, size_t *out_non_ff)
{
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (part == NULL) {
        ESP_LOGE(TAG, "[CASE2] FAIL: 'nvs' partition not found");
        return -1;
    }
    uint8_t *raw = (uint8_t *)malloc(part->size);
    if (raw == NULL) {
        ESP_LOGE(TAG, "[CASE2] FAIL: OOM allocating %u B for raw NVS scan", (unsigned)part->size);
        return -1;
    }
    esp_err_t err = esp_partition_read(part, 0, raw, part->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "[CASE2] FAIL: esp_partition_read err=0x%x", (unsigned)err);
        free(raw);
        return -1;
    }

    size_t non_ff = 0;
    for (size_t i = 0; i < part->size; i++) {
        if (raw[i] != 0xFF) {
            non_ff++;
        }
    }

    int leaks = 0;
    const char *needles[] = {
        "-----BEGIN",
        "COCKPIT_SMOKE_SECRET",
        "COCKPIT_KDF_CANARY",
    };
    for (size_t k = 0; k < sizeof(needles) / sizeof(needles[0]); k++) {
        if (buf_contains_bytes(raw, part->size, needles[k])) {
            ESP_LOGE(TAG, "[CASE2] PLAINTEXT LEAK DETECTED: '%s'", needles[k]);
            leaks++;
        }
    }

    free(raw);
    if (out_part_size != NULL) {
        *out_part_size = part->size;
    }
    if (out_non_ff != NULL) {
        *out_non_ff = non_ff;
    }
    return leaks;
}

static bool case2_verify_blobs(nvs_handle_t h, bool *out_pem_ok, bool *out_kdf_ok)
{
    uint8_t pem_buf[sizeof(s_case2_pem)];
    size_t pem_len = sizeof(pem_buf);
    esp_err_t epem = nvs_get_blob(h, "priv_key_pem", pem_buf, &pem_len);
    bool pem_ok = (epem == ESP_OK && pem_len == sizeof(s_case2_pem) &&
                   memcmp(pem_buf, s_case2_pem, sizeof(s_case2_pem)) == 0);

    uint8_t kdf_buf[sizeof(s_case2_kdf)];
    size_t kdf_len = sizeof(kdf_buf);
    esp_err_t ekdf = nvs_get_blob(h, "kdf_record", kdf_buf, &kdf_len);
    bool kdf_ok = (ekdf == ESP_OK && kdf_len == sizeof(s_case2_kdf) &&
                   memcmp(kdf_buf, s_case2_kdf, sizeof(s_case2_kdf)) == 0);

    if (out_pem_ok != NULL) {
        *out_pem_ok = pem_ok;
    }
    if (out_kdf_ok != NULL) {
        *out_kdf_ok = kdf_ok;
    }
    return pem_ok && kdf_ok;
}

static void run_case2_encrypted_nvs(void)
{
    ESP_LOGI(TAG, "=== CASE 2: Encrypted NVS (HMAC, BLOCK_KEY%d) ===", CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID);

    esp_err_t nvs_err = nvs_flash_init();
    ESP_LOGI(TAG, "[CASE2] nvs_flash_init() returned: 0x%x (%s)",
             (unsigned)nvs_err, esp_err_to_name(nvs_err));
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "[CASE2] Erasing legacy/unencrypted NVS partition and re-initializing encrypted NVS");
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
        ESP_LOGI(TAG, "[CASE2] nvs_flash_init() after erase returned: 0x%x (%s)",
                 (unsigned)nvs_err, esp_err_to_name(nvs_err));
    }
    ESP_ERROR_CHECK(nvs_err);
    log_heap_snapshot("post_encrypted_nvs");

    nvs_handle_t meta = 0;
    ESP_ERROR_CHECK(nvs_open(CASE2_META_NS, NVS_READWRITE, &meta));
    uint8_t done = 0;
    if (nvs_get_u8(meta, "case2_done", &done) == ESP_OK && done == 1) {
        nvs_close(meta);
        ESP_LOGI(TAG, "[CASE2] Already completed in previous boot; idle.");
        return;
    }
    nvs_close(meta);

    nvs_handle_t h = 0;
    ESP_ERROR_CHECK(nvs_open(CASE2_NS, NVS_READWRITE, &h));
    uint8_t stage = 0;
    esp_err_t est = nvs_get_u8(h, "stage", &stage);
    if (est != ESP_OK) {
        stage = 0;
    }

    if (stage == 0) {
        ESP_ERROR_CHECK(nvs_set_blob(h, "priv_key_pem", s_case2_pem, sizeof(s_case2_pem)));
        ESP_ERROR_CHECK(nvs_set_blob(h, "kdf_record", s_case2_kdf, sizeof(s_case2_kdf)));
        ESP_ERROR_CHECK(nvs_set_u8(h, "stage", 1));
        ESP_ERROR_CHECK(nvs_commit(h));
        nvs_close(h);

        size_t part_size = 0, non_ff = 0;
        int leaks = scan_raw_nvs_for_plaintext(&part_size, &non_ff);
        ESP_LOGI(TAG, "[CASE2] BOOT1: wrote PEM (%u B) + KDF (%u B), raw NVS scan (%u B, non_ff=%u): plaintext_leaks=%d",
                 (unsigned)sizeof(s_case2_pem), (unsigned)sizeof(s_case2_kdf),
                 (unsigned)part_size, (unsigned)non_ff, leaks);
        if (leaks != 0 || non_ff == 0) {
            ESP_LOGE(TAG, "[CASE2] BOOT1 FAIL: raw NVS ciphertext check failed!");
            return;
        }
        ESP_LOGI(TAG, "[CASE2] BOOT1 triggering esp_restart() in 500 ms...");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    } else if (stage == 1) {
        bool pem_ok = false, kdf_ok = false;
        bool ok = case2_verify_blobs(h, &pem_ok, &kdf_ok);
        ESP_LOGI(TAG, "[CASE2] BOOT2 (post-esp_restart): PEM_match=%s KDF_match=%s",
                 pem_ok ? "OK" : "FAIL", kdf_ok ? "OK" : "FAIL");
        if (!ok) {
            nvs_close(h);
            ESP_LOGE(TAG, "[CASE2] BOOT2 FAIL: data mismatch after soft restart!");
            return;
        }
        ESP_ERROR_CHECK(nvs_set_u8(h, "stage", 2));
        ESP_ERROR_CHECK(nvs_commit(h));
        nvs_close(h);
        ESP_LOGI(TAG, "[CASE2-READY-FOR-REFLASH]");
    } else if (stage == 2) {
        bool pem_ok = false, kdf_ok = false;
        bool ok = case2_verify_blobs(h, &pem_ok, &kdf_ok);
        ESP_LOGI(TAG, "[CASE2] BOOT3 (post-hard-reset/reflash): PEM_match=%s KDF_match=%s",
                 pem_ok ? "OK" : "FAIL", kdf_ok ? "OK" : "FAIL");
        if (!ok) {
            nvs_close(h);
            ESP_LOGE(TAG, "[CASE2] BOOT3 FAIL: data mismatch after hard reset/reflash!");
            return;
        }
        ESP_ERROR_CHECK(nvs_erase_all(h));
        ESP_ERROR_CHECK(nvs_commit(h));
        nvs_close(h);

        ESP_ERROR_CHECK(nvs_open(CASE2_NS, NVS_READONLY, &h));
        size_t len = 0;
        esp_err_t epem = nvs_get_blob(h, "priv_key_pem", NULL, &len);
        esp_err_t ekdf = nvs_get_blob(h, "kdf_record", NULL, &len);
        nvs_close(h);
        ESP_LOGI(TAG, "[CASE2] Post-erase lookup: priv_key_pem=%s kdf_record=%s",
                 esp_err_to_name(epem), esp_err_to_name(ekdf));
        if (epem != ESP_ERR_NVS_NOT_FOUND || ekdf != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "[CASE2] BOOT3 FAIL: namespace erase did not clear sensitive keys!");
            return;
        }

        size_t part_size = 0, non_ff = 0;
        int leaks = scan_raw_nvs_for_plaintext(&part_size, &non_ff);
        ESP_LOGI(TAG, "[CASE2] Post-erase raw NVS scan (%u B, non_ff=%u): plaintext_leaks=%d",
                 (unsigned)part_size, (unsigned)non_ff, leaks);
        if (leaks != 0) {
            ESP_LOGE(TAG, "[CASE2] BOOT3 FAIL: plaintext leak after erase!");
            return;
        }

        ESP_ERROR_CHECK(nvs_open(CASE2_META_NS, NVS_READWRITE, &meta));
        ESP_ERROR_CHECK(nvs_set_u8(meta, "case2_done", 1));
        ESP_ERROR_CHECK(nvs_commit(meta));
        nvs_close(meta);
        ESP_LOGI(TAG, "[CASE2] ALL PASS: HMAC encrypted NVS (BLOCK_KEY%d) soft-restart + hard-reset/reflash + raw-flash-ciphertext + factory-erase verified!",
                 CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID);
    } else {
        nvs_close(h);
        ESP_LOGE(TAG, "[CASE2] Unexpected stage=%u", (unsigned)stage);
    }
}
#endif /* CONFIG_NVS_ENCRYPTION */

void app_main(void)
{
    run_phase0_baseline();
#if defined(CONFIG_SMOKE_MODE_PHASE2_CASE2)
    run_case2_encrypted_nvs();
    return;
#elif defined(CONFIG_SMOKE_MODE_CONFIG_A_WIFI)
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    log_heap_snapshot("post_encrypted_nvs");
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    if (run_case4_scenario2_wifi_sta_softap()) {
        start_case7_mdns();
        run_case6_https_server(s_sta_ip_str);
    } else {
        ESP_LOGE(TAG, "Skipping Case 6 over Wi-Fi because Case 4 Scenario 2 failed.");
    }
    return;
#else
    run_case1_psram_and_tls_memory();
    run_case5_pbkdf2();
    run_case7_pki_on_task();

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    if (run_case3_ethernet()) {
        start_case7_mdns();
        run_case4_softap_isolation_cycles();
        run_case6_https_server(s_eth_ip_str);
    } else {
        ESP_LOGE(TAG, "Skipping Case 4 and Case 6 because Ethernet did not acquire an IP.");
    }
#endif
}
