#include "sub/esp_cockpit_sub.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_cockpit_internal.h"

static inline bool bm_get(const uint8_t *bm, size_t idx)
{
    return (bm[idx >> 3] & (uint8_t)(1u << (idx & 7u))) != 0u;
}

static inline void bm_set(uint8_t *bm, size_t idx)
{
    bm[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
}

static inline void bm_clear(uint8_t *bm, size_t idx)
{
    bm[idx >> 3] &= (uint8_t)~(1u << (idx & 7u));
}

static uint64_t next_nonzero_sub_gen(cockpit_sub_ctx_t *sc)
{
    uint64_t g = sc->next_sub_gen++;
    if (g == 0u) {
        g = sc->next_sub_gen++;
    }
    return g;
}

static int find_flat_attr(
    const cockpit_sub_ctx_t *sc,
    const char *eid,
    size_t eid_len,
    const char *cid,
    size_t cid_len,
    const char *aid,
    size_t aid_len)
{
    for (size_t i = 0u; i < sc->attr_count; i++) {
        const char *e = sc->attrs[i].cluster->endpoint_id;
        const char *c = sc->attrs[i].cluster->cluster_id;
        const char *a = sc->attrs[i].attr->id;
        if (strlen(e) == eid_len && memcmp(e, eid, eid_len) == 0 &&
            strlen(c) == cid_len && memcmp(c, cid, cid_len) == 0 &&
            strlen(a) == aid_len && memcmp(a, aid, aid_len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void deactivate_sub_locked(cockpit_sub_ctx_t *sc, uint32_t slot_idx)
{
    cockpit_sub_entry_t *s = &sc->subs[slot_idx];
    if (!s->active) {
        return;
    }
    if (s->conn_slot < sc->max_conns &&
        sc->conns[s->conn_slot].active &&
        sc->conns[s->conn_slot].conn_gen == s->conn_gen &&
        sc->conns[s->conn_slot].sub_count > 0u) {
        sc->conns[s->conn_slot].sub_count--;
    }
    s->active = false;
    s->provisional = false;
    s->sub_gen = next_nonzero_sub_gen(sc);
    s->conn_slot = 0u;
    s->conn_gen = 0u;
    s->member_count = 0u;
    s->emit_attr_cursor = 0u;
    s->next_send_allowed_us = 0;
    s->pending_bytes = 0u;
    if (sc->bitmap_bytes > 0u) {
        memset(s->member_paths, 0, sc->bitmap_bytes);
        memset(s->pending_paths, 0, sc->bitmap_bytes);
    }
    if (sc->attr_count > 0u && s->last_emitted_seq != NULL) {
        memset(s->last_emitted_seq, 0, sc->attr_count * sizeof(uint64_t));
    }
    if (sc->active_sub_count > 0u) {
        sc->active_sub_count--;
    }
}

static char *dup_json_bounded(cJSON *root, size_t max_bytes, size_t *out_len)
{
    const size_t cap = max_bytes + 1u;
    char *buf = (char *)cockpit_alloc_psram_preferred(cap);
    if (buf == NULL) {
        return NULL;
    }
    if (!cJSON_PrintPreallocated(root, buf, (int)cap, 0)) {
        cockpit_free(buf);
        return NULL;
    }
    const size_t len = strlen(buf);
    if (len > max_bytes) {
        cockpit_free(buf);
        return NULL;
    }
    if (out_len != NULL) {
        *out_len = len;
    }
    return buf;
}

static char *build_terminated_json(
    uint32_t sub_slot,
    uint64_t sub_gen,
    const char *reason,
    size_t max_bytes,
    size_t *out_len)
{
    char sub_id[48];
    (void)snprintf(sub_id, sizeof(sub_id), "%u-%" PRIu64, (unsigned)sub_slot, sub_gen);
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "esp_cockpit.subscription.terminated");
    cJSON *params = cJSON_AddObjectToObject(root, "params");
    cJSON_AddStringToObject(params, "subscriptionId", sub_id);
    cJSON_AddStringToObject(params, "reason", reason);
    char *out = dup_json_bounded(root, max_bytes, out_len);
    cJSON_Delete(root);
    return out;
}

static bool parse_sub_id(
    const char *sub_id,
    size_t len,
    uint32_t max_subs,
    uint32_t *out_slot,
    uint64_t *out_gen)
{
    if (sub_id == NULL || len == 0u) {
        return false;
    }
    const char *dash = (const char *)memchr(sub_id, '-', len);
    if (dash == NULL || dash == sub_id || dash == sub_id + len - 1u) {
        return false;
    }
    uint64_t slot = 0u;
    for (const char *p = sub_id; p < dash; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        slot = (slot * 10u) + (uint64_t)(*p - '0');
        if (slot >= max_subs) {
            return false;
        }
    }
    uint64_t gen = 0u;
    for (const char *p = dash + 1; p < sub_id + len; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t d = (uint64_t)(*p - '0');
        if (gen > (UINT64_MAX - d) / 10u) {
            return false;
        }
        gen = (gen * 10u) + d;
    }
    if (gen == 0u) {
        return false;
    }
    *out_slot = (uint32_t)slot;
    *out_gen = gen;
    return true;
}

static bool read_flat_attr_json(
    esp_cockpit_handle_t inst,
    const cockpit_sub_attr_t *sa,
    cJSON **out_val,
    char **out_ver)
{
    inst->read_str_buf[0] = '\0';
    inst->ver_buf[0] = '\0';
    inst->err_buf[0] = '\0';
    cockpit_arena_reset(&inst->value_arena);
    inst->value_arena.active = true;

    esp_cockpit_read_result_t rres = {
        .has_value = false,
        .value = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } },
        .string_buffer = (sa->attr->type == ESP_COCKPIT_VALUE_STRING) ? inst->read_str_buf : NULL,
        .string_capacity = (sa->attr->type == ESP_COCKPIT_VALUE_STRING)
            ? (inst->cfg.limits.max_string_bytes + 1u)
            : 0u,
        .raw_buffer = (sa->attr->type == ESP_COCKPIT_VALUE_RAW) ? inst->read_raw_buf : NULL,
        .raw_capacity = (sa->attr->type == ESP_COCKPIT_VALUE_RAW)
            ? inst->cfg.limits.max_raw_bytes
            : 0u,
        .arena = &inst->value_arena,
        .version_buffer = inst->ver_buf,
        .version_capacity = inst->cfg.limits.max_value_version_bytes + 1u,
        .version = { NULL, 0u },
    };
    esp_cockpit_callback_error_t cerr = {
        .code = 0,
        .message = { NULL, 0u },
        .message_buffer = inst->err_buf,
        .message_capacity = inst->cfg.limits.max_error_message_bytes + 1u,
    };

    const esp_cockpit_callback_status_t st =
        sa->cluster->read(sa->attr->id, false, &rres, &cerr, sa->cluster->user_ctx);
    if (st != ESP_COCKPIT_CALLBACK_OK || !rres.has_value ||
        rres.version.data == NULL || rres.version.length == 0u ||
        rres.version.length > inst->cfg.limits.max_value_version_bytes ||
        !cockpit_validate_value_for_desc(
            sa->attr, &rres.value,
            inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes)) {
        cockpit_arena_reset(&inst->value_arena);
        return false;
    }

    cJSON *jv = cockpit_value_to_cjson(&rres.value, sa->attr);
    cockpit_arena_reset(&inst->value_arena);
    if (jv == NULL) {
        return false;
    }
    char *vstr = (char *)cockpit_alloc_psram_preferred(rres.version.length + 1u);
    if (vstr == NULL) {
        cJSON_Delete(jv);
        return false;
    }
    memcpy(vstr, rres.version.data, rres.version.length);
    vstr[rres.version.length] = '\0';
    *out_val = jv;
    *out_ver = vstr;
    return true;
}

esp_err_t cockpit_sub_init(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    memset(sc, 0, sizeof(*sc));
    sc->next_sub_gen = 1u;

    size_t total_attrs = 0u;
    for (size_t i = 0u; i < inst->app->cluster_count; i++) {
        total_attrs += inst->app->clusters[i].attribute_count;
    }

    sc->attr_count = total_attrs;
    sc->bitmap_bytes = (total_attrs + 7u) / 8u;
    sc->max_subs = inst->cfg.limits.max_subscriptions_per_instance;
    sc->max_conns = inst->cfg.limits.max_websocket_connections + 2u;

    if (total_attrs > 0u) {
        sc->attrs = (cockpit_sub_attr_t *)cockpit_calloc_psram_preferred(total_attrs, sizeof(cockpit_sub_attr_t));
        sc->dirty_bits = (uint8_t *)cockpit_calloc_psram_preferred(sc->bitmap_bytes, 1u);
        sc->change_seq = (uint64_t *)cockpit_calloc_psram_preferred(total_attrs, sizeof(uint64_t));
        if (sc->attrs == NULL || sc->dirty_bits == NULL || sc->change_seq == NULL) {
            cockpit_sub_deinit(inst);
            return ESP_ERR_NO_MEM;
        }
        size_t idx = 0u;
        for (size_t c = 0u; c < inst->app->cluster_count; c++) {
            const esp_cockpit_cluster_descriptor_t *cl = &inst->app->clusters[c];
            for (size_t a = 0u; a < cl->attribute_count; a++) {
                sc->attrs[idx].cluster_idx = (uint32_t)c;
                sc->attrs[idx].attr_idx = (uint32_t)a;
                sc->attrs[idx].cluster = cl;
                sc->attrs[idx].attr = &cl->attributes[a];
                sc->attrs[idx].readable = ((cl->attributes[a].access & ESP_COCKPIT_ACCESS_READ) != 0u);
                idx++;
            }
        }
    }

    sc->subs = (cockpit_sub_entry_t *)cockpit_calloc_psram_preferred(sc->max_subs, sizeof(cockpit_sub_entry_t));
    sc->conns = (cockpit_sub_conn_t *)cockpit_calloc_psram_preferred(sc->max_conns, sizeof(cockpit_sub_conn_t));
    if (sc->subs == NULL || sc->conns == NULL) {
        cockpit_sub_deinit(inst);
        return ESP_ERR_NO_MEM;
    }

    for (uint32_t i = 0u; i < sc->max_subs; i++) {
        if (sc->bitmap_bytes > 0u) {
            sc->subs[i].member_paths = (uint8_t *)cockpit_calloc_psram_preferred(sc->bitmap_bytes, 1u);
            sc->subs[i].pending_paths = (uint8_t *)cockpit_calloc_psram_preferred(sc->bitmap_bytes, 1u);
            if (sc->subs[i].member_paths == NULL ||
                sc->subs[i].pending_paths == NULL) {
                cockpit_sub_deinit(inst);
                return ESP_ERR_NO_MEM;
            }
        }
        if (sc->attr_count > 0u) {
            sc->subs[i].last_emitted_seq =
                (uint64_t *)cockpit_calloc_psram_preferred(sc->attr_count, sizeof(uint64_t));
            if (sc->subs[i].last_emitted_seq == NULL) {
                cockpit_sub_deinit(inst);
                return ESP_ERR_NO_MEM;
            }
        }
    }

    return ESP_OK;
}

void cockpit_sub_deinit(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return;
    }
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    if (sc->subs != NULL) {
        for (uint32_t i = 0u; i < sc->max_subs; i++) {
            cockpit_free(sc->subs[i].member_paths);
            cockpit_free(sc->subs[i].pending_paths);
            cockpit_free(sc->subs[i].last_emitted_seq);
        }
        cockpit_free(sc->subs);
    }
    cockpit_free(sc->conns);
    cockpit_free(sc->change_seq);
    cockpit_free(sc->dirty_bits);
    cockpit_free(sc->attrs);
    memset(sc, 0, sizeof(*sc));
}

void cockpit_sub_reset_runtime(esp_cockpit_handle_t inst, bool clear_refresh_fault)
{
    if (inst == NULL) {
        return;
    }
    cockpit_mutex_lock(&inst->sub_lock);
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    for (uint32_t i = 0u; i < sc->max_subs; i++) {
        deactivate_sub_locked(sc, i);
    }
    if (sc->conns != NULL) {
        memset(sc->conns, 0, sc->max_conns * sizeof(cockpit_sub_conn_t));
    }
    if (sc->bitmap_bytes > 0u) {
        memset(sc->dirty_bits, 0, sc->bitmap_bytes);
    }
    if (sc->attr_count > 0u) {
        memset(sc->change_seq, 0, sc->attr_count * sizeof(uint64_t));
    }
    sc->refresh_cursor = 0u;
    sc->emit_sub_cursor = 0u;
    sc->inst_pending_bytes = 0u;
    if (clear_refresh_fault) {
        inst->refresh_fault.faulted = false;
        inst->refresh_fault.reason = ESP_COCKPIT_REFRESH_FAULT_NONE;
        inst->refresh_fault.internal_code = 0;
    }
    cockpit_mutex_unlock(&inst->sub_lock);
}

void cockpit_sub_set_hooks(
    esp_cockpit_handle_t inst,
    cockpit_sub_wakeup_fn wakeup_fn,
    cockpit_sub_fault_fn fault_fn,
    void *hook_ctx)
{
    if (inst == NULL) {
        return;
    }
    cockpit_mutex_lock(&inst->sub_lock);
    inst->sub_ctx.wakeup_fn = wakeup_fn;
    inst->sub_ctx.fault_fn = fault_fn;
    inst->sub_ctx.hook_ctx = hook_ctx;
    cockpit_mutex_unlock(&inst->sub_lock);
}

void cockpit_sub_register_conn(esp_cockpit_handle_t inst, uint32_t conn_slot, uint64_t conn_gen)
{
    if (inst == NULL || conn_gen == 0u) {
        return;
    }
    cockpit_mutex_lock(&inst->sub_lock);
    if (conn_slot < inst->sub_ctx.max_conns) {
        cockpit_sub_conn_t *c = &inst->sub_ctx.conns[conn_slot];
        c->active = true;
        c->conn_gen = conn_gen;
        c->pending_bytes = 0u;
        c->sub_count = 0u;
    }
    cockpit_mutex_unlock(&inst->sub_lock);
}

void cockpit_sub_disconnect_conn(esp_cockpit_handle_t inst, uint32_t conn_slot, uint64_t conn_gen)
{
    if (inst == NULL) {
        return;
    }
    /* Deactivate subscriptions only; queued notify bytes are refunded once after L6 cleanup. */
    cockpit_mutex_lock(&inst->sub_lock);
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    for (uint32_t i = 0u; i < sc->max_subs; i++) {
        if (sc->subs[i].active &&
            sc->subs[i].conn_slot == conn_slot &&
            sc->subs[i].conn_gen == conn_gen) {
            deactivate_sub_locked(sc, i);
        }
    }
    if (conn_slot < sc->max_conns && sc->conns[conn_slot].conn_gen == conn_gen) {
        sc->conns[conn_slot].active = false;
        sc->conns[conn_slot].sub_count = 0u;
    }
    cockpit_mutex_unlock(&inst->sub_lock);
}

esp_err_t esp_cockpit_attribute_changed(
    esp_cockpit_handle_t handle,
    const char *endpoint_id,
    size_t endpoint_id_len,
    const char *cluster_id,
    size_t cluster_id_len,
    const char *attribute_id,
    size_t attribute_id_len)
{
    if (handle == NULL || endpoint_id == NULL || endpoint_id_len == 0u ||
        cluster_id == NULL || cluster_id_len == 0u ||
        attribute_id == NULL || attribute_id_len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    cockpit_mutex_lock(&handle->state_lock);
    const esp_cockpit_state_t st = handle->state;
    cockpit_mutex_unlock(&handle->state_lock);
    if (st != ESP_COCKPIT_STATE_READY) {
        return ESP_ERR_INVALID_STATE;
    }

    cockpit_sub_ctx_t *sc = &handle->sub_ctx;
    const int flat_idx = find_flat_attr(
        sc, endpoint_id, endpoint_id_len,
        cluster_id, cluster_id_len,
        attribute_id, attribute_id_len);
    if (flat_idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!sc->attrs[flat_idx].readable) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    cockpit_mutex_lock(&handle->sub_lock);
    if (handle->refresh_fault.faulted) {
        cockpit_mutex_unlock(&handle->sub_lock);
        return ESP_FAIL;
    }
    bm_set(sc->dirty_bits, (size_t)flat_idx);
    sc->change_seq[flat_idx]++;
    const cockpit_sub_wakeup_fn wake = sc->wakeup_fn;
    const cockpit_sub_fault_fn fault_cb = sc->fault_fn;
    void *hook_ctx = sc->hook_ctx;
    cockpit_mutex_unlock(&handle->sub_lock);

    esp_err_t wake_err = ESP_OK;
    if (esp_cockpit_fi_trigger(ESP_COCKPIT_FI_ID_REFRESH_SIGNAL_FAIL, 0, handle)) {
        wake_err = ESP_FAIL;
    } else if (wake != NULL) {
        wake_err = wake(hook_ctx);
    }

    if (wake_err != ESP_OK) {
        cockpit_mutex_lock(&handle->sub_lock);
        handle->refresh_fault.faulted = true;
        handle->refresh_fault.reason = ESP_COCKPIT_REFRESH_FAULT_SIGNAL_FAILED;
        handle->refresh_fault.internal_code = (int32_t)wake_err;
        const esp_cockpit_refresh_fault_info_t info = handle->refresh_fault;
        cockpit_mutex_unlock(&handle->sub_lock);
        if (fault_cb != NULL) {
            fault_cb(hook_ctx, &info);
        }
        return ESP_FAIL;
    }

    return ESP_OK;
}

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
    uint64_t *out_sub_gen)
{
    if (inst == NULL || req_id == NULL || endpoint_ids == NULL || cluster_ids == NULL ||
        attr_ids == NULL || out_resp_json == NULL || out_resp_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_resp_json = NULL;
    *out_resp_len = 0u;
    if (out_followup_report_json != NULL) {
        *out_followup_report_json = NULL;
    }
    if (out_followup_len != NULL) {
        *out_followup_len = 0u;
    }

    if (path_count == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (path_count > inst->cfg.limits.max_subscription_paths) {
        return ESP_ERR_NO_MEM;
    }

    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    int *flat_idxs = (int *)cockpit_alloc_psram_preferred(path_count * sizeof(int));
    uint64_t *snap_seqs = (uint64_t *)cockpit_alloc_psram_preferred(path_count * sizeof(uint64_t));
    if (flat_idxs == NULL || snap_seqs == NULL) {
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0u; i < path_count; i++) {
        if (endpoint_ids[i] == NULL || cluster_ids[i] == NULL || attr_ids[i] == NULL) {
            cockpit_free(flat_idxs);
            cockpit_free(snap_seqs);
            return ESP_ERR_INVALID_ARG;
        }
        const int fi = find_flat_attr(
            sc,
            endpoint_ids[i], strlen(endpoint_ids[i]),
            cluster_ids[i], strlen(cluster_ids[i]),
            attr_ids[i], strlen(attr_ids[i]));
        if (fi < 0) {
            cockpit_free(flat_idxs);
            cockpit_free(snap_seqs);
            return ESP_ERR_NOT_FOUND;
        }
        if (!sc->attrs[fi].readable) {
            cockpit_free(flat_idxs);
            cockpit_free(snap_seqs);
            return ESP_ERR_NOT_SUPPORTED;
        }
        for (size_t j = 0u; j < i; j++) {
            if (flat_idxs[j] == fi) {
                cockpit_free(flat_idxs);
                cockpit_free(snap_seqs);
                return ESP_ERR_INVALID_ARG;
            }
        }
        flat_idxs[i] = fi;
    }

    cockpit_mutex_lock(&inst->sub_lock);
    if (inst->refresh_fault.faulted) {
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_FAIL;
    }
    if (conn_slot >= sc->max_conns) {
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_INVALID_ARG;
    }
    if (!sc->conns[conn_slot].active || sc->conns[conn_slot].conn_gen != conn_gen) {
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_INVALID_STATE;
    }
    if (sc->active_sub_count >= sc->max_subs ||
        sc->conns[conn_slot].sub_count >= inst->cfg.limits.max_subscriptions_per_connection) {
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    int slot_idx = -1;
    for (uint32_t i = 0u; i < sc->max_subs; i++) {
        if (!sc->subs[i].active) {
            slot_idx = (int)i;
            break;
        }
    }
    if (slot_idx < 0) {
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    cockpit_sub_entry_t *sub = &sc->subs[slot_idx];
    sub->active = true;
    sub->provisional = true;
    sub->sub_gen = next_nonzero_sub_gen(sc);
    sub->conn_slot = conn_slot;
    sub->conn_gen = conn_gen;
    sub->member_count = path_count;
    sub->emit_attr_cursor = 0u;
    sub->next_send_allowed_us = 0;
    sub->pending_bytes = 0u;
    memset(sub->member_paths, 0, sc->bitmap_bytes);
    memset(sub->pending_paths, 0, sc->bitmap_bytes);
    if (sc->attr_count > 0u && sub->last_emitted_seq != NULL) {
        memset(sub->last_emitted_seq, 0, sc->attr_count * sizeof(uint64_t));
    }
    for (size_t i = 0u; i < path_count; i++) {
        const size_t fi = (size_t)flat_idxs[i];
        bm_set(sub->member_paths, fi);
        /* Snapshot sequence BEFORE releasing L4; never clear global dirty_bits[]. */
        snap_seqs[i] = sc->change_seq[fi];
        sub->last_emitted_seq[fi] = snap_seqs[i];
    }
    sc->active_sub_count++;
    sc->conns[conn_slot].sub_count++;
    const uint64_t sub_gen = sub->sub_gen;
    cockpit_mutex_unlock(&inst->sub_lock);

    /* FI-01 barrier: invoked outside L4 so test callback may call attribute_changed(). */
    (void)esp_cockpit_fi_trigger(ESP_COCKPIT_FI_ID_SUB_SNAPSHOT_RACE, 0, inst);

    char sub_id[48];
    (void)snprintf(sub_id, sizeof(sub_id), "%d-%" PRIu64, slot_idx, sub_gen);

    cJSON *resp_root = cJSON_CreateObject();
    cJSON *res = (resp_root != NULL) ? cJSON_AddObjectToObject(resp_root, "result") : NULL;
    cJSON *items = (res != NULL) ? cJSON_AddArrayToObject(res, "items") : NULL;
    if (resp_root == NULL || res == NULL || items == NULL ||
        cJSON_AddStringToObject(resp_root, "jsonrpc", "2.0") == NULL ||
        cJSON_AddStringToObject(resp_root, "id", req_id) == NULL ||
        cJSON_AddStringToObject(res, "subscriptionId", sub_id) == NULL) {
        cJSON_Delete(resp_root);
        cockpit_mutex_lock(&inst->sub_lock);
        if (sub->active && sub->sub_gen == sub_gen) {
            deactivate_sub_locked(sc, (uint32_t)slot_idx);
        }
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0u; i < path_count; i++) {
        const cockpit_sub_attr_t *sa = &sc->attrs[flat_idxs[i]];
        cJSON *jv = NULL;
        char *vstr = NULL;
        if (!read_flat_attr_json(inst, sa, &jv, &vstr)) {
            cJSON_Delete(resp_root);
            cockpit_mutex_lock(&inst->sub_lock);
            if (sub->active && sub->sub_gen == sub_gen) {
                deactivate_sub_locked(sc, (uint32_t)slot_idx);
            }
            cockpit_mutex_unlock(&inst->sub_lock);
            cockpit_free(flat_idxs);
            cockpit_free(snap_seqs);
            return ESP_ERR_INVALID_STATE;
        }
        cJSON *it = cJSON_CreateObject();
        cJSON *po = (it != NULL) ? cJSON_AddObjectToObject(it, "path") : NULL;
        if (it == NULL || po == NULL ||
            cJSON_AddStringToObject(po, "endpointId", sa->cluster->endpoint_id) == NULL ||
            cJSON_AddStringToObject(po, "clusterId", sa->cluster->cluster_id) == NULL ||
            cJSON_AddStringToObject(po, "attributeId", sa->attr->id) == NULL ||
            !cJSON_AddItemToObject(it, "value", jv)) {
            cJSON_Delete(jv);
            cJSON_Delete(it);
            cockpit_free(vstr);
            cJSON_Delete(resp_root);
            cockpit_mutex_lock(&inst->sub_lock);
            if (sub->active && sub->sub_gen == sub_gen) {
                deactivate_sub_locked(sc, (uint32_t)slot_idx);
            }
            cockpit_mutex_unlock(&inst->sub_lock);
            cockpit_free(flat_idxs);
            cockpit_free(snap_seqs);
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddStringToObject(it, "version", vstr);
        cJSON_AddStringToObject(it, "sequence", "0");
        cJSON_AddItemToArray(items, it);
        cockpit_free(vstr);
    }

    size_t resp_len = 0u;
    char *resp_json = dup_json_bounded(resp_root, inst->cfg.limits.max_response_bytes, &resp_len);
    cJSON_Delete(resp_root);
    if (resp_json == NULL) {
        cockpit_mutex_lock(&inst->sub_lock);
        if (sub->active && sub->sub_gen == sub_gen) {
            deactivate_sub_locked(sc, (uint32_t)slot_idx);
        }
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    /* Check FI-02 on provisional subscription: silently discard without emitting terminated. */
    cockpit_mutex_lock(&inst->sub_lock);
    const bool budget_fail = esp_cockpit_fi_trigger(ESP_COCKPIT_FI_ID_SUB_BUDGET_EXHAUSTED, 0, inst);
    if (budget_fail || !sub->active || sub->sub_gen != sub_gen) {
        if (sub->active && sub->sub_gen == sub_gen) {
            deactivate_sub_locked(sc, (uint32_t)slot_idx);
        }
        cockpit_mutex_unlock(&inst->sub_lock);
        cockpit_free(resp_json);
        cockpit_free(flat_idxs);
        cockpit_free(snap_seqs);
        return ESP_ERR_NO_MEM;
    }

    /* Promote provisional subscription to active and detect any FI-01 raced paths. */
    sub->provisional = false;
    bool has_raced = false;
    for (size_t i = 0u; i < path_count; i++) {
        const size_t fi = (size_t)flat_idxs[i];
        if (sc->change_seq[fi] != snap_seqs[i]) {
            has_raced = true;
            bm_set(sub->pending_paths, fi);
        }
    }
    cockpit_mutex_unlock(&inst->sub_lock);

    /* If any path changed during the initial snapshot read, emit a follow-up report immediately. */
    if (has_raced && out_followup_report_json != NULL) {
        cJSON *rep_root = cJSON_CreateObject();
        cJSON_AddStringToObject(rep_root, "jsonrpc", "2.0");
        cJSON_AddStringToObject(rep_root, "method", "esp_cockpit.subscription.report");
        cJSON *rp = cJSON_AddObjectToObject(rep_root, "params");
        cJSON_AddStringToObject(rp, "subscriptionId", sub_id);
        cJSON *updates = cJSON_AddArrayToObject(rp, "updates");

        for (size_t i = 0u; i < path_count; i++) {
            const size_t fi = (size_t)flat_idxs[i];
            cockpit_mutex_lock(&inst->sub_lock);
            const uint64_t cur_seq = sc->change_seq[fi];
            const bool raced = (sub->active && sub->sub_gen == sub_gen &&
                                cur_seq > sub->last_emitted_seq[fi]);
            cockpit_mutex_unlock(&inst->sub_lock);
            if (!raced) {
                continue;
            }
            const cockpit_sub_attr_t *sa = &sc->attrs[fi];
            cJSON *jv = NULL;
            char *vstr = NULL;
            if (!read_flat_attr_json(inst, sa, &jv, &vstr)) {
                continue;
            }
            char seq_buf[32];
            (void)snprintf(seq_buf, sizeof(seq_buf), "%" PRIu64, cur_seq);
            cJSON *uo = cJSON_CreateObject();
            cJSON *po = cJSON_AddObjectToObject(uo, "path");
            cJSON_AddStringToObject(po, "endpointId", sa->cluster->endpoint_id);
            cJSON_AddStringToObject(po, "clusterId", sa->cluster->cluster_id);
            cJSON_AddStringToObject(po, "attributeId", sa->attr->id);
            cJSON_AddItemToObject(uo, "value", jv);
            cJSON_AddStringToObject(uo, "version", vstr);
            cJSON_AddStringToObject(uo, "sequence", seq_buf);
            cJSON_AddItemToArray(updates, uo);
            cockpit_free(vstr);

            cockpit_mutex_lock(&inst->sub_lock);
            if (sub->active && sub->sub_gen == sub_gen) {
                if (cur_seq > sub->last_emitted_seq[fi]) {
                    sub->last_emitted_seq[fi] = cur_seq;
                }
                if (sc->change_seq[fi] <= cur_seq) {
                    bm_clear(sub->pending_paths, fi);
                }
            }
            cockpit_mutex_unlock(&inst->sub_lock);
        }

        if (cJSON_GetArraySize(updates) > 0) {
            size_t flen = 0u;
            char *fjson = dup_json_bounded(rep_root, inst->cfg.limits.max_response_bytes, &flen);
            if (fjson != NULL) {
                *out_followup_report_json = fjson;
                if (out_followup_len != NULL) {
                    *out_followup_len = flen;
                }
            }
        }
        cJSON_Delete(rep_root);
    }

    *out_resp_json = resp_json;
    *out_resp_len = resp_len;
    if (out_sub_slot != NULL) {
        *out_sub_slot = (uint32_t)slot_idx;
    }
    if (out_sub_gen != NULL) {
        *out_sub_gen = sub_gen;
    }

    cockpit_free(flat_idxs);
    cockpit_free(snap_seqs);
    return ESP_OK;
}

esp_err_t cockpit_sub_handle_unsubscribe(
    esp_cockpit_handle_t inst,
    uint32_t conn_slot,
    uint64_t conn_gen,
    const char *sub_id,
    size_t sub_id_len,
    bool *out_removed)
{
    if (inst == NULL || out_removed == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_removed = false;

    uint32_t slot = 0u;
    uint64_t gen = 0u;
    if (!parse_sub_id(sub_id, sub_id_len, inst->sub_ctx.max_subs, &slot, &gen)) {
        return ESP_OK;
    }

    cockpit_mutex_lock(&inst->sub_lock);
    cockpit_sub_entry_t *s = &inst->sub_ctx.subs[slot];
    if (s->active && s->sub_gen == gen && s->conn_slot == conn_slot && s->conn_gen == conn_gen) {
        deactivate_sub_locked(&inst->sub_ctx, slot);
        *out_removed = true;
    }
    cockpit_mutex_unlock(&inst->sub_lock);
    return ESP_OK;
}

bool cockpit_sub_charge_notify(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    size_t bytes,
    bool *out_terminated)
{
    if (out_terminated != NULL) {
        *out_terminated = false;
    }
    if (inst == NULL || sub_slot >= inst->sub_ctx.max_subs || conn_slot >= inst->sub_ctx.max_conns) {
        return false;
    }

    cockpit_mutex_lock(&inst->sub_lock);
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    cockpit_sub_entry_t *s = &sc->subs[sub_slot];
    cockpit_sub_conn_t *c = &sc->conns[conn_slot];
    if (!s->active || s->sub_gen != sub_gen || !c->active || c->conn_gen != conn_gen) {
        cockpit_mutex_unlock(&inst->sub_lock);
        return false;
    }

    const esp_cockpit_limits_config_t *lim = &inst->cfg.limits;
    const bool fi_exhaust = esp_cockpit_fi_trigger(ESP_COCKPIT_FI_ID_SUB_BUDGET_EXHAUSTED, 0, inst);
    const bool over_sub = (bytes > lim->max_pending_notification_bytes_per_subscription) ||
                          (s->pending_bytes > lim->max_pending_notification_bytes_per_subscription - bytes);
    const bool over_conn = (bytes > lim->max_pending_notification_bytes_per_connection) ||
                           (c->pending_bytes > lim->max_pending_notification_bytes_per_connection - bytes);
    const bool over_inst = (bytes > lim->max_pending_notification_bytes_per_instance) ||
                           (sc->inst_pending_bytes > lim->max_pending_notification_bytes_per_instance - bytes);

    if (fi_exhaust || over_sub || over_conn || over_inst) {
        const bool was_provisional = s->provisional;
        deactivate_sub_locked(sc, sub_slot);
        cockpit_mutex_unlock(&inst->sub_lock);
        if (out_terminated != NULL) {
            *out_terminated = !was_provisional;
        }
        return false;
    }

    s->pending_bytes += bytes;
    c->pending_bytes += bytes;
    sc->inst_pending_bytes += bytes;
    cockpit_mutex_unlock(&inst->sub_lock);
    return true;
}

void cockpit_sub_refund_notify(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    uint32_t conn_slot,
    uint64_t conn_gen,
    size_t bytes)
{
    if (inst == NULL || bytes == 0u) {
        return;
    }
    /* P0-1 single-ownership invariant:
     * inst->inst_pending_bytes always decrements (saturated);
     * conn->pending_bytes only if conn_gen matches;
     * sub->pending_bytes only if active and sub_gen matches. */
    cockpit_mutex_lock(&inst->sub_lock);
    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    sc->inst_pending_bytes = (sc->inst_pending_bytes >= bytes) ? (sc->inst_pending_bytes - bytes) : 0u;
    if (conn_slot < sc->max_conns &&
        sc->conns[conn_slot].active &&
        sc->conns[conn_slot].conn_gen == conn_gen) {
        cockpit_sub_conn_t *c = &sc->conns[conn_slot];
        c->pending_bytes = (c->pending_bytes >= bytes) ? (c->pending_bytes - bytes) : 0u;
    }
    if (sub_slot < sc->max_subs &&
        sc->subs[sub_slot].active &&
        sc->subs[sub_slot].sub_gen == sub_gen) {
        cockpit_sub_entry_t *s = &sc->subs[sub_slot];
        s->pending_bytes = (s->pending_bytes >= bytes) ? (s->pending_bytes - bytes) : 0u;
    }
    cockpit_mutex_unlock(&inst->sub_lock);
}

bool cockpit_sub_step_refresh(
    esp_cockpit_handle_t inst,
    int64_t now_us,
    cockpit_sub_emit_fn emit_fn,
    void *emit_ctx,
    uint32_t *out_next_wait_ms)
{
    if (out_next_wait_ms != NULL) {
        *out_next_wait_ms = 100u;
    }
    if (inst == NULL || inst->sub_ctx.attr_count == 0u) {
        return false;
    }

    cockpit_sub_ctx_t *sc = &inst->sub_ctx;
    const uint32_t rate_hz = inst->cfg.limits.max_updates_per_second_per_subscription;
    const int64_t min_interval_us = (rate_hz > 0u) ? (1000000LL / (int64_t)rate_hz) : 0LL;

    /* Step 1: pick one dirty attribute via round-robin cursor and propagate to subscriber bitmaps. */
    int dirty_idx = -1;
    cockpit_mutex_lock(&inst->sub_lock);
    for (size_t k = 0u; k < sc->attr_count; k++) {
        const size_t cand = (sc->refresh_cursor + k) % sc->attr_count;
        if (bm_get(sc->dirty_bits, cand)) {
            bm_clear(sc->dirty_bits, cand);
            dirty_idx = (int)cand;
            sc->refresh_cursor = (cand + 1u) % sc->attr_count;
            break;
        }
    }
    if (dirty_idx >= 0) {
        const uint64_t dirty_seq = sc->change_seq[dirty_idx];
        for (uint32_t i = 0u; i < sc->max_subs; i++) {
            cockpit_sub_entry_t *s = &sc->subs[i];
            if (s->active && !s->provisional &&
                bm_get(s->member_paths, (size_t)dirty_idx) &&
                dirty_seq > s->last_emitted_seq[dirty_idx]) {
                bm_set(s->pending_paths, (size_t)dirty_idx);
            }
        }
    }

    /* Step 2: pick one active subscription that has pending_paths and is allowed to send now. */
    int due_sub = -1;
    int due_attr = -1;
    uint64_t due_sub_gen = 0u;
    uint32_t due_conn_slot = 0u;
    uint64_t due_conn_gen = 0u;
    uint64_t due_seq = 0u;
    int64_t earliest_wait_us = 100000LL;

    if (sc->max_subs > 0u && sc->attr_count > 0u) {
        const uint32_t sub_start = sc->emit_sub_cursor % sc->max_subs;
        for (uint32_t off = 0u; off < sc->max_subs; off++) {
            const uint32_t i = (sub_start + off) % sc->max_subs;
            cockpit_sub_entry_t *s = &sc->subs[i];
            if (!s->active || s->provisional) {
                continue;
            }
            int first_pending = -1;
            const size_t attr_start = s->emit_attr_cursor % sc->attr_count;
            for (size_t aoff = 0u; aoff < sc->attr_count; aoff++) {
                const size_t a = (attr_start + aoff) % sc->attr_count;
                if (bm_get(s->pending_paths, a)) {
                    if (sc->change_seq[a] <= s->last_emitted_seq[a]) {
                        bm_clear(s->pending_paths, a);
                        continue;
                    }
                    first_pending = (int)a;
                    break;
                }
            }
            if (first_pending < 0) {
                continue;
            }
            if (now_us >= s->next_send_allowed_us) {
                due_sub = (int)i;
                due_attr = first_pending;
                due_sub_gen = s->sub_gen;
                due_conn_slot = s->conn_slot;
                due_conn_gen = s->conn_gen;
                due_seq = sc->change_seq[first_pending];
                s->last_emitted_seq[first_pending] = due_seq;
                bm_clear(s->pending_paths, (size_t)first_pending);
                s->emit_attr_cursor = ((size_t)first_pending + 1u) % sc->attr_count;
                sc->emit_sub_cursor = (i + 1u) % sc->max_subs;
                s->next_send_allowed_us = now_us + min_interval_us;
                break;
            } else {
                const int64_t rem = s->next_send_allowed_us - now_us;
                if (rem > 0 && rem < earliest_wait_us) {
                    earliest_wait_us = rem;
                }
            }
        }
    }
    cockpit_mutex_unlock(&inst->sub_lock);

    if (out_next_wait_ms != NULL) {
        int64_t ms = (earliest_wait_us + 999LL) / 1000LL;
        if (ms < 1) {
            ms = 1;
        }
        if (ms > 1000) {
            ms = 1000;
        }
        *out_next_wait_ms = (uint32_t)ms;
    }

    if (due_sub < 0 || due_attr < 0) {
        return (dirty_idx >= 0);
    }

    const cockpit_sub_attr_t *sa = &sc->attrs[due_attr];
    cJSON *jv = NULL;
    char *vstr = NULL;
    if (!read_flat_attr_json(inst, sa, &jv, &vstr)) {
        cockpit_mutex_lock(&inst->sub_lock);
        if (sc->subs[due_sub].active && sc->subs[due_sub].sub_gen == due_sub_gen) {
            deactivate_sub_locked(sc, (uint32_t)due_sub);
        }
        cockpit_mutex_unlock(&inst->sub_lock);

        if (emit_fn != NULL) {
            size_t tlen = 0u;
            char *tjson = build_terminated_json(
                (uint32_t)due_sub, due_sub_gen, "read_failed", inst->cfg.limits.max_response_bytes, &tlen);
            if (tjson != NULL) {
                (void)emit_fn(emit_ctx, (uint32_t)due_sub, due_sub_gen, due_conn_slot, due_conn_gen, tjson, tlen, true);
                cockpit_free(tjson);
            }
        }
        return true;
    }

    char sub_id[48];
    char seq_buf[32];
    (void)snprintf(sub_id, sizeof(sub_id), "%d-%" PRIu64, due_sub, due_sub_gen);
    (void)snprintf(seq_buf, sizeof(seq_buf), "%" PRIu64, due_seq);

    cJSON *rep = cJSON_CreateObject();
    cJSON *params = (rep != NULL) ? cJSON_AddObjectToObject(rep, "params") : NULL;
    cJSON *updates = (params != NULL) ? cJSON_AddArrayToObject(params, "updates") : NULL;
    cJSON *uo = (updates != NULL) ? cJSON_CreateObject() : NULL;
    cJSON *po = (uo != NULL) ? cJSON_AddObjectToObject(uo, "path") : NULL;
    char *json = NULL;
    size_t jlen = 0u;

    if (rep != NULL && params != NULL && updates != NULL && uo != NULL && po != NULL &&
        cJSON_AddStringToObject(rep, "jsonrpc", "2.0") != NULL &&
        cJSON_AddStringToObject(rep, "method", "esp_cockpit.subscription.report") != NULL &&
        cJSON_AddStringToObject(params, "subscriptionId", sub_id) != NULL &&
        cJSON_AddStringToObject(po, "endpointId", sa->cluster->endpoint_id) != NULL &&
        cJSON_AddStringToObject(po, "clusterId", sa->cluster->cluster_id) != NULL &&
        cJSON_AddStringToObject(po, "attributeId", sa->attr->id) != NULL &&
        cJSON_AddItemToObject(uo, "value", jv)) {
        jv = NULL; /* Ownership transferred to uo. */
        cJSON_AddStringToObject(uo, "version", vstr);
        cJSON_AddStringToObject(uo, "sequence", seq_buf);
        cJSON_AddItemToArray(updates, uo);
        uo = NULL; /* Ownership transferred to updates. */
        json = dup_json_bounded(rep, inst->cfg.limits.max_response_bytes, &jlen);
    }
    cJSON_Delete(jv);
    cJSON_Delete(uo);
    cJSON_Delete(rep);
    cockpit_free(vstr);

    if (json == NULL) {
        /* Deactivate and notify client when report exceeds max_response_bytes or hits OOM. */
        cockpit_mutex_lock(&inst->sub_lock);
        if (sc->subs[due_sub].active && sc->subs[due_sub].sub_gen == due_sub_gen) {
            deactivate_sub_locked(sc, (uint32_t)due_sub);
        }
        cockpit_mutex_unlock(&inst->sub_lock);
        if (emit_fn != NULL) {
            size_t tlen = 0u;
            char *tjson = build_terminated_json(
                (uint32_t)due_sub, due_sub_gen, "resource_limit", inst->cfg.limits.max_response_bytes, &tlen);
            if (tjson != NULL) {
                (void)emit_fn(emit_ctx, (uint32_t)due_sub, due_sub_gen, due_conn_slot, due_conn_gen, tjson, tlen, true);
                cockpit_free(tjson);
            }
        }
        return true;
    }

    if (emit_fn != NULL) {
        (void)emit_fn(emit_ctx, (uint32_t)due_sub, due_sub_gen, due_conn_slot, due_conn_gen, json, jlen, false);
    }
    cockpit_free(json);
    return true;
}

char *cockpit_sub_format_terminated(
    esp_cockpit_handle_t inst,
    uint32_t sub_slot,
    uint64_t sub_gen,
    const char *reason,
    size_t *out_len)
{
    if (inst == NULL || reason == NULL) {
        return NULL;
    }
    return build_terminated_json(
        sub_slot, sub_gen, reason, inst->cfg.limits.max_response_bytes, out_len);
}
