#include "security/esp_cockpit_crypto.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "psa/crypto.h"

static bool s_psa_ready = false;

static esp_err_t ensure_psa_init(void)
{
    if (s_psa_ready) {
        return ESP_OK;
    }
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    s_psa_ready = true;
    return ESP_OK;
}

esp_err_t cockpit_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    if (out == NULL || (data == NULL && len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ensure_psa_init();
    if (err != ESP_OK) {
        return err;
    }
    size_t hash_len = 0u;
    const uint8_t empty = 0u;
    const psa_status_t st = psa_hash_compute(
        PSA_ALG_SHA_256,
        (data != NULL) ? data : &empty,
        len,
        out,
        32u,
        &hash_len);
    return (st == PSA_SUCCESS && hash_len == 32u) ? ESP_OK : ESP_FAIL;
}

esp_err_t cockpit_sha256_init(cockpit_sha256_ctx_t *ctx)
{
    if (ctx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(ctx, 0, sizeof(*ctx));
    esp_err_t err = ensure_psa_init();
    if (err != ESP_OK) {
        return err;
    }
    ctx->op = psa_hash_operation_init();
    if (psa_hash_setup(&ctx->op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    ctx->active = true;
    return ESP_OK;
}

esp_err_t cockpit_sha256_update(cockpit_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    if (ctx == NULL || !ctx->active || (data == NULL && len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return ESP_OK;
    }
    return (psa_hash_update(&ctx->op, data, len) == PSA_SUCCESS) ? ESP_OK : ESP_FAIL;
}

esp_err_t cockpit_sha256_finish(cockpit_sha256_ctx_t *ctx, uint8_t out[32])
{
    if (ctx == NULL || !ctx->active || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t hash_len = 0u;
    const psa_status_t st = psa_hash_finish(&ctx->op, out, 32u, &hash_len);
    ctx->active = false;
    return (st == PSA_SUCCESS && hash_len == 32u) ? ESP_OK : ESP_FAIL;
}

void cockpit_sha256_abort(cockpit_sha256_ctx_t *ctx)
{
    if (ctx != NULL && ctx->active) {
        (void)psa_hash_abort(&ctx->op);
        ctx->active = false;
    }
}

esp_err_t cockpit_ecdsa_p256_sha256_verify(
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t *der_sig,
    size_t sig_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len)
{
    if (msg == NULL || der_sig == NULL || sig_len == 0u ||
        pubkey_pem == NULL || pubkey_pem_len < 2u ||
        pubkey_pem[pubkey_pem_len - 1u] != '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ensure_psa_init();
    if (err != ESP_OK) {
        return err;
    }

    uint8_t digest[32];
    err = cockpit_sha256(msg, msg_len, digest);
    if (err != ESP_OK) {
        return err;
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);

    int ret = mbedtls_pk_parse_public_key(&pk, pubkey_pem, pubkey_pem_len);
    if (ret != 0) {
        mbedtls_pk_free(&pk);
        return ESP_ERR_INVALID_ARG;
    }

    const psa_key_type_t ktype = mbedtls_pk_get_key_type(&pk);
    if (ktype != PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1) ||
        mbedtls_pk_get_bitlen(&pk) != 256u) {
        mbedtls_pk_free(&pk);
        return ESP_ERR_INVALID_ARG;
    }

    ret = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof(digest), der_sig, sig_len);
    mbedtls_pk_free(&pk);
    return (ret == 0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

#else /* Host implementation using OpenSSL libcrypto */

#include <openssl/bio.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

esp_err_t cockpit_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    if (out == NULL || (data == NULL && len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned int out_len = 0u;
    const uint8_t empty = 0u;
    const int ok = EVP_Digest(
        (data != NULL) ? data : &empty,
        len,
        out,
        &out_len,
        EVP_sha256(),
        NULL);
    return (ok == 1 && out_len == 32u) ? ESP_OK : ESP_FAIL;
}

esp_err_t cockpit_sha256_init(cockpit_sha256_ctx_t *ctx)
{
    if (ctx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ctx->md_ctx = NULL;
    ctx->active = false;
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (md == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (EVP_DigestInit_ex(md, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(md);
        return ESP_FAIL;
    }
    ctx->md_ctx = md;
    ctx->active = true;
    return ESP_OK;
}

esp_err_t cockpit_sha256_update(cockpit_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    if (ctx == NULL || !ctx->active || ctx->md_ctx == NULL || (data == NULL && len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return ESP_OK;
    }
    return (EVP_DigestUpdate((EVP_MD_CTX *)ctx->md_ctx, data, len) == 1) ? ESP_OK : ESP_FAIL;
}

esp_err_t cockpit_sha256_finish(cockpit_sha256_ctx_t *ctx, uint8_t out[32])
{
    if (ctx == NULL || !ctx->active || ctx->md_ctx == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned int out_len = 0u;
    const int ok = EVP_DigestFinal_ex((EVP_MD_CTX *)ctx->md_ctx, out, &out_len);
    EVP_MD_CTX_free((EVP_MD_CTX *)ctx->md_ctx);
    ctx->md_ctx = NULL;
    ctx->active = false;
    return (ok == 1 && out_len == 32u) ? ESP_OK : ESP_FAIL;
}

void cockpit_sha256_abort(cockpit_sha256_ctx_t *ctx)
{
    if (ctx != NULL && ctx->md_ctx != NULL) {
        EVP_MD_CTX_free((EVP_MD_CTX *)ctx->md_ctx);
        ctx->md_ctx = NULL;
    }
    if (ctx != NULL) {
        ctx->active = false;
    }
}

esp_err_t cockpit_ecdsa_p256_sha256_verify(
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t *der_sig,
    size_t sig_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len)
{
    if (msg == NULL || der_sig == NULL || sig_len == 0u ||
        pubkey_pem == NULL || pubkey_pem_len < 2u ||
        pubkey_pem[pubkey_pem_len - 1u] != '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t pem_body_len = pubkey_pem_len - 1u;
    if (pem_body_len > (size_t)0x7FFFFFFF) {
        return ESP_ERR_INVALID_ARG;
    }

    BIO *bio = BIO_new_mem_buf(pubkey_pem, (int)pem_body_len);
    if (bio == NULL) {
        return ESP_ERR_NO_MEM;
    }

    EVP_PKEY *pkey = PEM_read_bio_PUBKEY(bio, NULL, NULL, NULL);
    BIO_free(bio);
    if (pkey == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char group_name[32] = {0};
    size_t group_len = 0u;
    if (EVP_PKEY_is_a(pkey, "EC") != 1 ||
        EVP_PKEY_get_utf8_string_param(
            pkey, OSSL_PKEY_PARAM_GROUP_NAME, group_name, sizeof(group_name), &group_len) != 1 ||
        (strcmp(group_name, "prime256v1") != 0 && strcmp(group_name, "secp256r1") != 0)) {
        EVP_PKEY_free(pkey);
        return ESP_ERR_INVALID_ARG;
    }

    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (md == NULL) {
        EVP_PKEY_free(pkey);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t res = ESP_ERR_INVALID_STATE;
    if (EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, pkey) == 1 &&
        EVP_DigestVerify(md, der_sig, sig_len, msg, msg_len) == 1) {
        res = ESP_OK;
    }

    EVP_MD_CTX_free(md);
    EVP_PKEY_free(pkey);
    return res;
}

#endif /* ESP_PLATFORM */

esp_err_t cockpit_base64_encode(
    const uint8_t *in,
    size_t in_len,
    char *out,
    size_t out_cap,
    size_t *out_len)
{
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    if (out == NULL || (in == NULL && in_len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t needed = ((in_len + 2u) / 3u) * 4u;
    if (out_cap < needed + 1u) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t di = 0u;
    size_t i = 0u;
    while (i + 3u <= in_len) {
        const uint32_t v = ((uint32_t)in[i] << 16) |
                           ((uint32_t)in[i + 1u] << 8) |
                           ((uint32_t)in[i + 2u]);
        out[di++] = k_b64[(v >> 18) & 0x3Fu];
        out[di++] = k_b64[(v >> 12) & 0x3Fu];
        out[di++] = k_b64[(v >> 6) & 0x3Fu];
        out[di++] = k_b64[v & 0x3Fu];
        i += 3u;
    }
    if (i < in_len) {
        const uint32_t v = ((uint32_t)in[i] << 16) |
                           ((i + 1u < in_len) ? ((uint32_t)in[i + 1u] << 8) : 0u);
        out[di++] = k_b64[(v >> 18) & 0x3Fu];
        out[di++] = k_b64[(v >> 12) & 0x3Fu];
        out[di++] = (i + 1u < in_len) ? k_b64[(v >> 6) & 0x3Fu] : '=';
        out[di++] = '=';
    }
    out[di] = '\0';
    if (out_len != NULL) {
        *out_len = di;
    }
    return ESP_OK;
}

esp_err_t cockpit_hex_encode_lower(
    const uint8_t *in,
    size_t in_len,
    char *out,
    size_t out_cap)
{
    static const char k_hex[] = "0123456789abcdef";

    if (out == NULL || (in == NULL && in_len > 0u)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_cap < (in_len * 2u) + 1u) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (size_t i = 0u; i < in_len; i++) {
        out[i * 2u] = k_hex[(in[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = k_hex[in[i] & 0x0Fu];
    }
    out[in_len * 2u] = '\0';
    return ESP_OK;
}
