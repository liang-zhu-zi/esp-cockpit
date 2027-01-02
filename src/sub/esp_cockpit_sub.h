#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t cluster_idx;
    uint32_t attr_idx;
    const esp_cockpit_cluster_descriptor_t *cluster;
    const esp_cockpit_attribute_descriptor_t *attr;
    bool readable;
} cockpit_sub_attr_t;

typedef struct {
    bool active;
    bool provisional;             /* True during FI-01 initial snapshot read */
    uint64_t sub_gen;             /* Monotonic non-zero generation preventing ABA/underflow */
    uint32_t conn_slot;
    uint64_t conn_gen;
    uint8_t *member_paths;        /* Bitmap of subscribed flat attribute indices */
    uint8_t *pending_paths;       /* Per-sub deferred bitmap for rate-limited flushing */
    uint64_t *last_emitted_seq;   /* Per-attr last emitted change_seq preventing duplicates */
    size_t member_count;
    size_t emit_attr_cursor;      /* Round-robin cursor across attr_count for Step 2 */
    int64_t next_send_allowed_us;
    size_t pending_bytes;
} cockpit_sub_entry_t;

typedef struct {
    bool active;
    uint64_t conn_gen;
    size_t pending_bytes;
    uint32_t sub_count;
} cockpit_sub_conn_t;

typedef esp_err_t (*cockpit_sub_wakeup_fn)(void *ctx);
typedef void (*cockpit_sub_fault_fn)(void *ctx, const esp_cockpit_refresh_fault_info_t *fault);
typedef bool (*cockpit_sub_emit_fn)(
    void *ctx,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *json_payload,
    size_t json_len,
    bool is_terminated);

typedef struct {
    cockpit_sub_attr_t *attrs;
    size_t attr_count;
    size_t bitmap_bytes;
    uint8_t *dirty_bits;
    uint64_t *change_seq;
    size_t refresh_cursor;

    cockpit_sub_entry_t *subs;
    uint32_t max_subs;
    uint32_t active_sub_count;
    uint32_t emit_sub_cursor;     /* Round-robin cursor across max_subs for Step 2 */
    uint64_t next_sub_gen;

    cockpit_sub_conn_t *conns;
    uint32_t max_conns;
    size_t inst_pending_bytes;

    cockpit_sub_wakeup_fn wakeup_fn;
    cockpit_sub_fault_fn fault_fn;
    void *hook_ctx;
} cockpit_sub_ctx_t;

/* Allocate/free static subscription registry and dirty-bit arrays. */
esp_err_t cockpit_sub_init(esp_cockpit_handle_t inst);
void cockpit_sub_deinit(esp_cockpit_handle_t inst);

/* Reset runtime subscriptions/dirty bits across stop() -> start(). */
void cockpit_sub_reset_runtime(esp_cockpit_handle_t inst, bool clear_refresh_fault);

/* Register wakeup/fault hooks invoked by esp_cockpit_attribute_changed(). */
void cockpit_sub_set_hooks(
    esp_cockpit_handle_t inst,
    cockpit_sub_wakeup_fn wakeup_fn,
    cockpit_sub_fault_fn fault_fn,
    void *hook_ctx);

/* Register/clear connection slot generation for per-connection budgets. */
void cockpit_sub_register_conn(esp_cockpit_handle_t inst, uint32_t conn_slot, uint64_t conn_gen);
void cockpit_sub_disconnect_conn(esp_cockpit_handle_t inst, uint32_t conn_slot, uint64_t conn_gen);

/* Handle WSS esp_cockpit.subscribe (FI-01/FI-02).
 * Caller frees *out_snapshot_json and optional *out_followup_report_json via cockpit_free(). */
esp_err_t cockpit_sub_handle_subscribe(
    esp_cockpit_handle_t inst,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *req_id,
    const char *const *endpoint_ids,
    const char *const *cluster_ids,
    const char *const *attr_ids,
    size_t path_count,
    char **out_resp_json,
    size_t *out_resp_len,
    char **out_followup_report_json,
    size_t *out_followup_len,
    uint32_t *out_sub_slot,
    uint64_t *out_sub_gen);

/* Handle WSS esp_cockpit.unsubscribe. */
esp_err_t cockpit_sub_handle_unsubscribe(
    esp_cockpit_handle_t inst,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *sub_id,
    size_t sub_id_len,
    bool *out_removed);

/* Three-tier notification byte accounting (P0-1 single-ownership invariant). */
bool cockpit_sub_charge_notify(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    size_t bytes,
    bool *out_terminated);

void cockpit_sub_refund_notify(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    size_t bytes);

/* Execute one fair round-robin dirty-attribute refresh or due rate-limited flush.
 * Returns true if work was performed; sets *out_next_wait_ms to earliest due flush delay. */
bool cockpit_sub_step_refresh(
    esp_cockpit_handle_t inst,
    int64_t now_us,
    cockpit_sub_emit_fn emit_fn,
    void *emit_ctx,
    uint32_t *out_next_wait_ms);

/* Format an esp_cockpit.subscription.terminated JSON-RPC notification.
 * Caller frees returned buffer via cockpit_free(). */
char *cockpit_sub_format_terminated(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    const char *reason,
    size_t *out_len);

#ifdef __cplusplus
}
#endif
