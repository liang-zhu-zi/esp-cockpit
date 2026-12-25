#include <cassert>
#include <cstdio>
#include "esp_cockpit.h"

static const char *const k_modes[] = { "auto", "manual" };
static const char *const k_mode_labels[] = { "Auto", "Manual" };

int main()
{
    esp_cockpit_operation_handle_t op = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    assert(op.instance == nullptr && op.generation == 0u);

    esp_cockpit_attribute_descriptor_t a1 = ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled");
    esp_cockpit_attribute_descriptor_t a2 = ESP_COCKPIT_ATTR_INT32("temp", ESP_COCKPIT_ACCESS_READ, -40, 125, "C", "Temp");
    esp_cockpit_attribute_descriptor_t a3 = ESP_COCKPIT_ATTR_DOUBLE("gain", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0.0, 10.0, "x", "Gain");
    esp_cockpit_attribute_descriptor_t a4 = ESP_COCKPIT_ATTR_STRING("name", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64, "Name");
    esp_cockpit_attribute_descriptor_t a5 = ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_modes, k_mode_labels, 2, "Mode");
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;

    esp_cockpit_parameter_descriptor_t r0 = ESP_COCKPIT_RESULT_VOID();
    esp_cockpit_parameter_descriptor_t p1 = ESP_COCKPIT_ARG_BOOL("force", true, "Force");
    esp_cockpit_parameter_descriptor_t p2 = ESP_COCKPIT_ARG_INT32("delay", false, 0, 1000, "ms", "Delay");
    esp_cockpit_parameter_descriptor_t p3 = ESP_COCKPIT_ARG_DOUBLE("scale", true, 0.1, 2.0, "", "Scale");
    esp_cockpit_parameter_descriptor_t p4 = ESP_COCKPIT_ARG_STRING("note", false, 128, "Note");
    esp_cockpit_parameter_descriptor_t p5 = ESP_COCKPIT_ARG_ENUM("mode", true, k_modes, nullptr, 2, "Mode");
    (void)r0; (void)p1; (void)p2; (void)p3; (void)p4; (void)p5;

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    esp_cockpit_app_descriptor_t app = {};
    app.namespace_id = "com.example.cpp";
    esp_cockpit_handle_t handle = nullptr;
    assert(esp_cockpit_new(&cfg, &app, &handle) == ESP_ERR_INVALID_ARG);

    static const uint8_t k_dummy_ca[] = "DUMMY-CA-PEM";
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-cpp.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_dummy_ca;
    cfg.tls.ca_bundle_pem_len = sizeof(k_dummy_ca);
    assert(esp_cockpit_new(&cfg, &app, &handle) == ESP_OK);
    assert(handle != nullptr);
    assert(esp_cockpit_del(handle) == ESP_OK);

    std::printf("test_api_cpp: PASS\n");
    return 0;
}
