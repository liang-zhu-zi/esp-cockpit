#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    COCKPIT_KDF_NONE = 0,
    COCKPIT_KDF_INIT = 1,
    COCKPIT_KDF_LOGIN = 2,
    COCKPIT_KDF_PW_CHANGE = 3,
} cockpit_kdf_handoff_kind_t;

typedef struct {
    bool is_ws;
    uint32_t conn_slot;             /* WSS connection slot for subscribe/unsubscribe */
    uint64_t conn_gen;              /* Monotonic connection generation */
    const char *http_method;        /* e.g. "POST" (ignored when is_ws == true) */
    const char *origin_hdr;         /* Required on HTTP POST /rpc */
    const char *content_type_hdr;   /* Required on HTTP POST /rpc */
    const char *csrf_hdr;           /* Required for state-changing HTTP RPCs */
    bool has_valid_session;
    const char *session_id_hex;     /* Active session ID hex for logout/revocation */
    const char *session_csrf_token; /* Expected CSRF hex for active session */
    const char *body;
    size_t body_len;
} cockpit_rpc_req_ctx_t;

typedef struct {
    uint16_t http_status;           /* 200, 202, 401, 403, 405, 413, 415, 429, 503 */
    bool suppress_response;         /* True for valid WSS Notification (no id) */
    uint16_t close_ws_code;         /* 0 or RFC 6455 close code (e.g. 1009) */
    char *json_body;                /* Caller-owned buffer populated with JSON response */
    size_t json_body_cap;
    size_t json_body_len;
    char *followup_json;            /* Optional heap-allocated FI-01 follow-up report (cockpit_free) */
    size_t followup_json_len;
    bool trigger_tls_reload;        /* Set on READY cert.import response */
    bool clear_session_cookie;      /* Emit expired Set-Cookie (auth.logout) */
    bool revoke_caller_ws;          /* Close caller session WSS conns with 4401 */
    bool renew_session_idle;        /* True only on successful user business/op RPC */
    cockpit_kdf_handoff_kind_t kdf_kind;
    char *kdf_req_id;
    char kdf_pw_primary[129];
    size_t kdf_pw_primary_len;
    char kdf_pw_secondary[129];
    size_t kdf_pw_secondary_len;
} cockpit_rpc_resp_t;

/* Zeroize any normalized password material staged in resp for Context B handoff. */
void cockpit_rpc_resp_clear_secrets(cockpit_rpc_resp_t *resp);

/* Pure-logic request pipeline (Step 1..5 + deterministic RPC execution).
 * Does not touch httpd_req_t or run blocking PBKDF2. */
esp_err_t cockpit_rpc_process_request(
    esp_cockpit_handle_t inst,
    const cockpit_rpc_req_ctx_t *req,
    cockpit_rpc_resp_t *resp);

/* Helper exposed for unit testing exact Origin matching. */
bool cockpit_rpc_origin_matches(
    const char *origin_hdr,
    const char *device_hostname,
    uint16_t https_port);

/* Shared HTTP/RPC validation helpers (SSOT for Context A preflight & Context C dispatch). */
bool cockpit_rpc_content_type_is_json(const char *ct);
bool cockpit_rpc_is_public_method(const char *method);
bool cockpit_rpc_is_csrf_exempt_readonly_method(const char *method);

#ifdef __cplusplus
}
#endif
