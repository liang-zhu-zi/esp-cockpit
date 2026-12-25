#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "security/esp_cockpit_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef ESP_PLATFORM
#include "nvs.h"

typedef struct {
    nvs_handle_t handle;
    bool open;
} cockpit_nvs_store_t;

esp_err_t cockpit_nvs_store_open(
    cockpit_nvs_store_t *s,
    const char *partition_label,
    const char *ns,
    cockpit_store_ops_t *out_ops);

void cockpit_nvs_store_close(cockpit_nvs_store_t *s);
#endif

#ifdef __cplusplus
}
#endif
