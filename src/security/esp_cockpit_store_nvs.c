#include "security/esp_cockpit_store_nvs.h"

#ifdef ESP_PLATFORM

#include <string.h>
#include "sdkconfig.h"
#if !CONFIG_NVS_ENCRYPTION
#include "esp_log.h"
static const char *TAG = "esp_cockpit_nvs";
#endif

static esp_err_t nvs_get_cb(void *ctx, const char *key, void *out, size_t *inout_len)
{
    cockpit_nvs_store_t *s = (cockpit_nvs_store_t *)ctx;
    if (s == NULL || !s->open) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t err = nvs_get_blob(s->handle, key, out, inout_len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    return err;
}

static esp_err_t nvs_set_cb(void *ctx, const char *key, const void *data, size_t len)
{
    cockpit_nvs_store_t *s = (cockpit_nvs_store_t *)ctx;
    if (s == NULL || !s->open) {
        return ESP_ERR_INVALID_STATE;
    }
    return nvs_set_blob(s->handle, key, data, len);
}

static esp_err_t nvs_erase_cb(void *ctx, const char *key)
{
    cockpit_nvs_store_t *s = (cockpit_nvs_store_t *)ctx;
    if (s == NULL || !s->open) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t err = nvs_erase_key(s->handle, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    return err;
}

static esp_err_t nvs_commit_cb(void *ctx)
{
    cockpit_nvs_store_t *s = (cockpit_nvs_store_t *)ctx;
    if (s == NULL || !s->open) {
        return ESP_ERR_INVALID_STATE;
    }
    return nvs_commit(s->handle);
}

esp_err_t cockpit_nvs_store_open(
    cockpit_nvs_store_t *s,
    const char *partition_label,
    const char *ns,
    cockpit_store_ops_t *out_ops)
{
    if (s == NULL || ns == NULL || out_ops == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(s, 0, sizeof(*s));

#ifndef CONFIG_NVS_ENCRYPTION
    ESP_LOGW(TAG, "CONFIG_NVS_ENCRYPTION is disabled; device keys and admin credentials are NOT encrypted at rest.");
#endif

    esp_err_t err = ESP_OK;
    if (partition_label != NULL && partition_label[0] != '\0') {
        err = nvs_open_from_partition(partition_label, ns, NVS_READWRITE, &s->handle);
    } else {
        err = nvs_open(ns, NVS_READWRITE, &s->handle);
    }
    if (err != ESP_OK) {
        return err;
    }
    s->open = true;

    out_ops->ctx = s;
    out_ops->get_blob = nvs_get_cb;
    out_ops->set_blob = nvs_set_cb;
    out_ops->erase_key = nvs_erase_cb;
    out_ops->commit = nvs_commit_cb;
    return ESP_OK;
}

void cockpit_nvs_store_close(cockpit_nvs_store_t *s)
{
    if (s != NULL && s->open) {
        nvs_close(s->handle);
        s->open = false;
    }
}

#else
/* Host build placeholder keeps translation unit non-empty under -Wpedantic. */
typedef int cockpit_nvs_store_host_unused_t;
#endif
