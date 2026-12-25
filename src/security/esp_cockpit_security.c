#include "esp_cockpit_internal.h"

#ifdef ESP_PLATFORM
/* Fixed linker symbols emitted by target_add_binary_data() for ECWP v1 table. */
extern const uint8_t weak_passwords_ecwp_bin_start[] asm("_binary_weak_passwords_ecwp_bin_start");
extern const uint8_t weak_passwords_ecwp_bin_end[] asm("_binary_weak_passwords_ecwp_bin_end");
#else
static const uint8_t *s_host_ecwp_data = NULL;
static size_t s_host_ecwp_len = 0u;

void esp_cockpit_security_set_host_weak_password_table(const uint8_t *data, size_t len)
{
    s_host_ecwp_data = data;
    s_host_ecwp_len = (data != NULL) ? len : 0u;
}
#endif

esp_err_t esp_cockpit_security_get_weak_password_table(const uint8_t **out_data, size_t *out_len)
{
    if (out_data == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    *out_data = weak_passwords_ecwp_bin_start;
    *out_len = (size_t)(weak_passwords_ecwp_bin_end - weak_passwords_ecwp_bin_start);
    return ESP_OK;
#else
    if (s_host_ecwp_data == NULL || s_host_ecwp_len == 0u) {
        *out_data = NULL;
        *out_len = 0u;
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out_data = s_host_ecwp_data;
    *out_len = s_host_ecwp_len;
    return ESP_OK;
#endif
}

esp_err_t esp_cockpit_open_init_window(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_open_identity_recovery_window(
    esp_cockpit_handle_t handle,
    const esp_cockpit_recovery_window_config_t *config)
{
    if (handle == NULL || config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
    return ESP_ERR_NOT_SUPPORTED;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_cockpit_factory_reset(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_generate_csr(
    esp_cockpit_handle_t handle,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len)
{
    if (handle == NULL || out_csr_pem == NULL || csr_capacity == 0u || out_csr_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
    return ESP_ERR_NOT_SUPPORTED;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_cockpit_import_certificate(
    esp_cockpit_handle_t handle,
    const uint8_t *cert_pem,
    size_t cert_pem_len)
{
    if (handle == NULL || cert_pem == NULL || cert_pem_len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
    return ESP_ERR_NOT_SUPPORTED;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t esp_cockpit_get_certificate_info(
    esp_cockpit_handle_t handle,
    esp_cockpit_cert_info_t *out_info)
{
    if (handle == NULL || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_set_time_trusted(
    esp_cockpit_handle_t handle,
    bool trusted_utc)
{
    (void)trusted_utc;
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_audit_read(
    esp_cockpit_handle_t handle,
    uint64_t start_seq,
    esp_cockpit_audit_entry_t *out_entries,
    size_t max_entries,
    size_t *out_count,
    uint64_t *out_dropped)
{
    (void)start_seq;
    if (handle == NULL || out_entries == NULL || max_entries == 0u ||
        out_count == NULL || out_dropped == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
    return ESP_ERR_NOT_SUPPORTED;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
