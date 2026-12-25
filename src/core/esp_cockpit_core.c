#include "esp_cockpit_internal.h"

#include <string.h>

static bool has_reserved_prefix(const char *str)
{
    static const char k_prefix[] = "esp_cockpit";
    const size_t prefix_len = sizeof(k_prefix) - 1u;

    if (str == NULL) {
        return false;
    }
    if (strncmp(str, k_prefix, prefix_len) != 0) {
        return false;
    }
    /* Reject exact "esp_cockpit" or dot/slash/underscore-delimited reserved identifiers. */
    const char next = str[prefix_len];
    return (next == '\0' || next == '.' || next == '/' || next == '_' || next == '-');
}

static bool limits_valid(const esp_cockpit_limits_config_t *lim)
{
    if (lim->max_http_connections == 0u ||
        lim->max_websocket_connections == 0u ||
        lim->max_request_bytes == 0u ||
        lim->max_response_bytes == 0u ||
        lim->max_queued_parameter_bytes == 0u ||
        lim->max_id_bytes == 0u ||
        lim->max_string_bytes == 0u ||
        lim->max_error_message_bytes == 0u ||
        lim->max_value_version_bytes == 0u ||
        lim->max_schema_page_items == 0u ||
        lim->max_multi_path_items == 0u ||
        lim->max_queued_requests == 0u ||
        lim->max_queue_wait_ms == 0u ||
        lim->max_subscriptions_per_connection == 0u ||
        lim->max_subscriptions_per_instance == 0u ||
        lim->max_subscription_paths == 0u ||
        lim->max_updates_per_second_per_subscription == 0u ||
        lim->max_pending_notification_bytes_per_subscription == 0u ||
        lim->max_pending_notification_bytes_per_connection == 0u ||
        lim->max_pending_notification_bytes_per_instance == 0u ||
        lim->max_operations == 0u ||
        lim->operation_retention_ms == 0u ||
        lim->max_operation_duration_ms == 0u ||
        lim->max_concurrent_password_verifications == 0u ||
        lim->max_queued_password_verifications == 0u ||
        lim->max_login_attempts_per_minute == 0u ||
        lim->login_failure_window_ms == 0u ||
        lim->max_login_delay_ms == 0u ||
        lim->max_sessions == 0u ||
        lim->max_clusters == 0u ||
        lim->max_attributes_per_cluster == 0u ||
        lim->max_commands_per_cluster == 0u ||
        lim->max_application_methods == 0u ||
        lim->max_capabilities == 0u) {
        return false;
    }

    if (lim->max_subscriptions_per_connection > lim->max_subscriptions_per_instance) {
        return false;
    }
    if (lim->max_pending_notification_bytes_per_subscription >
        lim->max_pending_notification_bytes_per_connection) {
        return false;
    }
    if (lim->max_pending_notification_bytes_per_connection >
        lim->max_pending_notification_bytes_per_instance) {
        return false;
    }

#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT || CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
    if (lim->max_string_bytes < 4096u || lim->max_request_bytes < 8192u) {
        return false;
    }
#endif

    return true;
}

static bool tls_initial_identity_valid(const esp_cockpit_tls_config_t *tls)
{
    const bool has_cert = (tls->initial_cert_pem != NULL);
    const bool has_key = (tls->initial_key_pem != NULL);

    /* Both NULL with zero lengths is valid (NVS rotated reuse or https_locked recovery boot). */
    if (!has_cert && !has_key) {
        return (tls->initial_cert_pem_len == 0u && tls->initial_key_pem_len == 0u);
    }
    /* Exactly one side NULL is always invalid. */
    if (has_cert != has_key) {
        return false;
    }
    if (tls->initial_cert_pem_len < 2u || tls->initial_key_pem_len < 2u) {
        return false;
    }
    return (tls->initial_cert_pem[tls->initial_cert_pem_len - 1u] == '\0' &&
            tls->initial_key_pem[tls->initial_key_pem_len - 1u] == '\0');
}

static bool app_descriptor_valid(const esp_cockpit_app_descriptor_t *app)
{
    if (app == NULL || app->namespace_id == NULL || app->namespace_id[0] == '\0') {
        return false;
    }
    if (has_reserved_prefix(app->namespace_id)) {
        return false;
    }

    if ((app->app_error_first != 0 || app->app_error_last != 0) &&
        (app->app_error_first < 1 || app->app_error_first > app->app_error_last)) {
        return false;
    }

    if ((app->clusters == NULL && app->cluster_count > 0u) ||
        (app->methods == NULL && app->method_count > 0u) ||
        (app->capabilities == NULL && app->capability_count > 0u)) {
        return false;
    }

    for (size_t i = 0; i < app->cluster_count; i++) {
        const char *cid = app->clusters[i].id;
        if (cid == NULL || cid[0] == '\0' || has_reserved_prefix(cid)) {
            return false;
        }
    }
    for (size_t i = 0; i < app->method_count; i++) {
        const char *mname = app->methods[i].method;
        if (mname == NULL || mname[0] == '\0' || has_reserved_prefix(mname)) {
            return false;
        }
    }
    for (size_t i = 0; i < app->capability_count; i++) {
        const char *cap = app->capabilities[i];
        if (cap == NULL || cap[0] == '\0' || has_reserved_prefix(cap)) {
            return false;
        }
    }

    return true;
}

esp_err_t esp_cockpit_new(
    const esp_cockpit_config_t *config,
    const esp_cockpit_app_descriptor_t *app,
    esp_cockpit_handle_t *out_handle)
{
    if (config == NULL || app == NULL || out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;

    if (config->mode != ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI &&
        config->mode != ESP_COCKPIT_NETWORK_MODE_EXTERNAL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config->mode == ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI) {
#if !CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    if (!limits_valid(&config->limits)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!tls_initial_identity_valid(&config->tls)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!app_descriptor_valid(app)) {
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_start(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_stop(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_del(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_register_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler,
    void *user_ctx)
{
    (void)user_ctx;
    if (handle == NULL || handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_unregister_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler)
{
    if (handle == NULL || handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_set_external_network_ready(
    esp_cockpit_handle_t handle,
    bool ready)
{
    (void)ready;
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_get_state(
    esp_cockpit_handle_t handle,
    esp_cockpit_state_t *out_state)
{
    if (handle == NULL || out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_get_refresh_fault(
    esp_cockpit_handle_t handle,
    esp_cockpit_refresh_fault_info_t *out_fault)
{
    if (handle == NULL || out_fault == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_get_security_status(
    esp_cockpit_handle_t handle,
    esp_cockpit_security_status_t *out_status)
{
    if (handle == NULL || out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_maintenance_lock_acquire(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_maintenance_lock_release(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
