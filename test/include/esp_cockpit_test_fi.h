#pragma once

/* Private white-box fault injection header. Never install into public include/. */
#if !defined(CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION) || !CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION
#error "esp_cockpit_test_fi.h requires CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y (test builds only)."
#endif

#include <stdbool.h>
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
} esp_cockpit_fi_hook_t;

void esp_cockpit_test_fi_reset(void);
void esp_cockpit_test_fi_arm(esp_cockpit_fi_hook_t hook, bool enabled);

#ifdef __cplusplus
}
#endif
