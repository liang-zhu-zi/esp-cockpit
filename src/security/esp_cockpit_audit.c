#include "security/esp_cockpit_audit.h"

#include <stdio.h>
#include <string.h>
#include "zlib.h"
#include "core/esp_cockpit_osal.h"
#include "esp_cockpit_internal.h"

#define AUDIT_META_MAGIC 0x4D445541u /* 'AUDM' little-endian */
#define AUDIT_META_VER   1u
#define AUDIT_KEY_META   "aud_meta"
#define AUDIT_KEY_RST    "rst_pend"
#define AUDIT_KEY_KDF    "kdf_cred"
#define AUDIT_KEY_PEND   "pend_key"

static uint32_t compute_crc32(const uint8_t *buf, size_t len)
{
    uLong c = crc32(0L, Z_NULL, 0);
    c = crc32(c, buf, (uInt)len);
    return (uint32_t)c;
}

static void slot_key_name(uint32_t idx, char out[16])
{
    (void)snprintf(out, 16u, "aud_%04u", (unsigned)idx);
}

void cockpit_audit_encode_meta(
    uint32_t boot_id,
    uint64_t next_seq,
    uint64_t dropped,
    uint32_t head_idx,
    uint8_t out[COCKPIT_AUDIT_META_BYTES])
{
    cockpit_write_le32(out + 0x00u, AUDIT_META_MAGIC);
    cockpit_write_le16(out + 0x04u, AUDIT_META_VER);
    cockpit_write_le16(out + 0x06u, 0u);
    cockpit_write_le32(out + 0x08u, boot_id);
    cockpit_write_le64(out + 0x0Cu, next_seq);
    cockpit_write_le64(out + 0x14u, dropped);
    cockpit_write_le32(out + 0x1Cu, head_idx);
    const uint32_t crc = compute_crc32(out, 0x20u);
    cockpit_write_le32(out + 0x20u, crc);
}

bool cockpit_audit_decode_meta(
    const uint8_t in[COCKPIT_AUDIT_META_BYTES],
    uint32_t *out_boot_id,
    uint64_t *out_next_seq,
    uint64_t *out_dropped,
    uint32_t *out_head_idx)
{
    if (cockpit_read_le32(in + 0x00u) != AUDIT_META_MAGIC ||
        cockpit_read_le16(in + 0x04u) != AUDIT_META_VER ||
        cockpit_read_le16(in + 0x06u) != 0u) {
        return false;
    }
    const uint32_t stored_crc = cockpit_read_le32(in + 0x20u);
    if (compute_crc32(in, 0x20u) != stored_crc) {
        return false;
    }
    const uint64_t next_seq = cockpit_read_le64(in + 0x0Cu);
    if (next_seq == 0u) {
        return false;
    }
    *out_boot_id = cockpit_read_le32(in + 0x08u);
    *out_next_seq = next_seq;
    *out_dropped = cockpit_read_le64(in + 0x14u);
    *out_head_idx = cockpit_read_le32(in + 0x1Cu);
    return true;
}

void cockpit_audit_encode_slot(
    const esp_cockpit_audit_entry_t *entry,
    uint8_t out[COCKPIT_AUDIT_SLOT_BYTES])
{
    cockpit_write_le64(out + 0x00u, entry->record_seq);
    cockpit_write_le32(out + 0x08u, entry->boot_id);
    cockpit_write_le64(out + 0x0Cu, entry->uptime_ms);
    cockpit_write_le64(out + 0x14u, (uint64_t)entry->utc_timestamp);
    out[0x1Cu] = entry->time_valid ? 1u : 0u;
    out[0x1Du] = entry->authenticated_admin ? 1u : 0u;
    out[0x1Eu] = (uint8_t)entry->event_type;
    out[0x1Fu] = 0u;
    cockpit_write_le32(out + 0x20u, entry->aggregated_count);
    const uint32_t crc = compute_crc32(out, 0x24u);
    cockpit_write_le32(out + 0x24u, crc);
}

bool cockpit_audit_decode_slot(
    const uint8_t in[COCKPIT_AUDIT_SLOT_BYTES],
    esp_cockpit_audit_entry_t *out_entry)
{
    const uint32_t stored_crc = cockpit_read_le32(in + 0x24u);
    if (compute_crc32(in, 0x24u) != stored_crc) {
        return false;
    }
    const uint64_t seq = cockpit_read_le64(in + 0x00u);
    const uint8_t etype = in[0x1Eu];
    if (seq == 0u || etype < (uint8_t)ESP_COCKPIT_AUDIT_INIT ||
        etype > (uint8_t)ESP_COCKPIT_AUDIT_FACTORY_RESET) {
        return false;
    }
    memset(out_entry, 0, sizeof(*out_entry));
    out_entry->record_seq = seq;
    out_entry->boot_id = cockpit_read_le32(in + 0x08u);
    out_entry->uptime_ms = cockpit_read_le64(in + 0x0Cu);
    out_entry->utc_timestamp = (int64_t)cockpit_read_le64(in + 0x14u);
    out_entry->time_valid = (in[0x1Cu] != 0u);
    out_entry->authenticated_admin = (in[0x1Du] != 0u);
    out_entry->event_type = (esp_cockpit_audit_event_type_t)etype;
    out_entry->aggregated_count = cockpit_read_le32(in + 0x20u);
    return true;
}

static esp_err_t write_meta(cockpit_audit_ctx_t *ctx)
{
    uint8_t raw[COCKPIT_AUDIT_META_BYTES];
    cockpit_audit_encode_meta(ctx->boot_id, ctx->next_seq, ctx->dropped, ctx->head_idx, raw);
    return ctx->store->set_blob(ctx->store->ctx, AUDIT_KEY_META, raw, sizeof(raw));
}

static esp_err_t write_slot_and_meta(
    cockpit_audit_ctx_t *ctx,
    uint32_t slot_idx,
    const esp_cockpit_audit_entry_t *entry,
    bool update_meta)
{
    char key[16];
    slot_key_name(slot_idx, key);
    uint8_t raw[COCKPIT_AUDIT_SLOT_BYTES];
    cockpit_audit_encode_slot(entry, raw);

    esp_err_t err = ctx->store->set_blob(ctx->store->ctx, key, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }

    /* FI-05 power-loss injection point between slot write and meta commit. */
    if (esp_cockpit_fi_trigger(
            ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
            ESP_COCKPIT_FI_SUB_NVS_AUDIT_WRITE,
            (void *)ctx->store)) {
        return ESP_FAIL;
    }

    if (update_meta) {
        err = write_meta(ctx);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ctx->store->commit(ctx->store->ctx);
}

static esp_err_t erase_all_audit_keys(cockpit_audit_ctx_t *ctx)
{
    for (uint32_t i = 0u; i < ctx->capacity; i++) {
        char key[16];
        slot_key_name(i, key);
        const esp_err_t err = ctx->store->erase_key(ctx->store->ctx, key);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return err;
        }
    }
    const esp_err_t err = ctx->store->erase_key(ctx->store->ctx, AUDIT_KEY_META);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    return ESP_OK;
}

static esp_err_t finish_factory_reset_wipe(
    cockpit_audit_ctx_t *ctx,
    bool skip_step1,
    bool time_valid,
    int64_t utc_ts,
    int64_t now_us)
{
    esp_err_t err = ESP_OK;

    if (!skip_step1) {
        const uint8_t one = 1u;
        err = ctx->store->set_blob(ctx->store->ctx, AUDIT_KEY_RST, &one, 1u);
        if (err != ESP_OK) {
            return err;
        }
        err = ctx->store->erase_key(ctx->store->ctx, AUDIT_KEY_KDF);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return err;
        }
        err = ctx->store->commit(ctx->store->ctx);
        if (err != ESP_OK) {
            return err;
        }
        if (esp_cockpit_fi_trigger(
                ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
                ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET,
                (void *)ctx->store)) {
            return ESP_FAIL;
        }
    } else {
        /* Resuming after reboot: ensure kdf_cred is erased. */
        err = ctx->store->erase_key(ctx->store->ctx, AUDIT_KEY_KDF);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return err;
        }
    }

    /* Step 2: wipe pend_key and old audit ring, then write the initial factory_reset entry. */
    err = ctx->store->erase_key(ctx->store->ctx, AUDIT_KEY_PEND);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    err = erase_all_audit_keys(ctx);
    if (err != ESP_OK) {
        return err;
    }

    ctx->has_pending_login_fail = false;
    ctx->pending_fail_count = 0u;
    ctx->next_seq = 1u;
    ctx->dropped = 0u;
    ctx->head_idx = 0u;

    esp_cockpit_audit_entry_t entry = {
        .record_seq = 1u,
        .boot_id = ctx->boot_id,
        .uptime_ms = (now_us > 0) ? (uint64_t)(now_us / 1000LL) : 0u,
        .utc_timestamp = time_valid ? utc_ts : 0,
        .time_valid = time_valid,
        .authenticated_admin = false,
        .event_type = ESP_COCKPIT_AUDIT_FACTORY_RESET,
        .aggregated_count = 1u,
    };

    uint8_t slot_raw[COCKPIT_AUDIT_SLOT_BYTES];
    cockpit_audit_encode_slot(&entry, slot_raw);
    char key[16];
    slot_key_name(0u, key);
    err = ctx->store->set_blob(ctx->store->ctx, key, slot_raw, sizeof(slot_raw));
    if (err != ESP_OK) {
        return err;
    }
    ctx->next_seq = 2u;
    ctx->head_idx = (ctx->capacity > 1u) ? 1u : 0u;
    err = write_meta(ctx);
    if (err != ESP_OK) {
        return err;
    }
    err = ctx->store->commit(ctx->store->ctx);
    if (err != ESP_OK) {
        return err;
    }

    if (esp_cockpit_fi_trigger(
            ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
            ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET,
            (void *)ctx->store)) {
        return ESP_FAIL;
    }

    /* Step 3: clear rst_pend marker. */
    err = ctx->store->erase_key(ctx->store->ctx, AUDIT_KEY_RST);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    return ctx->store->commit(ctx->store->ctx);
}

esp_err_t cockpit_audit_init(
    cockpit_audit_ctx_t *ctx,
    const cockpit_store_ops_t *store,
    uint32_t ring_capacity)
{
    if (ctx == NULL || store == NULL || store->get_blob == NULL ||
        store->set_blob == NULL || store->erase_key == NULL || store->commit == NULL ||
        ring_capacity == 0u || ring_capacity > COCKPIT_AUDIT_MAX_CAPACITY) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->store = store;
    ctx->capacity = ring_capacity;
    ctx->boot_id = 1u;
    ctx->next_seq = 1u;

    /* Check if a previous factory reset was interrupted by power loss. */
    uint8_t rst_flag = 0u;
    size_t rst_len = sizeof(rst_flag);
    if (store->get_blob(store->ctx, AUDIT_KEY_RST, &rst_flag, &rst_len) == ESP_OK &&
        rst_len == 1u && rst_flag == 1u) {
        const esp_err_t rerr = finish_factory_reset_wipe(
            ctx, true, false, 0, cockpit_time_us());
        if (rerr != ESP_OK) {
            return rerr;
        }
        ctx->initialized = true;
        return ESP_OK;
    }

    uint8_t meta_raw[COCKPIT_AUDIT_META_BYTES];
    size_t meta_len = sizeof(meta_raw);
    uint32_t meta_boot_id = 0u;
    uint64_t meta_next_seq = 1u;
    uint64_t meta_dropped = 0u;
    uint32_t meta_head_idx = 0u;
    bool meta_valid = false;

    if (store->get_blob(store->ctx, AUDIT_KEY_META, meta_raw, &meta_len) == ESP_OK &&
        meta_len == sizeof(meta_raw)) {
        meta_valid = cockpit_audit_decode_meta(
            meta_raw, &meta_boot_id, &meta_next_seq, &meta_dropped, &meta_head_idx);
        if (meta_valid && meta_head_idx >= ring_capacity) {
            meta_valid = false;
        }
    }

    /* Scan all ring slots to self-heal meta after FI-05 power loss or corruption. */
    uint64_t max_seq = 0u;
    uint64_t min_valid_seq = UINT64_MAX;
    uint32_t max_seq_idx = 0u;
    uint32_t max_slot_boot_id = 0u;
    bool any_valid_slot = false;

    for (uint32_t i = 0u; i < ring_capacity; i++) {
        char key[16];
        slot_key_name(i, key);
        uint8_t slot_raw[COCKPIT_AUDIT_SLOT_BYTES];
        size_t slot_len = sizeof(slot_raw);
        if (store->get_blob(store->ctx, key, slot_raw, &slot_len) != ESP_OK ||
            slot_len != sizeof(slot_raw)) {
            continue;
        }
        esp_cockpit_audit_entry_t entry;
        if (!cockpit_audit_decode_slot(slot_raw, &entry)) {
            continue;
        }
        any_valid_slot = true;
        if (entry.record_seq > max_seq) {
            max_seq = entry.record_seq;
            max_seq_idx = i;
        }
        if (entry.record_seq < min_valid_seq) {
            min_valid_seq = entry.record_seq;
        }
        if (entry.boot_id > max_slot_boot_id) {
            max_slot_boot_id = entry.boot_id;
        }
    }

    bool need_heal = false;
    if (!meta_valid) {
        ctx->boot_id = any_valid_slot ? (max_slot_boot_id + 1u) : 1u;
        ctx->next_seq = any_valid_slot ? (max_seq + 1u) : 1u;
        ctx->dropped = (any_valid_slot && min_valid_seq > 1u) ? (min_valid_seq - 1u) : 0u;
        ctx->head_idx = any_valid_slot ? ((max_seq_idx + 1u) % ring_capacity) : 0u;
        need_heal = any_valid_slot;
    } else {
        ctx->boot_id = meta_boot_id + 1u;
        ctx->next_seq = meta_next_seq;
        ctx->dropped = meta_dropped;
        ctx->head_idx = meta_head_idx;

        if (any_valid_slot && max_seq >= meta_next_seq) {
            ctx->next_seq = max_seq + 1u;
            ctx->head_idx = (max_seq_idx + 1u) % ring_capacity;
            ctx->dropped = (min_valid_seq > 1u) ? (min_valid_seq - 1u) : 0u;
            if (max_slot_boot_id >= ctx->boot_id) {
                ctx->boot_id = max_slot_boot_id + 1u;
            }
            need_heal = true;
        }
    }

    if (need_heal) {
        const esp_err_t werr = write_meta(ctx);
        if (werr == ESP_OK) {
            (void)store->commit(store->ctx);
        }
    }

    ctx->initialized = true;
    return ESP_OK;
}

esp_err_t cockpit_audit_flush(cockpit_audit_ctx_t *ctx)
{
    if (ctx == NULL || !ctx->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!ctx->has_pending_login_fail || ctx->pending_fail_count == 0u) {
        ctx->has_pending_login_fail = false;
        ctx->pending_fail_count = 0u;
        return ESP_OK;
    }

    esp_cockpit_audit_entry_t entry = {
        .record_seq = ctx->pending_fail_seq,
        .boot_id = ctx->pending_fail_boot_id,
        .uptime_ms = ctx->pending_fail_uptime_ms,
        .utc_timestamp = ctx->pending_fail_time_valid ? ctx->pending_fail_utc_ts : 0,
        .time_valid = ctx->pending_fail_time_valid,
        .authenticated_admin = false,
        .event_type = ESP_COCKPIT_AUDIT_LOGIN_FAILURE,
        .aggregated_count = ctx->pending_fail_count,
    };

    const esp_err_t err = write_slot_and_meta(ctx, ctx->pending_fail_slot_idx, &entry, false);
    if (err == ESP_OK) {
        ctx->has_pending_login_fail = false;
        ctx->pending_fail_count = 0u;
    }
    return err;
}

esp_err_t cockpit_audit_record(
    cockpit_audit_ctx_t *ctx,
    esp_cockpit_audit_event_type_t event_type,
    bool authenticated_admin,
    bool time_valid,
    int64_t utc_ts,
    int64_t now_us)
{
    if (ctx == NULL || !ctx->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (event_type < ESP_COCKPIT_AUDIT_INIT ||
        event_type > ESP_COCKPIT_AUDIT_FACTORY_RESET) {
        return ESP_ERR_INVALID_ARG;
    }

    if (event_type == ESP_COCKPIT_AUDIT_LOGIN_FAILURE && !authenticated_admin) {
        if (ctx->has_pending_login_fail &&
            (now_us - ctx->pending_fail_window_start_us) < COCKPIT_AUDIT_COALESCE_WIN_US) {
            ctx->pending_fail_count++;
            ctx->pending_fail_uptime_ms = (now_us > 0) ? (uint64_t)(now_us / 1000LL) : 0u;
            ctx->pending_fail_utc_ts = time_valid ? utc_ts : 0;
            ctx->pending_fail_time_valid = time_valid;
            return ESP_OK;
        }
    }

    if (ctx->has_pending_login_fail) {
        const esp_err_t ferr = cockpit_audit_flush(ctx);
        if (ferr != ESP_OK) {
            return ferr;
        }
    }

    const uint32_t slot_idx = ctx->head_idx;
    const uint64_t seq = ctx->next_seq;
    const uint64_t uptime_ms = (now_us > 0) ? (uint64_t)(now_us / 1000LL) : 0u;

    /* Detect whether overwriting an existing slot increments dropped counter. */
    uint64_t old_dropped = ctx->dropped;
    uint8_t existing_raw[COCKPIT_AUDIT_SLOT_BYTES];
    size_t existing_len = sizeof(existing_raw);
    char key[16];
    slot_key_name(slot_idx, key);
    if (ctx->store->get_blob(ctx->store->ctx, key, existing_raw, &existing_len) == ESP_OK &&
        existing_len == sizeof(existing_raw)) {
        esp_cockpit_audit_entry_t existing;
        if (cockpit_audit_decode_slot(existing_raw, &existing)) {
            ctx->dropped++;
        }
    }

    esp_cockpit_audit_entry_t entry = {
        .record_seq = seq,
        .boot_id = ctx->boot_id,
        .uptime_ms = uptime_ms,
        .utc_timestamp = time_valid ? utc_ts : 0,
        .time_valid = time_valid,
        .authenticated_admin = authenticated_admin,
        .event_type = event_type,
        .aggregated_count = 1u,
    };

    ctx->next_seq = seq + 1u;
    ctx->head_idx = (slot_idx + 1u) % ctx->capacity;

    const esp_err_t err = write_slot_and_meta(ctx, slot_idx, &entry, true);
    if (err != ESP_OK) {
        ctx->next_seq = seq;
        ctx->head_idx = slot_idx;
        ctx->dropped = old_dropped;
        return err;
    }

    if (event_type == ESP_COCKPIT_AUDIT_LOGIN_FAILURE && !authenticated_admin) {
        ctx->has_pending_login_fail = true;
        ctx->pending_fail_slot_idx = slot_idx;
        ctx->pending_fail_seq = seq;
        ctx->pending_fail_boot_id = ctx->boot_id;
        ctx->pending_fail_uptime_ms = uptime_ms;
        ctx->pending_fail_utc_ts = time_valid ? utc_ts : 0;
        ctx->pending_fail_time_valid = time_valid;
        ctx->pending_fail_count = 1u;
        ctx->pending_fail_window_start_us = now_us;
    }

    return ESP_OK;
}

esp_err_t cockpit_audit_read_entries(
    cockpit_audit_ctx_t *ctx,
    uint64_t start_seq,
    esp_cockpit_audit_entry_t *out_entries,
    size_t max_entries,
    size_t *out_count,
    uint64_t *out_dropped)
{
    if (ctx == NULL || !ctx->initialized || out_entries == NULL ||
        max_entries == 0u || out_count == NULL || out_dropped == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_count = 0u;
    *out_dropped = ctx->dropped;

    esp_cockpit_audit_entry_t *tmp = (esp_cockpit_audit_entry_t *)cockpit_calloc_psram_preferred(
        ctx->capacity, sizeof(esp_cockpit_audit_entry_t));
    if (tmp == NULL) {
        return ESP_ERR_NO_MEM;
    }

    size_t n = 0u;
    for (uint32_t i = 0u; i < ctx->capacity; i++) {
        char key[16];
        slot_key_name(i, key);
        uint8_t raw[COCKPIT_AUDIT_SLOT_BYTES];
        size_t len = sizeof(raw);
        if (ctx->store->get_blob(ctx->store->ctx, key, raw, &len) != ESP_OK ||
            len != sizeof(raw)) {
            continue;
        }
        esp_cockpit_audit_entry_t entry;
        if (!cockpit_audit_decode_slot(raw, &entry)) {
            continue;
        }
        if (ctx->has_pending_login_fail && entry.record_seq == ctx->pending_fail_seq) {
            entry.aggregated_count = ctx->pending_fail_count;
            entry.uptime_ms = ctx->pending_fail_uptime_ms;
            entry.utc_timestamp = ctx->pending_fail_time_valid ? ctx->pending_fail_utc_ts : 0;
            entry.time_valid = ctx->pending_fail_time_valid;
        }
        if (entry.record_seq >= start_seq) {
            tmp[n++] = entry;
        }
    }

    /* Insertion sort by ascending record_seq (bounded ring capacity <= 1024). */
    for (size_t i = 1u; i < n; i++) {
        const esp_cockpit_audit_entry_t key_entry = tmp[i];
        size_t j = i;
        while (j > 0u && tmp[j - 1u].record_seq > key_entry.record_seq) {
            tmp[j] = tmp[j - 1u];
            j--;
        }
        tmp[j] = key_entry;
    }

    const size_t copy_n = (n < max_entries) ? n : max_entries;
    if (copy_n > 0u) {
        memcpy(out_entries, tmp, copy_n * sizeof(esp_cockpit_audit_entry_t));
    }
    *out_count = copy_n;
    cockpit_free(tmp);
    return ESP_OK;
}

esp_err_t cockpit_audit_factory_reset_wipe(
    cockpit_audit_ctx_t *ctx,
    bool time_valid,
    int64_t utc_ts,
    int64_t now_us)
{
    if (ctx == NULL || !ctx->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    return finish_factory_reset_wipe(ctx, false, time_valid, utc_ts, now_us);
}

static esp_err_t finish_creds_only_reset_wipe(const cockpit_store_ops_t *store, bool skip_step1)
{
    esp_err_t err = ESP_OK;

    if (!skip_step1) {
        const uint8_t one = 1u;
        err = store->set_blob(store->ctx, AUDIT_KEY_RST, &one, 1u);
        if (err != ESP_OK) {
            return err;
        }
        err = store->erase_key(store->ctx, AUDIT_KEY_KDF);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return err;
        }
        err = store->commit(store->ctx);
        if (err != ESP_OK) {
            return err;
        }
        if (esp_cockpit_fi_trigger(
                ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
                ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET,
                (void *)store)) {
            return ESP_FAIL;
        }
    } else {
        err = store->erase_key(store->ctx, AUDIT_KEY_KDF);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return err;
        }
    }

    err = store->erase_key(store->ctx, AUDIT_KEY_PEND);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    err = store->commit(store->ctx);
    if (err != ESP_OK) {
        return err;
    }
    if (esp_cockpit_fi_trigger(
            ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
            ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET,
            (void *)store)) {
        return ESP_FAIL;
    }

    err = store->erase_key(store->ctx, AUDIT_KEY_RST);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    return store->commit(store->ctx);
}

esp_err_t cockpit_store_factory_reset_wipe_creds(const cockpit_store_ops_t *store)
{
    if (store == NULL || store->get_blob == NULL || store->set_blob == NULL ||
        store->erase_key == NULL || store->commit == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return finish_creds_only_reset_wipe(store, false);
}

esp_err_t cockpit_store_recover_pending_reset(const cockpit_store_ops_t *store)
{
    if (store == NULL || store->get_blob == NULL || store->set_blob == NULL ||
        store->erase_key == NULL || store->commit == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t rst_flag = 0u;
    size_t rst_len = sizeof(rst_flag);
    if (store->get_blob(store->ctx, AUDIT_KEY_RST, &rst_flag, &rst_len) == ESP_OK &&
        rst_len == 1u && rst_flag == 1u) {
        return finish_creds_only_reset_wipe(store, true);
    }
    return ESP_OK;
}
