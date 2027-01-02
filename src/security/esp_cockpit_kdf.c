#include "security/esp_cockpit_kdf.h"

#include <string.h>
#include "core/esp_cockpit_osal.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "psa/crypto.h"

typedef struct {
    uint8_t key_block[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner_in[128];
    uint8_t outer_in[96];
    uint8_t salt_block[68];
    uint8_t u[32];
    uint8_t next_u[32];
    uint8_t t[32];
    psa_hash_operation_t ipad_base;
    psa_hash_operation_t opad_base;
} cockpit_pbkdf2_ws_t;

static esp_err_t hmac_precomp_sha256(
    const cockpit_pbkdf2_ws_t *ws,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t out[32])
{
    psa_hash_operation_t op = psa_hash_operation_init();
    if (psa_hash_clone(&ws->ipad_base, &op) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    uint8_t inner_hash[32];
    size_t hlen = 0u;
    psa_status_t st = psa_hash_update(&op, msg, msg_len);
    if (st == PSA_SUCCESS) {
        st = psa_hash_finish(&op, inner_hash, sizeof(inner_hash), &hlen);
    } else {
        (void)psa_hash_abort(&op);
    }
    if (st != PSA_SUCCESS || hlen != 32u) {
        cockpit_zeroize(inner_hash, sizeof(inner_hash));
        return ESP_FAIL;
    }

    op = psa_hash_operation_init();
    if (psa_hash_clone(&ws->opad_base, &op) != PSA_SUCCESS) {
        cockpit_zeroize(inner_hash, sizeof(inner_hash));
        return ESP_FAIL;
    }
    st = psa_hash_update(&op, inner_hash, 32u);
    cockpit_zeroize(inner_hash, sizeof(inner_hash));
    if (st == PSA_SUCCESS) {
        st = psa_hash_finish(&op, out, 32u, &hlen);
    } else {
        (void)psa_hash_abort(&op);
    }
    return (st == PSA_SUCCESS && hlen == 32u) ? ESP_OK : ESP_FAIL;
}

esp_err_t cockpit_pbkdf2_hmac_sha256(
    const uint8_t *pw,
    size_t pw_len,
    const uint8_t *salt,
    size_t salt_len,
    uint32_t iterations,
    const volatile bool *cancel_flag,
    uint8_t out_dk[COCKPIT_KDF_DK_BYTES])
{
    if (pw == NULL || salt == NULL || out_dk == NULL || iterations == 0u || salt_len > 64u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cancel_flag != NULL && *cancel_flag) {
        return ESP_ERR_TIMEOUT;
    }
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }

    /* Hot ~576 B workspace kept in internal SRAM (frozen per Gate 2 benchmark). */
    cockpit_pbkdf2_ws_t *ws = (cockpit_pbkdf2_ws_t *)heap_caps_calloc(
        1u, sizeof(*ws), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ws == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ws->ipad_base = psa_hash_operation_init();
    ws->opad_base = psa_hash_operation_init();
    bool ipad_active = false;
    bool opad_active = false;
    esp_err_t res = ESP_FAIL;

    if (pw_len > 64u) {
        size_t hlen = 0u;
        if (psa_hash_compute(PSA_ALG_SHA_256, pw, pw_len, ws->key_block, 32u, &hlen) != PSA_SUCCESS) {
            goto cleanup;
        }
    } else if (pw_len > 0u) {
        memcpy(ws->key_block, pw, pw_len);
    }

    for (size_t i = 0u; i < 64u; i++) {
        ws->ipad[i] = (uint8_t)(ws->key_block[i] ^ 0x36u);
        ws->opad[i] = (uint8_t)(ws->key_block[i] ^ 0x5Cu);
    }

    if (psa_hash_setup(&ws->ipad_base, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        goto cleanup;
    }
    ipad_active = true;
    if (psa_hash_update(&ws->ipad_base, ws->ipad, 64u) != PSA_SUCCESS) {
        goto cleanup;
    }
    if (psa_hash_setup(&ws->opad_base, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        goto cleanup;
    }
    opad_active = true;
    if (psa_hash_update(&ws->opad_base, ws->opad, 64u) != PSA_SUCCESS) {
        goto cleanup;
    }

    memcpy(ws->salt_block, salt, salt_len);
    ws->salt_block[salt_len + 0u] = 0u;
    ws->salt_block[salt_len + 1u] = 0u;
    ws->salt_block[salt_len + 2u] = 0u;
    ws->salt_block[salt_len + 3u] = 1u;

    res = hmac_precomp_sha256(ws, ws->salt_block, salt_len + 4u, ws->u);
    if (res != ESP_OK) {
        goto cleanup;
    }
    memcpy(ws->t, ws->u, 32u);

    for (uint32_t c = 2u; c <= iterations; c++) {
        res = hmac_precomp_sha256(ws, ws->u, 32u, ws->next_u);
        if (res != ESP_OK) {
            goto cleanup;
        }
        memcpy(ws->u, ws->next_u, 32u);
        for (size_t j = 0u; j < 32u; j++) {
            ws->t[j] ^= ws->u[j];
        }
        if ((c % 2000u) == 0u) {
            if (cancel_flag != NULL && *cancel_flag) {
                res = ESP_ERR_TIMEOUT;
                goto cleanup;
            }
            vTaskDelay(1);
        }
    }

    memcpy(out_dk, ws->t, 32u);
    res = ESP_OK;

cleanup:
    if (ipad_active) {
        (void)psa_hash_abort(&ws->ipad_base);
    }
    if (opad_active) {
        (void)psa_hash_abort(&ws->opad_base);
    }
    cockpit_zeroize(ws, sizeof(*ws));
    heap_caps_free(ws);
    return res;
}

#else /* Host implementation using OpenSSL */

#include <openssl/evp.h>

esp_err_t cockpit_pbkdf2_hmac_sha256(
    const uint8_t *pw,
    size_t pw_len,
    const uint8_t *salt,
    size_t salt_len,
    uint32_t iterations,
    const volatile bool *cancel_flag,
    uint8_t out_dk[COCKPIT_KDF_DK_BYTES])
{
    if (pw == NULL || salt == NULL || out_dk == NULL || iterations == 0u || salt_len > 64u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cancel_flag != NULL && *cancel_flag) {
        return ESP_ERR_TIMEOUT;
    }
    if (pw_len > (size_t)0x7FFFFFFF || salt_len > (size_t)0x7FFFFFFF ||
        iterations > (uint32_t)0x7FFFFFFF) {
        return ESP_ERR_INVALID_ARG;
    }
    const int ok = PKCS5_PBKDF2_HMAC(
        (const char *)pw,
        (int)pw_len,
        salt,
        (int)salt_len,
        (int)iterations,
        EVP_sha256(),
        COCKPIT_KDF_DK_BYTES,
        out_dk);
    return (ok == 1) ? ESP_OK : ESP_FAIL;
}

#endif /* ESP_PLATFORM */

esp_err_t cockpit_kdf_create_cred(
    const char *trimmed_pw,
    size_t pw_len,
    uint32_t iterations,
    const volatile bool *cancel_flag,
    uint8_t out_blob[COCKPIT_KDF_CRED_BYTES])
{
    if (trimmed_pw == NULL || out_blob == NULL || pw_len == 0u || iterations == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t salt[COCKPIT_KDF_SALT_BYTES];
    uint8_t dk[COCKPIT_KDF_DK_BYTES];

    esp_err_t err = cockpit_random_bytes(salt, sizeof(salt));
    if (err != ESP_OK) {
        return err;
    }
    err = cockpit_pbkdf2_hmac_sha256(
        (const uint8_t *)trimmed_pw, pw_len, salt, sizeof(salt), iterations, cancel_flag, dk);
    if (err != ESP_OK) {
        cockpit_zeroize(salt, sizeof(salt));
        cockpit_zeroize(dk, sizeof(dk));
        return err;
    }

    out_blob[0] = COCKPIT_KDF_VERSION;
    out_blob[1] = COCKPIT_KDF_ALG_PBKDF2;
    out_blob[2] = 0u;
    out_blob[3] = 0u;
    cockpit_write_le32(out_blob + 4u, iterations);
    memcpy(out_blob + 8u, salt, COCKPIT_KDF_SALT_BYTES);
    memcpy(out_blob + 24u, dk, COCKPIT_KDF_DK_BYTES);

    cockpit_zeroize(salt, sizeof(salt));
    cockpit_zeroize(dk, sizeof(dk));
    return ESP_OK;
}

esp_err_t cockpit_kdf_verify_cred(
    const uint8_t *blob,
    size_t blob_len,
    const char *trimmed_pw,
    size_t pw_len,
    const volatile bool *cancel_flag,
    bool *out_match)
{
    if (blob == NULL || trimmed_pw == NULL || out_match == NULL || pw_len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_match = false;
    if (blob_len != COCKPIT_KDF_CRED_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (blob[0] != COCKPIT_KDF_VERSION || blob[1] != COCKPIT_KDF_ALG_PBKDF2 ||
        blob[2] != 0u || blob[3] != 0u) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const uint32_t iterations = cockpit_read_le32(blob + 4u);
    if (iterations < COCKPIT_KDF_MIN_VERIFY_ITERATIONS ||
        iterations > COCKPIT_KDF_MAX_VERIFY_ITERATIONS) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t dk[COCKPIT_KDF_DK_BYTES];
    const esp_err_t err = cockpit_pbkdf2_hmac_sha256(
        (const uint8_t *)trimmed_pw,
        pw_len,
        blob + 8u,
        COCKPIT_KDF_SALT_BYTES,
        iterations,
        cancel_flag,
        dk);
    if (err != ESP_OK) {
        cockpit_zeroize(dk, sizeof(dk));
        return err;
    }
    *out_match = (cockpit_ct_memcmp(dk, blob + 24u, COCKPIT_KDF_DK_BYTES) == 0);
    cockpit_zeroize(dk, sizeof(dk));
    return ESP_OK;
}
