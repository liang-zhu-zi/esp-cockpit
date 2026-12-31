#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "esp_cockpit.h"

static const char *const k_modes[] = { "auto", "manual" };
static const char *const k_mode_labels[] = { "Auto", "Manual" };

static esp_cockpit_callback_status_t dummy_read(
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

static esp_cockpit_callback_status_t dummy_write(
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

static esp_cockpit_callback_status_t dummy_invoke(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)arguments;
    (void)argument_count;
    (void)out_result;
    (void)out_operation;
    (void)error;
    (void)user_ctx;
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static void dummy_event_handler(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *event,
    void *user_ctx)
{
    (void)handle;
    (void)event;
    (void)user_ctx;
}

typedef void (*generic_fn_t)(void);

static void verify_all_symbols_linked(void)
{
    /* Take the address of every public API function to verify all 30 symbols link. */
    volatile generic_fn_t syms[] = {
        (generic_fn_t)&esp_cockpit_new,
        (generic_fn_t)&esp_cockpit_start,
        (generic_fn_t)&esp_cockpit_stop,
        (generic_fn_t)&esp_cockpit_del,
        (generic_fn_t)&esp_cockpit_attribute_changed,
        (generic_fn_t)&esp_cockpit_operation_begin,
        (generic_fn_t)&esp_cockpit_operation_abort,
        (generic_fn_t)&esp_cockpit_operation_set_progress,
        (generic_fn_t)&esp_cockpit_operation_complete,
        (generic_fn_t)&esp_cockpit_operation_fail,
        (generic_fn_t)&esp_cockpit_register_event_handler,
        (generic_fn_t)&esp_cockpit_unregister_event_handler,
        (generic_fn_t)&esp_cockpit_set_external_network_ready,
        (generic_fn_t)&esp_cockpit_get_state,
        (generic_fn_t)&esp_cockpit_get_refresh_fault,
        (generic_fn_t)&esp_cockpit_get_security_status,
        (generic_fn_t)&esp_cockpit_open_init_window,
        (generic_fn_t)&esp_cockpit_open_identity_recovery_window,
        (generic_fn_t)&esp_cockpit_factory_reset,
        (generic_fn_t)&esp_cockpit_generate_csr,
        (generic_fn_t)&esp_cockpit_import_certificate,
        (generic_fn_t)&esp_cockpit_get_certificate_info,
        (generic_fn_t)&esp_cockpit_set_time_trusted,
        (generic_fn_t)&esp_cockpit_audit_read,
        (generic_fn_t)&esp_cockpit_maintenance_lock_acquire,
        (generic_fn_t)&esp_cockpit_maintenance_lock_release,
        (generic_fn_t)&esp_cockpit_frontend_install_begin,
        (generic_fn_t)&esp_cockpit_frontend_install_write,
        (generic_fn_t)&esp_cockpit_frontend_install_commit,
        (generic_fn_t)&esp_cockpit_frontend_install_abort,
    };
    assert(sizeof(syms) / sizeof(syms[0]) == 30u);
    (void)syms;
}

int main(void)
{
    verify_all_symbols_linked();

    esp_cockpit_operation_handle_t op = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    assert(op.instance == NULL && op.generation == 0u);
    assert(esp_cockpit_operation_abort(op) == ESP_ERR_INVALID_STATE);

    const esp_cockpit_attribute_descriptor_t attrs[] = {
        ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled"),
        ESP_COCKPIT_ATTR_INT32("temp", ESP_COCKPIT_ACCESS_READ, -40, 125, "C", "Temp"),
        ESP_COCKPIT_ATTR_DOUBLE("gain", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0.0, 10.0, "x", "Gain"),
        ESP_COCKPIT_ATTR_STRING("name", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 64, "Name"),
        ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_modes, k_mode_labels, 2, "Mode"),
    };
    const esp_cockpit_parameter_descriptor_t args[] = {
        ESP_COCKPIT_ARG_BOOL("force", true, "Force"),
        ESP_COCKPIT_ARG_INT32("delay", false, 0, 1000, "ms", "Delay"),
        ESP_COCKPIT_ARG_DOUBLE("scale", true, 0.1, 2.0, "", "Scale"),
        ESP_COCKPIT_ARG_STRING("note", false, 128, "Note"),
        ESP_COCKPIT_ARG_ENUM("mode", true, k_modes, NULL, 2, "Mode"),
    };
    const esp_cockpit_command_descriptor_t cmds[] = {
        {
            .id = "reboot",
            .arguments = args,
            .argument_count = 5u,
            .result = ESP_COCKPIT_RESULT_VOID(),
            .retry_safe = false,
            .invoke = dummy_invoke,
            .user_ctx = NULL,
        },
    };
    const esp_cockpit_cluster_descriptor_t clusters[] = {
        {
            .endpoint_id = "0",
            .cluster_id = "demo",
            .endpoint_label = "Default",
            .cluster_label = "Demo",
            .schema_version = 1u,
            .attributes = attrs,
            .attribute_count = 5u,
            .commands = cmds,
            .command_count = 1u,
            .read = dummy_read,
            .write = dummy_write,
            .user_ctx = NULL,
        },
    };
    const esp_cockpit_app_descriptor_t valid_app = {
        .namespace_id = "com.example.demo",
        .clusters = clusters,
        .cluster_count = 1u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 100,
        .app_error_last = 199,
    };

    esp_cockpit_handle_t handle = NULL;
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();

    /* NULL arguments. */
    assert(esp_cockpit_new(NULL, &valid_app, &handle) == ESP_ERR_INVALID_ARG);
    assert(esp_cockpit_new(&cfg, NULL, &handle) == ESP_ERR_INVALID_ARG);
    assert(esp_cockpit_new(&cfg, &valid_app, NULL) == ESP_ERR_INVALID_ARG);

    /* Unspecified network mode must be rejected. */
    assert(esp_cockpit_new(&cfg, &valid_app, &handle) == ESP_ERR_INVALID_ARG);

    /* Zero limit must be rejected. */
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_sessions = 0u;
    assert(esp_cockpit_new(&cfg, &valid_app, &handle) == ESP_ERR_INVALID_ARG);

    /* Reserved esp_cockpit prefix must be rejected. */
    cfg = (esp_cockpit_config_t)ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    esp_cockpit_app_descriptor_t bad_app = valid_app;
    bad_app.namespace_id = "esp_cockpit.fake";
    assert(esp_cockpit_new(&cfg, &bad_app, &handle) == ESP_ERR_INVALID_ARG);

    /* Valid configuration creates an instance cleanly and is freed via esp_cockpit_del(). */
    static const uint8_t k_dummy_ca[] = "DUMMY-CA-PEM";
    cfg.tls.device_hostname = "esp-test.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_dummy_ca;
    cfg.tls.ca_bundle_pem_len = sizeof(k_dummy_ca);
    assert(esp_cockpit_new(&cfg, &valid_app, &handle) == ESP_OK);
    assert(handle != NULL);
    esp_cockpit_state_t st = ESP_COCKPIT_STATE_ERROR;
    assert(esp_cockpit_get_state(handle, &st) == ESP_OK);
    assert(st == ESP_COCKPIT_STATE_CREATED);
    assert(esp_cockpit_del(handle) == ESP_OK);
    assert(esp_cockpit_register_event_handler(NULL, dummy_event_handler, NULL) == ESP_ERR_INVALID_ARG);

    printf("test_api_c: PASS (34 symbols linked, macros & validation OK)\n");
    return 0;
}
