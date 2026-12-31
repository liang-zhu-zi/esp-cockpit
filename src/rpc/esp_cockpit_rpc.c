#include "esp_cockpit_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool op_handle_valid(esp_cockpit_operation_handle_t op)
{
    return (op.instance != NULL && op.generation != 0u);
}

static void op_clear_payload(cockpit_op_slot_t *slot)
{
    cockpit_free(slot->result_json);
    slot->result_json = NULL;
    slot->result_json_len = 0u;
    cockpit_free(slot->error_msg);
    slot->error_msg = NULL;
    slot->error_code = 0;
    slot->has_progress = false;
    slot->completed = 0u;
    slot->total = 0u;
    slot->expected_result_desc = NULL;
}

static uint32_t next_nonzero_gen(esp_cockpit_handle_t inst)
{
    uint32_t g = inst->next_op_gen++;
    if (g == 0u) {
        g = inst->next_op_gen++;
    }
    return g;
}

void cockpit_op_reap_and_check_timeouts(esp_cockpit_handle_t inst, int64_t now_us)
{
    if (inst == NULL || inst->ops == NULL) {
        return;
    }
    const int64_t max_dur_us = (int64_t)inst->cfg.limits.max_operation_duration_ms * 1000LL;
    const int64_t retain_us = (int64_t)inst->cfg.limits.operation_retention_ms * 1000LL;

    cockpit_mutex_lock(&inst->op_lock);
    for (uint32_t i = 0u; i < inst->cfg.limits.max_operations; i++) {
        cockpit_op_slot_t *slot = &inst->ops[i];
        if (!slot->in_use) {
            continue;
        }
        if ((slot->state == COCKPIT_OP_QUEUED || slot->state == COCKPIT_OP_RUNNING) &&
            (now_us - slot->created_us) >= max_dur_us) {
            op_clear_payload(slot);
            slot->state = COCKPIT_OP_FAILED;
            slot->updated_us = now_us;
            slot->error_code = -32011; /* operation_timed_out */
            slot->error_msg = cockpit_strdup("operation timed out");
        } else if ((slot->state == COCKPIT_OP_SUCCEEDED || slot->state == COCKPIT_OP_FAILED) &&
                   (now_us - slot->updated_us) >= retain_us) {
            op_clear_payload(slot);
            slot->in_use = false;
            slot->generation = next_nonzero_gen(inst);
        }
    }
    cockpit_mutex_unlock(&inst->op_lock);
}

bool cockpit_op_find_by_id(
    esp_cockpit_handle_t inst,
    const char *op_id,
    size_t op_id_len,
    uint32_t *out_slot,
    uint32_t *out_gen)
{
    if (inst == NULL || op_id == NULL || op_id_len == 0u || out_slot == NULL || out_gen == NULL) {
        return false;
    }
    /* Format: "<slot>-<generation>" in strict decimal without leading signs/spaces. */
    const char *dash = (const char *)memchr(op_id, '-', op_id_len);
    if (dash == NULL || dash == op_id || dash == op_id + op_id_len - 1u) {
        return false;
    }
    const size_t slot_len = (size_t)(dash - op_id);
    const size_t gen_len = op_id_len - slot_len - 1u;

    uint64_t slot_val = 0u;
    for (size_t i = 0u; i < slot_len; i++) {
        if (op_id[i] < '0' || op_id[i] > '9') {
            return false;
        }
        slot_val = (slot_val * 10u) + (uint64_t)(op_id[i] - '0');
        if (slot_val >= inst->cfg.limits.max_operations) {
            return false;
        }
    }

    uint64_t gen_val = 0u;
    for (size_t i = 0u; i < gen_len; i++) {
        const char c = dash[1u + i];
        if (c < '0' || c > '9') {
            return false;
        }
        gen_val = (gen_val * 10u) + (uint64_t)(c - '0');
        if (gen_val > (uint64_t)UINT32_MAX) {
            return false;
        }
    }
    if (gen_val == 0u) {
        return false;
    }

    *out_slot = (uint32_t)slot_val;
    *out_gen = (uint32_t)gen_val;
    return true;
}

void cockpit_op_stop_reset_all(esp_cockpit_handle_t inst)
{
    if (inst == NULL || inst->ops == NULL) {
        return;
    }
    cockpit_mutex_lock(&inst->op_lock);
    for (uint32_t i = 0u; i < inst->cfg.limits.max_operations; i++) {
        op_clear_payload(&inst->ops[i]);
        inst->ops[i].in_use = false;
        inst->ops[i].generation = next_nonzero_gen(inst);
    }
    cockpit_mutex_unlock(&inst->op_lock);
}

static cockpit_op_slot_t *lock_valid_slot(esp_cockpit_operation_handle_t op)
{
    esp_cockpit_handle_t inst = op.instance;
    if (op.slot >= inst->cfg.limits.max_operations) {
        return NULL;
    }
    cockpit_mutex_lock(&inst->op_lock);
    cockpit_op_slot_t *slot = &inst->ops[op.slot];
    if (!slot->in_use || slot->generation != op.generation) {
        cockpit_mutex_unlock(&inst->op_lock);
        return NULL;
    }
    return slot;
}

esp_err_t esp_cockpit_operation_begin(
    esp_cockpit_handle_t handle,
    esp_cockpit_operation_handle_t *out_operation)
{
    if (handle == NULL || out_operation == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_operation = ESP_COCKPIT_OPERATION_HANDLE_INVALID;

    cockpit_mutex_lock(&handle->state_lock);
    const esp_cockpit_state_t st = handle->state;
    const bool in_invoke = handle->in_invoke_callback;
    const esp_cockpit_parameter_descriptor_t *rdesc = handle->active_invoke_result_desc;
    cockpit_mutex_unlock(&handle->state_lock);

    if (st != ESP_COCKPIT_STATE_READY || !in_invoke) {
        return ESP_ERR_INVALID_STATE;
    }

    const int64_t now_us = cockpit_time_us();
    const int64_t retain_us = (int64_t)handle->cfg.limits.operation_retention_ms * 1000LL;

    cockpit_mutex_lock(&handle->op_lock);
    int target = -1;
    for (uint32_t i = 0u; i < handle->cfg.limits.max_operations; i++) {
        if (!handle->ops[i].in_use) {
            target = (int)i;
            break;
        }
    }
    if (target < 0) {
        /* Lazy-reap expired terminal slots before reporting ESP_ERR_NO_MEM. */
        for (uint32_t i = 0u; i < handle->cfg.limits.max_operations; i++) {
            cockpit_op_slot_t *s = &handle->ops[i];
            if ((s->state == COCKPIT_OP_SUCCEEDED || s->state == COCKPIT_OP_FAILED) &&
                (now_us - s->updated_us) >= retain_us) {
                op_clear_payload(s);
                s->in_use = false;
                s->generation = next_nonzero_gen(handle);
                target = (int)i;
                break;
            }
        }
    }
    if (target < 0) {
        cockpit_mutex_unlock(&handle->op_lock);
        return ESP_ERR_NO_MEM;
    }

    cockpit_op_slot_t *slot = &handle->ops[target];
    op_clear_payload(slot);
    slot->in_use = true;
    slot->generation = next_nonzero_gen(handle);
    slot->state = COCKPIT_OP_QUEUED;
    slot->created_us = now_us;
    slot->updated_us = now_us;
    slot->expected_result_desc = rdesc;

    out_operation->instance = handle;
    out_operation->slot = (uint32_t)target;
    out_operation->generation = slot->generation;
    cockpit_mutex_unlock(&handle->op_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_operation_abort(esp_cockpit_operation_handle_t operation)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    cockpit_op_slot_t *slot = lock_valid_slot(operation);
    if (slot == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (slot->state != COCKPIT_OP_QUEUED) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_INVALID_STATE;
    }
    op_clear_payload(slot);
    slot->in_use = false;
    slot->generation = next_nonzero_gen(operation.instance);
    cockpit_mutex_unlock(&operation.instance->op_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_operation_set_progress(
    esp_cockpit_operation_handle_t operation,
    uint32_t completed,
    uint32_t total)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (completed > (uint32_t)INT32_MAX || total > (uint32_t)INT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (total > 0u && completed > total) {
        return ESP_ERR_INVALID_ARG;
    }

    cockpit_op_slot_t *slot = lock_valid_slot(operation);
    if (slot == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (slot->state != COCKPIT_OP_QUEUED && slot->state != COCKPIT_OP_RUNNING) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_INVALID_STATE;
    }
    slot->state = COCKPIT_OP_RUNNING;
    slot->updated_us = cockpit_time_us();
    slot->has_progress = (total > 0u);
    slot->completed = completed;
    slot->total = total;
    cockpit_mutex_unlock(&operation.instance->op_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_operation_complete(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_value_t *result)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_cockpit_value_t null_val = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } };
    const esp_cockpit_value_t *val = (result != NULL) ? result : &null_val;

    cockpit_op_slot_t *slot = lock_valid_slot(operation);
    if (slot == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (slot->state != COCKPIT_OP_QUEUED && slot->state != COCKPIT_OP_RUNNING) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (slot->expected_result_desc != NULL &&
        !cockpit_validate_value_for_desc(
            slot->expected_result_desc,
            val,
            operation.instance->cfg.limits.max_string_bytes,
            operation.instance->cfg.limits.max_raw_bytes)) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *cj = cockpit_value_to_cjson(val, slot->expected_result_desc);
    if (cj == NULL) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_NO_MEM;
    }
    const size_t max_resp = operation.instance->cfg.limits.max_response_bytes;
    char *tmp = (char *)cockpit_alloc_psram_preferred(max_resp + 1u);
    if (tmp == NULL) {
        cJSON_Delete(cj);
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_NO_MEM;
    }
    const bool printed = cJSON_PrintPreallocated(cj, tmp, (int)(max_resp + 1u), 0);
    cJSON_Delete(cj);
    if (!printed) {
        cockpit_free(tmp);
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_NO_MEM;
    }
    const size_t jlen = strlen(tmp);
    char *json_copy = (char *)cockpit_alloc_psram_preferred(jlen + 1u);
    if (json_copy == NULL) {
        cockpit_free(tmp);
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_NO_MEM;
    }
    memcpy(json_copy, tmp, jlen + 1u);
    cockpit_free(tmp);

    slot->state = COCKPIT_OP_SUCCEEDED;
    slot->updated_us = cockpit_time_us();
    slot->result_json = json_copy;
    slot->result_json_len = jlen;
    cockpit_mutex_unlock(&operation.instance->op_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_operation_fail(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_callback_error_t *error)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (error == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    cockpit_op_slot_t *slot = lock_valid_slot(operation);
    if (slot == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (slot->state != COCKPIT_OP_QUEUED && slot->state != COCKPIT_OP_RUNNING) {
        cockpit_mutex_unlock(&operation.instance->op_lock);
        return ESP_ERR_INVALID_STATE;
    }

    esp_cockpit_handle_t inst = operation.instance;
    int32_t wire_code = -32000;
    if (inst->app != NULL && inst->app->app_error_first >= 1 &&
        error->code >= inst->app->app_error_first &&
        error->code <= inst->app->app_error_last) {
        wire_code = error->code;
    }

    size_t msg_len = (error->message.data != NULL) ? error->message.length : 0u;
    if (msg_len > inst->cfg.limits.max_error_message_bytes) {
        msg_len = inst->cfg.limits.max_error_message_bytes;
    }
    char *msg_copy = (char *)cockpit_alloc_psram_preferred(msg_len + 1u);
    if (msg_copy == NULL) {
        cockpit_mutex_unlock(&inst->op_lock);
        return ESP_ERR_NO_MEM;
    }
    if (msg_len > 0u) {
        memcpy(msg_copy, error->message.data, msg_len);
    }
    msg_copy[msg_len] = '\0';

    slot->state = COCKPIT_OP_FAILED;
    slot->updated_us = cockpit_time_us();
    slot->error_code = wire_code;
    slot->error_msg = msg_copy;
    cockpit_mutex_unlock(&inst->op_lock);
    return ESP_OK;
}
