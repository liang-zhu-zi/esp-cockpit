#pragma once

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* Private white-box fault injection header. Never install into public include/. */
#if !defined(CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION) || !CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
#error "esp_cockpit_test_fi.h requires CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y (test builds only)."
#endif

#include <stdbool.h>
#include <stdint.h>
#include "esp_cockpit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_COCKPIT_FI_NONE = 0,
    ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE = 1,       /* FI-01 */
    ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED = 2,    /* FI-02 */
    ESP_COCKPIT_FI_REFRESH_SIGNAL_FAILED = 3,   /* FI-03 */
    ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK = 4,   /* FI-04 */
    ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS = 5,   /* FI-05 */
    ESP_COCKPIT_FI_COUNT
} esp_cockpit_fi_hook_t;

typedef enum {
    ESP_COCKPIT_FI_SUBOP_ANY = 0,
    ESP_COCKPIT_FI_NVS_CERT_PROMOTE = 1,
    ESP_COCKPIT_FI_NVS_AUDIT_WRITE = 2,
    ESP_COCKPIT_FI_NVS_FACTORY_RESET = 3,
} esp_cockpit_fi_sub_op_t;

typedef void (*esp_cockpit_fi_callback_t)(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    void *ctx,
    void *user_ctx);

void esp_cockpit_test_fi_reset(void);
void esp_cockpit_test_fi_arm(esp_cockpit_fi_hook_t hook, bool enabled);
void esp_cockpit_test_fi_arm_countdown(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    uint32_t skip_hits,
    bool one_shot);
void esp_cockpit_test_fi_set_callback(
    esp_cockpit_fi_hook_t hook,
    esp_cockpit_fi_callback_t cb,
    void *user_ctx);
uint32_t esp_cockpit_test_fi_hit_count(esp_cockpit_fi_hook_t hook);

#ifdef __cplusplus
}
#endif
