#include "esp_cockpit_internal.h"

#include <limits.h>
#include <math.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#else
#include <pthread.h>
#endif

/* Process-wide quota lock (L0), statically initialized to avoid lazy-init races. */
#ifdef ESP_PLATFORM
static portMUX_TYPE s_quota_spin = portMUX_INITIALIZER_UNLOCKED;
#else
static pthread_mutex_t s_quota_lock = PTHREAD_MUTEX_INITIALIZER;
#endif
static bool s_managed_wifi_reserved = false;

static inline void quota_lock(void)
{
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&s_quota_spin);
#else
    (void)pthread_mutex_lock(&s_quota_lock);
#endif
}

static inline void quota_unlock(void)
{
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&s_quota_spin);
#else
    (void)pthread_mutex_unlock(&s_quota_lock);
#endif
}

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
    const char next = str[prefix_len];
    return (next == '\0' || next == '.' || next == '/' || next == '_' || next == '-');
}

static bool is_lower_alnum_dash_under(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static bool is_alnum_dash_under(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static bool is_namespace_valid(const char *ns, size_t max_id_bytes)
{
    if (ns == NULL || ns[0] == '\0' || has_reserved_prefix(ns)) {
        return false;
    }
    const size_t len = strlen(ns);
    if (len > max_id_bytes) {
        return false;
    }

    size_t segments = 0u;
    size_t pos = 0u;
    while (pos < len) {
        /* Segment must start with lowercase ASCII letter [a-z]. */
        const unsigned char first = (unsigned char)ns[pos];
        if (first < 'a' || first > 'z') {
            return false;
        }
        pos++;
        while (pos < len && ns[pos] != '.') {
            if (!is_lower_alnum_dash_under((unsigned char)ns[pos])) {
                return false;
            }
            pos++;
        }
        segments++;
        if (pos < len && ns[pos] == '.') {
            pos++;
            if (pos == len) {
                /* Trailing dot forbidden. */
                return false;
            }
        }
    }
    return (segments >= 3u);
}

static bool is_segment_id_valid(const char *id, size_t max_id_bytes)
{
    if (id == NULL || id[0] == '\0' || has_reserved_prefix(id)) {
        return false;
    }
    const size_t len = strlen(id);
    if (len > max_id_bytes) {
        return false;
    }
    for (size_t i = 0u; i < len; i++) {
        if (!is_lower_alnum_dash_under((unsigned char)id[i])) {
            return false;
        }
    }
    return true;
}

static bool is_local_id_valid(const char *id, size_t max_id_bytes)
{
    if (id == NULL || id[0] == '\0') {
        return false;
    }
    const size_t len = strlen(id);
    if (len > max_id_bytes) {
        return false;
    }
    for (size_t i = 0u; i < len; i++) {
        if (!is_alnum_dash_under((unsigned char)id[i])) {
            return false;
        }
    }
    return true;
}

static bool is_method_name_valid(const char *method, const char *ns, size_t max_id_bytes)
{
    if (method == NULL || method[0] == '\0' || has_reserved_prefix(method)) {
        return false;
    }
    const size_t mlen = strlen(method);
    const size_t nslen = strlen(ns);
    if (mlen > max_id_bytes || mlen <= nslen + 1u) {
        return false;
    }
    if (strncmp(method, ns, nslen) != 0 || method[nslen] != '.') {
        return false;
    }

    const char *suffix = method + nslen + 1u;
    const size_t slen = strlen(suffix);
    if (slen == 0u || suffix[0] == '.' || suffix[slen - 1u] == '.') {
        return false;
    }
    for (size_t i = 0u; i < slen; i++) {
        const unsigned char c = (unsigned char)suffix[i];
        if (c == '.') {
            if (i > 0u && suffix[i - 1u] == '.') {
                return false;
            }
            continue;
        }
        if (!is_alnum_dash_under(c)) {
            return false;
        }
    }
    return true;
}

static bool is_rfc1123_hostname_valid(const char *host)
{
    if (host == NULL) {
        return false;
    }
    const size_t len = strlen(host);
    if (len == 0u || len > 64u) {
        return false;
    }
    if (host[0] == '.' || host[0] == '-' || host[len - 1u] == '.' || host[len - 1u] == '-') {
        return false;
    }
    for (size_t i = 0u; i < len; i++) {
        const unsigned char c = (unsigned char)host[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.' && i > 0u && host[i - 1u] == '.') {
            return false;
        }
    }
    return true;
}

static bool is_pem_pair_valid(
    const uint8_t *pem,
    size_t len,
    bool required)
{
    if (pem == NULL) {
        return (!required && len == 0u);
    }
    if (len < 2u || pem[len - 1u] != '\0') {
        return false;
    }
    return true;
}

static bool is_bytes_pair_valid(const uint8_t *ptr, size_t len)
{
    return (ptr == NULL) == (len == 0u);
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
        lim->max_raw_bytes == 0u ||
        lim->max_error_message_bytes == 0u ||
        lim->max_value_version_bytes == 0u ||
        lim->max_struct_fields == 0u ||
        lim->max_array_items == 0u ||
        lim->max_value_arena_bytes == 0u ||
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

    /* Wire integer fields must fit in signed int32_t. */
    const uint64_t i32_max = (uint64_t)INT32_MAX;
    if ((uint64_t)lim->max_http_connections > i32_max ||
        (uint64_t)lim->max_websocket_connections > i32_max ||
        (uint64_t)lim->max_request_bytes > i32_max ||
        (uint64_t)lim->max_response_bytes > i32_max ||
        (uint64_t)lim->max_queued_parameter_bytes > i32_max ||
        (uint64_t)lim->max_id_bytes > i32_max ||
        (uint64_t)lim->max_string_bytes > i32_max ||
        (uint64_t)lim->max_raw_bytes > i32_max ||
        (uint64_t)lim->max_error_message_bytes > i32_max ||
        (uint64_t)lim->max_value_version_bytes > i32_max ||
        (uint64_t)lim->max_struct_fields > i32_max ||
        (uint64_t)lim->max_array_items > i32_max ||
        (uint64_t)lim->max_value_arena_bytes > i32_max ||
        (uint64_t)lim->max_schema_page_items > i32_max ||
        (uint64_t)lim->max_multi_path_items > i32_max ||
        (uint64_t)lim->max_queued_requests > i32_max ||
        (uint64_t)lim->max_queue_wait_ms > i32_max ||
        (uint64_t)lim->max_subscriptions_per_connection > i32_max ||
        (uint64_t)lim->max_subscriptions_per_instance > i32_max ||
        (uint64_t)lim->max_subscription_paths > i32_max ||
        (uint64_t)lim->max_updates_per_second_per_subscription > i32_max ||
        (uint64_t)lim->max_pending_notification_bytes_per_subscription > i32_max ||
        (uint64_t)lim->max_pending_notification_bytes_per_connection > i32_max ||
        (uint64_t)lim->max_pending_notification_bytes_per_instance > i32_max ||
        (uint64_t)lim->max_operations > i32_max ||
        (uint64_t)lim->operation_retention_ms > i32_max ||
        (uint64_t)lim->max_operation_duration_ms > i32_max ||
        (uint64_t)lim->max_concurrent_password_verifications > 2u ||
        (uint64_t)lim->max_queued_password_verifications > i32_max ||
        (uint64_t)lim->max_login_attempts_per_minute > i32_max ||
        (uint64_t)lim->login_failure_window_ms > i32_max ||
        (uint64_t)lim->max_login_delay_ms > i32_max ||
        (uint64_t)lim->max_sessions > i32_max ||
        (uint64_t)lim->max_clusters > i32_max ||
        (uint64_t)lim->max_attributes_per_cluster > i32_max ||
        (uint64_t)lim->max_commands_per_cluster > i32_max ||
        (uint64_t)lim->max_application_methods > i32_max ||
        (uint64_t)lim->max_capabilities > i32_max) {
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
    if ((((uint64_t)lim->max_raw_bytes + 2u) / 3u) * 4u > (uint64_t)lim->max_string_bytes) {
        return false;
    }

#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT || CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
    if (lim->max_string_bytes < 4096u || lim->max_request_bytes < 8192u) {
        return false;
    }
#endif

#ifdef ESP_PLATFORM
#ifdef CONFIG_LWIP_MAX_SOCKETS
    if ((uint64_t)lim->max_http_connections +
        (uint64_t)lim->max_websocket_connections + 5u > (uint64_t)CONFIG_LWIP_MAX_SOCKETS) {
        return false;
    }
#endif
#endif

    return true;
}

static bool tls_initial_identity_valid(const esp_cockpit_tls_config_t *tls)
{
    const bool has_cert = (tls->initial_cert_pem != NULL);
    const bool has_key = (tls->initial_key_pem != NULL);

    if (!has_cert && !has_key) {
        return (tls->initial_cert_pem_len == 0u && tls->initial_key_pem_len == 0u);
    }
    if (has_cert != has_key) {
        return false;
    }
    return is_pem_pair_valid(tls->initial_cert_pem, tls->initial_cert_pem_len, true) &&
           is_pem_pair_valid(tls->initial_key_pem, tls->initial_key_pem_len, true);
}

typedef enum {
    DESC_KIND_ATTR = 0,
    DESC_KIND_ARG = 1,
    DESC_KIND_RESULT = 2,
    DESC_KIND_FIELD = 3,
    DESC_KIND_ELEMENT = 4,
} desc_kind_t;

static bool is_valid_optional_label(const char *lbl, size_t max_string_bytes)
{
    if (lbl == NULL) {
        return true;
    }
    const size_t len = strlen(lbl);
    return (len > 0u && len <= max_string_bytes);
}

static bool param_desc_valid(
    const esp_cockpit_parameter_descriptor_t *d,
    desc_kind_t kind,
    uint32_t depth,
    const esp_cockpit_limits_config_t *lim)
{
    if (d == NULL) {
        return false;
    }

    if (kind == DESC_KIND_ATTR) {
        if (!is_local_id_valid(d->id, lim->max_id_bytes)) {
            return false;
        }
        if (d->access == 0u ||
            (d->access & ~(ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE)) != 0u) {
            return false;
        }
        if (!d->required || d->type == ESP_COCKPIT_VALUE_NULL) {
            return false;
        }
    } else if (kind == DESC_KIND_ARG || kind == DESC_KIND_FIELD) {
        if (!is_local_id_valid(d->id, lim->max_id_bytes)) {
            return false;
        }
        if (d->access != 0u || d->type == ESP_COCKPIT_VALUE_NULL) {
            return false;
        }
    } else if (kind == DESC_KIND_ELEMENT) {
        if (d->id != NULL || d->access != 0u || !d->required || d->type == ESP_COCKPIT_VALUE_NULL) {
            return false;
        }
    } else {
        if (d->access != 0u || !d->required) {
            return false;
        }
        if (d->type == ESP_COCKPIT_VALUE_NULL) {
            if (!d->nullable || d->has_default || d->has_minimum || d->has_maximum ||
                d->int32_step != 0 || d->number_step != 0.0 || d->has_precision ||
                d->int64_step != 0 || d->uint64_step != 0u ||
                d->max_bytes != 0u || d->enum_values != NULL || d->enum_value_count != 0u ||
                d->enum_labels != NULL || d->enum_label_count != 0u ||
                d->bitmap_width != 0u || d->bitmap_valid_mask != 0u ||
                d->bitmap_bits != NULL || d->bitmap_bit_count != 0u ||
                d->fields != NULL || d->field_count != 0u ||
                d->element != NULL || d->min_items != 0u || d->max_items != 0u) {
                return false;
            }
            return true;
        }
    }

    if (d->type != ESP_COCKPIT_VALUE_BOOL &&
        d->type != ESP_COCKPIT_VALUE_INT32 &&
        d->type != ESP_COCKPIT_VALUE_DOUBLE &&
        d->type != ESP_COCKPIT_VALUE_STRING &&
        d->type != ESP_COCKPIT_VALUE_INT64 &&
        d->type != ESP_COCKPIT_VALUE_UINT64 &&
        d->type != ESP_COCKPIT_VALUE_BITMAP &&
        d->type != ESP_COCKPIT_VALUE_RAW &&
        d->type != ESP_COCKPIT_VALUE_STRUCT &&
        d->type != ESP_COCKPIT_VALUE_ARRAY) {
        return false;
    }

    /* Check unused type-specific fields are zeroed. */
    if (d->type != ESP_COCKPIT_VALUE_INT32 && d->int32_step != 0) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_DOUBLE && (d->number_step != 0.0 || d->has_precision || d->number_precision != 0u)) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_INT64 && d->int64_step != 0) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_UINT64 && d->uint64_step != 0u) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_BITMAP &&
        (d->bitmap_width != 0u || d->bitmap_valid_mask != 0u ||
         d->bitmap_bits != NULL || d->bitmap_bit_count != 0u)) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_STRUCT && (d->fields != NULL || d->field_count != 0u)) {
        return false;
    }
    if (d->type != ESP_COCKPIT_VALUE_ARRAY &&
        (d->element != NULL || d->min_items != 0u || d->max_items != 0u)) {
        return false;
    }

    /* Numeric range, step, and precision checks. */
    if (d->has_minimum || d->has_maximum) {
        if (d->type == ESP_COCKPIT_VALUE_INT32) {
            if (d->has_minimum && d->has_maximum && d->int32_min > d->int32_max) {
                return false;
            }
        } else if (d->type == ESP_COCKPIT_VALUE_DOUBLE) {
            if (d->has_minimum && !isfinite(d->number_min)) {
                return false;
            }
            if (d->has_maximum && !isfinite(d->number_max)) {
                return false;
            }
            if (d->has_minimum && d->has_maximum && d->number_min > d->number_max) {
                return false;
            }
        } else if (d->type == ESP_COCKPIT_VALUE_INT64) {
            if (d->has_minimum && d->has_maximum && d->int64_min > d->int64_max) {
                return false;
            }
        } else if (d->type == ESP_COCKPIT_VALUE_UINT64) {
            if (d->has_minimum && d->has_maximum && d->uint64_min > d->uint64_max) {
                return false;
            }
        } else {
            return false;
        }
    }

    if (d->type == ESP_COCKPIT_VALUE_INT32) {
        if (d->int32_step < 0) {
            return false;
        }
        if (d->int32_step > 0 && d->has_minimum && d->has_maximum) {
            const int64_t span = (int64_t)d->int32_max - (int64_t)d->int32_min;
            if ((span % (int64_t)d->int32_step) != 0) {
                return false;
            }
        }
    } else if (d->type == ESP_COCKPIT_VALUE_DOUBLE) {
        if (!isfinite(d->number_step) || d->number_step < 0.0) {
            return false;
        }
        if (d->has_precision && d->number_precision > 6u) {
            return false;
        }
    } else if (d->type == ESP_COCKPIT_VALUE_INT64) {
        if (d->int64_step < 0) {
            return false;
        }
        if (d->int64_step > 0 && d->has_minimum && d->has_maximum) {
            const uint64_t span = (uint64_t)d->int64_max - (uint64_t)d->int64_min;
            if ((span % (uint64_t)d->int64_step) != 0u) {
                return false;
            }
        }
    } else if (d->type == ESP_COCKPIT_VALUE_UINT64) {
        if (d->uint64_step > 0u && d->has_minimum && d->has_maximum) {
            const uint64_t span = d->uint64_max - d->uint64_min;
            if ((span % d->uint64_step) != 0u) {
                return false;
            }
        }
    }

    if (d->enum_values != NULL || d->enum_value_count != 0u ||
        d->enum_labels != NULL || d->enum_label_count != 0u) {
        if (d->type != ESP_COCKPIT_VALUE_STRING) {
            return false;
        }
        if (d->enum_values == NULL || d->enum_value_count == 0u) {
            return false;
        }
        if (d->max_bytes != 0u) {
            return false;
        }
        if (d->enum_labels == NULL && d->enum_label_count != 0u) {
            return false;
        }
        if (d->enum_labels != NULL && d->enum_label_count != d->enum_value_count) {
            return false;
        }
        for (size_t i = 0u; i < d->enum_value_count; i++) {
            const char *ev = d->enum_values[i];
            if (ev == NULL || ev[0] == '\0' || strlen(ev) > lim->max_string_bytes) {
                return false;
            }
            for (size_t j = 0u; j < i; j++) {
                if (strcmp(ev, d->enum_values[j]) == 0) {
                    return false;
                }
            }
            if (d->enum_labels != NULL) {
                if (d->enum_labels[i] == NULL || d->enum_labels[i][0] == '\0') {
                    return false;
                }
            }
        }
    } else if (d->max_bytes != 0u) {
        if (d->type == ESP_COCKPIT_VALUE_STRING) {
            if (d->max_bytes > lim->max_string_bytes) {
                return false;
            }
        } else if (d->type == ESP_COCKPIT_VALUE_RAW) {
            if (d->max_bytes > lim->max_raw_bytes) {
                return false;
            }
        } else {
            return false;
        }
    }

    if (d->type == ESP_COCKPIT_VALUE_BITMAP) {
        if (d->bitmap_width == 0u || d->bitmap_width > 64u || d->bitmap_valid_mask == 0u) {
            return false;
        }
        if (d->bitmap_width < 64u && (d->bitmap_valid_mask >> d->bitmap_width) != 0u) {
            return false;
        }
        if (d->bitmap_bits == NULL || d->bitmap_bit_count == 0u) {
            return false;
        }
        uint64_t declared_mask = 0u;
        for (size_t i = 0u; i < d->bitmap_bit_count; i++) {
            const esp_cockpit_bitmap_bit_descriptor_t *bd = &d->bitmap_bits[i];
            if (bd->bit >= d->bitmap_width) {
                return false;
            }
            if (i > 0u && bd->bit <= d->bitmap_bits[i - 1u].bit) {
                return false;
            }
            if (!is_local_id_valid(bd->id, lim->max_id_bytes)) {
                return false;
            }
            if (!is_valid_optional_label(bd->label, lim->max_string_bytes)) {
                return false;
            }
            for (size_t j = 0u; j < i; j++) {
                if (strcmp(bd->id, d->bitmap_bits[j].id) == 0) {
                    return false;
                }
            }
            declared_mask |= (1ULL << bd->bit);
        }
        if (declared_mask != d->bitmap_valid_mask) {
            return false;
        }
    }

    if (d->type == ESP_COCKPIT_VALUE_STRUCT) {
        if (depth >= 2u || d->has_default) {
            return false;
        }
        if (d->fields == NULL || d->field_count == 0u || d->field_count > lim->max_struct_fields) {
            return false;
        }
        for (size_t i = 0u; i < d->field_count; i++) {
            if (!param_desc_valid(&d->fields[i], DESC_KIND_FIELD, depth + 1u, lim)) {
                return false;
            }
            for (size_t j = 0u; j < i; j++) {
                if (strcmp(d->fields[i].id, d->fields[j].id) == 0) {
                    return false;
                }
            }
        }
    } else if (d->type == ESP_COCKPIT_VALUE_ARRAY) {
        if (depth >= 2u || d->has_default) {
            return false;
        }
        if (d->element == NULL || d->element->type == ESP_COCKPIT_VALUE_ARRAY) {
            return false;
        }
        if (d->max_items == 0u || d->max_items > lim->max_array_items ||
            d->min_items > d->max_items) {
            return false;
        }
        if (!param_desc_valid(d->element, DESC_KIND_ELEMENT, depth + 1u, lim)) {
            return false;
        }
    }

    if (d->has_default) {
        if (!cockpit_validate_value_for_desc(
                d, &d->default_value, lim->max_string_bytes, lim->max_raw_bytes)) {
            return false;
        }
    }

    return true;
}

const esp_cockpit_cluster_descriptor_t *cockpit_find_cluster(
    const esp_cockpit_app_descriptor_t *app,
    const char *endpoint_id,
    size_t endpoint_id_len,
    const char *cluster_id,
    size_t cluster_id_len)
{
    if (app == NULL || endpoint_id == NULL || cluster_id == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < app->cluster_count; i++) {
        const char *eid = app->clusters[i].endpoint_id;
        const char *cid = app->clusters[i].cluster_id;
        if (strlen(eid) == endpoint_id_len && memcmp(eid, endpoint_id, endpoint_id_len) == 0 &&
            strlen(cid) == cluster_id_len && memcmp(cid, cluster_id, cluster_id_len) == 0) {
            return &app->clusters[i];
        }
    }
    return NULL;
}

const char *cockpit_get_effective_endpoint_label(
    const esp_cockpit_app_descriptor_t *app,
    const char *endpoint_id)
{
    if (app == NULL || endpoint_id == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < app->cluster_count; i++) {
        if (strcmp(app->clusters[i].endpoint_id, endpoint_id) == 0 &&
            app->clusters[i].endpoint_label != NULL) {
            return app->clusters[i].endpoint_label;
        }
    }
    return NULL;
}

const esp_cockpit_attribute_descriptor_t *cockpit_find_attribute(
    const esp_cockpit_cluster_descriptor_t *cluster,
    const char *id,
    size_t len)
{
    if (cluster == NULL || id == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < cluster->attribute_count; i++) {
        const char *aid = cluster->attributes[i].id;
        if (strlen(aid) == len && memcmp(aid, id, len) == 0) {
            return &cluster->attributes[i];
        }
    }
    return NULL;
}

const esp_cockpit_command_descriptor_t *cockpit_find_command(
    const esp_cockpit_cluster_descriptor_t *cluster,
    const char *id,
    size_t len)
{
    if (cluster == NULL || id == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < cluster->command_count; i++) {
        const char *cid = cluster->commands[i].id;
        if (strlen(cid) == len && memcmp(cid, id, len) == 0) {
            return &cluster->commands[i];
        }
    }
    return NULL;
}

const esp_cockpit_method_descriptor_t *cockpit_find_method(
    const esp_cockpit_app_descriptor_t *app,
    const char *name,
    size_t len)
{
    if (app == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < app->method_count; i++) {
        const char *m = app->methods[i].method;
        if (strlen(m) == len && memcmp(m, name, len) == 0) {
            return &app->methods[i];
        }
    }
    return NULL;
}

static bool args_array_valid(
    const esp_cockpit_parameter_descriptor_t *args,
    size_t arg_count,
    const esp_cockpit_limits_config_t *lim)
{
    if (args == NULL && arg_count > 0u) {
        return false;
    }
    for (size_t i = 0u; i < arg_count; i++) {
        if (!param_desc_valid(&args[i], DESC_KIND_ARG, 0u, lim)) {
            return false;
        }
        for (size_t j = 0u; j < i; j++) {
            if (strcmp(args[i].id, args[j].id) == 0) {
                return false;
            }
        }
    }
    return true;
}

static bool app_descriptor_valid(
    const esp_cockpit_app_descriptor_t *app,
    const esp_cockpit_limits_config_t *lim)
{
    if (app == NULL || !is_namespace_valid(app->namespace_id, lim->max_id_bytes)) {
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
    if (app->cluster_count > lim->max_clusters ||
        app->method_count > lim->max_application_methods ||
        app->capability_count > lim->max_capabilities) {
        return false;
    }

    for (size_t i = 0u; i < app->cluster_count; i++) {
        const esp_cockpit_cluster_descriptor_t *cl = &app->clusters[i];
        if (!is_segment_id_valid(cl->endpoint_id, lim->max_id_bytes) ||
            !is_segment_id_valid(cl->cluster_id, lim->max_id_bytes)) {
            return false;
        }
        if (!is_valid_optional_label(cl->endpoint_label, lim->max_string_bytes) ||
            !is_valid_optional_label(cl->cluster_label, lim->max_string_bytes)) {
            return false;
        }
        if ((uint64_t)cl->schema_version > (uint64_t)INT32_MAX) {
            return false;
        }
        for (size_t j = 0u; j < i; j++) {
            const esp_cockpit_cluster_descriptor_t *prev = &app->clusters[j];
            if (strcmp(cl->endpoint_id, prev->endpoint_id) == 0) {
                if (strcmp(cl->cluster_id, prev->cluster_id) == 0) {
                    return false;
                }
                if (cl->endpoint_label != NULL && prev->endpoint_label != NULL &&
                    strcmp(cl->endpoint_label, prev->endpoint_label) != 0) {
                    return false;
                }
            }
        }
        if ((cl->attributes == NULL && cl->attribute_count > 0u) ||
            (cl->commands == NULL && cl->command_count > 0u)) {
            return false;
        }
        if (cl->attribute_count > lim->max_attributes_per_cluster ||
            cl->command_count > lim->max_commands_per_cluster) {
            return false;
        }
        if (cl->attribute_count > 0u && cl->read == NULL) {
            return false;
        }

        bool any_writable = false;
        for (size_t a = 0u; a < cl->attribute_count; a++) {
            const esp_cockpit_attribute_descriptor_t *ad = &cl->attributes[a];
            if (!param_desc_valid(ad, DESC_KIND_ATTR, 0u, lim)) {
                return false;
            }
            for (size_t b = 0u; b < a; b++) {
                if (strcmp(ad->id, cl->attributes[b].id) == 0) {
                    return false;
                }
            }
            if ((ad->access & ESP_COCKPIT_ACCESS_WRITE) != 0u) {
                any_writable = true;
            }
        }
        if (any_writable && cl->write == NULL) {
            return false;
        }

        for (size_t c = 0u; c < cl->command_count; c++) {
            const esp_cockpit_command_descriptor_t *cmd = &cl->commands[c];
            if (!is_local_id_valid(cmd->id, lim->max_id_bytes) || cmd->invoke == NULL) {
                return false;
            }
            for (size_t d = 0u; d < c; d++) {
                if (strcmp(cmd->id, cl->commands[d].id) == 0) {
                    return false;
                }
            }
            if (!args_array_valid(cmd->arguments, cmd->argument_count, lim)) {
                return false;
            }
            if (!param_desc_valid(&cmd->result, DESC_KIND_RESULT, 0u, lim)) {
                return false;
            }
        }
    }

    for (size_t i = 0u; i < app->method_count; i++) {
        const esp_cockpit_method_descriptor_t *m = &app->methods[i];
        if (!is_method_name_valid(m->method, app->namespace_id, lim->max_id_bytes) ||
            m->invoke == NULL || m->endpoint_id == NULL || m->cluster_id == NULL) {
            return false;
        }
        if (cockpit_find_cluster(
                app,
                m->endpoint_id, strlen(m->endpoint_id),
                m->cluster_id, strlen(m->cluster_id)) == NULL) {
            return false;
        }
        for (size_t j = 0u; j < i; j++) {
            if (strcmp(m->method, app->methods[j].method) == 0) {
                return false;
            }
        }
        if (!args_array_valid(m->arguments, m->argument_count, lim)) {
            return false;
        }
        if (!param_desc_valid(&m->result, DESC_KIND_RESULT, 0u, lim)) {
            return false;
        }
    }

    for (size_t i = 0u; i < app->capability_count; i++) {
        const char *cap = app->capabilities[i];
        if (cap == NULL || cap[0] == '\0' || strlen(cap) > lim->max_id_bytes ||
            has_reserved_prefix(cap)) {
            return false;
        }
        for (size_t j = 0u; j < i; j++) {
            if (strcmp(cap, app->capabilities[j]) == 0) {
                return false;
            }
        }
    }

    return true;
}

static bool config_fields_valid(const esp_cockpit_config_t *config)
{
    if (config->http.https_port == 0u ||
        config->http.ws_ping_interval_ms == 0u ||
        config->http.ws_pong_timeout_ms == 0u) {
        return false;
    }
    if (config->frontend.max_uncompressed_bytes == 0u) {
        return false;
    }
    if (!is_bytes_pair_valid(config->frontend.app_embedded_gz, config->frontend.app_embedded_gz_len)) {
        return false;
    }
    if (!is_pem_pair_valid(
            config->frontend.bundle_pubkey_pem,
            config->frontend.bundle_pubkey_pem_len,
            false)) {
        return false;
    }
    if (!is_rfc1123_hostname_valid(config->tls.device_hostname)) {
        return false;
    }
    if (config->tls.storage_namespace == NULL) {
        return false;
    }
    const size_t ns_len = strlen(config->tls.storage_namespace);
    if (ns_len == 0u || ns_len > 15u) {
        return false;
    }
    if (config->tls.storage_partition != NULL) {
        const size_t part_len = strlen(config->tls.storage_partition);
        if (part_len == 0u || part_len > 16u) {
            return false;
        }
    }
    if (!tls_initial_identity_valid(&config->tls)) {
        return false;
    }
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT || CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
    if (!is_pem_pair_valid(config->tls.ca_bundle_pem, config->tls.ca_bundle_pem_len, true)) {
        return false;
    }
#else
    if (!is_pem_pair_valid(config->tls.ca_bundle_pem, config->tls.ca_bundle_pem_len, false)) {
        return false;
    }
#endif
    return true;
}

static void destroy_instance(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return;
    }
    cockpit_op_stop_reset_all(inst);
    cockpit_sub_deinit(inst);
    cockpit_free(inst->ops);
    cockpit_session_mgr_deinit(&inst->session_mgr);

    cockpit_free(inst->json_scan);
    cockpit_free(inst->read_str_buf);
    cockpit_free(inst->read_raw_buf);
    cockpit_free(inst->ver_buf);
    cockpit_free(inst->err_buf);
    cockpit_arena_deinit(&inst->value_arena);

    if (inst->owned_initial_key != NULL) {
        cockpit_zeroize(inst->owned_initial_key, inst->cfg.tls.initial_key_pem_len);
    }
    if (inst->owned_softap_password != NULL) {
        cockpit_zeroize(inst->owned_softap_password, strlen(inst->owned_softap_password));
    }
    cockpit_free(inst->owned_softap_prefix);
    cockpit_free(inst->owned_softap_password);
    cockpit_free(inst->owned_bind_if_key);
    cockpit_free(inst->owned_hostname);
    cockpit_free(inst->owned_initial_cert);
    cockpit_free(inst->owned_initial_key);
    cockpit_free(inst->owned_ca_bundle);
    cockpit_free(inst->owned_storage_partition);
    cockpit_free(inst->owned_storage_namespace);
    cockpit_free(inst->owned_fs_bundle_path);
    cockpit_free(inst->owned_bundle_pubkey);

    cockpit_mutex_destroy(&inst->nvs_audit_lock);
    cockpit_mutex_destroy(&inst->rpc_queue_lock);
    cockpit_mutex_destroy(&inst->op_lock);
    cockpit_mutex_destroy(&inst->sub_lock);
    cockpit_mutex_destroy(&inst->session_lock);
    cockpit_mutex_destroy(&inst->state_lock);
    cockpit_free(inst);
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
    if (!config_fields_valid(config)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!app_descriptor_valid(app, &config->limits)) {
        return ESP_ERR_INVALID_ARG;
    }

    bool reserved_wifi = false;
    if (config->mode == ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI) {
        quota_lock();
        if (s_managed_wifi_reserved) {
            quota_unlock();
            return ESP_ERR_INVALID_STATE;
        }
        s_managed_wifi_reserved = true;
        reserved_wifi = true;
        quota_unlock();
    }

    esp_cockpit_handle_t inst = (esp_cockpit_handle_t)cockpit_calloc_psram_preferred(1u, sizeof(*inst));
    if (inst == NULL) {
        goto oom;
    }

    if (cockpit_mutex_init(&inst->state_lock) != ESP_OK ||
        cockpit_mutex_init(&inst->session_lock) != ESP_OK ||
        cockpit_mutex_init(&inst->sub_lock) != ESP_OK ||
        cockpit_mutex_init(&inst->op_lock) != ESP_OK ||
        cockpit_mutex_init(&inst->rpc_queue_lock) != ESP_OK ||
        cockpit_mutex_init(&inst->nvs_audit_lock) != ESP_OK) {
        goto oom;
    }

    inst->cfg = *config;
    inst->app = app;
    inst->state = ESP_COCKPIT_STATE_CREATED;
    inst->cred_gen = 1u;
    inst->next_conn_gen = 1u;
    inst->next_op_gen = 1u;

    /* Deep-copy nested config strings/buffers (app_embedded_gz remains borrowed zero-copy). */
    if (config->mode == ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI) {
        if (config->network.managed_wifi.softap_ssid_prefix != NULL) {
            inst->owned_softap_prefix = cockpit_strdup(config->network.managed_wifi.softap_ssid_prefix);
            if (inst->owned_softap_prefix == NULL) {
                goto oom;
            }
            inst->cfg.network.managed_wifi.softap_ssid_prefix = inst->owned_softap_prefix;
        }
        if (config->network.managed_wifi.softap_password != NULL) {
            inst->owned_softap_password = cockpit_strdup(config->network.managed_wifi.softap_password);
            if (inst->owned_softap_password == NULL) {
                goto oom;
            }
            inst->cfg.network.managed_wifi.softap_password = inst->owned_softap_password;
        }
    } else if (config->network.external.bind_if_key != NULL) {
        inst->owned_bind_if_key = cockpit_strdup(config->network.external.bind_if_key);
        if (inst->owned_bind_if_key == NULL) {
            goto oom;
        }
        inst->cfg.network.external.bind_if_key = inst->owned_bind_if_key;
    }

    inst->owned_hostname = cockpit_strdup(config->tls.device_hostname);
    inst->owned_storage_namespace = cockpit_strdup(config->tls.storage_namespace);
    if (inst->owned_hostname == NULL || inst->owned_storage_namespace == NULL) {
        goto oom;
    }
    inst->cfg.tls.device_hostname = inst->owned_hostname;
    inst->cfg.tls.storage_namespace = inst->owned_storage_namespace;

    if (config->tls.storage_partition != NULL) {
        inst->owned_storage_partition = cockpit_strdup(config->tls.storage_partition);
        if (inst->owned_storage_partition == NULL) {
            goto oom;
        }
        inst->cfg.tls.storage_partition = inst->owned_storage_partition;
    }
    if (config->tls.initial_cert_pem != NULL) {
        inst->owned_initial_cert = cockpit_memdup(config->tls.initial_cert_pem, config->tls.initial_cert_pem_len);
        inst->owned_initial_key = cockpit_memdup(config->tls.initial_key_pem, config->tls.initial_key_pem_len);
        if (inst->owned_initial_cert == NULL || inst->owned_initial_key == NULL) {
            goto oom;
        }
        inst->cfg.tls.initial_cert_pem = inst->owned_initial_cert;
        inst->cfg.tls.initial_key_pem = inst->owned_initial_key;
        inst->identity_usable = true;
    } else {
        inst->identity_usable = false;
        inst->https_locked = true;
    }
    if (config->tls.ca_bundle_pem != NULL) {
        inst->owned_ca_bundle = cockpit_memdup(config->tls.ca_bundle_pem, config->tls.ca_bundle_pem_len);
        if (inst->owned_ca_bundle == NULL) {
            goto oom;
        }
        inst->cfg.tls.ca_bundle_pem = inst->owned_ca_bundle;
    }
    if (config->frontend.fs_bundle_path != NULL) {
        inst->owned_fs_bundle_path = cockpit_strdup(config->frontend.fs_bundle_path);
        if (inst->owned_fs_bundle_path == NULL) {
            goto oom;
        }
        inst->cfg.frontend.fs_bundle_path = inst->owned_fs_bundle_path;
    }
    if (config->frontend.bundle_pubkey_pem != NULL) {
        inst->owned_bundle_pubkey = cockpit_memdup(config->frontend.bundle_pubkey_pem, config->frontend.bundle_pubkey_pem_len);
        if (inst->owned_bundle_pubkey == NULL) {
            goto oom;
        }
        inst->cfg.frontend.bundle_pubkey_pem = inst->owned_bundle_pubkey;
    }

    inst->ops = (cockpit_op_slot_t *)cockpit_calloc_psram_preferred(
        config->limits.max_operations, sizeof(cockpit_op_slot_t));
    inst->json_scan = (cockpit_json_scan_ctx_t *)cockpit_calloc_psram_preferred(
        1u, sizeof(cockpit_json_scan_ctx_t));
    inst->read_str_buf = (char *)cockpit_calloc_psram_preferred(config->limits.max_string_bytes + 1u, 1u);
    inst->read_raw_buf = (uint8_t *)cockpit_calloc_psram_preferred(config->limits.max_raw_bytes, 1u);
    inst->ver_buf = (char *)cockpit_calloc_psram_preferred(config->limits.max_value_version_bytes + 1u, 1u);
    inst->err_buf = (char *)cockpit_calloc_psram_preferred(config->limits.max_error_message_bytes + 1u, 1u);
    if (inst->ops == NULL || inst->json_scan == NULL ||
        inst->read_str_buf == NULL || inst->read_raw_buf == NULL ||
        inst->ver_buf == NULL || inst->err_buf == NULL) {
        goto oom;
    }
    if (cockpit_arena_init(&inst->value_arena, config->limits.max_value_arena_bytes) != ESP_OK) {
        goto oom;
    }

    if (cockpit_sub_init(inst) != ESP_OK) {
        goto oom;
    }

    if (cockpit_session_mgr_init(
            &inst->session_mgr,
            config->limits.max_sessions,
            config->limits.max_login_attempts_per_minute,
            config->limits.login_failure_window_ms,
            config->limits.max_login_delay_ms) != ESP_OK) {
        goto oom;
    }

    cockpit_webui_refresh_embedded_meta(inst);

    *out_handle = inst;
    return ESP_OK;

oom:
    destroy_instance(inst);
    if (reserved_wifi) {
        quota_lock();
        s_managed_wifi_reserved = false;
        quota_unlock();
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_cockpit_start(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return cockpit_transport_start(handle);
}

esp_err_t esp_cockpit_stop(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return cockpit_transport_stop(handle);
}

esp_err_t esp_cockpit_del(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cockpit_transport_is_internal_task(handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    cockpit_mutex_lock(&handle->state_lock);
    const esp_cockpit_state_t st = handle->state;
    const bool starting = handle->starting;
    const bool transport_active = (handle->transport != NULL);
    const bool release_wifi = (handle->cfg.mode == ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI);
    cockpit_mutex_unlock(&handle->state_lock);

    if ((st != ESP_COCKPIT_STATE_CREATED && st != ESP_COCKPIT_STATE_STOPPED) ||
        starting || transport_active) {
        return ESP_ERR_INVALID_STATE;
    }

    destroy_instance(handle);
    if (release_wifi) {
        quota_lock();
        s_managed_wifi_reserved = false;
        quota_unlock();
    }
    return ESP_OK;
}

esp_err_t esp_cockpit_register_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler,
    void *user_ctx)
{
    if (handle == NULL || handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    int free_idx = -1;
    for (size_t i = 0u; i < COCKPIT_MAX_EVENT_HANDLERS; i++) {
        if (handle->event_handlers[i].handler == handler) {
            cockpit_mutex_unlock(&handle->state_lock);
            return ESP_ERR_INVALID_STATE;
        }
        if (handle->event_handlers[i].handler == NULL && free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx < 0) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_NO_MEM;
    }
    handle->event_handlers[free_idx].handler = handler;
    handle->event_handlers[free_idx].user_ctx = user_ctx;
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_unregister_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler)
{
    if (handle == NULL || handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0u; i < COCKPIT_MAX_EVENT_HANDLERS; i++) {
        if (handle->event_handlers[i].handler == handler) {
            handle->event_handlers[i].handler = NULL;
            handle->event_handlers[i].user_ctx = NULL;
            cockpit_mutex_unlock(&handle->state_lock);
            return ESP_OK;
        }
    }
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_ERR_NOT_FOUND;
}

esp_err_t esp_cockpit_set_external_network_ready(
    esp_cockpit_handle_t handle,
    bool ready)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    if (handle->cfg.mode != ESP_COCKPIT_NETWORK_MODE_EXTERNAL ||
        handle->state == ESP_COCKPIT_STATE_STOPPING) {
        cockpit_mutex_unlock(&handle->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    handle->network_ready = ready;
    cockpit_mutex_unlock(&handle->state_lock);
    cockpit_transport_notify_network_ready(handle, ready);
    return ESP_OK;
}

esp_err_t esp_cockpit_get_state(
    esp_cockpit_handle_t handle,
    esp_cockpit_state_t *out_state)
{
    if (handle == NULL || out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    *out_state = handle->state;
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_get_refresh_fault(
    esp_cockpit_handle_t handle,
    esp_cockpit_refresh_fault_info_t *out_fault)
{
    if (handle == NULL || out_fault == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->sub_lock);
    *out_fault = handle->refresh_fault;
    cockpit_mutex_unlock(&handle->sub_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_get_security_status(
    esp_cockpit_handle_t handle,
    esp_cockpit_security_status_t *out_status)
{
    if (handle == NULL || out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    out_status->admin_initialized = handle->admin_initialized;
    out_status->init_window_open = handle->init_window_open;
    out_status->recovery_window_open = handle->recovery_window_open;
    out_status->https_locked = handle->https_locked;
    out_status->identity_usable = handle->identity_usable;
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}

esp_err_t cockpit_maint_acquire_internal(esp_cockpit_handle_t inst, cockpit_maint_owner_t owner)
{
    if (inst == NULL || owner == COCKPIT_MAINT_OWNER_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->state == ESP_COCKPIT_STATE_STOPPING || inst->maint_owner != COCKPIT_MAINT_OWNER_NONE) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    inst->maint_owner = owner;
    cockpit_mutex_unlock(&inst->state_lock);
    return ESP_OK;
}

esp_err_t cockpit_maint_release_internal(esp_cockpit_handle_t inst, cockpit_maint_owner_t owner)
{
    if (inst == NULL || owner == COCKPIT_MAINT_OWNER_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->maint_owner != owner) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    inst->maint_owner = COCKPIT_MAINT_OWNER_NONE;
    cockpit_mutex_unlock(&inst->state_lock);
    return ESP_OK;
}

esp_err_t cockpit_maint_transfer_internal(
    esp_cockpit_handle_t inst,
    cockpit_maint_owner_t from_owner,
    cockpit_maint_owner_t to_owner)
{
    if (inst == NULL || from_owner == COCKPIT_MAINT_OWNER_NONE || to_owner == COCKPIT_MAINT_OWNER_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->state == ESP_COCKPIT_STATE_STOPPING || inst->maint_owner != from_owner) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    inst->maint_owner = to_owner;
    cockpit_mutex_unlock(&inst->state_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_maintenance_lock_acquire(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return cockpit_maint_acquire_internal(handle, COCKPIT_MAINT_OWNER_HOST);
}

esp_err_t esp_cockpit_maintenance_lock_release(esp_cockpit_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_HOST);
}

#ifndef ESP_PLATFORM
esp_err_t esp_cockpit_host_set_store_ops(esp_cockpit_handle_t handle, const cockpit_store_ops_t *ops)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->nvs_audit_lock);
    if (ops == NULL) {
        memset(&handle->store, 0, sizeof(handle->store));
        handle->has_store = false;
    } else {
        handle->store = *ops;
        handle->has_store = true;
    }
    cockpit_mutex_unlock(&handle->nvs_audit_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_host_set_state(esp_cockpit_handle_t handle, esp_cockpit_state_t state)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    handle->state = state;
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}

esp_err_t esp_cockpit_host_set_security_flags(
    esp_cockpit_handle_t handle,
    bool admin_initialized,
    bool init_window_open,
    bool identity_usable,
    bool https_locked)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&handle->state_lock);
    handle->admin_initialized = admin_initialized;
    handle->init_window_open = init_window_open;
    handle->identity_usable = identity_usable;
    handle->https_locked = https_locked;
    cockpit_mutex_unlock(&handle->state_lock);
    return ESP_OK;
}
#endif
