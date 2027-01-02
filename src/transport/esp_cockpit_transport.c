#include "esp_cockpit_internal.h"

#include <string.h>

#ifdef ESP_PLATFORM

#include <ctype.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/inet.h"
#include "mbedtls/ssl_ciphersuites.h"
#include "rpc/esp_cockpit_json_scan.h"
#include "rpc/esp_cockpit_rpc_dispatch.h"
#include "security/esp_cockpit_audit.h"
#include "security/esp_cockpit_ecwp.h"
#include "security/esp_cockpit_kdf.h"
#include "security/esp_cockpit_pki.h"
#include "security/esp_cockpit_store_nvs.h"
#include "transport/esp_cockpit_recovery_html.h"
#include "transport/esp_cockpit_transport_logic.h"
#if CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
#include "esp_wifi.h"
#endif

static const char *TAG = "esp_cockpit_tp";

#define OUTBOUND_DRAIN_BUDGET   8u
#define REC_AP_IF_KEY           "esp_cockpit_rec_ap"
#define REC_AP_IP_STR           "192.168.4.1"
#define WEB_STOP_BIT            BIT0
#define WORKER_DONE_BIT         BIT1
#define KDF0_DONE_BIT           BIT2
#define KDF1_DONE_BIT           BIT3

/* Static zero-terminated ECDHE + AEAD cipher whitelist (TLS 1.3 + TLS 1.2). */
static const int k_cockpit_ciphersuites[] = {
#if defined(MBEDTLS_TLS1_3_AES_128_GCM_SHA256)
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
#endif
#if defined(MBEDTLS_TLS1_3_AES_256_GCM_SHA384)
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
#endif
#if defined(MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256)
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
#endif
    0
};

/* Global process-wide active web service quota (L0), statically initialized. */
static portMUX_TYPE s_web_quota_spin = portMUX_INITIALIZER_UNLOCKED;
static bool s_web_quota_in_use = false;

static bool web_quota_acquire(void)
{
    portENTER_CRITICAL(&s_web_quota_spin);
    const bool ok = !s_web_quota_in_use;
    if (ok) {
        s_web_quota_in_use = true;
    }
    portEXIT_CRITICAL(&s_web_quota_spin);
    return ok;
}

static void web_quota_release(void)
{
    portENTER_CRITICAL(&s_web_quota_spin);
    s_web_quota_in_use = false;
    portEXIT_CRITICAL(&s_web_quota_spin);
}

typedef enum {
    KDF_JOB_INIT = 1,
    KDF_JOB_LOGIN = 2,
    KDF_JOB_PW_CHANGE = 3,
} kdf_job_kind_t;

typedef cockpit_ws_conn_state_t tp_conn_t;

typedef struct {
    bool is_ws;
    bool is_notify;
    int fd;
    uint32_t conn_slot;
    uint64_t conn_gen;
    uint32_t sub_slot;
    uint64_t sub_gen;
    httpd_req_t *httpd_req;
    char *payload;
    size_t payload_len;
    uint16_t http_status;
    char set_cookie[192];
    bool close_after_send;
    bool trigger_tls_reload;
} tp_outbound_msg_t;

typedef struct {
    bool is_ws;
    int fd;
    uint32_t conn_slot;
    uint64_t conn_gen;
    httpd_req_t *httpd_req;
    int64_t enqueue_us;
    char req_content_type[64];
    char req_csrf_hdr[COCKPIT_CSRF_HEX_LEN + 2u];
    char session_id_hex[COCKPIT_SESSION_HEX_LEN + 1u];
    char session_csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u];
    bool has_valid_session;
    char *ws_inflight_id; /* Owned copy; matched and removed under L6 */
    char *body;
    size_t body_len;
} tp_rpc_job_t;

typedef struct {
    httpd_req_t *httpd_req;
    uint64_t expected_cred_gen;
    char *req_id; /* Owned heap string transferred from cockpit_rpc_resp_t */
    char caller_session_hex[COCKPIT_SESSION_HEX_LEN + 1u];
    kdf_job_kind_t kind;
    char pw_primary[COCKPIT_PASSWORD_MAX_LEN + 1u];
    size_t pw_primary_len;
    char pw_secondary[COCKPIT_PASSWORD_MAX_LEN + 1u];
    size_t pw_secondary_len;
} tp_kdf_job_t;

typedef struct {
    esp_cockpit_handle_t inst;
    uint8_t idx;
} tp_kdf_task_arg_t;

typedef struct {
    esp_cockpit_handle_t inst;
    cockpit_nvs_store_t nvs;
    httpd_handle_t https_hd;
    httpd_handle_t rec_hd;
    esp_netif_t *rec_ap_netif;
    bool owns_wifi_driver;
    struct ifreq bind_ifr;
    bool has_bind_if;
    struct ifreq rec_ap_ifr;

    tp_conn_t *conns;
    uint32_t max_conns;
    uint32_t active_http_conns;
    uint32_t active_ws_conns;

    QueueHandle_t rpc_queue;
    size_t rpc_queued_bytes;
    QueueHandle_t kdf_queue;
    QueueHandle_t outbound_resp_queue;
    QueueHandle_t outbound_notify_queue;
    QueueHandle_t req_reclaim_queue;
    QueueHandle_t event_queue;
    bool outbound_drain_scheduled;
    volatile int32_t in_http_rpc_ingress;
    volatile int32_t pending_async_reqs;
    volatile int32_t in_flight_kdf;
    bool worker_busy; /* Protected by L6 rpc_queue_lock */
    volatile bool worker_exit;
    volatile bool kdf_exit;

    /* Sticky control flags protected by L2 state_lock (avoids A<->D cmd_queue deadlock). */
    bool cmd_eval_web;
    bool cmd_reload_tls;
    bool cmd_enter_recovery;
    bool cmd_exit_recovery;
    bool cmd_stop;
    bool draining;
    bool https_stopping;
    bool web_quota_held;
    esp_cockpit_recovery_window_config_t rec_cfg;
    char rec_ssid_buf[33];
    char rec_pass_buf[64];
    int64_t rec_deadline_us;
    int64_t last_ws_ping_us;
    int64_t last_sess_sweep_us;

    TaskHandle_t lifecycle_task;
    TaskHandle_t worker_task;
    TaskHandle_t kdf_tasks[2];
    tp_kdf_task_arg_t kdf_args[2];
    uint32_t kdf_task_count;
    EventGroupHandle_t events;
} cockpit_transport_t;

static inline cockpit_transport_t *get_tp(esp_cockpit_handle_t inst)
{
    return (inst != NULL) ? (cockpit_transport_t *)inst->transport : NULL;
}

static void dispatch_event_now(esp_cockpit_handle_t inst, const esp_cockpit_event_data_t *ev)
{
    cockpit_event_slot_t snap[COCKPIT_MAX_EVENT_HANDLERS];
    cockpit_mutex_lock(&inst->state_lock);
    memcpy(snap, inst->event_handlers, sizeof(snap));
    cockpit_mutex_unlock(&inst->state_lock);
    for (size_t i = 0u; i < COCKPIT_MAX_EVENT_HANDLERS; i++) {
        if (snap[i].handler != NULL) {
            snap[i].handler(inst, ev, snap[i].user_ctx);
        }
    }
}

static void pump_event_queue(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL || tp->event_queue == NULL) {
        return;
    }
    esp_cockpit_event_data_t ev;
    while (xQueueReceive(tp->event_queue, &ev, 0) == pdTRUE) {
        dispatch_event_now(inst, &ev);
    }
}

void cockpit_transport_dispatch_event(esp_cockpit_handle_t inst, const esp_cockpit_event_data_t *ev)
{
    if (inst == NULL || ev == NULL) {
        return;
    }
    cockpit_transport_t *tp = get_tp(inst);
    if (tp != NULL && tp->lifecycle_task != NULL && tp->event_queue != NULL &&
        xTaskGetCurrentTaskHandle() != tp->lifecycle_task) {
        if (xQueueSend(tp->event_queue, ev, 0) == pdTRUE) {
            xTaskNotifyGive(tp->lifecycle_task);
            return;
        }
    }
    dispatch_event_now(inst, ev);
}

bool cockpit_transport_is_internal_task(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return false;
    }
    const TaskHandle_t cur = xTaskGetCurrentTaskHandle();
    if (cur == NULL) {
        return false;
    }
    bool match = false;
    cockpit_mutex_lock(&inst->state_lock);
    cockpit_transport_t *tp = get_tp(inst);
    if (tp != NULL) {
        match = (cur == tp->lifecycle_task || cur == tp->worker_task);
        for (uint32_t i = 0u; !match && i < tp->kdf_task_count; i++) {
            if (cur == tp->kdf_tasks[i]) {
                match = true;
            }
        }
    }
    cockpit_mutex_unlock(&inst->state_lock);
    return match;
}

static void free_zeroized_buf(char *p, size_t len)
{
    if (p != NULL) {
        if (len > 0u) {
            cockpit_zeroize(p, len);
        }
        cockpit_free(p);
    }
}

static void emit_state_change(
    esp_cockpit_handle_t inst,
    esp_cockpit_state_t old_st,
    esp_cockpit_state_t new_st,
    esp_err_t last_err)
{
    if (old_st == new_st) {
        return;
    }
    esp_cockpit_event_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = ESP_COCKPIT_EVENT_STATE_CHANGED;
    ev.data.state_changed.old_state = old_st;
    ev.data.state_changed.new_state = new_st;
    ev.data.state_changed.last_error = last_err;
    cockpit_transport_dispatch_event(inst, &ev);
}

static void set_security_headers_https(httpd_req_t *req, uint16_t https_port)
{
    (void)httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    (void)httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    (void)httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    if (https_port == 443u) {
        (void)httpd_resp_set_hdr(req, "Strict-Transport-Security", "max-age=31536000");
    }
}

static void send_early_reject_and_close(httpd_req_t *req, const char *status, const char *body)
{
    (void)httpd_resp_set_status(req, status);
    (void)httpd_resp_set_type(req, "application/json");
    (void)httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    (void)httpd_resp_set_hdr(req, "Connection", "close");
    (void)httpd_resp_send(req, (body != NULL) ? body : "", (body != NULL) ? HTTPD_RESP_USE_STRLEN : 0);
}

static void send_early_reject_https_and_close(
    httpd_req_t *req,
    uint16_t https_port,
    const char *status,
    const char *body)
{
    set_security_headers_https(req, https_port);
    send_early_reject_and_close(req, status, body);
}

static void send_json_https_now(
    httpd_req_t *req,
    uint16_t https_port,
    const char *status,
    const char *json_body,
    size_t json_len,
    bool close_conn)
{
    (void)httpd_resp_set_status(req, status);
    (void)httpd_resp_set_type(req, "application/json");
    (void)httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    set_security_headers_https(req, https_port);
    if (close_conn) {
        (void)httpd_resp_set_hdr(req, "Connection", "close");
    }
    (void)httpd_resp_send(
        req,
        (json_body != NULL) ? json_body : "",
        (json_body != NULL) ? (ssize_t)json_len : 0);
}

static bool tp_str_eq_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool tp_content_type_matches_media(const char *ct, const char *media)
{
    if (ct == NULL || media == NULL) {
        return false;
    }
    while (*ct == ' ' || *ct == '\t') {
        ct++;
    }
    const char *semi = strchr(ct, ';');
    const char *end = (semi != NULL) ? semi : (ct + strlen(ct));
    while (end > ct && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    const size_t mlen = strlen(media);
    return ((size_t)(end - ct) == mlen && tp_str_eq_ci(ct, media, mlen));
}

static void outbound_drain_cb(void *arg);

/* Called with zero cockpit locks held; synchronizes https_hd access under L2 state_lock. */
static void queue_outbound_drain_safe(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    bool queued = false;
    cockpit_mutex_lock(&inst->state_lock);
    if (tp->https_hd != NULL && !tp->https_stopping) {
        queued = (httpd_queue_work(tp->https_hd, outbound_drain_cb, inst) == ESP_OK);
    }
    cockpit_mutex_unlock(&inst->state_lock);
    if (!queued) {
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        tp->outbound_drain_scheduled = false;
        cockpit_mutex_unlock(&inst->rpc_queue_lock);
    }
}

static void schedule_outbound_drain_locked_none(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    bool need_wake = false;
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    if (!tp->outbound_drain_scheduled) {
        tp->outbound_drain_scheduled = true;
        need_wake = true;
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    if (need_wake) {
        queue_outbound_drain_safe(inst);
    }
}

static bool enqueue_outbound_msg(esp_cockpit_handle_t inst, const tp_outbound_msg_t *msg, bool is_notify)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return false;
    }
    cockpit_mutex_lock(&inst->state_lock);
    const bool draining = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (!cockpit_tp_can_enqueue_outbound(draining, is_notify, msg->httpd_req != NULL)) {
        /* Callers retain ownership of msg->payload and msg->httpd_req whenever false is returned. */
        return false;
    }

    QueueHandle_t q = is_notify ? tp->outbound_notify_queue : tp->outbound_resp_queue;
    bool need_wake = false;
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    const bool ok = (xQueueSend(q, msg, 0) == pdTRUE);
    if (ok && !tp->outbound_drain_scheduled) {
        tp->outbound_drain_scheduled = true;
        need_wake = true;
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);

    if (need_wake) {
        queue_outbound_drain_safe(inst);
    }
    return ok;
}

static void mark_session_ws_close(esp_cockpit_handle_t inst, const char *session_hex, uint16_t code)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    bool need_wake = false;
    /* P0-2 lock order: L3 -> L6. */
    cockpit_mutex_lock(&inst->session_lock);
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        tp_conn_t *c = &tp->conns[i];
        if (!c->active || !c->is_ws) {
            continue;
        }
        if (session_hex == NULL ||
            (strlen(session_hex) == COCKPIT_SESSION_HEX_LEN &&
             cockpit_ct_memcmp(c->session_id_hex, session_hex, COCKPIT_SESSION_HEX_LEN) == 0)) {
            c->pending_close_code = code;
            need_wake = true;
        }
    }
    if (need_wake) {
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        if (!tp->outbound_drain_scheduled) {
            tp->outbound_drain_scheduled = true;
        } else {
            need_wake = false;
        }
        cockpit_mutex_unlock(&inst->rpc_queue_lock);
    }
    cockpit_mutex_unlock(&inst->session_lock);

    if (need_wake) {
        queue_outbound_drain_safe(inst);
    }
}

static void send_ws_close_and_shutdown(httpd_handle_t hd, int fd, uint16_t code)
{
    uint8_t close_body[2];
    close_body[0] = (uint8_t)((code >> 8) & 0xFFu);
    close_body[1] = (uint8_t)(code & 0xFFu);
    httpd_ws_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.type = HTTPD_WS_TYPE_CLOSE;
    frame.payload = close_body;
    frame.len = sizeof(close_body);
    frame.final = true;
    (void)httpd_ws_send_frame_async(hd, fd, &frame);
    /* ESP-IDF v6.1.1 does not close the socket on async CLOSE; shutdown triggers clean EOF. */
    (void)shutdown(fd, SHUT_RDWR);
}

static void outbound_drain_cb(void *arg)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)arg;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL || tp->https_hd == NULL) {
        return;
    }

    uint32_t sent = 0u;
    while (sent < OUTBOUND_DRAIN_BUDGET) {
        /* 1. Highest priority: per-connection control frames (Close/Ping). */
        int ctrl_fd = -1;
        uint16_t close_code = 0u;
        bool do_ping = false;
        cockpit_mutex_lock(&inst->session_lock);
        (void)cockpit_tp_pop_next_ctrl_frame(
            tp->conns, tp->max_conns, cockpit_time_us(), &ctrl_fd, &close_code, &do_ping);
        cockpit_mutex_unlock(&inst->session_lock);

        if (ctrl_fd >= 0) {
            if (close_code != 0u) {
                send_ws_close_and_shutdown(tp->https_hd, ctrl_fd, close_code);
            } else if (do_ping) {
                httpd_ws_frame_t ping;
                memset(&ping, 0, sizeof(ping));
                ping.type = HTTPD_WS_TYPE_PING;
                ping.final = true;
                if (httpd_ws_send_frame_async(tp->https_hd, ctrl_fd, &ping) == ESP_OK) {
                    (void)httpd_sess_update_lru_counter(tp->https_hd, ctrl_fd);
                } else {
                    (void)shutdown(ctrl_fd, SHUT_RDWR);
                }
            }
            sent++;
            continue;
        }

        /* 2. RPC responses, then 3. best-effort notifications. */
        tp_outbound_msg_t msg;
        bool got = false;
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        if (xQueueReceive(tp->outbound_resp_queue, &msg, 0) == pdTRUE) {
            got = true;
        } else if (xQueueReceive(tp->outbound_notify_queue, &msg, 0) == pdTRUE) {
            got = true;
        }
        cockpit_mutex_unlock(&inst->rpc_queue_lock);

        if (!got) {
            break;
        }

        if (msg.is_ws) {
            bool valid = false;
            cockpit_mutex_lock(&inst->session_lock);
            if (msg.conn_slot < tp->max_conns &&
                tp->conns[msg.conn_slot].active &&
                tp->conns[msg.conn_slot].conn_gen == msg.conn_gen &&
                !tp->conns[msg.conn_slot].ws_closing) {
                valid = true;
            }
            cockpit_mutex_unlock(&inst->session_lock);

            if (valid && msg.payload != NULL) {
                httpd_ws_frame_t frame;
                memset(&frame, 0, sizeof(frame));
                frame.type = HTTPD_WS_TYPE_TEXT;
                frame.payload = (uint8_t *)msg.payload;
                frame.len = msg.payload_len;
                frame.final = true;
                if (httpd_ws_send_frame_async(tp->https_hd, msg.fd, &frame) == ESP_OK) {
                    (void)httpd_sess_update_lru_counter(tp->https_hd, msg.fd);
                } else {
                    (void)shutdown(msg.fd, SHUT_RDWR);
                }
            }
            /* Release L6 already done above before refunding L4. */
            if (msg.is_notify) {
                cockpit_sub_refund_notify(
                    inst, msg.sub_slot, msg.sub_gen, msg.conn_slot, msg.conn_gen, msg.payload_len);
            }
        } else if (msg.httpd_req != NULL) {
            (void)httpd_resp_set_status(msg.httpd_req, cockpit_tp_http_status_str(msg.http_status));
            (void)httpd_resp_set_type(msg.httpd_req, "application/json");
            (void)httpd_resp_set_hdr(msg.httpd_req, "Cache-Control", "no-store");
            set_security_headers_https(msg.httpd_req, inst->cfg.http.https_port);
            if (msg.set_cookie[0] != '\0') {
                (void)httpd_resp_set_hdr(msg.httpd_req, "Set-Cookie", msg.set_cookie);
            }
            if (msg.close_after_send) {
                (void)httpd_resp_set_hdr(msg.httpd_req, "Connection", "close");
            }
            (void)httpd_resp_send(
                msg.httpd_req,
                (msg.payload != NULL) ? msg.payload : "",
                (msg.payload != NULL) ? (ssize_t)msg.payload_len : 0);
            /* Never call httpd_req_async_handler_complete() in Context A; defer to Context D. */
            (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
        }

        if (msg.trigger_tls_reload) {
            cockpit_transport_notify_reload_tls_owned(inst);
        }
        if (msg.set_cookie[0] != '\0') {
            cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
        }
        free_zeroized_buf(msg.payload, msg.payload_len);
        sent++;
    }

    /* P0-2: exit re-check strictly under L3 -> L6 to prevent AB-BA deadlock or lost wakeup. */
    bool reschedule = false;
    cockpit_mutex_lock(&inst->session_lock);
    const bool has_ctrl = cockpit_tp_has_pending_ctrl(tp->conns, tp->max_conns);
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    const bool queues_empty = (uxQueueMessagesWaiting(tp->outbound_resp_queue) == 0u &&
                               uxQueueMessagesWaiting(tp->outbound_notify_queue) == 0u);
    if (!has_ctrl && queues_empty) {
        tp->outbound_drain_scheduled = false;
    } else {
        tp->outbound_drain_scheduled = true;
        reschedule = true;
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    cockpit_mutex_unlock(&inst->session_lock);

    if (reschedule) {
        queue_outbound_drain_safe(inst);
    }
}

static esp_err_t cockpit_https_open_fn(httpd_handle_t hd, int sockfd)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)httpd_get_global_user_ctx(hd);
    cockpit_transport_t *tp = get_tp(inst);
    if (tp != NULL) {
        int ws_fds[16];
        size_t ws_count = 0u;
        cockpit_mutex_lock(&inst->session_lock);
        tp->active_http_conns++;
        for (uint32_t i = 0u; i < tp->max_conns && ws_count < 16u; i++) {
            const tp_conn_t *c = &tp->conns[i];
            if (c->active && c->is_ws && !c->ws_closing && c->fd >= 0 && c->fd != sockfd) {
                ws_fds[ws_count++] = c->fd;
            }
        }
        cockpit_mutex_unlock(&inst->session_lock);
        /* Keep active WSS fds strictly newer than newly accepted HTTP Keep-Alive sockets. */
        for (size_t k = 0u; k < ws_count; k++) {
            (void)httpd_sess_update_lru_counter(hd, ws_fds[k]);
        }
    }
    return ESP_OK;
}

typedef struct {
    uint32_t sub_slot;
    uint64_t sub_gen;
    size_t bytes;
} closed_refund_t;

static void cockpit_https_close_fn(httpd_handle_t hd, int sockfd)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)httpd_get_global_user_ctx(hd);
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        (void)close(sockfd);
        return;
    }

    /* P0-1 strict close sequence:
     * L3 (invalidate conn) -> L4 (deactivate subs) -> L6 (purge matching msgs & tally bytes)
     * -> release L6 -> L4 (single refund) -> free reasm buffer & close(sockfd). */
    uint32_t conn_slot = UINT32_MAX;
    uint64_t conn_gen = 0u;
    bool was_ws = false;
    uint8_t *reasm = NULL;

    cockpit_mutex_lock(&inst->session_lock);
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        if (tp->conns[i].active && tp->conns[i].fd == sockfd) {
            conn_slot = i;
            conn_gen = tp->conns[i].conn_gen;
            was_ws = tp->conns[i].is_ws;
            reasm = tp->conns[i].reasm.buf;
            tp->conns[i].reasm.buf = NULL;
            tp->conns[i].reasm.len = 0u;
            tp->conns[i].reasm.cap = 0u;
            tp->conns[i].reasm.active = false;
            tp->conns[i].active = false;
            tp->conns[i].conn_gen = 0u;
            cockpit_zeroize(tp->conns[i].session_id_hex, sizeof(tp->conns[i].session_id_hex));
            break;
        }
    }
    if (was_ws && tp->active_ws_conns > 0u) {
        tp->active_ws_conns--;
    } else if (tp->active_http_conns > 0u) {
        tp->active_http_conns--;
    }
    cockpit_mutex_unlock(&inst->session_lock);

    if (conn_slot != UINT32_MAX && was_ws) {
        cockpit_sub_disconnect_conn(inst, conn_slot, conn_gen);
    }

    closed_refund_t refunds[16];
    size_t refund_count = 0u;
    size_t extra_inst_refund = 0u;

    if (conn_gen != 0u) {
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        if (conn_slot < tp->max_conns && tp->conns[conn_slot].inflight_conn_gen == conn_gen) {
            cockpit_tp_inflight_clear(tp->conns[conn_slot].inflight_ids);
            tp->conns[conn_slot].inflight_conn_gen = 0u;
        }
        const UBaseType_t n_rpc = uxQueueMessagesWaiting(tp->rpc_queue);
        for (UBaseType_t i = 0u; i < n_rpc; i++) {
            tp_rpc_job_t job;
            if (xQueueReceive(tp->rpc_queue, &job, 0) != pdTRUE) {
                break;
            }
            if (job.fd == sockfd && job.conn_gen == conn_gen) {
                if (tp->rpc_queued_bytes >= job.body_len) {
                    tp->rpc_queued_bytes -= job.body_len;
                }
                if (job.httpd_req != NULL) {
                    (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
                }
                cockpit_free(job.ws_inflight_id);
                cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
                cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
                cockpit_zeroize(job.req_csrf_hdr, sizeof(job.req_csrf_hdr));
                free_zeroized_buf(job.body, job.body_len);
            } else {
                (void)xQueueSend(tp->rpc_queue, &job, 0);
            }
        }

        const UBaseType_t n_not = uxQueueMessagesWaiting(tp->outbound_notify_queue);
        for (UBaseType_t i = 0u; i < n_not; i++) {
            tp_outbound_msg_t msg;
            if (xQueueReceive(tp->outbound_notify_queue, &msg, 0) != pdTRUE) {
                break;
            }
            if (msg.fd == sockfd && msg.conn_gen == conn_gen) {
                if (msg.is_notify) {
                    if (refund_count < 16u) {
                        refunds[refund_count].sub_slot = msg.sub_slot;
                        refunds[refund_count].sub_gen = msg.sub_gen;
                        refunds[refund_count].bytes = msg.payload_len;
                        refund_count++;
                    } else {
                        extra_inst_refund += msg.payload_len;
                    }
                }
                cockpit_free(msg.payload);
            } else {
                (void)xQueueSend(tp->outbound_notify_queue, &msg, 0);
            }
        }
        cockpit_mutex_unlock(&inst->rpc_queue_lock);

        /* Release L6 first, then refund L4 once. */
        for (size_t i = 0u; i < refund_count; i++) {
            cockpit_sub_refund_notify(
                inst, refunds[i].sub_slot, refunds[i].sub_gen, conn_slot, conn_gen, refunds[i].bytes);
        }
        if (extra_inst_refund > 0u) {
            cockpit_sub_refund_notify(inst, UINT32_MAX, 0u, conn_slot, conn_gen, extra_inst_refund);
        }
    }

    cockpit_free(reasm);
    (void)close(sockfd);
}

static bool extract_cookie_session(httpd_req_t *req, char out_hex[COCKPIT_SESSION_HEX_LEN + 1u])
{
    const size_t len = httpd_req_get_hdr_value_len(req, "Cookie");
    if (len == 0u || len > 2048u) {
        return false;
    }
    char stack_buf[256];
    char *buf = stack_buf;
    bool heap = false;
    if (len + 1u > sizeof(stack_buf)) {
        buf = (char *)cockpit_alloc_psram_preferred(len + 1u);
        if (buf == NULL) {
            return false;
        }
        heap = true;
    }
    bool ok = false;
    if (httpd_req_get_hdr_value_str(req, "Cookie", buf, len + 1u) == ESP_OK) {
        ok = cockpit_parse_cookie_session_header(buf, out_hex);
    }
    cockpit_zeroize(buf, heap ? (len + 1u) : sizeof(stack_buf));
    if (heap) {
        cockpit_free(buf);
    }
    return ok;
}

static esp_err_t static_get_handler(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    const uint16_t hport = (inst != NULL) ? inst->cfg.http.https_port : 443u;
    if (tp == NULL) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }
    cockpit_mutex_lock(&inst->state_lock);
    const bool draining = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (draining) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }
    cockpit_mutex_lock(&inst->session_lock);
    const bool http_full = (tp->active_http_conns > inst->cfg.limits.max_http_connections);
    cockpit_mutex_unlock(&inst->session_lock);
    if (http_full) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }
    bool is_fs = false;
    const char *etag = NULL;
    const char *csp = NULL;
    if (cockpit_webui_acquire_reader(inst, &is_fs, &etag, &csp) != ESP_OK) {
        send_early_reject_https_and_close(req, inst->cfg.http.https_port, "404 Not Found", "");
        return ESP_OK;
    }

    /* Open FS bundle BEFORE emitting ETag/CSP so fallback uses embedded bundle headers. */
    FILE *fp = NULL;
    if (is_fs) {
        if (inst->cfg.frontend.fs_bundle_path != NULL) {
            fp = fopen(inst->cfg.frontend.fs_bundle_path, "rb");
        }
        if (fp == NULL) {
            cockpit_webui_release_reader(inst, true);
            is_fs = false;
            if (cockpit_webui_get_embedded_headers(inst, &etag, &csp) != ESP_OK) {
                send_early_reject_https_and_close(req, inst->cfg.http.https_port, "404 Not Found", "");
                return ESP_OK;
            }
        }
    }

    char inm[128] = {0};
    (void)httpd_resp_set_hdr(req, "Content-Security-Policy", csp);
    (void)httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    (void)httpd_resp_set_hdr(req, "ETag", etag);
    set_security_headers_https(req, inst->cfg.http.https_port);

    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK &&
        cockpit_webui_if_none_match_hit(inm, etag)) {
        (void)httpd_resp_set_status(req, "304 Not Modified");
        (void)httpd_resp_send(req, NULL, 0);
        if (fp != NULL) {
            (void)fclose(fp);
        }
        cockpit_webui_release_reader(inst, is_fs);
        return ESP_OK;
    }

    (void)httpd_resp_set_type(req, "text/html; charset=utf-8");
    (void)httpd_resp_set_hdr(req, "Content-Encoding", "gzip");

    if (fp != NULL) {
        char *chunk = (char *)cockpit_alloc_psram_preferred(4096u);
        if (chunk == NULL) {
            (void)fclose(fp);
            cockpit_webui_release_reader(inst, true);
            (void)httpd_resp_set_status(req, "503 Service Unavailable");
            (void)httpd_resp_send(req, "", 0);
            return ESP_FAIL;
        }
        size_t n = 0u;
        while ((n = fread(chunk, 1u, 4096u, fp)) > 0u) {
            if (httpd_resp_send_chunk(req, chunk, (ssize_t)n) != ESP_OK) {
                break;
            }
        }
        (void)httpd_resp_send_chunk(req, NULL, 0);
        cockpit_free(chunk);
        (void)fclose(fp);
        cockpit_webui_release_reader(inst, true);
        return ESP_OK;
    }

    const uint8_t *gz = inst->cfg.frontend.app_embedded_gz;
    size_t gz_len = inst->cfg.frontend.app_embedded_gz_len;
    if (gz == NULL) {
        (void)esp_cockpit_webui_get_embedded_bundle(&gz, &gz_len);
    }
    if (gz != NULL && gz_len > 0u) {
        size_t off = 0u;
        while (off < gz_len) {
            const size_t n = ((gz_len - off) < 4096u) ? (gz_len - off) : 4096u;
            if (httpd_resp_send_chunk(req, (const char *)(gz + off), (ssize_t)n) != ESP_OK) {
                break;
            }
            off += n;
        }
        (void)httpd_resp_send_chunk(req, NULL, 0);
    }
    return ESP_OK;
}

static esp_err_t rpc_post_handler(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    const uint16_t hport = (inst != NULL) ? inst->cfg.http.https_port : 443u;
    if (tp == NULL) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }

    __atomic_fetch_add(&tp->in_http_rpc_ingress, 1, __ATOMIC_SEQ_CST);
    esp_err_t ret = ESP_FAIL;
    char *body = NULL;
    size_t got = 0u;
    char *preflight_id = NULL;
    char session_hex[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
    char csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u] = {0};
    char req_csrf_hdr[COCKPIT_CSRF_HEX_LEN + 2u] = {0};
    bool draining_now = false;

    cockpit_mutex_lock(&inst->state_lock);
    draining_now = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (draining_now) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        goto done;
    }

    cockpit_mutex_lock(&inst->session_lock);
    const bool http_full = (tp->active_http_conns > inst->cfg.limits.max_http_connections);
    cockpit_mutex_unlock(&inst->session_lock);
    if (http_full) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        goto done;
    }

    char origin[128] = {0};
    (void)httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    if (!cockpit_rpc_origin_matches(origin, inst->cfg.tls.device_hostname, inst->cfg.http.https_port)) {
        send_early_reject_https_and_close(req, hport, "403 Forbidden", "");
        goto done;
    }

    /* Step 1 order: validate Content-Type (415) without truncation before body length (413). */
    char req_content_type[64] = {0};
    const size_t ct_len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (ct_len == 0u || ct_len >= sizeof(req_content_type) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", req_content_type, sizeof(req_content_type)) != ESP_OK ||
        !cockpit_rpc_content_type_is_json(req_content_type)) {
        send_early_reject_https_and_close(req, hport, "415 Unsupported Media Type", "");
        goto done;
    }

    if (req->content_len > inst->cfg.limits.max_request_bytes) {
        /* Return ESP_FAIL after Connection: close so httpd skips draining oversized bodies. */
        send_early_reject_https_and_close(req, hport, "413 Content Too Large", "");
        goto done;
    }

    body = (char *)cockpit_alloc_psram_preferred(req->content_len + 1u);
    if (body == NULL) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        goto done;
    }
    while (got < req->content_len) {
        const int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) {
            send_early_reject_https_and_close(req, hport, "400 Bad Request", "");
            goto done;
        }
        got += (size_t)r;
    }
    body[got] = '\0';

    /* Re-check draining after blocking recv to prevent async_handler_begin during stop/reload. */
    cockpit_mutex_lock(&inst->state_lock);
    draining_now = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (draining_now) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        goto done;
    }

    bool has_session = false;
    if (extract_cookie_session(req, session_hex)) {
        cockpit_mutex_lock(&inst->session_lock);
        has_session = cockpit_session_validate(
            &inst->session_mgr, session_hex, COCKPIT_SESSION_HEX_LEN, false, cockpit_time_us(), csrf_hex);
        cockpit_mutex_unlock(&inst->session_lock);
    }
    (void)httpd_req_get_hdr_value_str(req, "X-CSRF-Token", req_csrf_hdr, sizeof(req_csrf_hdr));

    /* Context A preflight prevents unauthenticated POST /rpc from filling rpc_queue. */
    int32_t pre_err_code = 0;
    const char *pre_err_msg = NULL;
    const cockpit_http_preflight_action_t pre = cockpit_tp_preflight_http_rpc(
        body,
        got,
        inst->cfg.limits.max_id_bytes,
        has_session,
        csrf_hex,
        req_csrf_hdr,
        &preflight_id,
        &pre_err_code,
        &pre_err_msg);

    if (pre == COCKPIT_HTTP_PREFLIGHT_HTTP_401) {
        send_early_reject_https_and_close(req, hport, "401 Unauthorized", "");
        goto done;
    }
    if (pre == COCKPIT_HTTP_PREFLIGHT_HTTP_403) {
        send_early_reject_https_and_close(req, hport, "403 Forbidden", "");
        goto done;
    }
    if (pre == COCKPIT_HTTP_PREFLIGHT_JSON_ERROR) {
        size_t elen = 0u;
        char *ejson = cockpit_tp_build_json_error(preflight_id, pre_err_code, pre_err_msg, &elen);
        send_json_https_now(req, hport, "200 OK", ejson, elen, false);
        cockpit_free(ejson);
        ret = ESP_OK;
        goto done;
    }
    if (pre == COCKPIT_HTTP_PREFLIGHT_AUTH_STATUS_FASTPATH) {
        esp_cockpit_security_status_t st;
        (void)esp_cockpit_get_security_status(inst, &st);
        cJSON *res_obj = cJSON_CreateObject();
        size_t rlen = 0u;
        char *rjson = NULL;
        if (res_obj != NULL) {
            cJSON_AddBoolToObject(res_obj, "initialized", st.admin_initialized);
            cJSON_AddBoolToObject(res_obj, "initializationAvailable", !st.admin_initialized && st.init_window_open);
            rjson = cockpit_tp_build_json_result(preflight_id, res_obj, &rlen);
        }
        send_json_https_now(req, hport, "200 OK", rjson, rlen, false);
        cockpit_free(rjson);
        ret = ESP_OK;
        goto done;
    }

    cockpit_mutex_lock(&inst->rpc_queue_lock);
    const size_t q_bytes = tp->rpc_queued_bytes;
    const bool room = (q_bytes + got <= inst->cfg.limits.max_queued_parameter_bytes &&
                       uxQueueSpacesAvailable(tp->rpc_queue) > 0u);
    if (room) {
        tp->rpc_queued_bytes += got;
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    if (!room) {
        size_t elen = 0u;
        char *ejson = cockpit_tp_build_json_error(preflight_id, -32006, "busy", &elen);
        send_json_https_now(req, hport, "200 OK", ejson, elen, false);
        cockpit_free(ejson);
        ret = ESP_OK;
        goto done;
    }

    httpd_req_t *async_req = NULL;
    if (httpd_req_async_handler_begin(req, &async_req) != ESP_OK) {
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        if (tp->rpc_queued_bytes >= got) {
            tp->rpc_queued_bytes -= got;
        }
        cockpit_mutex_unlock(&inst->rpc_queue_lock);
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        goto done;
    }

    __atomic_fetch_add(&tp->pending_async_reqs, 1, __ATOMIC_SEQ_CST);
    tp_rpc_job_t job = {
        .is_ws = false,
        .fd = httpd_req_to_sockfd(req),
        .conn_slot = 0u,
        .conn_gen = 0u,
        .httpd_req = async_req,
        .enqueue_us = cockpit_time_us(),
        .has_valid_session = has_session,
        .ws_inflight_id = NULL,
        .body = body,
        .body_len = got,
    };
    memcpy(job.req_content_type, req_content_type, sizeof(req_content_type));
    memcpy(job.req_csrf_hdr, req_csrf_hdr, sizeof(req_csrf_hdr));
    memcpy(job.session_id_hex, session_hex, sizeof(session_hex));
    memcpy(job.session_csrf_hex, csrf_hex, sizeof(csrf_hex));

    cockpit_mutex_lock(&inst->rpc_queue_lock);
    const BaseType_t sent = xQueueSend(tp->rpc_queue, &job, 0);
    if (sent != pdTRUE && tp->rpc_queued_bytes >= got) {
        tp->rpc_queued_bytes -= got;
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    if (sent != pdTRUE) {
        cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
        cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
        cockpit_zeroize(job.req_csrf_hdr, sizeof(job.req_csrf_hdr));
        send_early_reject_https_and_close(async_req, hport, "503 Service Unavailable", "");
        (void)xQueueSend(tp->req_reclaim_queue, &async_req, 0);
        ret = ESP_OK;
        goto done;
    }
    /* Ownership of body transferred to rpc_queue job. */
    body = NULL;
    got = 0u;
    if (tp->worker_task != NULL) {
        xTaskNotifyGive(tp->worker_task);
    }
    ret = ESP_OK;

done:
    cockpit_free(preflight_id);
    cockpit_zeroize(session_hex, sizeof(session_hex));
    cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
    cockpit_zeroize(req_csrf_hdr, sizeof(req_csrf_hdr));
    if (body != NULL) {
        free_zeroized_buf(body, got);
    }
    __atomic_fetch_sub(&tp->in_http_rpc_ingress, 1, __ATOMIC_SEQ_CST);
    return ret;
}

static esp_err_t ws_pre_handshake_cb(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    const uint16_t hport = (inst != NULL) ? inst->cfg.http.https_port : 443u;
    if (tp == NULL) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }

    cockpit_mutex_lock(&inst->state_lock);
    const bool draining = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (draining) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }

    char origin[128] = {0};
    (void)httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    if (!cockpit_rpc_origin_matches(origin, inst->cfg.tls.device_hostname, inst->cfg.http.https_port)) {
        send_early_reject_https_and_close(req, hport, "403 Forbidden", "");
        return ESP_FAIL;
    }

    char session_hex[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
    bool ok = false;
    if (extract_cookie_session(req, session_hex)) {
        cockpit_mutex_lock(&inst->session_lock);
        ok = cockpit_session_validate(
            &inst->session_mgr, session_hex, COCKPIT_SESSION_HEX_LEN, false, cockpit_time_us(), NULL);
        cockpit_mutex_unlock(&inst->session_lock);
    }
    cockpit_zeroize(session_hex, sizeof(session_hex));
    if (!ok) {
        send_early_reject_https_and_close(req, hport, "401 Unauthorized", "");
        return ESP_FAIL;
    }

    cockpit_mutex_lock(&inst->session_lock);
    const bool cap_full = (tp->active_ws_conns >= inst->cfg.limits.max_websocket_connections);
    cockpit_mutex_unlock(&inst->session_lock);
    if (cap_full) {
        send_early_reject_https_and_close(req, hport, "503 Service Unavailable", "");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t ws_post_handshake_cb(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return ESP_FAIL;
    }
    char session_hex[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
    (void)extract_cookie_session(req, session_hex);
    const int fd = httpd_req_to_sockfd(req);

    uint32_t slot = UINT32_MAX;
    uint64_t gen = 0u;
    cockpit_mutex_lock(&inst->session_lock);
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        if (!tp->conns[i].active) {
            slot = i;
            gen = inst->next_conn_gen++;
            if (gen == 0u) {
                gen = inst->next_conn_gen++;
            }
            /* Preserve L6-owned inflight_ids[] while resetting L3 fields under L3 -> L6. */
            tp->conns[i].active = true;
            tp->conns[i].is_ws = true;
            tp->conns[i].ws_closing = false;
            tp->conns[i].fd = fd;
            tp->conns[i].conn_gen = gen;
            tp->conns[i].pending_close_code = 0u;
            tp->conns[i].pending_ping = false;
            tp->conns[i].awaiting_pong = false;
            tp->conns[i].ping_sent_us = 0;
            tp->conns[i].last_pong_us = cockpit_time_us();
            cockpit_ws_reasm_reset(&tp->conns[i].reasm);
            memcpy(tp->conns[i].session_id_hex, session_hex, sizeof(session_hex));
            cockpit_mutex_lock(&inst->rpc_queue_lock);
            cockpit_tp_inflight_clear(tp->conns[i].inflight_ids);
            tp->conns[i].inflight_conn_gen = gen;
            cockpit_mutex_unlock(&inst->rpc_queue_lock);
            tp->active_ws_conns++;
            if (tp->active_http_conns > 0u) {
                tp->active_http_conns--;
            }
            break;
        }
    }
    cockpit_mutex_unlock(&inst->session_lock);
    cockpit_zeroize(session_hex, sizeof(session_hex));

    if (slot == UINT32_MAX) {
        (void)shutdown(fd, SHUT_RDWR);
        return ESP_FAIL;
    }
    cockpit_sub_register_conn(inst, slot, gen);
    return ESP_OK;
}

static esp_err_t ws_frame_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        return ESP_OK;
    }
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return ESP_FAIL;
    }

    const int fd = httpd_req_to_sockfd(req);
    cockpit_mutex_lock(&inst->state_lock);
    const bool draining = tp->draining;
    cockpit_mutex_unlock(&inst->state_lock);
    if (draining) {
        send_ws_close_and_shutdown(req->handle, fd, 1012u);
        return ESP_FAIL;
    }
    httpd_ws_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) {
        return ESP_FAIL;
    }

    if (frame.type == HTTPD_WS_TYPE_BINARY) {
        send_ws_close_and_shutdown(req->handle, fd, 1003u);
        return ESP_OK;
    }
    if (frame.type == HTTPD_WS_TYPE_PONG || frame.type == HTTPD_WS_TYPE_PING) {
        if (frame.len > 125u) {
            send_ws_close_and_shutdown(req->handle, fd, 1002u);
            return ESP_OK;
        }
        uint8_t ctrl_buf[125];
        if (frame.len > 0u) {
            frame.payload = ctrl_buf;
            if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) {
                return ESP_FAIL;
            }
        }
        cockpit_mutex_lock(&inst->session_lock);
        for (uint32_t i = 0u; i < tp->max_conns; i++) {
            if (tp->conns[i].active && tp->conns[i].fd == fd) {
                tp->conns[i].last_pong_us = cockpit_time_us();
                if (frame.type == HTTPD_WS_TYPE_PONG) {
                    tp->conns[i].awaiting_pong = false;
                }
                break;
            }
        }
        cockpit_mutex_unlock(&inst->session_lock);
        if (frame.type == HTTPD_WS_TYPE_PING) {
            httpd_ws_frame_t pong;
            memset(&pong, 0, sizeof(pong));
            pong.type = HTTPD_WS_TYPE_PONG;
            pong.payload = (frame.len > 0u) ? ctrl_buf : NULL;
            pong.len = frame.len;
            pong.final = true;
            if (httpd_ws_send_frame(req, &pong) != ESP_OK) {
                return ESP_FAIL;
            }
        }
        return ESP_OK;
    }
    if (frame.type == HTTPD_WS_TYPE_CLOSE) {
        (void)shutdown(fd, SHUT_RDWR);
        return ESP_OK;
    }

    uint32_t conn_slot = UINT32_MAX;
    uint64_t conn_gen = 0u;
    char session_hex[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
    char csrf_hex[COCKPIT_CSRF_HEX_LEN + 1u] = {0};
    bool has_session = false;
    bool reasm_active = false;
    size_t reasm_len = 0u;
    cockpit_mutex_lock(&inst->session_lock);
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        if (tp->conns[i].active && tp->conns[i].fd == fd && !tp->conns[i].ws_closing) {
            conn_slot = i;
            conn_gen = tp->conns[i].conn_gen;
            reasm_active = tp->conns[i].reasm.active;
            reasm_len = tp->conns[i].reasm.len;
            memcpy(session_hex, tp->conns[i].session_id_hex, sizeof(session_hex));
            has_session = cockpit_session_validate(
                &inst->session_mgr, session_hex, COCKPIT_SESSION_HEX_LEN, false, cockpit_time_us(), csrf_hex);
            break;
        }
    }
    cockpit_mutex_unlock(&inst->session_lock);

    if (conn_slot == UINT32_MAX || !has_session) {
        cockpit_zeroize(session_hex, sizeof(session_hex));
        cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
        send_ws_close_and_shutdown(req->handle, fd, 4401u);
        return ESP_OK;
    }

    /* RFC 6455 fragmentation handling (TEXT start + CONT continuation). */
    char *buf = NULL;
    size_t msg_len = 0u;
    if (frame.type == HTTPD_WS_TYPE_TEXT || frame.type == HTTPD_WS_TYPE_CONTINUE) {
        const bool is_text = (frame.type == HTTPD_WS_TYPE_TEXT);
        const bool is_cont = (frame.type == HTTPD_WS_TYPE_CONTINUE);
        if ((is_text && reasm_active) || (is_cont && !reasm_active)) {
            cockpit_zeroize(session_hex, sizeof(session_hex));
            cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
            send_ws_close_and_shutdown(req->handle, fd, 1002u);
            return ESP_OK;
        }
        if (frame.len > inst->cfg.limits.max_request_bytes ||
            (is_cont && reasm_len > inst->cfg.limits.max_request_bytes - frame.len)) {
            cockpit_zeroize(session_hex, sizeof(session_hex));
            cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
            send_ws_close_and_shutdown(req->handle, fd, 1009u);
            return ESP_OK;
        }
        uint8_t *raw = NULL;
        if (frame.len > 0u) {
            raw = (uint8_t *)cockpit_alloc_psram_preferred(frame.len);
            if (raw == NULL) {
                cockpit_zeroize(session_hex, sizeof(session_hex));
                cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
                return ESP_ERR_NO_MEM;
            }
            frame.payload = raw;
            if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) {
                cockpit_free(raw);
                cockpit_zeroize(session_hex, sizeof(session_hex));
                cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
                return ESP_FAIL;
            }
        }
        uint16_t close_code = 0u;
        esp_err_t rerr = ESP_ERR_INVALID_STATE;
        cockpit_mutex_lock(&inst->session_lock);
        if (tp->conns[conn_slot].active && tp->conns[conn_slot].conn_gen == conn_gen) {
            rerr = cockpit_ws_reasm_feed(
                &tp->conns[conn_slot].reasm,
                is_text,
                is_cont,
                frame.final,
                raw,
                frame.len,
                inst->cfg.limits.max_request_bytes,
                &buf,
                &msg_len,
                &close_code);
        }
        cockpit_mutex_unlock(&inst->session_lock);
        if (raw != NULL) {
            cockpit_zeroize(raw, frame.len);
            cockpit_free(raw);
        }
        if (rerr != ESP_OK) {
            cockpit_zeroize(session_hex, sizeof(session_hex));
            cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
            if (close_code != 0u) {
                send_ws_close_and_shutdown(req->handle, fd, close_code);
                return ESP_OK;
            }
            return rerr;
        }
        if (buf == NULL) {
            cockpit_zeroize(session_hex, sizeof(session_hex));
            cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
            return ESP_OK;
        }
    } else {
        cockpit_zeroize(session_hex, sizeof(session_hex));
        cockpit_zeroize(csrf_hex, sizeof(csrf_hex));
        send_ws_close_and_shutdown(req->handle, fd, 1002u);
        return ESP_OK;
    }

    char *inflight_id = cockpit_tp_extract_json_id_light(buf, msg_len);
    bool dup_id = false;
    bool queue_ok = false;
    bool id_slots_full = false;
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    const bool gen_match = (tp->conns[conn_slot].inflight_conn_gen == conn_gen);
    if (gen_match && inflight_id != NULL) {
        bool added = false;
        if (cockpit_tp_inflight_add(tp->conns[conn_slot].inflight_ids, inflight_id, &dup_id)) {
            added = true;
        } else if (!dup_id) {
            id_slots_full = true;
        }
        if (added &&
            tp->rpc_queued_bytes + msg_len <= inst->cfg.limits.max_queued_parameter_bytes &&
            uxQueueSpacesAvailable(tp->rpc_queue) > 0u) {
            tp_rpc_job_t job = {
                .is_ws = true,
                .fd = fd,
                .conn_slot = conn_slot,
                .conn_gen = conn_gen,
                .httpd_req = NULL,
                .enqueue_us = cockpit_time_us(),
                .has_valid_session = true,
                .ws_inflight_id = inflight_id,
                .body = buf,
                .body_len = msg_len,
            };
            memcpy(job.session_id_hex, session_hex, sizeof(session_hex));
            memcpy(job.session_csrf_hex, csrf_hex, sizeof(csrf_hex));
            if (xQueueSend(tp->rpc_queue, &job, 0) == pdTRUE) {
                tp->rpc_queued_bytes += msg_len;
                queue_ok = true;
            } else {
                cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
                cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
            }
        }
        if (added && !queue_ok) {
            cockpit_tp_inflight_remove(tp->conns[conn_slot].inflight_ids, inflight_id);
        }
    } else if (gen_match &&
               tp->rpc_queued_bytes + msg_len <= inst->cfg.limits.max_queued_parameter_bytes &&
               uxQueueSpacesAvailable(tp->rpc_queue) > 0u) {
        tp_rpc_job_t job = {
            .is_ws = true,
            .fd = fd,
            .conn_slot = conn_slot,
            .conn_gen = conn_gen,
            .httpd_req = NULL,
            .enqueue_us = cockpit_time_us(),
            .has_valid_session = true,
            .ws_inflight_id = NULL,
            .body = buf,
            .body_len = msg_len,
        };
        memcpy(job.session_id_hex, session_hex, sizeof(session_hex));
        memcpy(job.session_csrf_hex, csrf_hex, sizeof(csrf_hex));
        if (xQueueSend(tp->rpc_queue, &job, 0) == pdTRUE) {
            tp->rpc_queued_bytes += msg_len;
            queue_ok = true;
        } else {
            cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
            cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
        }
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    cockpit_zeroize(session_hex, sizeof(session_hex));
    cockpit_zeroize(csrf_hex, sizeof(csrf_hex));

    if (dup_id) {
        cockpit_free(inflight_id);
        free_zeroized_buf(buf, msg_len);
        send_ws_close_and_shutdown(req->handle, fd, 1002u);
        return ESP_OK;
    }
    if (!queue_ok) {
        (void)id_slots_full;
        size_t elen = 0u;
        char *ejson = cockpit_tp_build_json_error(inflight_id, -32006, "busy", &elen);
        cockpit_free(inflight_id);
        free_zeroized_buf(buf, msg_len);
        if (ejson != NULL) {
            tp_outbound_msg_t emsg;
            memset(&emsg, 0, sizeof(emsg));
            emsg.is_ws = true;
            emsg.fd = fd;
            emsg.conn_slot = conn_slot;
            emsg.conn_gen = conn_gen;
            emsg.payload = ejson;
            emsg.payload_len = elen;
            if (!enqueue_outbound_msg(inst, &emsg, false)) {
                cockpit_free(ejson);
            }
        }
        return ESP_OK;
    }
    if (tp->worker_task != NULL) {
        xTaskNotifyGive(tp->worker_task);
    }
    return ESP_OK;
}

static bool sub_emit_cb(
    void *ctx,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *json_payload,
    size_t json_len,
    bool is_terminated)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return false;
    }
    int fd = -1;
    cockpit_mutex_lock(&inst->session_lock);
    if (conn_slot < tp->max_conns &&
        tp->conns[conn_slot].active &&
        tp->conns[conn_slot].conn_gen == conn_gen) {
        fd = tp->conns[conn_slot].fd;
    }
    cockpit_mutex_unlock(&inst->session_lock);
    if (fd < 0) {
        return false;
    }

    if (!is_terminated) {
        bool term = false;
        if (!cockpit_sub_charge_notify(inst, sub_slot, sub_gen, conn_slot, conn_gen, json_len, &term)) {
            if (term) {
                size_t tlen = 0u;
                char *tjson = cockpit_sub_format_terminated(
                    inst, sub_slot, sub_gen, "resource_limit", &tlen);
                if (tjson != NULL) {
                    tp_outbound_msg_t tmsg;
                    memset(&tmsg, 0, sizeof(tmsg));
                    tmsg.is_ws = true;
                    tmsg.is_notify = false;
                    tmsg.fd = fd;
                    tmsg.conn_slot = conn_slot;
                    tmsg.conn_gen = conn_gen;
                    tmsg.sub_slot = sub_slot;
                    tmsg.sub_gen = sub_gen;
                    tmsg.payload = tjson;
                    tmsg.payload_len = tlen;
                    if (!enqueue_outbound_msg(inst, &tmsg, false)) {
                        cockpit_free(tjson);
                        bool need_wake = false;
                        cockpit_mutex_lock(&inst->session_lock);
                        if (conn_slot < tp->max_conns &&
                            tp->conns[conn_slot].active &&
                            tp->conns[conn_slot].conn_gen == conn_gen) {
                            tp->conns[conn_slot].pending_close_code = 1011u;
                            need_wake = true;
                        }
                        cockpit_mutex_unlock(&inst->session_lock);
                        if (need_wake) {
                            schedule_outbound_drain_locked_none(inst);
                        }
                    }
                }
            }
            return false;
        }
    }

    char *copy = (char *)cockpit_memdup(json_payload, json_len + 1u);
    if (copy == NULL) {
        if (!is_terminated) {
            cockpit_sub_refund_notify(inst, sub_slot, sub_gen, conn_slot, conn_gen, json_len);
        }
        return false;
    }

    tp_outbound_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.is_ws = true;
    msg.is_notify = !is_terminated;
    msg.fd = fd;
    msg.conn_slot = conn_slot;
    msg.conn_gen = conn_gen;
    msg.sub_slot = sub_slot;
    msg.sub_gen = sub_gen;
    msg.payload = copy;
    msg.payload_len = json_len;
    /* Route termination frames through the higher-priority response queue. */
    if (!enqueue_outbound_msg(inst, &msg, !is_terminated)) {
        if (!is_terminated) {
            cockpit_sub_refund_notify(inst, sub_slot, sub_gen, conn_slot, conn_gen, json_len);
        } else {
            bool need_wake = false;
            cockpit_mutex_lock(&inst->session_lock);
            if (conn_slot < tp->max_conns &&
                tp->conns[conn_slot].active &&
                tp->conns[conn_slot].conn_gen == conn_gen) {
                tp->conns[conn_slot].pending_close_code = 1011u;
                need_wake = true;
            }
            cockpit_mutex_unlock(&inst->session_lock);
            if (need_wake) {
                schedule_outbound_drain_locked_none(inst);
            }
        }
        cockpit_free(copy);
        return false;
    }
    return true;
}

static void kdf_worker_task(void *arg)
{
    tp_kdf_task_arg_t *targ = (tp_kdf_task_arg_t *)arg;
    esp_cockpit_handle_t inst = targ->inst;
    cockpit_transport_t *tp = get_tp(inst);
    const EventBits_t done_bit = (targ->idx == 0u) ? KDF0_DONE_BIT : KDF1_DONE_BIT;

    for (;;) {
        tp_kdf_job_t job;
        if (xQueueReceive(tp->kdf_queue, &job, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (tp->kdf_exit) {
                break;
            }
            continue;
        }

        __atomic_fetch_add(&tp->in_flight_kdf, 1, __ATOMIC_SEQ_CST);
        tp_outbound_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.httpd_req = job.httpd_req;
        msg.http_status = 200u;

        if (job.kind == KDF_JOB_INIT) {
            uint8_t cred[COCKPIT_KDF_CRED_BYTES];
            const esp_err_t kerr = cockpit_kdf_create_cred(
                job.pw_primary, job.pw_primary_len,
                CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS,
                &inst->kdf_cancel, cred);
            cockpit_zeroize(job.pw_primary, sizeof(job.pw_primary));
            if (kerr == ESP_ERR_TIMEOUT || inst->kdf_cancel) {
                if (tp->draining && msg.httpd_req != NULL) {
                    (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
                    msg.httpd_req = NULL;
                } else {
                    msg.http_status = 503u;
                    msg.close_after_send = true;
                }
            } else if (kerr == ESP_OK) {
                /* Re-check cred_gen atomically under L2 -> L3 -> L7 (TOCTOU guard). */
                char sid[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
                char csrf[COCKPIT_CSRF_HEX_LEN + 1u] = {0};
                bool ok = false;
                bool window_closed = false;
                cockpit_mutex_lock(&inst->state_lock);
                if (!inst->admin_initialized && inst->init_window_open &&
                    inst->cred_gen == job.expected_cred_gen) {
                    cockpit_mutex_lock(&inst->session_lock);
                    cockpit_mutex_lock(&inst->nvs_audit_lock);
                    if (inst->has_store &&
                        inst->store.set_blob(inst->store.ctx, "kdf_cred", cred, sizeof(cred)) == ESP_OK &&
                        inst->store.commit(inst->store.ctx) == ESP_OK) {
                        inst->cred_gen++;
                        inst->admin_initialized = true;
                        inst->init_window_open = false;
                        inst->init_window_deadline_us = 0;
                        (void)cockpit_session_create(&inst->session_mgr, cockpit_time_us(), sid, csrf, NULL, NULL);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                        if (inst->audit_ctx.initialized) {
                            (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_INIT, true,
                                inst->time_trusted, inst->time_trusted ? cockpit_time_utc_sec() : 0, cockpit_time_us());
                        }
#endif
                        ok = true;
                    }
                    cockpit_mutex_unlock(&inst->nvs_audit_lock);
                    cockpit_mutex_unlock(&inst->session_lock);
                } else {
                    window_closed = true;
                }
                cockpit_mutex_unlock(&inst->state_lock);
                if (ok) {
                    esp_cockpit_event_data_t ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.event_id = ESP_COCKPIT_EVENT_INIT_WINDOW_CLOSED;
                    ev.data.init_window_closed.completed = true;
                    cockpit_transport_dispatch_event(inst, &ev);

                    memset(&ev, 0, sizeof(ev));
                    ev.event_id = ESP_COCKPIT_EVENT_ADMIN_INITIALIZED;
                    cockpit_transport_dispatch_event(inst, &ev);

                    cJSON *res_obj = cJSON_CreateObject();
                    if (res_obj != NULL) {
                        cJSON_AddStringToObject(res_obj, "csrfToken", csrf);
                        msg.payload = cockpit_tp_build_json_result(job.req_id, res_obj, &msg.payload_len);
                    }
                    if (msg.payload != NULL) {
                        (void)snprintf(msg.set_cookie, sizeof(msg.set_cookie),
                            "esp_cockpit_session=%s; Path=/; Secure; HttpOnly; SameSite=Strict", sid);
                    } else {
                        msg.http_status = 500u;
                        msg.close_after_send = true;
                        msg.payload = cockpit_tp_build_json_error(job.req_id, -32000, "internal_error", &msg.payload_len);
                    }
                    cockpit_zeroize(sid, sizeof(sid));
                    cockpit_zeroize(csrf, sizeof(csrf));
                } else {
                    msg.payload = cockpit_tp_build_json_error(
                        job.req_id,
                        window_closed ? -32008 : -32000,
                        window_closed ? "initialization_unavailable" : "internal_error",
                        &msg.payload_len);
                }
            } else {
                msg.payload = cockpit_tp_build_json_error(job.req_id, -32000, "internal_error", &msg.payload_len);
            }
            cockpit_zeroize(cred, sizeof(cred));
        } else if (job.kind == KDF_JOB_LOGIN) {
            uint8_t cred[COCKPIT_KDF_CRED_BYTES];
            size_t clen = sizeof(cred);
            bool have_cred = false;
            cockpit_mutex_lock(&inst->nvs_audit_lock);
            if (inst->has_store && inst->store.get_blob(inst->store.ctx, "kdf_cred", cred, &clen) == ESP_OK) {
                have_cred = true;
            }
            cockpit_mutex_unlock(&inst->nvs_audit_lock);

            bool match = false;
            esp_err_t kerr = ESP_OK;
            if (have_cred) {
                kerr = cockpit_kdf_verify_cred(
                    cred, clen, job.pw_primary, job.pw_primary_len, &inst->kdf_cancel, &match);
            }
            cockpit_zeroize(cred, sizeof(cred));
            cockpit_zeroize(job.pw_primary, sizeof(job.pw_primary));

            if (kerr == ESP_ERR_TIMEOUT || inst->kdf_cancel) {
                if (tp->draining && msg.httpd_req != NULL) {
                    (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
                    msg.httpd_req = NULL;
                } else {
                    msg.http_status = 503u;
                    msg.close_after_send = true;
                }
            } else if (match) {
                char sid[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
                char csrf[COCKPIT_CSRF_HEX_LEN + 1u] = {0};
                char evicted_sid[COCKPIT_SESSION_HEX_LEN + 1u] = {0};
                bool evicted = false;
                bool ok = false;
                bool cred_changed = false;
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                bool trusted = false;
#endif
                const int64_t now_us = cockpit_time_us();
                cockpit_mutex_lock(&inst->state_lock);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                trusted = inst->time_trusted;
#endif
                if (inst->admin_initialized && inst->cred_gen == job.expected_cred_gen) {
                    cockpit_mutex_lock(&inst->session_lock);
                    cockpit_login_record_success(&inst->session_mgr);
                    ok = (cockpit_session_create(
                        &inst->session_mgr, now_us, sid, csrf, &evicted, evicted_sid) == ESP_OK);
                    cockpit_mutex_unlock(&inst->session_lock);
                } else {
                    cred_changed = true;
                }
                cockpit_mutex_unlock(&inst->state_lock);
                if (evicted) {
                    mark_session_ws_close(inst, evicted_sid, 4401u);
                }
                cockpit_zeroize(evicted_sid, sizeof(evicted_sid));
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                if (ok) {
                    cockpit_mutex_lock(&inst->nvs_audit_lock);
                    if (inst->audit_ctx.initialized) {
                        const int64_t utc = trusted ? cockpit_time_utc_sec() : 0;
                        (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_LOGIN_SUCCESS,
                            true, trusted, utc, now_us);
                        if (evicted) {
                            (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_SESSION_REVOKED,
                                true, trusted, utc, now_us);
                        }
                    }
                    cockpit_mutex_unlock(&inst->nvs_audit_lock);
                }
#endif
                if (ok) {
                    cJSON *res_obj = cJSON_CreateObject();
                    if (res_obj != NULL) {
                        cJSON_AddStringToObject(res_obj, "csrfToken", csrf);
                        msg.payload = cockpit_tp_build_json_result(job.req_id, res_obj, &msg.payload_len);
                    }
                    if (msg.payload != NULL) {
                        (void)snprintf(msg.set_cookie, sizeof(msg.set_cookie),
                            "esp_cockpit_session=%s; Path=/; Secure; HttpOnly; SameSite=Strict", sid);
                    } else {
                        msg.http_status = 500u;
                        msg.close_after_send = true;
                        msg.payload = cockpit_tp_build_json_error(job.req_id, -32000, "internal_error", &msg.payload_len);
                    }
                    cockpit_zeroize(sid, sizeof(sid));
                    cockpit_zeroize(csrf, sizeof(csrf));
                } else {
                    msg.payload = cockpit_tp_build_json_error(
                        job.req_id,
                        cred_changed ? -32001 : -32000,
                        cred_changed ? "unauthenticated" : "internal_error",
                        &msg.payload_len);
                }
            } else {
                const int64_t now_us = cockpit_time_us();
                cockpit_mutex_lock(&inst->session_lock);
                cockpit_login_record_failure(&inst->session_mgr, now_us);
                cockpit_mutex_unlock(&inst->session_lock);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                cockpit_mutex_lock(&inst->state_lock);
                const bool trusted = inst->time_trusted;
                cockpit_mutex_unlock(&inst->state_lock);
                cockpit_mutex_lock(&inst->nvs_audit_lock);
                if (inst->audit_ctx.initialized) {
                    (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_LOGIN_FAILURE,
                        false, trusted, trusted ? cockpit_time_utc_sec() : 0, now_us);
                }
                cockpit_mutex_unlock(&inst->nvs_audit_lock);
#endif
                msg.payload = cockpit_tp_build_json_error(job.req_id, -32001, "unauthenticated", &msg.payload_len);
            }
        } else if (job.kind == KDF_JOB_PW_CHANGE) {
            uint8_t cred[COCKPIT_KDF_CRED_BYTES];
            size_t clen = sizeof(cred);
            bool have_cred = false;
            cockpit_mutex_lock(&inst->nvs_audit_lock);
            if (inst->has_store && inst->store.get_blob(inst->store.ctx, "kdf_cred", cred, &clen) == ESP_OK) {
                have_cred = true;
            }
            cockpit_mutex_unlock(&inst->nvs_audit_lock);

            bool match = false;
            esp_err_t kerr = ESP_OK;
            if (have_cred) {
                kerr = cockpit_kdf_verify_cred(
                    cred, clen, job.pw_primary, job.pw_primary_len, &inst->kdf_cancel, &match);
            }
            cockpit_zeroize(cred, sizeof(cred));
            cockpit_zeroize(job.pw_primary, sizeof(job.pw_primary));

            if (kerr == ESP_ERR_TIMEOUT || inst->kdf_cancel) {
                if (tp->draining && msg.httpd_req != NULL) {
                    (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
                    msg.httpd_req = NULL;
                } else {
                    msg.http_status = 503u;
                    msg.close_after_send = true;
                }
            } else if (!match) {
                const int64_t now_us = cockpit_time_us();
                cockpit_mutex_lock(&inst->session_lock);
                cockpit_login_record_failure(&inst->session_mgr, now_us);
                cockpit_mutex_unlock(&inst->session_lock);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                cockpit_mutex_lock(&inst->state_lock);
                const bool trusted = inst->time_trusted;
                cockpit_mutex_unlock(&inst->state_lock);
                cockpit_mutex_lock(&inst->nvs_audit_lock);
                if (inst->audit_ctx.initialized) {
                    (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_LOGIN_FAILURE,
                        true, trusted, trusted ? cockpit_time_utc_sec() : 0, now_us);
                }
                cockpit_mutex_unlock(&inst->nvs_audit_lock);
#endif
                msg.payload = cockpit_tp_build_json_error(job.req_id, -32001, "unauthenticated", &msg.payload_len);
            } else {
                uint8_t new_cred[COCKPIT_KDF_CRED_BYTES];
                kerr = cockpit_kdf_create_cred(
                    job.pw_secondary, job.pw_secondary_len,
                    CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS,
                    &inst->kdf_cancel, new_cred);
                cockpit_zeroize(job.pw_secondary, sizeof(job.pw_secondary));
                if (kerr == ESP_ERR_TIMEOUT || inst->kdf_cancel) {
                    if (tp->draining && msg.httpd_req != NULL) {
                        (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
                        msg.httpd_req = NULL;
                    } else {
                        msg.http_status = 503u;
                        msg.close_after_send = true;
                    }
                } else if (kerr == ESP_OK) {
                    bool ok = false;
                    bool session_invalid = false;
                    const int64_t now_us = cockpit_time_us();
                    cockpit_mutex_lock(&inst->state_lock);
                    cockpit_mutex_lock(&inst->session_lock);
                    if (!cockpit_session_validate(
                            &inst->session_mgr, job.caller_session_hex,
                            COCKPIT_SESSION_HEX_LEN, false, now_us, NULL)) {
                        session_invalid = true;
                    } else if (inst->admin_initialized && inst->cred_gen == job.expected_cred_gen) {
                        cockpit_mutex_lock(&inst->nvs_audit_lock);
                        if (inst->has_store &&
                            inst->store.set_blob(inst->store.ctx, "kdf_cred", new_cred, sizeof(new_cred)) == ESP_OK &&
                            inst->store.commit(inst->store.ctx) == ESP_OK) {
                            inst->cred_gen++;
                            (void)cockpit_session_revoke_all(&inst->session_mgr);
                            cockpit_login_record_success(&inst->session_mgr);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                            if (inst->audit_ctx.initialized) {
                                (void)cockpit_audit_record(
                                    &inst->audit_ctx, ESP_COCKPIT_AUDIT_PASSWORD_CHANGED,
                                    true, inst->time_trusted,
                                    inst->time_trusted ? cockpit_time_utc_sec() : 0, now_us);
                            }
#endif
                            ok = true;
                        }
                        cockpit_mutex_unlock(&inst->nvs_audit_lock);
                    }
                    cockpit_mutex_unlock(&inst->session_lock);
                    cockpit_mutex_unlock(&inst->state_lock);

                    if (ok) {
                        mark_session_ws_close(inst, NULL, 4401u);
                        (void)snprintf(msg.set_cookie, sizeof(msg.set_cookie),
                            "esp_cockpit_session=; Path=/; Max-Age=0; Secure; HttpOnly; SameSite=Strict");
                        cJSON *res_obj = cJSON_CreateObject();
                        if (res_obj != NULL) {
                            cJSON_AddBoolToObject(res_obj, "changed", true);
                            msg.payload = cockpit_tp_build_json_result(job.req_id, res_obj, &msg.payload_len);
                        }
                    } else if (session_invalid) {
                        msg.http_status = 401u;
                    } else {
                        msg.payload = cockpit_tp_build_json_error(job.req_id, -32000, "internal_error", &msg.payload_len);
                    }
                } else {
                    msg.payload = cockpit_tp_build_json_error(job.req_id, -32000, "internal_error", &msg.payload_len);
                }
                cockpit_zeroize(new_cred, sizeof(new_cred));
            }
        }

        cockpit_zeroize(job.pw_primary, sizeof(job.pw_primary));
        cockpit_zeroize(job.pw_secondary, sizeof(job.pw_secondary));
        cockpit_zeroize(job.caller_session_hex, sizeof(job.caller_session_hex));
        cockpit_free(job.req_id);
        job.req_id = NULL;
        if (msg.httpd_req != NULL) {
            if (!enqueue_outbound_msg(inst, &msg, false)) {
                cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
                free_zeroized_buf(msg.payload, msg.payload_len);
                (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
            }
        } else {
            cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
            free_zeroized_buf(msg.payload, msg.payload_len);
        }
        __atomic_fetch_sub(&tp->in_flight_kdf, 1, __ATOMIC_SEQ_CST);
    }

    xEventGroupSetBits(tp->events, done_bit);
    vTaskDelete(NULL);
}

static void worker_task_fn(void *arg)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)arg;
    cockpit_transport_t *tp = get_tp(inst);
    uint32_t wait_ms = 50u;

    while (!tp->worker_exit) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
        if (tp->worker_exit) {
            break;
        }

        /* 1:1 fair alternation: 1 RPC request, then 1 dirty-attribute refresh step. */
        tp_rpc_job_t job;
        bool got_job = false;
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        if (xQueueReceive(tp->rpc_queue, &job, 0) == pdTRUE) {
            got_job = true;
            tp->worker_busy = true;
            if (tp->rpc_queued_bytes >= job.body_len) {
                tp->rpc_queued_bytes -= job.body_len;
            }
        }
        cockpit_mutex_unlock(&inst->rpc_queue_lock);

        if (got_job) {
            const int64_t wait_us = cockpit_time_us() - job.enqueue_us;
            const int64_t max_wait_us = (int64_t)inst->cfg.limits.max_queue_wait_ms * 1000LL;

            if (max_wait_us > 0 && wait_us >= max_wait_us) {
                char *req_id = (job.ws_inflight_id != NULL)
                    ? job.ws_inflight_id
                    : cockpit_tp_extract_json_id_light(job.body, job.body_len);
                size_t elen = 0u;
                char *ejson = cockpit_tp_build_json_error(req_id, -32006, "busy", &elen);
                if (job.ws_inflight_id == NULL) {
                    cockpit_free(req_id);
                }
                tp_outbound_msg_t emsg;
                memset(&emsg, 0, sizeof(emsg));
                emsg.is_ws = job.is_ws;
                emsg.fd = job.fd;
                emsg.conn_slot = job.conn_slot;
                emsg.conn_gen = job.conn_gen;
                emsg.httpd_req = job.httpd_req;
                emsg.payload = ejson;
                emsg.payload_len = elen;
                /* Per 03-spec-wire-protocol.md Sec. 6.1, JSON-RPC errors use HTTP 200 OK. */
                emsg.http_status = 200u;
                emsg.close_after_send = false;
                if (!enqueue_outbound_msg(inst, &emsg, false)) {
                    cockpit_free(ejson);
                    if (job.httpd_req != NULL) {
                        (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
                    }
                }
                cockpit_mutex_lock(&inst->rpc_queue_lock);
                if (job.is_ws && job.ws_inflight_id != NULL &&
                    job.conn_slot < tp->max_conns &&
                    tp->conns[job.conn_slot].inflight_conn_gen == job.conn_gen) {
                    cockpit_tp_inflight_remove(tp->conns[job.conn_slot].inflight_ids, job.ws_inflight_id);
                }
                tp->worker_busy = false;
                cockpit_mutex_unlock(&inst->rpc_queue_lock);
                cockpit_free(job.ws_inflight_id);
                cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
                cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
                cockpit_zeroize(job.req_csrf_hdr, sizeof(job.req_csrf_hdr));
                free_zeroized_buf(job.body, job.body_len);
                continue;
            }

            char *resp_buf = (char *)cockpit_alloc_psram_preferred(inst->cfg.limits.max_response_bytes + 1u);
            if (resp_buf != NULL) {
                /* Re-validate queued session right before dispatch to prevent revocation TOCTOU. */
                if (job.has_valid_session) {
                    bool still_valid = false;
                    cockpit_mutex_lock(&inst->session_lock);
                    still_valid = cockpit_session_validate(
                        &inst->session_mgr, job.session_id_hex,
                        COCKPIT_SESSION_HEX_LEN, false, cockpit_time_us(), job.session_csrf_hex);
                    cockpit_mutex_unlock(&inst->session_lock);
                    if (!still_valid) {
                        job.has_valid_session = false;
                        job.session_id_hex[0] = '\0';
                        job.session_csrf_hex[0] = '\0';
                        if (job.is_ws) {
                            bool need_wake = false;
                            cockpit_mutex_lock(&inst->session_lock);
                            if (job.conn_slot < tp->max_conns &&
                                tp->conns[job.conn_slot].active &&
                                tp->conns[job.conn_slot].conn_gen == job.conn_gen) {
                                tp->conns[job.conn_slot].pending_close_code = 4401u;
                                need_wake = true;
                            }
                            cockpit_mutex_unlock(&inst->session_lock);
                            if (need_wake) {
                                schedule_outbound_drain_locked_none(inst);
                            }
                            cockpit_mutex_lock(&inst->rpc_queue_lock);
                            if (job.ws_inflight_id != NULL &&
                                job.conn_slot < tp->max_conns &&
                                tp->conns[job.conn_slot].inflight_conn_gen == job.conn_gen) {
                                cockpit_tp_inflight_remove(tp->conns[job.conn_slot].inflight_ids, job.ws_inflight_id);
                            }
                            tp->worker_busy = false;
                            cockpit_mutex_unlock(&inst->rpc_queue_lock);
                            cockpit_free(resp_buf);
                            cockpit_free(job.ws_inflight_id);
                            cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
                            cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
                            cockpit_zeroize(job.req_csrf_hdr, sizeof(job.req_csrf_hdr));
                            free_zeroized_buf(job.body, job.body_len);
                            continue;
                        }
                    }
                }

                cockpit_rpc_req_ctx_t rctx = {
                    .is_ws = job.is_ws,
                    .conn_slot = job.conn_slot,
                    .conn_gen = job.conn_gen,
                    .http_method = "POST",
                    .origin_hdr = NULL,
                    .content_type_hdr = job.is_ws ? "application/json" : job.req_content_type,
                    .csrf_hdr = job.is_ws ? job.session_csrf_hex : job.req_csrf_hdr,
                    .has_valid_session = job.has_valid_session,
                    .session_id_hex = job.session_id_hex,
                    .session_csrf_token = job.session_csrf_hex,
                    .body = job.body,
                    .body_len = job.body_len,
                };
                cockpit_rpc_resp_t rresp;
                memset(&rresp, 0, sizeof(rresp));
                rresp.json_body = resp_buf;
                rresp.json_body_cap = inst->cfg.limits.max_response_bytes + 1u;

                /* Already validated Origin at HTTP edge; set matching host for Step 1. */
                char origin_ok[96];
                if (inst->cfg.http.https_port == 443u) {
                    (void)snprintf(origin_ok, sizeof(origin_ok), "https://%s", inst->cfg.tls.device_hostname);
                } else {
                    (void)snprintf(origin_ok, sizeof(origin_ok), "https://%s:%u",
                                   inst->cfg.tls.device_hostname, (unsigned)inst->cfg.http.https_port);
                }
                rctx.origin_hdr = origin_ok;
                (void)cockpit_rpc_process_request(inst, &rctx, &rresp);

                if (rresp.renew_session_idle && job.has_valid_session && job.session_id_hex[0] != '\0') {
                    cockpit_mutex_lock(&inst->session_lock);
                    (void)cockpit_session_validate(
                        &inst->session_mgr, job.session_id_hex, COCKPIT_SESSION_HEX_LEN,
                        true, cockpit_time_us(), NULL);
                    cockpit_mutex_unlock(&inst->session_lock);
                }

                bool main_resp_enqueued = true;
                if (rresp.http_status == 202u && rresp.kdf_kind != COCKPIT_KDF_NONE && !job.is_ws) {
                    /* Step 6 KDF admission gate: auth.initialize bypasses login cooldown. */
                    bool allowed = true;
                    if (rresp.kdf_kind == COCKPIT_KDF_LOGIN || rresp.kdf_kind == COCKPIT_KDF_PW_CHANGE) {
                        cockpit_mutex_lock(&inst->session_lock);
                        allowed = cockpit_login_allow_attempt(&inst->session_mgr, cockpit_time_us());
                        cockpit_mutex_unlock(&inst->session_lock);
                    }

                    bool queued = false;
                    if (allowed) {
                        tp_kdf_job_t kjob;
                        memset(&kjob, 0, sizeof(kjob));
                        kjob.httpd_req = job.httpd_req;
                        cockpit_mutex_lock(&inst->state_lock);
                        kjob.expected_cred_gen = inst->cred_gen;
                        cockpit_mutex_unlock(&inst->state_lock);
                        kjob.req_id = rresp.kdf_req_id;
                        rresp.kdf_req_id = NULL;
                        memcpy(kjob.caller_session_hex, job.session_id_hex, sizeof(kjob.caller_session_hex));
                        kjob.kind = (rresp.kdf_kind == COCKPIT_KDF_INIT) ? KDF_JOB_INIT
                                  : (rresp.kdf_kind == COCKPIT_KDF_LOGIN) ? KDF_JOB_LOGIN
                                  : KDF_JOB_PW_CHANGE;
                        memcpy(kjob.pw_primary, rresp.kdf_pw_primary, rresp.kdf_pw_primary_len);
                        kjob.pw_primary_len = rresp.kdf_pw_primary_len;
                        memcpy(kjob.pw_secondary, rresp.kdf_pw_secondary, rresp.kdf_pw_secondary_len);
                        kjob.pw_secondary_len = rresp.kdf_pw_secondary_len;
                        cockpit_rpc_resp_clear_secrets(&rresp);

                        if (xQueueSend(tp->kdf_queue, &kjob, 0) == pdTRUE) {
                            queued = true;
                        } else {
                            cockpit_zeroize(kjob.pw_primary, sizeof(kjob.pw_primary));
                            cockpit_zeroize(kjob.pw_secondary, sizeof(kjob.pw_secondary));
                            cockpit_free(kjob.req_id);
                            kjob.req_id = NULL;
                        }
                    } else {
                        cockpit_rpc_resp_clear_secrets(&rresp);
                    }

                    cockpit_free(resp_buf);
                    if (!queued) {
                        tp_outbound_msg_t msg;
                        memset(&msg, 0, sizeof(msg));
                        msg.is_ws = false;
                        msg.httpd_req = job.httpd_req;
                        msg.http_status = 429u;
                        msg.close_after_send = true;
                        if (!enqueue_outbound_msg(inst, &msg, false) && job.httpd_req != NULL) {
                            (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
                        }
                    }
                } else if (!rresp.suppress_response) {
                    cockpit_rpc_resp_clear_secrets(&rresp);
                    if (rresp.revoke_caller_ws) {
                        mark_session_ws_close(inst, job.session_id_hex, 4401u);
                    }
                    tp_outbound_msg_t msg;
                    memset(&msg, 0, sizeof(msg));
                    msg.is_ws = job.is_ws;
                    msg.fd = job.fd;
                    msg.conn_slot = job.conn_slot;
                    msg.conn_gen = job.conn_gen;
                    msg.httpd_req = job.httpd_req;
                    msg.payload = resp_buf;
                    msg.payload_len = rresp.json_body_len;
                    msg.http_status = rresp.http_status;
                    msg.trigger_tls_reload = rresp.trigger_tls_reload;
                    if (rresp.clear_session_cookie) {
                        (void)snprintf(msg.set_cookie, sizeof(msg.set_cookie),
                            "esp_cockpit_session=; Path=/; Max-Age=0; Secure; HttpOnly; SameSite=Strict");
                    }
                    if (!enqueue_outbound_msg(inst, &msg, false)) {
                        main_resp_enqueued = false;
                        if (msg.trigger_tls_reload) {
                            cockpit_transport_notify_reload_tls_owned(inst);
                        }
                        if (job.httpd_req != NULL) {
                            (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
                        }
                        cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
                        free_zeroized_buf(resp_buf, rresp.json_body_len);
                    }
                } else {
                    cockpit_rpc_resp_clear_secrets(&rresp);
                    cockpit_free(resp_buf);
                    if (job.httpd_req != NULL) {
                        (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
                    }
                }

                if (rresp.followup_json != NULL) {
                    if (main_resp_enqueued) {
                        tp_outbound_msg_t fmsg;
                        memset(&fmsg, 0, sizeof(fmsg));
                        fmsg.is_ws = true;
                        fmsg.fd = job.fd;
                        fmsg.conn_slot = job.conn_slot;
                        fmsg.conn_gen = job.conn_gen;
                        fmsg.payload = rresp.followup_json;
                        fmsg.payload_len = rresp.followup_json_len;
                        /* Route FI-01 followup report on resp queue for strict FIFO order after ack. */
                        if (!enqueue_outbound_msg(inst, &fmsg, false)) {
                            mark_session_ws_close(inst, job.session_id_hex, 1011u);
                            cockpit_free(rresp.followup_json);
                        }
                    } else {
                        cockpit_free(rresp.followup_json);
                    }
                }
            } else if (job.httpd_req != NULL) {
                (void)xQueueSend(tp->req_reclaim_queue, &job.httpd_req, 0);
            }

            cockpit_mutex_lock(&inst->rpc_queue_lock);
            if (job.is_ws && job.ws_inflight_id != NULL &&
                job.conn_slot < tp->max_conns &&
                tp->conns[job.conn_slot].inflight_conn_gen == job.conn_gen) {
                cockpit_tp_inflight_remove(tp->conns[job.conn_slot].inflight_ids, job.ws_inflight_id);
            }
            tp->worker_busy = false;
            cockpit_mutex_unlock(&inst->rpc_queue_lock);
            cockpit_free(job.ws_inflight_id);
            cockpit_zeroize(job.session_id_hex, sizeof(job.session_id_hex));
            cockpit_zeroize(job.session_csrf_hex, sizeof(job.session_csrf_hex));
            cockpit_zeroize(job.req_csrf_hdr, sizeof(job.req_csrf_hdr));
            free_zeroized_buf(job.body, job.body_len);
        }

        uint32_t next_ms = 50u;
        (void)cockpit_sub_step_refresh(inst, cockpit_time_us(), sub_emit_cb, inst, &next_ms);
        wait_ms = (next_ms < 50u) ? next_ms : 50u;
    }

    xEventGroupSetBits(tp->events, WORKER_DONE_BIT);
    vTaskDelete(NULL);
}

static void pump_reclaim_queue(cockpit_transport_t *tp)
{
    httpd_req_t *req = NULL;
    while (xQueueReceive(tp->req_reclaim_queue, &req, 0) == pdTRUE) {
        if (req != NULL) {
            (void)httpd_req_async_handler_complete(req);
            __atomic_fetch_sub(&tp->pending_async_reqs, 1, __ATOMIC_SEQ_CST);
        }
    }
}

typedef struct {
    uint32_t sub_slot;
    uint64_t sub_gen;
    uint32_t conn_slot;
    uint64_t conn_gen;
    size_t bytes;
} drain_refund_t;

static void drain_notify_queue_with_refunds(esp_cockpit_handle_t inst, cockpit_transport_t *tp)
{
    drain_refund_t refunds[32];
    size_t refund_count = 0u;
    tp_outbound_msg_t nmsg;

    for (;;) {
        refund_count = 0u;
        bool more = false;
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        while (refund_count < 32u && xQueueReceive(tp->outbound_notify_queue, &nmsg, 0) == pdTRUE) {
            if (nmsg.is_notify && nmsg.payload_len > 0u) {
                refunds[refund_count].sub_slot = nmsg.sub_slot;
                refunds[refund_count].sub_gen = nmsg.sub_gen;
                refunds[refund_count].conn_slot = nmsg.conn_slot;
                refunds[refund_count].conn_gen = nmsg.conn_gen;
                refunds[refund_count].bytes = nmsg.payload_len;
                refund_count++;
            }
            cockpit_free(nmsg.payload);
        }
        more = (uxQueueMessagesWaiting(tp->outbound_notify_queue) > 0u);
        cockpit_mutex_unlock(&inst->rpc_queue_lock);

        for (size_t i = 0u; i < refund_count; i++) {
            cockpit_sub_refund_notify(
                inst,
                refunds[i].sub_slot,
                refunds[i].sub_gen,
                refunds[i].conn_slot,
                refunds[i].conn_gen,
                refunds[i].bytes);
        }
        if (!more) {
            break;
        }
    }
}

static bool has_pending_ws_close(esp_cockpit_handle_t inst, cockpit_transport_t *tp)
{
    bool pending = false;
    cockpit_mutex_lock(&inst->session_lock);
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        if (tp->conns[i].active && tp->conns[i].is_ws && tp->conns[i].pending_close_code != 0u) {
            pending = true;
            break;
        }
    }
    cockpit_mutex_unlock(&inst->session_lock);
    return pending;
}

static void drain_and_stop_https(esp_cockpit_handle_t inst, uint16_t ws_close_code)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL || tp->https_hd == NULL) {
        return;
    }

    cockpit_mutex_lock(&inst->state_lock);
    tp->draining = true;
    inst->kdf_cancel = true;
    cockpit_mutex_unlock(&inst->state_lock);

    mark_session_ws_close(inst, NULL, ws_close_code);

    /* Abort queued RPC/KDF jobs and notifications cleanly under L6. */
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    tp_rpc_job_t rjob;
    while (xQueueReceive(tp->rpc_queue, &rjob, 0) == pdTRUE) {
        if (rjob.httpd_req != NULL) {
            (void)xQueueSend(tp->req_reclaim_queue, &rjob.httpd_req, 0);
        }
        cockpit_free(rjob.ws_inflight_id);
        cockpit_zeroize(rjob.session_id_hex, sizeof(rjob.session_id_hex));
        cockpit_zeroize(rjob.session_csrf_hex, sizeof(rjob.session_csrf_hex));
        cockpit_zeroize(rjob.req_csrf_hdr, sizeof(rjob.req_csrf_hdr));
        free_zeroized_buf(rjob.body, rjob.body_len);
    }
    tp->rpc_queued_bytes = 0u;
    for (uint32_t i = 0u; i < tp->max_conns; i++) {
        cockpit_tp_inflight_clear(tp->conns[i].inflight_ids);
    }
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    drain_notify_queue_with_refunds(inst, tp);

    tp_kdf_job_t kjob;
    while (xQueueReceive(tp->kdf_queue, &kjob, 0) == pdTRUE) {
        cockpit_zeroize(kjob.pw_primary, sizeof(kjob.pw_primary));
        cockpit_zeroize(kjob.pw_secondary, sizeof(kjob.pw_secondary));
        cockpit_zeroize(kjob.caller_session_hex, sizeof(kjob.caller_session_hex));
        cockpit_free(kjob.req_id);
        if (kjob.httpd_req != NULL) {
            (void)xQueueSend(tp->req_reclaim_queue, &kjob.httpd_req, 0);
        }
    }

    /* Active pump loop: never stop httpd_ssl_stop() while any ingress, RPC, KDF, or async req is live. */
    const int64_t now_start = cockpit_time_us();
    const int64_t close_flush_deadline = now_start + 150000LL;
    for (;;) {
        pump_reclaim_queue(tp);
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        const bool wb = tp->worker_busy;
        cockpit_mutex_unlock(&inst->rpc_queue_lock);
        if (__atomic_load_n(&tp->in_http_rpc_ingress, __ATOMIC_SEQ_CST) == 0 &&
            __atomic_load_n(&tp->in_flight_kdf, __ATOMIC_SEQ_CST) == 0 &&
            !wb) {
            tp_outbound_msg_t msg;
            bool deferred_reload_tls = false;
            cockpit_mutex_lock(&inst->rpc_queue_lock);
            while (xQueueReceive(tp->outbound_resp_queue, &msg, 0) == pdTRUE) {
                if (msg.trigger_tls_reload) {
                    deferred_reload_tls = true;
                }
                if (msg.httpd_req != NULL) {
                    (void)xQueueSend(tp->req_reclaim_queue, &msg.httpd_req, 0);
                }
                cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
                free_zeroized_buf(msg.payload, msg.payload_len);
            }
            cockpit_mutex_unlock(&inst->rpc_queue_lock);
            drain_notify_queue_with_refunds(inst, tp);
            if (deferred_reload_tls) {
                cockpit_transport_notify_reload_tls_owned(inst);
            }
            pump_reclaim_queue(tp);
            if (__atomic_load_n(&tp->pending_async_reqs, __ATOMIC_SEQ_CST) == 0 &&
                __atomic_load_n(&tp->in_http_rpc_ingress, __ATOMIC_SEQ_CST) == 0) {
                /* Brief grace window so Context A can flush WSS 1012 Close frames. */
                if (!has_pending_ws_close(inst, tp) || cockpit_time_us() >= close_flush_deadline) {
                    break;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    cockpit_mutex_lock(&inst->state_lock);
    tp->https_stopping = true;
    httpd_handle_t hd_to_stop = tp->https_hd;
    cockpit_mutex_unlock(&inst->state_lock);

    if (hd_to_stop != NULL) {
        (void)httpd_ssl_stop(hd_to_stop);
    }
    cockpit_mutex_lock(&inst->rpc_queue_lock);
    tp->outbound_drain_scheduled = false;
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    cockpit_mutex_lock(&inst->state_lock);
    tp->https_hd = NULL;
    tp->https_stopping = false;
    tp->draining = false;
    inst->kdf_cancel = false;
    cockpit_mutex_unlock(&inst->state_lock);
}

static void cockpit_httpd_noop_free_ctx(void *ctx)
{
    (void)ctx;
}

static esp_err_t start_https_server(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    uint8_t *cert = NULL;
    size_t cert_len = 0u;
    uint8_t *key = NULL;
    size_t key_len = 0u;
    if (cockpit_pki_load_active_identity(inst, &cert, &cert_len, &key, &key_len) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }

    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
    conf.tls_version = ESP_TLS_VER_ANY;
    conf.ciphersuites_list = k_cockpit_ciphersuites;
    conf.session_tickets = false;
    conf.port_secure = inst->cfg.http.https_port;
    conf.httpd.stack_size = 10240u;
    conf.httpd.max_open_sockets =
        (uint16_t)(inst->cfg.limits.max_http_connections + inst->cfg.limits.max_websocket_connections + 2u);
    conf.httpd.max_resp_headers = 16u;
    conf.httpd.max_uri_handlers = 8u;
    conf.httpd.send_wait_timeout = 2u;
    conf.httpd.recv_wait_timeout = 5u;
    conf.httpd.lru_purge_enable = true;
    conf.httpd.global_user_ctx = inst;
    /* Prevent httpd_stop() from calling free(inst) on reload, stop, or recovery entry. */
    conf.httpd.global_user_ctx_free_fn = cockpit_httpd_noop_free_ctx;
    conf.httpd.open_fn = cockpit_https_open_fn;
    conf.httpd.close_fn = cockpit_https_close_fn;
    if (tp->has_bind_if) {
        conf.httpd.if_name = &tp->bind_ifr;
    }
    conf.servercert = cert;
    conf.servercert_len = cert_len;
    conf.prvtkey_pem = key;
    conf.prvtkey_len = key_len;

    httpd_handle_t hd = NULL;
    const esp_err_t err = httpd_ssl_start(&hd, &conf);

    /* Zeroize temporary PEM private key copy immediately after httpd_ssl_start(). */
    cockpit_zeroize(key, key_len);
    cockpit_free(key);
    cockpit_free(cert);

    if (err != ESP_OK) {
        return err;
    }

    static const httpd_uri_t k_uri_root = {
        .uri = "/", .method = HTTP_GET, .handler = static_get_handler, .user_ctx = NULL,
    };
    httpd_uri_t u_root = k_uri_root;
    u_root.user_ctx = inst;
    (void)httpd_register_uri_handler(hd, &u_root);

    httpd_uri_t u_rpc = {
        .uri = "/rpc", .method = HTTP_POST, .handler = rpc_post_handler, .user_ctx = inst,
    };
    (void)httpd_register_uri_handler(hd, &u_rpc);

    httpd_uri_t u_ws = {
        .uri = "/rpc/ws",
        .method = HTTP_GET,
        .handler = ws_frame_handler,
        .user_ctx = inst,
        .is_websocket = true,
        .handle_ws_control_frames = true,
        .ws_pre_handshake_cb = ws_pre_handshake_cb,
        .ws_post_handshake_cb = ws_post_handshake_cb,
    };
    (void)httpd_register_uri_handler(hd, &u_ws);

    cockpit_mutex_lock(&inst->rpc_queue_lock);
    tp->outbound_drain_scheduled = false;
    cockpit_mutex_unlock(&inst->rpc_queue_lock);
    tp->https_hd = hd;
    return ESP_OK;
}

#if CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
static bool check_rec_host(httpd_req_t *req)
{
    char host[64] = {0};
    return (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK &&
            strcmp(host, REC_AP_IP_STR) == 0);
}

static bool check_rec_origin(httpd_req_t *req)
{
    char origin[64] = {0};
    return (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) == ESP_OK &&
            strcmp(origin, "http://" REC_AP_IP_STR) == 0);
}

static void set_security_headers_recovery(httpd_req_t *req)
{
    (void)httpd_resp_set_hdr(req, "Content-Security-Policy", k_cockpit_recovery_csp);
    (void)httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    (void)httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    (void)httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
}

static esp_err_t rec_get_root(httpd_req_t *req)
{
    if (!check_rec_host(req)) {
        send_early_reject_and_close(req, "403 Forbidden", "");
        return ESP_FAIL;
    }
    (void)httpd_resp_set_type(req, "text/html; charset=utf-8");
    set_security_headers_recovery(req);
    (void)httpd_resp_send(req, k_cockpit_recovery_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t rec_get_status(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (!check_rec_host(req) || tp == NULL) {
        send_early_reject_and_close(req, "403 Forbidden", "");
        return ESP_FAIL;
    }
    const int64_t rem_us = tp->rec_deadline_us - cockpit_time_us();
    const int rem_s = (rem_us > 0) ? (int)(rem_us / 1000000LL) : 0;
    cockpit_mutex_lock(&inst->state_lock);
    const bool has_csr = inst->has_pending_csr;
    cockpit_mutex_unlock(&inst->state_lock);
    char buf[192];
    (void)snprintf(buf, sizeof(buf),
        "{\"active\":true,\"remainingSeconds\":%d,\"hasPendingCsr\":%s,\"deviceHostname\":\"%s\"}",
        rem_s, has_csr ? "true" : "false", inst->cfg.tls.device_hostname);
    (void)httpd_resp_set_type(req, "application/json");
    set_security_headers_recovery(req);
    (void)httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t rec_post_csr(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    if (!check_rec_host(req) || !check_rec_origin(req)) {
        send_early_reject_and_close(req, "403 Forbidden", "");
        return ESP_FAIL;
    }
    if (cockpit_maint_acquire_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC) != ESP_OK) {
        send_early_reject_and_close(req, "503 Service Unavailable", "{\"error\":\"busy\"}");
        return ESP_FAIL;
    }
    char *csr = (char *)cockpit_calloc_psram_preferred(2048u, 1u);
    size_t csr_len = 0u;
    esp_err_t err = (csr != NULL)
        ? cockpit_pki_generate_csr(inst, true, csr, 2048u, &csr_len)
        : ESP_ERR_NO_MEM;
    (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    if (err != ESP_OK) {
        cockpit_free(csr);
        send_early_reject_and_close(req, "500 Internal Server Error", "{\"error\":\"csr_failed\"}");
        return ESP_FAIL;
    }
    (void)httpd_resp_set_type(req, "application/x-pem-file");
    (void)httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"device.csr\"");
    set_security_headers_recovery(req);
    (void)httpd_resp_send(req, csr, HTTPD_RESP_USE_STRLEN);
    cockpit_free(csr);
    return ESP_OK;
}

static esp_err_t rec_post_cert(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (!check_rec_host(req) || !check_rec_origin(req) || tp == NULL) {
        send_early_reject_and_close(req, "403 Forbidden", "");
        return ESP_FAIL;
    }
    if (req->content_len == 0u) {
        send_early_reject_and_close(req, "400 Bad Request", "");
        return ESP_FAIL;
    }
    if (req->content_len > inst->cfg.limits.max_request_bytes) {
        send_early_reject_and_close(req, "413 Content Too Large", "");
        return ESP_FAIL;
    }
    if (cockpit_maint_acquire_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC) != ESP_OK) {
        send_early_reject_and_close(req, "503 Service Unavailable", "{\"error\":\"busy\"}");
        return ESP_FAIL;
    }
    char *body = (char *)cockpit_alloc_psram_preferred(req->content_len + 1u);
    if (body == NULL) {
        (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
        send_early_reject_and_close(req, "503 Service Unavailable", "");
        return ESP_FAIL;
    }
    size_t got = 0u;
    while (got < req->content_len) {
        const int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) {
            cockpit_free(body);
            (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
            send_early_reject_and_close(req, "400 Bad Request", "");
            return ESP_FAIL;
        }
        got += (size_t)r;
    }
    body[got] = '\0';

    char ct[64] = {0};
    const size_t ct_len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (ct_len == 0u || ct_len >= sizeof(ct) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct)) != ESP_OK) {
        cockpit_free(body);
        (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
        send_early_reject_and_close(req, "415 Unsupported Media Type", "");
        return ESP_FAIL;
    }
    const bool is_json = cockpit_rpc_content_type_is_json(ct);
    const bool is_pem = tp_content_type_matches_media(ct, "application/x-pem-file") ||
                        tp_content_type_matches_media(ct, "text/plain") ||
                        tp_content_type_matches_media(ct, "application/octet-stream");
    if (!is_json && !is_pem) {
        cockpit_free(body);
        (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
        send_early_reject_and_close(req, "415 Unsupported Media Type", "");
        return ESP_FAIL;
    }
    esp_err_t ierr = ESP_ERR_INVALID_ARG;
    if (is_json) {
        cockpit_json_scan_ctx_t *scan_ctx =
            (cockpit_json_scan_ctx_t *)cockpit_alloc_psram_preferred(sizeof(*scan_ctx));
        if (scan_ctx == NULL) {
            ierr = ESP_ERR_NO_MEM;
        } else {
            cJSON *root = NULL;
            if (cockpit_json_parse_strict(scan_ctx, body, got, &root) == ESP_OK && root != NULL) {
                const cJSON *pem = cJSON_GetObjectItemCaseSensitive(root, "certPem");
                if (cJSON_IsString(pem) && pem->valuestring != NULL) {
                    ierr = cockpit_pki_import_certificate_ex(
                        inst, (const uint8_t *)pem->valuestring, strlen(pem->valuestring) + 1u, false);
                }
            }
            cJSON_Delete(root);
            cockpit_free(scan_ctx);
        }
    } else {
        ierr = cockpit_pki_import_certificate_ex(inst, (const uint8_t *)body, got + 1u, false);
    }
    cockpit_free(body);
    (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);

    if (ierr == ESP_ERR_NO_MEM) {
        send_early_reject_and_close(req, "503 Service Unavailable", "{\"error\":\"no_mem\"}");
        return ESP_FAIL;
    }
    if (ierr == ESP_ERR_NOT_FOUND) {
        send_early_reject_and_close(req, "422 Unprocessable Entity", "{\"error\":\"no_pending_csr\",\"message\":\"no pending CSR\"}");
        return ESP_FAIL;
    }
    if (ierr != ESP_OK) {
        send_early_reject_and_close(req, "422 Unprocessable Entity", "{\"error\":\"cert_validation_failed\",\"message\":\"invalid certificate\"}");
        return ESP_FAIL;
    }
    (void)httpd_resp_set_type(req, "application/json");
    set_security_headers_recovery(req);
    (void)httpd_resp_send(req, "{\"imported\":true}", HTTPD_RESP_USE_STRLEN);

    /* Defer closing SoftAP & port-80 server to Context D. */
    cockpit_mutex_lock(&inst->state_lock);
    tp->cmd_exit_recovery = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
    return ESP_OK;
}

static esp_err_t rec_post_cancel(httpd_req_t *req)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)req->user_ctx;
    cockpit_transport_t *tp = get_tp(inst);
    if (!check_rec_host(req) || !check_rec_origin(req) || tp == NULL) {
        send_early_reject_and_close(req, "403 Forbidden", "");
        return ESP_FAIL;
    }
    (void)httpd_resp_set_type(req, "application/json");
    set_security_headers_recovery(req);
    (void)httpd_resp_send(req, "{\"closed\":true}", HTTPD_RESP_USE_STRLEN);

    cockpit_mutex_lock(&inst->state_lock);
    tp->cmd_exit_recovery = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
    return ESP_OK;
}

static esp_err_t start_recovery_ap(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT) {
        wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&wcfg) != ESP_OK) {
            return ESP_FAIL;
        }
        tp->owns_wifi_driver = true;
    } else {
        tp->owns_wifi_driver = false;
    }

    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    base.if_key = REC_AP_IF_KEY;
    base.if_desc = "esp-cockpit recovery ap";
    /* Keep ESP_NETIF_FLAG_AUTOUP intact and match esp_netif_destroy_default_wifi(). */
    tp->rec_ap_netif = esp_netif_create_wifi(WIFI_IF_AP, &base);
    if (tp->rec_ap_netif == NULL) {
        return ESP_ERR_NO_MEM;
    }
    (void)esp_wifi_set_default_wifi_ap_handlers();

    esp_netif_ip_info_t ip_info;
    memset(&ip_info, 0, sizeof(ip_info));
    ip_info.ip.addr = ipaddr_addr(REC_AP_IP_STR);
    ip_info.gw.addr = ipaddr_addr(REC_AP_IP_STR);
    ip_info.netmask.addr = ipaddr_addr("255.255.255.0");
    (void)esp_netif_dhcps_stop(tp->rec_ap_netif);
    (void)esp_netif_set_ip_info(tp->rec_ap_netif, &ip_info);
    (void)esp_netif_dhcps_start(tp->rec_ap_netif);

    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    const size_t ssid_len = strlen(tp->rec_ssid_buf);
    const size_t copy_len = (ssid_len <= sizeof(ap_cfg.ap.ssid)) ? ssid_len : sizeof(ap_cfg.ap.ssid);
    memcpy(ap_cfg.ap.ssid, tp->rec_ssid_buf, copy_len);
    ap_cfg.ap.ssid_len = (uint8_t)copy_len;
    strncpy((char *)ap_cfg.ap.password, tp->rec_pass_buf, sizeof(ap_cfg.ap.password) - 1u);
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_cfg.ap.max_connection = 2;
    if (!tp->owns_wifi_driver) {
        (void)esp_wifi_stop();
    }
    const esp_err_t werr =
        (esp_wifi_set_mode(WIFI_MODE_AP) == ESP_OK &&
         esp_wifi_set_config(WIFI_IF_AP, &ap_cfg) == ESP_OK &&
         esp_wifi_start() == ESP_OK) ? ESP_OK : ESP_FAIL;
    cockpit_zeroize(&ap_cfg, sizeof(ap_cfg));
    cockpit_zeroize(tp->rec_pass_buf, sizeof(tp->rec_pass_buf));
    if (werr != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start recovery SoftAP");
        return ESP_FAIL;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    memset(&tp->rec_ap_ifr, 0, sizeof(tp->rec_ap_ifr));
    if (esp_netif_get_netif_impl_name(tp->rec_ap_netif, tp->rec_ap_ifr.ifr_name) != ESP_OK ||
        tp->rec_ap_ifr.ifr_name[0] == '\0') {
        ESP_LOGE(TAG, "Failed to resolve recovery SoftAP interface name");
        return ESP_FAIL;
    }

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    /* P0-3: port-80 recovery handles PSA/X.509 PKI -> never use default 4096 B stack! */
    hcfg.stack_size = 10240u;
    hcfg.server_port = 80u;
    hcfg.ctrl_port = 32769u;
    hcfg.max_resp_headers = 16u;
    hcfg.max_uri_handlers = 8u;
    hcfg.send_wait_timeout = 2u;
    hcfg.if_name = &tp->rec_ap_ifr;

    if (httpd_start(&tp->rec_hd, &hcfg) != ESP_OK) {
        return ESP_FAIL;
    }
    httpd_uri_t uris[] = {
        { .uri = "/",                .method = HTTP_GET,  .handler = rec_get_root,    .user_ctx = inst },
        { .uri = "/recovery/status", .method = HTTP_GET,  .handler = rec_get_status,  .user_ctx = inst },
        { .uri = "/recovery/csr",    .method = HTTP_POST, .handler = rec_post_csr,    .user_ctx = inst },
        { .uri = "/recovery/cert",   .method = HTTP_POST, .handler = rec_post_cert,   .user_ctx = inst },
        { .uri = "/recovery/cancel", .method = HTTP_POST, .handler = rec_post_cancel, .user_ctx = inst },
    };
    for (size_t i = 0u; i < sizeof(uris) / sizeof(uris[0]); i++) {
        (void)httpd_register_uri_handler(tp->rec_hd, &uris[i]);
    }
    tp->rec_deadline_us = cockpit_time_us() + ((int64_t)tp->rec_cfg.window_duration_ms * 1000LL);
    return ESP_OK;
}

static void stop_recovery_ap(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp->rec_hd != NULL) {
        (void)httpd_stop(tp->rec_hd);
        tp->rec_hd = NULL;
    }
    if (tp->rec_ap_netif != NULL) {
        (void)esp_netif_dhcps_stop(tp->rec_ap_netif);
        (void)esp_wifi_stop();
        esp_netif_destroy_default_wifi(tp->rec_ap_netif);
        tp->rec_ap_netif = NULL;
    }
    if (tp->owns_wifi_driver) {
        (void)esp_wifi_deinit();
        tp->owns_wifi_driver = false;
    }
    cockpit_zeroize(tp->rec_pass_buf, sizeof(tp->rec_pass_buf));
}
#endif /* CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP */

static void lifecycle_task_fn(void *arg)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)arg;
    cockpit_transport_t *tp = get_tp(inst);

    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
        pump_reclaim_queue(tp);
        pump_event_queue(inst);

        /* Retry outbound drain if previous httpd_queue_work() failed on full ctrl_sock. */
        cockpit_mutex_lock(&inst->rpc_queue_lock);
        const bool pending_out = (uxQueueMessagesWaiting(tp->outbound_resp_queue) > 0u ||
                                  uxQueueMessagesWaiting(tp->outbound_notify_queue) > 0u);
        const bool not_sched = !tp->outbound_drain_scheduled;
        cockpit_mutex_unlock(&inst->rpc_queue_lock);
        if (pending_out && not_sched && tp->https_hd != NULL) {
            schedule_outbound_drain_locked_none(inst);
        }

        cockpit_mutex_lock(&inst->state_lock);
        const bool do_stop = tp->cmd_stop;
        const bool do_eval = tp->cmd_eval_web;
        const bool do_reload = tp->cmd_reload_tls;
        const bool do_enter_rec = tp->cmd_enter_recovery;
        const bool do_exit_rec = tp->cmd_exit_recovery;
        tp->cmd_eval_web = false;
        tp->cmd_reload_tls = false;
        tp->cmd_enter_recovery = false;
        tp->cmd_exit_recovery = false;
        esp_cockpit_state_t cur_st = inst->state;
        const bool net_ready = inst->network_ready;
        if (cur_st != ESP_COCKPIT_STATE_STOPPING) {
            cockpit_pki_refresh_time_status_locked(inst, cockpit_time_utc_sec());
        }
        const bool usable = inst->identity_usable;
        const bool locked = inst->https_locked;
        const bool emit_cert_expired = (cur_st != ESP_COCKPIT_STATE_STOPPING &&
                                        usable &&
                                        inst->cert_info.is_expired &&
                                        !inst->cert_expired_notified);
        if (emit_cert_expired) {
            inst->cert_expired_notified = true;
        }
        cockpit_mutex_unlock(&inst->state_lock);

        if (emit_cert_expired && !do_stop) {
            esp_cockpit_event_data_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.event_id = ESP_COCKPIT_EVENT_CERT_EXPIRED;
            cockpit_transport_dispatch_event(inst, &ev);
        }

        if (do_stop) {
            drain_and_stop_https(inst, 1012u);
#if CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
            stop_recovery_ap(inst);
#endif
            tp->worker_exit = true;
            tp->kdf_exit = true;
            if (tp->worker_task != NULL) {
                xTaskNotifyGive(tp->worker_task);
            }
            EventBits_t wait_bits = 0;
            if (tp->worker_task != NULL) {
                wait_bits |= WORKER_DONE_BIT;
            }
            if (tp->kdf_task_count >= 1u) {
                wait_bits |= KDF0_DONE_BIT;
            }
            if (tp->kdf_task_count >= 2u) {
                wait_bits |= KDF1_DONE_BIT;
            }
            if (wait_bits != 0) {
                /* Per 02-spec-c-api.md Sec. 4.1, stop() must wait for running callbacks and KDF tasks to finish. */
                (void)xEventGroupWaitBits(tp->events, wait_bits, pdFALSE, pdTRUE, portMAX_DELAY);
            }
            cockpit_sub_reset_runtime(inst, false);
            cockpit_op_stop_reset_all(inst);
            cockpit_mutex_lock(&inst->session_lock);
            (void)cockpit_session_revoke_all(&inst->session_mgr);
            cockpit_mutex_unlock(&inst->session_lock);
            if (tp->web_quota_held) {
                web_quota_release();
                tp->web_quota_held = false;
            }
            cockpit_mutex_lock(&inst->nvs_audit_lock);
            if (inst->audit_ctx.initialized) {
                (void)cockpit_audit_flush(&inst->audit_ctx);
                inst->audit_ctx.initialized = false;
                inst->audit_ctx.store = NULL;
            }
            memset(&inst->store, 0, sizeof(inst->store));
            cockpit_mutex_unlock(&inst->nvs_audit_lock);
            cockpit_nvs_store_close(&tp->nvs);
            cockpit_mutex_lock(&inst->state_lock);
            inst->has_store = false;
            inst->init_window_open = false;
            inst->init_window_deadline_us = 0;
            inst->state = ESP_COCKPIT_STATE_STOPPED;
            inst->recovery_window_open = false;
            if (inst->maint_owner == COCKPIT_MAINT_OWNER_TLS_RELOAD) {
                inst->maint_owner = COCKPIT_MAINT_OWNER_NONE;
            }
            cockpit_mutex_unlock(&inst->state_lock);
            pump_event_queue(inst);
            emit_state_change(inst, cur_st, ESP_COCKPIT_STATE_STOPPED, ESP_OK);
            xEventGroupSetBits(tp->events, WEB_STOP_BIT);
            vTaskDelete(NULL);
            return;
        }

        const int64_t now_us = cockpit_time_us();
        cockpit_op_reap_and_check_timeouts(inst, now_us);

        bool init_timed_out = false;
        cockpit_mutex_lock(&inst->state_lock);
        if (inst->init_window_open && inst->init_window_deadline_us > 0 &&
            now_us >= inst->init_window_deadline_us) {
            inst->init_window_open = false;
            inst->init_window_deadline_us = 0;
            init_timed_out = true;
        }
        cockpit_mutex_unlock(&inst->state_lock);
        if (init_timed_out) {
            esp_cockpit_event_data_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.event_id = ESP_COCKPIT_EVENT_INIT_WINDOW_CLOSED;
            ev.data.init_window_closed.completed = false;
            cockpit_transport_dispatch_event(inst, &ev);
        }

        if (do_reload) {
            if (cur_st == ESP_COCKPIT_STATE_READY) {
                drain_and_stop_https(inst, 1012u);
                cockpit_mutex_lock(&inst->state_lock);
                cockpit_pki_refresh_time_status_locked(inst, cockpit_time_utc_sec());
                const bool rl_net_ready = inst->network_ready;
                const bool rl_usable = inst->identity_usable;
                const bool rl_locked = inst->https_locked;
                cockpit_mutex_unlock(&inst->state_lock);
                if (rl_locked || !rl_usable || !rl_net_ready) {
                    if (tp->web_quota_held) {
                        web_quota_release();
                        tp->web_quota_held = false;
                    }
                } else if (!tp->web_quota_held && !web_quota_acquire()) {
                    const esp_cockpit_state_t old_st = cur_st;
                    cockpit_mutex_lock(&inst->state_lock);
                    inst->state = ESP_COCKPIT_STATE_ERROR;
                    cur_st = ESP_COCKPIT_STATE_ERROR;
                    cockpit_mutex_unlock(&inst->state_lock);
                    emit_state_change(inst, old_st, ESP_COCKPIT_STATE_ERROR, ESP_ERR_INVALID_STATE);
                } else {
                    tp->web_quota_held = true;
                    const esp_err_t rerr = start_https_server(inst);
                    if (rerr != ESP_OK) {
                        if (tp->web_quota_held) {
                            web_quota_release();
                            tp->web_quota_held = false;
                        }
                        const esp_cockpit_state_t old_st = cur_st;
                        cockpit_mutex_lock(&inst->state_lock);
                        inst->state = ESP_COCKPIT_STATE_ERROR;
                        cur_st = ESP_COCKPIT_STATE_ERROR;
                        cockpit_mutex_unlock(&inst->state_lock);
                        emit_state_change(inst, old_st, ESP_COCKPIT_STATE_ERROR, rerr);
                    }
                }
            }
            (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_TLS_RELOAD);
        }

#if CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
        bool entered_rec = false;
        if (do_enter_rec && (cur_st == ESP_COCKPIT_STATE_READY || cur_st == ESP_COCKPIT_STATE_WAITING_FOR_NETWORK)) {
            drain_and_stop_https(inst, 1012u);
            if (!tp->web_quota_held && !web_quota_acquire()) {
                ESP_LOGE(TAG, "Failed to acquire global web quota for recovery window");
                const esp_cockpit_state_t old_st = cur_st;
                cockpit_mutex_lock(&inst->state_lock);
                inst->recovery_window_open = false;
                inst->state = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                cur_st = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                cockpit_mutex_unlock(&inst->state_lock);
                emit_state_change(inst, old_st, ESP_COCKPIT_STATE_WAITING_FOR_NETWORK, ESP_ERR_INVALID_STATE);
            } else {
                tp->web_quota_held = true;
                entered_rec = true;
                const esp_cockpit_state_t old_st = cur_st;
                cockpit_mutex_lock(&inst->state_lock);
                inst->state = ESP_COCKPIT_STATE_PROVISIONING;
                cur_st = ESP_COCKPIT_STATE_PROVISIONING;
                inst->recovery_window_open = true;
                cockpit_mutex_unlock(&inst->state_lock);
                emit_state_change(inst, old_st, ESP_COCKPIT_STATE_PROVISIONING, ESP_OK);
                if (start_recovery_ap(inst) != ESP_OK) {
                    stop_recovery_ap(inst);
                    if (tp->web_quota_held) {
                        web_quota_release();
                        tp->web_quota_held = false;
                    }
                    cockpit_mutex_lock(&inst->state_lock);
                    inst->recovery_window_open = false;
                    inst->state = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                    cur_st = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                    cockpit_mutex_unlock(&inst->state_lock);
                    emit_state_change(inst, ESP_COCKPIT_STATE_PROVISIONING, ESP_COCKPIT_STATE_WAITING_FOR_NETWORK, ESP_FAIL);
                } else {
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                    cockpit_mutex_lock(&inst->state_lock);
                    const bool trusted = inst->time_trusted;
                    cockpit_mutex_unlock(&inst->state_lock);
                    cockpit_mutex_lock(&inst->nvs_audit_lock);
                    if (inst->audit_ctx.initialized) {
                        (void)cockpit_audit_record(&inst->audit_ctx, ESP_COCKPIT_AUDIT_RECOVERY_WINDOW,
                            false, trusted, trusted ? cockpit_time_utc_sec() : 0, now_us);
                    }
                    cockpit_mutex_unlock(&inst->nvs_audit_lock);
#endif
                    esp_cockpit_event_data_t ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.event_id = ESP_COCKPIT_EVENT_RECOVERY_WINDOW_OPENED;
                    cockpit_transport_dispatch_event(inst, &ev);
                }
            }
        }
        if (!entered_rec && cur_st == ESP_COCKPIT_STATE_PROVISIONING &&
            (do_exit_rec || (tp->rec_deadline_us > 0 && now_us >= tp->rec_deadline_us))) {
            stop_recovery_ap(inst);
            if (tp->web_quota_held) {
                web_quota_release();
                tp->web_quota_held = false;
            }
            const esp_cockpit_state_t old_st = cur_st;
            cockpit_mutex_lock(&inst->state_lock);
            inst->recovery_window_open = false;
            inst->state = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
            cur_st = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
            tp->cmd_eval_web = true;
            cockpit_mutex_unlock(&inst->state_lock);
            emit_state_change(inst, old_st, ESP_COCKPIT_STATE_WAITING_FOR_NETWORK, ESP_OK);
            {
                esp_cockpit_event_data_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.event_id = ESP_COCKPIT_EVENT_RECOVERY_WINDOW_CLOSED;
                cockpit_transport_dispatch_event(inst, &ev);
            }
        }
#else
        (void)do_enter_rec;
        (void)do_exit_rec;
#endif

        if (do_eval) {
            if (cur_st == ESP_COCKPIT_STATE_WAITING_FOR_NETWORK && net_ready && usable && !locked) {
                if (!tp->web_quota_held && !web_quota_acquire()) {
                    const esp_cockpit_state_t old_st = cur_st;
                    cockpit_mutex_lock(&inst->state_lock);
                    inst->state = ESP_COCKPIT_STATE_ERROR;
                    cur_st = ESP_COCKPIT_STATE_ERROR;
                    cockpit_mutex_unlock(&inst->state_lock);
                    emit_state_change(inst, old_st, ESP_COCKPIT_STATE_ERROR, ESP_ERR_INVALID_STATE);
                } else {
                    tp->web_quota_held = true;
                    const esp_cockpit_state_t old_st = cur_st;
                    cockpit_mutex_lock(&inst->state_lock);
                    inst->state = ESP_COCKPIT_STATE_STARTING_WEB;
                    cur_st = ESP_COCKPIT_STATE_STARTING_WEB;
                    cockpit_mutex_unlock(&inst->state_lock);
                    emit_state_change(inst, old_st, ESP_COCKPIT_STATE_STARTING_WEB, ESP_OK);
                    const esp_err_t serr = start_https_server(inst);
                    if (serr == ESP_OK) {
                        cockpit_mutex_lock(&inst->state_lock);
                        inst->state = ESP_COCKPIT_STATE_READY;
                        cur_st = ESP_COCKPIT_STATE_READY;
                        cockpit_mutex_unlock(&inst->state_lock);
                        emit_state_change(inst, ESP_COCKPIT_STATE_STARTING_WEB, ESP_COCKPIT_STATE_READY, ESP_OK);
                    } else {
                        web_quota_release();
                        tp->web_quota_held = false;
                        cockpit_mutex_lock(&inst->state_lock);
                        inst->state = ESP_COCKPIT_STATE_ERROR;
                        cur_st = ESP_COCKPIT_STATE_ERROR;
                        cockpit_mutex_unlock(&inst->state_lock);
                        emit_state_change(inst, ESP_COCKPIT_STATE_STARTING_WEB, ESP_COCKPIT_STATE_ERROR, serr);
                    }
                }
            } else if (cur_st == ESP_COCKPIT_STATE_READY && !net_ready) {
                drain_and_stop_https(inst, 1012u);
                if (tp->web_quota_held) {
                    web_quota_release();
                    tp->web_quota_held = false;
                }
                const esp_cockpit_state_t old_st = cur_st;
                cockpit_mutex_lock(&inst->state_lock);
                inst->state = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                cur_st = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
                cockpit_mutex_unlock(&inst->state_lock);
                emit_state_change(inst, old_st, ESP_COCKPIT_STATE_WAITING_FOR_NETWORK, ESP_OK);
            }
        }

        /* Enforce live certificate expiry lock/unlock even without an explicit network toggle. */
        if (cur_st == ESP_COCKPIT_STATE_READY && net_ready) {
            if (locked && tp->https_hd != NULL) {
                drain_and_stop_https(inst, 1012u);
                if (tp->web_quota_held) {
                    web_quota_release();
                    tp->web_quota_held = false;
                }
            } else if (!locked && usable && tp->https_hd == NULL) {
                if (tp->web_quota_held || web_quota_acquire()) {
                    tp->web_quota_held = true;
                    const esp_err_t serr = start_https_server(inst);
                    if (serr != ESP_OK) {
                        web_quota_release();
                        tp->web_quota_held = false;
                        const esp_cockpit_state_t old_st = cur_st;
                        cockpit_mutex_lock(&inst->state_lock);
                        inst->state = ESP_COCKPIT_STATE_ERROR;
                        cur_st = ESP_COCKPIT_STATE_ERROR;
                        cockpit_mutex_unlock(&inst->state_lock);
                        emit_state_change(inst, old_st, ESP_COCKPIT_STATE_ERROR, serr);
                    }
                }
            }
        }

        /* Session expiry sweep (idle 30m / absolute 24h) and WS Ping/Pong keepalive. */
        if (tp->https_hd != NULL) {
            const int64_t ping_us = (int64_t)inst->cfg.http.ws_ping_interval_ms * 1000LL;
            const int64_t pong_us = (int64_t)inst->cfg.http.ws_pong_timeout_ms * 1000LL;
            bool need_drain = false;

            if (now_us - tp->last_sess_sweep_us >= 1000000LL) {
                tp->last_sess_sweep_us = now_us;
                cockpit_mutex_lock(&inst->session_lock);
                if (cockpit_tp_sweep_sessions_and_pongs(
                        tp->conns, tp->max_conns, &inst->session_mgr, now_us, pong_us)) {
                    need_drain = true;
                }
                cockpit_mutex_unlock(&inst->session_lock);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
                cockpit_mutex_lock(&inst->nvs_audit_lock);
                if (inst->audit_ctx.initialized &&
                    inst->audit_ctx.has_pending_login_fail &&
                    (now_us - inst->audit_ctx.pending_fail_window_start_us) >= COCKPIT_AUDIT_COALESCE_WIN_US) {
                    (void)cockpit_audit_flush(&inst->audit_ctx);
                }
                cockpit_mutex_unlock(&inst->nvs_audit_lock);
#endif
            }

            if (now_us - tp->last_ws_ping_us >= ping_us) {
                tp->last_ws_ping_us = now_us;
                cockpit_mutex_lock(&inst->session_lock);
                if (cockpit_tp_schedule_ws_pings(tp->conns, tp->max_conns, now_us, pong_us)) {
                    need_drain = true;
                }
                cockpit_mutex_unlock(&inst->session_lock);
            }

            if (need_drain) {
                schedule_outbound_drain_locked_none(inst);
            }
        }
    }
}

static esp_err_t sub_wake_target_cb(void *ctx)
{
    cockpit_transport_t *tp = get_tp((esp_cockpit_handle_t)ctx);
    if (tp == NULL || tp->worker_task == NULL) {
        return ESP_FAIL;
    }
    xTaskNotifyGive(tp->worker_task);
    return ESP_OK;
}

static void sub_fault_target_cb(void *ctx, const esp_cockpit_refresh_fault_info_t *fault)
{
    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)ctx;
    mark_session_ws_close(inst, NULL, 1011u);
    esp_cockpit_event_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = ESP_COCKPIT_EVENT_REFRESH_FAULT;
    ev.data.refresh_fault = *fault;
    cockpit_transport_dispatch_event(inst, &ev);
}

static void drain_all_queues_on_stop(cockpit_transport_t *tp);

esp_err_t cockpit_transport_start(esp_cockpit_handle_t inst)
{
    cockpit_mutex_lock(&inst->state_lock);
    if ((inst->state != ESP_COCKPIT_STATE_CREATED && inst->state != ESP_COCKPIT_STATE_STOPPED) ||
        inst->starting || inst->transport != NULL) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    const esp_cockpit_state_t old_st = inst->state;
    inst->starting = true;
    cockpit_mutex_unlock(&inst->state_lock);

    cockpit_transport_t *tp = (cockpit_transport_t *)cockpit_calloc_psram_preferred(1u, sizeof(*tp));
    if (tp == NULL) {
        cockpit_mutex_lock(&inst->state_lock);
        inst->starting = false;
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_NO_MEM;
    }
    tp->inst = inst;
    tp->max_conns = inst->cfg.limits.max_http_connections + inst->cfg.limits.max_websocket_connections + 2u;
    tp->conns = (tp_conn_t *)cockpit_calloc_psram_preferred(tp->max_conns, sizeof(tp_conn_t));
    tp->events = xEventGroupCreate();
    tp->rpc_queue = xQueueCreate(inst->cfg.limits.max_queued_requests, sizeof(tp_rpc_job_t));
    tp->kdf_queue = xQueueCreate(inst->cfg.limits.max_queued_password_verifications, sizeof(tp_kdf_job_t));
    tp->outbound_resp_queue = xQueueCreate(tp->max_conns + inst->cfg.limits.max_queued_requests, sizeof(tp_outbound_msg_t));
    tp->outbound_notify_queue = xQueueCreate(32u, sizeof(tp_outbound_msg_t));
    const UBaseType_t reclaim_cap = (tp->max_conns < 16u) ? 16u : tp->max_conns;
    tp->req_reclaim_queue = xQueueCreate(reclaim_cap, sizeof(httpd_req_t *));
    tp->event_queue = xQueueCreate(16u, sizeof(esp_cockpit_event_data_t));
    if (tp->conns == NULL || tp->events == NULL || tp->rpc_queue == NULL ||
        tp->kdf_queue == NULL || tp->outbound_resp_queue == NULL ||
        tp->outbound_notify_queue == NULL || tp->req_reclaim_queue == NULL ||
        tp->event_queue == NULL) {
        ESP_LOGE(TAG, "Failed to allocate transport queues");
        if (tp->events != NULL) vEventGroupDelete(tp->events);
        if (tp->rpc_queue != NULL) vQueueDelete(tp->rpc_queue);
        if (tp->kdf_queue != NULL) vQueueDelete(tp->kdf_queue);
        if (tp->outbound_resp_queue != NULL) vQueueDelete(tp->outbound_resp_queue);
        if (tp->outbound_notify_queue != NULL) vQueueDelete(tp->outbound_notify_queue);
        if (tp->req_reclaim_queue != NULL) vQueueDelete(tp->req_reclaim_queue);
        if (tp->event_queue != NULL) vQueueDelete(tp->event_queue);
        cockpit_free(tp->conns);
        cockpit_free(tp);
        cockpit_mutex_lock(&inst->state_lock);
        inst->starting = false;
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_NO_MEM;
    }

    if (inst->cfg.mode == ESP_COCKPIT_NETWORK_MODE_EXTERNAL &&
        inst->cfg.network.external.bind_if_key != NULL) {
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey(inst->cfg.network.external.bind_if_key);
        if (nif == NULL ||
            esp_netif_get_netif_impl_name(nif, tp->bind_ifr.ifr_name) != ESP_OK ||
            tp->bind_ifr.ifr_name[0] == '\0') {
            ESP_LOGE(TAG, "Failed to resolve bind_if_key '%s'", inst->cfg.network.external.bind_if_key);
            vEventGroupDelete(tp->events);
            vQueueDelete(tp->rpc_queue);
            vQueueDelete(tp->kdf_queue);
            vQueueDelete(tp->outbound_resp_queue);
            vQueueDelete(tp->outbound_notify_queue);
            vQueueDelete(tp->req_reclaim_queue);
            vQueueDelete(tp->event_queue);
            cockpit_free(tp->conns);
            cockpit_free(tp);
            cockpit_mutex_lock(&inst->state_lock);
            inst->starting = false;
            cockpit_mutex_unlock(&inst->state_lock);
            return ESP_ERR_NOT_FOUND;
        }
        tp->has_bind_if = true;
    }

    cockpit_store_ops_t ops;
    const esp_err_t nvs_err = cockpit_nvs_store_open(
        &tp->nvs, inst->cfg.tls.storage_partition, inst->cfg.tls.storage_namespace, &ops);
    if (nvs_err == ESP_OK) {
        cockpit_mutex_lock(&inst->nvs_audit_lock);
        inst->store = ops;
        inst->has_store = true;
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
        (void)cockpit_audit_init(&inst->audit_ctx, &inst->store, CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY);
#else
        (void)cockpit_store_recover_pending_reset(&inst->store);
#endif
        uint8_t kdf_probe[COCKPIT_KDF_CRED_BYTES];
        size_t kdf_len = sizeof(kdf_probe);
        const bool has_kdf = (inst->store.get_blob(inst->store.ctx, "kdf_cred", kdf_probe, &kdf_len) == ESP_OK &&
                              kdf_len == COCKPIT_KDF_CRED_BYTES);
        cockpit_zeroize(kdf_probe, sizeof(kdf_probe));
        cockpit_mutex_unlock(&inst->nvs_audit_lock);

        cockpit_mutex_lock(&inst->state_lock);
        inst->admin_initialized = has_kdf;
        cockpit_mutex_unlock(&inst->state_lock);

        /* Hydrate active identity and cert metadata before lifecycle evaluates web startup. */
        uint8_t *boot_cert = NULL;
        size_t boot_cert_len = 0u;
        uint8_t *boot_key = NULL;
        size_t boot_key_len = 0u;
        if (cockpit_pki_load_active_identity(inst, &boot_cert, &boot_cert_len, &boot_key, &boot_key_len) == ESP_OK) {
            cockpit_free(boot_cert);
            if (boot_key != NULL) {
                cockpit_zeroize(boot_key, boot_key_len);
            }
            cockpit_free(boot_key);
        }
    } else {
        ESP_LOGE(TAG, "Failed to open NVS store (part=%s ns=%s err=0x%x)",
            (inst->cfg.tls.storage_partition != NULL) ? inst->cfg.tls.storage_partition : "(default)",
            (inst->cfg.tls.storage_namespace != NULL) ? inst->cfg.tls.storage_namespace : "(null)",
            (unsigned)nvs_err);
        vEventGroupDelete(tp->events);
        vQueueDelete(tp->rpc_queue);
        vQueueDelete(tp->kdf_queue);
        vQueueDelete(tp->outbound_resp_queue);
        vQueueDelete(tp->outbound_notify_queue);
        vQueueDelete(tp->req_reclaim_queue);
        vQueueDelete(tp->event_queue);
        cockpit_free(tp->conns);
        cockpit_free(tp);
        cockpit_mutex_lock(&inst->state_lock);
        inst->starting = false;
        cockpit_mutex_unlock(&inst->state_lock);
        return nvs_err;
    }

    /* Clean up stale staged WebUI temp file left behind by power loss. */
    if (inst->cfg.frontend.fs_bundle_path != NULL && inst->cfg.frontend.fs_bundle_path[0] != '\0') {
        const size_t tmp_len = strlen(inst->cfg.frontend.fs_bundle_path) + 5u;
        char *tmp_path = (char *)cockpit_alloc_psram_preferred(tmp_len);
        if (tmp_path != NULL) {
            (void)snprintf(tmp_path, tmp_len, "%s.tmp", inst->cfg.frontend.fs_bundle_path);
            (void)remove(tmp_path);
            cockpit_free(tmp_path);
        }
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->transport = tp;
    cockpit_mutex_unlock(&inst->state_lock);
    inst->kdf_cancel = false;
    cockpit_sub_reset_runtime(inst, true);
    cockpit_sub_set_hooks(inst, sub_wake_target_cb, sub_fault_target_cb, inst);

    /* Create Context D -> Context C -> Context B(1..N) with full rollback on failure. */
    tp->kdf_task_count = inst->cfg.limits.max_concurrent_password_verifications;
    uint32_t kdf_started = 0u;
    if (xTaskCreate(lifecycle_task_fn, "ckp_life", 6144u, inst, 4, &tp->lifecycle_task) != pdPASS) {
        goto start_fail;
    }
    if (xTaskCreate(worker_task_fn, "ckp_work", 8192u, inst, 4, &tp->worker_task) != pdPASS) {
        goto start_fail;
    }
    for (uint32_t i = 0u; i < tp->kdf_task_count; i++) {
        tp->kdf_args[i].inst = inst;
        tp->kdf_args[i].idx = (uint8_t)i;
        if (xTaskCreate(
                kdf_worker_task,
                (i == 0u) ? "ckp_kdf0" : "ckp_kdf1",
                12288u,
                &tp->kdf_args[i],
                2,
                &tp->kdf_tasks[i]) != pdPASS) {
            goto start_fail;
        }
        kdf_started++;
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->state = ESP_COCKPIT_STATE_WAITING_FOR_NETWORK;
    inst->starting = false;
    tp->cmd_eval_web = true;
    cockpit_mutex_unlock(&inst->state_lock);
    emit_state_change(inst, old_st, ESP_COCKPIT_STATE_WAITING_FOR_NETWORK, ESP_OK);
    xTaskNotifyGive(tp->lifecycle_task);
    return ESP_OK;

start_fail:
    tp->kdf_task_count = kdf_started;
    tp->worker_exit = true;
    tp->kdf_exit = true;
    if (tp->lifecycle_task != NULL) {
        cockpit_mutex_lock(&inst->state_lock);
        tp->cmd_stop = true;
        cockpit_mutex_unlock(&inst->state_lock);
        xTaskNotifyGive(tp->lifecycle_task);
        if (tp->worker_task != NULL) {
            xTaskNotifyGive(tp->worker_task);
        }
        (void)xEventGroupWaitBits(tp->events, WEB_STOP_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    } else {
        if (tp->worker_task != NULL) {
            xTaskNotifyGive(tp->worker_task);
            (void)xEventGroupWaitBits(tp->events, WORKER_DONE_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
        }
        cockpit_mutex_lock(&inst->nvs_audit_lock);
        if (inst->audit_ctx.initialized) {
            (void)cockpit_audit_flush(&inst->audit_ctx);
            inst->audit_ctx.initialized = false;
            inst->audit_ctx.store = NULL;
        }
        memset(&inst->store, 0, sizeof(inst->store));
        cockpit_mutex_unlock(&inst->nvs_audit_lock);
        cockpit_nvs_store_close(&tp->nvs);
        cockpit_mutex_lock(&inst->state_lock);
        inst->has_store = false;
        cockpit_mutex_unlock(&inst->state_lock);
    }
    cockpit_mutex_lock(&inst->state_lock);
    inst->transport = NULL;
    inst->starting = false;
    cockpit_mutex_unlock(&inst->state_lock);
    drain_all_queues_on_stop(tp);
    vEventGroupDelete(tp->events);
    vQueueDelete(tp->rpc_queue);
    vQueueDelete(tp->kdf_queue);
    vQueueDelete(tp->outbound_resp_queue);
    vQueueDelete(tp->outbound_notify_queue);
    vQueueDelete(tp->req_reclaim_queue);
    vQueueDelete(tp->event_queue);
    cockpit_free(tp->conns);
    cockpit_free(tp);
    return ESP_ERR_NO_MEM;
}

static void drain_all_queues_on_stop(cockpit_transport_t *tp)
{
    tp_rpc_job_t rjob;
    while (xQueueReceive(tp->rpc_queue, &rjob, 0) == pdTRUE) {
        cockpit_free(rjob.ws_inflight_id);
        cockpit_zeroize(rjob.session_id_hex, sizeof(rjob.session_id_hex));
        cockpit_zeroize(rjob.session_csrf_hex, sizeof(rjob.session_csrf_hex));
        cockpit_zeroize(rjob.req_csrf_hdr, sizeof(rjob.req_csrf_hdr));
        free_zeroized_buf(rjob.body, rjob.body_len);
    }
    tp_kdf_job_t kjob;
    while (xQueueReceive(tp->kdf_queue, &kjob, 0) == pdTRUE) {
        cockpit_zeroize(kjob.pw_primary, sizeof(kjob.pw_primary));
        cockpit_zeroize(kjob.pw_secondary, sizeof(kjob.pw_secondary));
        cockpit_zeroize(kjob.caller_session_hex, sizeof(kjob.caller_session_hex));
        cockpit_free(kjob.req_id);
    }
    tp_outbound_msg_t msg;
    while (xQueueReceive(tp->outbound_resp_queue, &msg, 0) == pdTRUE) {
        cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
        free_zeroized_buf(msg.payload, msg.payload_len);
    }
    while (xQueueReceive(tp->outbound_notify_queue, &msg, 0) == pdTRUE) {
        cockpit_zeroize(msg.set_cookie, sizeof(msg.set_cookie));
        free_zeroized_buf(msg.payload, msg.payload_len);
    }
    if (tp->conns != NULL) {
        for (uint32_t i = 0u; i < tp->max_conns; i++) {
            cockpit_ws_reasm_reset(&tp->conns[i].reasm);
            cockpit_tp_inflight_clear(tp->conns[i].inflight_ids);
            cockpit_zeroize(tp->conns[i].session_id_hex, sizeof(tp->conns[i].session_id_hex));
        }
    }
}

esp_err_t cockpit_transport_stop(esp_cockpit_handle_t inst)
{
    if (cockpit_transport_is_internal_task(inst)) {
        return ESP_ERR_INVALID_STATE;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->starting || inst->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (inst->state == ESP_COCKPIT_STATE_CREATED ||
        inst->state == ESP_COCKPIT_STATE_STOPPED ||
        inst->transport == NULL) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_OK;
    }
    cockpit_transport_t *tp = get_tp(inst);
    inst->state = ESP_COCKPIT_STATE_STOPPING;
    tp->cmd_stop = true;
    cockpit_mutex_unlock(&inst->state_lock);

    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
        (void)xEventGroupWaitBits(tp->events, WEB_STOP_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->transport = NULL;
    cockpit_mutex_unlock(&inst->state_lock);

    drain_all_queues_on_stop(tp);
    vEventGroupDelete(tp->events);
    vQueueDelete(tp->rpc_queue);
    vQueueDelete(tp->kdf_queue);
    vQueueDelete(tp->outbound_resp_queue);
    vQueueDelete(tp->outbound_notify_queue);
    vQueueDelete(tp->req_reclaim_queue);
    vQueueDelete(tp->event_queue);
    cockpit_free(tp->conns);
    cockpit_free(tp);
    return ESP_OK;
}

void cockpit_transport_notify_network_ready(esp_cockpit_handle_t inst, bool ready)
{
    (void)ready;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    cockpit_mutex_lock(&inst->state_lock);
    tp->cmd_eval_web = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
}

void cockpit_transport_notify_reload_tls_owned(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_TLS_RELOAD);
        return;
    }
    cockpit_mutex_lock(&inst->state_lock);
    tp->cmd_reload_tls = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
}

void cockpit_transport_notify_reload_tls(esp_cockpit_handle_t inst)
{
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    if (cockpit_maint_acquire_internal(inst, COCKPIT_MAINT_OWNER_TLS_RELOAD) != ESP_OK) {
        return;
    }
    cockpit_transport_notify_reload_tls_owned(inst);
}

esp_err_t cockpit_transport_enter_recovery(
    esp_cockpit_handle_t inst,
    const esp_cockpit_recovery_window_config_t *config)
{
#if !CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
    (void)inst;
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
#else
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->state != ESP_COCKPIT_STATE_READY &&
        inst->state != ESP_COCKPIT_STATE_WAITING_FOR_NETWORK) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    tp->rec_cfg = *config;
    strncpy(tp->rec_ssid_buf, config->recovery_ap_ssid, sizeof(tp->rec_ssid_buf) - 1u);
    tp->rec_ssid_buf[sizeof(tp->rec_ssid_buf) - 1u] = '\0';
    strncpy(tp->rec_pass_buf, config->recovery_ap_password, sizeof(tp->rec_pass_buf) - 1u);
    tp->rec_pass_buf[sizeof(tp->rec_pass_buf) - 1u] = '\0';
    tp->cmd_enter_recovery = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
    return ESP_OK;
#endif
}

void cockpit_transport_notify_factory_reset(esp_cockpit_handle_t inst)
{
    mark_session_ws_close(inst, NULL, 4401u);
    esp_cockpit_event_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED;
    cockpit_transport_dispatch_event(inst, &ev);
}

void cockpit_transport_notify_time_trusted(esp_cockpit_handle_t inst, bool trusted_utc)
{
    (void)trusted_utc;
    cockpit_transport_t *tp = get_tp(inst);
    if (tp == NULL) {
        return;
    }
    cockpit_mutex_lock(&inst->state_lock);
    tp->cmd_eval_web = true;
    cockpit_mutex_unlock(&inst->state_lock);
    if (tp->lifecycle_task != NULL) {
        xTaskNotifyGive(tp->lifecycle_task);
    }
}

#else /* Host stubs */

esp_err_t cockpit_transport_start(esp_cockpit_handle_t inst)
{
    (void)inst;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t cockpit_transport_stop(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    const esp_cockpit_state_t st = inst->state;
    cockpit_mutex_unlock(&inst->state_lock);
    if (st == ESP_COCKPIT_STATE_CREATED || st == ESP_COCKPIT_STATE_STOPPED) {
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

void cockpit_transport_notify_network_ready(esp_cockpit_handle_t inst, bool ready)
{
    (void)inst;
    (void)ready;
}

void cockpit_transport_notify_reload_tls(esp_cockpit_handle_t inst)
{
    (void)inst;
}

void cockpit_transport_notify_reload_tls_owned(esp_cockpit_handle_t inst)
{
    (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_TLS_RELOAD);
}

bool cockpit_transport_is_internal_task(esp_cockpit_handle_t inst)
{
    (void)inst;
    return false;
}

esp_err_t cockpit_transport_enter_recovery(
    esp_cockpit_handle_t inst,
    const esp_cockpit_recovery_window_config_t *config)
{
    (void)inst;
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

void cockpit_transport_notify_factory_reset(esp_cockpit_handle_t inst)
{
    (void)inst;
}

void cockpit_transport_notify_time_trusted(esp_cockpit_handle_t inst, bool trusted_utc)
{
    (void)inst;
    (void)trusted_utc;
}

void cockpit_transport_dispatch_event(esp_cockpit_handle_t inst, const esp_cockpit_event_data_t *ev)
{
    if (inst == NULL || ev == NULL) {
        return;
    }
    cockpit_event_slot_t snap[COCKPIT_MAX_EVENT_HANDLERS];
    cockpit_mutex_lock(&inst->state_lock);
    memcpy(snap, inst->event_handlers, sizeof(snap));
    cockpit_mutex_unlock(&inst->state_lock);
    for (size_t i = 0u; i < COCKPIT_MAX_EVENT_HANDLERS; i++) {
        if (snap[i].handler != NULL) {
            snap[i].handler(inst, ev, snap[i].user_ctx);
        }
    }
}

#endif /* ESP_PLATFORM */
