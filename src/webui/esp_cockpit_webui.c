#include "esp_cockpit_internal.h"

#ifdef ESP_PLATFORM
/* Fixed linker symbols emitted by target_add_binary_data() via cmake/webui_embed.cmake. */
extern const uint8_t webui_embedded_gz_start[] asm("_binary_webui_embedded_gz_start");
extern const uint8_t webui_embedded_gz_end[] asm("_binary_webui_embedded_gz_end");
#endif

esp_err_t esp_cockpit_webui_get_embedded_bundle(const uint8_t **out_data, size_t *out_len)
{
    if (out_data == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    *out_data = webui_embedded_gz_start;
    *out_len = (size_t)(webui_embedded_gz_end - webui_embedded_gz_start);
    return ESP_OK;
#else
    *out_data = NULL;
    *out_len = 0u;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_cockpit_frontend_install_begin(
    esp_cockpit_handle_t handle,
    size_t expected_gz_bytes,
    esp_cockpit_frontend_installer_handle_t *out_installer)
{
    (void)expected_gz_bytes;
    if (handle == NULL || out_installer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_installer = NULL;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_frontend_install_write(
    esp_cockpit_frontend_installer_handle_t installer,
    const uint8_t *data,
    size_t len)
{
    (void)len;
    if (installer == NULL || data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_frontend_install_commit(
    esp_cockpit_frontend_installer_handle_t installer)
{
    if (installer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_frontend_install_abort(
    esp_cockpit_frontend_installer_handle_t installer)
{
    if (installer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
