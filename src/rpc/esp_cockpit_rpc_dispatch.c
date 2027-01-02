#include "rpc/esp_cockpit_rpc_dispatch.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_cockpit_internal.h"
#include "security/esp_cockpit_ecwp.h"
#include "security/esp_cockpit_pki.h"

static bool str_eq_ci(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

bool cockpit_rpc_origin_matches(
    const char *origin_hdr,
    const char *device_hostname,
    uint16_t https_port)
{
    if (origin_hdr == NULL || device_hostname == NULL || device_hostname[0] == '\0') {
        return false;
    }
    char expected[96];
    int elen = 0;
    if (https_port == 443u) {
        elen = snprintf(expected, sizeof(expected), "https://%s", device_hostname);
    } else {
        elen = snprintf(expected, sizeof(expected), "https://%s:%u", device_hostname, (unsigned)https_port);
    }
    if (elen <= 0 || (size_t)elen >= sizeof(expected)) {
        return false;
    }
    const size_t olen = strlen(origin_hdr);
    return (olen == (size_t)elen && str_eq_ci(origin_hdr, expected, olen));
}

bool cockpit_rpc_content_type_is_json(const char *ct)
{
    if (ct == NULL) {
        return false;
    }
    while (*ct == ' ' || *ct == '\t') {
        ct++;
    }
    const char *semi = strchr(ct, ';');
    const char *type_end = (semi != NULL) ? semi : (ct + strlen(ct));
    while (type_end > ct && (type_end[-1] == ' ' || type_end[-1] == '\t')) {
        type_end--;
    }
    const size_t tlen = (size_t)(type_end - ct);
    if (tlen != 16u || !str_eq_ci(ct, "application/json", 16u)) {
        return false;
    }
    if (semi == NULL) {
        return true;
    }
    const char *p = semi + 1;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    const size_t plen = strlen(p);
    const char *pend = p + plen;
    while (pend > p && (pend[-1] == ' ' || pend[-1] == '\t')) {
        pend--;
    }
    const size_t trimmed_len = (size_t)(pend - p);
    return (trimmed_len == 13u && str_eq_ci(p, "charset=utf-8", 13u));
}

bool cockpit_rpc_is_public_method(const char *method)
{
    if (method == NULL) {
        return false;
    }
    return (strcmp(method, "esp_cockpit.auth.status") == 0 ||
            strcmp(method, "esp_cockpit.auth.initialize") == 0 ||
            strcmp(method, "esp_cockpit.auth.login") == 0);
}

bool cockpit_rpc_is_csrf_exempt_readonly_method(const char *method)
{
    if (method == NULL) {
        return false;
    }
    return (strcmp(method, "esp_cockpit.auth.session.get") == 0 ||
            strcmp(method, "esp_cockpit.capabilities.get") == 0 ||
            strcmp(method, "esp_cockpit.schema.list") == 0 ||
            strcmp(method, "esp_cockpit.read") == 0 ||
            strcmp(method, "esp_cockpit.operation.get") == 0
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
            || strcmp(method, "esp_cockpit.cert.info.get") == 0
#endif
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
            || strcmp(method, "esp_cockpit.audit.list") == 0
#endif
            );
}

static void zeroize_json_string_field(const cJSON *obj, const char *key)
{
    if (!cJSON_IsObject(obj) || key == NULL) {
        return;
    }
    const cJSON *node = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(node) && node->valuestring != NULL) {
        cockpit_zeroize(node->valuestring, strlen(node->valuestring));
    }
}

static void delete_rpc_json_root(cJSON *root)
{
    if (root == NULL) {
        return;
    }
    if (cJSON_IsObject(root)) {
        const cJSON *params_n = cJSON_GetObjectItemCaseSensitive(root, "params");
        zeroize_json_string_field(params_n, "password");
        zeroize_json_string_field(params_n, "currentPassword");
        zeroize_json_string_field(params_n, "newPassword");
    }
    cJSON_Delete(root);
}

static bool is_http_only_method(const char *method)
{
    return (strcmp(method, "esp_cockpit.auth.status") == 0 ||
            strcmp(method, "esp_cockpit.auth.initialize") == 0 ||
            strcmp(method, "esp_cockpit.auth.login") == 0 ||
            strcmp(method, "esp_cockpit.auth.logout") == 0 ||
            strcmp(method, "esp_cockpit.auth.password.change") == 0);
}

static bool is_ws_only_method(const char *method)
{
    return (strcmp(method, "esp_cockpit.subscribe") == 0 ||
            strcmp(method, "esp_cockpit.unsubscribe") == 0);
}

static esp_err_t write_json_response(
    esp_cockpit_handle_t inst,
    cJSON *obj,
    cockpit_rpc_resp_t *resp)
{
    const size_t max_bytes = inst->cfg.limits.max_response_bytes;
    const size_t cap = (resp->json_body_cap < max_bytes + 1u)
        ? resp->json_body_cap
        : (max_bytes + 1u);
    if (resp->json_body == NULL || cap < 2u) {
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_PrintPreallocated(obj, resp->json_body, (int)cap, 0)) {
        return ESP_ERR_NO_MEM;
    }
    resp->json_body_len = strlen(resp->json_body);
    if (resp->json_body_len > max_bytes) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void write_resource_limit_fallback(cockpit_rpc_resp_t *resp)
{
    if (resp->json_body == NULL || resp->json_body_cap == 0u) {
        resp->json_body_len = 0u;
        return;
    }
    const int n = snprintf(
        resp->json_body,
        resp->json_body_cap,
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32005,\"message\":\"resource_limit\"}}");
    if (n < 0) {
        resp->json_body[0] = '\0';
        resp->json_body_len = 0u;
    } else if ((size_t)n >= resp->json_body_cap) {
        resp->json_body_len = resp->json_body_cap - 1u;
    } else {
        resp->json_body_len = (size_t)n;
    }
}

static void emit_error(
    esp_cockpit_handle_t inst,
    const char *id,
    int32_t code,
    const char *msg,
    cockpit_rpc_resp_t *resp)
{
    resp->http_status = 200u;
    resp->renew_session_idle = false;
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        write_resource_limit_fallback(resp);
        return;
    }
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    if (id != NULL) {
        cJSON_AddStringToObject(root, "id", id);
    } else {
        cJSON_AddNullToObject(root, "id");
    }
    cJSON *err = cJSON_AddObjectToObject(root, "error");
    if (err == NULL) {
        cJSON_Delete(root);
        write_resource_limit_fallback(resp);
        return;
    }
    cJSON_AddNumberToObject(err, "code", (double)code);
    cJSON_AddStringToObject(err, "message", (msg != NULL) ? msg : "error");
    if (write_json_response(inst, root, resp) != ESP_OK) {
        write_resource_limit_fallback(resp);
    }
    cJSON_Delete(root);
}

static void emit_result(
    esp_cockpit_handle_t inst,
    const char *id,
    cJSON *result_obj,
    cockpit_rpc_resp_t *resp)
{
    if (result_obj == NULL) {
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    resp->http_status = 200u;
    resp->renew_session_idle = false;
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        cJSON_Delete(result_obj);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    if (cJSON_AddStringToObject(root, "jsonrpc", "2.0") == NULL ||
        cJSON_AddStringToObject(root, "id", id) == NULL ||
        !cJSON_AddItemToObject(root, "result", result_obj)) {
        cJSON_Delete(result_obj);
        cJSON_Delete(root);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    if (write_json_response(inst, root, resp) != ESP_OK) {
        cJSON_Delete(root);
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }
    cJSON_Delete(root);
    resp->renew_session_idle = true;
}

static bool has_only_allowed_keys(const cJSON *obj, const char *const *allowed, size_t count)
{
    const cJSON *ch = obj->child;
    while (ch != NULL) {
        if (ch->string == NULL) {
            return false;
        }
        bool found = false;
        for (size_t i = 0u; i < count; i++) {
            if (strcmp(ch->string, allowed[i]) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        ch = ch->next;
    }
    return true;
}

static bool parse_strict_i32_node(
    const cockpit_json_scan_ctx_t *scan,
    const cJSON *node,
    int32_t *out)
{
    if (!cJSON_IsNumber(node)) {
        return false;
    }
    cockpit_num_meta_t meta;
    if (!cockpit_json_lookup_num(scan, node, &meta) || !meta.is_strict_int || !meta.fits_int32) {
        return false;
    }
    *out = meta.i32_val;
    return true;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int cmp_cluster_ptr(const void *a, const void *b)
{
    const esp_cockpit_cluster_descriptor_t *ca = *(const esp_cockpit_cluster_descriptor_t *const *)a;
    const esp_cockpit_cluster_descriptor_t *cb = *(const esp_cockpit_cluster_descriptor_t *const *)b;
    const int ep_cmp = strcmp(ca->endpoint_id, cb->endpoint_id);
    if (ep_cmp != 0) {
        return ep_cmp;
    }
    return strcmp(ca->cluster_id, cb->cluster_id);
}

void cockpit_rpc_resp_clear_secrets(cockpit_rpc_resp_t *resp)
{
    if (resp == NULL) {
        return;
    }
    cockpit_zeroize(resp->kdf_pw_primary, sizeof(resp->kdf_pw_primary));
    cockpit_zeroize(resp->kdf_pw_secondary, sizeof(resp->kdf_pw_secondary));
    cockpit_free(resp->kdf_req_id);
    resp->kdf_req_id = NULL;
    resp->kdf_pw_primary_len = 0u;
    resp->kdf_pw_secondary_len = 0u;
    resp->kdf_kind = COCKPIT_KDF_NONE;
}

static bool method_is_known(esp_cockpit_handle_t inst, const char *method)
{
    static const char *const k_core_methods[] = {
        "esp_cockpit.auth.status",
        "esp_cockpit.auth.initialize",
        "esp_cockpit.auth.login",
        "esp_cockpit.auth.session.get",
        "esp_cockpit.auth.logout",
        "esp_cockpit.auth.password.change",
        "esp_cockpit.capabilities.get",
        "esp_cockpit.schema.list",
        "esp_cockpit.read",
        "esp_cockpit.write",
        "esp_cockpit.invoke",
        "esp_cockpit.operation.get",
        "esp_cockpit.subscribe",
        "esp_cockpit.unsubscribe",
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
        "esp_cockpit.cert.info.get",
        "esp_cockpit.cert.csr.generate",
        "esp_cockpit.cert.import",
#endif
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
        "esp_cockpit.audit.list",
#endif
    };
    for (size_t i = 0u; i < sizeof(k_core_methods) / sizeof(k_core_methods[0]); i++) {
        if (strcmp(method, k_core_methods[i]) == 0) {
            return true;
        }
    }
    return (cockpit_find_method(inst->app, method, strlen(method)) != NULL);
}

static void handle_capabilities_get(
    esp_cockpit_handle_t inst,
    const char *id,
    cockpit_rpc_resp_t *resp)
{
    cJSON *res = cJSON_CreateObject();
    cJSON *pv = (res != NULL) ? cJSON_AddObjectToObject(res, "protocolVersion") : NULL;
    if (res == NULL || pv == NULL) {
        cJSON_Delete(res);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    cJSON_AddNumberToObject(pv, "major", 1);
    cJSON_AddNumberToObject(pv, "minor", 0);

    static const char *const k_builtin_methods[] = {
        "esp_cockpit.auth.status",
        "esp_cockpit.auth.initialize",
        "esp_cockpit.auth.login",
        "esp_cockpit.auth.session.get",
        "esp_cockpit.auth.logout",
        "esp_cockpit.auth.password.change",
        "esp_cockpit.capabilities.get",
        "esp_cockpit.schema.list",
        "esp_cockpit.read",
        "esp_cockpit.write",
        "esp_cockpit.invoke",
        "esp_cockpit.operation.get",
        "esp_cockpit.subscribe",
        "esp_cockpit.unsubscribe",
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
        "esp_cockpit.cert.info.get",
        "esp_cockpit.cert.csr.generate",
        "esp_cockpit.cert.import",
#endif
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
        "esp_cockpit.audit.list",
#endif
    };
    const size_t n_builtin = sizeof(k_builtin_methods) / sizeof(k_builtin_methods[0]);
    const size_t n_methods = n_builtin + inst->app->method_count;
    const char **methods = (const char **)cockpit_alloc_psram_preferred(n_methods * sizeof(char *));
    if (methods == NULL) {
        cJSON_Delete(res);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    for (size_t i = 0u; i < n_builtin; i++) {
        methods[i] = k_builtin_methods[i];
    }
    for (size_t i = 0u; i < inst->app->method_count; i++) {
        methods[n_builtin + i] = inst->app->methods[i].method;
    }
    qsort(methods, n_methods, sizeof(char *), cmp_str_ptr);
    cJSON *m_arr = cJSON_AddArrayToObject(res, "methods");
    for (size_t i = 0u; i < n_methods; i++) {
        cJSON_AddItemToArray(m_arr, cJSON_CreateString(methods[i]));
    }
    cockpit_free(methods);

    const size_t max_caps = inst->app->capability_count + 2u;
    const char **caps = (const char **)cockpit_alloc_psram_preferred(max_caps * sizeof(char *));
    if (caps == NULL) {
        cJSON_Delete(res);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    size_t n_caps = 0u;
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
    caps[n_caps++] = "esp_cockpit.cert_management";
#endif
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
    caps[n_caps++] = "esp_cockpit.security_audit";
#endif
    for (size_t i = 0u; i < inst->app->capability_count; i++) {
        caps[n_caps++] = inst->app->capabilities[i];
    }
    if (n_caps > 1u) {
        qsort(caps, n_caps, sizeof(char *), cmp_str_ptr);
    }
    cJSON *c_arr = cJSON_AddArrayToObject(res, "capabilities");
    for (size_t i = 0u; i < n_caps; i++) {
        cJSON_AddItemToArray(c_arr, cJSON_CreateString(caps[i]));
    }
    cockpit_free(caps);

    cJSON *cl_arr = cJSON_AddArrayToObject(res, "clusters");
    if (inst->app->cluster_count > 0u) {
        const esp_cockpit_cluster_descriptor_t **cls =
            (const esp_cockpit_cluster_descriptor_t **)cockpit_alloc_psram_preferred(
                inst->app->cluster_count * sizeof(void *));
        if (cls == NULL) {
            cJSON_Delete(res);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        for (size_t i = 0u; i < inst->app->cluster_count; i++) {
            cls[i] = &inst->app->clusters[i];
        }
        qsort(cls, inst->app->cluster_count, sizeof(void *), cmp_cluster_ptr);
        for (size_t i = 0u; i < inst->app->cluster_count; i++) {
            cJSON *co = cJSON_CreateObject();
            cJSON_AddStringToObject(co, "endpointId", cls[i]->endpoint_id);
            cJSON_AddStringToObject(co, "clusterId", cls[i]->cluster_id);
            const char *ep_lbl = cockpit_get_effective_endpoint_label(inst->app, cls[i]->endpoint_id);
            if (ep_lbl != NULL) {
                cJSON_AddStringToObject(co, "endpointLabel", ep_lbl);
            }
            if (cls[i]->cluster_label != NULL) {
                cJSON_AddStringToObject(co, "clusterLabel", cls[i]->cluster_label);
            }
            cJSON_AddNumberToObject(co, "schemaVersion", (double)cls[i]->schema_version);
            cJSON_AddItemToArray(cl_arr, co);
        }
        cockpit_free(cls);
    }

    const esp_cockpit_limits_config_t *l = &inst->cfg.limits;
    cJSON *lim = cJSON_AddObjectToObject(res, "limits");
    cJSON_AddNumberToObject(lim, "maxHttpConnections", (double)l->max_http_connections);
    cJSON_AddNumberToObject(lim, "maxWebSocketConnections", (double)l->max_websocket_connections);
    cJSON_AddNumberToObject(lim, "maxRequestBytes", (double)l->max_request_bytes);
    cJSON_AddNumberToObject(lim, "maxResponseBytes", (double)l->max_response_bytes);
    cJSON_AddNumberToObject(lim, "maxQueuedParameterBytes", (double)l->max_queued_parameter_bytes);
    cJSON_AddNumberToObject(lim, "maxIdBytes", (double)l->max_id_bytes);
    cJSON_AddNumberToObject(lim, "maxStringBytes", (double)l->max_string_bytes);
    cJSON_AddNumberToObject(lim, "maxRawBytes", (double)l->max_raw_bytes);
    cJSON_AddNumberToObject(lim, "maxErrorMessageBytes", (double)l->max_error_message_bytes);
    cJSON_AddNumberToObject(lim, "maxValueVersionBytes", (double)l->max_value_version_bytes);
    cJSON_AddNumberToObject(lim, "maxStructFields", (double)l->max_struct_fields);
    cJSON_AddNumberToObject(lim, "maxArrayItems", (double)l->max_array_items);
    cJSON_AddNumberToObject(lim, "maxValueArenaBytes", (double)l->max_value_arena_bytes);
    cJSON_AddNumberToObject(lim, "maxSchemaPageItems", (double)l->max_schema_page_items);
    cJSON_AddNumberToObject(lim, "maxMultiPathItems", (double)l->max_multi_path_items);
    cJSON_AddNumberToObject(lim, "maxQueuedRequests", (double)l->max_queued_requests);
    cJSON_AddNumberToObject(lim, "maxQueueWaitMs", (double)l->max_queue_wait_ms);
    cJSON_AddNumberToObject(lim, "maxSubscriptionsPerConnection", (double)l->max_subscriptions_per_connection);
    cJSON_AddNumberToObject(lim, "maxSubscriptionsPerInstance", (double)l->max_subscriptions_per_instance);
    cJSON_AddNumberToObject(lim, "maxSubscriptionPaths", (double)l->max_subscription_paths);
    cJSON_AddNumberToObject(lim, "maxUpdatesPerSecondPerSubscription", (double)l->max_updates_per_second_per_subscription);
    cJSON_AddNumberToObject(lim, "maxPendingNotificationBytesPerSubscription", (double)l->max_pending_notification_bytes_per_subscription);
    cJSON_AddNumberToObject(lim, "maxPendingNotificationBytesPerConnection", (double)l->max_pending_notification_bytes_per_connection);
    cJSON_AddNumberToObject(lim, "maxPendingNotificationBytesPerInstance", (double)l->max_pending_notification_bytes_per_instance);
    cJSON_AddNumberToObject(lim, "maxOperations", (double)l->max_operations);
    cJSON_AddNumberToObject(lim, "operationRetentionMs", (double)l->operation_retention_ms);
    cJSON_AddNumberToObject(lim, "maxOperationDurationMs", (double)l->max_operation_duration_ms);
    cJSON_AddNumberToObject(lim, "maxConcurrentPasswordVerifications", (double)l->max_concurrent_password_verifications);
    cJSON_AddNumberToObject(lim, "maxQueuedPasswordVerifications", (double)l->max_queued_password_verifications);
    cJSON_AddNumberToObject(lim, "maxLoginAttemptsPerMinute", (double)l->max_login_attempts_per_minute);
    cJSON_AddNumberToObject(lim, "loginFailureWindowMs", (double)l->login_failure_window_ms);
    cJSON_AddNumberToObject(lim, "maxLoginDelayMs", (double)l->max_login_delay_ms);
    cJSON_AddNumberToObject(lim, "maxSessions", (double)l->max_sessions);
    cJSON_AddNumberToObject(lim, "maxClusters", (double)l->max_clusters);
    cJSON_AddNumberToObject(lim, "maxAttributesPerCluster", (double)l->max_attributes_per_cluster);
    cJSON_AddNumberToObject(lim, "maxCommandsPerCluster", (double)l->max_commands_per_cluster);
    cJSON_AddNumberToObject(lim, "maxApplicationMethods", (double)l->max_application_methods);
    cJSON_AddNumberToObject(lim, "maxCapabilities", (double)l->max_capabilities);

    emit_result(inst, id, res, resp);
}

static const char *wire_type_name(const esp_cockpit_parameter_descriptor_t *d)
{
    if (d->type == ESP_COCKPIT_VALUE_STRING && d->enum_values != NULL && d->enum_value_count > 0u) {
        return "enum";
    }
    switch (d->type) {
    case ESP_COCKPIT_VALUE_NULL:   return "null";
    case ESP_COCKPIT_VALUE_BOOL:   return "boolean";
    case ESP_COCKPIT_VALUE_INT32:  return "integer";
    case ESP_COCKPIT_VALUE_DOUBLE: return "number";
    case ESP_COCKPIT_VALUE_STRING: return "string";
    case ESP_COCKPIT_VALUE_INT64:  return "int64";
    case ESP_COCKPIT_VALUE_UINT64: return "uint64";
    case ESP_COCKPIT_VALUE_BITMAP: return "bitmap";
    case ESP_COCKPIT_VALUE_RAW:    return "raw";
    case ESP_COCKPIT_VALUE_STRUCT: return "struct";
    case ESP_COCKPIT_VALUE_ARRAY:  return "array";
    default:                       return "unknown";
    }
}

static void add_param_constraints(
    cJSON *obj,
    const esp_cockpit_parameter_descriptor_t *d,
    size_t max_string_bytes,
    size_t max_raw_bytes)
{
    cJSON_AddStringToObject(obj, "type", wire_type_name(d));
    cJSON_AddBoolToObject(obj, "nullable", d->nullable);
    if (d->type == ESP_COCKPIT_VALUE_INT32) {
        if (d->has_minimum) {
            cJSON_AddNumberToObject(obj, "minimum", (double)d->int32_min);
        }
        if (d->has_maximum) {
            cJSON_AddNumberToObject(obj, "maximum", (double)d->int32_max);
        }
        if (d->int32_step > 0) {
            cJSON_AddNumberToObject(obj, "step", (double)d->int32_step);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_DOUBLE) {
        if (d->has_minimum) {
            cJSON_AddNumberToObject(obj, "minimum", d->number_min);
        }
        if (d->has_maximum) {
            cJSON_AddNumberToObject(obj, "maximum", d->number_max);
        }
        if (d->number_step > 0.0) {
            cJSON_AddNumberToObject(obj, "step", d->number_step);
        }
        if (d->has_precision) {
            cJSON_AddNumberToObject(obj, "precision", (double)d->number_precision);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_INT64) {
        char buf[24];
        if (d->has_minimum) {
            cockpit_format_int64_str(d->int64_min, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "minimum", buf);
        }
        if (d->has_maximum) {
            cockpit_format_int64_str(d->int64_max, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "maximum", buf);
        }
        if (d->int64_step > 0) {
            cockpit_format_int64_str(d->int64_step, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "step", buf);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_UINT64) {
        char buf[24];
        if (d->has_minimum) {
            cockpit_format_uint64_str(d->uint64_min, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "minimum", buf);
        }
        if (d->has_maximum) {
            cockpit_format_uint64_str(d->uint64_max, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "maximum", buf);
        }
        if (d->uint64_step > 0u) {
            cockpit_format_uint64_str(d->uint64_step, buf, sizeof(buf));
            cJSON_AddStringToObject(obj, "step", buf);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_STRING) {
        if (d->enum_values != NULL && d->enum_value_count > 0u) {
            cJSON *ev = cJSON_AddArrayToObject(obj, "enumValues");
            for (size_t i = 0u; i < d->enum_value_count; i++) {
                cJSON_AddItemToArray(ev, cJSON_CreateString(d->enum_values[i]));
            }
            if (d->enum_labels != NULL) {
                cJSON *el = cJSON_AddArrayToObject(obj, "enumLabels");
                for (size_t i = 0u; i < d->enum_label_count; i++) {
                    cJSON_AddItemToArray(el, cJSON_CreateString(d->enum_labels[i]));
                }
            }
        } else {
            const size_t mb = (d->max_bytes > 0u) ? d->max_bytes : max_string_bytes;
            cJSON_AddNumberToObject(obj, "maxBytes", (double)mb);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_BITMAP) {
        char buf[24];
        cJSON_AddNumberToObject(obj, "bitWidth", (double)d->bitmap_width);
        cockpit_format_bitmap_hex(d->bitmap_valid_mask, buf, sizeof(buf));
        cJSON_AddStringToObject(obj, "validMask", buf);
        cJSON *bits = cJSON_AddArrayToObject(obj, "bits");
        for (size_t i = 0u; i < d->bitmap_bit_count; i++) {
            const esp_cockpit_bitmap_bit_descriptor_t *bd = &d->bitmap_bits[i];
            cJSON *bo = cJSON_CreateObject();
            cJSON_AddNumberToObject(bo, "bit", (double)bd->bit);
            cJSON_AddStringToObject(bo, "id", bd->id);
            if (bd->label != NULL) {
                cJSON_AddStringToObject(bo, "label", bd->label);
            }
            cJSON_AddItemToArray(bits, bo);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_RAW) {
        const size_t mb = (d->max_bytes > 0u) ? d->max_bytes : max_raw_bytes;
        cJSON_AddNumberToObject(obj, "maxBytes", (double)mb);
    } else if (d->type == ESP_COCKPIT_VALUE_STRUCT) {
        cJSON *fields = cJSON_AddArrayToObject(obj, "fields");
        for (size_t i = 0u; i < d->field_count; i++) {
            cJSON *fo = cJSON_CreateObject();
            cJSON_AddStringToObject(fo, "id", d->fields[i].id);
            cJSON_AddBoolToObject(fo, "required", d->fields[i].required);
            add_param_constraints(fo, &d->fields[i], max_string_bytes, max_raw_bytes);
            cJSON_AddItemToArray(fields, fo);
        }
    } else if (d->type == ESP_COCKPIT_VALUE_ARRAY) {
        cJSON *eo = cJSON_AddObjectToObject(obj, "element");
        add_param_constraints(eo, d->element, max_string_bytes, max_raw_bytes);
        if (d->min_items > 0u) {
            cJSON_AddNumberToObject(obj, "minItems", (double)d->min_items);
        }
        cJSON_AddNumberToObject(obj, "maxItems", (double)d->max_items);
    }
    if (d->label != NULL) {
        cJSON_AddStringToObject(obj, "label", d->label);
    }
    if (d->unit != NULL) {
        cJSON_AddStringToObject(obj, "unit", d->unit);
    }
    if (d->has_default) {
        cJSON *def = cockpit_value_to_cjson(&d->default_value, d);
        if (def != NULL) {
            cJSON_AddItemToObject(obj, "default", def);
        }
    }
}

static bool parse_schema_cursor(
    const char *cursor,
    uint32_t *out_ver,
    size_t *out_idx)
{
    const char *colon = strchr(cursor, ':');
    if (colon == NULL || colon == cursor || colon[1] == '\0') {
        return false;
    }
    uint64_t ver = 0u;
    for (const char *p = cursor; p < colon; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        ver = (ver * 10u) + (uint64_t)(*p - '0');
        if (ver > (uint64_t)INT32_MAX) {
            return false;
        }
    }
    uint64_t idx = 0u;
    for (const char *p = colon + 1; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        idx = (idx * 10u) + (uint64_t)(*p - '0');
        if (idx > (uint64_t)INT32_MAX) {
            return false;
        }
    }
    *out_ver = (uint32_t)ver;
    *out_idx = (size_t)idx;
    return true;
}

static void handle_schema_list(
    esp_cockpit_handle_t inst,
    const char *id,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_allowed[] = { "endpointId", "clusterId", "limit", "cursor" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_allowed, 4u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *eid_n = cJSON_GetObjectItemCaseSensitive(params, "endpointId");
    const cJSON *cid_n = cJSON_GetObjectItemCaseSensitive(params, "clusterId");
    const cJSON *lim_n = cJSON_GetObjectItemCaseSensitive(params, "limit");
    const cJSON *cur_n = cJSON_GetObjectItemCaseSensitive(params, "cursor");
    int32_t limit = 0;
    if (!cJSON_IsString(eid_n) || eid_n->valuestring == NULL ||
        !cJSON_IsString(cid_n) || cid_n->valuestring == NULL ||
        !parse_strict_i32_node(inst->json_scan, lim_n, &limit) || limit <= 0) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    if ((uint32_t)limit > inst->cfg.limits.max_schema_page_items) {
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }
    const esp_cockpit_cluster_descriptor_t *cl = cockpit_find_cluster(
        inst->app,
        eid_n->valuestring, strlen(eid_n->valuestring),
        cid_n->valuestring, strlen(cid_n->valuestring));
    if (cl == NULL) {
        emit_error(inst, id, -32004, "not_found", resp);
        return;
    }

    size_t start_idx = 0u;
    if (cur_n != NULL) {
        if (!cJSON_IsString(cur_n) || cur_n->valuestring == NULL) {
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
        uint32_t cur_ver = 0u;
        if (!parse_schema_cursor(cur_n->valuestring, &cur_ver, &start_idx)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
        if (cur_ver != cl->schema_version) {
            emit_error(inst, id, -32009, "stale_cursor", resp);
            return;
        }
    }

    size_t method_count = 0u;
    for (size_t i = 0u; i < inst->app->method_count; i++) {
        if (strcmp(inst->app->methods[i].endpoint_id, cl->endpoint_id) == 0 &&
            strcmp(inst->app->methods[i].cluster_id, cl->cluster_id) == 0) {
            method_count++;
        }
    }
    const size_t total = cl->attribute_count + cl->command_count + method_count;
    if (start_idx > total) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }

    cJSON *res = cJSON_CreateObject();
    if (res == NULL) {
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    cJSON_AddStringToObject(res, "endpointId", cl->endpoint_id);
    cJSON_AddStringToObject(res, "clusterId", cl->cluster_id);
    cJSON_AddNumberToObject(res, "schemaVersion", (double)cl->schema_version);
    cJSON *items = cJSON_AddArrayToObject(res, "items");
    if (items == NULL) {
        cJSON_Delete(res);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }

    size_t emitted = 0u;
    size_t cursor_idx = start_idx;
    while (cursor_idx < total && emitted < (size_t)limit) {
        cJSON *it = cJSON_CreateObject();
        if (it == NULL) {
            cJSON_Delete(res);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        if (cursor_idx < cl->attribute_count) {
            const esp_cockpit_attribute_descriptor_t *a = &cl->attributes[cursor_idx];
            cJSON_AddStringToObject(it, "kind", "attribute");
            cJSON_AddStringToObject(it, "id", a->id);
            add_param_constraints(
                it, a, inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes);
            cJSON *acc = cJSON_AddArrayToObject(it, "access");
            if ((a->access & ESP_COCKPIT_ACCESS_READ) != 0u) {
                cJSON_AddItemToArray(acc, cJSON_CreateString("read"));
            }
            if ((a->access & ESP_COCKPIT_ACCESS_WRITE) != 0u) {
                cJSON_AddItemToArray(acc, cJSON_CreateString("write"));
            }
        } else if (cursor_idx < cl->attribute_count + cl->command_count) {
            const esp_cockpit_command_descriptor_t *cmd =
                &cl->commands[cursor_idx - cl->attribute_count];
            cJSON_AddStringToObject(it, "kind", "command");
            cJSON_AddStringToObject(it, "id", cmd->id);
            cJSON *args = cJSON_AddArrayToObject(it, "arguments");
            for (size_t j = 0u; j < cmd->argument_count; j++) {
                cJSON *ao = cJSON_CreateObject();
                cJSON_AddStringToObject(ao, "id", cmd->arguments[j].id);
                cJSON_AddBoolToObject(ao, "required", cmd->arguments[j].required);
                add_param_constraints(
                    ao, &cmd->arguments[j],
                    inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes);
                cJSON_AddItemToArray(args, ao);
            }
            cJSON *ro = cJSON_AddObjectToObject(it, "result");
            add_param_constraints(
                ro, &cmd->result, inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes);
            cJSON_AddBoolToObject(it, "retrySafe", cmd->retry_safe);
        } else {
            const size_t target_m = cursor_idx - cl->attribute_count - cl->command_count;
            size_t seen_m = 0u;
            const esp_cockpit_method_descriptor_t *md = NULL;
            for (size_t i = 0u; i < inst->app->method_count; i++) {
                if (strcmp(inst->app->methods[i].endpoint_id, cl->endpoint_id) == 0 &&
                    strcmp(inst->app->methods[i].cluster_id, cl->cluster_id) == 0) {
                    if (seen_m == target_m) {
                        md = &inst->app->methods[i];
                        break;
                    }
                    seen_m++;
                }
            }
            if (md != NULL) {
                cJSON_AddStringToObject(it, "kind", "method");
                cJSON_AddStringToObject(it, "id", md->method);
                cJSON *args = cJSON_AddArrayToObject(it, "arguments");
                for (size_t j = 0u; j < md->argument_count; j++) {
                    cJSON *ao = cJSON_CreateObject();
                    cJSON_AddStringToObject(ao, "id", md->arguments[j].id);
                    cJSON_AddBoolToObject(ao, "required", md->arguments[j].required);
                    add_param_constraints(
                        ao, &md->arguments[j],
                        inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes);
                    cJSON_AddItemToArray(args, ao);
                }
                cJSON *ro = cJSON_AddObjectToObject(it, "result");
                add_param_constraints(
                    ro, &md->result,
                    inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes);
                cJSON_AddBoolToObject(it, "retrySafe", md->retry_safe);
            }
        }
        cJSON_AddItemToArray(items, it);
        cursor_idx++;
        emitted++;
    }

    if (cursor_idx < total) {
        char next_cur[32];
        (void)snprintf(next_cur, sizeof(next_cur), "%u:%zu", (unsigned)cl->schema_version, cursor_idx);
        cJSON_AddStringToObject(res, "nextCursor", next_cur);
    } else {
        cJSON_AddNullToObject(res, "nextCursor");
    }

    emit_result(inst, id, res, resp);
}

static bool extract_path(
    const esp_cockpit_handle_t inst,
    const cJSON *path_obj,
    const char **out_eid,
    const char **out_cid,
    const char **out_aid)
{
    static const char *const k_path_keys[] = { "endpointId", "clusterId", "attributeId" };
    if (!cJSON_IsObject(path_obj) || !has_only_allowed_keys(path_obj, k_path_keys, 3u)) {
        return false;
    }
    const cJSON *eid = cJSON_GetObjectItemCaseSensitive(path_obj, "endpointId");
    const cJSON *cid = cJSON_GetObjectItemCaseSensitive(path_obj, "clusterId");
    const cJSON *aid = cJSON_GetObjectItemCaseSensitive(path_obj, "attributeId");
    if (!cJSON_IsString(eid) || !cJSON_IsString(cid) || !cJSON_IsString(aid) ||
        eid->valuestring == NULL || cid->valuestring == NULL || aid->valuestring == NULL) {
        return false;
    }
    const size_t elen = strlen(eid->valuestring);
    const size_t clen = strlen(cid->valuestring);
    const size_t alen = strlen(aid->valuestring);
    if (elen == 0u || elen > inst->cfg.limits.max_id_bytes ||
        clen == 0u || clen > inst->cfg.limits.max_id_bytes ||
        alen == 0u || alen > inst->cfg.limits.max_id_bytes) {
        return false;
    }
    *out_eid = eid->valuestring;
    *out_cid = cid->valuestring;
    *out_aid = aid->valuestring;
    return true;
}

static void add_item_error(cJSON *item_out, int32_t code, const char *msg)
{
    cJSON_AddStringToObject(item_out, "status", "error");
    cJSON *eo = cJSON_AddObjectToObject(item_out, "error");
    cJSON_AddNumberToObject(eo, "code", (double)code);
    cJSON_AddStringToObject(eo, "message", (msg != NULL) ? msg : "error");
}

static const char *bounded_callback_error_msg(
    esp_cockpit_handle_t inst,
    esp_cockpit_text_t msg)
{
    if (msg.data == NULL || msg.length == 0u || inst->err_buf == NULL) {
        return "error";
    }
    const size_t max_len = inst->cfg.limits.max_error_message_bytes;
    const size_t copy_len = (msg.length < max_len) ? msg.length : max_len;
    memmove(inst->err_buf, msg.data, copy_len);
    inst->err_buf[copy_len] = '\0';
    return inst->err_buf;
}

static int32_t map_app_error_code(const esp_cockpit_app_descriptor_t *app, int32_t raw_code)
{
    if (app != NULL && app->app_error_first >= 1 &&
        raw_code >= app->app_error_first && raw_code <= app->app_error_last) {
        return raw_code;
    }
    return -32000;
}

static void handle_read(
    esp_cockpit_handle_t inst,
    const char *id,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_root_keys[] = { "items" };
    static const char *const k_item_keys[] = { "path" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_root_keys, 1u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(params, "items");
    if (!cJSON_IsArray(items)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const int n_items = cJSON_GetArraySize(items);
    if (n_items <= 0) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    if ((uint32_t)n_items > inst->cfg.limits.max_multi_path_items) {
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }

    const char **eids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **cids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **aids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    if (eids == NULL || cids == NULL || aids == NULL) {
        cockpit_free(eids);
        cockpit_free(cids);
        cockpit_free(aids);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    for (int i = 0; i < n_items; i++) {
        const cJSON *it = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(it) || !has_only_allowed_keys(it, k_item_keys, 1u) ||
            !extract_path(
                inst, cJSON_GetObjectItemCaseSensitive(it, "path"), &eids[i], &cids[i], &aids[i])) {
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
        for (int j = 0; j < i; j++) {
            if (strcmp(eids[i], eids[j]) == 0 &&
                strcmp(cids[i], cids[j]) == 0 &&
                strcmp(aids[i], aids[j]) == 0) {
                cockpit_free(eids);
                cockpit_free(cids);
                cockpit_free(aids);
                emit_error(inst, id, -32602, "invalid_params", resp);
                return;
            }
        }
    }

    cJSON *res = cJSON_CreateObject();
    cJSON *out_items = (res != NULL) ? cJSON_AddArrayToObject(res, "items") : NULL;
    if (res == NULL || out_items == NULL) {
        cJSON_Delete(res);
        cockpit_free(eids);
        cockpit_free(cids);
        cockpit_free(aids);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }

    for (int i = 0; i < n_items; i++) {
        cJSON *io = cJSON_CreateObject();
        cJSON *po = (io != NULL) ? cJSON_AddObjectToObject(io, "path") : NULL;
        if (io == NULL || po == NULL) {
            cJSON_Delete(io);
            cJSON_Delete(res);
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        cJSON_AddStringToObject(po, "endpointId", eids[i]);
        cJSON_AddStringToObject(po, "clusterId", cids[i]);
        cJSON_AddStringToObject(po, "attributeId", aids[i]);

        const esp_cockpit_cluster_descriptor_t *cl = cockpit_find_cluster(
            inst->app, eids[i], strlen(eids[i]), cids[i], strlen(cids[i]));
        const esp_cockpit_attribute_descriptor_t *ad =
            cockpit_find_attribute(cl, aids[i], strlen(aids[i]));
        if (cl == NULL || ad == NULL) {
            add_item_error(io, -32004, "not_found");
            cJSON_AddItemToArray(out_items, io);
            continue;
        }

        const bool version_only = ((ad->access & ESP_COCKPIT_ACCESS_READ) == 0u);
        inst->read_str_buf[0] = '\0';
        inst->ver_buf[0] = '\0';
        inst->err_buf[0] = '\0';
        cockpit_arena_reset(&inst->value_arena);
        inst->value_arena.active = true;

        esp_cockpit_read_result_t rres = {
            .has_value = false,
            .value = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } },
            .string_buffer = (ad->type == ESP_COCKPIT_VALUE_STRING && !version_only) ? inst->read_str_buf : NULL,
            .string_capacity = (ad->type == ESP_COCKPIT_VALUE_STRING && !version_only)
                ? (inst->cfg.limits.max_string_bytes + 1u)
                : 0u,
            .raw_buffer = (ad->type == ESP_COCKPIT_VALUE_RAW && !version_only) ? inst->read_raw_buf : NULL,
            .raw_capacity = (ad->type == ESP_COCKPIT_VALUE_RAW && !version_only)
                ? inst->cfg.limits.max_raw_bytes
                : 0u,
            .arena = (!version_only) ? &inst->value_arena : NULL,
            .version_buffer = inst->ver_buf,
            .version_capacity = inst->cfg.limits.max_value_version_bytes + 1u,
            .version = { NULL, 0u },
        };
        esp_cockpit_callback_error_t cerr = {
            .code = 0,
            .message = { NULL, 0u },
            .message_buffer = inst->err_buf,
            .message_capacity = inst->cfg.limits.max_error_message_bytes + 1u,
        };

        const esp_cockpit_callback_status_t st = cl->read(ad->id, version_only, &rres, &cerr, cl->user_ctx);
        if (st == ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT) {
            add_item_error(io, -32005, "resource_limit");
        } else if (st == ESP_COCKPIT_CALLBACK_ERROR) {
            add_item_error(io, map_app_error_code(inst->app, cerr.code),
                           bounded_callback_error_msg(inst, cerr.message));
        } else if (st != ESP_COCKPIT_CALLBACK_OK) {
            add_item_error(io, -32000, "internal_error");
        } else if (version_only &&
                   (rres.has_value ||
                    esp_cockpit_fi_trigger(ESP_COCKPIT_FI_ID_WRITE_ONLY_LEAK, 0, (void *)ad->id))) {
            /* FI-04: never leak a write-only attribute value onto the wire. */
            add_item_error(io, -32000, "internal_error");
        } else if (rres.version.data == NULL || rres.version.length == 0u ||
                   rres.version.length > inst->cfg.limits.max_value_version_bytes) {
            add_item_error(io, -32000, "internal_error");
        } else if (!version_only &&
                   (!rres.has_value ||
                    !cockpit_validate_value_for_desc(
                        ad, &rres.value,
                        inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes))) {
            add_item_error(io, -32000, "internal_error");
        } else {
            cJSON_AddStringToObject(io, "status", "ok");
            if (!version_only) {
                cJSON *jv = cockpit_value_to_cjson(&rres.value, ad);
                if (jv == NULL) {
                    cJSON_DeleteItemFromObjectCaseSensitive(io, "status");
                    add_item_error(io, -32000, "internal_error");
                    cockpit_arena_reset(&inst->value_arena);
                    cJSON_AddItemToArray(out_items, io);
                    continue;
                }
                cJSON_AddItemToObject(io, "value", jv);
            }
            char *vstr = (char *)cockpit_alloc_psram_preferred(rres.version.length + 1u);
            if (vstr == NULL) {
                cJSON_DeleteItemFromObjectCaseSensitive(io, "status");
                cJSON_DeleteItemFromObjectCaseSensitive(io, "value");
                add_item_error(io, -32000, "internal_error");
                cockpit_arena_reset(&inst->value_arena);
                cJSON_AddItemToArray(out_items, io);
                continue;
            }
            memcpy(vstr, rres.version.data, rres.version.length);
            vstr[rres.version.length] = '\0';
            cJSON_AddStringToObject(io, "version", vstr);
            cockpit_free(vstr);
        }
        cockpit_arena_reset(&inst->value_arena);
        cJSON_AddItemToArray(out_items, io);
    }

    cockpit_free(eids);
    cockpit_free(cids);
    cockpit_free(aids);
    emit_result(inst, id, res, resp);
}

static void handle_write(
    esp_cockpit_handle_t inst,
    const char *id,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_root_keys[] = { "items" };
    static const char *const k_item_keys[] = { "path", "value", "expectedVersion" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_root_keys, 1u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(params, "items");
    if (!cJSON_IsArray(items)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const int n_items = cJSON_GetArraySize(items);
    if (n_items <= 0) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    if ((uint32_t)n_items > inst->cfg.limits.max_multi_path_items) {
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }

    const char **eids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **cids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **aids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    if (eids == NULL || cids == NULL || aids == NULL) {
        cockpit_free(eids);
        cockpit_free(cids);
        cockpit_free(aids);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    for (int i = 0; i < n_items; i++) {
        const cJSON *it = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(it) || !has_only_allowed_keys(it, k_item_keys, 3u) ||
            !extract_path(
                inst, cJSON_GetObjectItemCaseSensitive(it, "path"), &eids[i], &cids[i], &aids[i])) {
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
        const cJSON *ev_n = cJSON_GetObjectItemCaseSensitive(it, "expectedVersion");
        if (cJSON_GetObjectItemCaseSensitive(it, "value") == NULL ||
            !cJSON_IsString(ev_n) || ev_n->valuestring == NULL ||
            ev_n->valuestring[0] == '\0' ||
            strlen(ev_n->valuestring) > inst->cfg.limits.max_value_version_bytes) {
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
        for (int j = 0; j < i; j++) {
            if (strcmp(eids[i], eids[j]) == 0 &&
                strcmp(cids[i], cids[j]) == 0 &&
                strcmp(aids[i], aids[j]) == 0) {
                cockpit_free(eids);
                cockpit_free(cids);
                cockpit_free(aids);
                emit_error(inst, id, -32602, "invalid_params", resp);
                return;
            }
        }
    }

    cJSON *res = cJSON_CreateObject();
    cJSON *out_items = (res != NULL) ? cJSON_AddArrayToObject(res, "items") : NULL;
    if (res == NULL || out_items == NULL) {
        cJSON_Delete(res);
        cockpit_free(eids);
        cockpit_free(cids);
        cockpit_free(aids);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }

    for (int i = 0; i < n_items; i++) {
        const cJSON *it = cJSON_GetArrayItem(items, i);
        const cJSON *vnode = cJSON_GetObjectItemCaseSensitive(it, "value");
        const cJSON *ev_n = cJSON_GetObjectItemCaseSensitive(it, "expectedVersion");

        cJSON *io = cJSON_CreateObject();
        cJSON *po = (io != NULL) ? cJSON_AddObjectToObject(io, "path") : NULL;
        if (io == NULL || po == NULL) {
            cJSON_Delete(io);
            cJSON_Delete(res);
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        cJSON_AddStringToObject(po, "endpointId", eids[i]);
        cJSON_AddStringToObject(po, "clusterId", cids[i]);
        cJSON_AddStringToObject(po, "attributeId", aids[i]);

        const esp_cockpit_cluster_descriptor_t *cl = cockpit_find_cluster(
            inst->app, eids[i], strlen(eids[i]), cids[i], strlen(cids[i]));
        const esp_cockpit_attribute_descriptor_t *ad =
            cockpit_find_attribute(cl, aids[i], strlen(aids[i]));
        if (cl == NULL || ad == NULL) {
            add_item_error(io, -32004, "not_found");
            cJSON_AddItemToArray(out_items, io);
            continue;
        }
        if ((ad->access & ESP_COCKPIT_ACCESS_WRITE) == 0u || cl->write == NULL) {
            add_item_error(io, -32002, "not_authorized");
            cJSON_AddItemToArray(out_items, io);
            continue;
        }

        cockpit_arena_reset(&inst->value_arena);
        inst->value_arena.active = true;
        esp_cockpit_value_t val;
        if (!cockpit_json_to_value(
                inst->json_scan, vnode, ad,
                inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes,
                &inst->value_arena, &val)) {
            cockpit_arena_reset(&inst->value_arena);
            add_item_error(io, -32602, "invalid_params");
            cJSON_AddItemToArray(out_items, io);
            continue;
        }

        inst->ver_buf[0] = '\0';
        inst->err_buf[0] = '\0';
        esp_cockpit_write_result_t wres = {
            .version_buffer = inst->ver_buf,
            .version_capacity = inst->cfg.limits.max_value_version_bytes + 1u,
            .version = { NULL, 0u },
        };
        esp_cockpit_callback_error_t cerr = {
            .code = 0,
            .message = { NULL, 0u },
            .message_buffer = inst->err_buf,
            .message_capacity = inst->cfg.limits.max_error_message_bytes + 1u,
        };
        esp_cockpit_text_t ev = {
            .data = ev_n->valuestring,
            .length = strlen(ev_n->valuestring),
        };

        const esp_cockpit_callback_status_t st = cl->write(ad->id, &val, ev, &wres, &cerr, cl->user_ctx);
        cockpit_arena_reset(&inst->value_arena);
        if (st == ESP_COCKPIT_CALLBACK_CONFLICT) {
            add_item_error(io, -32003, "version_conflict");
        } else if (st == ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT) {
            add_item_error(io, -32005, "resource_limit");
        } else if (st == ESP_COCKPIT_CALLBACK_ERROR) {
            add_item_error(io, map_app_error_code(inst->app, cerr.code),
                           bounded_callback_error_msg(inst, cerr.message));
        } else if (st != ESP_COCKPIT_CALLBACK_OK ||
                   wres.version.data == NULL || wres.version.length == 0u ||
                   wres.version.length > inst->cfg.limits.max_value_version_bytes) {
            add_item_error(io, -32000, "internal_error");
        } else {
            char *vstr = (char *)cockpit_alloc_psram_preferred(wres.version.length + 1u);
            if (vstr == NULL) {
                add_item_error(io, -32000, "internal_error");
                cJSON_AddItemToArray(out_items, io);
                continue;
            }
            memcpy(vstr, wres.version.data, wres.version.length);
            vstr[wres.version.length] = '\0';
            cJSON_AddStringToObject(io, "status", "ok");
            cJSON_AddStringToObject(io, "version", vstr);
            cockpit_free(vstr);
        }
        cJSON_AddItemToArray(out_items, io);
    }

    cockpit_free(eids);
    cockpit_free(cids);
    cockpit_free(aids);
    emit_result(inst, id, res, resp);
}

static void execute_invoke(
    esp_cockpit_handle_t inst,
    const char *id,
    const esp_cockpit_parameter_descriptor_t *arg_descs,
    size_t arg_count,
    const esp_cockpit_parameter_descriptor_t *res_desc,
    esp_cockpit_invoke_fn invoke_fn,
    void *user_ctx,
    const cJSON *args_obj,
    cockpit_rpc_resp_t *resp)
{
    if (args_obj != NULL && !cJSON_IsObject(args_obj)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }

    /* Reject unknown arguments. */
    if (args_obj != NULL) {
        const cJSON *ch = args_obj->child;
        while (ch != NULL) {
            bool known = false;
            for (size_t i = 0u; i < arg_count; i++) {
                if (ch->string != NULL && strcmp(ch->string, arg_descs[i].id) == 0) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                emit_error(inst, id, -32602, "invalid_params", resp);
                return;
            }
            ch = ch->next;
        }
    }

    /* Reset arena ONCE before inbound decoding so inbound args and outbound result coexist safely. */
    cockpit_arena_reset(&inst->value_arena);
    inst->value_arena.active = true;

    esp_cockpit_argument_t *call_args = NULL;
    if (arg_count > 0u) {
        call_args = (esp_cockpit_argument_t *)cockpit_calloc_psram_preferred(
            arg_count, sizeof(esp_cockpit_argument_t));
        if (call_args == NULL) {
            cockpit_arena_reset(&inst->value_arena);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        for (size_t i = 0u; i < arg_count; i++) {
            call_args[i].id = arg_descs[i].id;
            const cJSON *an = (args_obj != NULL)
                ? cJSON_GetObjectItemCaseSensitive(args_obj, arg_descs[i].id)
                : NULL;
            if (an == NULL) {
                if (arg_descs[i].required) {
                    cockpit_free(call_args);
                    cockpit_arena_reset(&inst->value_arena);
                    emit_error(inst, id, -32602, "invalid_params", resp);
                    return;
                }
                call_args[i].present = false;
                call_args[i].value.type = ESP_COCKPIT_VALUE_NULL;
            } else {
                call_args[i].present = true;
                if (!cockpit_json_to_value(
                        inst->json_scan,
                        an,
                        &arg_descs[i],
                        inst->cfg.limits.max_string_bytes,
                        inst->cfg.limits.max_raw_bytes,
                        &inst->value_arena,
                        &call_args[i].value)) {
                    cockpit_free(call_args);
                    cockpit_arena_reset(&inst->value_arena);
                    emit_error(inst, id, -32602, "invalid_params", resp);
                    return;
                }
            }
        }
    }

    inst->read_str_buf[0] = '\0';
    inst->err_buf[0] = '\0';
    esp_cockpit_invoke_result_t ires = {
        .value = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } },
        .string_buffer = (res_desc->type == ESP_COCKPIT_VALUE_STRING) ? inst->read_str_buf : NULL,
        .string_capacity = (res_desc->type == ESP_COCKPIT_VALUE_STRING)
            ? (inst->cfg.limits.max_string_bytes + 1u)
            : 0u,
        .raw_buffer = (res_desc->type == ESP_COCKPIT_VALUE_RAW) ? inst->read_raw_buf : NULL,
        .raw_capacity = (res_desc->type == ESP_COCKPIT_VALUE_RAW)
            ? inst->cfg.limits.max_raw_bytes
            : 0u,
        .arena = &inst->value_arena,
    };
    esp_cockpit_operation_handle_t op = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    esp_cockpit_callback_error_t cerr = {
        .code = 0,
        .message = { NULL, 0u },
        .message_buffer = inst->err_buf,
        .message_capacity = inst->cfg.limits.max_error_message_bytes + 1u,
    };

    cockpit_mutex_lock(&inst->state_lock);
    inst->in_invoke_callback = true;
    inst->active_invoke_result_desc = res_desc;
    cockpit_mutex_unlock(&inst->state_lock);

    const esp_cockpit_callback_status_t st = invoke_fn(call_args, arg_count, &ires, &op, &cerr, user_ctx);

    cockpit_mutex_lock(&inst->state_lock);
    inst->in_invoke_callback = false;
    inst->active_invoke_result_desc = NULL;
    cockpit_mutex_unlock(&inst->state_lock);

    cockpit_free(call_args);

    if (st == ESP_COCKPIT_CALLBACK_OK) {
        if (op.instance != NULL || op.generation != 0u ||
            !cockpit_validate_value_for_desc(
                res_desc, &ires.value,
                inst->cfg.limits.max_string_bytes, inst->cfg.limits.max_raw_bytes)) {
            cockpit_arena_reset(&inst->value_arena);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        cJSON *res = cJSON_CreateObject();
        if (res == NULL) {
            cockpit_arena_reset(&inst->value_arena);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        cJSON_AddStringToObject(res, "status", "completed");
        cJSON *jv = cockpit_value_to_cjson(&ires.value, res_desc);
        cockpit_arena_reset(&inst->value_arena);
        if (jv == NULL) {
            cJSON_Delete(res);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        cJSON_AddItemToObject(res, "result", jv);
        emit_result(inst, id, res, resp);
    } else if (st == ESP_COCKPIT_CALLBACK_ACCEPTED) {
        cockpit_arena_reset(&inst->value_arena);
        if (op.instance != inst || op.generation == 0u) {
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        char op_id[32];
        (void)snprintf(op_id, sizeof(op_id), "%u-%u", (unsigned)op.slot, (unsigned)op.generation);
        cJSON *res = cJSON_CreateObject();
        if (res != NULL) {
            cJSON_AddStringToObject(res, "status", "accepted");
            cJSON_AddStringToObject(res, "operationId", op_id);
        }
        emit_result(inst, id, res, resp);
    } else if (st == ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT) {
        cockpit_arena_reset(&inst->value_arena);
        emit_error(inst, id, -32005, "resource_limit", resp);
    } else if (st == ESP_COCKPIT_CALLBACK_ERROR) {
        cockpit_arena_reset(&inst->value_arena);
        emit_error(inst, id, map_app_error_code(inst->app, cerr.code),
                   bounded_callback_error_msg(inst, cerr.message),
                   resp);
    } else {
        cockpit_arena_reset(&inst->value_arena);
        emit_error(inst, id, -32000, "internal_error", resp);
    }
}

static void handle_operation_get(
    esp_cockpit_handle_t inst,
    const char *id,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_allowed[] = { "operationId" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_allowed, 1u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *oid_n = cJSON_GetObjectItemCaseSensitive(params, "operationId");
    if (!cJSON_IsString(oid_n) || oid_n->valuestring == NULL) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }

    cockpit_op_reap_and_check_timeouts(inst, cockpit_time_us());

    uint32_t slot_idx = 0u;
    uint32_t gen = 0u;
    if (!cockpit_op_find_by_id(inst, oid_n->valuestring, strlen(oid_n->valuestring), &slot_idx, &gen)) {
        emit_error(inst, id, -32004, "not_found", resp);
        return;
    }

    cockpit_mutex_lock(&inst->op_lock);
    cockpit_op_slot_t *s = &inst->ops[slot_idx];
    if (!s->in_use || s->generation != gen) {
        cockpit_mutex_unlock(&inst->op_lock);
        emit_error(inst, id, -32004, "not_found", resp);
        return;
    }

    static const char *const k_state_names[] = { "queued", "running", "succeeded", "failed" };
    cJSON *res = cJSON_CreateObject();
    if (res == NULL) {
        cockpit_mutex_unlock(&inst->op_lock);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    cJSON_AddStringToObject(res, "operationId", oid_n->valuestring);
    cJSON_AddStringToObject(res, "state", k_state_names[s->state]);

    if (s->has_progress && s->total > 0u) {
        cJSON *p = cJSON_AddObjectToObject(res, "progress");
        if (p != NULL) {
            cJSON_AddNumberToObject(p, "completed", (double)s->completed);
            cJSON_AddNumberToObject(p, "total", (double)s->total);
        }
    } else {
        cJSON_AddNullToObject(res, "progress");
    }

    if (s->state == COCKPIT_OP_SUCCEEDED) {
        cJSON *raw = (s->result_json != NULL) ? cJSON_CreateRaw(s->result_json) : cJSON_CreateNull();
        cJSON_AddItemToObject(res, "result", (raw != NULL) ? raw : cJSON_CreateNull());
        cJSON_AddNullToObject(res, "error");
    } else if (s->state == COCKPIT_OP_FAILED) {
        cJSON_AddNullToObject(res, "result");
        cJSON *eo = cJSON_AddObjectToObject(res, "error");
        cJSON_AddNumberToObject(eo, "code", (double)s->error_code);
        cJSON_AddStringToObject(eo, "message", (s->error_msg != NULL) ? s->error_msg : "error");
    } else {
        cJSON_AddNullToObject(res, "result");
        cJSON_AddNullToObject(res, "error");
    }

    cockpit_mutex_unlock(&inst->op_lock);
    emit_result(inst, id, res, resp);
}

#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
static bool parse_u64_decimal(const char *s, uint64_t *out)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    uint64_t v = 0u;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = (v * 10u) + d;
    }
    *out = v;
    return true;
}

static const char *audit_event_name(esp_cockpit_audit_event_type_t t)
{
    switch (t) {
    case ESP_COCKPIT_AUDIT_INIT:             return "init";
    case ESP_COCKPIT_AUDIT_LOGIN_SUCCESS:    return "login_success";
    case ESP_COCKPIT_AUDIT_LOGIN_FAILURE:    return "login_failure";
    case ESP_COCKPIT_AUDIT_LOGOUT:           return "logout";
    case ESP_COCKPIT_AUDIT_PASSWORD_CHANGED: return "password_changed";
    case ESP_COCKPIT_AUDIT_SESSION_REVOKED:  return "session_revoked";
    case ESP_COCKPIT_AUDIT_CERT_ROTATED:     return "cert_rotated";
    case ESP_COCKPIT_AUDIT_RECOVERY_WINDOW:  return "recovery_window";
    case ESP_COCKPIT_AUDIT_FACTORY_RESET:    return "factory_reset";
    default:                                 return "unknown";
    }
}
#endif

static void handle_audit_list(
    esp_cockpit_handle_t inst,
    const char *id,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
#if !CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
    (void)params;
    emit_error(inst, id, -32601, "method_not_found", resp);
#else
    static const char *const k_allowed[] = { "startSeq", "limit" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_allowed, 2u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *lim_n = cJSON_GetObjectItemCaseSensitive(params, "limit");
    const cJSON *seq_n = cJSON_GetObjectItemCaseSensitive(params, "startSeq");
    int32_t limit = 0;
    if (!parse_strict_i32_node(inst->json_scan, lim_n, &limit) || limit <= 0) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    if ((uint32_t)limit > inst->cfg.limits.max_schema_page_items) {
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }

    uint64_t start_seq = 0u;
    if (seq_n != NULL) {
        if (!cJSON_IsString(seq_n) || !parse_u64_decimal(seq_n->valuestring, &start_seq)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
    }

    /* Request limit + 1 entries so nextStartSeq is emitted only when more items actually remain. */
    const size_t probe_cap = (size_t)limit + 1u;
    esp_cockpit_audit_entry_t *entries = (esp_cockpit_audit_entry_t *)cockpit_calloc_psram_preferred(
        probe_cap, sizeof(esp_cockpit_audit_entry_t));
    if (entries == NULL) {
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }

    size_t count = 0u;
    uint64_t dropped = 0u;
    const esp_err_t err = esp_cockpit_audit_read(inst, start_seq, entries, probe_cap, &count, &dropped);
    if (err != ESP_OK) {
        cockpit_free(entries);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }

    const bool has_more = (count > (size_t)limit);
    const size_t emit_n = has_more ? (size_t)limit : count;

    cJSON *res = cJSON_CreateObject();
    cJSON *items = (res != NULL) ? cJSON_AddArrayToObject(res, "items") : NULL;
    if (res == NULL || items == NULL) {
        cJSON_Delete(res);
        cockpit_free(entries);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    char numbuf[32];

    for (size_t i = 0u; i < emit_n; i++) {
        cJSON *eo = cJSON_CreateObject();
        if (eo == NULL) {
            cJSON_Delete(res);
            cockpit_free(entries);
            emit_error(inst, id, -32000, "internal_error", resp);
            return;
        }
        (void)snprintf(numbuf, sizeof(numbuf), "%" PRIu64, entries[i].record_seq);
        cJSON_AddStringToObject(eo, "recordSeq", numbuf);
        (void)snprintf(numbuf, sizeof(numbuf), "%u", (unsigned)entries[i].boot_id);
        cJSON_AddStringToObject(eo, "bootId", numbuf);
        (void)snprintf(numbuf, sizeof(numbuf), "%" PRIu64, entries[i].uptime_ms);
        cJSON_AddStringToObject(eo, "uptimeMs", numbuf);
        if (entries[i].time_valid) {
            (void)snprintf(numbuf, sizeof(numbuf), "%" PRId64, entries[i].utc_timestamp);
            cJSON_AddStringToObject(eo, "utcTimestamp", numbuf);
        } else {
            cJSON_AddNullToObject(eo, "utcTimestamp");
        }
        cJSON_AddBoolToObject(eo, "timeValid", entries[i].time_valid);
        cJSON_AddStringToObject(eo, "actor", entries[i].authenticated_admin ? "admin" : "unauthenticated");
        cJSON_AddStringToObject(eo, "eventType", audit_event_name(entries[i].event_type));
        cJSON_AddNumberToObject(eo, "count", (double)entries[i].aggregated_count);
        cJSON_AddItemToArray(items, eo);
    }

    if (has_more && emit_n > 0u) {
        (void)snprintf(numbuf, sizeof(numbuf), "%" PRIu64, entries[emit_n - 1u].record_seq + 1u);
        cJSON_AddStringToObject(res, "nextStartSeq", numbuf);
    } else {
        cJSON_AddNullToObject(res, "nextStartSeq");
    }
    (void)snprintf(numbuf, sizeof(numbuf), "%" PRIu64, dropped);
    cJSON_AddStringToObject(res, "droppedCount", numbuf);

    cockpit_free(entries);
    emit_result(inst, id, res, resp);
#endif
}

static void handle_subscribe(
    esp_cockpit_handle_t inst,
    const char *id,
    const cockpit_rpc_req_ctx_t *req,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_root_keys[] = { "items" };
    static const char *const k_item_keys[] = { "path" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_root_keys, 1u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(params, "items");
    if (!cJSON_IsArray(items)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const int n_items = cJSON_GetArraySize(items);
    if (n_items <= 0) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    if ((uint32_t)n_items > inst->cfg.limits.max_subscription_paths) {
        emit_error(inst, id, -32005, "resource_limit", resp);
        return;
    }

    const char **eids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **cids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    const char **aids = (const char **)cockpit_alloc_psram_preferred((size_t)n_items * sizeof(char *));
    if (eids == NULL || cids == NULL || aids == NULL) {
        cockpit_free(eids);
        cockpit_free(cids);
        cockpit_free(aids);
        emit_error(inst, id, -32000, "internal_error", resp);
        return;
    }
    for (int i = 0; i < n_items; i++) {
        const cJSON *it = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(it) || !has_only_allowed_keys(it, k_item_keys, 1u) ||
            !extract_path(
                inst, cJSON_GetObjectItemCaseSensitive(it, "path"), &eids[i], &cids[i], &aids[i])) {
            cockpit_free(eids);
            cockpit_free(cids);
            cockpit_free(aids);
            emit_error(inst, id, -32602, "invalid_params", resp);
            return;
        }
    }

    char *snap_json = NULL;
    size_t snap_len = 0u;
    char *followup_json = NULL;
    size_t followup_len = 0u;
    const esp_err_t err = cockpit_sub_handle_subscribe(
        inst, req->conn_slot, req->conn_gen, id, eids, cids, aids, (size_t)n_items,
        &snap_json, &snap_len, &followup_json, &followup_len, NULL, NULL);
    cockpit_free(eids);
    cockpit_free(cids);
    cockpit_free(aids);

    if (err == ESP_ERR_INVALID_ARG) {
        emit_error(inst, id, -32602, "invalid_params", resp);
    } else if (err == ESP_ERR_INVALID_STATE) {
        /* Connection already closed or generation replaced before dispatch. */
        resp->suppress_response = true;
    } else if (err == ESP_ERR_NOT_FOUND) {
        emit_error(inst, id, -32004, "not_found", resp);
    } else if (err == ESP_ERR_NOT_SUPPORTED) {
        emit_error(inst, id, -32002, "not_authorized", resp);
    } else if (err == ESP_ERR_NO_MEM) {
        emit_error(inst, id, -32005, "resource_limit", resp);
    } else if (err == ESP_FAIL) {
        emit_error(inst, id, -32010, "subscription_unavailable", resp);
    } else if (err != ESP_OK || snap_json == NULL || snap_len + 1u > resp->json_body_cap) {
        cockpit_free(snap_json);
        cockpit_free(followup_json);
        emit_error(inst, id, -32000, "internal_error", resp);
    } else {
        resp->http_status = 200u;
        resp->renew_session_idle = true;
        memcpy(resp->json_body, snap_json, snap_len + 1u);
        resp->json_body_len = snap_len;
        resp->followup_json = followup_json;
        resp->followup_json_len = followup_len;
        cockpit_free(snap_json);
    }
}

static void handle_unsubscribe(
    esp_cockpit_handle_t inst,
    const char *id,
    const cockpit_rpc_req_ctx_t *req,
    const cJSON *params,
    cockpit_rpc_resp_t *resp)
{
    static const char *const k_allowed[] = { "subscriptionId" };
    if (!cJSON_IsObject(params) || !has_only_allowed_keys(params, k_allowed, 1u)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    const cJSON *sid_n = cJSON_GetObjectItemCaseSensitive(params, "subscriptionId");
    if (!cJSON_IsString(sid_n) || sid_n->valuestring == NULL || sid_n->valuestring[0] == '\0') {
        emit_error(inst, id, -32602, "invalid_params", resp);
        return;
    }
    bool removed = false;
    (void)cockpit_sub_handle_unsubscribe(
        inst, req->conn_slot, req->conn_gen, sid_n->valuestring, strlen(sid_n->valuestring), &removed);
    cJSON *res = cJSON_CreateObject();
    if (res != NULL) {
        cJSON_AddBoolToObject(res, "removed", removed);
    }
    emit_result(inst, id, res, resp);
}

esp_err_t cockpit_rpc_process_request(
    esp_cockpit_handle_t inst,
    const cockpit_rpc_req_ctx_t *req,
    cockpit_rpc_resp_t *resp)
{
    if (inst == NULL || req == NULL || resp == NULL || resp->json_body == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    resp->http_status = 200u;
    resp->suppress_response = false;
    resp->close_ws_code = 0u;
    resp->renew_session_idle = false;
    resp->json_body[0] = '\0';
    resp->json_body_len = 0u;

    /* Step 1: HTTP transport checks. */
    if (!req->is_ws) {
        if (req->http_method == NULL || strcmp(req->http_method, "POST") != 0) {
            resp->http_status = 405u;
            return ESP_OK;
        }
        if (!cockpit_rpc_origin_matches(
                req->origin_hdr,
                inst->cfg.tls.device_hostname,
                inst->cfg.http.https_port)) {
            resp->http_status = 403u;
            return ESP_OK;
        }
        if (!cockpit_rpc_content_type_is_json(req->content_type_hdr)) {
            resp->http_status = 415u;
            return ESP_OK;
        }
    }
    if (req->body_len > inst->cfg.limits.max_request_bytes) {
        if (req->is_ws) {
            resp->close_ws_code = 1009u;
        } else {
            resp->http_status = 413u;
        }
        return ESP_OK;
    }

    /* Step 2: Strict lexical pre-scan and JSON-RPC envelope validation. */
    cJSON *root = NULL;
    if (req->body == NULL || req->body_len == 0u ||
        cockpit_json_parse_strict(inst->json_scan, req->body, req->body_len, &root) != ESP_OK) {
        emit_error(inst, NULL, -32700, "parse_error", resp);
        return ESP_OK;
    }

    if (!cJSON_IsObject(root)) {
        delete_rpc_json_root(root);
        emit_error(inst, NULL, -32600, "invalid_request", resp);
        return ESP_OK;
    }

    static const char *const k_env_keys[] = { "jsonrpc", "id", "method", "params" };
    if (!has_only_allowed_keys(root, k_env_keys, 4u)) {
        delete_rpc_json_root(root);
        emit_error(inst, NULL, -32600, "invalid_request", resp);
        return ESP_OK;
    }

    const cJSON *jver = cJSON_GetObjectItemCaseSensitive(root, "jsonrpc");
    const cJSON *id_n = cJSON_GetObjectItemCaseSensitive(root, "id");
    const cJSON *method_n = cJSON_GetObjectItemCaseSensitive(root, "method");
    const cJSON *params_n = cJSON_GetObjectItemCaseSensitive(root, "params");

    if (!cJSON_IsString(jver) || strcmp(jver->valuestring, "2.0") != 0 ||
        !cJSON_IsString(method_n) || method_n->valuestring == NULL || method_n->valuestring[0] == '\0') {
        delete_rpc_json_root(root);
        emit_error(inst, NULL, -32600, "invalid_request", resp);
        return ESP_OK;
    }

    /* Missing id: silent drop on WSS only; HTTP POST /rpc rejects with -32600. */
    if (id_n == NULL) {
        if (req->is_ws) {
            resp->suppress_response = true;
            delete_rpc_json_root(root);
            return ESP_OK;
        }
        delete_rpc_json_root(root);
        emit_error(inst, NULL, -32600, "invalid_request", resp);
        return ESP_OK;
    }

    if (!cJSON_IsString(id_n) || id_n->valuestring == NULL ||
        id_n->valuestring[0] == '\0' ||
        strlen(id_n->valuestring) > inst->cfg.limits.max_id_bytes) {
        delete_rpc_json_root(root);
        emit_error(inst, NULL, -32600, "invalid_request", resp);
        return ESP_OK;
    }

    const char *id = id_n->valuestring;
    const char *method = method_n->valuestring;
    const bool pub = cockpit_rpc_is_public_method(method);

    /* Step 3: Uniform session gate before channel binding or method existence checks. */
    if (!pub && !req->has_valid_session) {
        delete_rpc_json_root(root);
        resp->http_status = 401u;
        return ESP_OK;
    }

    /* Step 4: Fail-closed CSRF gate for HTTP using explicit read-only exempt allowlist. */
    if (!req->is_ws && !pub && !cockpit_rpc_is_csrf_exempt_readonly_method(method)) {
        if (!cockpit_session_verify_csrf(
                req->session_csrf_token,
                req->csrf_hdr,
                (req->csrf_hdr != NULL) ? strlen(req->csrf_hdr) : 0u)) {
            delete_rpc_json_root(root);
            resp->http_status = 403u;
            return ESP_OK;
        }
    }

    /* Step 5: Channel binding, unknown method, precondition, and schema checks. */
    if ((!req->is_ws && is_ws_only_method(method)) ||
        (req->is_ws && is_http_only_method(method))) {
        emit_error(inst, id, -32600, "invalid_request", resp);
        delete_rpc_json_root(root);
        return ESP_OK;
    }

    if (!method_is_known(inst, method)) {
        emit_error(inst, id, -32601, "method_not_found", resp);
        delete_rpc_json_root(root);
        return ESP_OK;
    }

    /* Explicit null params is never equivalent to {}. */
    if (params_n != NULL && cJSON_IsNull(params_n)) {
        emit_error(inst, id, -32602, "invalid_params", resp);
        delete_rpc_json_root(root);
        return ESP_OK;
    }

    if (strcmp(method, "esp_cockpit.auth.status") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            esp_cockpit_security_status_t st;
            (void)esp_cockpit_get_security_status(inst, &st);
            cJSON *res = cJSON_CreateObject();
            if (res != NULL) {
                cJSON_AddBoolToObject(res, "initialized", st.admin_initialized);
                cJSON_AddBoolToObject(res, "initializationAvailable", !st.admin_initialized && st.init_window_open);
            }
            emit_result(inst, id, res, resp);
        }
    } else if (strcmp(method, "esp_cockpit.auth.initialize") == 0) {
        esp_cockpit_security_status_t st;
        (void)esp_cockpit_get_security_status(inst, &st);
        if (st.admin_initialized || !st.init_window_open) {
            emit_error(inst, id, -32008, "initialization_unavailable", resp);
        } else {
            static const char *const k_pw[] = { "password" };
            const cJSON *pw_n = cJSON_IsObject(params_n)
                ? cJSON_GetObjectItemCaseSensitive(params_n, "password")
                : NULL;
            char norm[COCKPIT_PASSWORD_MAX_LEN + 1u];
            size_t norm_len = 0u;
            if (!cJSON_IsObject(params_n) || !has_only_allowed_keys(params_n, k_pw, 1u) ||
                !cJSON_IsString(pw_n) ||
                cockpit_password_normalize(pw_n->valuestring, strlen(pw_n->valuestring), norm, &norm_len) != ESP_OK) {
                emit_error(inst, id, -32602, "invalid_params", resp);
            } else {
                const uint8_t *tbl = NULL;
                size_t tbl_len = 0u;
                bool is_weak = false;
                esp_err_t werr = esp_cockpit_security_get_weak_password_table(&tbl, &tbl_len);
                if (werr == ESP_OK) {
                    werr = cockpit_ecwp_is_weak_password(tbl, tbl_len, norm, norm_len, &is_weak);
                }
                if (werr != ESP_OK) {
                    cockpit_zeroize(norm, sizeof(norm));
                    emit_error(inst, id, -32000, "internal_error", resp);
                } else if (is_weak) {
                    cockpit_zeroize(norm, sizeof(norm));
                    emit_error(inst, id, -32602, "weak_password", resp);
                } else {
                    /* Passes Step 5; caller dispatches to Context B KDF worker. */
                    char *id_copy = (char *)cockpit_memdup(id, strlen(id) + 1u);
                    if (id_copy == NULL) {
                        cockpit_zeroize(norm, sizeof(norm));
                        emit_error(inst, id, -32000, "internal_error", resp);
                    } else {
                        resp->kdf_kind = COCKPIT_KDF_INIT;
                        resp->kdf_req_id = id_copy;
                        memcpy(resp->kdf_pw_primary, norm, norm_len);
                        resp->kdf_pw_primary[norm_len] = '\0';
                        resp->kdf_pw_primary_len = norm_len;
                        cockpit_zeroize(norm, sizeof(norm));
                        resp->http_status = 202u;
                    }
                }
            }
        }
    } else if (strcmp(method, "esp_cockpit.auth.login") == 0) {
        esp_cockpit_security_status_t st;
        (void)esp_cockpit_get_security_status(inst, &st);
        if (!st.admin_initialized) {
            emit_error(inst, id, -32008, "initialization_unavailable", resp);
        } else {
            static const char *const k_pw[] = { "password" };
            const cJSON *pw_n = cJSON_IsObject(params_n)
                ? cJSON_GetObjectItemCaseSensitive(params_n, "password")
                : NULL;
            char norm[COCKPIT_PASSWORD_MAX_LEN + 1u];
            size_t norm_len = 0u;
            if (!cJSON_IsObject(params_n) || !has_only_allowed_keys(params_n, k_pw, 1u) ||
                !cJSON_IsString(pw_n) ||
                cockpit_password_normalize(pw_n->valuestring, strlen(pw_n->valuestring), norm, &norm_len) != ESP_OK) {
                emit_error(inst, id, -32602, "invalid_params", resp);
            } else {
                /* Weak-password list MUST NOT apply to login. */
                char *id_copy = (char *)cockpit_memdup(id, strlen(id) + 1u);
                if (id_copy == NULL) {
                    cockpit_zeroize(norm, sizeof(norm));
                    emit_error(inst, id, -32000, "internal_error", resp);
                } else {
                    resp->kdf_kind = COCKPIT_KDF_LOGIN;
                    resp->kdf_req_id = id_copy;
                    memcpy(resp->kdf_pw_primary, norm, norm_len);
                    resp->kdf_pw_primary[norm_len] = '\0';
                    resp->kdf_pw_primary_len = norm_len;
                    cockpit_zeroize(norm, sizeof(norm));
                    resp->http_status = 202u;
                }
            }
        }
    } else if (strcmp(method, "esp_cockpit.auth.logout") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            cockpit_mutex_lock(&inst->session_lock);
            if (req->session_id_hex != NULL && req->session_id_hex[0] != '\0') {
                (void)cockpit_session_revoke(
                    &inst->session_mgr, req->session_id_hex, strlen(req->session_id_hex));
            }
            cockpit_mutex_unlock(&inst->session_lock);
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
            cockpit_mutex_lock(&inst->state_lock);
            const bool trusted = inst->time_trusted;
            cockpit_mutex_unlock(&inst->state_lock);
            cockpit_mutex_lock(&inst->nvs_audit_lock);
            if (inst->audit_ctx.initialized) {
                (void)cockpit_audit_record(
                    &inst->audit_ctx,
                    ESP_COCKPIT_AUDIT_LOGOUT,
                    true,
                    trusted,
                    trusted ? cockpit_time_utc_sec() : 0,
                    cockpit_time_us());
            }
            cockpit_mutex_unlock(&inst->nvs_audit_lock);
#endif
            resp->clear_session_cookie = true;
            resp->revoke_caller_ws = true;
            cJSON *res = cJSON_CreateObject();
            if (res != NULL) {
                cJSON_AddBoolToObject(res, "loggedOut", true);
            }
            emit_result(inst, id, res, resp);
        }
    } else if (strcmp(method, "esp_cockpit.auth.password.change") == 0) {
        esp_cockpit_security_status_t st;
        (void)esp_cockpit_get_security_status(inst, &st);
        if (!st.admin_initialized) {
            emit_error(inst, id, -32008, "initialization_unavailable", resp);
        } else {
            static const char *const k_pwc[] = { "currentPassword", "newPassword" };
            const cJSON *cur_n = cJSON_IsObject(params_n)
                ? cJSON_GetObjectItemCaseSensitive(params_n, "currentPassword")
                : NULL;
            const cJSON *new_n = cJSON_IsObject(params_n)
                ? cJSON_GetObjectItemCaseSensitive(params_n, "newPassword")
                : NULL;
            char cur_norm[COCKPIT_PASSWORD_MAX_LEN + 1u];
            char new_norm[COCKPIT_PASSWORD_MAX_LEN + 1u];
            size_t cur_len = 0u;
            size_t new_len = 0u;
            if (!cJSON_IsObject(params_n) || !has_only_allowed_keys(params_n, k_pwc, 2u) ||
                !cJSON_IsString(cur_n) || !cJSON_IsString(new_n) ||
                cockpit_password_normalize(cur_n->valuestring, strlen(cur_n->valuestring), cur_norm, &cur_len) != ESP_OK ||
                cockpit_password_normalize(new_n->valuestring, strlen(new_n->valuestring), new_norm, &new_len) != ESP_OK) {
                cockpit_zeroize(cur_norm, sizeof(cur_norm));
                cockpit_zeroize(new_norm, sizeof(new_norm));
                emit_error(inst, id, -32602, "invalid_params", resp);
            } else {
                /* Weak-password list applies ONLY to newPassword, never currentPassword. */
                const uint8_t *tbl = NULL;
                size_t tbl_len = 0u;
                bool is_weak = false;
                esp_err_t werr = esp_cockpit_security_get_weak_password_table(&tbl, &tbl_len);
                if (werr == ESP_OK) {
                    werr = cockpit_ecwp_is_weak_password(tbl, tbl_len, new_norm, new_len, &is_weak);
                }
                if (werr != ESP_OK) {
                    cockpit_zeroize(cur_norm, sizeof(cur_norm));
                    cockpit_zeroize(new_norm, sizeof(new_norm));
                    emit_error(inst, id, -32000, "internal_error", resp);
                } else if (is_weak) {
                    cockpit_zeroize(cur_norm, sizeof(cur_norm));
                    cockpit_zeroize(new_norm, sizeof(new_norm));
                    emit_error(inst, id, -32602, "weak_password", resp);
                } else {
                    char *id_copy = (char *)cockpit_memdup(id, strlen(id) + 1u);
                    if (id_copy == NULL) {
                        cockpit_zeroize(cur_norm, sizeof(cur_norm));
                        cockpit_zeroize(new_norm, sizeof(new_norm));
                        emit_error(inst, id, -32000, "internal_error", resp);
                    } else {
                        resp->kdf_kind = COCKPIT_KDF_PW_CHANGE;
                        resp->kdf_req_id = id_copy;
                        memcpy(resp->kdf_pw_primary, cur_norm, cur_len);
                        resp->kdf_pw_primary[cur_len] = '\0';
                        resp->kdf_pw_primary_len = cur_len;
                        memcpy(resp->kdf_pw_secondary, new_norm, new_len);
                        resp->kdf_pw_secondary[new_len] = '\0';
                        resp->kdf_pw_secondary_len = new_len;
                        cockpit_zeroize(cur_norm, sizeof(cur_norm));
                        cockpit_zeroize(new_norm, sizeof(new_norm));
                        resp->http_status = 202u;
                    }
                }
            }
        }
    } else if (strcmp(method, "esp_cockpit.auth.session.get") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            cJSON *res = cJSON_CreateObject();
            cJSON_AddBoolToObject(res, "authenticated", true);
            cJSON_AddStringToObject(res, "csrfToken",
                (req->session_csrf_token != NULL) ? req->session_csrf_token : "");
            emit_result(inst, id, res, resp);
        }
    } else if (strcmp(method, "esp_cockpit.capabilities.get") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            handle_capabilities_get(inst, id, resp);
        }
    } else if (strcmp(method, "esp_cockpit.schema.list") == 0) {
        handle_schema_list(inst, id, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.read") == 0) {
        handle_read(inst, id, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.write") == 0) {
        handle_write(inst, id, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.invoke") == 0) {
        static const char *const k_inv[] = { "endpointId", "clusterId", "commandId", "arguments" };
        if (!cJSON_IsObject(params_n) || !has_only_allowed_keys(params_n, k_inv, 4u)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            const cJSON *eid_n = cJSON_GetObjectItemCaseSensitive(params_n, "endpointId");
            const cJSON *cid_n = cJSON_GetObjectItemCaseSensitive(params_n, "clusterId");
            const cJSON *cmd_n = cJSON_GetObjectItemCaseSensitive(params_n, "commandId");
            const cJSON *args_n = cJSON_GetObjectItemCaseSensitive(params_n, "arguments");
            if (!cJSON_IsString(eid_n) || !cJSON_IsString(cid_n) ||
                !cJSON_IsString(cmd_n) || !cJSON_IsObject(args_n)) {
                emit_error(inst, id, -32602, "invalid_params", resp);
            } else {
                const esp_cockpit_cluster_descriptor_t *cl = cockpit_find_cluster(
                    inst->app,
                    eid_n->valuestring, strlen(eid_n->valuestring),
                    cid_n->valuestring, strlen(cid_n->valuestring));
                const esp_cockpit_command_descriptor_t *cmd =
                    cockpit_find_command(cl, cmd_n->valuestring, strlen(cmd_n->valuestring));
                if (cl == NULL || cmd == NULL) {
                    emit_error(inst, id, -32004, "not_found", resp);
                } else {
                    execute_invoke(
                        inst, id, cmd->arguments, cmd->argument_count,
                        &cmd->result, cmd->invoke, cmd->user_ctx, args_n, resp);
                }
            }
        }
    } else if (strcmp(method, "esp_cockpit.operation.get") == 0) {
        handle_operation_get(inst, id, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.subscribe") == 0) {
        handle_subscribe(inst, id, req, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.unsubscribe") == 0) {
        handle_unsubscribe(inst, id, req, params_n, resp);
    } else if (strcmp(method, "esp_cockpit.audit.list") == 0) {
        handle_audit_list(inst, id, params_n, resp);
#if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
    } else if (strcmp(method, "esp_cockpit.cert.info.get") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            esp_cockpit_cert_info_t info;
            if (esp_cockpit_get_certificate_info(inst, &info) != ESP_OK) {
                emit_error(inst, id, -32000, "internal_error", resp);
            } else {
                char numbuf[32];
                cJSON *res = cJSON_CreateObject();
                cJSON_AddStringToObject(res, "subjectCn", info.subject_cn);
                cJSON_AddStringToObject(res, "sanDns", info.san_dns);
                (void)snprintf(numbuf, sizeof(numbuf), "%" PRId64, info.not_before_unix);
                cJSON_AddStringToObject(res, "notBeforeUnix", numbuf);
                (void)snprintf(numbuf, sizeof(numbuf), "%" PRId64, info.not_after_unix);
                cJSON_AddStringToObject(res, "notAfterUnix", numbuf);
                cJSON_AddBoolToObject(res, "timeTrusted", info.time_trusted);
                cJSON_AddBoolToObject(res, "isExpired", info.is_expired);
                cJSON_AddBoolToObject(res, "expiryWarning", info.expiry_warning);
                cJSON_AddBoolToObject(res, "hasPendingCsr", info.has_pending_csr);
                emit_result(inst, id, res, resp);
            }
        }
    } else if (strcmp(method, "esp_cockpit.cert.csr.generate") == 0) {
        if (params_n != NULL && (!cJSON_IsObject(params_n) || params_n->child != NULL)) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            char *csr_buf = (char *)cockpit_calloc_psram_preferred(2048u, 1u);
            size_t csr_len = 0u;
            if (csr_buf == NULL) {
                emit_error(inst, id, -32000, "internal_error", resp);
            } else {
                const esp_err_t err = esp_cockpit_generate_csr(inst, csr_buf, 2048u, &csr_len);
                if (err == ESP_ERR_INVALID_STATE) {
                    emit_error(inst, id, -32006, "busy", resp);
                } else if (err != ESP_OK) {
                    emit_error(inst, id, -32000, "internal_error", resp);
                } else {
                    cJSON *res = cJSON_CreateObject();
                    cJSON_AddStringToObject(res, "csrPem", csr_buf);
                    cJSON_AddBoolToObject(res, "hasPendingCsr", true);
                    emit_result(inst, id, res, resp);
                }
                cockpit_free(csr_buf);
            }
        }
    } else if (strcmp(method, "esp_cockpit.cert.import") == 0) {
        static const char *const k_imp[] = { "certPem" };
        const cJSON *pem_n = cJSON_IsObject(params_n)
            ? cJSON_GetObjectItemCaseSensitive(params_n, "certPem")
            : NULL;
        if (!cJSON_IsObject(params_n) || !has_only_allowed_keys(params_n, k_imp, 1u) ||
            !cJSON_IsString(pem_n) || pem_n->valuestring == NULL) {
            emit_error(inst, id, -32602, "invalid_params", resp);
        } else {
            const size_t pem_len = strlen(pem_n->valuestring) + 1u;
            bool transferred_tls_reload = false;
            esp_err_t err = cockpit_maint_acquire_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
            if (err == ESP_OK) {
                err = cockpit_pki_import_certificate(
                    inst, (const uint8_t *)pem_n->valuestring, pem_len);
                if (err == ESP_OK && inst->transport != NULL) {
                    cockpit_mutex_lock(&inst->state_lock);
                    const bool is_ready = (inst->state == ESP_COCKPIT_STATE_READY);
                    cockpit_mutex_unlock(&inst->state_lock);
                    if (is_ready &&
                        cockpit_maint_transfer_internal(
                            inst,
                            COCKPIT_MAINT_OWNER_INTERNAL_SYNC,
                            COCKPIT_MAINT_OWNER_TLS_RELOAD) == ESP_OK) {
                        transferred_tls_reload = true;
                    } else {
                        (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
                    }
                } else {
                    (void)cockpit_maint_release_internal(inst, COCKPIT_MAINT_OWNER_INTERNAL_SYNC);
                }
            }
            if (err == ESP_ERR_NOT_FOUND) {
                emit_error(inst, id, -32013, "no_pending_csr", resp);
            } else if (err == ESP_ERR_INVALID_ARG) {
                emit_error(inst, id, -32012, "cert_validation_failed", resp);
            } else if (err == ESP_ERR_INVALID_STATE) {
                emit_error(inst, id, -32006, "busy", resp);
            } else if (err != ESP_OK) {
                emit_error(inst, id, -32000, "internal_error", resp);
            } else {
                esp_cockpit_cert_info_t info;
                (void)esp_cockpit_get_certificate_info(inst, &info);
                char numbuf[32];
                cJSON *res = cJSON_CreateObject();
                cJSON_AddBoolToObject(res, "imported", true);
                (void)snprintf(numbuf, sizeof(numbuf), "%" PRId64, info.not_before_unix);
                cJSON_AddStringToObject(res, "notBeforeUnix", numbuf);
                (void)snprintf(numbuf, sizeof(numbuf), "%" PRId64, info.not_after_unix);
                cJSON_AddStringToObject(res, "notAfterUnix", numbuf);
                /* Defer TLS reload until outbound_drain_cb sends the RPC reply; L1 is already held as TLS_RELOAD. */
                resp->trigger_tls_reload = transferred_tls_reload;
                emit_result(inst, id, res, resp);
            }
        }
#endif
    } else {
        const esp_cockpit_method_descriptor_t *md =
            cockpit_find_method(inst->app, method, strlen(method));
        if (md != NULL) {
            execute_invoke(
                inst, id, md->arguments, md->argument_count,
                &md->result, md->invoke, md->user_ctx, params_n, resp);
        } else {
            emit_error(inst, id, -32601, "method_not_found", resp);
        }
    }

    /* Per wire protocol spec, only successful user business/op RPCs renew idle TTL. */
    if (!req->has_valid_session ||
        cockpit_rpc_is_public_method(method) ||
        strcmp(method, "esp_cockpit.auth.logout") == 0 ||
        strcmp(method, "esp_cockpit.auth.password.change") == 0 ||
        strcmp(method, "esp_cockpit.auth.session.get") == 0 ||
        strcmp(method, "esp_cockpit.operation.get") == 0) {
        resp->renew_session_idle = false;
    }

    delete_rpc_json_root(root);
    return ESP_OK;
}
