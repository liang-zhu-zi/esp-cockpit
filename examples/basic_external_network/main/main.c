#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_cockpit.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

/* Development-only self-signed CA and leaf identity for esp-demo.local.
 * Production firmware MUST provision unique per-device identities and vendor CA roots. */
extern const uint8_t demo_ca_pem_start[] asm("_binary_demo_ca_pem_start");
extern const uint8_t demo_ca_pem_end[] asm("_binary_demo_ca_pem_end");
extern const uint8_t demo_device_cert_pem_start[] asm("_binary_demo_device_cert_pem_start");
extern const uint8_t demo_device_cert_pem_end[] asm("_binary_demo_device_cert_pem_end");
extern const uint8_t demo_device_key_pem_start[] asm("_binary_demo_device_key_pem_start");
extern const uint8_t demo_device_key_pem_end[] asm("_binary_demo_device_key_pem_end");

static const char *TAG = "example";
#define APP_NVS_NS      "demo_app"
#define NET_GOT_IP_BIT  BIT0
#define APP_ERR_DEMO_SIMULATED 1001

static const char *const k_mode_vals[] = { "auto", "manual", "eco" };
static const char *const k_mode_lbls[] = { "Auto", "Manual", "Eco" };

typedef struct {
    SemaphoreHandle_t lock;
    bool enabled;
    int32_t setpoint;
    double temperature;
    char mode[16];
    char device_name[65];
    char api_token[65];
    uint64_t uptime_sec;
    uint32_t enabled_ver;
    uint32_t setpoint_ver;
    uint32_t temp_ver;
    uint32_t mode_ver;
    uint32_t name_ver;
    uint32_t token_ver;
    uint32_t uptime_ver;
} demo_state_t;

typedef struct {
    SemaphoreHandle_t lock;
    int64_t pulse_counter;
    uint64_t energy_wh;
    uint64_t alarm_mask;
    uint8_t calib_blob[64];
    size_t calib_len;
    int32_t sched_hour;
    int32_t sched_minute;
    bool sched_enabled;
    bool sched_has_note;
    char sched_note[33];
    int32_t pwm_curve[6];
    size_t pwm_count;
    uint32_t pulse_ver;
    uint32_t energy_ver;
    uint32_t alarm_ver;
    uint32_t calib_ver;
    uint32_t sched_ver;
    uint32_t pwm_ver;
    uint32_t presets_ver;
} io_state_t;

static demo_state_t s_state = {
    .lock = NULL,
    .enabled = false,
    .setpoint = 50,
    .temperature = 24.5,
    .mode = "auto",
    .device_name = "esp-demo",
    .api_token = "",
    .uptime_sec = 0ULL,
    .enabled_ver = 1u,
    .setpoint_ver = 1u,
    .temp_ver = 1u,
    .mode_ver = 1u,
    .name_ver = 1u,
    .token_ver = 1u,
    .uptime_ver = 1u,
};

static io_state_t s_io = {
    .lock = NULL,
    .pulse_counter = -5000LL,
    .energy_wh = 1250ULL,
    .alarm_mask = 0x3u,
    .calib_blob = { 0xDE, 0xAD, 0xBE, 0xEF },
    .calib_len = 4u,
    .sched_hour = 8,
    .sched_minute = 30,
    .sched_enabled = true,
    .sched_has_note = true,
    .sched_note = "Morning",
    .pwm_curve = { 10, 35, 70, 100, 0, 0 },
    .pwm_count = 4u,
    .pulse_ver = 1u,
    .energy_ver = 1u,
    .alarm_ver = 1u,
    .calib_ver = 1u,
    .sched_ver = 1u,
    .pwm_ver = 1u,
    .presets_ver = 1u,
};

static EventGroupHandle_t s_net_events = NULL;
static char s_ip_str[32] = "0.0.0.0";
static esp_cockpit_handle_t s_cockpit = NULL;
static TaskHandle_t s_uptime_task = NULL;
static volatile bool s_factory_reset_pending = false;

static bool write_ver(esp_cockpit_text_t *out, char *buf, size_t cap, char prefix, uint32_t ver)
{
    const int n = snprintf(buf, cap, "%c%" PRIu32, prefix, ver);
    if (n <= 0 || (size_t)n >= cap) {
        return false;
    }
    out->data = buf;
    out->length = (size_t)n;
    return true;
}

static bool match_ver(esp_cockpit_text_t expected, char prefix, uint32_t ver)
{
    char cur[24];
    const int n = snprintf(cur, sizeof(cur), "%c%" PRIu32, prefix, ver);
    return (n > 0 && expected.data != NULL && expected.length == (size_t)n &&
            memcmp(expected.data, cur, (size_t)n) == 0);
}

static void copy_string_bounded(char *dst, size_t dst_cap, esp_cockpit_text_t src)
{
    const size_t n = (src.length < dst_cap - 1u) ? src.length : (dst_cap - 1u);
    if (src.data != NULL && n > 0u) {
        memcpy(dst, src.data, n);
    }
    dst[n] = '\0';
}

static void app_state_load(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(APP_NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    uint8_t en = 0u;
    int32_t sp = 50;
    if (nvs_get_u8(nvs, "enabled", &en) == ESP_OK) {
        s_state.enabled = (en != 0u);
    }
    if (nvs_get_i32(nvs, "setpoint", &sp) == ESP_OK && sp >= 0 && sp <= 100) {
        s_state.setpoint = sp;
    }
    nvs_close(nvs);
}

static void app_state_save_locked(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(APP_NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_u8(nvs, "enabled", s_state.enabled ? 1u : 0u);
    (void)nvs_set_i32(nvs, "setpoint", s_state.setpoint);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static void reset_demo_state(bool include_channel)
{
    xSemaphoreTake(s_state.lock, portMAX_DELAY);
    s_state.enabled = false;
    s_state.setpoint = 50;
    s_state.temperature = 24.5;
    strcpy(s_state.mode, "auto");
    strcpy(s_state.device_name, "esp-demo");
    s_state.enabled_ver++;
    s_state.setpoint_ver++;
    s_state.temp_ver++;
    s_state.mode_ver++;
    s_state.name_ver++;
    app_state_save_locked();
    xSemaphoreGive(s_state.lock);

    if (include_channel && s_io.lock != NULL) {
        xSemaphoreTake(s_io.lock, portMAX_DELAY);
        s_io.pulse_counter = -5000LL;
        s_io.energy_wh = 1250ULL;
        s_io.alarm_mask = 0x3u;
        s_io.calib_blob[0] = 0xDE;
        s_io.calib_blob[1] = 0xAD;
        s_io.calib_blob[2] = 0xBE;
        s_io.calib_blob[3] = 0xEF;
        s_io.calib_len = 4u;
        s_io.sched_hour = 8;
        s_io.sched_minute = 30;
        s_io.sched_enabled = true;
        s_io.sched_has_note = true;
        strcpy(s_io.sched_note, "Morning");
        s_io.pwm_curve[0] = 10;
        s_io.pwm_curve[1] = 35;
        s_io.pwm_curve[2] = 70;
        s_io.pwm_curve[3] = 100;
        s_io.pwm_count = 4u;
        s_io.pulse_ver++;
        s_io.energy_ver++;
        s_io.alarm_ver++;
        s_io.calib_ver++;
        s_io.sched_ver++;
        s_io.pwm_ver++;
        xSemaphoreGive(s_io.lock);
    }

    if (s_cockpit != NULL) {
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "enabled", 7u);
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "setpoint", 8u);
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "temperature", 11u);
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "mode", 4u);
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "device_name", 11u);
        if (include_channel) {
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "pulse_counter", 13u);
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "energy_wh", 9u);
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "alarm_mask", 10u);
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "calib_blob", 10u);
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "schedule", 8u);
            (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "pwm_curve", 9u);
        }
    }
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
    if (st == NULL || attribute_id == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'e', st->enabled_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_BOOL;
            out->value.as.boolean = st->enabled;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 's', st->setpoint_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT32;
            out->value.as.int32 = st->setpoint;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "temperature") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 't', st->temp_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_DOUBLE;
            out->value.as.number = st->temperature;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "mode") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'm', st->mode_ver);
        if (!version_only) {
            const size_t len = strlen(st->mode);
            if (out->string_buffer == NULL || len + 1u > out->string_capacity) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            memcpy(out->string_buffer, st->mode, len + 1u);
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_STRING;
            out->value.as.string.data = out->string_buffer;
            out->value.as.string.length = len;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "device_name") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'n', st->name_ver);
        if (!version_only) {
            const size_t len = strlen(st->device_name);
            if (out->string_buffer == NULL || len + 1u > out->string_capacity) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            memcpy(out->string_buffer, st->device_name, len + 1u);
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_STRING;
            out->value.as.string.data = out->string_buffer;
            out->value.as.string.length = len;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "api_token") == 0) {
        /* Write-only attribute: return version token only and never expose stored value. */
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'k', st->token_ver);
        out->has_value = false;
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "uptime_sec") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'u', st->uptime_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_UINT64;
            out->value.as.uint64 = st->uptime_sec;
        }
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
    if (st == NULL || attribute_id == NULL || value == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0 && value->type == ESP_COCKPIT_VALUE_BOOL) {
        if (!match_ver(expected_version, 'e', st->enabled_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->enabled = value->as.boolean;
        st->enabled_ver++;
        app_state_save_locked();
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'e', st->enabled_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0 && value->type == ESP_COCKPIT_VALUE_INT32) {
        if (!match_ver(expected_version, 's', st->setpoint_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->setpoint = value->as.int32;
        st->setpoint_ver++;
        app_state_save_locked();
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 's', st->setpoint_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "temperature") == 0 && value->type == ESP_COCKPIT_VALUE_DOUBLE) {
        if (!match_ver(expected_version, 't', st->temp_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->temperature = value->as.number;
        st->temp_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 't', st->temp_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "mode") == 0 && value->type == ESP_COCKPIT_VALUE_STRING) {
        if (!match_ver(expected_version, 'm', st->mode_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        esp_cockpit_text_t txt = { value->as.string.data, value->as.string.length };
        copy_string_bounded(st->mode, sizeof(st->mode), txt);
        st->mode_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'm', st->mode_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "device_name") == 0 && value->type == ESP_COCKPIT_VALUE_STRING) {
        if (!match_ver(expected_version, 'n', st->name_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        esp_cockpit_text_t txt = { value->as.string.data, value->as.string.length };
        copy_string_bounded(st->device_name, sizeof(st->device_name), txt);
        st->name_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'n', st->name_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "api_token") == 0 && value->type == ESP_COCKPIT_VALUE_STRING) {
        if (!match_ver(expected_version, 'k', st->token_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        esp_cockpit_text_t txt = { value->as.string.data, value->as.string.length };
        copy_string_bounded(st->api_token, sizeof(st->api_token), txt);
        st->token_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'k', st->token_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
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
    if (strcmp(attribute_id, "pulse_counter") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'p', st->pulse_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT64;
            out->value.as.int64 = st->pulse_counter;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "energy_wh") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'w', st->energy_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_UINT64;
            out->value.as.uint64 = st->energy_wh;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "alarm_mask") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'a', st->alarm_ver);
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_BITMAP;
            out->value.as.bitmap = st->alarm_mask;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "calib_blob") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'b', st->calib_ver);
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
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'h', st->sched_ver);
        if (!version_only) {
            const size_t nfields = st->sched_has_note ? 4u : 3u;
            esp_cockpit_struct_field_value_t *fields = esp_cockpit_arena_alloc_fields(out->arena, nfields);
            if (fields == NULL) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            fields[0].id = "hour";
            fields[0].present = true;
            fields[0].value.type = ESP_COCKPIT_VALUE_INT32;
            fields[0].value.as.int32 = st->sched_hour;
            fields[1].id = "minute";
            fields[1].present = true;
            fields[1].value.type = ESP_COCKPIT_VALUE_INT32;
            fields[1].value.as.int32 = st->sched_minute;
            fields[2].id = "enabled";
            fields[2].present = true;
            fields[2].value.type = ESP_COCKPIT_VALUE_BOOL;
            fields[2].value.as.boolean = st->sched_enabled;
            if (st->sched_has_note) {
                const size_t nlen = strlen(st->sched_note);
                char *nbuf = esp_cockpit_arena_alloc_string(out->arena, nlen);
                if (nbuf == NULL) {
                    xSemaphoreGive(st->lock);
                    return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
                }
                memcpy(nbuf, st->sched_note, nlen + 1u);
                fields[3].id = "note";
                fields[3].present = true;
                fields[3].value.type = ESP_COCKPIT_VALUE_STRING;
                fields[3].value.as.string.data = nbuf;
                fields[3].value.as.string.length = nlen;
            }
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_STRUCT;
            out->value.as.object.fields = fields;
            out->value.as.object.field_count = nfields;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "pwm_curve") == 0) {
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'c', st->pwm_ver);
        if (!version_only) {
            esp_cockpit_value_t *items = (st->pwm_count > 0u)
                ? esp_cockpit_arena_alloc_items(out->arena, st->pwm_count)
                : NULL;
            if (st->pwm_count > 0u && items == NULL) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            for (size_t i = 0u; i < st->pwm_count; ++i) {
                items[i].type = ESP_COCKPIT_VALUE_INT32;
                items[i].as.int32 = st->pwm_curve[i];
            }
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_ARRAY;
            out->value.as.array.items = items;
            out->value.as.array.item_count = st->pwm_count;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "presets") == 0) {
        /* Read-only depth-2 array<struct> rendered as a table in the WebUI. */
        static const struct {
            const char *name;
            int32_t target;
            bool active;
        } k_rows[3] = {
            { "Eco", 35, false },
            { "Comfort", 65, true },
            { "Boost", 95, false },
        };
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'r', st->presets_ver);
        if (!version_only) {
            esp_cockpit_value_t *rows = esp_cockpit_arena_alloc_items(out->arena, 3u);
            if (rows == NULL) {
                xSemaphoreGive(st->lock);
                return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
            }
            for (size_t i = 0u; i < 3u; ++i) {
                esp_cockpit_struct_field_value_t *f = esp_cockpit_arena_alloc_fields(out->arena, 3u);
                if (f == NULL) {
                    xSemaphoreGive(st->lock);
                    return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
                }
                const size_t nlen = strlen(k_rows[i].name);
                f[0].id = "name";
                f[0].present = true;
                f[0].value.type = ESP_COCKPIT_VALUE_STRING;
                f[0].value.as.string.data = k_rows[i].name;
                f[0].value.as.string.length = nlen;
                f[1].id = "target";
                f[1].present = true;
                f[1].value.type = ESP_COCKPIT_VALUE_INT32;
                f[1].value.as.int32 = k_rows[i].target;
                f[2].id = "active";
                f[2].present = true;
                f[2].value.type = ESP_COCKPIT_VALUE_BOOL;
                f[2].value.as.boolean = k_rows[i].active;
                rows[i].type = ESP_COCKPIT_VALUE_STRUCT;
                rows[i].as.object.fields = f;
                rows[i].as.object.field_count = 3u;
            }
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_ARRAY;
            out->value.as.array.items = rows;
            out->value.as.array.item_count = 3u;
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
    if (strcmp(attribute_id, "pulse_counter") == 0 && value->type == ESP_COCKPIT_VALUE_INT64) {
        if (!match_ver(expected_version, 'p', st->pulse_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->pulse_counter = value->as.int64;
        st->pulse_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'p', st->pulse_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "energy_wh") == 0 && value->type == ESP_COCKPIT_VALUE_UINT64) {
        if (!match_ver(expected_version, 'w', st->energy_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->energy_wh = value->as.uint64;
        st->energy_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'w', st->energy_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "alarm_mask") == 0 && value->type == ESP_COCKPIT_VALUE_BITMAP) {
        if (!match_ver(expected_version, 'a', st->alarm_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->alarm_mask = value->as.bitmap;
        st->alarm_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'a', st->alarm_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "calib_blob") == 0 && value->type == ESP_COCKPIT_VALUE_RAW) {
        if (!match_ver(expected_version, 'b', st->calib_ver)) {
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
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'b', st->calib_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "schedule") == 0 && value->type == ESP_COCKPIT_VALUE_STRUCT) {
        if (!match_ver(expected_version, 'h', st->sched_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        bool saw_note = false;
        for (size_t i = 0u; i < value->as.object.field_count; ++i) {
            const esp_cockpit_struct_field_value_t *f = &value->as.object.fields[i];
            if (!f->present || f->id == NULL) {
                continue;
            }
            if (strcmp(f->id, "hour") == 0 && f->value.type == ESP_COCKPIT_VALUE_INT32) {
                st->sched_hour = f->value.as.int32;
            } else if (strcmp(f->id, "minute") == 0 && f->value.type == ESP_COCKPIT_VALUE_INT32) {
                st->sched_minute = f->value.as.int32;
            } else if (strcmp(f->id, "enabled") == 0 && f->value.type == ESP_COCKPIT_VALUE_BOOL) {
                st->sched_enabled = f->value.as.boolean;
            } else if (strcmp(f->id, "note") == 0 && f->value.type == ESP_COCKPIT_VALUE_STRING) {
                esp_cockpit_text_t txt = { f->value.as.string.data, f->value.as.string.length };
                copy_string_bounded(st->sched_note, sizeof(st->sched_note), txt);
                saw_note = true;
            }
        }
        st->sched_has_note = saw_note;
        if (!saw_note) {
            st->sched_note[0] = '\0';
        }
        st->sched_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'h', st->sched_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "pwm_curve") == 0 && value->type == ESP_COCKPIT_VALUE_ARRAY) {
        if (!match_ver(expected_version, 'c', st->pwm_ver)) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        if (value->as.array.item_count > 6u) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_ERROR;
        }
        for (size_t i = 0u; i < value->as.array.item_count; ++i) {
            if (value->as.array.items[i].type == ESP_COCKPIT_VALUE_INT32) {
                st->pwm_curve[i] = value->as.array.items[i].as.int32;
            }
        }
        st->pwm_count = value->as.array.item_count;
        st->pwm_ver++;
        (void)write_ver(&out->version, out->version_buffer, out->version_capacity, 'c', st->pwm_ver);
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t cmd_reset_defaults(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)out_operation;
    (void)error;
    (void)user_ctx;
    bool include_ch = false;
    if (arguments != NULL && argument_count >= 1u && arguments[0].present &&
        arguments[0].value.type == ESP_COCKPIT_VALUE_BOOL) {
        include_ch = arguments[0].value.as.boolean;
    }
    reset_demo_state(include_ch);

    const char *msg = include_ch ? "Defaults restored (all endpoints)" : "Defaults restored";
    const size_t len = strlen(msg);
    if (out_result->string_buffer == NULL || len + 1u > out_result->string_capacity) {
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    memcpy(out_result->string_buffer, msg, len + 1u);
    out_result->value.type = ESP_COCKPIT_VALUE_STRING;
    out_result->value.as.string.data = out_result->string_buffer;
    out_result->value.as.string.length = len;
    return ESP_COCKPIT_CALLBACK_OK;
}

typedef struct {
    esp_cockpit_operation_handle_t op;
    uint32_t steps;
} self_test_ctx_t;

static void self_test_task(void *arg)
{
    self_test_ctx_t *ctx = (self_test_ctx_t *)arg;
    for (uint32_t i = 1u; i <= ctx->steps; ++i) {
        vTaskDelay(pdMS_TO_TICKS(250));
        (void)esp_cockpit_operation_set_progress(ctx->op, i, ctx->steps);
    }
    char msg[64];
    const int n = snprintf(msg, sizeof(msg), "Self-test passed (%" PRIu32 "/%" PRIu32 ")",
                           ctx->steps, ctx->steps);
    esp_cockpit_value_t res = {0};
    res.type = ESP_COCKPIT_VALUE_STRING;
    res.as.string.data = msg;
    res.as.string.length = (n > 0) ? (size_t)n : 0u;
    (void)esp_cockpit_operation_complete(ctx->op, &res);
    free(ctx);
    vTaskDelete(NULL);
}

static esp_cockpit_callback_status_t cmd_self_test(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)out_result;
    (void)error;
    (void)user_ctx;
    if (arguments == NULL || argument_count != 1u || !arguments[0].present ||
        arguments[0].value.type != ESP_COCKPIT_VALUE_INT32) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    const int32_t steps = arguments[0].value.as.int32;
    self_test_ctx_t *ctx = (self_test_ctx_t *)calloc(1u, sizeof(*ctx));
    if (ctx == NULL) {
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    if (esp_cockpit_operation_begin(s_cockpit, &ctx->op) != ESP_OK) {
        free(ctx);
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    ctx->steps = (uint32_t)steps;
    if (xTaskCreate(self_test_task, "ex_selftest", 4096u, ctx, 3, NULL) != pdPASS) {
        (void)esp_cockpit_operation_abort(ctx->op);
        free(ctx);
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    *out_operation = ctx->op;
    return ESP_COCKPIT_CALLBACK_ACCEPTED;
}

static esp_cockpit_callback_status_t cmd_apply_calib(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)out_operation;
    (void)error;
    io_state_t *st = (io_state_t *)user_ctx;
    if (st == NULL || arguments == NULL || argument_count != 1u || !arguments[0].present ||
        arguments[0].value.type != ESP_COCKPIT_VALUE_RAW) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    const size_t len = arguments[0].value.as.raw.length;
    if (len > sizeof(st->calib_blob)) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (len > 0u && arguments[0].value.as.raw.data != NULL) {
        memcpy(st->calib_blob, arguments[0].value.as.raw.data, len);
    }
    st->calib_len = len;
    st->calib_ver++;
    xSemaphoreGive(st->lock);

    if (s_cockpit != NULL) {
        (void)esp_cockpit_attribute_changed(s_cockpit, "ch1", 3u, "io", 2u, "calib_blob", 10u);
    }
    out_result->value.type = ESP_COCKPIT_VALUE_INT32;
    out_result->value.as.int32 = (int32_t)len;
    return ESP_COCKPIT_CALLBACK_OK;
}

static esp_cockpit_callback_status_t method_ping(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)out_operation;
    (void)error;
    (void)user_ctx;
    if (out_result->string_buffer == NULL || out_result->string_capacity < 8u) {
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    int n = 0;
    if (arguments != NULL && argument_count >= 1u && arguments[0].present &&
        arguments[0].value.type == ESP_COCKPIT_VALUE_STRING &&
        arguments[0].value.as.string.length > 0u) {
        n = snprintf(out_result->string_buffer, out_result->string_capacity, "pong: %.*s",
                     (int)arguments[0].value.as.string.length,
                     arguments[0].value.as.string.data);
    } else {
        n = snprintf(out_result->string_buffer, out_result->string_capacity, "pong");
    }
    if (n < 0 || (size_t)n >= out_result->string_capacity) {
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    out_result->value.type = ESP_COCKPIT_VALUE_STRING;
    out_result->value.as.string.data = out_result->string_buffer;
    out_result->value.as.string.length = (size_t)n;
    return ESP_COCKPIT_CALLBACK_OK;
}

static esp_cockpit_callback_status_t method_get_summary(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)out_operation;
    demo_state_t *st = (demo_state_t *)user_ctx;
    if (st == NULL || out_result == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    if (arguments != NULL && argument_count >= 1u && arguments[0].present &&
        arguments[0].value.type == ESP_COCKPIT_VALUE_BOOL &&
        arguments[0].value.as.boolean) {
        static const char k_err_msg[] = "Simulated demo application error";
        error->code = APP_ERR_DEMO_SIMULATED;
        if (error->message_buffer != NULL && error->message_capacity >= sizeof(k_err_msg)) {
            memcpy(error->message_buffer, k_err_msg, sizeof(k_err_msg));
            error->message.data = error->message_buffer;
            error->message.length = sizeof(k_err_msg) - 1u;
        }
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    esp_cockpit_struct_field_value_t *fields = esp_cockpit_arena_alloc_fields(out_result->arena, 4u);
    if (fields == NULL) {
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    xSemaphoreTake(st->lock, portMAX_DELAY);
    const size_t nlen = strlen(st->device_name);
    char *nbuf = esp_cockpit_arena_alloc_string(out_result->arena, nlen);
    if (nbuf == NULL) {
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
    }
    memcpy(nbuf, st->device_name, nlen + 1u);
    fields[0].id = "device_name";
    fields[0].present = true;
    fields[0].value.type = ESP_COCKPIT_VALUE_STRING;
    fields[0].value.as.string.data = nbuf;
    fields[0].value.as.string.length = nlen;
    fields[1].id = "enabled";
    fields[1].present = true;
    fields[1].value.type = ESP_COCKPIT_VALUE_BOOL;
    fields[1].value.as.boolean = st->enabled;
    fields[2].id = "setpoint";
    fields[2].present = true;
    fields[2].value.type = ESP_COCKPIT_VALUE_INT32;
    fields[2].value.as.int32 = st->setpoint;
    fields[3].id = "uptime_sec";
    fields[3].present = true;
    fields[3].value.type = ESP_COCKPIT_VALUE_UINT64;
    fields[3].value.as.uint64 = st->uptime_sec;
    xSemaphoreGive(st->lock);

    out_result->value.type = ESP_COCKPIT_VALUE_STRUCT;
    out_result->value.as.object.fields = fields;
    out_result->value.as.object.field_count = 4u;
    return ESP_COCKPIT_CALLBACK_OK;
}

static void uptime_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
        if (s_factory_reset_pending) {
            s_factory_reset_pending = false;
            reset_demo_state(true);
            ESP_LOGI(TAG, "factory reset completed; demo app state reset asynchronously");
        }
        if (s_cockpit == NULL || s_state.lock == NULL) {
            continue;
        }
        xSemaphoreTake(s_state.lock, portMAX_DELAY);
        s_state.uptime_sec += 2ULL;
        s_state.uptime_ver++;
        xSemaphoreGive(s_state.lock);
        (void)esp_cockpit_attribute_changed(s_cockpit, "0", 1u, "demo", 4u, "uptime_sec", 10u);
    }
}

static void on_cockpit_event(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *event,
    void *user_ctx)
{
    (void)handle;
    (void)user_ctx;
    if (event->event_id == ESP_COCKPIT_EVENT_STATE_CHANGED) {
        ESP_LOGI(TAG, "state %d -> %d (last_error=0x%x)",
                 (int)event->data.state_changed.old_state,
                 (int)event->data.state_changed.new_state,
                 (unsigned)event->data.state_changed.last_error);
    } else if (event->event_id == ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED) {
        /* Never block on mutexes or write NVS inside an esp_cockpit event callback. */
        s_factory_reset_pending = true;
        if (s_uptime_task != NULL) {
            xTaskNotifyGive(s_uptime_task);
        }
    } else {
        ESP_LOGI(TAG, "event_id=%d", (int)event->event_id);
    }
}

static const esp_cockpit_attribute_descriptor_t k_demo_attrs[] = {
    ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled"),
    ESP_COCKPIT_ATTR_INT32_STEP("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, 1, "%", "Setpoint"),
    ESP_COCKPIT_ATTR_DOUBLE_EX("temperature", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -40.0, 125.0, 0.5, true, 1, "C", "Temperature"),
    ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_mode_vals, k_mode_lbls, 3u, "Mode"),
    ESP_COCKPIT_ATTR_STRING("device_name", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64u, "Device Name"),
    ESP_COCKPIT_ATTR_STRING("api_token", ESP_COCKPIT_ACCESS_WRITE, 64u, "API Token"),
    ESP_COCKPIT_ATTR_UINT64("uptime_sec", ESP_COCKPIT_ACCESS_READ, 0ULL, 1000000000ULL, "s", "Uptime"),
};

static const esp_cockpit_parameter_descriptor_t k_reset_args[] = {
    ESP_COCKPIT_ARG_BOOL("include_channel", false, "Also reset Channel 1"),
};

static const esp_cockpit_parameter_descriptor_t k_selftest_args[] = {
    ESP_COCKPIT_ARG_INT32_STEP("steps", true, 1, 5, 1, NULL, "Test Steps"),
};

static const esp_cockpit_command_descriptor_t k_demo_cmds[] = {
    {
        .id = "reset_defaults",
        .arguments = k_reset_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_STRING(NULL, true, 128u, NULL),
        .retry_safe = true,
        .invoke = cmd_reset_defaults,
        .user_ctx = NULL,
    },
    {
        .id = "self_test",
        .arguments = k_selftest_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_STRING(NULL, true, 128u, NULL),
        .retry_safe = true,
        .invoke = cmd_self_test,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_bitmap_bit_descriptor_t k_alarm_bits[] = {
    { 0u, "over_temp", "Over Temp" },
    { 1u, "over_volt", "Over Volt" },
    { 2u, "over_curr", "Over Current" },
    { 3u, "sensor_err", "Sensor Error" },
};

static const esp_cockpit_parameter_descriptor_t k_schedule_fields[] = {
    ESP_COCKPIT_FIELD_INT32("hour", true, 0, 23, "h", "Hour"),
    ESP_COCKPIT_FIELD_INT32("minute", true, 0, 59, "m", "Minute"),
    ESP_COCKPIT_FIELD_BOOL("enabled", true, "Enabled"),
    ESP_COCKPIT_FIELD_STRING("note", false, 32u, "Note"),
};

static const esp_cockpit_parameter_descriptor_t k_pwm_elem =
    ESP_COCKPIT_FIELD_INT32(NULL, true, 0, 100, "%", "Duty");

static const esp_cockpit_parameter_descriptor_t k_preset_fields[] = {
    ESP_COCKPIT_FIELD_STRING("name", true, 16u, "Name"),
    ESP_COCKPIT_FIELD_INT32("target", true, 0, 100, "%", "Target"),
    ESP_COCKPIT_FIELD_BOOL("active", true, "Active"),
};

static const esp_cockpit_parameter_descriptor_t k_preset_elem =
    ESP_COCKPIT_FIELD_STRUCT(NULL, true, k_preset_fields, 3u, "Preset");

static const esp_cockpit_attribute_descriptor_t k_io_attrs[] = {
    ESP_COCKPIT_ATTR_INT64_STEP("pulse_counter", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -1000000000000LL, 1000000000000LL, 1000LL, "ticks", "Pulse Counter"),
    ESP_COCKPIT_ATTR_UINT64_STEP("energy_wh", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0ULL, 10000000000000ULL, 10ULL, "Wh", "Energy"),
    ESP_COCKPIT_ATTR_BITMAP("alarm_mask", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 4u, 0xFu, k_alarm_bits, 4u, "Alarm Mask"),
    ESP_COCKPIT_ATTR_RAW("calib_blob", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64u, "Calibration Blob"),
    ESP_COCKPIT_ATTR_STRUCT("schedule", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_schedule_fields, 4u, "Schedule"),
    ESP_COCKPIT_ATTR_ARRAY("pwm_curve", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, &k_pwm_elem, 0u, 6u, "PWM Curve"),
    ESP_COCKPIT_ATTR_ARRAY("presets", ESP_COCKPIT_ACCESS_READ, &k_preset_elem, 1u, 4u, "Factory Presets"),
};

static const esp_cockpit_parameter_descriptor_t k_calib_args[] = {
    ESP_COCKPIT_ARG_RAW("payload", true, 64u, "Calibration Payload"),
};

static const esp_cockpit_command_descriptor_t k_io_cmds[] = {
    {
        .id = "apply_calib",
        .arguments = k_calib_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_INT32(NULL, true, 0, 64, "B", NULL),
        .retry_safe = true,
        .invoke = cmd_apply_calib,
        .user_ctx = &s_io,
    },
};

static const esp_cockpit_cluster_descriptor_t k_demo_clusters[] = {
    {
        .endpoint_id = "0",
        .cluster_id = "demo",
        .endpoint_label = "Device",
        .cluster_label = "Demo Control",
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
        .cluster_label = "Extended Data Types",
        .schema_version = 1u,
        .attributes = k_io_attrs,
        .attribute_count = sizeof(k_io_attrs) / sizeof(k_io_attrs[0]),
        .commands = k_io_cmds,
        .command_count = sizeof(k_io_cmds) / sizeof(k_io_cmds[0]),
        .read = io_read,
        .write = io_write,
        .user_ctx = &s_io,
    },
};

static const esp_cockpit_parameter_descriptor_t k_ping_args[] = {
    ESP_COCKPIT_ARG_STRING("message", false, 64u, "Optional Message"),
};

static const esp_cockpit_parameter_descriptor_t k_summary_args[] = {
    ESP_COCKPIT_ARG_BOOL("simulate_error", false, "Simulate App Error 1001"),
};

static const esp_cockpit_parameter_descriptor_t k_summary_fields[] = {
    ESP_COCKPIT_FIELD_STRING("device_name", true, 64u, "Device Name"),
    ESP_COCKPIT_FIELD_BOOL("enabled", true, "Enabled"),
    ESP_COCKPIT_FIELD_INT32("setpoint", true, 0, 100, "%", "Setpoint"),
    ESP_COCKPIT_FIELD_UINT64("uptime_sec", true, 0ULL, 1000000000ULL, 0u, "s", "Uptime"),
};

static const esp_cockpit_method_descriptor_t k_demo_methods[] = {
    {
        .method = "com.example.esp_cockpit_demo.ping",
        .endpoint_id = "0",
        .cluster_id = "demo",
        .arguments = k_ping_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_STRING(NULL, true, 128u, NULL),
        .retry_safe = true,
        .invoke = method_ping,
        .user_ctx = NULL,
    },
    {
        .method = "com.example.esp_cockpit_demo.get_summary",
        .endpoint_id = "0",
        .cluster_id = "demo",
        .arguments = k_summary_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_STRUCT(NULL, true, k_summary_fields, 4u, NULL),
        .retry_safe = true,
        .invoke = method_get_summary,
        .user_ctx = &s_state,
    },
};

static const char *const k_demo_caps[] = {
    "demo.all_data_types",
    "demo.async_operations",
    "demo.nvs_persistence",
};

static const esp_cockpit_app_descriptor_t k_demo_app = {
    .namespace_id = "com.example.esp_cockpit_demo",
    .clusters = k_demo_clusters,
    .cluster_count = sizeof(k_demo_clusters) / sizeof(k_demo_clusters[0]),
    .methods = k_demo_methods,
    .method_count = sizeof(k_demo_methods) / sizeof(k_demo_methods[0]),
    .capabilities = k_demo_caps,
    .capability_count = sizeof(k_demo_caps) / sizeof(k_demo_caps[0]),
    .app_error_first = 1000,
    .app_error_last = 1999,
};

#if CONFIG_EXAMPLE_NET_ETH_ESP32S31
static esp_eth_handle_t s_eth_handle = NULL;
static esp_netif_t *s_eth_netif = NULL;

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
        xEventGroupClearBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "ETH got IP: %s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_network(void)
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
        (void)esp_wifi_connect();
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "Wi-Fi got IP: %s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_network(void)
{
    if (strlen(CONFIG_EXAMPLE_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "CONFIG_EXAMPLE_WIFI_SSID is empty; staying offline");
        return false;
    }
    (void)esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &net_event_handler, NULL));

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, CONFIG_EXAMPLE_WIFI_SSID, sizeof(wcfg.sta.ssid) - 1u);
    strncpy((char *)wcfg.sta.password, CONFIG_EXAMPLE_WIFI_PASSWORD, sizeof(wcfg.sta.password) - 1u);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(s_net_events, NET_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(25000));
    return (bits & NET_GOT_IP_BIT) != 0;
}
#endif

static void cmd_task(void *arg)
{
    (void)arg;
    setvbuf(stdin, NULL, _IONBF, 0);
    char line[64];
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
            if (strcmp(line, "PING") == 0) {
                esp_cockpit_state_t st = ESP_COCKPIT_STATE_CREATED;
                esp_cockpit_security_status_t sec = {0};
                if (s_cockpit != NULL) {
                    (void)esp_cockpit_get_state(s_cockpit, &st);
                    (void)esp_cockpit_get_security_status(s_cockpit, &sec);
                }
                ESP_LOGI(TAG, "[EX-CMD] PONG ip=%s state=%d admin=%d init_win=%d",
                         s_ip_str, (int)st, sec.admin_initialized ? 1 : 0, sec.init_window_open ? 1 : 0);
            } else if (strcmp(line, "INIT_OPEN") == 0) {
                const esp_err_t err = esp_cockpit_open_init_window(s_cockpit);
                ESP_LOGI(TAG, "[EX-CMD] INIT_OPEN err=0x%x", (unsigned)err);
            }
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
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_state.lock = xSemaphoreCreateMutex();
    s_io.lock = xSemaphoreCreateMutex();
    s_net_events = xEventGroupCreate();
    ESP_ERROR_CHECK((s_state.lock != NULL && s_io.lock != NULL && s_net_events != NULL) ? ESP_OK : ESP_ERR_NO_MEM);
    app_state_load();

    const bool net_ok = init_network();

    if (mdns_init() == ESP_OK) {
        ESP_ERROR_CHECK(mdns_hostname_set("esp-demo"));
        ESP_ERROR_CHECK(mdns_instance_name_set("ESP-Cockpit Demo"));
        ESP_ERROR_CHECK(mdns_service_add(NULL, "_https", "_tcp", 443, NULL, 0));
        ESP_LOGI(TAG, "mDNS advertised esp-demo.local (_https._tcp:443)");
    }

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-demo.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = demo_ca_pem_start;
    cfg.tls.ca_bundle_pem_len = (size_t)(demo_ca_pem_end - demo_ca_pem_start);
    cfg.tls.initial_cert_pem = demo_device_cert_pem_start;
    cfg.tls.initial_cert_pem_len = (size_t)(demo_device_cert_pem_end - demo_device_cert_pem_start);
    cfg.tls.initial_key_pem = demo_device_key_pem_start;
    cfg.tls.initial_key_pem_len = (size_t)(demo_device_key_pem_end - demo_device_key_pem_start);

    ESP_ERROR_CHECK(esp_cockpit_new(&cfg, &k_demo_app, &s_cockpit));
    ESP_ERROR_CHECK(esp_cockpit_register_event_handler(s_cockpit, on_cockpit_event, NULL));
    ESP_ERROR_CHECK(esp_cockpit_start(s_cockpit));
    if (net_ok) {
        ESP_ERROR_CHECK(esp_cockpit_set_external_network_ready(s_cockpit, true));
    }

    xTaskCreate(uptime_task, "ex_uptime", 4096u, NULL, 2, &s_uptime_task);
    xTaskCreate(cmd_task, "ex_cmd", 4096u, NULL, 3, NULL);
    ESP_LOGI(TAG, "ESP-Cockpit example ready (ip=%s, enabled=%d, setpoint=%" PRId32 ")",
             s_ip_str, s_state.enabled ? 1 : 0, s_state.setpoint);
}
