#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"
#include "security/esp_cockpit_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_AUDIT_META_BYTES      36u
#define COCKPIT_AUDIT_SLOT_BYTES      40u
#define COCKPIT_AUDIT_MAX_CAPACITY    1024u
#define COCKPIT_AUDIT_COALESCE_WIN_US (60LL * 1000000LL)

typedef struct {
    const cockpit_store_ops_t *store;
    uint32_t capacity;
    uint32_t boot_id;
    uint64_t next_seq;
    uint64_t dropped;
    uint32_t head_idx;
    bool initialized;

    /* Pending RAM aggregation for repeated login_failure events (60 s window). */
    bool has_pending_login_fail;
    uint32_t pending_fail_slot_idx;
    uint64_t pending_fail_seq;
    uint32_t pending_fail_boot_id;
    uint64_t pending_fail_uptime_ms;
    int64_t pending_fail_utc_ts;
    bool pending_fail_time_valid;
    uint32_t pending_fail_count;
    int64_t pending_fail_window_start_us;
} cockpit_audit_ctx_t;

/* Initialize audit context, resume interrupted factory reset if rst_pend==1,
 * and self-heal aud_meta from valid CRC slots after FI-05 power loss. */
esp_err_t cockpit_audit_init(
    cockpit_audit_ctx_t *ctx,
    const cockpit_store_ops_t *store,
    uint32_t ring_capacity);

/* Record a security audit event (coalesces consecutive login failures for 60 s). */
esp_err_t cockpit_audit_record(
    cockpit_audit_ctx_t *ctx,
    esp_cockpit_audit_event_type_t event_type,
    bool authenticated_admin,
    bool time_valid,
    int64_t utc_ts,
    int64_t now_us);

/* Flush any pending aggregated login_failure count to backing store. */
esp_err_t cockpit_audit_flush(cockpit_audit_ctx_t *ctx);

/* Read retained audit entries in ascending record_seq order (record_seq >= start_seq). */
esp_err_t cockpit_audit_read_entries(
    cockpit_audit_ctx_t *ctx,
    uint64_t start_seq,
    esp_cockpit_audit_entry_t *out_entries,
    size_t max_entries,
    size_t *out_count,
    uint64_t *out_dropped);

/* Power-loss-safe factory reset wipe (3 commits with FI-05 hook points).
 * Preserves active cert_meta/cert_a/b/key_a/b while wiping kdf_cred, pend_key, and old audit log. */
esp_err_t cockpit_audit_factory_reset_wipe(
    cockpit_audit_ctx_t *ctx,
    bool time_valid,
    int64_t utc_ts,
    int64_t now_us);

/* Audit-independent 3-commit credential wipe (kdf_cred + pend_key) and boot recovery. */
esp_err_t cockpit_store_factory_reset_wipe_creds(const cockpit_store_ops_t *store);
esp_err_t cockpit_store_recover_pending_reset(const cockpit_store_ops_t *store);

/* Serialization helpers exposed for unit testing. */
void cockpit_audit_encode_meta(
    uint32_t boot_id,
    uint64_t next_seq,
    uint64_t dropped,
    uint32_t head_idx,
    uint8_t out[COCKPIT_AUDIT_META_BYTES]);

bool cockpit_audit_decode_meta(
    const uint8_t in[COCKPIT_AUDIT_META_BYTES],
    uint32_t *out_boot_id,
    uint64_t *out_next_seq,
    uint64_t *out_dropped,
    uint32_t *out_head_idx);

void cockpit_audit_encode_slot(
    const esp_cockpit_audit_entry_t *entry,
    uint8_t out[COCKPIT_AUDIT_SLOT_BYTES]);

bool cockpit_audit_decode_slot(
    const uint8_t in[COCKPIT_AUDIT_SLOT_BYTES],
    esp_cockpit_audit_entry_t *out_entry);

#ifdef __cplusplus
}
#endif
