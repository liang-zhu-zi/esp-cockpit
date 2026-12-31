#include "unity.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_cockpit.h"
#include "esp_cockpit_internal.h"
#include "rpc/esp_cockpit_rpc_dispatch.h"

void setUp(void) {}
void tearDown(void) {}

static int64_t s_i64 = -123456789012345LL;
static uint64_t s_u64 = 18446744073709551000ULL;
static uint64_t s_bm = 0x05ULL;
static uint8_t s_raw[16] = { 0x01, 0x02, 0x03, 0xFE, 0xFF };
static size_t s_raw_len = 5u;
static int32_t s_kp = 100;
static double s_ki = 0.25;
static esp_cockpit_operation_handle_t s_last_op;
static uint32_t s_ver = 1u;
static bool s_async_struct = false;

static const esp_cockpit_bitmap_bit_descriptor_t k_bm_bits[] = {
    { 0, "overtemp", "Over Temp" },
    { 2, "sensor_err", "Sensor Error" },
    { 7, "bus_fault", "Bus Fault" },
};

static const esp_cockpit_parameter_descriptor_t k_pid_fields[] = {
    ESP_COCKPIT_FIELD_INT32_STEP("kp", true, 0, 1000, 10, NULL, "Kp"),
    ESP_COCKPIT_FIELD_DOUBLE_EX("ki", true, 0.0, 10.0, 0.05, true, 2, NULL, "Ki"),
    ESP_COCKPIT_FIELD_RAW("tag", false, 16, "Tag"),
};

static const esp_cockpit_parameter_descriptor_t k_rule_elem =
    ESP_COCKPIT_ARG_STRUCT(NULL, true, k_pid_fields, 3u, "Rule");

static const esp_cockpit_parameter_descriptor_t k_int32_elem =
    ESP_COCKPIT_ARG_INT32_STEP(NULL, true, 0, 100, 5, "%", "Point");

static const esp_cockpit_attribute_descriptor_t k_dm_attrs[] = {
    ESP_COCKPIT_ATTR_INT32_STEP("pwm", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 1000, 50, "Hz", "PWM"),
    ESP_COCKPIT_ATTR_DOUBLE_EX("temp", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -40.0, 85.0, 0.5, true, 1, "C", "Temp"),
    ESP_COCKPIT_ATTR_INT64_STEP("energy", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, -9000000000000000000LL, 9000000000000000000LL, 1000LL, "Wh", "Energy"),
    ESP_COCKPIT_ATTR_UINT64_STEP("bytes", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0ULL, 18446744073709551600ULL, 10ULL, "B", "Bytes"),
    ESP_COCKPIT_ATTR_BITMAP("faults", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 8, 0x85ULL, k_bm_bits, 3u, "Faults"),
    ESP_COCKPIT_ATTR_RAW("frame", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 32, "Frame"),
    ESP_COCKPIT_ATTR_STRUCT("pid", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, k_pid_fields, 3u, "PID"),
    ESP_COCKPIT_ATTR_ARRAY("rules", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, &k_rule_elem, 0u, 4u, "Rules"),
    ESP_COCKPIT_ATTR_ARRAY("curve", ESP_COCKPIT_ACCESS_READ, &k_int32_elem, 1u, 4u, "Curve"),
};

static esp_cockpit_callback_status_t dm_read(
    const char *attr_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    (void)user_ctx;
    int n = snprintf(out->version_buffer, out->version_capacity, "v%u", (unsigned)s_ver);
    out->version.data = out->version_buffer;
    out->version.length = (size_t)n;
    if (version_only) {
        out->has_value = false;
        return ESP_COCKPIT_CALLBACK_OK;
    }
    out->has_value = true;
    if (strcmp(attr_id, "pwm") == 0) {
        out->value.type = ESP_COCKPIT_VALUE_INT32;
        out->value.as.int32 = 150;
    } else if (strcmp(attr_id, "temp") == 0) {
        out->value.type = ESP_COCKPIT_VALUE_DOUBLE;
        out->value.as.number = 23.5;
    } else if (strcmp(attr_id, "energy") == 0) {
        out->value.type = ESP_COCKPIT_VALUE_INT64;
        out->value.as.int64 = s_i64;
    } else if (strcmp(attr_id, "bytes") == 0) {
        out->value.type = ESP_COCKPIT_VALUE_UINT64;
        out->value.as.uint64 = s_u64;
    } else if (strcmp(attr_id, "faults") == 0) {
        out->value.type = ESP_COCKPIT_VALUE_BITMAP;
        out->value.as.bitmap = s_bm;
    } else if (strcmp(attr_id, "frame") == 0) {
        memcpy(out->raw_buffer, s_raw, s_raw_len);
        out->value.type = ESP_COCKPIT_VALUE_RAW;
        out->value.as.raw.data = out->raw_buffer;
        out->value.as.raw.length = s_raw_len;
    } else if (strcmp(attr_id, "pid") == 0) {
        esp_cockpit_struct_field_value_t *f = esp_cockpit_arena_alloc_fields(out->arena, 3u);
        if (f == NULL) return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        f[0].id = "kp"; f[0].present = true; f[0].value.type = ESP_COCKPIT_VALUE_INT32; f[0].value.as.int32 = s_kp;
        f[1].id = "ki"; f[1].present = true; f[1].value.type = ESP_COCKPIT_VALUE_DOUBLE; f[1].value.as.number = s_ki;
        f[2].id = "tag"; f[2].present = false; f[2].value.type = ESP_COCKPIT_VALUE_NULL;
        out->value.type = ESP_COCKPIT_VALUE_STRUCT;
        out->value.as.object.fields = f;
        out->value.as.object.field_count = 3u;
    } else if (strcmp(attr_id, "rules") == 0) {
        esp_cockpit_value_t *items = esp_cockpit_arena_alloc_items(out->arena, 1u);
        esp_cockpit_struct_field_value_t *f = esp_cockpit_arena_alloc_fields(out->arena, 3u);
        uint8_t *tag = esp_cockpit_arena_alloc_bytes(out->arena, 2u);
        if (items == NULL || f == NULL || tag == NULL) return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        tag[0] = 0xAA; tag[1] = 0xBB;
        f[0].id = "kp"; f[0].present = true; f[0].value.type = ESP_COCKPIT_VALUE_INT32; f[0].value.as.int32 = 20;
        f[1].id = "ki"; f[1].present = true; f[1].value.type = ESP_COCKPIT_VALUE_DOUBLE; f[1].value.as.number = 1.5;
        f[2].id = "tag"; f[2].present = true; f[2].value.type = ESP_COCKPIT_VALUE_RAW; f[2].value.as.raw.data = tag; f[2].value.as.raw.length = 2u;
        items[0].type = ESP_COCKPIT_VALUE_STRUCT;
        items[0].as.object.fields = f;
        items[0].as.object.field_count = 3u;
        out->value.type = ESP_COCKPIT_VALUE_ARRAY;
        out->value.as.array.items = items;
        out->value.as.array.item_count = 1u;
    } else if (strcmp(attr_id, "curve") == 0) {
        esp_cockpit_value_t *items = esp_cockpit_arena_alloc_items(out->arena, 2u);
        if (items == NULL) return ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT;
        items[0].type = ESP_COCKPIT_VALUE_INT32; items[0].as.int32 = 10;
        items[1].type = ESP_COCKPIT_VALUE_INT32; items[1].as.int32 = 50;
        out->value.type = ESP_COCKPIT_VALUE_ARRAY;
        out->value.as.array.items = items;
        out->value.as.array.item_count = 2u;
    } else {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }
    return ESP_COCKPIT_CALLBACK_OK;
}

static esp_cockpit_callback_status_t dm_write(
    const char *attr_id,
    const esp_cockpit_value_t *val,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)expected_version;
    (void)error;
    (void)user_ctx;
    if (strcmp(attr_id, "energy") == 0) {
        s_i64 = val->as.int64;
    } else if (strcmp(attr_id, "bytes") == 0) {
        s_u64 = val->as.uint64;
    } else if (strcmp(attr_id, "faults") == 0) {
        s_bm = val->as.bitmap;
    } else if (strcmp(attr_id, "frame") == 0) {
        s_raw_len = val->as.raw.length;
        if (s_raw_len > 0u) memcpy(s_raw, val->as.raw.data, s_raw_len);
    } else if (strcmp(attr_id, "pid") == 0) {
        s_kp = val->as.object.fields[0].value.as.int32;
        s_ki = val->as.object.fields[1].value.as.number;
    }
    s_ver++;
    int n = snprintf(out->version_buffer, out->version_capacity, "v%u", (unsigned)s_ver);
    out->version.data = out->version_buffer;
    out->version.length = (size_t)n;
    return ESP_COCKPIT_CALLBACK_OK;
}

static esp_cockpit_callback_status_t dm_echo_invoke(
    const esp_cockpit_argument_t *args,
    size_t arg_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_op,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    (void)user_ctx;
    TEST_ASSERT_EQUAL_UINT32(1u, (uint32_t)arg_count);
    if (s_async_struct) {
        if (esp_cockpit_operation_begin(
                (esp_cockpit_handle_t)user_ctx, out_op) != ESP_OK) {
            return ESP_COCKPIT_CALLBACK_ERROR;
        }
        s_last_op = *out_op;
        return ESP_COCKPIT_CALLBACK_ACCEPTED;
    }
    /* Copy inbound struct into outbound arena to verify inbound+outbound coexistence! */
    esp_cockpit_struct_field_value_t *out_f = esp_cockpit_arena_alloc_fields(out_result->arena, 3u);
    TEST_ASSERT_NOT_NULL(out_f);
    for (size_t i = 0u; i < 3u; i++) {
        out_f[i] = args[0].value.as.object.fields[i];
    }
    out_result->value.type = ESP_COCKPIT_VALUE_STRUCT;
    out_result->value.as.object.fields = out_f;
    out_result->value.as.object.field_count = 3u;
    return ESP_COCKPIT_CALLBACK_OK;
}

static const esp_cockpit_parameter_descriptor_t k_echo_args[] = {
    ESP_COCKPIT_ARG_STRUCT("cfg", true, k_pid_fields, 3u, "Config"),
};

static esp_cockpit_handle_t s_inst_ref = NULL;

static esp_cockpit_callback_status_t dm_echo_wrap(
    const esp_cockpit_argument_t *args,
    size_t arg_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_op,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)user_ctx;
    return dm_echo_invoke(args, arg_count, out_result, out_op, error, s_inst_ref);
}

static const esp_cockpit_command_descriptor_t k_dm_cmds[] = {
    {
        .id = "echo_pid",
        .arguments = k_echo_args,
        .argument_count = 1u,
        .result = ESP_COCKPIT_ARG_STRUCT(NULL, true, k_pid_fields, 3u, "Echoed"),
        .retry_safe = true,
        .invoke = dm_echo_wrap,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_cluster_descriptor_t k_dm_clusters[] = {
    {
        .endpoint_id = "zone2",
        .cluster_id = "ctrl",
        .endpoint_label = "Zone 2",
        .cluster_label = "Controller",
        .schema_version = 1u,
        .attributes = k_dm_attrs,
        .attribute_count = sizeof(k_dm_attrs) / sizeof(k_dm_attrs[0]),
        .commands = k_dm_cmds,
        .command_count = 1u,
        .read = dm_read,
        .write = dm_write,
        .user_ctx = NULL,
    },
    {
        .endpoint_id = "zone1",
        .cluster_id = "ctrl",
        .endpoint_label = NULL,
        .cluster_label = "Controller",
        .schema_version = 1u,
        .attributes = k_dm_attrs,
        .attribute_count = 2u,
        .commands = NULL,
        .command_count = 0u,
        .read = dm_read,
        .write = dm_write,
        .user_ctx = NULL,
    },
    {
        .endpoint_id = "zone1",
        .cluster_id = "aux",
        .endpoint_label = "Zone 1",
        .cluster_label = NULL,
        .schema_version = 1u,
        .attributes = k_dm_attrs,
        .attribute_count = 1u,
        .commands = NULL,
        .command_count = 0u,
        .read = dm_read,
        .write = dm_write,
        .user_ctx = NULL,
    },
};

static const esp_cockpit_app_descriptor_t k_dm_app = {
    .namespace_id = "com.acme.dmtest",
    .clusters = k_dm_clusters,
    .cluster_count = 3u,
    .methods = NULL,
    .method_count = 0u,
    .capabilities = NULL,
    .capability_count = 0u,
    .app_error_first = 0,
    .app_error_last = 0,
};

static esp_cockpit_config_t make_dm_cfg(void)
{
    static const uint8_t k_ca[] = "DUMMY-CA";
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "dm.local";
    cfg.tls.storage_namespace = "dm";
    cfg.tls.ca_bundle_pem = k_ca;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca);
    return cfg;
}

static void run_rpc(
    esp_cockpit_handle_t h,
    const char *body,
    cockpit_rpc_resp_t *resp,
    char *buf,
    size_t cap)
{
    memset(resp, 0, sizeof(*resp));
    resp->json_body = buf;
    resp->json_body_cap = cap;
    cockpit_rpc_req_ctx_t req = {
        .is_ws = false,
        .http_method = "POST",
        .origin_hdr = "https://dm.local",
        .content_type_hdr = "application/json",
        .csrf_hdr = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        .has_valid_session = true,
        .session_csrf_token = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        .body = body,
        .body_len = strlen(body),
    };
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_rpc_process_request(h, &req, resp));
    TEST_ASSERT_EQUAL_UINT16(200u, resp->http_status);
}

static void test_codecs_and_static_validation(void)
{
    /* Base64 strict: reject whitespace and non-zero pad bits. */
    uint8_t out[16];
    size_t olen = 0u;
    TEST_ASSERT_TRUE(cockpit_base64_decode_strict("", 0u, out, sizeof(out), &olen));
    TEST_ASSERT_EQUAL_UINT32(0u, (uint32_t)olen);
    TEST_ASSERT_TRUE(cockpit_base64_decode_strict("AQID/v8=", 8u, out, sizeof(out), &olen));
    TEST_ASSERT_EQUAL_UINT32(5u, (uint32_t)olen);
    /* Non-zero trailing pad bit in 'Q'->'R' (bottom 4 bits != 0 for "=="). */
    TEST_ASSERT_FALSE(cockpit_base64_decode_strict("AB==", 4u, out, sizeof(out), &olen));
    TEST_ASSERT_FALSE(cockpit_base64_decode_strict("AQI D", 5u, out, sizeof(out), &olen));
    TEST_ASSERT_FALSE(cockpit_base64_decode_strict("AQI", 3u, out, sizeof(out), &olen));

    /* int64 / uint64 strict decimal strings. */
    int64_t i64 = 0;
    uint64_t u64 = 0u;
    TEST_ASSERT_TRUE(cockpit_parse_int64_str("-9223372036854775808", 20u, &i64));
    TEST_ASSERT_EQUAL_INT64(INT64_MIN, i64);
    TEST_ASSERT_FALSE(cockpit_parse_int64_str("-0", 2u, &i64));
    TEST_ASSERT_FALSE(cockpit_parse_int64_str("01", 2u, &i64));
    TEST_ASSERT_FALSE(cockpit_parse_int64_str("+1", 2u, &i64));
    TEST_ASSERT_TRUE(cockpit_parse_uint64_str("18446744073709551615", 20u, &u64));
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, u64);
    TEST_ASSERT_FALSE(cockpit_parse_uint64_str("18446744073709551616", 20u, &u64));

    /* Bitmap canonical hex. */
    uint64_t bm = 0u;
    char hbuf[24];
    TEST_ASSERT_TRUE(cockpit_parse_bitmap_hex("0x0A", 4u, &bm));
    TEST_ASSERT_EQUAL_UINT64(10u, bm);
    cockpit_format_bitmap_hex(bm, hbuf, sizeof(hbuf));
    TEST_ASSERT_EQUAL_STRING("0xa", hbuf);
    TEST_ASSERT_FALSE(cockpit_parse_bitmap_hex("0a", 2u, &bm));

    /* Static descriptor negative checks. */
    esp_cockpit_config_t cfg = make_dm_cfg();
    esp_cockpit_handle_t h = NULL;

    /* Bad endpoint_label mismatch across clusters sharing endpoint_id. */
    esp_cockpit_cluster_descriptor_t bad_cls[2] = { k_dm_clusters[1], k_dm_clusters[2] };
    bad_cls[0].endpoint_label = "Mismatch";
    esp_cockpit_app_descriptor_t app = k_dm_app;
    app.clusters = bad_cls; app.cluster_count = 2u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Indivisible int32 step. */
    esp_cockpit_attribute_descriptor_t bad_step =
        ESP_COCKPIT_ATTR_INT32_STEP("s", ESP_COCKPIT_ACCESS_READ, 0, 10, 3, "", "S");
    esp_cockpit_cluster_descriptor_t one = k_dm_clusters[2];
    one.attributes = &bad_step; one.attribute_count = 1u;
    app.clusters = &one; app.cluster_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Array of array forbidden. */
    esp_cockpit_parameter_descriptor_t inner_arr =
        ESP_COCKPIT_ARG_ARRAY(NULL, true, &k_int32_elem, 0u, 2u, "Inner");
    esp_cockpit_attribute_descriptor_t outer_arr =
        ESP_COCKPIT_ATTR_ARRAY("aa", ESP_COCKPIT_ACCESS_READ, &inner_arr, 0u, 2u, "Outer");
    one.attributes = &outer_arr; one.attribute_count = 1u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&cfg, &app, &h));

    /* Raw max_bytes invariant: Base64(max_raw_bytes) <= max_string_bytes. */
    esp_cockpit_config_t bad_cfg = make_dm_cfg();
    bad_cfg.limits.max_raw_bytes = 3500u; /* Base64 4668 > 4096 */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_new(&bad_cfg, &k_dm_app, &h));

    /* Arena exhaustion returns NULL cleanly. */
    esp_cockpit_value_arena_t arena = { 0 };
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_arena_init(&arena, 64u));
    TEST_ASSERT_NULL(esp_cockpit_arena_alloc_bytes(&arena, 16u)); /* inactive */
    arena.active = true;
    TEST_ASSERT_NOT_NULL(esp_cockpit_arena_alloc_bytes(&arena, 48u));
    TEST_ASSERT_NULL(esp_cockpit_arena_alloc_bytes(&arena, 32u));
    cockpit_arena_reset(&arena);
    cockpit_arena_deinit(&arena);
}

static void test_end_to_end_11_types_and_multi_endpoint(void)
{
    esp_cockpit_config_t cfg = make_dm_cfg();
    esp_cockpit_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &k_dm_app, &h));
    s_inst_ref = h;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_READY));

    char buf[16384];
    cockpit_rpc_resp_t resp;

    /* capabilities.get: sorted (zone1/aux, zone1/ctrl, zone2/ctrl), propagated endpointLabel, 38 limits. */
    run_rpc(h, "{\"jsonrpc\":\"2.0\",\"id\":\"c1\",\"method\":\"esp_cockpit.capabilities.get\"}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"maxRawBytes\":1024"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"maxStructFields\":16"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"maxArrayItems\":32"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"maxValueArenaBytes\":16384"));
    const char *p_z1_aux = strstr(buf, "\"endpointId\":\"zone1\",\"clusterId\":\"aux\",\"endpointLabel\":\"Zone 1\"");
    const char *p_z1_ctrl = strstr(buf, "\"endpointId\":\"zone1\",\"clusterId\":\"ctrl\",\"endpointLabel\":\"Zone 1\"");
    const char *p_z2_ctrl = strstr(buf, "\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"endpointLabel\":\"Zone 2\"");
    TEST_ASSERT_NOT_NULL(p_z1_aux);
    TEST_ASSERT_NOT_NULL(p_z1_ctrl);
    TEST_ASSERT_NOT_NULL(p_z2_ctrl);
    TEST_ASSERT_TRUE(p_z1_aux < p_z1_ctrl && p_z1_ctrl < p_z2_ctrl);

    /* schema.list emits step, precision, decimal strings for int64/uint64, bitmap metadata, raw/struct/array. */
    run_rpc(h, "{\"jsonrpc\":\"2.0\",\"id\":\"s1\",\"method\":\"esp_cockpit.schema.list\",\"params\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"limit\":16}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"step\":50"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"step\":0.5"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"precision\":1"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"step\":\"1000\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"validMask\":\"0x85\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"type\":\"raw\",\"nullable\":false,\"maxBytes\":32"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"type\":\"struct\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"type\":\"array\""));

    /* Multi-type batch read. */
    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"r1\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":["
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"energy\"}},"
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"bytes\"}},"
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"faults\"}},"
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"frame\"}},"
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"pid\"}},"
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"rules\"}}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"value\":\"-123456789012345\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"value\":\"18446744073709551000\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"value\":\"0x5\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"value\":\"AQID/v8=\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"kp\":100"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"tag\":\"qrs=\""));

    /* Bitmap reserved bit rejected (-32602); valid bitmap write succeeds. */
    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"wbm_bad\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":["
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"faults\"},\"value\":\"0x02\",\"expectedVersion\":\"v1\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32602"));

    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"wbm_ok\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":["
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"faults\"},\"value\":\"0x81\",\"expectedVersion\":\"v1\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT64(0x81ULL, s_bm);

    /* Struct unknown key rejected (-32602); valid struct write & invoke echo coexist in arena. */
    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"wst_bad\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":["
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"pid\"},\"value\":{\"kp\":1,\"ki\":0.5,\"extra\":1},\"expectedVersion\":\"v2\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "-32602"));

    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"wst_ok\",\"method\":\"esp_cockpit.write\",\"params\":{\"items\":["
            "{\"path\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"attributeId\":\"pid\"},\"value\":{\"kp\":42,\"ki\":0.3},\"expectedVersion\":\"v2\"}]}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_INT32(42, s_kp);

    /* Invoke sync echo verifying inbound args & outbound result coexist in arena. */
    s_async_struct = false;
    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"inv_ok\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"commandId\":\"echo_pid\",\"arguments\":{\"cfg\":{\"kp\":77,\"ki\":2.5,\"tag\":\"AQID\"}}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"status\":\"completed\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"kp\":77"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"tag\":\"AQID\""));

    /* Async operation_complete with composite STRUCT result serialized into result_json. */
    s_async_struct = true;
    run_rpc(h,
            "{\"jsonrpc\":\"2.0\",\"id\":\"inv_a\",\"method\":\"esp_cockpit.invoke\",\"params\":{\"endpointId\":\"zone2\",\"clusterId\":\"ctrl\",\"commandId\":\"echo_pid\",\"arguments\":{\"cfg\":{\"kp\":1,\"ki\":0.1}}}}",
            &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"status\":\"accepted\""));
    esp_cockpit_struct_field_value_t rf[3] = {
        { .id = "kp", .present = true, .value = { .type = ESP_COCKPIT_VALUE_INT32, .as = { .int32 = 88 } } },
        { .id = "ki", .present = true, .value = { .type = ESP_COCKPIT_VALUE_DOUBLE, .as = { .number = 3.25 } } },
        { .id = "tag", .present = false, .value = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } } },
    };
    esp_cockpit_value_t rv = {
        .type = ESP_COCKPIT_VALUE_STRUCT,
        .as = { .object = { .fields = rf, .field_count = 3u } },
    };
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_operation_complete(s_last_op, &rv));
    char og[128];
    (void)snprintf(og, sizeof(og),
        "{\"jsonrpc\":\"2.0\",\"id\":\"og\",\"method\":\"esp_cockpit.operation.get\",\"params\":{\"operationId\":\"%u-%u\"}}",
        (unsigned)s_last_op.slot, (unsigned)s_last_op.generation);
    run_rpc(h, og, &resp, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state\":\"succeeded\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"kp\":88"));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_host_set_state(h, ESP_COCKPIT_STATE_STOPPED));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_codecs_and_static_validation);
    RUN_TEST(test_end_to_end_11_types_and_multi_endpoint);
    return UNITY_END();
}
