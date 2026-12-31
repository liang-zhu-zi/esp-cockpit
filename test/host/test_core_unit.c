#include <math.h>
#include <string.h>
#include "unity.h"
#include "esp_cockpit_internal.h"

static const uint8_t k_ca_pem[] = "-----BEGIN CERTIFICATE-----\nTEST\n-----END CERTIFICATE-----\n";
static const char *const k_modes[] = { "auto", "manual" };
static const char *const k_mode_labels[] = { "Auto", "Manual" };

static esp_cockpit_callback_status_t stub_read(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)attribute_id; (void)version_only; (void)out; (void)error; (void)user_ctx;
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t stub_write(
    const char *attribute_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)attribute_id; (void)value; (void)expected_version; (void)out; (void)error; (void)user_ctx;
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t stub_invoke(
    const esp_cockpit_argument_t *arguments,
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)arguments; (void)argument_count; (void)out_result; (void)out_operation; (void)error; (void)user_ctx;
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_config_t make_cfg(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-unit01.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca_pem;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca_pem);
    return cfg;
}

static esp_cockpit_app_descriptor_t make_app(void)
{
    esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.acme.device",
        .clusters = NULL,
        .cluster_count = 0u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 10,
        .app_error_last = 20,
    };
    return app;
}

static void ev_cb_a(esp_cockpit_handle_t h, const esp_cockpit_event_data_t *e, void *ctx)
{
    (void)h; (void)e; (void)ctx;
}

static void ev_cb_b(esp_cockpit_handle_t h, const esp_cockpit_event_data_t *e, void *ctx)
{
    (void)h; (void)e; (void)ctx;
}

void setUp(void) {}
void tearDown(void) {}

static void test_new_validates_namespace_hostname_and_storage(void)
{
    esp_cockpit_handle_t h = NULL;
    esp_cockpit_config_t cfg = make_cfg();
    esp_cockpit_app_descriptor_t app = make_app();

    /* Only 2 segments in namespace_id. */
    app.namespace_id = "com.acme";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Segment starting with digit. */
    app.namespace_id = "com.1acme.dev";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Valid 3-segment containing esp_cockpit after first segment. */
    app.namespace_id = "com.acme.esp_cockpit_demo";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));

    /* Invalid hostname characters / leading dot / too long. */
    app = make_app();
    cfg.tls.device_hostname = "bad,host=1";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));
    cfg.tls.device_hostname = ".leading.local";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));
    cfg.tls.device_hostname = "trailing.local-";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Storage namespace > 15 bytes or empty. */
    cfg = make_cfg();
    cfg.tls.storage_namespace = "";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));
    cfg.tls.storage_namespace = "sixteen_bytes_16";
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Missing CA bundle when cert mgmt enabled on default host build. */
    cfg = make_cfg();
    cfg.tls.ca_bundle_pem = NULL;
    cfg.tls.ca_bundle_pem_len = 0u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Mismatched frontend embedded/pubkey pairs. */
    cfg = make_cfg();
    cfg.frontend.app_embedded_gz_len = 10u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    cfg = make_cfg();
    cfg.frontend.bundle_pubkey_pem = (const uint8_t *)"NONUL";
    cfg.frontend.bundle_pubkey_pem_len = 5u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));
}

static void test_new_validates_limits_and_concurrency_cap(void)
{
    esp_cockpit_handle_t h = NULL;
    esp_cockpit_app_descriptor_t app = make_app();

    esp_cockpit_config_t cfg = make_cfg();
    cfg.limits.max_concurrent_password_verifications = 3u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    cfg = make_cfg();
    cfg.limits.max_http_connections = 0x80000000u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    cfg = make_cfg();
    cfg.limits.max_concurrent_password_verifications = 1u;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

static void test_new_validates_descriptors_and_ranges(void)
{
    esp_cockpit_handle_t h = NULL;
    esp_cockpit_config_t cfg = make_cfg();

    /* Invalid access high bit. */
    esp_cockpit_attribute_descriptor_t bad_attr =
        ESP_COCKPIT_ATTR_BOOL("a1", ESP_COCKPIT_ACCESS_READ | (1u << 5), "A1");
    esp_cockpit_cluster_descriptor_t cl = {
        .endpoint_id = "0", .cluster_id = "test",
        .endpoint_label = NULL, .cluster_label = NULL,
        .schema_version = 1u,
        .attributes = &bad_attr, .attribute_count = 1u,
        .commands = NULL, .command_count = 0u,
        .read = stub_read, .write = NULL, .user_ctx = NULL,
    };
    esp_cockpit_app_descriptor_t app = make_app();
    app.clusters = &cl;
    app.cluster_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Writable attribute without write callback. */
    esp_cockpit_attribute_descriptor_t wr_attr =
        ESP_COCKPIT_ATTR_INT32("a1", ESP_COCKPIT_ACCESS_WRITE, 0, 10, "%", "A1");
    cl.attributes = &wr_attr;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Non-finite double bound. */
    esp_cockpit_attribute_descriptor_t nan_attr =
        ESP_COCKPIT_ATTR_DOUBLE("d1", ESP_COCKPIT_ACCESS_READ, 0.0, INFINITY, "", "D1");
    cl.attributes = &nan_attr;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Reversed int32 min/max. */
    esp_cockpit_attribute_descriptor_t rev_attr =
        ESP_COCKPIT_ATTR_INT32("i1", ESP_COCKPIT_ACCESS_READ, 10, 5, "", "I1");
    cl.attributes = &rev_attr;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* has_minimum on BOOL forbidden. */
    esp_cockpit_attribute_descriptor_t bool_min =
        ESP_COCKPIT_ATTR_BOOL("b1", ESP_COCKPIT_ACCESS_READ, "B1");
    bool_min.has_minimum = true;
    cl.attributes = &bool_min;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Valid full cluster with enum, command, method, and capability. */
    const esp_cockpit_attribute_descriptor_t good_attrs[] = {
        ESP_COCKPIT_ATTR_ENUM("mode", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_modes, k_mode_labels, 2, "Mode"),
    };
    const esp_cockpit_command_descriptor_t good_cmds[] = {
        { .id = "run", .arguments = NULL, .argument_count = 0u, .result = ESP_COCKPIT_RESULT_VOID(), .retry_safe = true, .invoke = stub_invoke, .user_ctx = NULL },
    };
    cl.attributes = good_attrs;
    cl.attribute_count = 1u;
    cl.commands = good_cmds;
    cl.command_count = 1u;
    cl.write = stub_write;

    const esp_cockpit_method_descriptor_t bad_ref_method = {
        .method = "com.acme.device.ping",
        .endpoint_id = "0",
        .cluster_id = "missing",
        .arguments = NULL, .argument_count = 0u,
        .result = ESP_COCKPIT_RESULT_VOID(),
        .retry_safe = true, .invoke = stub_invoke, .user_ctx = NULL,
    };
    app.methods = &bad_ref_method;
    app.method_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    const esp_cockpit_method_descriptor_t good_method = {
        .method = "com.acme.device.ping",
        .endpoint_id = "0",
        .cluster_id = "test",
        .arguments = NULL, .argument_count = 0u,
        .result = ESP_COCKPIT_RESULT_VOID(),
        .retry_safe = true, .invoke = stub_invoke, .user_ctx = NULL,
    };
    app.methods = &good_method;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

static void test_events_maint_lock_and_cert_info(void)
{
    esp_cockpit_config_t cfg = make_cfg();
    esp_cockpit_app_descriptor_t app = make_app();
    esp_cockpit_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));

    /* Event handlers: multi-register, duplicate rejected, unregister works. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_register_event_handler(h, ev_cb_a, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_register_event_handler(h, ev_cb_a, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_register_event_handler(h, ev_cb_b, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_unregister_event_handler(h, ev_cb_a));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, esp_cockpit_unregister_event_handler(h, ev_cb_a));

    /* Maintenance lock: exclusive ownership + reject non-host release. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_maintenance_lock_acquire(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_maintenance_lock_acquire(h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_maintenance_lock_release(h));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_maintenance_lock_release(h));

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_maint_acquire_internal(h, COCKPIT_MAINT_OWNER_FRONTEND_INSTALL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_maintenance_lock_release(h));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_maint_release_internal(h, COCKPIT_MAINT_OWNER_FRONTEND_INSTALL));

    /* get_certificate_info returns ESP_OK with zeroed cert fields when identity_usable == false. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_set_time_trusted(h, true));
    esp_cockpit_cert_info_t info;
    memset(&info, 0xAA, sizeof(info));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_get_certificate_info(h, &info));
    TEST_ASSERT_TRUE(info.time_trusted);
    TEST_ASSERT_FALSE(info.is_expired);
    TEST_ASSERT_FALSE(info.expiry_warning);
    TEST_ASSERT_EQUAL_INT64(0, info.not_after_unix);
    TEST_ASSERT_EQUAL_STRING("", info.subject_cn);

    /* open_init_window rejected while https_locked == true. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_READY));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_open_init_window(h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_security_flags(h, false, false, true, false));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_open_init_window(h));

    /* del() rejected while READY, allowed once STOPPED. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_del(h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_new_validates_namespace_hostname_and_storage);
    RUN_TEST(test_new_validates_limits_and_concurrency_cap);
    RUN_TEST(test_new_validates_descriptors_and_ranges);
    RUN_TEST(test_events_maint_lock_and_cert_info);
    return UNITY_END();
}
