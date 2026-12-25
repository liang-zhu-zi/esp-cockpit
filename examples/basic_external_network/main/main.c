#include <stdio.h>
#include <string.h>
#include "esp_cockpit.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

static const char *TAG = "example";

typedef struct {
    SemaphoreHandle_t lock;
    bool enabled;
    int32_t setpoint;
    uint32_t enabled_ver;
    uint32_t setpoint_ver;
} demo_state_t;

static demo_state_t s_state = {
    .lock = NULL,
    .enabled = false,
    .setpoint = 50,
    .enabled_ver = 1u,
    .setpoint_ver = 1u,
};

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
        const int n = snprintf(out->version_buffer, out->version_capacity, "e%lu", (unsigned long)st->enabled_ver);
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
        const int n = snprintf(out->version_buffer, out->version_capacity, "s%lu", (unsigned long)st->setpoint_ver);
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
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "e%lu", (unsigned long)st->enabled_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->enabled = value->as.boolean;
        st->enabled_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "e%lu", (unsigned long)st->enabled_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0 && value->type == ESP_COCKPIT_VALUE_INT32) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "s%lu", (unsigned long)st->setpoint_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->setpoint = value->as.int32;
        st->setpoint_ver++;
        const int nn = snprintf(out->version_buffer, out->version_capacity, "s%lu", (unsigned long)st->setpoint_ver);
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
    } else {
        ESP_LOGI(TAG, "event_id=%d", (int)event->event_id);
    }
}

static const esp_cockpit_attribute_descriptor_t k_demo_attrs[] = {
    ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled"),
    ESP_COCKPIT_ATTR_INT32("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, "%", "Setpoint"),
};

static const esp_cockpit_cluster_descriptor_t k_demo_clusters[] = {
    {
        .id = "0/demo",
        .schema_version = 1u,
        .attributes = k_demo_attrs,
        .attribute_count = sizeof(k_demo_attrs) / sizeof(k_demo_attrs[0]),
        .commands = NULL,
        .command_count = 0u,
        .read = demo_read,
        .write = demo_write,
        .user_ctx = &s_state,
    },
};

static const esp_cockpit_app_descriptor_t k_demo_app = {
    .namespace_id = "com.example.esp_cockpit_demo",
    .clusters = k_demo_clusters,
    .cluster_count = sizeof(k_demo_clusters) / sizeof(k_demo_clusters[0]),
    .methods = NULL,
    .method_count = 0u,
    .capabilities = NULL,
    .capability_count = 0u,
    .app_error_first = 0,
    .app_error_last = 0,
};

static const uint8_t k_demo_ca_bundle[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBkTCB+wIJALPlaceholderCA\n"
    "-----END CERTIFICATE-----\n";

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
    ESP_ERROR_CHECK(s_state.lock != NULL ? ESP_OK : ESP_ERR_NO_MEM);

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-demo.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_demo_ca_bundle;
    cfg.tls.ca_bundle_pem_len = sizeof(k_demo_ca_bundle);

    esp_cockpit_handle_t handle = NULL;
    esp_err_t err = esp_cockpit_new(&cfg, &k_demo_app, &handle);
    ESP_LOGI(TAG, "esp_cockpit_new() -> 0x%x", (unsigned)err);
    if (err != ESP_OK || handle == NULL) {
        return;
    }

    ESP_ERROR_CHECK(esp_cockpit_register_event_handler(handle, on_cockpit_event, NULL));
    err = esp_cockpit_start(handle);
    ESP_LOGI(TAG, "esp_cockpit_start() -> 0x%x", (unsigned)err);

    /* Host application reports external network readiness once its NIC gets an IP. */
    (void)esp_cockpit_set_external_network_ready(handle, false);

    /* Demo attribute change notification hook (non-blocking, task context). */
    xSemaphoreTake(s_state.lock, portMAX_DELAY);
    s_state.setpoint = 55;
    s_state.setpoint_ver++;
    xSemaphoreGive(s_state.lock);
    (void)esp_cockpit_attribute_changed(handle, "0/demo", 6u, "setpoint", 8u);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
