#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_cockpit.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
#include "esp_cockpit_test_fi.h"
#endif

static const char *TAG = "cockpit_e2e";

/* Embedded test-only CA and initial device identity (NUL-terminated by EMBED_TXTFILES). */
extern const uint8_t ca_cert_pem_start[] asm("_binary_ca_cert_pem_start");
extern const uint8_t ca_cert_pem_end[] asm("_binary_ca_cert_pem_end");
extern const uint8_t device_cert_pem_start[] asm("_binary_device_cert_pem_start");
extern const uint8_t device_cert_pem_end[] asm("_binary_device_cert_pem_end");
extern const uint8_t device_key_pem_start[] asm("_binary_device_key_pem_start");
extern const uint8_t device_key_pem_end[] asm("_binary_device_key_pem_end");
extern const uint8_t bundle_pub_pem_start[] asm("_binary_bundle_pub_pem_start");
extern const uint8_t bundle_pub_pem_end[] asm("_binary_bundle_pub_pem_end");
extern const uint8_t webui_v2_valid_gz_start[] asm("_binary_webui_v2_valid_gz_start");
extern const uint8_t webui_v2_valid_gz_end[] asm("_binary_webui_v2_valid_gz_end");
extern const uint8_t webui_v2_badsig_gz_start[] asm("_binary_webui_v2_badsig_gz_start");
extern const uint8_t webui_v2_badsig_gz_end[] asm("_binary_webui_v2_badsig_gz_end");
extern const uint8_t webui_v1_downgrade_gz_start[] asm("_binary_webui_v1_downgrade_gz_start");
extern const uint8_t webui_v1_downgrade_gz_end[] asm("_binary_webui_v1_downgrade_gz_end");

#define NET_GOT_IP_BIT BIT0
#define REC_AP_IF_KEY  "esp_cockpit_rec_ap"

static EventGroupHandle_t s_net_events = NULL;
static char s_ip_str[32] = "0.0.0.0";
static esp_cockpit_handle_t s_cockpit = NULL;

#if CONFIG_E2E_MODE_CONFIG_B_ETH
static esp_eth_handle_t s_eth_handle = NULL;
static esp_netif_t *s_eth_netif = NULL;
#else
static esp_netif_t *s_sta_netif = NULL;
static volatile bool s_wifi_paused_for_recovery = false;
static TaskHandle_t s_wifi_resume_task = NULL;
#endif

static const char *const k_mode_vals[] = { "auto", "manual", "eco" };
static const char *const k_mode_lbls[] = { "Auto", "Manual", "Eco" };

typedef struct {
    SemaphoreHandle_t lock;
    bool enabled;
    int32_t setpoint;
    double temp_c;
    char mode[16];
    char secret[65];
    uint32_t enabled_ver;
    uint32_t setpoint_ver;
    uint32_t temp_ver;
    uint32_t mode_ver;
    uint32_t secret_ver;
} demo_state_t;

static demo_state_t s_state = {
    .lock = NULL,
    .enabled = false,
    .setpoint = 50,
    .temp_c = 25.5,
    .mode = "auto",
    .secret = "",
    .enabled_ver = 1u,
    .setpoint_ver = 1u,
    .temp_ver = 1u,
    .mode_ver = 1u,
    .secret_ver = 1u,
};

static volatile uint32_t s_push_interval_ms = 0u;
static void push_io_attrs_once(void);

static void push_task_fn(void *arg)
{
    (void)arg;
    uint32_t tick = 0u;
    for (;;) {
        const uint32_t interval = s_push_interval_ms;
        if (interval == 0u || s_cockpit == NULL) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(interval));
        if (s_push_interval_ms == 0u) {
            continue;
        }
        tick++;
        xSemaphoreTake(s_state.lock, portMAX_DELAY);
        s_state.setpoint = (s_state.setpoint + 1) % 101;
        s_state.setpoint_ver++;
        s_state.temp_c = 20.0 + (double)(tick % 100u) * 0.1;
        s_state.temp_ver++;
        xSemaphoreGive(s_state.lock);
        (void)esp_cockpit_attribute_changed(
            s_cockpit, "0", 1u, "demo", 4u, "setpoint", sizeof("setpoint") - 1u);
        (void)esp_cockpit_attribute_changed(
            s_cockpit, "0", 1u, "demo", 4u, "temp_c", sizeof("temp_c") - 1u);

        /* Also push composite ch1/io attributes subscribed by stress_5x5.py. */
        push_io_attrs_once();
    }
}

typedef struct {
    esp_cockpit_operation_handle_t op;
    int32_t result_val;
} async_op_ctx_t;

static void async_double_task(void *arg)
{
    async_op_ctx_t *ctx = (async_op_ctx_t *)arg;
    vTaskDelay(pdMS_TO_TICKS(100));
    (void)esp_cockpit_operation_set_progress(ctx->op, 1u, 2u);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_cockpit_value_t v;
    memset(&v, 0, sizeof(v));
    v.type = ESP_COCKPIT_VALUE_INT32;
    v.as.int32 = ctx->result_val;
    (void)esp_cockpit_operation_complete(ctx->op, &v);
    free(ctx);
    vTaskDelete(NULL);
}

static esp_cockpit_callback_status_t demo_read(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    demo_state_t *st = (demo_state_t *)user_ctx;
    if (st == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "e%" PRIu32, st->enabled_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_BOOL;
            out->value.as.boolean = st->enabled;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "s%" PRIu32, st->setpoint_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT32;
            out->value.as.int32 = st->setpoint;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "temp_c") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "t%" PRIu32, st->temp_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_DOUBLE;
            out->value.as.number = st->temp_c;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "mode") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "m%" PRIu32, st->mode_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only && out->string_buffer != NULL) {
            const size_t mlen = strlen(st->mode);
            if (mlen + 1u <= out->string_capacity) {
                memcpy(out->string_buffer, st->mode, mlen + 1u);
                out->has_value = true;
                out->value.type = ESP_COCKPIT_VALUE_STRING;
                out->value.as.string.data = out->string_buffer;
                out->value.as.string.length = mlen;
            }
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "secret") == 0) {
        /* Write-only attribute: provide version token only; never emit value. */
        const int n = snprintf(out->version_buffer, out->version_capacity, "k%" PRIu32, st->secret_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        out->has_value = false;
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t demo_write(
    const char *attribute_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    demo_state_t *st = (demo_state_t *)user_ctx;
    if (st == NULL || value == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    char cur_ver[24];
    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0 && value->type == ESP_COCKPIT_VALUE_BOOL) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "e%" PRIu32, st->enabled_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->enabled = value->as.boolean;
        st->enabled_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "e%" PRIu32, st->enabled_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0 && value->type == ESP_COCKPIT_VALUE_INT32) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "s%" PRIu32, st->setpoint_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->setpoint = value->as.int32;
        st->setpoint_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "s%" PRIu32, st->setpoint_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "temp_c") == 0 && value->type == ESP_COCKPIT_VALUE_DOUBLE) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "t%" PRIu32, st->temp_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->temp_c = value->as.number;
        st->temp_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "t%" PRIu32, st->temp_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "mode") == 0 && value->type == ESP_COCKPIT_VALUE_STRING) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "m%" PRIu32, st->mode_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        const size_t mlen = (value->as.string.length < sizeof(st->mode) - 1u)
            ? value->as.string.length
            : (sizeof(st->mode) - 1u);
        if (value->as.string.data != NULL && mlen > 0u) {
            memcpy(st->mode, value->as.string.data, mlen);
        }
        st->mode[mlen] = '\0';
        st->mode_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "m%" PRIu32, st->mode_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "secret") == 0 && value->type == ESP_COCKPIT_VALUE_STRING) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "k%" PRIu32, st->secret_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        const size_t slen = (value->as.string.length < sizeof(st->secret) - 1u)
            ? value->as.string.length
            : (sizeof(st->secret) - 1u);
        if (value->as.string.data != NULL && slen > 0u) {
            memcpy(st->secret, value->as.string.data, slen);
        }
        st->secret[slen] = '\0';
        st->secret_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "k%" PRIu32, st->secret_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t cmd_double_val(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    (void)user_ctx;
    if (arguments == NULL || argument_count != 1u || !arguments[0].present ||
        arguments[0].value.type != ESP_COCKPIT_VALUE_INT32) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    const int32_t x = arguments[0].value.as.int32;
    if (x == 77) {
        async_op_ctx_t *ctx = (async_op_ctx_t *)calloc(1u, sizeof(*ctx));
        if (ctx == NULL) {
            return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        }
        if (esp_cockpit_operation_begin(s_cockpit, &ctx->op) != ESP_OK) {
            free(ctx);
            return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        }
        ctx->result_val = x * 2;
        if (xTaskCreate(async_double_task, "e2e_async", 4096u, ctx, 3, NULL) != pdPASS) {
            (void)esp_cockpit_operation_abort(ctx->op);
            free(ctx);
            return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        }
        *out_operation = ctx->op;
        return ESP_COCKPIT_CALLBACK_ACCEPTED;
    }
    out_result->value.type = ESP_COCKPIT_VALUE_INT32;
    out_result->value.as.int32 = x * 2;
    return ESP_COCKPIT_CALLBACK_OK;
}

static esp_cockpit_callback_status_t method_e2e_ping(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)arguments;
    (void)argument_count;
    (void)out_operation;
    (void)error;
    (void)user_ctx;
    static const char k_pong[] = "pong";
    if (out_result->string_buffer != NULL && out_result->string_capacity >= sizeof(k_pong)) {
        memcpy(out_result->string_buffer, k_pong, sizeof(k_pong));
        out_result->value.type = ESP_COCKPIT_VALUE_STRING;
        out_result->value.as.string.data = out_result->string_buffer;
        out_result->value.as.string.length = sizeof(k_pong) - 1u;
    } else {
        out_result->value.type = ESP_COCKPIT_VALUE_STRING;
        out_result->value.as.string.data = k_pong;
        out_result->value.as.string.length = sizeof(k_pong) - 1u;
    }
    return ESP_COCKPIT_CALLBACK_OK;
}

static const esp_cockpit_attribute_descriptor_t k_demo_attrs[] = {
    ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled"),
    ESP_COCKPIT_ATTR_INT32_STEP("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, 1, "%", "Setpoint"),
    ESP_COCKPIT_ATTR_DOUBLE_EX("temp_c", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -40.0, 125.0, 0.5, true, 1, "C", "Temperature"),
    ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_mode_vals, k_mode_lbls, 3, "Mode"),
    ESP_COCKPIT_ATTR_STRING("secret", ESP_COCKPIT_ACCESS_WRITE, 64, "Secret"),
};

static const esp_cockpit_parameter_descriptor_t k_double_args[] = {
    ESP_COCKPIT_ARG_INT32("x", true, -1000, 1000, NULL, "Input"),
};

static const esp_cockpit_command_descriptor_t k_demo_cmds[] = {
    {
        .id = "double_val",
        .arguments = k_double_args,
        .argument_count = 1u,
        .result = {
            .type = ESP_COCKPIT_VALUE_INT32,
            .required = true,
        },
        .retry_safe = true,
        .invoke = cmd_double_val,
        .user_ctx = NULL,
    },
};

/* Extended multi-endpoint I/O cluster exercising int64, uint64, bitmap, raw, struct, and array. */
typedef struct {
    SemaphoreHandle_t lock;
    int64_t counter;
    uint64_t energy_wh;
    uint64_t fault_mask;
    uint8_t calib_blob[64];
    size_t calib_len;
    int32_t sched_hour;
    bool sched_enabled;
    int32_t levels[4];
    size_t level_count;
    uint32_t counter_ver;
    uint32_t energy_ver;
    uint32_t fault_ver;
    uint32_t calib_ver;
    uint32_t sched_ver;
    uint32_t levels_ver;
} io_state_t;

static io_state_t s_io_state = {
    .lock = NULL,
    .counter = -1000LL,
    .energy_wh = 420ULL,
    .fault_mask = 0x1u,
    .calib_blob = { 0xDE, 0xAD, 0xBE, 0xEF },
    .calib_len = 4u,
    .sched_hour = 8,
    .sched_enabled = true,
    .levels = { 20, 50, 80, 0 },
    .level_count = 3u,
    .counter_ver = 1u,
    .energy_ver = 1u,
    .fault_ver = 1u,
    .calib_ver = 1u,
    .sched_ver = 1u,
    .levels_ver = 1u,
};

static void push_io_attrs_once(void)
{
    if (s_io_state.lock == NULL || s_cockpit == NULL) {
        return;
    }
    xSemaphoreTake(s_io_state.lock, portMAX_DELAY);
    s_io_state.counter += 1LL;
    s_io_state.counter_ver++;
    s_io_state.sched_hour = (s_io_state.sched_hour + 1) % 24;
    s_io_state.sched_ver++;
    if (s_io_state.level_count == 0u) {
        s_io_state.level_count = 1u;
        s_io_state.levels[0] = 0;
    }
    s_io_state.levels[0] = (s_io_state.levels[0] + 1) % 101;
    s_io_state.levels_ver++;
    xSemaphoreGive(s_io_state.lock);
    (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "counter", 7u);
    (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "schedule", 8u);
    (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "levels", 6u);
}

static bool write_ver_tok(esp_cockpit_text_t *out_ver, char *buf, size_t cap, char prefix, uint32_t ver)
{
    const int n = snprintf(buf, cap, "%c%" PRIu32, prefix, ver);
    if (n <= 0 || (size_t)n >= cap) {
        return false;
    }
    out_ver->data = buf;
    out_ver->length = (size_t)n;
    return true;
}

static bool match_ver_tok(esp_cockpit_text_t expected, char prefix, uint32_t ver)
{
    char cur[24];
    const int n = snprintf(cur, sizeof(cur), "%c%" PRIu32, prefix, ver);
    return (n > 0 && expected.data != NULL && expected.length == (size_t)n &&
            memcmp(expected.data, cur, (size_t)n) == 0);
}

static esp_cockpit_callback_status_t io_read(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    io_state_t *st = (io_state_t *)user_ctx;
    if (st == NULL || attribute_id == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "counter") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'c', st->counter_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT64;
            out->value.as.int64 = st->counter;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "energy_wh") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'w', st->energy_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_UINT64;
            out->value.as.uint64 = st->energy_wh;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "fault_mask") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'f', st->fault_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_BITMAP;
            out->value.as.bitmap = st->fault_mask;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "calib_blob") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'b', st->calib_ver);
        if (!version_only) {
            if (out->raw_buffer == NULL || st->calib_len > out->raw_capacity) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            if (st->calib_len > 0u) {
                memcpy(out->raw_buffer, st->calib_blob, st->calib_len);
            }
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_RAW;
            out->value.as.raw.data = out->raw_buffer;
            out->value.as.raw.length = st->calib_len;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "schedule") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'h', st->sched_ver);
        if (!version_only) {
            esp_cockpit_struct_field_value_t *fields = esp_cockpit_arena_alloc_fields(out->arena, 2u);
            if (fields == NULL) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            fields[0].id = "hour";
            fields[0].present = true;
            fields[0].value.type = ESP_COCKPIT_VALUE_INT32;
            fields[0].value.as.int32 = st->sched_hour;
            fields[1].id = "enabled";
            fields[1].present = true;
            fields[1].value.type = ESP_COCKPIT_VALUE_BOOL;
            fields[1].value.as.boolean = st->sched_enabled;
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_STRUCT;
            out->value.as.object.fields = fields;
            out->value.as.object.field_count = 2u;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "levels") == 0) {
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'l', st->levels_ver);
        if (!version_only) {
            esp_cockpit_value_t *items = (st->level_count > 0u)
                ? esp_cockpit_arena_alloc_items(out->arena, st->level_count)
                : NULL;
            if (st->level_count > 0u && items == NULL) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            for (size_t i = 0u; i < st->level_count; ++i) {
                items[i].type = ESP_COCKPIT_VALUE_INT32;
                items[i].as.int32 = st->levels[i];
            }
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_ARRAY;
            out->value.as.array.items = items;
            out->value.as.array.item_count = st->level_count;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t io_write(
    const char *attribute_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    io_state_t *st = (io_state_t *)user_ctx;
    if (st == NULL || attribute_id == NULL || value == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "counter") == 0 && value->type == ESP_COCKPIT_VALUE_INT64) {
        if (!match_ver_tok(expected_version, 'c', st->counter_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->counter = value->as.int64;
        st->counter_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'c', st->counter_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "energy_wh") == 0 && value->type == ESP_COCKPIT_VALUE_UINT64) {
        if (!match_ver_tok(expected_version, 'w', st->energy_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->energy_wh = value->as.uint64;
        st->energy_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'w', st->energy_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "fault_mask") == 0 && value->type == ESP_COCKPIT_VALUE_BITMAP) {
        if (!match_ver_tok(expected_version, 'f', st->fault_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->fault_mask = value->as.bitmap;
        st->fault_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'f', st->fault_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "calib_blob") == 0 && value->type == ESP_COCKPIT_VALUE_RAW) {
        if (!match_ver_tok(expected_version, 'b', st->calib_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        if (value->as.raw.length > sizeof(st->calib_blob)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_ERROR;
        }
        if (value->as.raw.length > 0u && value->as.raw.data != NULL) {
            memcpy(st->calib_blob, value->as.raw.data, value->as.raw.length);
        }
        st->calib_len = value->as.raw.length;
        st->calib_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'b', st->calib_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "schedule") == 0 && value->type == ESP_COCKPIT_VALUE_STRUCT) {
        if (!match_ver_tok(expected_version, 'h', st->sched_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        for (size_t i = 0u; i < value->as.object.field_count; ++i) {
            const esp_cockpit_struct_field_value_t *f = &value->as.object.fields[i];
            if (!f->present || f->id == NULL) {
                continue;
            }
            if (strcmp(f->id, "hour") == 0 && f->value.type == ESP_COCKPIT_VALUE_INT32) {
                st->sched_hour = f->value.as.int32;
            } else if (strcmp(f->id, "enabled") == 0 && f->value.type == ESP_COCKPIT_VALUE_BOOL) {
                st->sched_enabled = f->value.as.boolean;
            }
        }
        st->sched_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'h', st->sched_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "levels") == 0 && value->type == ESP_COCKPIT_VALUE_ARRAY) {
        if (!match_ver_tok(expected_version, 'l', st->levels_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        if (value->as.array.item_count > 4u) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_ERROR;
        }
        for (size_t i = 0u; i < value->as.array.item_count; ++i) {
            if (value->as.array.items[i].type == ESP_COCKPIT_VALUE_INT32) {
                st->levels[i] = value->as.array.items[i].as.int32;
            }
        }
        st->level_count = value->as.array.item_count;
        st->levels_ver++;
        (void)write_ver_tok(&out->version, out->version_buffer, out->version_capacity, 'l', st->levels_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static const esp_cockpit_bitmap_bit_descriptor_t k_fault_bits[] = {
    { 0u, "over_temp", "Over Temp" },
    { 1u, "over_volt", "Over Volt" },
    { 2u, "sensor_err", "Sensor Err" },
};

static const esp_cockpit_parameter_descriptor_t k_schedule_fields[] = {
    ESP_COCKPIT_FIELD_INT32("hour", true, 0, 23, "h", "Hour"),
    ESP_COCKPIT_FIELD_BOOL("enabled", true, "Enabled"),
};

static const esp_cockpit_parameter_descriptor_t k_level_elem =
    ESP_COCKPIT_FIELD_INT32(NULL, true, 0, 100, "%", "Level");

static const esp_cockpit_attribute_descriptor_t k_io_attrs[] = {
    ESP_COCKPIT_ATTR_INT64_STEP("counter", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -1000000000000LL, 1000000000000LL, 1000LL, "ticks", "Counter"),
    ESP_COCKPIT_ATTR_UINT64_STEP("energy_wh", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0ULL, 10000000000000ULL, 10ULL, "Wh", "Energy"),
    ESP_COCKPIT_ATTR_BITMAP("fault_mask", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 3u, 0x7u, k_fault_bits, 3u, "Fault Mask"),
    ESP_COCKPIT_ATTR_RAW("calib_blob", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64u, "Calibration Blob"),
    ESP_COCKPIT_ATTR_STRUCT("schedule", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_schedule_fields, 2u, "Schedule"),
    ESP_COCKPIT_ATTR_ARRAY("levels", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, &k_level_elem, 0u, 4u, "Levels"),
};

static const esp_cockpit_cluster_descriptor_t k_demo_clusters[] = {
    {
        .endpoint_id = "0",
        .cluster_id = "demo",
        .endpoint_label = "Controller",
        .cluster_label = "Demo",
        .schema_version = 1u,
        .attributes = k_demo_attrs,
        .attribute_count = sizeof(k_demo_attrs) / sizeof(k_demo_attrs[0]),
        .commands = k_demo_cmds,
        .command_count = sizeof(k_demo_cmds) / sizeof(k_demo_cmds[0]),
        .read = demo_read,
        .write = demo_write,
        .user_ctx = &s_state,
    },
    {
        .endpoint_id = "ch1",
        .cluster_id = "io",
        .endpoint_label = "Channel 1",
        .cluster_label = "Extended I/O",
        .schema_version = 1u,
        .attributes = k_io_attrs,
        .attribute_count = sizeof(k_io_attrs) / sizeof(k_io_attrs[0]),
        .commands = NULL,
        .command_count = 0u,
        .read = io_read,
        .write = io_write,
        .user_ctx = &s_io_state,
    },
};

static const esp_cockpit_parameter_descriptor_t k_ping_args[] = {
    ESP_COCKPIT_ARG_STRING("msg", false, 32, "Optional message"),
};

static const esp_cockpit_method_descriptor_t k_demo_methods[] = {
    {
        .method = "com.acme.e2e.ping",
        .endpoint_id = "0",
        .cluster_id = "demo",
        .arguments = k_ping_args,
        .argument_count = 1u,
        .result = {
            .type = ESP_COCKPIT_VALUE_STRING,
            .required = true,
            .max_bytes = 64u,
        },
        .retry_safe = true,
        .invoke = method_e2e_ping,
        .user_ctx = NULL,
    },
};

static const char *const k_demo_caps[] = {
    "e2e_demo",
};

static const esp_cockpit_app_descriptor_t k_demo_app = {
    .namespace_id = "com.acme.e2e",
    .clusters = k_demo_clusters,
    .cluster_count = sizeof(k_demo_clusters) / sizeof(k_demo_clusters[0]),
    .methods = k_demo_methods,
    .method_count = sizeof(k_demo_methods) / sizeof(k_demo_methods[0]),
    .capabilities = k_demo_caps,
    .capability_count = sizeof(k_demo_caps) / sizeof(k_demo_caps[0]),
    .app_error_first = 0,
    .app_error_last = 0,
};

static void on_cockpit_event(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *event,
    void *user_ctx)
{
    (void)handle;
    (void)user_ctx;
    if (event->event_id == ESP_COCKPIT_EVENT_STATE_CHANGED) {
        ESP_LOGI(TAG, "[E2E-EVT] state %d -> %d (err=0x%x)",
                 (int)event->data.state_changed.old_state,
                 (int)event->data.state_changed.new_state,
                 (unsigned)event->data.state_changed.last_error);
    } else if (event->event_id == ESP_COCKPIT_EVENT_INIT_WINDOW_OPENED) {
        ESP_LOGI(TAG, "[E2E-EVT] init_window_opened");
    } else if (event->event_id == ESP_COCKPIT_EVENT_INIT_WINDOW_CLOSED) {
        ESP_LOGI(TAG, "[E2E-EVT] init_window_closed completed=%d",
                 event->data.init_window_closed.completed ? 1 : 0);
    } else if (event->event_id == ESP_COCKPIT_EVENT_RECOVERY_WINDOW_CLOSED) {
        ESP_LOGI(TAG, "[E2E-EVT] recovery_window_closed");
#if !CONFIG_E2E_MODE_CONFIG_B_ETH
        if (s_wifi_resume_task != NULL) {
            xTaskNotifyGive(s_wifi_resume_task);
        }
#endif
    } else if (event->event_id == ESP_COCKPIT_EVENT_CERT_EXPIRED) {
        ESP_LOGI(TAG, "[E2E-EVT] CERT_EXPIRED");
    } else {
        ESP_LOGI(TAG, "[E2E-EVT] event_id=%d", (int)event->event_id);
    }
}

#if CONFIG_E2E_MODE_CONFIG_B_ETH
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
    return ESP_OK;
}

static void net_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == ETH_EVENT && event_id == ETHERNET_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "[E2E-NET] ETH link down");
        xEventGroupClearBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "[E2E-NET] ETH_IP=%s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_primary_network(void)
{
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&netif_cfg);
    if (s_eth_netif == NULL) {
        return false;
    }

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
        return false;
    }
    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&eth_cfg, &s_eth_handle));
    ESP_ERROR_CHECK(eth_phy_yt8531_specific_init(s_eth_handle));
    ESP_ERROR_CHECK(esp_netif_attach(s_eth_netif, esp_eth_new_netif_glue(s_eth_handle)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_eth_start(s_eth_handle));
    EventBits_t bits = xEventGroupWaitBits(s_net_events, NET_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
    return (bits & NET_GOT_IP_BIT) != 0;
}
#else
static void net_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        }
        if (!s_wifi_paused_for_recovery) {
            (void)esp_wifi_connect();
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "[E2E-NET] WIFI_IP=%s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_primary_network(void)
{
    s_sta_netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &net_event_handler, NULL));
    wifi_config_t sta_cfg;
    memset(&sta_cfg, 0, sizeof(sta_cfg));
    strncpy((char *)sta_cfg.sta.ssid, CONFIG_E2E_WIFI_SSID, sizeof(sta_cfg.sta.ssid) - 1u);
    strncpy((char *)sta_cfg.sta.password, CONFIG_E2E_WIFI_PASSWORD, sizeof(sta_cfg.sta.password) - 1u);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(s_net_events, NET_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
    return (bits & NET_GOT_IP_BIT) != 0;
}

static void wifi_resume_task_fn(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(100));
        s_wifi_paused_for_recovery = false;
        (void)esp_wifi_set_mode(WIFI_MODE_STA);
        (void)esp_wifi_start();
        ESP_LOGI(TAG, "[E2E-NET] Wi-Fi STA resumed after recovery");
    }
}
#endif

static bool rec_http_probe(
    const char *if_name,
    const char *method,
    const char *path,
    const char *host_hdr,
    const char *origin_hdr,
    const char *body,
    const char *expect_status,
    const char *expect_substr,
    char *out_detail,
    size_t out_len)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) {
        snprintf(out_detail, out_len, "sock_err=%d", errno);
        return false;
    }
    struct timeval tv = { .tv_sec = 4, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (if_name != NULL && if_name[0] != '\0') {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, if_name, sizeof(ifr.ifr_name) - 1u);
        (void)setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr));
    }

    struct sockaddr_in dst = {0};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(80);
    inet_pton(AF_INET, "192.168.4.1", &dst.sin_addr);
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        snprintf(out_detail, out_len, "conn_err=%d", errno);
        close(fd);
        return false;
    }

    char req[512];
    const size_t blen = (body != NULL) ? strlen(body) : 0u;
    int rlen = 0;
    if (origin_hdr != NULL) {
        rlen = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\nHost: %s\r\nOrigin: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
            method, path, host_hdr, origin_hdr, (unsigned)blen, body ? body : "");
    } else {
        rlen = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\nHost: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
            method, path, host_hdr, (unsigned)blen, body ? body : "");
    }
    if (send(fd, req, (size_t)rlen, 0) != rlen) {
        snprintf(out_detail, out_len, "send_err=%d", errno);
        close(fd);
        return false;
    }

    char *resp = (char *)calloc(1u, 4096u);
    if (resp == NULL) {
        close(fd);
        snprintf(out_detail, out_len, "oom");
        return false;
    }
    size_t total = 0u;
    while (total < 4095u) {
        const int n = recv(fd, resp + total, 4095u - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }
    close(fd);

    char *eol = strstr(resp, "\r\n");
    const size_t line_len = (eol != NULL) ? (size_t)(eol - resp) : total;
    snprintf(out_detail, out_len, "%.*s", (int)(line_len < out_len - 1u ? line_len : out_len - 1u), resp);
    const bool ok_status = (strstr(out_detail, expect_status) != NULL);
    const bool ok_sub = (expect_substr == NULL || strstr(resp, expect_substr) != NULL);
    free(resp);
    return ok_status && ok_sub;
}

static void run_recovery_probe(void)
{
    esp_netif_t *rec_if = esp_netif_get_handle_from_ifkey(REC_AP_IF_KEY);
    char ifname[16] = {0};
    if (rec_if == NULL || esp_netif_get_netif_impl_name(rec_if, ifname) != ESP_OK) {
        ESP_LOGE(TAG, "[E2E-REC-PROBE] ALL=FAIL reason=no_rec_ap_netif");
        return;
    }
    char d1[96], d2[96], d3[96], d4[96], d5[96], d6[96], d7[96];
    const bool p1 = rec_http_probe(ifname, "GET", "/", "192.168.4.1", NULL, NULL, " 200 ", "Content-Security-Policy:", d1, sizeof(d1));
    const bool p2 = rec_http_probe(ifname, "GET", "/", "evil.example", NULL, NULL, " 403 ", NULL, d2, sizeof(d2));
    const bool p3 = rec_http_probe(ifname, "GET", "/recovery/status", "192.168.4.1", NULL, NULL, " 200 ", NULL, d3, sizeof(d3));
    const bool p4 = rec_http_probe(ifname, "POST", "/rpc", "192.168.4.1", "http://192.168.4.1", "{}", " 404 ", NULL, d4, sizeof(d4));
    const bool p5 = rec_http_probe(ifname, "POST", "/recovery/csr", "192.168.4.1", NULL, "{}", " 403 ", NULL, d5, sizeof(d5));
    const bool p6 = rec_http_probe(ifname, "POST", "/recovery/csr", "192.168.4.1", "http://192.168.4.1", "{}", " 200 ", "BEGIN CERTIFICATE REQUEST", d6, sizeof(d6));
    const bool p7 = rec_http_probe(ifname, "POST", "/recovery/cancel", "192.168.4.1", "http://192.168.4.1", "{}", " 200 ", NULL, d7, sizeof(d7));
    const bool all = p1 && p2 && p3 && p4 && p5 && p6 && p7;
    ESP_LOGI(TAG, "[E2E-REC-PROBE] if=%s root200_csp=%d(%s) badhost403=%d(%s) status200=%d(%s) rpc404=%d(%s) csr_noorig403=%d(%s) csr200=%d(%s) cancel200=%d(%s) ALL=%s",
             ifname,
             p1, d1, p2, d2, p3, d3, p4, d4, p5, d5, p6, d6, p7, d7,
             all ? "PASS" : "FAIL");
}

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
static void fi01_snapshot_race_cb(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    void *ctx,
    void *user_ctx)
{
    (void)hook;
    (void)sub_op;
    (void)ctx;
    (void)user_ctx;
    if (s_cockpit == NULL || s_state.lock == NULL) {
        return;
    }
    int32_t new_val = 0;
    uint32_t new_ver = 0;
    xSemaphoreTake(s_state.lock, portMAX_DELAY);
    s_state.setpoint = (s_state.setpoint + 10) % 101;
    s_state.setpoint_ver++;
    new_val = s_state.setpoint;
    new_ver = s_state.setpoint_ver;
    xSemaphoreGive(s_state.lock);
    const esp_err_t err = esp_cockpit_attribute_changed(
        s_cockpit, "0", 1u, "demo", 4u, "setpoint", sizeof("setpoint") - 1u);
    ESP_LOGI(TAG, "[E2E-FI] FI01_MUTATED setpoint=%" PRId32 " ver=s%" PRIu32 " err=0x%x",
             new_val, new_ver, (unsigned)err);
}

static void fi05_power_loss_reboot_cb(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    void *ctx,
    void *user_ctx)
{
    (void)hook;
    (void)ctx;
    (void)user_ctx;
    ESP_LOGI(TAG, "[E2E-FI] FI05_REBOOT sub_op=%d", sub_op);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}
#endif

static void handle_serial_cmd(const char *cmd)
{
    if (strcmp(cmd, "PING") == 0) {
        esp_cockpit_state_t st = ESP_COCKPIT_STATE_CREATED;
        esp_cockpit_security_status_t sec = {0};
        if (s_cockpit != NULL) {
            (void)esp_cockpit_get_state(s_cockpit, &st);
            (void)esp_cockpit_get_security_status(s_cockpit, &sec);
        }
        ESP_LOGI(TAG, "[E2E-CMD] PONG ip=%s state=%d admin=%d init_win=%d rec_win=%d free_int=%u free_psram=%u min_int=%u min_psram=%u",
                 s_ip_str, (int)st,
                 sec.admin_initialized ? 1 : 0,
                 sec.init_window_open ? 1 : 0,
                 sec.recovery_window_open ? 1 : 0,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    } else if (strncmp(cmd, "PUSH_START", 10) == 0) {
        long ms = 1000;
        if (cmd[10] == ' ' && cmd[11] != '\0') {
            ms = strtol(cmd + 11, NULL, 10);
        }
        if (ms < 50) ms = 50;
        if (ms > 60000) ms = 60000;
        s_push_interval_ms = (uint32_t)ms;
        ESP_LOGI(TAG, "[E2E-CMD] PUSH_START interval_ms=%ld", ms);
    } else if (strcmp(cmd, "PUSH_STOP") == 0) {
        s_push_interval_ms = 0u;
        ESP_LOGI(TAG, "[E2E-CMD] PUSH_STOP");
    } else if (strcmp(cmd, "INIT_OPEN") == 0) {
        const esp_err_t err = esp_cockpit_open_init_window(s_cockpit);
        ESP_LOGI(TAG, "[E2E-CMD] INIT_OPEN err=0x%x", (unsigned)err);
    } else if (strcmp(cmd, "ATTR_BUMP") == 0) {
        int32_t new_val = 0;
        uint32_t new_ver = 0;
        xSemaphoreTake(s_state.lock, portMAX_DELAY);
        s_state.setpoint = (s_state.setpoint + 1) % 101;
        s_state.setpoint_ver++;
        new_val = s_state.setpoint;
        new_ver = s_state.setpoint_ver;
        xSemaphoreGive(s_state.lock);
        const esp_err_t err = esp_cockpit_attribute_changed(
            s_cockpit, "0", 1u, "demo", 4u, "setpoint", sizeof("setpoint") - 1u);
        ESP_LOGI(TAG, "[E2E-CMD] ATTR_BUMP setpoint=%" PRId32 " ver=s%" PRIu32 " err=0x%x",
                 new_val, new_ver, (unsigned)err);
    } else if (strcmp(cmd, "IO_BUMP") == 0) {
        int64_t new_cnt = 0;
        uint64_t new_fault = 0;
        int32_t new_hour = 0;
        int32_t new_lvl0 = 0;
        xSemaphoreTake(s_io_state.lock, portMAX_DELAY);
        s_io_state.counter += 1000LL;
        s_io_state.counter_ver++;
        s_io_state.fault_mask ^= 0x2u;
        s_io_state.fault_ver++;
        s_io_state.calib_blob[0] ^= 0xFFu;
        s_io_state.calib_ver++;
        s_io_state.sched_hour = (s_io_state.sched_hour + 1) % 24;
        s_io_state.sched_ver++;
        if (s_io_state.level_count == 0u) {
            s_io_state.level_count = 1u;
            s_io_state.levels[0] = 0;
        }
        s_io_state.levels[0] = (s_io_state.levels[0] + 5) % 101;
        s_io_state.levels_ver++;
        new_cnt = s_io_state.counter;
        new_fault = s_io_state.fault_mask;
        new_hour = s_io_state.sched_hour;
        new_lvl0 = s_io_state.levels[0];
        xSemaphoreGive(s_io_state.lock);
        const esp_err_t e1 = esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "counter", 7u);
        const esp_err_t e2 = esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "fault_mask", 10u);
        const esp_err_t e3 = esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "calib_blob", 10u);
        const esp_err_t e4 = esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "schedule", 8u);
        const esp_err_t e5 = esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "levels", 6u);
        ESP_LOGI(TAG, "[E2E-CMD] IO_BUMP counter=%" PRId64 " fault=0x%" PRIx64 " hour=%" PRId32 " lvl0=%" PRId32 " errs=%x/%x/%x/%x/%x",
                 new_cnt, new_fault, new_hour, new_lvl0,
                 (unsigned)e1, (unsigned)e2, (unsigned)e3, (unsigned)e4, (unsigned)e5);
    } else if (strcmp(cmd, "FACTORY_RESET") == 0) {
        const esp_err_t err = esp_cockpit_factory_reset(s_cockpit);
        ESP_LOGI(TAG, "[E2E-CMD] FACTORY_RESET err=0x%x", (unsigned)err);
    } else if (strncmp(cmd, "TIME_SET ", 9) == 0) {
        long long utc_sec = 0;
        int trusted = 0;
        if (sscanf(cmd + 9, "%lld %d", &utc_sec, &trusted) == 2) {
            struct timeval tv = { .tv_sec = (time_t)utc_sec, .tv_usec = 0 };
            (void)settimeofday(&tv, NULL);
            (void)esp_cockpit_set_time_trusted(s_cockpit, trusted != 0);
            esp_cockpit_cert_info_t ci = {0};
            esp_cockpit_security_status_t sec = {0};
            (void)esp_cockpit_get_certificate_info(s_cockpit, &ci);
            (void)esp_cockpit_get_security_status(s_cockpit, &sec);
            ESP_LOGI(TAG, "[E2E-CMD] TIME_SET utc=%lld trusted=%d locked=%d expired=%d warning=%d",
                     utc_sec, trusted != 0 ? 1 : 0,
                     sec.https_locked ? 1 : 0,
                     ci.is_expired ? 1 : 0,
                     ci.expiry_warning ? 1 : 0);
        } else {
            ESP_LOGE(TAG, "[E2E-CMD] TIME_SET parse error");
        }
    } else if (strcmp(cmd, "WEBUI_TEST") == 0) {
        const struct {
            const uint8_t *data;
            size_t len;
        } cases[3] = {
            { webui_v2_badsig_gz_start, (size_t)(webui_v2_badsig_gz_end - webui_v2_badsig_gz_start) },
            { webui_v2_valid_gz_start, (size_t)(webui_v2_valid_gz_end - webui_v2_valid_gz_start) },
            { webui_v1_downgrade_gz_start, (size_t)(webui_v1_downgrade_gz_end - webui_v1_downgrade_gz_start) },
        };
        esp_err_t res[3] = { ESP_FAIL, ESP_FAIL, ESP_FAIL };
        for (int i = 0; i < 3; i++) {
            esp_cockpit_frontend_installer_handle_t ih = NULL;
            esp_err_t err = esp_cockpit_frontend_install_begin(s_cockpit, cases[i].len, &ih);
            if (err == ESP_OK) {
                err = esp_cockpit_frontend_install_write(ih, cases[i].data, cases[i].len);
                if (err == ESP_OK) {
                    err = esp_cockpit_frontend_install_commit(ih);
                } else {
                    (void)esp_cockpit_frontend_install_abort(ih);
                }
            }
            res[i] = err;
        }
        ESP_LOGI(TAG, "[E2E-CMD] WEBUI_TEST badsig=0x%x valid=0x%x downgrade=0x%x",
                 (unsigned)res[0], (unsigned)res[1], (unsigned)res[2]);
    } else if (strcmp(cmd, "WEBUI_CORRUPT_FS") == 0) {
        const size_t len = (size_t)(webui_v2_badsig_gz_end - webui_v2_badsig_gz_start);
        FILE *fp = fopen("/spiffs/webui.gz", "wb");
        int ok = 0;
        if (fp != NULL) {
            if (fwrite(webui_v2_badsig_gz_start, 1u, len, fp) == len) {
                ok = 1;
            }
            (void)fflush(fp);
            (void)fclose(fp);
        }
        ESP_LOGI(TAG, "[E2E-CMD] WEBUI_CORRUPT_FS ok=%d", ok);
    } else if (strcmp(cmd, "WEBUI_CLEAR_FS") == 0) {
        (void)unlink("/spiffs/webui.gz");
        ESP_LOGI(TAG, "[E2E-CMD] WEBUI_CLEAR_FS ok=1");
    } else if (strcmp(cmd, "RECOVERY_OPEN") == 0) {
#if !CONFIG_E2E_MODE_CONFIG_B_ETH
        s_wifi_paused_for_recovery = true;
        (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        (void)esp_wifi_disconnect();
        (void)esp_wifi_stop();
        vTaskDelay(pdMS_TO_TICKS(100));
#endif
        const esp_cockpit_recovery_window_config_t rcfg = {
            .recovery_ap_ssid = "ESP-Cockpit-Rec",
            .recovery_ap_password = "RecTestPass123",
            .window_duration_ms = 60000u,
        };
        const esp_err_t err = esp_cockpit_open_identity_recovery_window(s_cockpit, &rcfg);
        ESP_LOGI(TAG, "[E2E-CMD] RECOVERY_OPEN err=0x%x", (unsigned)err);
    } else if (strcmp(cmd, "RECOVERY_PROBE") == 0) {
        run_recovery_probe();
    } else if (strcmp(cmd, "NVS_CLEAN") == 0) {
        ESP_LOGI(TAG, "[E2E-CMD] NVS_CLEAN erasing NVS and restarting");
        (void)nvs_flash_erase();
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    } else if (strcmp(cmd, "STOP_START") == 0) {
        const esp_err_t stop_err = esp_cockpit_stop(s_cockpit);
        const esp_err_t start_err = esp_cockpit_start(s_cockpit);
        const esp_err_t net_err = esp_cockpit_set_external_network_ready(s_cockpit, true);
        ESP_LOGI(TAG, "[E2E-CMD] STOP_START stop=0x%x start=0x%x net=0x%x",
                 (unsigned)stop_err, (unsigned)start_err, (unsigned)net_err);
    } else if (strcmp(cmd, "REBOOT") == 0) {
        ESP_LOGI(TAG, "[E2E-CMD] REBOOT");
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
    } else if (strcmp(cmd, "HEAP_DETAIL") == 0) {
        ESP_LOGI(TAG, "[E2E-CMD] HEAP_DETAIL free_int=%u largest_int=%u min_int=%u free_psram=%u largest_psram=%u min_psram=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
    } else if (strcmp(cmd, "FI_RESET") == 0) {
        esp_cockpit_test_fi_reset();
        ESP_LOGI(TAG, "[E2E-CMD] FI_RESET ok");
    } else if (strncmp(cmd, "FI_ARM ", 7) == 0) {
        int hook = 0, sub_op = 0, one_shot = 1, mode = 0;
        unsigned long skip = 0ul;
        const int n = sscanf(cmd + 7, "%d %d %lu %d %d", &hook, &sub_op, &skip, &one_shot, &mode);
        if (n >= 4 && hook > (int)ESP_COCKPIT_FI_NONE && hook < (int)ESP_COCKPIT_FI_COUNT) {
            esp_cockpit_test_fi_arm_countdown(
                (esp_cockpit_fi_hook_t)hook, sub_op, (uint32_t)skip, one_shot != 0);
            if (hook == (int)ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE && mode == 1) {
                esp_cockpit_test_fi_set_callback(
                    ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, fi01_snapshot_race_cb, NULL);
            } else if (hook == (int)ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS && mode == 1) {
                esp_cockpit_test_fi_set_callback(
                    ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS, fi05_power_loss_reboot_cb, NULL);
            } else {
                esp_cockpit_test_fi_set_callback((esp_cockpit_fi_hook_t)hook, NULL, NULL);
            }
            ESP_LOGI(TAG, "[E2E-CMD] FI_ARM hook=%d sub=%d skip=%lu one_shot=%d mode=%d",
                     hook, sub_op, skip, one_shot != 0 ? 1 : 0, mode);
        } else {
            ESP_LOGE(TAG, "[E2E-CMD] FI_ARM parse error");
        }
    } else if (strcmp(cmd, "FI_STATUS") == 0) {
        esp_cockpit_refresh_fault_info_t rf = {0};
        if (s_cockpit != NULL) {
            (void)esp_cockpit_get_refresh_fault(s_cockpit, &rf);
        }
        ESP_LOGI(TAG, "[E2E-CMD] FI_STATUS h1=%" PRIu32 " h2=%" PRIu32 " h3=%" PRIu32
                      " h4=%" PRIu32 " h5=%" PRIu32 " refresh_fault=%d refresh_reason=%d refresh_err=0x%x",
                 esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE),
                 esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED),
                 esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_REFRESH_SIGNAL_FAILED),
                 esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK),
                 esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS),
                 rf.faulted ? 1 : 0,
                 (int)rf.reason,
                 (unsigned)rf.internal_code);
#endif
    } else if (cmd[0] != '\0') {
        ESP_LOGW(TAG, "[E2E-CMD] UNKNOWN=%s", cmd);
    }
}

static void e2e_cmd_task(void *arg)
{
    (void)arg;
    setvbuf(stdin, NULL, _IONBF, 0);
    char line[128];
    size_t pos = 0u;
    for (;;) {
        const int ch = fgetc(stdin);
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            line[pos] = '\0';
            handle_serial_cmd(line);
            pos = 0u;
        } else if (pos < sizeof(line) - 1u) {
            line[pos++] = (char)ch;
        }
    }
}

void app_main(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing legacy/unencrypted NVS partition and re-initializing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    const esp_vfs_spiffs_conf_t spiffs_cfg = {
        .base_path = "/spiffs",
        .partition_label = "spiffs",
        .max_files = 4,
        .format_if_mount_failed = true,
    };
    ESP_ERROR_CHECK(esp_vfs_spiffs_register(&spiffs_cfg));

    s_state.lock = xSemaphoreCreateMutex();
    s_io_state.lock = xSemaphoreCreateMutex();
    s_net_events = xEventGroupCreate();
    ESP_ERROR_CHECK((s_state.lock != NULL && s_io_state.lock != NULL && s_net_events != NULL) ? ESP_OK : ESP_ERR_NO_MEM);

    const bool net_ok = init_primary_network();
    ESP_LOGI(TAG, "[E2E-NET] primary_net_ok=%d ip=%s", net_ok ? 1 : 0, s_ip_str);

    if (mdns_init() == ESP_OK) {
        ESP_ERROR_CHECK(mdns_hostname_set("esp-cockpit-e2e"));
        ESP_ERROR_CHECK(mdns_instance_name_set("ESP-Cockpit E2E"));
        ESP_ERROR_CHECK(mdns_service_add(NULL, "_https", "_tcp", 443, NULL, 0));
        ESP_LOGI(TAG, "[E2E-MDNS] advertised esp-cockpit-e2e.local (_https._tcp:443)");
    }

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-cockpit-e2e.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = ca_cert_pem_start;
    cfg.tls.ca_bundle_pem_len = (size_t)(ca_cert_pem_end - ca_cert_pem_start);
    cfg.tls.initial_cert_pem = device_cert_pem_start;
    cfg.tls.initial_cert_pem_len = (size_t)(device_cert_pem_end - device_cert_pem_start);
    cfg.tls.initial_key_pem = device_key_pem_start;
    cfg.tls.initial_key_pem_len = (size_t)(device_key_pem_end - device_key_pem_start);
    cfg.frontend.fs_bundle_path = "/spiffs/webui.gz";
    cfg.frontend.bundle_pubkey_pem = bundle_pub_pem_start;
    cfg.frontend.bundle_pubkey_pem_len = (size_t)(bundle_pub_pem_end - bundle_pub_pem_start);

    ESP_ERROR_CHECK(esp_cockpit_new(&cfg, &k_demo_app, &s_cockpit));
    ESP_ERROR_CHECK(esp_cockpit_register_event_handler(s_cockpit, on_cockpit_event, NULL));
    ESP_ERROR_CHECK(esp_cockpit_start(s_cockpit));
    if (net_ok) {
        ESP_ERROR_CHECK(esp_cockpit_set_external_network_ready(s_cockpit, true));
    }

#if !CONFIG_E2E_MODE_CONFIG_B_ETH
    xTaskCreate(wifi_resume_task_fn, "wifi_resume", 4096u, NULL, 3, &s_wifi_resume_task);
#endif
    xTaskCreate(push_task_fn, "e2e_push", 3072u, NULL, 2, NULL);
    xTaskCreate(e2e_cmd_task, "e2e_cmd", 6144u, NULL, 3, NULL);
    ESP_LOGI(TAG, "[E2E-BOOT] READY ip=%s free_int=%u free_psram=%u",
             s_ip_str,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}
