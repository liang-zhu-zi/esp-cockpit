#include "security/esp_cockpit_session.h"

#include <string.h>
#include "core/esp_cockpit_osal.h"
#include "security/esp_cockpit_crypto.h"

static bool session_is_expired(const cockpit_session_entry_t *s, int64_t now_us)
{
    if (!s->active) {
        return true;
    }
    if ((now_us - s->created_us) >= COCKPIT_SESSION_ABSOLUTE_US) {
        return true;
    }
    if ((now_us - s->last_active_us) >= COCKPIT_SESSION_IDLE_US) {
        return true;
    }
    return false;
}

static void session_clear_slot(cockpit_session_entry_t *s)
{
    cockpit_zeroize(s->session_id_hex, sizeof(s->session_id_hex));
    cockpit_zeroize(s->csrf_hex, sizeof(s->csrf_hex));
    s->active = false;
    s->created_us = 0;
    s->last_active_us = 0;
    s->lru_seq = 0u;
}

esp_err_t cockpit_session_mgr_init(
    cockpit_session_mgr_t *mgr,
    uint32_t max_sessions,
    uint32_t max_attempts_per_min,
    uint32_t login_failure_window_ms,
    uint32_t max_login_delay_ms)
{
    if (mgr == NULL || max_sessions == 0u || max_attempts_per_min == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(mgr, 0, sizeof(*mgr));

    mgr->sessions = (cockpit_session_entry_t *)cockpit_calloc_psram_preferred(
        max_sessions, sizeof(cockpit_session_entry_t));
    if (mgr->sessions == NULL) {
        return ESP_ERR_NO_MEM;
    }
    mgr->attempt_ring_us = (int64_t *)cockpit_calloc_psram_preferred(
        max_attempts_per_min, sizeof(int64_t));
    if (mgr->attempt_ring_us == NULL) {
        cockpit_free(mgr->sessions);
        mgr->sessions = NULL;
        return ESP_ERR_NO_MEM;
    }

    mgr->max_sessions = max_sessions;
    mgr->max_attempts_per_min = max_attempts_per_min;
    mgr->login_failure_window_ms = login_failure_window_ms;
    mgr->max_login_delay_ms = max_login_delay_ms;
    mgr->next_lru_seq = 1u;
    return ESP_OK;
}

void cockpit_session_mgr_deinit(cockpit_session_mgr_t *mgr)
{
    if (mgr == NULL) {
        return;
    }
    if (mgr->sessions != NULL) {
        for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
            session_clear_slot(&mgr->sessions[i]);
        }
        cockpit_free(mgr->sessions);
    }
    cockpit_free(mgr->attempt_ring_us);
    memset(mgr, 0, sizeof(*mgr));
}

esp_err_t cockpit_session_create(
    cockpit_session_mgr_t *mgr,
    int64_t now_us,
    char out_session_hex[COCKPIT_SESSION_HEX_LEN + 1u],
    char out_csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u],
    bool *out_evicted,
    char out_evicted_session_hex[COCKPIT_SESSION_HEX_LEN + 1u])
{
    if (mgr == NULL || mgr->sessions == NULL ||
        out_session_hex == NULL || out_csrf_hex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_evicted != NULL) {
        *out_evicted = false;
    }
    if (out_evicted_session_hex != NULL) {
        out_evicted_session_hex[0] = '\0';
    }

    uint8_t sid_raw[COCKPIT_SESSION_ID_BYTES];
    uint8_t csrf_raw[COCKPIT_CSRF_TOKEN_BYTES];
    esp_err_t err = cockpit_random_bytes(sid_raw, sizeof(sid_raw));
    if (err != ESP_OK) {
        return err;
    }
    err = cockpit_random_bytes(csrf_raw, sizeof(csrf_raw));
    if (err != ESP_OK) {
        cockpit_zeroize(sid_raw, sizeof(sid_raw));
        return err;
    }

    /* Reap expired sessions first; pick free slot or LRU active slot. */
    uint32_t target = 0u;
    bool found_free = false;
    uint64_t oldest_lru = UINT64_MAX;
    uint32_t lru_idx = 0u;

    for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
        if (mgr->sessions[i].active && session_is_expired(&mgr->sessions[i], now_us)) {
            session_clear_slot(&mgr->sessions[i]);
        }
        if (!mgr->sessions[i].active && !found_free) {
            target = i;
            found_free = true;
        } else if (mgr->sessions[i].active && mgr->sessions[i].lru_seq < oldest_lru) {
            oldest_lru = mgr->sessions[i].lru_seq;
            lru_idx = i;
        }
    }

    if (!found_free) {
        target = lru_idx;
        if (out_evicted != NULL) {
            *out_evicted = true;
        }
        if (out_evicted_session_hex != NULL) {
            memcpy(out_evicted_session_hex,
                   mgr->sessions[target].session_id_hex,
                   COCKPIT_SESSION_HEX_LEN + 1u);
        }
        session_clear_slot(&mgr->sessions[target]);
    }

    cockpit_session_entry_t *slot = &mgr->sessions[target];
    (void)cockpit_hex_encode_lower(sid_raw, sizeof(sid_raw), slot->session_id_hex, sizeof(slot->session_id_hex));
    (void)cockpit_hex_encode_lower(csrf_raw, sizeof(csrf_raw), slot->csrf_hex, sizeof(slot->csrf_hex));
    cockpit_zeroize(sid_raw, sizeof(sid_raw));
    cockpit_zeroize(csrf_raw, sizeof(csrf_raw));

    slot->active = true;
    slot->created_us = now_us;
    slot->last_active_us = now_us;
    slot->lru_seq = mgr->next_lru_seq++;

    memcpy(out_session_hex, slot->session_id_hex, COCKPIT_SESSION_HEX_LEN + 1u);
    memcpy(out_csrf_hex, slot->csrf_hex, COCKPIT_CSRF_HEX_LEN + 1u);
    return ESP_OK;
}

bool cockpit_session_validate(
    cockpit_session_mgr_t *mgr,
    const char *session_hex,
    size_t session_hex_len,
    bool renew_idle,
    int64_t now_us,
    char out_csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u])
{
    if (mgr == NULL || mgr->sessions == NULL ||
        session_hex == NULL || session_hex_len != COCKPIT_SESSION_HEX_LEN) {
        return false;
    }

    int match_idx = -1;
    for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
        cockpit_session_entry_t *s = &mgr->sessions[i];
        if (!s->active) {
            continue;
        }
        if (session_is_expired(s, now_us)) {
            session_clear_slot(s);
            continue;
        }
        if (cockpit_ct_memcmp(s->session_id_hex, session_hex, COCKPIT_SESSION_HEX_LEN) == 0) {
            match_idx = (int)i;
        }
    }

    if (match_idx < 0) {
        return false;
    }

    cockpit_session_entry_t *matched = &mgr->sessions[match_idx];
    if (renew_idle) {
        matched->last_active_us = now_us;
        matched->lru_seq = mgr->next_lru_seq++;
    }
    if (out_csrf_hex != NULL) {
        memcpy(out_csrf_hex, matched->csrf_hex, COCKPIT_CSRF_HEX_LEN + 1u);
    }
    return true;
}

bool cockpit_session_verify_csrf(
    const char *expected_csrf_hex,
    const char *supplied_csrf_hex,
    size_t supplied_len)
{
    if (expected_csrf_hex == NULL || supplied_csrf_hex == NULL ||
        supplied_len != COCKPIT_CSRF_HEX_LEN) {
        return false;
    }
    return (cockpit_ct_memcmp(expected_csrf_hex, supplied_csrf_hex, COCKPIT_CSRF_HEX_LEN) == 0);
}

bool cockpit_session_revoke(
    cockpit_session_mgr_t *mgr,
    const char *session_hex,
    size_t session_hex_len)
{
    if (mgr == NULL || mgr->sessions == NULL ||
        session_hex == NULL || session_hex_len != COCKPIT_SESSION_HEX_LEN) {
        return false;
    }
    int match_idx = -1;
    for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
        if (mgr->sessions[i].active &&
            cockpit_ct_memcmp(mgr->sessions[i].session_id_hex, session_hex, COCKPIT_SESSION_HEX_LEN) == 0) {
            match_idx = (int)i;
        }
    }
    if (match_idx < 0) {
        return false;
    }
    session_clear_slot(&mgr->sessions[match_idx]);
    return true;
}

uint32_t cockpit_session_revoke_all(cockpit_session_mgr_t *mgr)
{
    if (mgr == NULL || mgr->sessions == NULL) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
        if (mgr->sessions[i].active) {
            session_clear_slot(&mgr->sessions[i]);
            count++;
        }
    }
    return count;
}

uint32_t cockpit_session_reap_expired(cockpit_session_mgr_t *mgr, int64_t now_us)
{
    if (mgr == NULL || mgr->sessions == NULL) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < mgr->max_sessions; i++) {
        if (mgr->sessions[i].active && session_is_expired(&mgr->sessions[i], now_us)) {
            session_clear_slot(&mgr->sessions[i]);
            count++;
        }
    }
    return count;
}

static bool is_hex_char(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool cockpit_parse_cookie_session_header(
    const char *hdr,
    char out_hex[COCKPIT_SESSION_HEX_LEN + 1u])
{
    static const char k_name[] = "esp_cockpit_session";
    static const size_t k_name_len = sizeof(k_name) - 1u;

    if (hdr == NULL || out_hex == NULL) {
        return false;
    }

    size_t match_count = 0u;
    const char *matched_val = NULL;
    const char *p = hdr;

    while (*p != '\0') {
        const char *semi = strchr(p, ';');
        const char *tok_end = (semi != NULL) ? semi : (p + strlen(p));
        const char *tok_start = p;

        while (tok_start < tok_end && (*tok_start == ' ' || *tok_start == '\t')) {
            tok_start++;
        }
        while (tok_end > tok_start && (tok_end[-1] == ' ' || tok_end[-1] == '\t')) {
            tok_end--;
        }

        const char *eq = (const char *)memchr(tok_start, '=', (size_t)(tok_end - tok_start));
        if (eq != NULL) {
            const char *name_end = eq;
            while (name_end > tok_start && (name_end[-1] == ' ' || name_end[-1] == '\t')) {
                name_end--;
            }
            const size_t name_len = (size_t)(name_end - tok_start);
            if (name_len == k_name_len && memcmp(tok_start, k_name, k_name_len) == 0) {
                match_count++;
                if (match_count > 1u) {
                    return false;
                }
                const char *val_start = eq + 1;
                while (val_start < tok_end && (*val_start == ' ' || *val_start == '\t')) {
                    val_start++;
                }
                const size_t val_len = (size_t)(tok_end - val_start);
                if (val_len != COCKPIT_SESSION_HEX_LEN) {
                    return false;
                }
                for (size_t i = 0u; i < COCKPIT_SESSION_HEX_LEN; i++) {
                    if (!is_hex_char(val_start[i])) {
                        return false;
                    }
                }
                matched_val = val_start;
            }
        }

        if (semi == NULL) {
            break;
        }
        p = semi + 1;
    }

    if (match_count != 1u || matched_val == NULL) {
        return false;
    }
    memcpy(out_hex, matched_val, COCKPIT_SESSION_HEX_LEN);
    out_hex[COCKPIT_SESSION_HEX_LEN] = '\0';
    return true;
}

bool cockpit_login_allow_attempt(cockpit_session_mgr_t *mgr, int64_t now_us)
{
    if (mgr == NULL || mgr->attempt_ring_us == NULL) {
        return false;
    }
    if (now_us < mgr->next_allowed_login_us) {
        return false;
    }

    const int64_t one_min_us = 60LL * 1000000LL;
    uint32_t recent = 0u;
    for (uint32_t i = 0u; i < mgr->attempt_count; i++) {
        if ((now_us - mgr->attempt_ring_us[i]) < one_min_us) {
            recent++;
        }
    }
    if (recent >= mgr->max_attempts_per_min) {
        return false;
    }

    mgr->attempt_ring_us[mgr->attempt_head] = now_us;
    mgr->attempt_head = (mgr->attempt_head + 1u) % mgr->max_attempts_per_min;
    if (mgr->attempt_count < mgr->max_attempts_per_min) {
        mgr->attempt_count++;
    }
    return true;
}

void cockpit_login_record_failure(cockpit_session_mgr_t *mgr, int64_t now_us)
{
    if (mgr == NULL) {
        return;
    }
    const int64_t win_us = (int64_t)mgr->login_failure_window_ms * 1000LL;
    if (mgr->consecutive_failures == 0u ||
        (win_us > 0 && (now_us - mgr->failure_window_start_us) >= win_us)) {
        mgr->consecutive_failures = 1u;
    } else {
        mgr->consecutive_failures++;
    }
    /* Slide the failure window from the most recent failure. */
    mgr->failure_window_start_us = now_us;

    if (mgr->consecutive_failures >= 4u) {
        uint32_t shift = mgr->consecutive_failures - 4u;
        if (shift > 8u) {
            shift = 8u;
        }
        uint32_t delay_ms = 500u << shift;
        if (delay_ms > mgr->max_login_delay_ms) {
            delay_ms = mgr->max_login_delay_ms;
        }
        mgr->next_allowed_login_us = now_us + ((int64_t)delay_ms * 1000LL);
    }
}

void cockpit_login_record_success(cockpit_session_mgr_t *mgr)
{
    if (mgr == NULL) {
        return;
    }
    mgr->consecutive_failures = 0u;
    mgr->failure_window_start_us = 0;
    mgr->next_allowed_login_us = 0;
}
