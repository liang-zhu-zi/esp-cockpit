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

#ifdef __cplusplus
extern "C" {
#endif

/* Internal module lifecycle hooks implemented across src subdirectories. */
esp_err_t esp_cockpit_transport_init_stub(void);
esp_err_t esp_cockpit_webui_get_embedded_bundle(const uint8_t **out_data, size_t *out_len);
esp_err_t esp_cockpit_security_get_weak_password_table(const uint8_t **out_data, size_t *out_len);

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
bool esp_cockpit_fi_trigger(int hook, int sub_op, void *ctx);
#else
#define esp_cockpit_fi_trigger(hook, sub_op, ctx) (false)
#endif

#ifdef __cplusplus
}
#endif
