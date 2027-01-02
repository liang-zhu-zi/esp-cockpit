#include "esp_cockpit_internal.h"

#include <string.h>
#include "security/esp_cockpit_pki.h"
#ifdef ESP_PLATFORM
#include "security/esp_cockpit_store_nvs.h"
#endif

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
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state != ESP_COCKPIT_STATE_READY ||
        handle->admin_initialized ||
        !handle->identity_usable ||
        handle->https_locked) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    handle->init_window_open = true;
    handle->init_window_deadline_us = cockpit_time_us() + (10LL * 60LL * 1000000LL);
    cockpit_mutex_unlock(&handle->state_lock);

    esp_cockpit_event_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = ESP_COCKPIT_EVENT_INIT_WINDOW_OPENED;
    cockpit_transport_dispatch_event(handle, &ev);
    return ESP_OK;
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
    if (config->recovery_ap_ssid == NULL || config->recovery_ap_password == NULL ||
        config->window_duration_ms == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t ssid_len = strlen(config->recovery_ap_ssid);
    const size_t pass_len = strlen(config->recovery_ap_password);
    if (ssid_len == 0u || ssid_len > 32u || pass_len < 8u || pass_len > 63u) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0u; i < pass_len; i++) {
        const unsigned char c = (unsigned char)config->recovery_ap_password[i];
        if (c < 0x20u || c > 0x7Eu) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    return cockpit_transport_enter_recovery(handle, config);
#endif
}

esp_err_t esp_cockpit_factory_reset(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = cockpit_maint_acquire_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    if (err != ESP_OK) {
        return err;
    }

    /* Strict lock order after L1: L2 -> L3 -> L7.
     * Wipe NVS first before mutating RAM state or revoking active sessions. */
    cockpit_mutex_lock(&handle->state_lock);
    const bool time_trusted = handle->time_trusted;

    cockpit_mutex_lock(&handle->session_lock);
    cockpit_mutex_lock(&handle->nvs_audit_lock);
    if (handle->has_store) {
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
        if (handle->audit_ctx.initialized) {
            err = cockpit_audit_factory_reset_wipe(
                &handle->audit_ctx,
                time_trusted,
                time_trusted ? cockpit_time_utc_sec() : 0,
                cockpit_time_us());
        } else {
            err = cockpit_store_factory_reset_wipe_creds(&handle->store);
        }
#else
        (void)time_trusted;
        err = cockpit_store_factory_reset_wipe_creds(&handle->store);
#endif
    } else {
#ifdef ESP_PLATFORM
        cockpit_nvs_store_t tmp_nvs;
        cockpit_store_ops_t tmp_ops;
        const esp_err_t oerr = cockpit_nvs_store_open(
            &tmp_nvs, handle->cfg.tls.storage_partition, handle->cfg.tls.storage_namespace, &tmp_ops);
        if (oerr == ESP_OK) {
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
            cockpit_audit_ctx_t tmp_audit;
            if (cockpit_audit_init(&tmp_audit, &tmp_ops, CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY) == ESP_OK) {
                err = cockpit_audit_factory_reset_wipe(
                    &tmp_audit,
                    time_trusted,
                    time_trusted ? cockpit_time_utc_sec() : 0,
                    cockpit_time_us());
            } else {
                err = cockpit_store_factory_reset_wipe_creds(&tmp_ops);
            }
#else
            err = cockpit_store_factory_reset_wipe_creds(&tmp_ops);
#endif
            cockpit_nvs_store_close(&tmp_nvs);
        } else {
            err = oerr;
        }
#else
        (void)time_trusted;
#endif
    }
    cockpit_mutex_unlock(&handle->nvs_audit_lock);

    if (err == ESP_OK) {
        (void)cockpit_session_revoke_all(&handle->session_mgr);
        handle->cred_gen++;
        handle->admin_initialized = false;
        handle->init_window_open = false;
        handle->init_window_deadline_us = 0;
        handle->has_pending_csr = false;
    }
    cockpit_mutex_unlock(&handle->session_lock);
    cockpit_mutex_unlock(&handle->state_lock);

    (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    if (err == ESP_OK) {
        cockpit_transport_notify_factory_reset(handle);
    }
    return err;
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
    cockpit_mutex_lock(&handle->state_lock);
    const esp_cockpit_state_t st = handle->state;
    cockpit_mutex_unlock(&handle->state_lock);
    if (st == ESP_COCKPIT_STATE_STOPPING || st == ESP_COCKPIT_STATE_STARTING_WEB ||
        st == ESP_COCKPIT_STATE_ERROR) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = cockpit_maint_acquire_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    if (err != ESP_OK) {
        return err;
    }
    err = cockpit_pki_generate_csr(handle, false, out_csr_pem, csr_capacity, out_csr_len);
    (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    return err;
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
    cockpit_mutex_lock(&handle->state_lock);
    const esp_cockpit_state_t st = handle->state;
    cockpit_mutex_unlock(&handle->state_lock);
    if (st != ESP_COCKPIT_STATE_CREATED &&
        st != ESP_COCKPIT_STATE_WAITING_FOR_NETWORK &&
        st != ESP_COCKPIT_STATE_READY &&
        st != ESP_COCKPIT_STATE_PROVISIONING &&
        st != ESP_COCKPIT_STATE_STOPPED) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = cockpit_maint_acquire_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    if (err != ESP_OK) {
        return err;
    }
    err = cockpit_pki_import_certificate(handle, cert_pem, cert_pem_len);
    if (err == ESP_OK) {
        /* Re-read live state under L2 to avoid missing a concurrent transition to READY. */
        cockpit_mutex_lock(&handle->state_lock);
        const esp_cockpit_state_t post_st = handle->state;
        const bool has_tp = (handle->transport != NULL);
        cockpit_mutex_unlock(&handle->state_lock);
        if (post_st == ESP_COCKPIT_STATE_READY && has_tp) {
            if (cockpit_maint_transfer_internal(
                    handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC, COCKPIT_MAINT_OWNER_TLS_RELOAD) == ESP_OK) {
                cockpit_transport_notify_reload_tls_owned(handle);
            } else {
                (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
            }
        } else if (post_st == ESP_COCKPIT_STATE_WAITING_FOR_NETWORK && has_tp) {
            (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
            cockpit_transport_notify_network_ready(handle, true);
        } else {
            (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
        }
    } else {
        (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
    }
    return err;
#endif
}

esp_err_t esp_cockpit_get_certificate_info(
    esp_cockpit_handle_t handle,
    esp_cockpit_cert_info_t *out_info)
{
    if (handle == NULL || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!handle->identity_usable) {
        memset(out_info, 0, sizeof(*out_info));
        out_info->time_trusted = handle->time_trusted;
        out_info->has_pending_csr = handle->has_pending_csr;
    } else {
        cockpit_pki_refresh_time_status_locked(handle, cockpit_time_utc_sec());
        *out_info = handle->cert_info;
        out_info->time_trusted = handle->time_trusted;
        out_info->has_pending_csr = handle->has_pending_csr;
    }
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_set_time_trusted(
    esp_cockpit_handle_t handle,
    bool trusted_utc)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    handle->time_trusted = trusted_utc;
    cockpit_pki_refresh_time_status_locked(handle, cockpit_time_utc_sec());
    cockpit_mutex_unlock(&handle->state_lock);
    cockpit_transport_notify_time_trusted(handle, trusted_utc);
    return ESP_OK;
}

esp_err_t esp_cockpit_audit_read(
    esp_cockpit_handle_t handle,
    uint64_t start_seq,
    esp_cockpit_audit_entry_t *out_entries,
    size_t max_entries,
    size_t *out_count,
    uint64_t *out_dropped)
{
    if (handle == NULL || out_entries == NULL || max_entries == 0u ||
        out_count == NULL || out_dropped == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
    (void)start_seq;
    return ESP_ERR_NOT_SUPPORTED;
#else
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    cockpit_mutex_lock(&handle->nvs_audit_lock);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (handle->audit_ctx.initialized) {
        err = cockpit_audit_read_entries(
            &handle->audit_ctx,
            start_seq,
            out_entries,
            max_entries,
            out_count,
            out_dropped);
    } else {
#ifdef ESP_PLATFORM
        cockpit_nvs_store_t tmp_nvs;
        cockpit_store_ops_t tmp_ops;
        const esp_err_t oerr = cockpit_nvs_store_open(
            &tmp_nvs, handle->cfg.tls.storage_partition, handle->cfg.tls.storage_namespace, &tmp_ops);
        if (oerr == ESP_OK) {
            cockpit_audit_ctx_t tmp_audit;
            if (cockpit_audit_init(&tmp_audit, &tmp_ops, CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY) == ESP_OK) {
                err = cockpit_audit_read_entries(
                    &tmp_audit,
                    start_seq,
                    out_entries,
                    max_entries,
                    out_count,
                    out_dropped);
            }
            cockpit_nvs_store_close(&tmp_nvs);
        } else {
            err = oerr;
        }
#endif
    }
    cockpit_mutex_unlock(&handle->nvs_audit_lock);
    cockpit_mutex_unlock(&handle->state_lock);
    return err;
#endif
}
