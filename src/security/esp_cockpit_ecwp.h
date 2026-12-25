#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_PASSWORD_MIN_LEN 12u
#define COCKPIT_PASSWORD_MAX_LEN 128u
#define COCKPIT_ECWP_HEADER_LEN  16u

/* Trim leading/trailing ASCII 0x20, preserve internal spaces, enforce printable ASCII 12..128 bytes. */
esp_err_t cockpit_password_normalize(
    const char *raw,
    size_t raw_len,
    char out[COCKPIT_PASSWORD_MAX_LEN + 1u],
    size_t *out_len);

/* Validate ECWP v1 table header and exact byte length. */
esp_err_t cockpit_ecwp_validate_table(const uint8_t *table, size_t table_len);

/* Unaligned-safe binary search against ECWP v1 table (ASCII-lowercased, domain-separated SHA-256).
 * Only applies when setting a NEW password (never on login or currentPassword). */
esp_err_t cockpit_ecwp_is_weak_password(
    const uint8_t *table,
    size_t table_len,
    const char *trimmed_pw,
    size_t pw_len,
    bool *out_is_weak);

#ifdef __cplusplus
}
#endif
