#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "esp_cockpit_test_fi.h"
#include "mock_store.h"
#include "rpc/esp_cockpit_rpc_dispatch.h"
#include "sub/esp_cockpit_sub.h"

static const uint8_t k_ca_pem[] = "-----BEGIN CERTIFICATE-----\nTEST\n-----END CERTIFICATE-----\n";
static const char k_csrf[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static int32_t s_temp = 20;
static const char *s_temp_ver = "v1";
static uint32_t s_fault_events = 0u;
static esp_cockpit_refresh_fault_info_t s_last_fault;

typedef struct {
    int count;
    char last_json[1024];
    bool last_terminated;
} emit_capture_t;

static bool capture_emit(
    void *ctx,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *json_payload,
    size_t json_len,
    bool is_terminated)
{
    (void)sub_slot;
    (void)sub_gen;
    (void)conn_slot;
    (void)conn_gen;
    emit_capture_t *cap = (emit_capture_t *)ctx;
    cap->count++;
    cap->last_terminated = is_terminated;
    const size_t n = (json_len < sizeof(cap->last_json) - 1u) ? json_len : (sizeof(cap->last_json) - 1u);
    memcpy(cap->last_json, json_payload, n);
    cap->last_json[n] = '\0';
    return true;
}

static esp_cockpit_callback_status_t env_read(
    const char *attr_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)version_only;
    (void)error;
    (void)user_ctx;
    if (strcmp(attr_id, "temp") == 0) {
        out->has_value = true;
        out->value.type = ESP_COCKPIT_VALUE_INT32;
        out->value.as.int32 = s_temp;
        out->version.data = s_temp_ver;
        out->version.length = strlen(s_temp_ver);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attr_id, "pin") == 0) {
        out->has_value = false;
        out->version.data = "p1";
        out->version.length = 2u;
        return ESP_COCKPIT_CALLBACK_OK;
    }
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t env_write(
    const char *attr_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)attr_id;
    (void)value;
    (void)expected_version;
    (void)error;
    (void)user_ctx;
    out->version.data = "p2";
    out->version.length = 2u;
    return ESP_COCKPIT_CALLBACK_OK;
}

static const esp_cockpit_attribute_descriptor_t k_env_attrs[] = {
    ESP_COCKPIT_ATTR_INT32("temp", ESP_COCKPIT_ACCESS_READ, -40, 125, "C", "Temperature"),
    ESP_COCKPIT_ATTR_INT32("pin", ESP_COCKPIT_ACCESS_WRITE, 0, 9999, "", "Write-only PIN"),
};

static const esp_cockpit_cluster_descriptor_t k_env_clusters[] = {
    {
        .endpoint_id = "0",
        .cluster_id = "env",
        .endpoint_label = "Environment",
        .cluster_label = "Sensors",
        .schema_version = 1u,
        .attributes = k_env_attrs,
        .attribute_count = 2u,
        .commands = NULL,
        .command_count = 0u,
        .read = env_read,
        .write = env_write,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_app_descriptor_t k_env_app = {
    .namespace_id = "com.acme.subtest",
    .clusters = k_env_clusters,
    .cluster_count = 1u,
    .methods = NULL,
    .method_count = 0u,
    .capabilities = NULL,
    .capability_count = 0u,
    .app_error_first = 0,
    .app_error_last = 0,
};

static void on_event(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *evt,
    void *user_ctx)
{
    (void)handle;
    (void)user_ctx;
    if (evt->event_id == ESP_COCKPIT_EVENT_REFRESH_FAULT) {
        s_fault_events++;
        s_last_fault = evt->data.refresh_fault;
    }
}

static void test_fault_hook(void *ctx, const esp_cockpit_refresh_fault_info_t *fault)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)ctx;
    esp_cockpit_event_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = ESP_COCKPIT_EVENT_REFRESH_FAULT;
    ev.data.refresh_fault = *fault;
    cockpit_transport_dispatch_event(inst, &ev);
}

static esp_cockpit_handle_t make_running_instance(mock_store_t *ms)
{
    mock_store_init(ms);
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "cockpit-sub.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca_pem;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca_pem);
    cfg.limits.max_updates_per_second_per_subscription = 2u; /* 500 ms interval */
    cfg.limits.max_pending_notification_bytes_per_subscription = 128u;
    cfg.limits.max_pending_notification_bytes_per_connection = 256u;
    cfg.limits.max_pending_notification_bytes_per_instance = 512u;

    esp_cockpit_handle_t inst = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &k_env_app, &inst));
    inst->store = mock_store_ops(ms);
    inst->has_store = true;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_register_event_handler(inst, on_event, NULL));
    cockpit_sub_set_hooks(inst, NULL, test_fault_hook, inst);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_READY));
    return inst;
}

static esp_err_t send_ws_rpc(
    esp_cockpit_handle_t inst,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *body,
    cockpit_rpc_resp_t *resp,
    char *buf,
    size_t buf_cap)
{
    memset(resp, 0, sizeof(*resp));
    resp->json_body = buf;
    resp->json_body_cap = buf_cap;
    cockpit_rpc_req_ctx_t req = {
        .is_ws = true,
        .conn_slot = conn_slot,
        .conn_gen = conn_gen,
        .has_valid_session = true,
        .session_csrf_token = k_csrf,
        .body = body,
        .body_len = strlen(body),
    };
    return cockpit_rpc_process_request(inst, &req, resp);
}

static void fi01_mutate_cb(esp_cockpit_fi_hook_t hook, int sub_op, void *ctx, void *user_ctx)
{
    (void)hook;
    (void)sub_op;
    (void)user_ctx;
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)ctx;
    s_temp = 77;
    s_temp_ver = "v2";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
}

void setUp(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
    s_temp = 20;
    s_temp_ver = "v1";
    s_fault_events = 0u;
    memset(&s_last_fault, 0, sizeof(s_last_fault));
}

void tearDown(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
}

static void test_attribute_changed_validation_and_fi03_fault(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "missing", 7u));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "pin", 3u));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));

    /* FI-03: wakeup failure latches refresh fault and blocks new subscriptions with -32010. */
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_REFRESH_SIGNAL_FAILED, true);
    TEST_ASSERT_EQUAL(ESP_FAIL, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    TEST_ASSERT_TRUE(inst->refresh_fault.faulted);
    esp_cockpit_refresh_fault_info_t finfo;
    memset(&finfo, 0, sizeof(finfo));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_get_refresh_fault(inst, &finfo));
    TEST_ASSERT_TRUE(finfo.faulted);
    TEST_ASSERT_EQUAL_UINT32(1u, s_fault_events);

    /* Subscription terminated formatter produces valid JSON-RPC notification. */
    size_t tlen = 0u;
    char *tjson = cockpit_sub_format_terminated(inst, 2u, 9u, "resource_limit", &tlen);
    TEST_ASSERT_NOT_NULL(tjson);
    TEST_ASSERT_GREATER_THAN_size_t(0u, tlen);
    cJSON *troot = cJSON_Parse(tjson);
    TEST_ASSERT_NOT_NULL(troot);
    TEST_ASSERT_EQUAL_STRING("esp_cockpit.subscription.terminated",
                             cJSON_GetObjectItem(troot, "method")->valuestring);
    TEST_ASSERT_EQUAL_STRING("resource_limit",
                             cJSON_GetObjectItem(cJSON_GetObjectItem(troot, "params"), "reason")->valuestring);
    cJSON_Delete(troot);
    cockpit_free(tjson);

    char out[1024];
    cockpit_rpc_resp_t resp;
    cockpit_sub_register_conn(inst, 0u, 1u);
    const char *sub_req =
        "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}";
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u, sub_req, &resp, out, sizeof(out)));
    cJSON *root = cJSON_Parse(out);
    TEST_ASSERT_NOT_NULL(root);
    cJSON *err = cJSON_GetObjectItem(root, "error");
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_EQUAL_INT(-32010, cJSON_GetObjectItem(err, "code")->valueint);
    cJSON_Delete(root);
    cockpit_free(resp.followup_json);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_subscribe_unsubscribe_errors_and_happy_path(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    char out[1024];
    cockpit_rpc_resp_t resp;
    cockpit_sub_register_conn(inst, 0u, 1u);

    /* Unknown path -> -32004. */
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u,
        "{\"jsonrpc\":\"2.0\",\"id\":\"e1\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"nope\"}}]}}",
        &resp, out, sizeof(out)));
    cJSON *root = cJSON_Parse(out);
    TEST_ASSERT_EQUAL_INT(-32004, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);

    /* Write-only path -> -32002. */
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u,
        "{\"jsonrpc\":\"2.0\",\"id\":\"e2\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"pin\"}}]}}",
        &resp, out, sizeof(out)));
    root = cJSON_Parse(out);
    TEST_ASSERT_EQUAL_INT(-32002, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);

    /* Duplicate path -> -32602. */
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u,
        "{\"jsonrpc\":\"2.0\",\"id\":\"e3\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}},"
        "{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}",
        &resp, out, sizeof(out)));
    root = cJSON_Parse(out);
    TEST_ASSERT_EQUAL_INT(-32602, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);

    /* Happy path subscribe. */
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u,
        "{\"jsonrpc\":\"2.0\",\"id\":\"ok1\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}",
        &resp, out, sizeof(out)));
    TEST_ASSERT_NULL(resp.followup_json);
    root = cJSON_Parse(out);
    cJSON *res = cJSON_GetObjectItem(root, "result");
    TEST_ASSERT_NOT_NULL(res);
    const char *sub_id = cJSON_GetObjectItem(res, "subscriptionId")->valuestring;
    TEST_ASSERT_NOT_NULL(sub_id);
    cJSON *item0 = cJSON_GetArrayItem(cJSON_GetObjectItem(res, "items"), 0);
    TEST_ASSERT_EQUAL_STRING("0", cJSON_GetObjectItem(item0, "sequence")->valuestring);
    TEST_ASSERT_EQUAL_INT(20, cJSON_GetObjectItem(item0, "value")->valueint);

    char unsub[256];
    (void)snprintf(unsub, sizeof(unsub),
        "{\"jsonrpc\":\"2.0\",\"id\":\"u1\",\"method\":\"esp_cockpit.unsubscribe\","
        "\"params\":{\"subscriptionId\":\"%s\"}}", sub_id);
    cJSON_Delete(root);

    /* First unsubscribe removes, second is idempotent false. */
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u, unsub, &resp, out, sizeof(out)));
    root = cJSON_Parse(out);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "removed")));
    cJSON_Delete(root);

    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u, unsub, &resp, out, sizeof(out)));
    root = cJSON_Parse(out);
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "removed")));
    cJSON_Delete(root);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_fi01_snapshot_race_barrier_preserves_other_subscriber(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    char out[1024];
    cockpit_rpc_resp_t resp;

    const char *sub_req =
        "{\"jsonrpc\":\"2.0\",\"id\":\"s\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}";

    /* Pre-existing subscriber on conn 0. */
    cockpit_sub_register_conn(inst, 0u, 1u);
    cockpit_sub_register_conn(inst, 1u, 2u);
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u, sub_req, &resp, out, sizeof(out)));
    TEST_ASSERT_NULL(resp.followup_json);

    /* Arm FI-01 so conn 1's subscribe sees a concurrent attribute_changed(). */
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, true);
    esp_cockpit_test_fi_set_callback(ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE, fi01_mutate_cb, NULL);

    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 1u, 2u, sub_req, &resp, out, sizeof(out)));
    cJSON *root = cJSON_Parse(out);
    cJSON *item0 = cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "items"), 0);
    TEST_ASSERT_EQUAL_STRING("0", cJSON_GetObjectItem(item0, "sequence")->valuestring);
    cJSON_Delete(root);

    /* Follow-up report MUST contain latest value 77 with incremented sequence. */
    TEST_ASSERT_NOT_NULL(resp.followup_json);
    cJSON *froot = cJSON_Parse(resp.followup_json);
    TEST_ASSERT_NOT_NULL(froot);
    TEST_ASSERT_EQUAL_STRING("esp_cockpit.subscription.report",
                             cJSON_GetObjectItem(froot, "method")->valuestring);
    cJSON *u0 = cJSON_GetArrayItem(
        cJSON_GetObjectItem(cJSON_GetObjectItem(froot, "params"), "updates"), 0);
    TEST_ASSERT_EQUAL_INT(77, cJSON_GetObjectItem(u0, "value")->valueint);
    TEST_ASSERT_EQUAL_STRING("1", cJSON_GetObjectItem(u0, "sequence")->valuestring);
    cJSON_Delete(froot);
    cockpit_free(resp.followup_json);

    /* Global dirty bit must NOT have been cleared: conn 0 still gets refreshed! */
    emit_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    uint32_t wait_ms = 0u;
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_FALSE(cap.last_terminated);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, "\"value\":77"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_fi02_provisional_budget_and_p01_sub_gen_accounting(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    char out[1024];
    cockpit_rpc_resp_t resp;
    const char *sub_req =
        "{\"jsonrpc\":\"2.0\",\"id\":\"b\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}";

    /* FI-02 on provisional subscribe returns -32005 and leaves zero active subs. */
    cockpit_sub_register_conn(inst, 0u, 1u);
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, true);
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u, sub_req, &resp, out, sizeof(out)));
    cJSON *root = cJSON_Parse(out);
    TEST_ASSERT_EQUAL_INT(-32005, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);
    TEST_ASSERT_NULL(resp.followup_json);
    TEST_ASSERT_EQUAL_UINT32(0u, inst->sub_ctx.active_sub_count);
    esp_cockpit_test_fi_arm(ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED, false);

    /* P0-1 sub_gen anti-underflow across unsubscribe + slot reuse. */
    char *rjson = NULL;
    size_t rlen = 0u;
    uint32_t slot_a = 99u, slot_b = 99u;
    uint64_t gen_a = 0u, gen_b = 0u;
    const char *eids[1] = { "0" };
    const char *cids[1] = { "env" };
    const char *aids[1] = { "temp" };

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, &slot_a, &gen_a));
    cockpit_free(rjson);

    bool terminated = false;
    TEST_ASSERT_TRUE(cockpit_sub_charge_notify(inst, slot_a, gen_a, 0u, 1u, 100u, &terminated));
    TEST_ASSERT_FALSE(terminated);

    /* Unsubscribe A, reuse slot for B. */
    char sub_id_a[48];
    (void)snprintf(sub_id_a, sizeof(sub_id_a), "%u-%llu", (unsigned)slot_a, (unsigned long long)gen_a);
    bool removed = false;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_unsubscribe(inst, 0u, 1u, sub_id_a, strlen(sub_id_a), &removed));
    TEST_ASSERT_TRUE(removed);

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r2", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, &slot_b, &gen_b));
    cockpit_free(rjson);
    TEST_ASSERT_EQUAL_UINT32(slot_a, slot_b);
    TEST_ASSERT_NOT_EQUAL(gen_a, gen_b);

    TEST_ASSERT_TRUE(cockpit_sub_charge_notify(inst, slot_b, gen_b, 0u, 1u, 50u, &terminated));
    /* Stale refund with old gen_a MUST NOT decrement B's pending_bytes. */
    cockpit_sub_refund_notify(inst, slot_a, gen_a, 0u, 1u, 100u);
    TEST_ASSERT_EQUAL_size_t(50u, inst->sub_ctx.subs[slot_b].pending_bytes);
    TEST_ASSERT_EQUAL_size_t(50u, inst->sub_ctx.conns[0].pending_bytes);
    TEST_ASSERT_EQUAL_size_t(50u, inst->sub_ctx.inst_pending_bytes);

    /* Active subscription exceeding per-sub budget (128 B) terminates cleanly. */
    TEST_ASSERT_FALSE(cockpit_sub_charge_notify(inst, slot_b, gen_b, 0u, 1u, 100u, &terminated));
    TEST_ASSERT_TRUE(terminated);
    TEST_ASSERT_EQUAL_UINT32(0u, inst->sub_ctx.active_sub_count);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_rate_limited_burst_trailing_flush(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    char *rjson = NULL;
    size_t rlen = 0u;
    const char *eids[1] = { "0" };
    const char *cids[1] = { "env" };
    const char *aids[1] = { "temp" };
    cockpit_sub_register_conn(inst, 0u, 1u);

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, NULL, NULL));
    cockpit_free(rjson);

    emit_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    uint32_t wait_ms = 0u;

    /* First change at t=1.0 s emits immediately. */
    s_temp = 21;
    s_temp_ver = "v2";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, "\"value\":21"));

    /* Burst at t=1.1 s is rate-limited (2 Hz => 500 ms gap). */
    s_temp = 22;
    s_temp_ver = "v3";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    s_temp = 30;
    s_temp_ver = "v4";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    (void)cockpit_sub_step_refresh(inst, 1100000, capture_emit, &cap, &wait_ms);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_GREATER_THAN_UINT32(0u, wait_ms);

    /* Advancing past 1.5 s flushes the coalesced trailing value 30. */
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1500000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(2, cap.count);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, "\"value\":30"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_step2_round_robin_fairness(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    char *rjson = NULL;
    size_t rlen = 0u;
    const char *eids[1] = { "0" };
    const char *cids[1] = { "env" };
    const char *aids[1] = { "temp" };
    uint32_t slot0 = 0u, slot1 = 0u;
    uint64_t gen0 = 0u, gen1 = 0u;
    cockpit_sub_register_conn(inst, 0u, 1u);

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, &slot0, &gen0));
    cockpit_free(rjson);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r2", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, &slot1, &gen1));
    cockpit_free(rjson);
    TEST_ASSERT_EQUAL_UINT32(0u, slot0);
    TEST_ASSERT_EQUAL_UINT32(1u, slot1);

    char id0[48], id1[48];
    (void)snprintf(id0, sizeof(id0), "\"subscriptionId\":\"%u-%llu\"", (unsigned)slot0, (unsigned long long)gen0);
    (void)snprintf(id1, sizeof(id1), "\"subscriptionId\":\"%u-%llu\"", (unsigned)slot1, (unsigned long long)gen1);

    emit_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    uint32_t wait_ms = 0u;

    /* At t=1.0 s both subs become pending; sub 0 emits first and cursor advances to sub 1. */
    s_temp = 31;
    s_temp_ver = "v2";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, id0));

    /* At t=1.5 s both sub 0 and sub 1 are eligible again; round-robin must serve sub 1. */
    s_temp = 32;
    s_temp_ver = "v3";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1500000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(2, cap.count);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, id1));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_reset_runtime_refresh_fault_persistence(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);

    inst->refresh_fault.faulted = true;
    inst->refresh_fault.reason = ESP_COCKPIT_REFRESH_FAULT_INTERNAL_INVARIANT;
    inst->refresh_fault.internal_code = -1;

    /* stop()-equivalent reset must preserve refresh_fault. */
    cockpit_sub_reset_runtime(inst, false);
    TEST_ASSERT_TRUE(inst->refresh_fault.faulted);
    TEST_ASSERT_EQUAL(ESP_COCKPIT_REFRESH_FAULT_INTERNAL_INVARIANT, inst->refresh_fault.reason);

    /* start()-equivalent reset must clear refresh_fault. */
    cockpit_sub_reset_runtime(inst, true);
    TEST_ASSERT_FALSE(inst->refresh_fault.faulted);
    TEST_ASSERT_EQUAL(ESP_COCKPIT_REFRESH_FAULT_NONE, inst->refresh_fault.reason);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_stale_conn_gen_rejected_and_does_not_clobber_live_conn(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    const char *eids[1] = { "0" };
    const char *cids[1] = { "env" };
    const char *aids[1] = { "temp" };
    char *rjson = NULL;
    size_t rlen = 0u;

    /* Closed/unregistered slot must be rejected instead of resurrected. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "stale1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, inst->sub_ctx.active_sub_count);
    TEST_ASSERT_FALSE(inst->sub_ctx.conns[0].active);

    /* Register live connection (slot=0, gen=2) and subscribe; stale gen=1 must not clobber it. */
    cockpit_sub_register_conn(inst, 0u, 2u);
    uint32_t slot = 99u;
    uint64_t gen = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 2u, "live1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, &slot, &gen));
    cockpit_free(rjson);
    TEST_ASSERT_EQUAL_UINT32(1u, inst->sub_ctx.active_sub_count);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "stale2", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, NULL, NULL));
    TEST_ASSERT_TRUE(inst->sub_ctx.conns[0].active);
    TEST_ASSERT_EQUAL_UINT64(2u, inst->sub_ctx.conns[0].conn_gen);
    TEST_ASSERT_EQUAL_UINT32(1u, inst->sub_ctx.conns[0].sub_count);

    /* RPC layer suppresses response when subscribe hits stale conn_gen. */
    char out[1024];
    cockpit_rpc_resp_t resp;
    TEST_ASSERT_EQUAL(ESP_OK, send_ws_rpc(inst, 0u, 1u,
        "{\"jsonrpc\":\"2.0\",\"id\":\"s\",\"method\":\"esp_cockpit.subscribe\","
        "\"params\":{\"items\":[{\"path\":{\"endpointId\":\"0\",\"clusterId\":\"env\",\"attributeId\":\"temp\"}}]}}",
        &resp, out, sizeof(out)));
    TEST_ASSERT_TRUE(resp.suppress_response);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static void test_oversized_report_terminates_subscription_resource_limit(void)
{
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_running_instance(&ms);
    const char *eids[1] = { "0" };
    const char *cids[1] = { "env" };
    const char *aids[1] = { "temp" };
    char *rjson = NULL;
    size_t rlen = 0u;

    cockpit_sub_register_conn(inst, 0u, 1u);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r1", eids, cids, aids, 1u, &rjson, &rlen, NULL, NULL, NULL, NULL));
    cockpit_free(rjson);

    /* Shrink max_response_bytes so the report exceeds the cap while terminated still fits. */
    inst->cfg.limits.max_response_bytes = 128u;
    s_temp = 99;
    s_temp_ver = "v_long_enough_to_overflow_report_limit";
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "env", 3u, "temp", 4u));

    emit_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    uint32_t wait_ms = 0u;
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_TRUE(cap.last_terminated);
    TEST_ASSERT_NOT_NULL(strstr(cap.last_json, "\"resource_limit\""));
    TEST_ASSERT_EQUAL_UINT32(0u, inst->sub_ctx.active_sub_count);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

static esp_cockpit_callback_status_t dual_read(
    const char *attr_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)version_only;
    (void)error;
    (void)user_ctx;
    if (strcmp(attr_id, "a0") == 0 || strcmp(attr_id, "a1") == 0) {
        out->has_value = true;
        out->value.type = ESP_COCKPIT_VALUE_INT32;
        out->value.as.int32 = s_temp;
        out->version.data = s_temp_ver;
        out->version.length = strlen(s_temp_ver);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static void test_no_duplicate_sequence_on_interleaved_dirty_and_emit(void)
{
    static const esp_cockpit_attribute_descriptor_t k_dual_attrs[] = {
        ESP_COCKPIT_ATTR_INT32("a0", ESP_COCKPIT_ACCESS_READ, 0, 1000, "", "Attr 0"),
        ESP_COCKPIT_ATTR_INT32("a1", ESP_COCKPIT_ACCESS_READ, 0, 1000, "", "Attr 1"),
    };
    static const esp_cockpit_cluster_descriptor_t k_dual_clusters[] = {
        {
            .endpoint_id = "0",
            .cluster_id = "dual",
            .endpoint_label = "Dual",
            .cluster_label = "Dual",
            .schema_version = 1u,
            .attributes = k_dual_attrs,
            .attribute_count = 2u,
            .commands = NULL,
            .command_count = 0u,
            .read = dual_read,
            .write = NULL,
            .user_ctx = NULL,
        },
    };
    static const esp_cockpit_app_descriptor_t k_dual_app = {
        .namespace_id = "com.acme.subdup",
        .clusters = k_dual_clusters,
        .cluster_count = 1u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 0,
        .app_error_last = 0,
    };

    mock_store_t ms;
    mock_store_init(&ms);
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "cockpit-dup.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca_pem;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca_pem);
    cfg.limits.max_updates_per_second_per_subscription = 2u; /* 500 ms interval */

    esp_cockpit_handle_t inst = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &k_dual_app, &inst));
    inst->store = mock_store_ops(&ms);
    inst->has_store = true;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_READY));
    cockpit_sub_register_conn(inst, 0u, 1u);

    const char *eids[2] = { "0", "0" };
    const char *cids[2] = { "dual", "dual" };
    const char *aids[2] = { "a0", "a1" };
    char *rjson = NULL;
    size_t rlen = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_sub_handle_subscribe(
        inst, 0u, 1u, "r1", eids, cids, aids, 2u, &rjson, &rlen, NULL, NULL, NULL, NULL));
    cockpit_free(rjson);

    emit_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    uint32_t wait_ms = 0u;
    uint64_t last_seq[2] = { 0u, 0u };
    int emit_counts[2] = { 0, 0 };

    /* Helper macro validates strictly increasing sequence per attribute on every report. */
    #define VERIFY_STRICT_SEQ() do { \
        cJSON *root_ = cJSON_Parse(cap.last_json); \
        TEST_ASSERT_NOT_NULL(root_); \
        cJSON *u0_ = cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetObjectItem(root_, "params"), "updates"), 0); \
        TEST_ASSERT_NOT_NULL(u0_); \
        const char *aid_ = cJSON_GetObjectItem(cJSON_GetObjectItem(u0_, "path"), "attributeId")->valuestring; \
        uint64_t seq_ = (uint64_t)strtoull(cJSON_GetObjectItem(u0_, "sequence")->valuestring, NULL, 10); \
        int ai_ = (strcmp(aid_, "a0") == 0) ? 0 : 1; \
        TEST_ASSERT_GREATER_THAN_UINT64(last_seq[ai_], seq_); \
        last_seq[ai_] = seq_; \
        emit_counts[ai_]++; \
        cJSON_Delete(root_); \
    } while (0)

    /* Prime cursors: emit a0 (seq 1) then a1 (seq 1) so refresh_cursor=0, emit_attr_cursor=0. */
    s_temp = 1;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "dual", 4u, "a0", 2u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1000000, capture_emit, &cap, &wait_ms));
    VERIFY_STRICT_SEQ();

    s_temp = 2;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "dual", 4u, "a1", 2u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1500000, capture_emit, &cap, &wait_ms));
    VERIFY_STRICT_SEQ();

    /* Queue a0 pending (seq 2) while rate-limited; refresh_cursor advances to 1. */
    s_temp = 3;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "dual", 4u, "a0", 2u));
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 1600000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(2, cap.count);

    /* Interleave: mark a1 dirty (seq 2) and bump a0 again (seq 3) before Step 1 pops a0. */
    s_temp = 4;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "dual", 4u, "a1", 2u));
    s_temp = 5;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_attribute_changed(inst, "0", 1u, "dual", 4u, "a0", 2u));

    /* Step 1 pops a1 (leaving dirty[a0] set); Step 2 emits a0 at seq=3 and clears pending[a0]. */
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 2000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(3, cap.count);
    VERIFY_STRICT_SEQ();
    TEST_ASSERT_EQUAL_UINT64(3u, last_seq[0]);

    /* Step 1 pops stale dirty[a0] (still seq=3); must NOT re-emit a0 seq=3. */
    TEST_ASSERT_TRUE(cockpit_sub_step_refresh(inst, 2500000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(4, cap.count);
    VERIFY_STRICT_SEQ();
    TEST_ASSERT_EQUAL_UINT64(2u, last_seq[1]);

    /* No stray duplicate report should remain queued for a0. */
    TEST_ASSERT_FALSE(cockpit_sub_step_refresh(inst, 3000000, capture_emit, &cap, &wait_ms));
    TEST_ASSERT_EQUAL_INT(4, cap.count);
    TEST_ASSERT_EQUAL_INT(2, emit_counts[0]);
    TEST_ASSERT_EQUAL_INT(2, emit_counts[1]);

    #undef VERIFY_STRICT_SEQ

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(inst, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_attribute_changed_validation_and_fi03_fault);
    RUN_TEST(test_subscribe_unsubscribe_errors_and_happy_path);
    RUN_TEST(test_fi01_snapshot_race_barrier_preserves_other_subscriber);
    RUN_TEST(test_fi02_provisional_budget_and_p01_sub_gen_accounting);
    RUN_TEST(test_rate_limited_burst_trailing_flush);
    RUN_TEST(test_step2_round_robin_fairness);
    RUN_TEST(test_reset_runtime_refresh_fault_persistence);
    RUN_TEST(test_stale_conn_gen_rejected_and_does_not_clobber_live_conn);
    RUN_TEST(test_oversized_report_terminates_subscription_resource_limit);
    RUN_TEST(test_no_duplicate_sequence_on_interleaved_dirty_and_emit);
    return UNITY_END();
}
