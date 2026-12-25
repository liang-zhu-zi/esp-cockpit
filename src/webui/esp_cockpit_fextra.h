#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_FEXTRA_MAX_XLEN         1024u
#define COCKPIT_FEXTRA_MANIFEST_LEN     106u
#define COCKPIT_FEXTRA_MAX_EC_LEN       200u
#define COCKPIT_BUNDLE_PROTOCOL_MAJOR   1u

typedef struct {
    uint16_t protocol_major;
    uint32_t bundle_version;
    uint8_t uncompressed_sha256[32];
    uint8_t script_sha256[32];
    uint8_t style_sha256[32];
    size_t uncompressed_size;
    bool has_signature;
    bool signature_verified;
} cockpit_bundle_meta_t;

typedef esp_err_t (*cockpit_bundle_read_fn)(void *ctx, uint8_t *dst, size_t len, size_t *out_read);

/* Streaming RFC 1952 Gzip + FEXTRA ('EC' / 'ECUI') validator.
 * Checks signature before version metadata so tampered bundles fail signature first. */
esp_err_t cockpit_webui_validate_stream(
    cockpit_bundle_read_fn read_fn,
    void *read_ctx,
    size_t total_gz_len,
    size_t max_uncompressed_bytes,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    cockpit_bundle_meta_t *out_meta);

/* Memory convenience wrapper around cockpit_webui_validate_stream(). */
esp_err_t cockpit_webui_validate_memory(
    const uint8_t *gz_data,
    size_t gz_len,
    size_t max_uncompressed_bytes,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    cockpit_bundle_meta_t *out_meta);

/* Build strict Content-Security-Policy header value (all-zero hash emits 'none'). */
esp_err_t cockpit_webui_build_csp_header(
    const cockpit_bundle_meta_t *meta,
    char *out,
    size_t out_cap);

/* Build quoted ETag header value from uncompressed_sha256 ("<64-hex>"). */
esp_err_t cockpit_webui_build_etag(
    const uint8_t sha256[32],
    char out[67]);

/* Match HTTP If-None-Match header (supports '*', comma-separated lists, and weak W/"..."). */
bool cockpit_webui_if_none_match_hit(
    const char *if_none_match,
    const char *current_etag);

#ifdef __cplusplus
}
#endif
