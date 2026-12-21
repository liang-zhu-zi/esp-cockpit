#include "esp_cockpit.h"
#include "esp_log.h"

static const char *TAG = "example";

static esp_cockpit_callback_status_t demo_read(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)attribute_id;
    (void)version_only;
    (void)out;
    (void)error;
    (void)user_ctx;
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
    (void)attribute_id;
    (void)value;
    (void)expected_version;
    (void)out;
    (void)error;
    (void)user_ctx;
    return ESP_COCKPIT_CALLBACK_ERROR;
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
        .user_ctx = NULL,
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

void app_main(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;

    esp_cockpit_handle_t handle = NULL;
    esp_err_t err = esp_cockpit_new(&cfg, &k_demo_app, &handle);
    ESP_LOGI(TAG, "ESP-Cockpit skeleton esp_cockpit_new() returned: 0x%x", (unsigned)err);
}
