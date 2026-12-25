#include "security/esp_cockpit_ecwp.h"

#include <string.h>
#include "core/esp_cockpit_osal.h"
#include "security/esp_cockpit_crypto.h"

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)p[0] << 56) |
           ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) |
           ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) |
           ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8)  |
           ((uint64_t)p[7]);
}

esp_err_t cockpit_password_normalize(
    const char *raw,
    size_t raw_len,
    char out[COCKPIT_PASSWORD_MAX_LEN + 1u],
    size_t *out_len)
{
    if (raw == NULL || out == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t start = 0u;
    size_t end = raw_len;
    while (start < end && raw[start] == ' ') {
        start++;
    }
    while (end > start && raw[end - 1u] == ' ') {
        end--;
    }

    const size_t len = end - start;
    if (len < COCKPIT_PASSWORD_MIN_LEN || len > COCKPIT_PASSWORD_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = start; i < end; i++) {
        const unsigned char c = (unsigned char)raw[i];
        if (c < 0x20u || c > 0x7Eu) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    memcpy(out, raw + start, len);
    out[len] = '\0';
    *out_len = len;
    return ESP_OK;
}

esp_err_t cockpit_ecwp_validate_table(const uint8_t *table, size_t table_len)
{
    if (table == NULL || table_len < COCKPIT_ECWP_HEADER_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (memcmp(table, "ECWP", 4u) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint16_t version = cockpit_read_le16(table + 0x04u);
    const uint16_t flags = cockpit_read_le16(table + 0x06u);
    const uint32_t entry_count = cockpit_read_le32(table + 0x08u);
    const uint32_t reserved = cockpit_read_le32(table + 0x0Cu);

    if (version != 1u || flags != 0x0001u || reserved != 0u || entry_count == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t payload_len = table_len - COCKPIT_ECWP_HEADER_LEN;
    if ((payload_len % 8u) != 0u || (payload_len / 8u) != (size_t)entry_count) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t cockpit_ecwp_is_weak_password(
    const uint8_t *table,
    size_t table_len,
    const char *trimmed_pw,
    size_t pw_len,
    bool *out_is_weak)
{
    static const uint8_t k_domain[] = "esp-cockpit:weakpw:v1:";
    const size_t domain_len = sizeof(k_domain) - 1u;

    if (trimmed_pw == NULL || out_is_weak == NULL ||
        pw_len < COCKPIT_PASSWORD_MIN_LEN || pw_len > COCKPIT_PASSWORD_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_is_weak = false;

    esp_err_t err = cockpit_ecwp_validate_table(table, table_len);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t msg[sizeof(k_domain) - 1u + COCKPIT_PASSWORD_MAX_LEN];
    memcpy(msg, k_domain, domain_len);
    for (size_t i = 0u; i < pw_len; i++) {
        unsigned char c = (unsigned char)trimmed_pw[i];
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c + 32u);
        }
        msg[domain_len + i] = c;
    }

    uint8_t hash[32];
    err = cockpit_sha256(msg, domain_len + pw_len, hash);
    cockpit_zeroize(msg, sizeof(msg));
    if (err != ESP_OK) {
        cockpit_zeroize(hash, sizeof(hash));
        return err;
    }

    const uint64_t needle = read_be64(hash);
    cockpit_zeroize(hash, sizeof(hash));

    const uint32_t entry_count = cockpit_read_le32(table + 0x08u);
    const uint8_t *entries = table + COCKPIT_ECWP_HEADER_LEN;

    uint32_t lo = 0u;
    uint32_t hi = entry_count;
    while (lo < hi) {
        const uint32_t mid = lo + ((hi - lo) / 2u);
        const uint64_t val = cockpit_read_le64(entries + ((size_t)mid * 8u));
        if (val == needle) {
            *out_is_weak = true;
            return ESP_OK;
        }
        if (val < needle) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }

    return ESP_OK;
}
