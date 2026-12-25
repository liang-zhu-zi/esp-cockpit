#include <stddef.h>
#include <stdint.h>
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "esp_cockpit_test_fi.h"

static uint32_t s_cb_calls = 0u;
static int s_cb_last_sub_op = -1;
static void *s_cb_last_ctx = NULL;
static void *s_cb_last_user_ctx = NULL;

static void test_fi_callback(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    void *ctx,
    void *user_ctx)
{
    (void)hook;
    s_cb_calls++;
    s_cb_last_sub_op = sub_op;
    s_cb_last_ctx = ctx;
    s_cb_last_user_ctx = user_ctx;
}

static esp_cockpit_app_descriptor_t make_valid_app(void)
{
    esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.example.unit",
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

void setUp(void)
{
    esp_cockpit_test_fi_reset();
    s_cb_calls = 0u;
    s_cb_last_sub_op = -1;
    s_cb_last_ctx = NULL;
    s_cb_last_user_ctx = NULL;
}

void tearDown(void)
{
    esp_cockpit_test_fi_reset();
}

static void test_fi_arm_and_reset(void)
{
    TEST_ASSERT_FALSE(esp_cockpit_fi_trigger(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, 0, NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED));

    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, true);
    TEST_ASSERT_TRUE(esp_cockpit_fi_trigger(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, 0, NULL));
    TEST_ASSERT_TRUE(esp_cockpit_fi_trigger(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, 0, NULL));
    TEST_ASSERT_EQUAL_UINT32(2u, esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED));

    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, false);
    TEST_ASSERT_FALSE(esp_cockpit_fi_trigger(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, 0, NULL));

    esp_cockpit_test_fi_reset();
    TEST_ASSERT_EQUAL_UINT32(0u, esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED));
}

static void test_fi_countdown_subop_and_oneshot(void)
{
    esp_cockpit_test_fi_arm_countdown(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        1u,
        true);

    /* Unmatched sub-op must not trigger or increment hit count. */
    TEST_ASSERT_FALSE(esp_cockpit_fi_trigger(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_AUDIT_WRITE,
        NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS));

    /* First matching hit is skipped; second fires and disarms (one_shot=true). */
    TEST_ASSERT_FALSE(esp_cockpit_fi_trigger(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        NULL));
    TEST_ASSERT_TRUE(esp_cockpit_fi_trigger(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        NULL));
    TEST_ASSERT_FALSE(esp_cockpit_fi_trigger(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        NULL));
    TEST_ASSERT_EQUAL_UINT32(2u, esp_cockpit_test_fi_hit_count(ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS));
}

static void test_fi_callback_barrier(void)
{
    int dummy_ctx = 42;
    int dummy_user = 99;
    esp_cockpit_test_fi_set_callback(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, test_fi_callback, &dummy_user);
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, true);

    TEST_ASSERT_TRUE(esp_cockpit_fi_trigger(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, 7, &dummy_ctx));
    TEST_ASSERT_EQUAL_UINT32(1u, s_cb_calls);
    TEST_ASSERT_EQUAL_INT(7, s_cb_last_sub_op);
    TEST_ASSERT_EQUAL_PTR(&dummy_ctx, s_cb_last_ctx);
    TEST_ASSERT_EQUAL_PTR(&dummy_user, s_cb_last_user_ctx);
}

static void test_new_managed_wifi_unsupported(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI;
    esp_cockpit_app_descriptor_t app = make_valid_app();
    esp_cockpit_handle_t handle = NULL;

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, esp_cockpit_new(&cfg, &app, &handle));
    TEST_ASSERT_NULL(handle);
}

static void test_new_limits_monotonic_and_cert_min(void)
{
    esp_cockpit_app_descriptor_t app = make_valid_app();
    esp_cockpit_handle_t handle = NULL;

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_subscriptions_per_connection = 10u;
    cfg.limits.max_subscriptions_per_instance = 9u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    cfg = (esp_cockpit_config_t)ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_pending_notification_bytes_per_subscription = 20000u;
    cfg.limits.max_pending_notification_bytes_per_connection = 16384u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    cfg = (esp_cockpit_config_t)ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_pending_notification_bytes_per_connection = 70000u;
    cfg.limits.max_pending_notification_bytes_per_instance = 65536u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    /* Cert management enabled on default host build: enforces min sizes. */
    cfg = (esp_cockpit_config_t)ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_string_bytes = 2048u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    cfg = (esp_cockpit_config_t)ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.limits.max_request_bytes = 4096u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));
}

static void test_new_app_descriptor_validation(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    esp_cockpit_handle_t handle = NULL;

    /* Invalid app_error range. */
    esp_cockpit_app_descriptor_t app = make_valid_app();
    app.app_error_first = 20;
    app.app_error_last = 10;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    app = make_valid_app();
    app.app_error_first = -1;
    app.app_error_last = 10;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    /* Reserved prefix on cluster, method, capability. */
    const esp_cockpit_cluster_descriptor_t bad_cluster = {
        .id = "esp_cockpit/bad",
        .schema_version = 1u,
        .attributes = NULL,
        .attribute_count = 0u,
        .commands = NULL,
        .command_count = 0u,
        .read = NULL,
        .write = NULL,
        .user_ctx = NULL,
    };
    app = make_valid_app();
    app.clusters = &bad_cluster;
    app.cluster_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    const esp_cockpit_method_descriptor_t bad_method = {
        .method = "esp_cockpit.bad",
        .cluster_id = "0/demo",
        .arguments = NULL,
        .argument_count = 0u,
        .result = ESP_COCKPIT_RESULT_VOID(),
        .retry_safe = false,
        .invoke = NULL,
        .user_ctx = NULL,
    };
    app = make_valid_app();
    app.methods = &bad_method;
    app.method_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));

    const char *const bad_cap[] = { "esp_cockpit_secret" };
    app = make_valid_app();
    app.capabilities = bad_cap;
    app.capability_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &handle));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fi_arm_and_reset);
    RUN_TEST(test_fi_countdown_subop_and_oneshot);
    RUN_TEST(test_fi_callback_barrier);
    RUN_TEST(test_new_managed_wifi_unsupported);
    RUN_TEST(test_new_limits_monotonic_and_cert_min);
    RUN_TEST(test_new_app_descriptor_validation);
    return UNITY_END();
}
