#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_SESSION_ID_BYTES      32u
#define COCKPIT_SESSION_HEX_LEN       64u
#define COCKPIT_CSRF_TOKEN_BYTES      32u
#define COCKPIT_CSRF_HEX_LEN          64u
#define COCKPIT_SESSION_IDLE_US       (30LL * 60LL * 1000000LL)
#define COCKPIT_SESSION_ABSOLUTE_US   (24LL * 60LL * 60LL * 1000000LL)

typedef struct {
    bool active;
    char session_id_hex[COCKPIT_SESSION_HEX_LEN + 1u];
    char csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u];
    int64_t created_us;
    int64_t last_active_us;
    uint64_t lru_seq;
} cockpit_session_entry_t;

typedef struct {
    cockpit_session_entry_t *sessions;
    uint32_t max_sessions;
    uint64_t next_lru_seq;

    /* Non-blocking anti-brute-force rate limiter and cooldown window. */
    int64_t *attempt_ring_us;
    uint32_t max_attempts_per_min;
    uint32_t attempt_head;
    uint32_t attempt_count;

    uint32_t login_failure_window_ms;
    uint32_t max_login_delay_ms;
    uint32_t consecutive_failures;
    int64_t failure_window_start_us;
    int64_t next_allowed_login_us;
} cockpit_session_mgr_t;

esp_err_t cockpit_session_mgr_init(
    cockpit_session_mgr_t *mgr,
    uint32_t max_sessions,
    uint32_t max_attempts_per_min,
    uint32_t login_failure_window_ms,
    uint32_t max_login_delay_ms);

void cockpit_session_mgr_deinit(cockpit_session_mgr_t *mgr);

/* Create a new session with CSPRNG session ID and CSRF token.
 * Evicts the least-recently-used session when full (sets *out_evicted = true). */
esp_err_t cockpit_session_create(
    cockpit_session_mgr_t *mgr,
    int64_t now_us,
    char out_session_hex[COCKPIT_SESSION_HEX_LEN + 1u],
    char out_csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u],
    bool *out_evicted,
    char out_evicted_session_hex[COCKPIT_SESSION_HEX_LEN + 1u]);

/* Constant-time session lookup with idle (30 min) and absolute (24 h) expiry checks.
 * Pass renew_idle = false for auth.session.get, operation.get, and WS Ping/Pong. */
bool cockpit_session_validate(
    cockpit_session_mgr_t *mgr,
    const char *session_hex,
    size_t session_hex_len,
    bool renew_idle,
    int64_t now_us,
    char out_csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u]);

/* Constant-time CSRF verification against an active session's token. */
bool cockpit_session_verify_csrf(
    const char *expected_csrf_hex,
    const char *supplied_csrf_hex,
    size_t supplied_len);

/* Remove a single session (logout). Returns true if found and removed. */
bool cockpit_session_revoke(
    cockpit_session_mgr_t *mgr,
    const char *session_hex,
    size_t session_hex_len);

/* Remove all active sessions (password change or factory reset). Returns count revoked. */
uint32_t cockpit_session_revoke_all(cockpit_session_mgr_t *mgr);

/* Reap sessions that have exceeded idle (30 min) or absolute (24 h) lifetime. */
uint32_t cockpit_session_reap_expired(cockpit_session_mgr_t *mgr, int64_t now_us);

/* Parse HTTP Cookie header strictly: exact name match for esp_cockpit_session,
 * reject duplicate Cookie Tossing, and require exact 64 hex characters. */
bool cockpit_parse_cookie_session_header(
    const char *hdr,
    char out_hex[COCKPIT_SESSION_HEX_LEN + 1u]);

/* Check global per-minute rate limit and progressive cooldown window without sleeping. */
bool cockpit_login_allow_attempt(cockpit_session_mgr_t *mgr, int64_t now_us);

/* Record a failed password verification (updates progressive cooldown). */
void cockpit_login_record_failure(cockpit_session_mgr_t *mgr, int64_t now_us);

/* Reset failure counter and cooldown after a successful login. */
void cockpit_login_record_success(cockpit_session_mgr_t *mgr);

#ifdef __cplusplus
}
#endif
