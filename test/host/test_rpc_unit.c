#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "esp_cockpit_test_fi.h"
#include "mock_store.h"
#include "rpc/esp_cockpit_json_scan.h"
#include "rpc/esp_cockpit_rpc_dispatch.h"

extern const uint8_t esp_cockpit_weak_passwords_ecwp_host[];
extern const size_t esp_cockpit_weak_passwords_ecwp_host_len;

static const uint8_t k_ca_pem[] = "-----BEGIN CERTIFICATE-----\nTEST\n-----END CERTIFICATE-----\n";
static const char k_valid_csrf[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static int32_t s_setpoint = 42;
static int32_t s_secret = 1234;
static esp_cockpit_handle_t s_active_inst = NULL;
static esp_cockpit_operation_handle_t s_last_op = { NULL, 0u, 0u };
static bool s_async_mode = false;
static bool s_violate_write_only = false;

static esp_cockpit_callback_status_t demo_read(
    const char *attr_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error; (void)user_ctx;
    if (strcmp(attr_id, "setpoint") == 0) {
        out->has_value = true;
        out->value.type = ESP_COCKPIT_VALUE_INT32;
        out->value.as.int32 = s_setpoint;
        out->version.data = "v1";
        out->version.length = 2u;
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attr_id, "secret") == 0) {
        if (s_violate_write_only || !version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT32;
            out->value.as.int32 = s_secret;
        } else {
            out->has_value = false;
        }
        out->version.data = "sv1";
        out->version.length = 3u;
        return ESP_COCKPIT_CALLBACK_OK;
    }
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t demo_write(
    const char *attr_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error; (void)user_ctx;
    if (strcmp(attr_id, "setpoint") == 0) {
        if (expected_version.length != 2u || memcmp(expected_version.data, "v1", 2u) != 0) {
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        s_setpoint = value->as.int32;
        out->version.data = "v2";
        out->version.length = 2u;
        return ESP_COCKPIT_CALLBACK_OK;
    }
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t demo_invoke(
    const esp_cockpit_argument_t *args,
    size_t arg_count,
    esp_cockpit_invoke_result_t *out_res,
    esp_cockpit_operation_handle_t *out_op,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)user_ctx;
    if (s_async_mode) {
        if (esp_cockpit_operation_begin(s_active_inst, out_op) != ESP_OK) {
            return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        }
        s_last_op = *out_op;
        return ESP_COCKPIT_CALLBACK_ACCEPTED;
    }
    if (arg_count == 1u && args[0].present && args[0].value.as.int32 == 99) {
        error->code = 15; /* In app range [10, 20] */
        error->message.data = "app_fail";
        error->message.length = 8u;
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    if (arg_count == 1u && args[0].present && args[0].value.as.int32 == 77) {
        /* Non-NUL-terminated slice inside a larger buffer. */
        static const char k_slice[] = "shortTRAILING_GARBAGE_DO_NOT_LEAK";
        error->code = 15;
        error->message.data = k_slice;
        error->message.length = 5u;
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    if (arg_count == 1u && args[0].present && args[0].value.as.int32 == 88) {
        error->code = 999; /* Out of app range -> mapped to -32000 */
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    out_res->value.type = ESP_COCKPIT_VALUE_INT32;
    out_res->value.as.int32 = (arg_count == 1u && args[0].present) ? args[0].value.as.int32 * 2 : 0;
    return ESP_COCKPIT_CALLBACK_OK;
}

static const esp_cockpit_attribute_descriptor_t k_attrs[] = {
    ESP_COCKPIT_ATTR_INT32("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, "%", "Setpoint"),
    ESP_COCKPIT_ATTR_INT32("secret", ESP_COCKPIT_ACCESS_WRITE, 0, 9999, "", "Secret"),
    ESP_COCKPIT_ATTR_BOOL("readonly_flag", ESP_COCKPIT_ACCESS_READ, "RO Flag"),
};

static const esp_cockpit_parameter_descriptor_t k_cmd_args[] = {
    ESP_COCKPIT_ARG_INT32("x", false, 0, 100, "", "X"),
};

static const esp_cockpit_command_descriptor_t k_cmds[] = {
    {
        .id = "double_val",
        .arguments = k_cmd_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_INT32("res", true, 0, 200, "", "Res"),
        .retry_safe = true,
        .invoke = demo_invoke,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_cluster_descriptor_t k_clusters[] = {
    {
        .endpoint_id = "0",
        .cluster_id = "demo",
        .endpoint_label = "Default",
        .cluster_label = "Demo",
        .schema_version = 3u,
        .attributes = k_attrs,
        .attribute_count = 3u,
        .commands = k_cmds,
        .command_count = 1u,
        .read = demo_read,
        .write = demo_write,
        .user_ctx = NULL,
    },
};

static const char *const k_caps[] = { "com.acme.cap_b", "com.acme.cap_a" };

static const esp_cockpit_method_descriptor_t k_methods[] = {
    {
        .method = "com.acme.rpc.ping",
        .endpoint_id = "0",
        .cluster_id = "demo",
        .arguments = NULL,
        .argument_count = 0u,
        .result = ESP_COCKPIT_ARG_INT32("res", true, 0, 200, "", "Res"),
        .retry_safe = true,
        .invoke = demo_invoke,
        .user_ctx = NULL,
    },
    {
        .method = "com.acme.rpc.scale",
        .endpoint_id = "0",
        .cluster_id = "demo",
        .arguments = k_cmd_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_INT32("res", true, 0, 200, "", "Res"),
        .retry_safe = true,
        .invoke = demo_invoke,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_app_descriptor_t k_app = {
    .namespace_id = "com.acme.rpc",
    .clusters = k_clusters,
    .cluster_count = 1u,
    .methods = k_methods,
    .method_count = 2u,
    .capabilities = k_caps,
    .capability_count = 2u,
    .app_error_first = 10,
    .app_error_last = 20,
};

static esp_cockpit_handle_t make_inst(void)
{
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-rpc.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca_pem;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca_pem);
    cfg.limits.max_operations = 2u;
    cfg.limits.max_operation_duration_ms = 5000u;
    cfg.limits.operation_retention_ms = 10000u;
    cfg.limits.max_multi_path_items = 2u;

    esp_cockpit_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &k_app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_READY));
    s_active_inst = h;
    return h;
}

static void run_rpc(
    esp_cockpit_handle_t h,
    bool is_ws,
    bool authed,
    const char *csrf,
    const char *body,
    cockpit_rpc_resp_t *resp,
    char *out_buf,
    size_t out_cap)
{
    cockpit_rpc_req_ctx_t req = {
        .is_ws = is_ws,
        .http_method = "POST",
        .origin_hdr = "https://esp-rpc.local",
        .content_type_hdr = "application/json; charset=utf-8",
        .csrf_hdr = csrf,
        .has_valid_session = authed,
        .session_csrf_token = k_valid_csrf,
        .body = body,
        .body_len = strlen(body),
    };
    memset(resp, 0, sizeof(*resp));
    resp->json_body = out_buf;
    resp->json_body_cap = out_cap;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_rpc_process_request(h, &req, resp));
}

void setUp(void)
{
    s_setpoint = 42;
    s_async_mode = false;
    s_violate_write_only = false;
    s_last_op = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
    esp_cockpit_security_set_host_weak_password_table(
        esp_cockpit_weak_passwords_ecwp_host,
        esp_cockpit_weak_passwords_ecwp_host_len);
}

void tearDown(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
    esp_cockpit_security_set_host_weak_password_table(NULL, 0u);
}

static void test_json_strict_scanner(void)
{
    cockpit_json_scan_ctx_t *scan = (cockpit_json_scan_ctx_t *)cockpit_calloc_psram_preferred(1u, sizeof(*scan));
    TEST_ASSERT_NOT_NULL(scan);
    cJSON *root = NULL;

    /* Strict int vs float/exponent/overflow. */
    const char *num_json = "{\"a\":42,\"b\":42.0,\"c\":1e2,\"d\":2147483648}";
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_json_parse_strict(scan, num_json, strlen(num_json), &root));
    cockpit_num_meta_t m;
    TEST_ASSERT_TRUE(cockpit_json_lookup_num(scan, cJSON_GetObjectItemCaseSensitive(root, "a"), &m));
    TEST_ASSERT_TRUE(m.is_strict_int && m.fits_int32 && m.i32_val == 42);
    TEST_ASSERT_TRUE(cockpit_json_lookup_num(scan, cJSON_GetObjectItemCaseSensitive(root, "b"), &m));
    TEST_ASSERT_FALSE(m.is_strict_int);
    TEST_ASSERT_TRUE(cockpit_json_lookup_num(scan, cJSON_GetObjectItemCaseSensitive(root, "c"), &m));
    TEST_ASSERT_FALSE(m.is_strict_int);
    TEST_ASSERT_TRUE(cockpit_json_lookup_num(scan, cJSON_GetObjectItemCaseSensitive(root, "d"), &m));
    TEST_ASSERT_TRUE(m.is_strict_int && !m.fits_int32);
    cJSON_Delete(root);

    /* Reject duplicate keys after unescaping, \u0000, lone surrogates, leading zeros, depth > 16. */
    const char *bad_inputs[] = {
        "{\"a\":1,\"\\u0061\":2}",
        "{\"a\":\"hi\\u0000!\"}",
        "{\"a\":\"\\uD800\"}",
        "{\"a\":01}",
        "{\"a\":+1}",
        "{\"a\":1} trailing",
        "[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]",
    };
    for (size_t i = 0u; i < sizeof(bad_inputs) / sizeof(bad_inputs[0]); i++) {
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
            cockpit_json_parse_strict(scan, bad_inputs[i], strlen(bad_inputs[i]), &root));
    }

    /* Valid surrogate pair accepted. */
    const char *emoji = "{\"e\":\"\\uD83D\\uDE00\"}";
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_json_parse_strict(scan, emoji, strlen(emoji), &root));
    cJSON_Delete(root);

    /* Depth 16 accepted. */
    const char *d16 = "[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]";
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_json_parse_strict(scan, d16, strlen(d16), &root));
    cJSON_Delete(root);

    cockpit_free(scan);
}

static void test_pipeline_origin_auth_csrf_and_notif(void)
{
    esp_cockpit_handle_t h = make_inst();
    char buf[4096];
    cockpit_rpc_resp_t resp;

    /* Origin check (case-insensitive host, exact port). */
    TEST_ASSERT_TRUE(cockpit_rpc_origin_matches("https://ESP-RPC.LOCAL", "esp-rpc.local", 443u));
    TEST_ASSERT_FALSE(cockpit_rpc_origin_matches("https://esp-rpc.local:8443", "esp-rpc.local", 443u));
    TEST_ASSERT_TRUE(cockpit_rpc_origin_matches("https://esp-rpc.local:8443", "esp-rpc.local", 8443u));

    /* HTTP missing id returns -32600; WSS missing id is silently suppressed. */
    run_rpc(h, false, true, k_valid_csrf, "{\"jsonrpc\":\"2.0\",\"method\":\"esp_cockpit.auth.status\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(200u, resp.http_status);
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32600"));

    run_rpc(h, true, true, NULL, "{\"jsonrpc\":\"2.0\",\"method\":\"esp_cockpit.auth.status\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_TRUE(resp.suppress_response);

    /* Unauthenticated unknown method & WS-only method must return HTTP 401. */
    run_rpc(h, false, false, NULL, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"no.such\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(401u, resp.http_status);
    run_rpc(h, false, false, NULL, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"esp_cockpit.subscribe\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(401u, resp.http_status);

    /* Authenticated unknown method without CSRF must fail-closed 403. */
    run_rpc(h, false, true, NULL, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"no.such\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(403u, resp.http_status);

    /* Authenticated read-only exempt method succeeds without CSRF. */
    run_rpc(h, false, true, NULL, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"esp_cockpit.capabilities.get\"}", &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(200u, resp.http_status);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"com.acme.cap_a\",\"com.acme.cap_b\""));

    /* Channel binding: subscribe over HTTP -> -32600. */
    run_rpc(h, false, true, k_valid_csrf, "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"esp_cockpit.subscribe\",\"params\":{}}", &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32600"));

    /* Auth init rejects weak password (-32602); login skips weak password check -> 202. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_security_flags(h, false, true, true, false));
    run_rpc(h, false, false, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"2\",\"method\":\"esp_cockpit.auth.initialize\",\"params\":{\"password\":\"password123456\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "weak_password"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_security_flags(h, true, false, true, false));
    run_rpc(h, false, false, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"3\",\"method\":\"esp_cockpit.auth.login\",\"params\":{\"password\":\"password123456\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(202u, resp.http_status);
    cockpit_rpc_resp_clear_secrets(&resp);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

static void test_schema_read_write_fi04_and_operations(void)
{
    esp_cockpit_handle_t h = make_inst();
    char buf[8192];
    cockpit_rpc_resp_t resp;

    /* schema.list pagination and stale_cursor. */
    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"s1\",\"method\":\"esp_cockpit.schema.list\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"limit\":2}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"nextCursor\":\"3:2\""));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"s2\",\"method\":\"esp_cockpit.schema.list\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"limit\":2,\"cursor\":\"2:2\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32009"));

    /* Read write-only attribute: returns version only (no value). */
    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"r1\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"secret\"}}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"version\":\"sv1\""));
    TEST_ASSERT_NULL(strstr(buf, "\"value\""));

    /* FI-04: callback violates write-only -> intercepted as -32000 with no value leaked. */
    s_violate_write_only = true;
    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"r2\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"secret\"}}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32000"));
    TEST_ASSERT_NULL(strstr(buf, "1234"));
    s_violate_write_only = false;

    /* Write: strict int rejects 42.0; valid write succeeds; stale version conflicts (-32003). */
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"w1\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"setpoint\"},\"value\":42.0,\"expectedVersion\":\"v1\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32602"));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"w2\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"setpoint\"},\"value\":55,\"expectedVersion\":\"v1\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"version\":\"v2\""));
    TEST_ASSERT_EQUAL_INT32(55, s_setpoint);

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"w3\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"setpoint\"},\"value\":60,\"expectedVersion\":\"stale\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32003"));

    /* Sync invoke & app error range mapping. */
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"i1\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"commandId\":\"double_val\",\"arguments\":{\"x\":7}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"result\":14"));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"i2\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"commandId\":\"double_val\",\"arguments\":{\"x\":99}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"code\":15"));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"i3\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"commandId\":\"double_val\",\"arguments\":{\"x\":88}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32000"));

    /* Async Operation lifecycle: total==0 -> progress:null, complete, timeout, ABA check. */
    cockpit_osal_host_set_mock_time_us(true, 1000000);
    s_async_mode = true;
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"i4\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"commandId\":\"double_val\",\"arguments\":{}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"accepted\""));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_set_progress(s_last_op, 0u, 0u));

    char get_req[128];
    (void)snprintf(get_req, sizeof(get_req),
        "{\"jsonrpc\":\"2.0\",\"id\":\"o1\",\"method\":\"esp_cockpit.operation.get\",\"params\":{\"operationId\":\"%u-%u\"}}",
        (unsigned)s_last_op.slot, (unsigned)s_last_op.generation);
    run_rpc(h, false, true, NULL, get_req, &resp, buf, sizeof(buf));
    TEST_ASSERT_FALSE(resp.renew_session_idle);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"running\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"progress\":null"));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_operation_set_progress(s_last_op, 5u, 4u));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_set_progress(s_last_op, 2u, 4u));
    esp_cockpit_value_t ok_res = { .type = ESP_COCKPIT_VALUE_INT32, .as = { .int32 = 10 } };
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_complete(s_last_op, &ok_res));
    run_rpc(h, false, true, NULL, get_req, &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"succeeded\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"result\":10"));

    /* Reap after retention period invalidates old handle (prevents ABA). */
    cockpit_osal_host_advance_time_us(15LL * 1000000LL);
    cockpit_op_reap_and_check_timeouts(h, cockpit_time_us());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_operation_complete(s_last_op, &ok_res));

    /* Custom <app_namespace>.<method>: 0-arg omitted params and parameterized call. */
    s_async_mode = false;
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"m1\",\"method\":\"com.acme.rpc.ping\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_TRUE(resp.renew_session_idle);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"result\":0"));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"sg1\",\"method\":\"esp_cockpit.auth.session.get\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_FALSE(resp.renew_session_idle);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"authenticated\":true"));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"rd_ok\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"secret\"}}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_TRUE(resp.renew_session_idle);

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"nf1\",\"method\":\"esp_cockpit.does_not_exist\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(200u, resp.http_status);
    TEST_ASSERT_FALSE(resp.renew_session_idle);
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32601"));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"m2\",\"method\":\"com.acme.rpc.scale\",\"params\":{\"x\":12}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"result\":24"));

    /* Operation abort(), fail(), and timeout (-32011). */
    s_async_mode = true;
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"oa\",\"method\":\"com.acme.rpc.ping\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"accepted\""));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_abort(s_last_op));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_operation_abort(s_last_op));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"of\",\"method\":\"com.acme.rpc.ping\"}",
            &resp, buf, sizeof(buf));
    esp_cockpit_callback_error_t fail_err = {
        .code = 12,
        .message = { .data = "boom", .length = 4u },
        .message_buffer = NULL,
        .message_capacity = 0u,
    };
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_fail(s_last_op, &fail_err));
    (void)snprintf(get_req, sizeof(get_req),
        "{\"jsonrpc\":\"2.0\",\"id\":\"ofg\",\"method\":\"esp_cockpit.operation.get\",\"params\":{\"operationId\":\"%u-%u\"}}",
        (unsigned)s_last_op.slot, (unsigned)s_last_op.generation);
    run_rpc(h, false, true, NULL, get_req, &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"failed\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"code\":12"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"message\":\"boom\""));

    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"ot\",\"method\":\"com.acme.rpc.ping\"}",
            &resp, buf, sizeof(buf));
    (void)snprintf(get_req, sizeof(get_req),
        "{\"jsonrpc\":\"2.0\",\"id\":\"otg\",\"method\":\"esp_cockpit.operation.get\",\"params\":{\"operationId\":\"%u-%u\"}}",
        (unsigned)s_last_op.slot, (unsigned)s_last_op.generation);
    cockpit_osal_host_advance_time_us(6LL * 1000000LL); /* > max_operation_duration_ms (5000 ms) */
    run_rpc(h, false, true, NULL, get_req, &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"failed\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32011"));

    /* audit.list ascending pagination: exact limit yields nextStartSeq: null; more items yields cursor. */
    mock_store_t ms;
    mock_store_init(&ms);
    cockpit_store_ops_t sops = mock_store_ops(&ms);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_store_ops(h, &sops));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_init(&h->audit_ctx, &h->store, 8u));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&h->audit_ctx, ESP_COCKPIT_AUDIT_INIT, true, false, 0, 1000000));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&h->audit_ctx, ESP_COCKPIT_AUDIT_LOGIN_SUCCESS, true, false, 0, 2000000));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&h->audit_ctx, ESP_COCKPIT_AUDIT_CERT_ROTATED, true, false, 0, 3000000));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"a1\",\"method\":\"esp_cockpit.audit.list\",\"params\":{\"limit\":2}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"nextStartSeq\":\"3\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"recordSeq\":\"1\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"recordSeq\":\"2\""));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"a2\",\"method\":\"esp_cockpit.audit.list\",\"params\":{\"startSeq\":\"2\",\"limit\":2}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"nextStartSeq\":null"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"recordSeq\":\"2\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"recordSeq\":\"3\""));

    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"a3\",\"method\":\"esp_cockpit.audit.list\",\"params\":{\"startSeq\":\"bad\",\"limit\":2}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32602"));

    /* auth.password.change & auth.logout Step 5 + handoff + zeroization tests. */
    h->admin_initialized = true;
    /* Invalid params (missing newPassword) -> -32602. */
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"pc1\",\"method\":\"esp_cockpit.auth.password.change\",\"params\":{\"currentPassword\":\"123456789012\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32602"));

    /* Weak newPassword -> -32602 weak_password. */
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"pc2\",\"method\":\"esp_cockpit.auth.password.change\",\"params\":{\"currentPassword\":\"123456789012\",\"newPassword\":\"password123456\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "weak_password"));

    /* Weak currentPassword MUST be allowed with strong newPassword -> 202 handoff. */
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"pc3\",\"method\":\"esp_cockpit.auth.password.change\",\"params\":{\"currentPassword\":\"  123456789012  \",\"newPassword\":\"  StrongNewPass#42  \"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(202u, resp.http_status);
    TEST_ASSERT_EQUAL(COCKPIT_KDF_PW_CHANGE, resp.kdf_kind);
    TEST_ASSERT_EQUAL_STRING("pc3", resp.kdf_req_id);
    TEST_ASSERT_EQUAL_STRING("123456789012", resp.kdf_pw_primary);
    TEST_ASSERT_EQUAL_STRING("StrongNewPass#42", resp.kdf_pw_secondary);
    cockpit_rpc_resp_clear_secrets(&resp);
    TEST_ASSERT_EQUAL(COCKPIT_KDF_NONE, resp.kdf_kind);
    TEST_ASSERT_EQUAL_size_t(0u, resp.kdf_pw_primary_len);
    TEST_ASSERT_EQUAL_size_t(0u, resp.kdf_pw_secondary_len);
    TEST_ASSERT_EQUAL_UINT8(0u, (uint8_t)resp.kdf_pw_primary[0]);
    TEST_ASSERT_EQUAL_UINT8(0u, (uint8_t)resp.kdf_pw_secondary[0]);

    /* auth.logout requires CSRF (checked below) and sets clear_session_cookie + revoke_caller_ws. */
    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"lo0\",\"method\":\"esp_cockpit.auth.logout\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(403u, resp.http_status);

    char sid[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
    char csrf[COCKPIT_CSRF_HEX_LEN + 1u] = {0};
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&h->session_mgr, cockpit_time_us(), sid, csrf, NULL, NULL));
    cockpit_rpc_req_ctx_t lreq = {
        .is_ws = false,
        .http_method = "POST",
        .origin_hdr = "https://esp-rpc.local",
        .content_type_hdr = "application/json; charset=utf-8",
        .csrf_hdr = csrf,
        .has_valid_session = true,
        .session_id_hex = sid,
        .session_csrf_token = csrf,
        .body = "{\"jsonrpc\":\"2.0\",\"id\":\"lo1\",\"method\":\"esp_cockpit.auth.logout\"}",
        .body_len = strlen("{\"jsonrpc\":\"2.0\",\"id\":\"lo1\",\"method\":\"esp_cockpit.auth.logout\"}"),
    };
    memset(&resp, 0, sizeof(resp));
    resp.json_body = buf;
    resp.json_body_cap = sizeof(buf);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_rpc_process_request(h, &lreq, &resp));
    TEST_ASSERT_EQUAL_UINT16(200u, resp.http_status);
    TEST_ASSERT_FALSE(resp.renew_session_idle);
    TEST_ASSERT_TRUE(resp.clear_session_cookie);
    TEST_ASSERT_TRUE(resp.revoke_caller_ws);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"loggedOut\":true"));
    TEST_ASSERT_FALSE(cockpit_session_validate(&h->session_mgr, sid, COCKPIT_SESSION_HEX_LEN, false, cockpit_time_us(), NULL));

    /* FI-04: arm real fault-injection hook on write-only read -> -32000 with no leak. */
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK, true);
    run_rpc(h, false, true, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"r2fi\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"attributeId\":\"secret\"}}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32000"));
    TEST_ASSERT_NULL(strstr(buf, "1234"));
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK, false);

    /* Bounded callback error message slice (non-NUL-terminated). */
    s_async_mode = false;
    run_rpc(h, false, true, k_valid_csrf,
            "{\"jsonrpc\":\"2.0\",\"id\":\"i_slice\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"0\",\"clusterId\":\"demo\",\"commandId\":\"double_val\",\"arguments\":{\"x\":77}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"message\":\"short\""));
    TEST_ASSERT_NULL(strstr(buf, "TRAILING_GARBAGE"));

    /* KDF req_id preserves escaped quotes cleanly without truncation. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_security_flags(h, true, false, true, false));
    run_rpc(h, false, false, NULL,
            "{\"jsonrpc\":\"2.0\",\"id\":\"a\\\"b\\\\c\",\"method\":\"esp_cockpit.auth.login\",\"params\":{\"password\":\"CorrectHorseBattery\"}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(202u, resp.http_status);
    TEST_ASSERT_EQUAL_INT(COCKPIT_KDF_LOGIN, resp.kdf_kind);
    TEST_ASSERT_NOT_NULL(resp.kdf_req_id);
    TEST_ASSERT_EQUAL_STRING("a\"b\\c", resp.kdf_req_id);
    cockpit_rpc_resp_clear_secrets(&resp);
    TEST_ASSERT_NULL(resp.kdf_req_id);

    /* Strict JSON rejects >1024 tokens and non-finite overflow numbers. */
    char many_toks[4096];
    size_t pos = 0u;
    many_toks[pos++] = '[';
    for (int i = 0; i < 1100 && pos + 4u < sizeof(many_toks); i++) {
        if (i > 0) many_toks[pos++] = ',';
        many_toks[pos++] = '1';
    }
    many_toks[pos++] = ']';
    many_toks[pos] = '\0';
    cJSON *parsed = NULL;
    TEST_ASSERT_NOT_EQUAL(ESP_OK, cockpit_json_parse_strict(h->json_scan, many_toks, pos, &parsed));
    TEST_ASSERT_NULL(parsed);
    const char *huge_num = "{\"jsonrpc\":\"2.0\",\"id\":\"n1\",\"method\":\"x\",\"params\":{\"v\":1e400}}";
    TEST_ASSERT_NOT_EQUAL(ESP_OK, cockpit_json_parse_strict(h->json_scan, huge_num, strlen(huge_num), &parsed));
    TEST_ASSERT_NULL(parsed);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

static void test_emit_error_clamps_small_buffer_and_content_type(void)
{
    esp_cockpit_handle_t h = make_inst();
    char small_buf[32];
    cockpit_rpc_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    resp.json_body = small_buf;
    resp.json_body_cap = sizeof(small_buf);
    cockpit_rpc_req_ctx_t req = {
        .is_ws = false,
        .http_method = "POST",
        .origin_hdr = "https://cockpit-rpc.local",
        .content_type_hdr = "application/json",
        .body = "{bad",
        .body_len = 4u,
    };
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_rpc_process_request(h, &req, &resp));
    TEST_ASSERT_LESS_THAN_size_t(sizeof(small_buf), resp.json_body_len);
    TEST_ASSERT_EQUAL_CHAR('\0', small_buf[resp.json_body_len]);

    TEST_ASSERT_TRUE(cockpit_rpc_content_type_is_json("application/json"));
    TEST_ASSERT_TRUE(cockpit_rpc_content_type_is_json("application/json; charset=utf-8"));
    TEST_ASSERT_FALSE(cockpit_rpc_content_type_is_json("application/json;"));
    TEST_ASSERT_FALSE(cockpit_rpc_content_type_is_json("application/json;   "));
    TEST_ASSERT_FALSE(cockpit_rpc_content_type_is_json("application/json; charset=iso-8859-1"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_json_strict_scanner);
    RUN_TEST(test_pipeline_origin_auth_csrf_and_notif);
    RUN_TEST(test_schema_read_write_fi04_and_operations);
    RUN_TEST(test_emit_error_clamps_small_buffer_and_content_type);
    return UNITY_END();
}
