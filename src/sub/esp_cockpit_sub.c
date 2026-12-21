#include "esp_cockpit_internal.h"

esp_err_t esp_cockpit_attribute_changed(
    esp_cockpit_handle_t handle,
    const char *cluster_id,
    size_t cluster_id_len,
    const char *attribute_id,
    size_t attribute_id_len)
{
    if (handle == NULL || cluster_id == NULL || cluster_id_len == 0u ||
        attribute_id == NULL || attribute_id_len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
