#include "transport/esp_cockpit_transport_logic.h"

#include <string.h>
#include "core/esp_cockpit_osal.h"
#include "rpc/esp_cockpit_json_scan.h"

const char *cockpit_tp_http_status_str(uint16_t code)
{
    switch (code) {
    case 200u: return "200 OK";
    case 400u: return "400 Bad Request";
    case 401u: return "401 Unauthorized";
    case 403u: return "403 Forbidden";
    case 405u: return "405 Method Not Allowed";
    case 413u: return "413 Content Too Large";
    case 415u: return "415 Unsupported Media Type";
    case 429u: return "429 Too Many Requests";
    case 503u: return "503 Service Unavailable";
    default:   return "500 Internal Server Error";
    }
}

bool cockpit_tp_json_depth_within_limit(const char *buf, size_t len, uint32_t max_depth)
{
    if (buf == NULL) {
        return false;
    }
    uint32_t depth = 0u;
    bool in_str = false;
    bool esc = false;
    for (size_t i = 0u; i < len; i++) {
        const char ch = buf[i];
        if (in_str) {
            if (esc) {
                esc = false;
            } else if (ch == '\\') {
                esc = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }
        if (ch == '"') {
            in_str = true;
        } else if (ch == '{' || ch == '[') {
            depth++;
            if (depth > max_depth) {
                return false;
            }
        } else if (ch == '}' || ch == ']') {
            if (depth > 0u) {
                depth--;
            }
        }
    }
    return true;
}

static bool is_json_ws(char ch)
{
    return (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n');
}

static bool is_json_delim(char ch)
{
    return (is_json_ws(ch) || ch == ',' || ch == ':' || ch == '{' || ch == '}' || ch == '[' || ch == ']');
}

bool cockpit_tp_json_preflight_within_limits(
    const char *buf,
    size_t len,
    uint32_t max_depth,
    size_t max_tokens)
{
    if (buf == NULL || len == 0u || max_tokens == 0u) {
        return false;
    }
    uint32_t depth = 0u;
    size_t tokens = 0u;
    bool in_str = false;
    bool esc = false;
    for (size_t i = 0u; i < len; i++) {
        const char ch = buf[i];
        if (in_str) {
            if (esc) {
                esc = false;
            } else if (ch == '\\') {
                esc = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }
        if (is_json_ws(ch) || ch == ',' || ch == ':') {
            continue;
        }
        if (ch == '"') {
            tokens++;
            if (tokens > max_tokens) {
                return false;
            }
            in_str = true;
        } else if (ch == '{' || ch == '[') {
            depth++;
            tokens++;
            if (depth > max_depth || tokens > max_tokens) {
                return false;
            }
        } else if (ch == '}' || ch == ']') {
            if (depth > 0u) {
                depth--;
            }
        } else {
            /* Primitive token (number, true, false, null). */
            tokens++;
            if (tokens > max_tokens) {
                return false;
            }
            while ((i + 1u) < len && !is_json_delim(buf[i + 1u]) && buf[i + 1u] != '"') {
                i++;
            }
        }
    }
    return (tokens > 0u);
}

char *cockpit_tp_extract_json_id_light(const char *body, size_t len)
{
    if (body == NULL || len == 0u ||
        !cockpit_tp_json_preflight_within_limits(
            body, len, COCKPIT_JSON_MAX_DEPTH, COCKPIT_JSON_MAX_TOKENS)) {
        return NULL;
    }
    size_t start = 0u;
    while (start < len && is_json_ws(body[start])) {
        start++;
    }
    if (start >= len || body[start] != '{') {
        return NULL;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    char *out = NULL;
    const cJSON *id_n = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (cJSON_IsString(id_n) && id_n->valuestring != NULL && id_n->valuestring[0] != '\0') {
        out = (char *)cockpit_memdup(id_n->valuestring, strlen(id_n->valuestring) + 1u);
    }
    cJSON_Delete(root);
    return out;
}

char *cockpit_tp_build_json_result(const char *req_id, cJSON *result_obj, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0u;
    }
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        cJSON_Delete(result_obj);
        return NULL;
    }
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    if (req_id != NULL) {
        cJSON_AddStringToObject(root, "id", req_id);
    } else {
        cJSON_AddNullToObject(root, "id");
    }
    cJSON_AddItemToObject(root, "result", result_obj);
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed == NULL) {
        return NULL;
    }
    const size_t len = strlen(printed);
    char *buf = (char *)cockpit_memdup(printed, len + 1u);
    cJSON_free(printed);
    if (buf != NULL && out_len != NULL) {
        *out_len = len;
    }
    return buf;
}

char *cockpit_tp_build_json_error(const char *req_id, int32_t code, const char *message, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0u;
    }
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    if (req_id != NULL) {
        cJSON_AddStringToObject(root, "id", req_id);
    } else {
        cJSON_AddNullToObject(root, "id");
    }
    cJSON *err = cJSON_AddObjectToObject(root, "error");
    if (err == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddNumberToObject(err, "code", (double)code);
    cJSON_AddStringToObject(err, "message", (message != NULL) ? message : "error");
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed == NULL) {
        return NULL;
    }
    const size_t len = strlen(printed);
    char *buf = (char *)cockpit_memdup(printed, len + 1u);
    cJSON_free(printed);
    if (buf != NULL && out_len != NULL) {
        *out_len = len;
    }
    return buf;
}

bool cockpit_tp_inflight_add(
    char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS],
    const char *req_id,
    bool *out_duplicate)
{
    if (out_duplicate != NULL) {
        *out_duplicate = false;
    }
    if (slots == NULL || req_id == NULL) {
        return false;
    }
    int free_idx = -1;
    for (size_t i = 0u; i < COCKPIT_WS_MAX_INFLIGHT_IDS; i++) {
        if (slots[i] != NULL) {
            if (strcmp(slots[i], req_id) == 0) {
                if (out_duplicate != NULL) {
                    *out_duplicate = true;
                }
                return false;
            }
        } else if (free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx < 0) {
        return false;
    }
    char *copy = (char *)cockpit_memdup(req_id, strlen(req_id) + 1u);
    if (copy == NULL) {
        return false;
    }
    slots[free_idx] = copy;
    return true;
}

void cockpit_tp_inflight_remove(
    char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS],
    const char *req_id)
{
    if (slots == NULL || req_id == NULL) {
        return;
    }
    for (size_t i = 0u; i < COCKPIT_WS_MAX_INFLIGHT_IDS; i++) {
        if (slots[i] != NULL && strcmp(slots[i], req_id) == 0) {
            cockpit_free(slots[i]);
            slots[i] = NULL;
            return;
        }
    }
}

void cockpit_tp_inflight_clear(char *slots[COCKPIT_WS_MAX_INFLIGHT_IDS])
{
    if (slots == NULL) {
        return;
    }
    for (size_t i = 0u; i < COCKPIT_WS_MAX_INFLIGHT_IDS; i++) {
        cockpit_free(slots[i]);
        slots[i] = NULL;
    }
}

void cockpit_ws_reasm_reset(cockpit_ws_reasm_t *r)
{
    if (r == NULL) {
        return;
    }
    cockpit_free(r->buf);
    r->buf = NULL;
    r->len = 0u;
    r->cap = 0u;
    r->active = false;
}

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
    uint16_t *out_close_code)
{
    if (out_msg != NULL) {
        *out_msg = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_close_code != NULL) {
        *out_close_code = 0u;
    }
    if (r == NULL || out_msg == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len > 0u && data == NULL) {
        if (out_close_code != NULL) {
            *out_close_code = 1002u;
        }
        return ESP_ERR_INVALID_ARG;
    }

    if (is_text) {
        if (r->active) {
            if (out_close_code != NULL) {
                *out_close_code = 1002u;
            }
            return ESP_ERR_INVALID_STATE;
        }
        if (len > max_request_bytes) {
            if (out_close_code != NULL) {
                *out_close_code = 1009u;
            }
            return ESP_ERR_INVALID_SIZE;
        }
        const size_t init_cap = final ? (len + 1u) : ((len + 1u < 256u) ? 256u : (len + 1u));
        const size_t max_cap = max_request_bytes + 1u;
        const size_t alloc_cap = (init_cap > max_cap) ? max_cap : init_cap;
        uint8_t *buf = (uint8_t *)cockpit_alloc_psram_preferred(alloc_cap);
        if (buf == NULL) {
            return ESP_ERR_NO_MEM;
        }
        if (len > 0u) {
            memcpy(buf, data, len);
        }
        buf[len] = '\0';
        if (final) {
            *out_msg = (char *)buf;
            *out_len = len;
        } else {
            r->buf = buf;
            r->len = len;
            r->cap = alloc_cap;
            r->active = true;
        }
        return ESP_OK;
    }

    if (is_continue) {
        if (!r->active) {
            if (out_close_code != NULL) {
                *out_close_code = 1002u;
            }
            return ESP_ERR_INVALID_STATE;
        }
        if (len > max_request_bytes || r->len > max_request_bytes - len) {
            if (out_close_code != NULL) {
                *out_close_code = 1009u;
            }
            return ESP_ERR_INVALID_SIZE;
        }
        const size_t new_len = r->len + len;
        const size_t needed = new_len + 1u;
        uint8_t *target = r->buf;
        size_t new_cap = r->cap;
        if (target == NULL || needed > r->cap) {
            const size_t max_cap = max_request_bytes + 1u;
            size_t grown = (r->cap > 0u && r->cap <= (SIZE_MAX / 2u)) ? (r->cap * 2u) : 256u;
            if (grown < needed) {
                grown = needed;
            }
            if (grown > max_cap) {
                grown = max_cap;
            }
            uint8_t *merged = (uint8_t *)cockpit_alloc_psram_preferred(grown);
            if (merged == NULL) {
                return ESP_ERR_NO_MEM;
            }
            if (r->len > 0u && r->buf != NULL) {
                memcpy(merged, r->buf, r->len);
            }
            cockpit_free(r->buf);
            target = merged;
            new_cap = grown;
        }
        if (len > 0u) {
            memcpy(target + r->len, data, len);
        }
        target[new_len] = '\0';
        if (final) {
            r->buf = NULL;
            r->len = 0u;
            r->cap = 0u;
            r->active = false;
            *out_msg = (char *)target;
            *out_len = new_len;
        } else {
            r->buf = target;
            r->len = new_len;
            r->cap = new_cap;
        }
        return ESP_OK;
    }

    if (out_close_code != NULL) {
        *out_close_code = 1002u;
    }
    return ESP_ERR_INVALID_ARG;
}

bool cockpit_tp_sweep_sessions_and_pongs(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    cockpit_session_mgr_t *session_mgr,
    int64_t now_us,
    int64_t pong_us)
{
    if (conns == NULL || session_mgr == NULL) {
        return false;
    }
    (void)cockpit_session_reap_expired(session_mgr, now_us);
    bool need_drain = false;
    for (uint32_t i = 0u; i < max_conns; i++) {
        cockpit_ws_conn_state_t *c = &conns[i];
        if (c->active && c->is_ws && !c->ws_closing) {
            if (!cockpit_session_validate(
                    session_mgr, c->session_id_hex, COCKPIT_SESSION_HEX_LEN, false, now_us, NULL)) {
                c->pending_close_code = 4401u;
                need_drain = true;
            } else if (c->awaiting_pong && (now_us - c->ping_sent_us) >= pong_us) {
                c->pending_close_code = 1001u;
                need_drain = true;
            }
        }
    }
    return need_drain;
}

bool cockpit_tp_schedule_ws_pings(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    int64_t now_us,
    int64_t pong_us)
{
    if (conns == NULL) {
        return false;
    }
    bool need_drain = false;
    for (uint32_t i = 0u; i < max_conns; i++) {
        cockpit_ws_conn_state_t *c = &conns[i];
        if (c->active && c->is_ws && !c->ws_closing && c->pending_close_code == 0u) {
            if (c->awaiting_pong) {
                if ((now_us - c->ping_sent_us) >= pong_us) {
                    c->pending_close_code = 1001u;
                    need_drain = true;
                }
            } else if (!c->pending_ping) {
                c->pending_ping = true;
                need_drain = true;
            }
        }
    }
    return need_drain;
}

bool cockpit_tp_pop_next_ctrl_frame(
    cockpit_ws_conn_state_t *conns,
    uint32_t max_conns,
    int64_t now_us,
    int *out_fd,
    uint16_t *out_close_code,
    bool *out_do_ping)
{
    if (conns == NULL || out_fd == NULL || out_close_code == NULL || out_do_ping == NULL) {
        return false;
    }
    *out_fd = -1;
    *out_close_code = 0u;
    *out_do_ping = false;

    /* Pass 1: Close frames always preempt Ping frames across all connections. */
    for (uint32_t i = 0u; i < max_conns; i++) {
        cockpit_ws_conn_state_t *c = &conns[i];
        if (c->active && c->is_ws && c->pending_close_code != 0u) {
            *out_fd = c->fd;
            *out_close_code = c->pending_close_code;
            c->pending_close_code = 0u;
            c->ws_closing = true;
            return true;
        }
    }
    /* Pass 2: Ping frames; record ping_sent_us at actual send time. */
    for (uint32_t i = 0u; i < max_conns; i++) {
        cockpit_ws_conn_state_t *c = &conns[i];
        if (c->active && c->is_ws && c->pending_ping && !c->ws_closing) {
            *out_fd = c->fd;
            *out_do_ping = true;
            c->pending_ping = false;
            c->awaiting_pong = true;
            c->ping_sent_us = now_us;
            return true;
        }
    }
    return false;
}

bool cockpit_tp_has_pending_ctrl(
    const cockpit_ws_conn_state_t *conns,
    uint32_t max_conns)
{
    if (conns == NULL) {
        return false;
    }
    for (uint32_t i = 0u; i < max_conns; i++) {
        if (conns[i].active && conns[i].is_ws &&
            (conns[i].pending_close_code != 0u || conns[i].pending_ping)) {
            return true;
        }
    }
    return false;
}

bool cockpit_tp_can_enqueue_outbound(bool draining, bool is_notify, bool has_httpd_req)
{
    /* Callers retain ownership of payload and httpd_req whenever false is returned. */
    if (draining && !is_notify && has_httpd_req) {
        return false;
    }
    return true;
}
