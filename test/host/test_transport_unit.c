#include <string.h>
#include "cJSON.h"
#include "unity.h"
#include "core/esp_cockpit_osal.h"
#include "rpc/esp_cockpit_json_scan.h"
#include "security/esp_cockpit_session.h"
#include "transport/esp_cockpit_transport_logic.h"

void setUp(void) {}
void tearDown(void) {}

static void test_http_status_str(void)
{
    TEST_ASSERT_EQUAL_STRING("200 OK", cockpit_tp_http_status_str(200u));
    TEST_ASSERT_EQUAL_STRING("400 Bad Request", cockpit_tp_http_status_str(400u));
    TEST_ASSERT_EQUAL_STRING("401 Unauthorized", cockpit_tp_http_status_str(401u));
    TEST_ASSERT_EQUAL_STRING("403 Forbidden", cockpit_tp_http_status_str(403u));
    TEST_ASSERT_EQUAL_STRING("405 Method Not Allowed", cockpit_tp_http_status_str(405u));
    TEST_ASSERT_EQUAL_STRING("413 Content Too Large", cockpit_tp_http_status_str(413u));
    TEST_ASSERT_EQUAL_STRING("415 Unsupported Media Type", cockpit_tp_http_status_str(415u));
    TEST_ASSERT_EQUAL_STRING("429 Too Many Requests", cockpit_tp_http_status_str(429u));
    TEST_ASSERT_EQUAL_STRING("503 Service Unavailable", cockpit_tp_http_status_str(503u));
    TEST_ASSERT_EQUAL_STRING("500 Internal Server Error", cockpit_tp_http_status_str(500u));
    TEST_ASSERT_EQUAL_STRING("500 Internal Server Error", cockpit_tp_http_status_str(418u));
}

static void test_json_depth_and_id_extract(void)
{
    TEST_ASSERT_FALSE(cockpit_tp_json_depth_within_limit(NULL, 10u, COCKPIT_JSON_MAX_DEPTH));

    /* Exactly 16 levels passes; 17 fails. */
    char depth16[64];
    memset(depth16, '[', 16u);
    memset(depth16 + 16u, ']', 16u);
    TEST_ASSERT_TRUE(cockpit_tp_json_depth_within_limit(depth16, 32u, COCKPIT_JSON_MAX_DEPTH));

    char depth17[64];
    memset(depth17, '[', 17u);
    memset(depth17 + 17u, ']', 17u);
    TEST_ASSERT_FALSE(cockpit_tp_json_depth_within_limit(depth17, 34u, COCKPIT_JSON_MAX_DEPTH));

    /* 200-level nesting DoS payload rejected safely. */
    char dos[401];
    memset(dos, '[', 200u);
    memset(dos + 200u, ']', 200u);
    dos[400] = '\0';
    TEST_ASSERT_FALSE(cockpit_tp_json_depth_within_limit(dos, 400u, COCKPIT_JSON_MAX_DEPTH));
    TEST_ASSERT_NULL(cockpit_tp_extract_json_id_light(dos, 400u));

    /* Brackets inside quoted strings (including escaped quotes) must not increment depth. */
    const char *str_brackets =
        "{\"id\":\"a\\\"[[[[[[[[[[[[[[[[[[[\",\"msg\":\"{{{{{{{{{{{{{{{{{{\"}";
    TEST_ASSERT_TRUE(cockpit_tp_json_depth_within_limit(
        str_brackets, strlen(str_brackets), COCKPIT_JSON_MAX_DEPTH));
    char *id = cockpit_tp_extract_json_id_light(str_brackets, strlen(str_brackets));
    TEST_ASSERT_NOT_NULL(id);
    TEST_ASSERT_EQUAL_STRING("a\"[[[[[[[[[[[[[[[[[[[", id);
    cockpit_free(id);

    /* Non-string or empty id yields NULL. */
    const char *num_id = "{\"jsonrpc\":\"2.0\",\"id\":42}";
    TEST_ASSERT_NULL(cockpit_tp_extract_json_id_light(num_id, strlen(num_id)));
    const char *empty_id = "{\"jsonrpc\":\"2.0\",\"id\":\"\"}";
    TEST_ASSERT_NULL(cockpit_tp_extract_json_id_light(empty_id, strlen(empty_id)));

    /* Flat >1024-token array/object DoS payloads must be rejected before cJSON parse. */
    char flat_arr[4200];
    size_t pos = 0u;
    flat_arr[pos++] = '[';
    for (int i = 0; i < 1100; i++) {
        if (i > 0) {
            flat_arr[pos++] = ',';
        }
        flat_arr[pos++] = '1';
    }
    flat_arr[pos++] = ']';
    TEST_ASSERT_FALSE(cockpit_tp_json_preflight_within_limits(
        flat_arr, pos, COCKPIT_JSON_MAX_DEPTH, COCKPIT_JSON_MAX_TOKENS));
    TEST_ASSERT_NULL(cockpit_tp_extract_json_id_light(flat_arr, pos));

    char flat_obj[8000];
    pos = 0u;
    pos += (size_t)snprintf(flat_obj + pos, sizeof(flat_obj) - pos, "{\"id\":\"x\",\"a\":[");
    for (int i = 0; i < 1050; i++) {
        if (i > 0) {
            flat_obj[pos++] = ',';
        }
        flat_obj[pos++] = '1';
    }
    pos += (size_t)snprintf(flat_obj + pos, sizeof(flat_obj) - pos, "]}");
    TEST_ASSERT_FALSE(cockpit_tp_json_preflight_within_limits(
        flat_obj, pos, COCKPIT_JSON_MAX_DEPTH, COCKPIT_JSON_MAX_TOKENS));
    TEST_ASSERT_NULL(cockpit_tp_extract_json_id_light(flat_obj, pos));

    /* Result / error builders produce valid compact JSON. */
    size_t out_len = 0u;
    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    char *rjson = cockpit_tp_build_json_result("r\"1", res, &out_len);
    TEST_ASSERT_NOT_NULL(rjson);
    TEST_ASSERT_EQUAL_size_t(strlen(rjson), out_len);
    TEST_ASSERT_EQUAL_STRING("{\"jsonrpc\":\"2.0\",\"id\":\"r\\\"1\",\"result\":{\"ok\":true}}", rjson);
    cockpit_free(rjson);

    char *ejson = cockpit_tp_build_json_error(NULL, -32006, "busy", &out_len);
    TEST_ASSERT_NOT_NULL(ejson);
    TEST_ASSERT_EQUAL_size_t(strlen(ejson), out_len);
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32006,\"message\":\"busy\"}}", ejson);
    cockpit_free(ejson);
}

static void test_inflight_id_tracking(void)
{
    char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS];
    memset(slots, 0, sizeof(slots));
    bool dup = false;

    /* Fill all 16 slots. */
    char buf[16];
    for (size_t i = 0u; i < COCKPIT_WS_MAX_INFLIGHT_IDS; i++) {
        (void)snprintf(buf, sizeof(buf), "id-%u", (unsigned)i);
        TEST_ASSERT_TRUE(cockpit_tp_inflight_add(slots, buf, &dup));
        TEST_ASSERT_FALSE(dup);
    }

    /* Duplicate detected cleanly. */
    TEST_ASSERT_FALSE(cockpit_tp_inflight_add(slots, "id-5", &dup));
    TEST_ASSERT_TRUE(dup);

    /* Full table (non-duplicate) reports false with dup=false. */
    TEST_ASSERT_FALSE(cockpit_tp_inflight_add(slots, "id-overflow", &dup));
    TEST_ASSERT_FALSE(dup);

    /* Remove one slot and reuse it. */
    cockpit_tp_inflight_remove(slots, "id-5");
    TEST_ASSERT_TRUE(cockpit_tp_inflight_add(slots, "id-new", &dup));
    TEST_ASSERT_FALSE(dup);
    TEST_ASSERT_FALSE(cockpit_tp_inflight_add(slots, "id-new", &dup));
    TEST_ASSERT_TRUE(dup);

    cockpit_tp_inflight_clear(slots);
    for (size_t i = 0u; i < COCKPIT_WS_MAX_INFLIGHT_IDS; i++) {
        TEST_ASSERT_NULL(slots[i]);
    }
}

static void test_ws_fragmentation_reassembly(void)
{
    cockpit_ws_reasm_t r;
    memset(&r, 0, sizeof(r));
    char *msg = NULL;
    size_t msg_len = 0u;
    uint16_t close_code = 0u;

    /* Single unfragmented TEXT frame. */
    const char *single = "{\"ok\":1}";
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, true, false, true, (const uint8_t *)single, strlen(single), 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_EQUAL_size_t(strlen(single), msg_len);
    TEST_ASSERT_EQUAL_STRING(single, msg);
    TEST_ASSERT_FALSE(r.active);
    cockpit_free(msg);

    /* Empty TEXT frame. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, true, false, true, NULL, 0u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_EQUAL_size_t(0u, msg_len);
    TEST_ASSERT_EQUAL_STRING("", msg);
    cockpit_free(msg);

    /* 3-part fragmented TEXT + CONTINUE + CONTINUE(final). */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, true, false, false, (const uint8_t *)"{\"a\":", 5u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NULL(msg);
    TEST_ASSERT_TRUE(r.active);
    /* Second TEXT while active -> 1002. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, cockpit_ws_reasm_feed(
        &r, true, false, true, (const uint8_t *)"x", 1u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_EQUAL_UINT16(1002u, close_code);
    /* Oversize cumulative continuation -> 1009. */
    uint8_t big[60];
    memset(big, 'z', sizeof(big));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, cockpit_ws_reasm_feed(
        &r, false, true, true, big, sizeof(big), 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_EQUAL_UINT16(1009u, close_code);
    /* Valid continuation frames complete the message. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, false, true, false, (const uint8_t *)"\"hel", 4u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NULL(msg);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, false, true, true, (const uint8_t *)"lo\"}", 4u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_EQUAL_STRING("{\"a\":\"hello\"}", msg);
    TEST_ASSERT_FALSE(r.active);
    cockpit_free(msg);

    /* Stray CONTINUE without active TEXT -> 1002. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, cockpit_ws_reasm_feed(
        &r, false, true, true, (const uint8_t *)"x", 1u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_EQUAL_UINT16(1002u, close_code);

    /* Unknown opcode -> 1002. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_ws_reasm_feed(
        &r, false, false, true, (const uint8_t *)"x", 1u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_EQUAL_UINT16(1002u, close_code);

    /* Single oversize TEXT -> 1009. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, cockpit_ws_reasm_feed(
        &r, true, false, true, big, sizeof(big), 32u, &msg, &msg_len, &close_code));
    TEST_ASSERT_EQUAL_UINT16(1009u, close_code);

    /* Mid-stream reset frees buffer cleanly (verified by ASan). */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, true, false, false, (const uint8_t *)"partial", 7u, 64u, &msg, &msg_len, &close_code));
    TEST_ASSERT_TRUE(r.active);
    cockpit_ws_reasm_reset(&r);
    TEST_ASSERT_FALSE(r.active);
    TEST_ASSERT_NULL(r.buf);
    TEST_ASSERT_EQUAL_size_t(0u, r.len);
    TEST_ASSERT_EQUAL_size_t(0u, r.cap);

    /* 1024x 1-byte continuation frames complete cleanly with geometric growth. */
    uint8_t byte_a = 'a';
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, true, false, false, &byte_a, 1u, 2048u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NULL(msg);
    TEST_ASSERT_TRUE(r.cap >= 256u);
    for (size_t i = 1u; i < 1023u; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
            &r, false, true, false, &byte_a, 1u, 2048u, &msg, &msg_len, &close_code));
        TEST_ASSERT_NULL(msg);
    }
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ws_reasm_feed(
        &r, false, true, true, &byte_a, 1u, 2048u, &msg, &msg_len, &close_code));
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_EQUAL_size_t(1024u, msg_len);
    TEST_ASSERT_EQUAL_size_t(0u, r.cap);
    TEST_ASSERT_FALSE(r.active);
    cockpit_free(msg);
}

static void test_keepalive_ctrl_priority_and_drain_gate(void)
{
    cockpit_session_mgr_t mgr;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_mgr_init(&mgr, 4u, 10u, 60000u, 5000u));

    char sid0[COCKPIT_SESSION_HEX_LEN + 1u];
    char csrf0[COCKPIT_CSRF_HEX_LEN + 1u];
    char sid1[COCKPIT_SESSION_HEX_LEN + 1u];
    char csrf1[COCKPIT_CSRF_HEX_LEN + 1u];
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&mgr, 1000000LL, sid0, csrf0, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&mgr, 1000000LL, sid1, csrf1, NULL, NULL));

    cockpit_ws_conn_state_t conns[2];
    memset(conns, 0, sizeof(conns));
    conns[0].active = true;
    conns[0].is_ws = true;
    conns[0].fd = 10;
    memcpy(conns[0].session_id_hex, sid0, sizeof(sid0));
    conns[1].active = true;
    conns[1].is_ws = true;
    conns[1].fd = 11;
    memcpy(conns[1].session_id_hex, sid1, sizeof(sid1));

    const int64_t pong_us = 10000000LL; /* 10 s */

    /* Schedule pings at t=15 s; pop records actual ping_sent_us at t=18 s (no premature timeout). */
    TEST_ASSERT_TRUE(cockpit_tp_schedule_ws_pings(conns, 2u, 15000000LL, pong_us));
    TEST_ASSERT_TRUE(cockpit_tp_has_pending_ctrl(conns, 2u));

    int fd = -1;
    uint16_t code = 0u;
    bool do_ping = false;
    TEST_ASSERT_TRUE(cockpit_tp_pop_next_ctrl_frame(conns, 2u, 18000000LL, &fd, &code, &do_ping));
    TEST_ASSERT_EQUAL_INT(10, fd);
    TEST_ASSERT_TRUE(do_ping);
    TEST_ASSERT_EQUAL_UINT16(0u, code);
    TEST_ASSERT_TRUE(conns[0].awaiting_pong);
    TEST_ASSERT_EQUAL_INT64(18000000LL, conns[0].ping_sent_us);

    /* At t=27 s (9 s after actual send, even though 12 s after schedule), conn 0 MUST NOT timeout. */
    TEST_ASSERT_FALSE(cockpit_tp_sweep_sessions_and_pongs(conns, 2u, &mgr, 27000000LL, pong_us));
    TEST_ASSERT_EQUAL_UINT16(0u, conns[0].pending_close_code);

    /* At t=28 s (10 s after actual send), conn 0 MUST be marked 1001. */
    TEST_ASSERT_TRUE(cockpit_tp_sweep_sessions_and_pongs(conns, 2u, &mgr, 28000000LL, pong_us));
    TEST_ASSERT_EQUAL_UINT16(1001u, conns[0].pending_close_code);

    /* Preemption: conn 0 still has pending_ping? Force conn 0 pending_ping=true, conn 1 close=4401. */
    conns[0].pending_close_code = 0u;
    conns[0].awaiting_pong = false;
    conns[0].pending_ping = true;
    conns[1].pending_ping = false;
    conns[1].pending_close_code = 4401u;

    /* Close on conn 1 MUST preempt Ping on conn 0. */
    TEST_ASSERT_TRUE(cockpit_tp_pop_next_ctrl_frame(conns, 2u, 29000000LL, &fd, &code, &do_ping));
    TEST_ASSERT_EQUAL_INT(11, fd);
    TEST_ASSERT_EQUAL_UINT16(4401u, code);
    TEST_ASSERT_FALSE(do_ping);
    TEST_ASSERT_TRUE(conns[1].ws_closing);
    TEST_ASSERT_TRUE(conns[0].pending_ping);

    /* Next pop serves conn 0's pending ping. */
    TEST_ASSERT_TRUE(cockpit_tp_pop_next_ctrl_frame(conns, 2u, 29000000LL, &fd, &code, &do_ping));
    TEST_ASSERT_EQUAL_INT(10, fd);
    TEST_ASSERT_TRUE(do_ping);
    TEST_ASSERT_FALSE(cockpit_tp_has_pending_ctrl(conns, 2u));

    /* Session expiry sweep marks 4401 even if awaiting_pong is also overdue. */
    conns[0].awaiting_pong = true;
    conns[0].ping_sent_us = 1000000LL;
    conns[0].ws_closing = false;
    TEST_ASSERT_TRUE(cockpit_session_revoke(&mgr, sid0, COCKPIT_SESSION_HEX_LEN));
    TEST_ASSERT_TRUE(cockpit_tp_sweep_sessions_and_pongs(conns, 2u, &mgr, 50000000LL, pong_us));
    TEST_ASSERT_EQUAL_UINT16(4401u, conns[0].pending_close_code);

    cockpit_session_mgr_deinit(&mgr);

    /* Drain single-ownership gate refuses all outbound enqueues while draining. */
    TEST_ASSERT_FALSE(cockpit_tp_can_enqueue_outbound(true, false, true));
    TEST_ASSERT_FALSE(cockpit_tp_can_enqueue_outbound(true, true, false));
    TEST_ASSERT_FALSE(cockpit_tp_can_enqueue_outbound(true, false, false));
    TEST_ASSERT_TRUE(cockpit_tp_can_enqueue_outbound(false, false, true));
}

static void test_http_rpc_preflight_gate(void)
{
    static const char k_csrf[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char *req_id = NULL;
    int32_t err_code = 0;
    const char *err_msg = NULL;

    /* Invalid JSON -> -32700. */
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_JSON_ERROR, cockpit_tp_preflight_http_rpc(
        "{bad", 4u, 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_INT32(-32700, err_code);
    TEST_ASSERT_NULL(req_id);

    /* Invalid envelope (missing id) -> -32600. */
    const char *no_id = "{\"jsonrpc\":\"2.0\",\"method\":\"esp_cockpit.auth.status\"}";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_JSON_ERROR, cockpit_tp_preflight_http_rpc(
        no_id, strlen(no_id), 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_INT32(-32600, err_code);
    TEST_ASSERT_NULL(req_id);

    /* Unauthenticated non-public -> HTTP 401. */
    const char *write_req = "{\"jsonrpc\":\"2.0\",\"id\":\"w1\",\"method\":\"esp_cockpit.write\",\"params\":{}}";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_HTTP_401, cockpit_tp_preflight_http_rpc(
        write_req, strlen(write_req), 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_STRING("w1", req_id);
    cockpit_free(req_id);
    req_id = NULL;

    /* Authenticated missing CSRF on write -> HTTP 403. */
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_HTTP_403, cockpit_tp_preflight_http_rpc(
        write_req, strlen(write_req), 64u, true, k_csrf, NULL, &req_id, &err_code, &err_msg));
    cockpit_free(req_id);
    req_id = NULL;

    /* Authenticated CSRF-exempt read-only without CSRF -> ENQUEUE. */
    const char *read_req = "{\"jsonrpc\":\"2.0\",\"id\":\"r1\",\"method\":\"esp_cockpit.read\",\"params\":{\"items\":[]}}";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_ENQUEUE, cockpit_tp_preflight_http_rpc(
        read_req, strlen(read_req), 64u, true, k_csrf, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_STRING("r1", req_id);
    cockpit_free(req_id);
    req_id = NULL;

    /* auth.status fast-path. */
    const char *status_req = "{\"jsonrpc\":\"2.0\",\"id\":\"st1\",\"method\":\"esp_cockpit.auth.status\"}";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_AUTH_STATUS_FASTPATH, cockpit_tp_preflight_http_rpc(
        status_req, strlen(status_req), 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_STRING("st1", req_id);
    cockpit_free(req_id);
    req_id = NULL;

    /* Trailing garbage after auth.status must fail with -32700. */
    const char *status_junk = "{\"jsonrpc\":\"2.0\",\"id\":\"st2\",\"method\":\"esp_cockpit.auth.status\"} junk";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_JSON_ERROR, cockpit_tp_preflight_http_rpc(
        status_junk, strlen(status_junk), 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_INT32(-32700, err_code);
    TEST_ASSERT_NULL(req_id);

    /* auth.login -> ENQUEUE with id extracted. */
    const char *login_req = "{\"jsonrpc\":\"2.0\",\"id\":\"lg1\",\"method\":\"esp_cockpit.auth.login\",\"params\":{\"password\":\"CorrectHorse#99\"}}";
    TEST_ASSERT_EQUAL(COCKPIT_HTTP_PREFLIGHT_ENQUEUE, cockpit_tp_preflight_http_rpc(
        login_req, strlen(login_req), 64u, false, NULL, NULL, &req_id, &err_code, &err_msg));
    TEST_ASSERT_EQUAL_STRING("lg1", req_id);
    cockpit_free(req_id);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_http_status_str);
    RUN_TEST(test_json_depth_and_id_extract);
    RUN_TEST(test_inflight_id_tracking);
    RUN_TEST(test_ws_fragmentation_reassembly);
    RUN_TEST(test_keepalive_ctrl_priority_and_drain_gate);
    RUN_TEST(test_http_rpc_preflight_gate);
    return UNITY_END();
}
