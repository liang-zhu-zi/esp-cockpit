#include <string.h>
#include "unity.h"
#include "esp_cockpit.h"
#include "rpc/esp_cockpit_rpc_dispatch.h"

void setUp(void) {}
void tearDown(void) {}

static void test_trimmed_allows_smaller_cert_limits(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    /* When CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT=0, these smaller values must be accepted
     * and proceed to the skeleton stub returning ESP_ERR_NOT_SUPPORTED. */
    cfg.limits.max_string_bytes = 512u;
    cfg.limits.max_raw_bytes = 256u;
    cfg.limits.max_request_bytes = 2048u;
    cfg.tls.device_hostname = "esp-trimmed.local";
    cfg.tls.storage_namespace = "cockpit";

    const esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.example.trimmed",
        .clusters = NULL,
        .cluster_count = 0u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 0,
        .app_error_last = 0,
    };
    esp_cockpit_handle_t handle = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &handle));
    TEST_ASSERT_NOT_NULL(handle);

    /* Disabled feature APIs must return ESP_ERR_NOT_SUPPORTED in trimmed builds. */
    char csr_buf[256];
    size_t csr_len = 0u;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_cockpit_generate_csr(handle, csr_buf, sizeof(csr_buf), &csr_len));
    const uint8_t dummy_cert[] = "-----BEGIN CERTIFICATE-----\n";
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_cockpit_import_certificate(handle, dummy_cert, sizeof(dummy_cert)));

    esp_cockpit_audit_entry_t recs[4];
    size_t rec_count = 0u;
    uint64_t dropped = 0u;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_cockpit_audit_read(handle, 0u, recs, 4u, &rec_count, &dropped));

    esp_cockpit_recovery_window_config_t rec_cfg = {
        .window_duration_ms = 60000u,
        .recovery_ap_ssid = "esp-rec",
        .recovery_ap_password = "recovery-password-123",
    };
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      esp_cockpit_open_identity_recovery_window(handle, &rec_cfg));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(handle));
}

static void test_trimmed_csrf_allowlist_fail_closed(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-trimmed.local";
    cfg.tls.storage_namespace = "cockpit";

    const esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.example.trimmed",
        .clusters = NULL,
        .cluster_count = 0u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 0,
        .app_error_last = 0,
    };
    esp_cockpit_handle_t handle = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &handle));

    static const char *const k_bodies[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"t1\",\"method\":\"esp_cockpit.cert.info.get\"}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"t2\",\"method\":\"esp_cockpit.audit.list\"}",
    };
    char resp_buf[1024];
    for (size_t i = 0u; i < 2u; i++) {
        cockpit_rpc_req_ctx_t req = {
            .is_ws = false,
            .http_method = "POST",
            .origin_hdr = "https://esp-trimmed.local",
            .content_type_hdr = "application/json",
            .csrf_hdr = NULL,
            .has_valid_session = true,
            .session_id_hex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
            .session_csrf_token = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
            .body = k_bodies[i],
            .body_len = strlen(k_bodies[i]),
        };
        cockpit_rpc_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        resp.json_body = resp_buf;
        resp.json_body_cap = sizeof(resp_buf);
        TEST_ASSERT_EQUAL(ESP_OK, cockpit_rpc_process_request(handle, &req, &resp));
        TEST_ASSERT_EQUAL_UINT16(403u, resp.http_status);
    }

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(handle));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_trimmed_allows_smaller_cert_limits);
    RUN_TEST(test_trimmed_csrf_allowlist_fail_closed);
    return UNITY_END();
}
