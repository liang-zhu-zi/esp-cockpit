#include <cassert>
#include <cstdio>
#include "esp_cockpit.h"

static const char *const k_modes[] = { "auto", "manual" };
static const char *const k_mode_labels[] = { "Auto", "Manual" };

int main()
{
    esp_cockpit_operation_handle_t op = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    assert(op.instance == nullptr && op.generation == 0u);

    static const esp_cockpit_bitmap_bit_descriptor_t k_bits[] = {
        { 0u, "over_temp", "Over Temp" },
        { 1u, "over_volt", "Over Volt" },
    };
    static const esp_cockpit_parameter_descriptor_t k_fields[] = {
        ESP_COCKPIT_FIELD_BOOL("enabled", true, "Enabled"),
        ESP_COCKPIT_FIELD_INT32_STEP("hour", true, 0, 23, 1, "h", "Hour"),
    };
    static const esp_cockpit_parameter_descriptor_t k_elem =
        ESP_COCKPIT_FIELD_INT32(nullptr, true, 0, 100, "%", "Level");

    esp_cockpit_attribute_descriptor_t a1 = ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled");
    esp_cockpit_attribute_descriptor_t a2 = ESP_COCKPIT_ATTR_INT32("temp", ESP_COCKPIT_ACCESS_READ, -40, 125, "C", "Temp");
    esp_cockpit_attribute_descriptor_t a2s = ESP_COCKPIT_ATTR_INT32_STEP("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, 5, "%", "Setpoint");
    esp_cockpit_attribute_descriptor_t a3 = ESP_COCKPIT_ATTR_DOUBLE("gain", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0.0, 10.0, "x", "Gain");
    esp_cockpit_attribute_descriptor_t a3e = ESP_COCKPIT_ATTR_DOUBLE_EX("temp_c", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -40.0, 125.0, 0.5, true, 1, "C", "Temp");
    esp_cockpit_attribute_descriptor_t a4 = ESP_COCKPIT_ATTR_STRING("name", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64, "Name");
    esp_cockpit_attribute_descriptor_t a5 = ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_modes, k_mode_labels, 2, "Mode");
    esp_cockpit_attribute_descriptor_t a6 = ESP_COCKPIT_ATTR_INT64_STEP("counter", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -1000LL, 1000LL, 10LL, "ticks", "Counter");
    esp_cockpit_attribute_descriptor_t a7 = ESP_COCKPIT_ATTR_UINT64_STEP("energy", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0ULL, 10000ULL, 10ULL, "Wh", "Energy");
    esp_cockpit_attribute_descriptor_t a8 = ESP_COCKPIT_ATTR_BITMAP("faults", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 2, 0x3u, k_bits, 2, "Faults");
    esp_cockpit_attribute_descriptor_t a9 = ESP_COCKPIT_ATTR_RAW("calib", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64, "Calibration");
    esp_cockpit_attribute_descriptor_t a10 = ESP_COCKPIT_ATTR_STRUCT("sched", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_fields, 2, "Schedule");
    esp_cockpit_attribute_descriptor_t a11 = ESP_COCKPIT_ATTR_ARRAY("levels", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, &k_elem, 0, 4, "Levels");
    (void)a1; (void)a2; (void)a2s; (void)a3; (void)a3e; (void)a4; (void)a5;
    (void)a6; (void)a7; (void)a8; (void)a9; (void)a10; (void)a11;

    esp_cockpit_parameter_descriptor_t r0 = ESP_COCKPIT_RESULT_VOID();
    esp_cockpit_parameter_descriptor_t p1 = ESP_COCKPIT_ARG_BOOL("force", true, "Force");
    esp_cockpit_parameter_descriptor_t p2 = ESP_COCKPIT_ARG_INT32("delay", false, 0, 1000, "ms", "Delay");
    esp_cockpit_parameter_descriptor_t p2s = ESP_COCKPIT_ARG_INT32_STEP("step_arg", false, 0, 100, 5, "%", "Step Arg");
    esp_cockpit_parameter_descriptor_t p3 = ESP_COCKPIT_ARG_DOUBLE("scale", true, 0.1, 2.0, "", "Scale");
    esp_cockpit_parameter_descriptor_t p3e = ESP_COCKPIT_ARG_DOUBLE_EX("gain", true, 0.0, 10.0, 0.25, true, 2, "x", "Gain");
    esp_cockpit_parameter_descriptor_t p4 = ESP_COCKPIT_ARG_STRING("note", false, 128, "Note");
    esp_cockpit_parameter_descriptor_t p5 = ESP_COCKPIT_ARG_ENUM("mode", true, k_modes, nullptr, 2, "Mode");
    esp_cockpit_parameter_descriptor_t p6 = ESP_COCKPIT_ARG_INT64("delta", true, -100LL, 100LL, 1LL, "", "Delta");
    esp_cockpit_parameter_descriptor_t p7 = ESP_COCKPIT_ARG_UINT64("offset", false, 0ULL, 1000ULL, 5ULL, "", "Offset");
    esp_cockpit_parameter_descriptor_t p8 = ESP_COCKPIT_ARG_BITMAP("mask", false, 2, 0x3u, k_bits, 2, "Mask");
    esp_cockpit_parameter_descriptor_t p9 = ESP_COCKPIT_ARG_RAW("blob", false, 32, "Blob");
    esp_cockpit_parameter_descriptor_t p10 = ESP_COCKPIT_ARG_STRUCT("cfg", false, k_fields, 2, "Config");
    esp_cockpit_parameter_descriptor_t p11 = ESP_COCKPIT_ARG_ARRAY("vals", false, &k_elem, 0, 4, "Values");
    (void)r0; (void)p1; (void)p2; (void)p2s; (void)p3; (void)p3e; (void)p4; (void)p5;
    (void)p6; (void)p7; (void)p8; (void)p9; (void)p10; (void)p11;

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
