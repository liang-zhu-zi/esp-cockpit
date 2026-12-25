#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"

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

#ifdef __cplusplus
extern "C" {
#endif

/* Internal module lifecycle hooks implemented across src subdirectories. */
esp_err_t esp_cockpit_transport_init_stub(void);
esp_err_t esp_cockpit_webui_get_embedded_bundle(const uint8_t **out_data, size_t *out_len);
esp_err_t esp_cockpit_security_get_weak_password_table(const uint8_t **out_data, size_t *out_len);

#ifndef ESP_PLATFORM
/* Host test injection seams for embedded ECWP v1 table and WebUI bundle. */
void esp_cockpit_webui_set_host_embedded_bundle(const uint8_t *data, size_t len);
void esp_cockpit_security_set_host_weak_password_table(const uint8_t *data, size_t len);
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
