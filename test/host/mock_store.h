#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "security/esp_cockpit_store.h"

#define MOCK_STORE_MAX_KEYS  64u
#define MOCK_STORE_KEY_LEN   16u
#define MOCK_STORE_MAX_VAL   4096u

typedef struct {
    bool used;
    char key[MOCK_STORE_KEY_LEN];
    uint8_t val[MOCK_STORE_MAX_VAL];
    size_t len;
} mock_kv_entry_t;

typedef struct {
    mock_kv_entry_t committed[MOCK_STORE_MAX_KEYS];
    mock_kv_entry_t staging[MOCK_STORE_MAX_KEYS];
    uint32_t commit_count;
    bool fail_commit;
} mock_store_t;

void mock_store_init(mock_store_t *ms);
void mock_store_simulate_power_loss(mock_store_t *ms);
cockpit_store_ops_t mock_store_ops(mock_store_t *ms);
bool mock_store_has_key(const mock_store_t *ms, const char *key);
