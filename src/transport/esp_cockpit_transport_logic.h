#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#include "security/esp_cockpit_session.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_WS_MAX_INFLIGHT_IDS 16u

typedef struct {
    bool active;
    uint8_t *buf;
    size_t len;
    size_t cap;
} cockpit_ws_reasm_t;

typedef struct {
    bool active;
    bool is_ws;
    bool ws_closing;
    int fd;
    uint64_t conn_gen;
    char session_id_hex[COCKPIT_SESSION_HEX_LEN + 1u];
    uint16_t pending_close_code;
    bool pending_ping;
    bool awaiting_pong;
    int64_t ping_sent_us;
    int64_t last_pong_us;
    cockpit_ws_reasm_t reasm;
    char *inflight_ids[COCKPIT_WS_MAX_INFLIGHT_IDS]; /* Protected by L6 rpc_queue_lock */
    uint64_t inflight_conn_gen;                      /* Protected by L6 rpc_queue_lock */
} cockpit_ws_conn_state_t;

/* Map HTTP status code to reason phrase string. */
const char *cockpit_tp_http_status_str(uint16_t code);

/* Non-recursive JSON nesting depth guard (ignores brackets inside strings). */
bool cockpit_tp_json_depth_within_limit(const char *buf, size_t len, uint32_t max_depth);

/* Single-pass zero-alloc JSON preflight guard enforcing max nesting depth and token count. */
bool cockpit_tp_json_preflight_within_limits(
    const char *buf,
    size_t len,
    uint32_t max_depth,
    size_t max_tokens);

/* Extract top-level string "id" field after guarding against excessive depth/token counts. */
char *cockpit_tp_extract_json_id_light(const char *body, size_t len);

/* Build compact JSON-RPC 2.0 response/error strings (caller frees via cockpit_free()). */
char *cockpit_tp_build_json_result(const char *req_id, cJSON *result_obj, size_t *out_len);
char *cockpit_tp_build_json_error(const char *req_id, int32_t code, const char *message, size_t *out_len);

/* Per-connection WS inflight request-id tracking. */
bool cockpit_tp_inflight_add(
    char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS],
    const char *req_id,
    bool *out_duplicate);
void cockpit_tp_inflight_remove(
    char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS],
    const char *req_id);
void cockpit_tp_inflight_clear(char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS]);

/* RFC 6455 fragmented TEXT/CONTINUE message reassembly state machine. */
void cockpit_ws_reasm_reset(cockpit_ws_reasm_t *r);
esp_err_t cockpit_ws_reasm_feed(
    cockpit_ws_reasm_t *r,
    bool is_text,
    bool is_continue,
    bool final,
    const uint8_t *data,
    size_t len,
    size_t max_request_bytes,
    char **out_msg,
    size_t *out_len,
    uint16_t *out_close_code);

/* Session expiry sweep (4401) and WS pong timeout (1001) checks. Returns true if drain needed. */
bool cockpit_tp_sweep_sessions_and_pongs(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    cockpit_session_mgr_t *session_mgr,
    int64_t now_us,
    int64_t pong_us);

/* Periodic WS Ping scheduling & overdue Pong detection. Returns true if drain needed. */
bool cockpit_tp_schedule_ws_pings(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    int64_t now_us,
    int64_t pong_us);

/* Pop next control frame prioritizing Close over Ping across all active WS connections. */
bool cockpit_tp_pop_next_ctrl_frame(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    int64_t now_us,
    int *out_fd,
    uint16_t *out_close_code,
    bool *out_do_ping);

/* True when any active WS connection has a queued Close or Ping control frame. */
bool cockpit_tp_has_pending_ctrl(
    const cockpit_ws_conn_state_t *conns,
    uint32_t max_conns);

/* Single-ownership enqueue gate: refuses all outbound data/notify enqueues during drain. */
bool cockpit_tp_can_enqueue_outbound(bool draining, bool is_notify, bool has_httpd_req);

typedef enum {
    COCKPIT_HTTP_PREFLIGHT_ENQUEUE = 0,
    COCKPIT_HTTP_PREFLIGHT_HTTP_401,
    COCKPIT_HTTP_PREFLIGHT_HTTP_403,
    COCKPIT_HTTP_PREFLIGHT_JSON_ERROR,
    COCKPIT_HTTP_PREFLIGHT_AUTH_STATUS_FASTPATH,
} cockpit_http_preflight_action_t;

/* Context A HTTP POST /rpc preflight: validates envelope, session (Step 3), CSRF (Step 4),
 * and identifies auth.status fast-path before touching rpc_queue. Caller frees *out_req_id. */
cockpit_http_preflight_action_t cockpit_tp_preflight_http_rpc(
    const char *body,
    size_t body_len,
    size_t max_id_bytes,
    bool has_valid_session,
    const char *session_csrf_hex,
    const char *req_csrf_hdr,
    char **out_req_id,
    int32_t *out_err_code,
    const char **out_err_msg);

#ifdef __cplusplus
}
#endif
