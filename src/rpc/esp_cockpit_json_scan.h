#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_JSON_MAX_DEPTH  16u
#define COCKPIT_JSON_MAX_TOKENS 1024u

typedef struct {
    bool is_strict_int; /* No decimal point, no exponent */
    bool fits_int32;    /* Value fits in [INT32_MIN, INT32_MAX] */
    int32_t i32_val;
} cockpit_num_meta_t;

typedef struct {
    const cJSON *node;
    cockpit_num_meta_t meta;
} cockpit_num_binding_t;

/* Reusable instance-level scratch buffers allocated on PSRAM-preferred heap (never on stack). */
typedef struct {
    cockpit_num_meta_t nums[COCKPIT_JSON_MAX_TOKENS];
    size_t num_count;
    cockpit_num_binding_t bindings[COCKPIT_JSON_MAX_TOKENS];
    size_t binding_count;
} cockpit_json_scan_ctx_t;

/* Strict RFC 8259 single-pass pre-scan + cJSON parse + preorder number binding.
 * Enforces:
 *  - max nesting depth 16, max JSON value/key nodes 1024
 *  - valid UTF-8, no raw control chars (<0x20), no \u0000, no lone UTF-16 surrogates
 *  - no duplicate object keys after unescaping
 *  - strict RFC 8259 number grammar (rejects +1, 01, trailing dot, etc.) without strtoll()
 *  - no trailing non-whitespace bytes after the root JSON value
 */
esp_err_t cockpit_json_parse_strict(
    cockpit_json_scan_ctx_t *ctx,
    const char *buf,
    size_t len,
    cJSON **out_root);

/* Look up strict lexical metadata for a cJSON_Number node from the last parse on ctx. */
bool cockpit_json_lookup_num(
    const cockpit_json_scan_ctx_t *ctx,
    const cJSON *node,
    cockpit_num_meta_t *out_meta);

#ifdef __cplusplus
}
#endif
