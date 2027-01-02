#include "mock_store.h"

#include <string.h>

static int find_key(const mock_kv_entry_t *arr, const char *key)
{
    for (size_t i = 0u; i < MOCK_STORE_MAX_KEYS; i++) {
        if (arr[i].used && strcmp(arr[i].key, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static esp_err_t ms_get_blob(void *ctx, const char *key, void *out, size_t *inout_len)
{
    mock_store_t *ms = (mock_store_t *)ctx;
    if (key == NULL || inout_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Reads see staged writes (matching NVS read-your-writes semantics before commit). */
    const int idx = find_key(ms->staging, key);
    if (idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    const mock_kv_entry_t *e = &ms->staging[idx];
    if (out != NULL) {
        if (*inout_len < e->len) {
            *inout_len = e->len;
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(out, e->val, e->len);
    }
    *inout_len = e->len;
    return ESP_OK;
}

static esp_err_t ms_set_blob(void *ctx, const char *key, const void *data, size_t len)
{
    mock_store_t *ms = (mock_store_t *)ctx;
    if (key == NULL || strlen(key) >= MOCK_STORE_KEY_LEN || len > MOCK_STORE_MAX_VAL) {
        return ESP_ERR_INVALID_ARG;
    }
    int idx = find_key(ms->staging, key);
    if (idx < 0) {
        for (size_t i = 0u; i < MOCK_STORE_MAX_KEYS; i++) {
            if (!ms->staging[i].used) {
                idx = (int)i;
                break;
            }
        }
    }
    if (idx < 0) {
        return ESP_ERR_NO_MEM;
    }
    ms->staging[idx].used = true;
    memset(ms->staging[idx].key, 0, sizeof(ms->staging[idx].key));
    strncpy(ms->staging[idx].key, key, MOCK_STORE_KEY_LEN - 1u);
    if (len > 0u) {
        memcpy(ms->staging[idx].val, data, len);
    }
    ms->staging[idx].len = len;
    return ESP_OK;
}

static esp_err_t ms_erase_key(void *ctx, const char *key)
{
    mock_store_t *ms = (mock_store_t *)ctx;
    if (key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const int idx = find_key(ms->staging, key);
    if (idx < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    memset(&ms->staging[idx], 0, sizeof(ms->staging[idx]));
    return ESP_OK;
}

static esp_err_t ms_commit(void *ctx)
{
    mock_store_t *ms = (mock_store_t *)ctx;
    if (ms->fail_commit) {
        return ESP_FAIL;
    }
    memcpy(ms->committed, ms->staging, sizeof(ms->committed));
    ms->commit_count++;
    return ESP_OK;
}

void mock_store_init(mock_store_t *ms)
{
    memset(ms, 0, sizeof(*ms));
}

void mock_store_simulate_power_loss(mock_store_t *ms)
{
    /* Discard any uncommitted writes, mimicking a power cut before nvs_commit(). */
    memcpy(ms->staging, ms->committed, sizeof(ms->staging));
}

cockpit_store_ops_t mock_store_ops(mock_store_t *ms)
{
    cockpit_store_ops_t ops = {
        .ctx = ms,
        .get_blob = ms_get_blob,
        .set_blob = ms_set_blob,
        .erase_key = ms_erase_key,
        .commit = ms_commit,
    };
    return ops;
}

bool mock_store_has_key(const mock_store_t *ms, const char *key)
{
    return (find_key(ms->committed, key) >= 0);
}
