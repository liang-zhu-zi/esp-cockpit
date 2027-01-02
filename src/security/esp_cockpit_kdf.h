#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_KDF_CRED_BYTES   56u
#define COCKPIT_KDF_SALT_BYTES   16u
#define COCKPIT_KDF_DK_BYTES     32u
#define COCKPIT_KDF_VERSION      1u
#define COCKPIT_KDF_ALG_PBKDF2   1u

/* Stored iteration count sanity bounds (matches Kconfig range on ESP-IDF targets). */
#ifdef ESP_PLATFORM
#define COCKPIT_KDF_MIN_VERIFY_ITERATIONS 100000u
#else
#define COCKPIT_KDF_MIN_VERIFY_ITERATIONS 1000u
#endif
#define COCKPIT_KDF_MAX_VERIFY_ITERATIONS 1000000u

/* Compute PBKDF2-HMAC-SHA-256.
 * On ESP-IDF targets uses PSA-yielded precomp HMAC with ~576 B SRAM workspace,
 * yielding every 2,000 iterations and polling *cancel_flag. */
esp_err_t cockpit_pbkdf2_hmac_sha256(
    const uint8_t *pw,
    size_t pw_len,
    const uint8_t *salt,
    size_t salt_len,
    uint32_t iterations,
    const volatile bool *cancel_flag,
    uint8_t out_dk[COCKPIT_KDF_DK_BYTES]);

/* Create structured 56-byte kdf_cred blob using CSPRNG 16-byte salt. */
esp_err_t cockpit_kdf_create_cred(
    const char *trimmed_pw,
    size_t pw_len,
    uint32_t iterations,
    const volatile bool *cancel_flag,
    uint8_t out_blob[COCKPIT_KDF_CRED_BYTES]);

/* Verify password against structured kdf_cred blob in constant time. */
esp_err_t cockpit_kdf_verify_cred(
    const uint8_t *blob,
    size_t blob_len,
    const char *trimmed_pw,
    size_t pw_len,
    const volatile bool *cancel_flag,
    bool *out_match);

#ifdef __cplusplus
}
#endif
