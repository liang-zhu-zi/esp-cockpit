#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"
#include "core/esp_cockpit_osal.h"
#include "rpc/esp_cockpit_json_scan.h"
#include "security/esp_cockpit_audit.h"
#include "security/esp_cockpit_session.h"
#include "security/esp_cockpit_store.h"
#include "sub/esp_cockpit_sub.h"
#include "webui/esp_cockpit_fextra.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"

/* On ESP-IDF, disabled bool Kconfig options are omitted from sdkconfig.h; treat undefined as 0. */
#ifndef CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
#define CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT 0
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
#define CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT 0
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
#define CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP 0
#endif
#ifndef CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI
#define CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI 0
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
#define CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION 0
#endif

#else /* Host builds without sdkconfig.h */

#ifndef CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT
#define CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT 1
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
#define CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT 1
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP
#define CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP 0
#endif
#ifndef CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI
#define CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI 0
#endif
#ifndef CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
#define CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION 0
#endif

#endif /* ESP_PLATFORM */

/* Numeric Kconfig fallbacks shared across host and trimmed builds. */
#ifndef CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY
#define CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY 64
#endif
#ifndef CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS
#define CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS 100000
#endif
#ifndef CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES
#define CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES 10000
#endif

/* Ensure host error code fallbacks exist when building without full esp_err.h. */
#ifndef ESP_ERR_INVALID_ARG
#define ESP_ERR_INVALID_ARG 0x102
#endif
#ifndef ESP_ERR_INVALID_STATE
#define ESP_ERR_INVALID_STATE 0x103
#endif
#ifndef ESP_ERR_NOT_FOUND
#define ESP_ERR_NOT_FOUND 0x105
#endif
#ifndef ESP_ERR_NOT_SUPPORTED
#define ESP_ERR_NOT_SUPPORTED 0x106
#endif

/* Internal FI hook IDs kept visible in production builds to avoid #if boilerplate at call sites.
 * Values must match esp_cockpit_fi_hook_t / esp_cockpit_fi_sub_op_t in test/include/esp_cockpit_test_fi.h. */
#define ESP_COCKPIT_FI_ID_NONE                 0
#define ESP_COCKPIT_FI_ID_SUB_SNAPSHOT_RACE    1
#define ESP_COCKPIT_FI_ID_SUB_BUDGET_EXHAUSTED 2
#define ESP_COCKPIT_FI_ID_REFRESH_SIGNAL_FAIL  3
#define ESP_COCKPIT_FI_ID_WRITE_ONLY_LEAK      4
#define ESP_COCKPIT_FI_ID_NVS_POWER_LOSS       5

#define ESP_COCKPIT_FI_SUB_ANY                 0
#define ESP_COCKPIT_FI_SUB_NVS_CERT_PROMOTE    1
#define ESP_COCKPIT_FI_SUB_NVS_AUDIT_WRITE     2
#define ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET   3

#define COCKPIT_MAX_EVENT_HANDLERS             8u

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    COCKPIT_MAINT_OWNER_NONE = 0,
    COCKPIT_MAINT_OWNER_HOST = 1,
    COCKPIT_MAINT_OWNER_INTERNAL_SYNC = 2,
    COCKPIT_MAINT_OWNER_FRONTEND_INSTALL = 3,
    COCKPIT_MAINT_OWNER_TLS_RELOAD = 4,
} cockpit_maint_owner_t;

typedef enum {
    COCKPIT_OP_QUEUED = 0,
    COCKPIT_OP_RUNNING = 1,
    COCKPIT_OP_SUCCEEDED = 2,
    COCKPIT_OP_FAILED = 3,
} cockpit_op_state_t;

typedef struct {
    bool in_use;
    uint32_t generation;
    cockpit_op_state_t state;
    int64_t created_us;
    int64_t updated_us;
    bool has_progress;
    uint32_t completed;
    uint32_t total;
    const esp_cockpit_parameter_descriptor_t *expected_result_desc;
    char *result_json;
    size_t result_json_len;
    int32_t error_code;
    char *error_msg;
} cockpit_op_slot_t;

struct esp_cockpit_value_arena {
    uint8_t *base;
    size_t capacity;
    size_t offset;
    bool active;
};

typedef struct {
    esp_cockpit_event_handler_t handler;
    void *user_ctx;
} cockpit_event_slot_t;

typedef struct {
    bool active;
    bool is_fs_bundle;
    bool pending_swap;
    uint32_t active_readers;
    uint32_t embedded_version;
    uint32_t fs_version;
    cockpit_bundle_meta_t active_meta;
    char active_etag[67];
    char active_csp[384];
    bool has_embedded_meta;
    cockpit_bundle_meta_t embedded_meta;
    char embedded_etag[67];
    char embedded_csp[384];
} cockpit_webui_ctx_t;

struct esp_cockpit {
    /* Deep-copied root config (frontend.app_embedded_gz is borrowed zero-copy). */
    esp_cockpit_config_t cfg;
    char *owned_softap_prefix;
    char *owned_softap_password;
    char *owned_bind_if_key;
    char *owned_hostname;
    uint8_t *owned_initial_cert;
    uint8_t *owned_initial_key;
    uint8_t *owned_ca_bundle;
    char *owned_storage_partition;
    char *owned_storage_namespace;
    char *owned_fs_bundle_path;
    uint8_t *owned_bundle_pubkey;

    /* Borrowed read-only application descriptor (immutable until del()). */
    const esp_cockpit_app_descriptor_t *app;

    /* Strict lock hierarchy: L2 < L3 < L4 < L5 < L6 < L7. */
    cockpit_mutex_t state_lock;      /* L2 */
    cockpit_mutex_t session_lock;    /* L3 */
    cockpit_mutex_t sub_lock;        /* L4 */
    cockpit_mutex_t op_lock;         /* L5 */
    cockpit_mutex_t rpc_queue_lock;  /* L6 */
    cockpit_mutex_t nvs_audit_lock;  /* L7 */

    /* L1 maintenance lock owner tag (protected by L2 state_lock; never a FreeRTOS Mutex). */
    cockpit_maint_owner_t maint_owner;

    /* Lifecycle and security state (protected by L2). */
    esp_cockpit_state_t state;
    bool starting;
    bool network_ready;
    bool time_trusted;
    bool admin_initialized;
    bool init_window_open;
    int64_t init_window_deadline_us;
    bool recovery_window_open;
    bool https_locked;
    bool identity_usable;
    bool cert_expired_notified;
    bool has_pending_csr;
    uint64_t cred_gen;
    uint64_t next_conn_gen;
    esp_cockpit_refresh_fault_info_t refresh_fault;
    esp_cockpit_cert_info_t cert_info;

    /* Registered event handlers (protected by L2). */
    cockpit_event_slot_t event_handlers[COCKPIT_MAX_EVENT_HANDLERS];

    /* Async operation pool (protected by L5). */
    cockpit_op_slot_t *ops;
    uint32_t next_op_gen;
    bool in_invoke_callback;
    const esp_cockpit_parameter_descriptor_t *active_invoke_result_desc;

    /* Preallocated PSRAM-preferred scratch buffers for Context A/C. */
    cockpit_json_scan_ctx_t *json_scan;
    char *read_str_buf;
    uint8_t *read_raw_buf;
    char *ver_buf;
    char *err_buf;
    struct esp_cockpit_value_arena value_arena;

    /* Submodules. */
    cockpit_session_mgr_t session_mgr;
    cockpit_audit_ctx_t audit_ctx;
    cockpit_webui_ctx_t webui_ctx;
    cockpit_sub_ctx_t sub_ctx;
    cockpit_store_ops_t store;
    bool has_store;

    /* Target runtime transport state (allocated by src/transport/esp_cockpit_transport.c). */
    void *transport;
    volatile bool kdf_cancel;
};

/* Core maintenance lock & value validation helpers. */
esp_err_t cockpit_maint_acquire_internal(esp_cockpit_handle_t inst, cockpit_maint_owner_t owner);
esp_err_t cockpit_maint_release_internal(esp_cockpit_handle_t inst, cockpit_maint_owner_t owner);
esp_err_t cockpit_maint_transfer_internal(
    esp_cockpit_handle_t inst,
    cockpit_maint_owner_t from_owner,
    cockpit_maint_owner_t to_owner);
bool cockpit_validate_value_for_desc(
    const esp_cockpit_parameter_descriptor_t *desc,
    const esp_cockpit_value_t *val,
    size_t max_string_bytes,
    size_t max_raw_bytes);
const esp_cockpit_cluster_descriptor_t *cockpit_find_cluster(
    const esp_cockpit_app_descriptor_t *app,
    const char *endpoint_id,
    size_t endpoint_id_len,
    const char *cluster_id,
    size_t cluster_id_len);
const char *cockpit_get_effective_endpoint_label(
    const esp_cockpit_app_descriptor_t *app,
    const char *endpoint_id);
const esp_cockpit_attribute_descriptor_t *cockpit_find_attribute(
    const esp_cockpit_cluster_descriptor_t *cluster,
    const char *id,
    size_t len);
const esp_cockpit_command_descriptor_t *cockpit_find_command(
    const esp_cockpit_cluster_descriptor_t *cluster,
    const char *id,
    size_t len);
const esp_cockpit_method_descriptor_t *cockpit_find_method(
    const esp_cockpit_app_descriptor_t *app,
    const char *name,
    size_t len);

/* Value arena, strict codecs, and JSON conversion helpers (src/core/esp_cockpit_value.c). */
esp_err_t cockpit_arena_init(esp_cockpit_value_arena_t *arena, size_t capacity);
void cockpit_arena_deinit(esp_cockpit_value_arena_t *arena);
void cockpit_arena_reset(esp_cockpit_value_arena_t *arena);
bool cockpit_is_valid_utf8_no_nul(const char *data, size_t len);
bool cockpit_parse_int64_str(const char *s, size_t len, int64_t *out);
void cockpit_format_int64_str(int64_t v, char *buf, size_t cap);
bool cockpit_parse_uint64_str(const char *s, size_t len, uint64_t *out);
void cockpit_format_uint64_str(uint64_t v, char *buf, size_t cap);
bool cockpit_parse_bitmap_hex(const char *s, size_t len, uint64_t *out);
void cockpit_format_bitmap_hex(uint64_t v, char *buf, size_t cap);
bool cockpit_base64_decode_strict(
    const char *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_cap,
    size_t *out_len);
size_t cockpit_base64_encoded_len(size_t raw_len);
bool cockpit_b64_encode(
    const uint8_t *src,
    size_t src_len,
    char *dst,
    size_t dst_cap,
    size_t *out_len);
bool cockpit_json_to_value(
    const cockpit_json_scan_ctx_t *scan,
    const cJSON *node,
    const esp_cockpit_parameter_descriptor_t *desc,
    size_t max_string_bytes,
    size_t max_raw_bytes,
    esp_cockpit_value_arena_t *arena,
    esp_cockpit_value_t *out_val);
cJSON *cockpit_value_to_cjson(
    const esp_cockpit_value_t *val,
    const esp_cockpit_parameter_descriptor_t *desc);

/* Internal operation pool lifecycle helpers (src/rpc/esp_cockpit_rpc.c). */
void cockpit_op_reap_and_check_timeouts(esp_cockpit_handle_t inst, int64_t now_us);
bool cockpit_op_find_by_id(
    esp_cockpit_handle_t inst,
    const char *op_id,
    size_t op_id_len,
    uint32_t *out_slot,
    uint32_t *out_gen);
void cockpit_op_stop_reset_all(esp_cockpit_handle_t inst);

/* Internal transport runtime hooks (src/transport/esp_cockpit_transport.c). */
esp_err_t esp_cockpit_transport_init_stub(void);
esp_err_t cockpit_transport_start(esp_cockpit_handle_t inst);
esp_err_t cockpit_transport_stop(esp_cockpit_handle_t inst);
void cockpit_transport_notify_network_ready(esp_cockpit_handle_t inst, bool ready);
void cockpit_transport_notify_reload_tls(esp_cockpit_handle_t inst);
void cockpit_transport_notify_reload_tls_owned(esp_cockpit_handle_t inst);
bool cockpit_transport_is_internal_task(esp_cockpit_handle_t inst);
esp_err_t cockpit_transport_enter_recovery(
    esp_cockpit_handle_t inst,
    const esp_cockpit_recovery_window_config_t *config);
void cockpit_transport_notify_factory_reset(esp_cockpit_handle_t inst);
void cockpit_transport_notify_time_trusted(esp_cockpit_handle_t inst, bool trusted_utc);
void cockpit_transport_dispatch_event(esp_cockpit_handle_t inst, const esp_cockpit_event_data_t *ev);
esp_err_t esp_cockpit_webui_get_embedded_bundle(const uint8_t **out_data, size_t *out_len);
esp_err_t esp_cockpit_security_get_weak_password_table(const uint8_t **out_data, size_t *out_len);

/* WebUI reader/swap helpers (src/webui/esp_cockpit_webui.c). */
void cockpit_webui_refresh_embedded_meta(esp_cockpit_handle_t inst);
esp_err_t cockpit_webui_acquire_reader(
    esp_cockpit_handle_t inst,
    bool *out_is_fs,
    const char **out_etag,
    const char **out_csp);
esp_err_t cockpit_webui_get_embedded_headers(
    esp_cockpit_handle_t inst,
    const char **out_etag,
    const char **out_csp);
void cockpit_webui_release_reader(esp_cockpit_handle_t inst, bool is_fs);

#ifndef ESP_PLATFORM
/* Host test injection seams for embedded ECWP v1 table, WebUI bundle, store, and state. */
void esp_cockpit_webui_set_host_embedded_bundle(const uint8_t *data, size_t len);
void esp_cockpit_security_set_host_weak_password_table(const uint8_t *data, size_t len);
esp_err_t esp_cockpit_host_set_store_ops(esp_cockpit_handle_t handle, const cockpit_store_ops_t *ops);
esp_err_t esp_cockpit_host_set_state(esp_cockpit_handle_t handle, esp_cockpit_state_t state);
esp_err_t esp_cockpit_host_set_security_flags(
    esp_cockpit_handle_t handle,
    bool admin_initialized,
    bool init_window_open,
    bool identity_usable,
    bool https_locked);
#endif

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
bool esp_cockpit_fi_trigger(int hook, int sub_op, void *ctx);
#else
static inline bool esp_cockpit_fi_trigger(int hook, int sub_op, void *ctx)
{
    (void)hook;
    (void)sub_op;
    (void)ctx;
    return false;
}
#endif

#ifdef __cplusplus
}
#endif
