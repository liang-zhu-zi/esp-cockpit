#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Abstract KV/NVS persistence seam for unit testing power-loss recovery (FI-05). */
typedef struct cockpit_store_ops {
    void *ctx;
    esp_err_t (*get_blob)(void *ctx, const char *key, void *out, size_t *inout_len);
    esp_err_t (*set_blob)(void *ctx, const char *key, const void *data, size_t len);
    esp_err_t (*erase_key)(void *ctx, const char *key);
    esp_err_t (*commit)(void *ctx);
} cockpit_store_ops_t;

#ifdef __cplusplus
}
#endif
