#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef ESP_PLATFORM
#include "psa/crypto.h"
typedef struct {
    psa_hash_operation_t op;
    bool active;
} cockpit_sha256_ctx_t;
#else
typedef struct {
    void *md_ctx; /* OpenSSL EVP_MD_CTX* */
    bool active;
} cockpit_sha256_ctx_t;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* One-shot and streaming SHA-256. */
esp_err_t cockpit_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
esp_err_t cockpit_sha256_init(cockpit_sha256_ctx_t *ctx);
esp_err_t cockpit_sha256_update(cockpit_sha256_ctx_t *ctx, const uint8_t *data, size_t len);
esp_err_t cockpit_sha256_finish(cockpit_sha256_ctx_t *ctx, uint8_t out[32]);
void cockpit_sha256_abort(cockpit_sha256_ctx_t *ctx);

/* Verify ASN.1 DER ECDSA-SHA256 signature against a NIST P-256 SubjectPublicKeyInfo PEM.
 * Returns:
 *   ESP_OK                 - valid signature
 *   ESP_ERR_INVALID_ARG    - malformed/non-P256 public key PEM or bad arguments
 *   ESP_ERR_INVALID_STATE  - invalid DER signature or signature verification failure
 */
esp_err_t cockpit_ecdsa_p256_sha256_verify(
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t *der_sig,
    size_t sig_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len);

/* RFC 4648 standard Base64 encoder (NUL-terminated output). */
esp_err_t cockpit_base64_encode(
    const uint8_t *in,
    size_t in_len,
    char *out,
    size_t out_cap,
    size_t *out_len);

/* Lowercase hexadecimal encoder (requires out_cap >= in_len * 2 + 1). */
esp_err_t cockpit_hex_encode_lower(
    const uint8_t *in,
    size_t in_len,
    char *out,
    size_t out_cap);

#ifdef __cplusplus
}
#endif
