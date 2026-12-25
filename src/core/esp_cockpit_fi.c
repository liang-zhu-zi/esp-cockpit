#include "esp_cockpit_internal.h"

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION

#include <string.h>
#include "esp_cockpit_test_fi.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
static portMUX_TYPE s_fi_mux = portMUX_INITIALIZER_UNLOCKED;
#define FI_LOCK()   taskENTER_CRITICAL(&s_fi_mux)
#define FI_UNLOCK() taskEXIT_CRITICAL(&s_fi_mux)
#else
#include <pthread.h>
static pthread_mutex_t s_fi_lock = PTHREAD_MUTEX_INITIALIZER;
#define FI_LOCK()   pthread_mutex_lock(&s_fi_lock)
#define FI_UNLOCK() pthread_mutex_unlock(&s_fi_lock)
#endif

_Static_assert((int)ESP_COCKPIT_FI_NONE == ESP_COCKPIT_FI_ID_NONE, "FI_NONE mismatch");
_Static_assert((int)ESP_COCKPIT_FI_SUB_SNAPSHOT_RACE == ESP_COCKPIT_FI_ID_SUB_SNAPSHOT_RACE, "FI-01 mismatch");
_Static_assert((int)ESP_COCKPIT_FI_SUB_BUDGET_EXHAUSTED == ESP_COCKPIT_FI_ID_SUB_BUDGET_EXHAUSTED, "FI-02 mismatch");
_Static_assert((int)ESP_COCKPIT_FI_REFRESH_SIGNAL_FAILED == ESP_COCKPIT_FI_ID_REFRESH_SIGNAL_FAIL, "FI-03 mismatch");
_Static_assert((int)ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK == ESP_COCKPIT_FI_ID_WRITE_ONLY_LEAK, "FI-04 mismatch");
_Static_assert((int)ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS == ESP_COCKPIT_FI_ID_NVS_POWER_LOSS, "FI-05 mismatch");
_Static_assert((int)ESP_COCKPIT_FI_SUBOP_ANY == ESP_COCKPIT_FI_SUB_ANY, "FI subop ANY mismatch");
_Static_assert((int)ESP_COCKPIT_FI_NVS_CERT_PROMOTE == ESP_COCKPIT_FI_SUB_NVS_CERT_PROMOTE, "FI subop CERT mismatch");
_Static_assert((int)ESP_COCKPIT_FI_NVS_AUDIT_WRITE == ESP_COCKPIT_FI_SUB_NVS_AUDIT_WRITE, "FI subop AUDIT mismatch");
_Static_assert((int)ESP_COCKPIT_FI_NVS_FACTORY_RESET == ESP_COCKPIT_FI_SUB_NVS_FACTORY_RESET, "FI subop RESET mismatch");

typedef struct {
    bool armed;
    bool one_shot;
    int sub_op;
    uint32_t skip_hits;
    uint32_t hit_count;
    esp_cockpit_fi_callback_t callback;
    void *user_ctx;
} cockpit_fi_slot_t;

static cockpit_fi_slot_t s_fi_slots[ESP_COCKPIT_FI_COUNT];

static bool fi_hook_valid(esp_cockpit_fi_hook_t hook)
{
    return (hook > ESP_COCKPIT_FI_NONE && hook < ESP_COCKPIT_FI_COUNT);
}

void esp_cockpit_test_fi_reset(void)
{
    FI_LOCK();
    memset(s_fi_slots, 0, sizeof(s_fi_slots));
    FI_UNLOCK();
}

void esp_cockpit_test_fi_arm(esp_cockpit_fi_hook_t hook, bool enabled)
{
    if (!fi_hook_valid(hook)) {
        return;
    }
    FI_LOCK();
    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    slot->armed = enabled;
    slot->one_shot = false;
    slot->sub_op = ESP_COCKPIT_FI_SUBOP_ANY;
    slot->skip_hits = 0u;
    FI_UNLOCK();
}

void esp_cockpit_test_fi_arm_countdown(
    esp_cockpit_fi_hook_t hook,
    int sub_op,
    uint32_t skip_hits,
    bool one_shot)
{
    if (!fi_hook_valid(hook)) {
        return;
    }
    FI_LOCK();
    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    slot->armed = true;
    slot->one_shot = one_shot;
    slot->sub_op = sub_op;
    slot->skip_hits = skip_hits;
    FI_UNLOCK();
}

void esp_cockpit_test_fi_set_callback(
    esp_cockpit_fi_hook_t hook,
    esp_cockpit_fi_callback_t cb,
    void *user_ctx)
{
    if (!fi_hook_valid(hook)) {
        return;
    }
    FI_LOCK();
    s_fi_slots[hook].callback = cb;
    s_fi_slots[hook].user_ctx = user_ctx;
    FI_UNLOCK();
}

uint32_t esp_cockpit_test_fi_hit_count(esp_cockpit_fi_hook_t hook)
{
    if (!fi_hook_valid(hook)) {
        return 0u;
    }
    FI_LOCK();
    const uint32_t count = s_fi_slots[hook].hit_count;
    FI_UNLOCK();
    return count;
}

bool esp_cockpit_fi_trigger(int hook_id, int sub_op, void *ctx)
{
    const esp_cockpit_fi_hook_t hook = (esp_cockpit_fi_hook_t)hook_id;
    if (!fi_hook_valid(hook)) {
        return false;
    }

    esp_cockpit_fi_callback_t cb = NULL;
    void *user_ctx = NULL;
    bool fired = false;

    FI_LOCK();
    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    if (slot->armed &&
        (slot->sub_op == ESP_COCKPIT_FI_SUBOP_ANY || slot->sub_op == sub_op)) {
        slot->hit_count++;
        if (slot->skip_hits > 0u) {
            slot->skip_hits--;
        } else {
            if (slot->one_shot) {
                slot->armed = false;
            }
            cb = slot->callback;
            user_ctx = slot->user_ctx;
            fired = true;
        }
    }
    FI_UNLOCK();

    /* Invoke test callback outside the lock so it may safely inspect/disarm FI state. */
    if (fired && cb != NULL) {
        cb(hook, sub_op, ctx, user_ctx);
    }
    return fired;
}

#endif /* CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION */
