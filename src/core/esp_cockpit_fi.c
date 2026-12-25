#include "esp_cockpit_internal.h"

#if CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION

#include <string.h>
#include "esp_cockpit_test_fi.h"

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
    memset(s_fi_slots, 0, sizeof(s_fi_slots));
}

void esp_cockpit_test_fi_arm(esp_cockpit_fi_hook_t hook, bool enabled)
{
    if (!fi_hook_valid(hook)) {
        return;
    }
    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    slot->armed = enabled;
    slot->one_shot = false;
    slot->sub_op = ESP_COCKPIT_FI_SUBOP_ANY;
    slot->skip_hits = 0u;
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
    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    slot->armed = true;
    slot->one_shot = one_shot;
    slot->sub_op = sub_op;
    slot->skip_hits = skip_hits;
}

void esp_cockpit_test_fi_set_callback(
    esp_cockpit_fi_hook_t hook,
    esp_cockpit_fi_callback_t cb,
    void *user_ctx)
{
    if (!fi_hook_valid(hook)) {
        return;
    }
    s_fi_slots[hook].callback = cb;
    s_fi_slots[hook].user_ctx = user_ctx;
}

uint32_t esp_cockpit_test_fi_hit_count(esp_cockpit_fi_hook_t hook)
{
    if (!fi_hook_valid(hook)) {
        return 0u;
    }
    return s_fi_slots[hook].hit_count;
}

bool esp_cockpit_fi_trigger(int hook_id, int sub_op, void *ctx)
{
    const esp_cockpit_fi_hook_t hook = (esp_cockpit_fi_hook_t)hook_id;
    if (!fi_hook_valid(hook)) {
        return false;
    }

    cockpit_fi_slot_t *slot = &s_fi_slots[hook];
    if (!slot->armed) {
        return false;
    }
    if (slot->sub_op != ESP_COCKPIT_FI_SUBOP_ANY && slot->sub_op != sub_op) {
        return false;
    }

    slot->hit_count++;
    if (slot->skip_hits > 0u) {
        slot->skip_hits--;
        return false;
    }

    if (slot->one_shot) {
        slot->armed = false;
    }

    if (slot->callback != NULL) {
        slot->callback(hook, sub_op, ctx, slot->user_ctx);
    }
    return true;
}

#endif /* CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION */
