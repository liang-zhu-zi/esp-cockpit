#include "security/esp_cockpit_pki.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "zlib.h"
#include "core/esp_cockpit_osal.h"
#include "esp_cockpit_internal.h"
#include "security/esp_cockpit_audit.h"
#ifdef ESP_PLATFORM
#include "security/esp_cockpit_store_nvs.h"
#endif

#define CERT_META_MAGIC 0x41544D43u /* 'CMTA' little-endian */
#define CERT_META_VER   1u

static uint32_t pki_crc32(const uint8_t *buf, size_t len)
{
    uLong c = crc32(0L, Z_NULL, 0);
    c = crc32(c, buf, (uInt)len);
    return (uint32_t)c;
}

static bool ascii_ci_eq(const char *a, const char *b, size_t len)
{
    for (size_t i = 0u; i < len; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

void cockpit_pki_encode_cert_meta(
    uint8_t active_slot,
    uint32_t generation,
    uint8_t out[COCKPIT_CERT_META_BYTES])
{
    cockpit_write_le32(out + 0x00u, CERT_META_MAGIC);
    cockpit_write_le16(out + 0x04u, CERT_META_VER);
    out[0x06u] = active_slot;
    out[0x07u] = 0u;
    cockpit_write_le32(out + 0x08u, generation);
    const uint32_t crc = pki_crc32(out, 0x0Cu);
    cockpit_write_le32(out + 0x0Cu, crc);
}

bool cockpit_pki_decode_cert_meta(
    const uint8_t in[COCKPIT_CERT_META_BYTES],
    uint8_t *out_active_slot,
    uint32_t *out_generation)
{
    if (cockpit_read_le32(in + 0x00u) != CERT_META_MAGIC ||
        cockpit_read_le16(in + 0x04u) != CERT_META_VER ||
        in[0x07u] != 0u) {
        return false;
    }
    if (pki_crc32(in, 0x0Cu) != cockpit_read_le32(in + 0x0Cu)) {
        return false;
    }
    const uint8_t slot = in[0x06u];
    if (slot > 2u) {
        return false;
    }
    *out_active_slot = slot;
    *out_generation = cockpit_read_le32(in + 0x08u);
    return true;
}

static bool load_meta_safe(
    const cockpit_store_ops_t *store,
    uint8_t *out_slot,
    uint32_t *out_gen)
{
    *out_slot = 0u;
    *out_gen = 0u;
    uint8_t raw[COCKPIT_CERT_META_BYTES];
    size_t len = sizeof(raw);
    if (store->get_blob(store->ctx, COCKPIT_PKI_KEY_META, raw, &len) != ESP_OK ||
        len != sizeof(raw)) {
        return false;
    }
    return cockpit_pki_decode_cert_meta(raw, out_slot, out_gen);
}

esp_err_t cockpit_pki_promote_cert_ab(
    const cockpit_store_ops_t *store,
    const uint8_t *cert_pem,
    size_t cert_len,
    const uint8_t *key_pem,
    size_t key_len)
{
    if (store == NULL || cert_pem == NULL || key_pem == NULL ||
        cert_len < 2u || key_len < 2u ||
        cert_len > COCKPIT_CERT_MAX_PEM_BYTES || key_len > COCKPIT_KEY_MAX_PEM_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t cur_slot = 0u;
    uint32_t cur_gen = 0u;
    (void)load_meta_safe(store, &cur_slot, &cur_gen);

    const uint8_t target_slot = (cur_slot == 1u) ? 2u : 1u;
    const char *ckey = (target_slot == 1u) ? COCKPIT_PKI_KEY_CA : COCKPIT_PKI_KEY_CB;
    const char *kkey = (target_slot == 1u) ? COCKPIT_PKI_KEY_KA : COCKPIT_PKI_KEY_KB;

    /* Step 1: write inactive target slot and commit. */
    esp_err_t err = store->set_blob(store->ctx, ckey, cert_pem, cert_len);
    if (err != ESP_OK) {
        return err;
    }
    err = store->set_blob(store->ctx, kkey, key_pem, key_len);
    if (err != ESP_OK) {
        return err;
    }
    err = store->commit(store->ctx);
    if (err != ESP_OK) {
        return err;
    }
    if (esp_cockpit_fi_trigger(
            ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
            ESP_COCKPIT_FI_SUB_NVS_CERT_PROMOTE,
            (void *)store)) {
        return ESP_FAIL;
    }

    /* Step 2: atomically flip cert_meta to target slot and commit. */
    uint8_t meta_raw[COCKPIT_CERT_META_BYTES];
    cockpit_pki_encode_cert_meta(target_slot, cur_gen + 1u, meta_raw);
    err = store->set_blob(store->ctx, COCKPIT_PKI_KEY_META, meta_raw, sizeof(meta_raw));
    if (err != ESP_OK) {
        return err;
    }
    err = store->commit(store->ctx);
    if (err != ESP_OK) {
        return err;
    }
    if (esp_cockpit_fi_trigger(
            ESP_COCKPIT_FI_ID_NVS_POWER_LOSS,
            ESP_COCKPIT_FI_SUB_NVS_CERT_PROMOTE,
            (void *)store)) {
        return ESP_FAIL;
    }

    /* Step 3: erase consumed pend_key and commit. */
    err = store->erase_key(store->ctx, COCKPIT_PKI_KEY_PEND);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    return store->commit(store->ctx);
}

static int64_t ymd_to_unix(int year, int mon, int day, int hour, int min, int sec)
{
    /* Howard Hinnant days-from-civil algorithm (UTC, zero timezone dependence). */
    int y = year - (mon <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned m = (unsigned)(mon + (mon > 2 ? -3 : 9));
    const unsigned doy = (153u * m + 2u) / 5u + (unsigned)(day - 1);
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
    return days * 86400LL + (int64_t)hour * 3600LL + (int64_t)min * 60LL + (int64_t)sec;
}

static void apply_time_flags(
    esp_cockpit_cert_info_t *info,
    bool time_trusted,
    uint32_t expiry_warning_days,
    int64_t now_utc_sec)
{
    info->time_trusted = time_trusted;
    info->is_expired = false;
    info->expiry_warning = false;
    if (!time_trusted) {
        return;
    }
    if (now_utc_sec > info->not_after_unix || now_utc_sec < info->not_before_unix) {
        info->is_expired = true;
    }
    if (expiry_warning_days > 0u && !info->is_expired) {
        const int64_t warn_sec = (int64_t)expiry_warning_days * 86400LL;
        if (info->not_after_unix - now_utc_sec <= warn_sec) {
            info->expiry_warning = true;
        }
    }
}

void cockpit_pki_refresh_time_status_locked(
    esp_cockpit_handle_t inst,
    int64_t now_utc_sec)
{
    if (inst == NULL) {
        return;
    }
    if (!inst->identity_usable) {
        inst->https_locked = true;
        inst->cert_expired_notified = false;
        return;
    }
    apply_time_flags(&inst->cert_info, inst->time_trusted, inst->cfg.tls.expiry_warning_days, now_utc_sec);
    inst->https_locked = inst->cert_info.is_expired;
    if (!inst->cert_info.is_expired) {
        inst->cert_expired_notified = false;
    }
}

static esp_err_t read_store_blob_alloc(
    const cockpit_store_ops_t *store,
    const char *key,
    uint8_t **out_buf,
    size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0u;
    size_t needed = 0u;
    esp_err_t err = store->get_blob(store->ctx, key, NULL, &needed);
    if (err != ESP_OK || needed == 0u) {
        return (err == ESP_OK) ? ESP_ERR_NOT_FOUND : err;
    }
    uint8_t *buf = (uint8_t *)cockpit_alloc_psram_preferred(needed);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t got = needed;
    err = store->get_blob(store->ctx, key, buf, &got);
    if (err != ESP_OK || got != needed) {
        cockpit_zeroize(buf, needed);
        cockpit_free(buf);
        return (err != ESP_OK) ? err : ESP_FAIL;
    }
    *out_buf = buf;
    *out_len = got;
    return ESP_OK;
}

#ifdef ESP_PLATFORM

#include "mbedtls/md.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"
#include "psa/crypto.h"

static bool pki_has_matching_dns_san(const mbedtls_x509_crt *leaf, const char *hostname)
{
    const size_t hlen = strlen(hostname);
    if (mbedtls_x509_crt_has_ext_type(leaf, MBEDTLS_X509_EXT_SUBJECT_ALT_NAME) == 0) {
        return false;
    }
    for (const mbedtls_x509_sequence *cur = &leaf->subject_alt_names; cur != NULL; cur = cur->next) {
        mbedtls_x509_subject_alternative_name san;
        if (cur->buf.p != NULL &&
            mbedtls_x509_parse_subject_alt_name(&cur->buf, &san) == 0 &&
            san.type == MBEDTLS_X509_SAN_DNS_NAME &&
            san.san.unstructured_name.len == hlen &&
            ascii_ci_eq((const char *)san.san.unstructured_name.p, hostname, hlen)) {
            return true;
        }
    }
    return false;
}

static bool pki_pubkeys_match_psa(const mbedtls_pk_context *a, const mbedtls_pk_context *b)
{
    if (mbedtls_pk_get_bitlen(a) != 256u || mbedtls_pk_get_bitlen(b) != 256u) {
        return false;
    }
    uint8_t der_a[160];
    uint8_t der_b[160];
    const int la = mbedtls_pk_write_pubkey_der(a, der_a, sizeof(der_a));
    const int lb = mbedtls_pk_write_pubkey_der(b, der_b, sizeof(der_b));
    if (la <= 0 || lb <= 0 || la != lb) {
        return false;
    }
    return (memcmp(der_a + sizeof(der_a) - (size_t)la,
                   der_b + sizeof(der_b) - (size_t)lb,
                   (size_t)la) == 0);
}

typedef struct {
    bool time_trusted;
} verify_cb_ctx_t;

static int verify_filter_cb(void *data, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)crt;
    (void)depth;
    const verify_cb_ctx_t *vctx = (const verify_cb_ctx_t *)data;
    if (vctx != NULL && !vctx->time_trusted) {
        *flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
    }
    return 0;
}

static bool pki_pubkeys_match_pem_cert(
    const uint8_t *cert_pem,
    size_t cert_len,
    const uint8_t *key_pem,
    size_t key_len)
{
    mbedtls_x509_crt crt;
    mbedtls_pk_context pk;
    mbedtls_x509_crt_init(&crt);
    mbedtls_pk_init(&pk);
    bool match = false;
    if (mbedtls_x509_crt_parse(&crt, cert_pem, cert_len) == 0 &&
        mbedtls_pk_parse_key(&pk, key_pem, key_len, NULL, 0) == 0) {
        match = pki_pubkeys_match_psa(&crt.pk, &pk);
    }
    mbedtls_pk_free(&pk);
    mbedtls_x509_crt_free(&crt);
    return match;
}

esp_err_t cockpit_pki_parse_cert_info(
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    bool time_trusted,
    uint32_t expiry_warning_days,
    int64_t now_utc_sec,
    esp_cockpit_cert_info_t *out_info)
{
    if (cert_pem == NULL || cert_pem_len < 2u || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));

    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    if (mbedtls_x509_crt_parse(&crt, cert_pem, cert_pem_len) != 0) {
        mbedtls_x509_crt_free(&crt);
        return ESP_ERR_INVALID_ARG;
    }

    for (const mbedtls_x509_name *n = &crt.subject; n != NULL; n = n->next) {
        if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &n->oid) == 0 && n->val.p != NULL) {
            const size_t cp = (n->val.len < 64u) ? n->val.len : 64u;
            memcpy(out_info->subject_cn, n->val.p, cp);
            out_info->subject_cn[cp] = '\0';
            break;
        }
    }
    for (const mbedtls_x509_sequence *cur = &crt.subject_alt_names; cur != NULL; cur = cur->next) {
        mbedtls_x509_subject_alternative_name san;
        if (cur->buf.p != NULL &&
            mbedtls_x509_parse_subject_alt_name(&cur->buf, &san) == 0 &&
            san.type == MBEDTLS_X509_SAN_DNS_NAME) {
            const size_t cp = (san.san.unstructured_name.len < 127u) ? san.san.unstructured_name.len : 127u;
            memcpy(out_info->san_dns, san.san.unstructured_name.p, cp);
            out_info->san_dns[cp] = '\0';
            break;
        }
    }

    out_info->not_before_unix = ymd_to_unix(
        crt.valid_from.year, crt.valid_from.mon, crt.valid_from.day,
        crt.valid_from.hour, crt.valid_from.min, crt.valid_from.sec);
    out_info->not_after_unix = ymd_to_unix(
        crt.valid_to.year, crt.valid_to.mon, crt.valid_to.day,
        crt.valid_to.hour, crt.valid_to.min, crt.valid_to.sec);
    apply_time_flags(out_info, time_trusted, expiry_warning_days, now_utc_sec);

    mbedtls_x509_crt_free(&crt);
    return ESP_OK;
}

static esp_err_t platform_generate_csr_with_key(
    const char *hostname,
    bool reuse_pending,
    const cockpit_store_ops_t *store,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len)
{
#if !defined(MBEDTLS_X509_CSR_WRITE_C)
    (void)hostname;
    (void)reuse_pending;
    (void)store;
    (void)out_csr_pem;
    (void)csr_capacity;
    (void)out_csr_len;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }

    psa_key_id_t key_id = 0;
    mbedtls_pk_context pk;
    mbedtls_x509write_csr req;
    mbedtls_pk_init(&pk);
    mbedtls_x509write_csr_init(&req);

    uint8_t *pend_pem = NULL;
    size_t pend_len = 0u;
    size_t pend_cap = 0u;
    bool loaded_existing = false;
    esp_err_t res = ESP_FAIL;

    if (reuse_pending && read_store_blob_alloc(store, COCKPIT_PKI_KEY_PEND, &pend_pem, &pend_len) == ESP_OK) {
        pend_cap = pend_len;
        if (mbedtls_pk_parse_key(&pk, pend_pem, pend_len, NULL, 0) == 0 &&
            mbedtls_pk_get_bitlen(&pk) == 256u) {
            loaded_existing = true;
        } else {
            mbedtls_pk_free(&pk);
            mbedtls_pk_init(&pk);
            cockpit_zeroize(pend_pem, pend_cap);
            cockpit_free(pend_pem);
            pend_pem = NULL;
            pend_len = 0u;
            pend_cap = 0u;
        }
    }

    if (!loaded_existing) {
        psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
        psa_set_key_bits(&attr, 256u);
        psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);

        if (psa_generate_key(&attr, &key_id) != PSA_SUCCESS ||
            mbedtls_pk_copy_from_psa(key_id, &pk) != 0) {
            psa_reset_key_attributes(&attr);
            goto cleanup;
        }
        psa_reset_key_attributes(&attr);

        pend_pem = (uint8_t *)cockpit_calloc_psram_preferred(COCKPIT_KEY_MAX_PEM_BYTES, 1u);
        if (pend_pem == NULL) {
            res = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        pend_cap = COCKPIT_KEY_MAX_PEM_BYTES;
        if (mbedtls_pk_write_key_pem(&pk, pend_pem, COCKPIT_KEY_MAX_PEM_BYTES) != 0) {
            goto cleanup;
        }
        pend_len = strlen((const char *)pend_pem) + 1u;

        res = store->set_blob(store->ctx, COCKPIT_PKI_KEY_PEND, pend_pem, pend_len);
        if (res == ESP_OK) {
            res = store->commit(store->ctx);
        }
        if (res != ESP_OK) {
            goto cleanup;
        }
    }

    char dn[96];
    (void)snprintf(dn, sizeof(dn), "CN=%s", hostname);
    mbedtls_x509_san_list san_entry;
    memset(&san_entry, 0, sizeof(san_entry));
    san_entry.node.type = MBEDTLS_X509_SAN_DNS_NAME;
    san_entry.node.san.unstructured_name.p = (unsigned char *)hostname;
    san_entry.node.san.unstructured_name.len = strlen(hostname);

    mbedtls_x509write_csr_set_md_alg(&req, MBEDTLS_MD_SHA256);
    mbedtls_x509write_csr_set_key(&req, &pk);
    if (mbedtls_x509write_csr_set_subject_name(&req, dn) != 0 ||
        mbedtls_x509write_csr_set_subject_alternative_name(&req, &san_entry) != 0 ||
        mbedtls_x509write_csr_pem(&req, (unsigned char *)out_csr_pem, csr_capacity) != 0) {
        res = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    *out_csr_len = strlen(out_csr_pem) + 1u;
    res = ESP_OK;

cleanup:
    if (pend_pem != NULL) {
        /* Wipe exact allocated capacity in case mbedtls_pk_write_key_pem() failed mid-write. */
        cockpit_zeroize(pend_pem, pend_cap);
        cockpit_free(pend_pem);
    }
    mbedtls_x509write_csr_free(&req);
    mbedtls_pk_free(&pk);
    if (key_id != 0) {
        (void)psa_destroy_key(key_id);
    }
    return res;
#endif /* MBEDTLS_X509_CSR_WRITE_C */
}

static esp_err_t platform_validate_candidate_cert(
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    const uint8_t *pend_key_pem,
    size_t pend_key_len,
    const uint8_t *ca_bundle_pem,
    size_t ca_bundle_len,
    const char *hostname,
    bool time_trusted)
{
    mbedtls_x509_crt chain;
    mbedtls_x509_crt ca;
    mbedtls_pk_context pend_pk;
    mbedtls_x509_crt_init(&chain);
    mbedtls_x509_crt_init(&ca);
    mbedtls_pk_init(&pend_pk);

    esp_err_t res = ESP_ERR_INVALID_ARG;
    if (mbedtls_x509_crt_parse(&chain, cert_pem, cert_pem_len) != 0) {
        goto cleanup;
    }
    if (mbedtls_x509_crt_parse(&ca, ca_bundle_pem, ca_bundle_len) != 0) {
        goto cleanup;
    }
    if (mbedtls_pk_parse_key(&pend_pk, pend_key_pem, pend_key_len, NULL, 0) != 0) {
        goto cleanup;
    }

    const int64_t nb = ymd_to_unix(
        chain.valid_from.year, chain.valid_from.mon, chain.valid_from.day,
        chain.valid_from.hour, chain.valid_from.min, chain.valid_from.sec);
    const int64_t na = ymd_to_unix(
        chain.valid_to.year, chain.valid_to.mon, chain.valid_to.day,
        chain.valid_to.hour, chain.valid_to.min, chain.valid_to.sec);
    if (na <= nb) {
        goto cleanup;
    }
    if (mbedtls_x509_crt_get_ca_istrue(&chain) != 0) {
        goto cleanup;
    }
    /* Mbed TLS 4.1.1 returns 0 when EKU extension is absent: require extension first! */
    if (mbedtls_x509_crt_has_ext_type(&chain, MBEDTLS_X509_EXT_EXTENDED_KEY_USAGE) == 0) {
        goto cleanup;
    }
    if (mbedtls_x509_crt_check_extended_key_usage(
            &chain, MBEDTLS_OID_SERVER_AUTH, sizeof(MBEDTLS_OID_SERVER_AUTH) - 1u) != 0) {
        goto cleanup;
    }
    if (!pki_has_matching_dns_san(&chain, hostname)) {
        goto cleanup;
    }
    if (!pki_pubkeys_match_psa(&chain.pk, &pend_pk)) {
        goto cleanup;
    }

    verify_cb_ctx_t vctx = { .time_trusted = time_trusted };
    uint32_t flags = 0u;
    if (mbedtls_x509_crt_verify(&chain, &ca, NULL, NULL, &flags, verify_filter_cb, &vctx) != 0 ||
        flags != 0u) {
        goto cleanup;
    }

    res = ESP_OK;

cleanup:
    mbedtls_pk_free(&pend_pk);
    mbedtls_x509_crt_free(&ca);
    mbedtls_x509_crt_free(&chain);
    return res;
}

#else /* Host implementation using OpenSSL 3 */

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

static int asn1_time_to_unix(const ASN1_TIME *t, int64_t *out)
{
    struct tm tm_val;
    memset(&tm_val, 0, sizeof(tm_val));
    if (ASN1_TIME_to_tm(t, &tm_val) != 1) {
        return 0;
    }
    *out = ymd_to_unix(
        tm_val.tm_year + 1900,
        tm_val.tm_mon + 1,
        tm_val.tm_mday,
        tm_val.tm_hour,
        tm_val.tm_min,
        tm_val.tm_sec);
    return 1;
}

static bool openssl_pubkeys_equal(EVP_PKEY *a, EVP_PKEY *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    return (EVP_PKEY_eq(a, b) == 1);
}

static bool openssl_has_matching_dns_san(X509 *leaf, const char *hostname)
{
    const size_t hlen = strlen(hostname);
    GENERAL_NAMES *sans = (GENERAL_NAMES *)X509_get_ext_d2i(leaf, NID_subject_alt_name, NULL, NULL);
    if (sans == NULL) {
        return false;
    }
    bool match = false;
    const int count = sk_GENERAL_NAME_num(sans);
    for (int i = 0; i < count; i++) {
        const GENERAL_NAME *gn = sk_GENERAL_NAME_value(sans, i);
        if (gn->type == GEN_DNS && gn->d.dNSName != NULL) {
            const unsigned char *s = ASN1_STRING_get0_data(gn->d.dNSName);
            const int slen = ASN1_STRING_length(gn->d.dNSName);
            if (slen > 0 && (size_t)slen == hlen &&
                memchr(s, '\0', (size_t)slen) == NULL &&
                ascii_ci_eq((const char *)s, hostname, hlen)) {
                match = true;
                break;
            }
        }
    }
    GENERAL_NAMES_free(sans);
    return match;
}

static X509 *openssl_parse_first_cert(const uint8_t *pem, size_t pem_len, STACK_OF(X509) **out_extras)
{
    if (out_extras != NULL) {
        *out_extras = NULL;
    }
    if (pem == NULL || pem_len < 2u || pem[pem_len - 1u] != '\0') {
        return NULL;
    }
    BIO *bio = BIO_new_mem_buf(pem, (int)(pem_len - 1u));
    if (bio == NULL) {
        return NULL;
    }
    X509 *leaf = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    if (leaf != NULL && out_extras != NULL) {
        STACK_OF(X509) *extras = sk_X509_new_null();
        X509 *extra = NULL;
        while ((extra = PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL) {
            (void)sk_X509_push(extras, extra);
        }
        *out_extras = extras;
    }
    BIO_free(bio);
    return leaf;
}

static bool pki_pubkeys_match_pem_cert(
    const uint8_t *cert_pem,
    size_t cert_len,
    const uint8_t *key_pem,
    size_t key_len)
{
    X509 *leaf = openssl_parse_first_cert(cert_pem, cert_len, NULL);
    if (leaf == NULL) {
        return false;
    }
    BIO *kbio = BIO_new_mem_buf(key_pem, (int)(key_len - 1u));
    EVP_PKEY *pkey = (kbio != NULL) ? PEM_read_bio_PrivateKey(kbio, NULL, NULL, NULL) : NULL;
    BIO_free(kbio);

    EVP_PKEY *cpub = X509_get_pubkey(leaf);
    const bool match = (pkey != NULL && cpub != NULL && openssl_pubkeys_equal(cpub, pkey));
    EVP_PKEY_free(cpub);
    EVP_PKEY_free(pkey);
    X509_free(leaf);
    return match;
}

esp_err_t cockpit_pki_parse_cert_info(
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    bool time_trusted,
    uint32_t expiry_warning_days,
    int64_t now_utc_sec,
    esp_cockpit_cert_info_t *out_info)
{
    if (cert_pem == NULL || cert_pem_len < 2u || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));

    X509 *leaf = openssl_parse_first_cert(cert_pem, cert_pem_len, NULL);
    if (leaf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    X509_NAME *subj = X509_get_subject_name(leaf);
    if (subj != NULL) {
        (void)X509_NAME_get_text_by_NID(subj, NID_commonName, out_info->subject_cn, sizeof(out_info->subject_cn));
    }
    GENERAL_NAMES *sans = (GENERAL_NAMES *)X509_get_ext_d2i(leaf, NID_subject_alt_name, NULL, NULL);
    if (sans != NULL) {
        for (int i = 0; i < sk_GENERAL_NAME_num(sans); i++) {
            const GENERAL_NAME *gn = sk_GENERAL_NAME_value(sans, i);
            if (gn->type == GEN_DNS && gn->d.dNSName != NULL) {
                const unsigned char *s = ASN1_STRING_get0_data(gn->d.dNSName);
                const int slen = ASN1_STRING_length(gn->d.dNSName);
                if (slen > 0) {
                    const size_t cp = ((size_t)slen < 127u) ? (size_t)slen : 127u;
                    memcpy(out_info->san_dns, s, cp);
                    out_info->san_dns[cp] = '\0';
                    break;
                }
            }
        }
        GENERAL_NAMES_free(sans);
    }

    (void)asn1_time_to_unix(X509_get0_notBefore(leaf), &out_info->not_before_unix);
    (void)asn1_time_to_unix(X509_get0_notAfter(leaf), &out_info->not_after_unix);
    apply_time_flags(out_info, time_trusted, expiry_warning_days, now_utc_sec);
    X509_free(leaf);
    return ESP_OK;
}

static int openssl_verify_cb_untrusted_time(int ok, X509_STORE_CTX *ctx)
{
    if (!ok) {
        const int err = X509_STORE_CTX_get_error(ctx);
        if (err == X509_V_ERR_CERT_HAS_EXPIRED || err == X509_V_ERR_CERT_NOT_YET_VALID) {
            return 1;
        }
    }
    return ok;
}

static esp_err_t platform_generate_csr_with_key(
    const char *hostname,
    bool reuse_pending,
    const cockpit_store_ops_t *store,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len)
{
    EVP_PKEY *pkey = NULL;
    uint8_t *pend_pem = NULL;
    size_t pend_len = 0u;
    size_t pend_cap = 0u;
    bool loaded_existing = false;
    esp_err_t res = ESP_FAIL;

    if (reuse_pending && read_store_blob_alloc(store, COCKPIT_PKI_KEY_PEND, &pend_pem, &pend_len) == ESP_OK) {
        pend_cap = pend_len;
        BIO *kb = BIO_new_mem_buf(pend_pem, (int)(pend_len - 1u));
        pkey = (kb != NULL) ? PEM_read_bio_PrivateKey(kb, NULL, NULL, NULL) : NULL;
        BIO_free(kb);
        if (pkey != NULL) {
            loaded_existing = true;
        } else {
            cockpit_zeroize(pend_pem, pend_cap);
            cockpit_free(pend_pem);
            pend_pem = NULL;
            pend_len = 0u;
            pend_cap = 0u;
        }
    }

    if (!loaded_existing) {
        EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
        if (kctx == NULL ||
            EVP_PKEY_keygen_init(kctx) != 1 ||
            EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx, NID_X9_62_prime256v1) != 1 ||
            EVP_PKEY_keygen(kctx, &pkey) != 1) {
            EVP_PKEY_CTX_free(kctx);
            goto cleanup;
        }
        EVP_PKEY_CTX_free(kctx);

        BIO *kb = BIO_new(BIO_s_mem());
        if (kb == NULL || PEM_write_bio_PrivateKey(kb, pkey, NULL, NULL, 0, NULL, NULL) != 1) {
            BIO_free(kb);
            goto cleanup;
        }
        char *raw = NULL;
        const long rlen = BIO_get_mem_data(kb, &raw);
        if (rlen <= 0 || (size_t)rlen + 1u > COCKPIT_KEY_MAX_PEM_BYTES) {
            if (raw != NULL && rlen > 0) {
                cockpit_zeroize(raw, (size_t)rlen);
            }
            BIO_free(kb);
            goto cleanup;
        }
        pend_len = (size_t)rlen + 1u;
        pend_pem = (uint8_t *)cockpit_alloc_psram_preferred(pend_len);
        if (pend_pem == NULL) {
            cockpit_zeroize(raw, (size_t)rlen);
            BIO_free(kb);
            res = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        pend_cap = pend_len;
        memcpy(pend_pem, raw, (size_t)rlen);
        pend_pem[rlen] = '\0';
        cockpit_zeroize(raw, (size_t)rlen);
        BIO_free(kb);

        res = store->set_blob(store->ctx, COCKPIT_PKI_KEY_PEND, pend_pem, pend_len);
        if (res == ESP_OK) {
            res = store->commit(store->ctx);
        }
        if (res != ESP_OK) {
            goto cleanup;
        }
    }

    X509_REQ *req = X509_REQ_new();
    X509_NAME *name = X509_REQ_get_subject_name(req);
    (void)X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)hostname, -1, -1, 0);

    STACK_OF(X509_EXTENSION) *exts = sk_X509_EXTENSION_new_null();
    char san_val[96];
    (void)snprintf(san_val, sizeof(san_val), "DNS:%s", hostname);
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, NULL, NID_subject_alt_name, san_val);
    if (ext != NULL) {
        (void)sk_X509_EXTENSION_push(exts, ext);
        (void)X509_REQ_add_extensions(req, exts);
    }
    sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);

    if (X509_REQ_set_pubkey(req, pkey) != 1 ||
        X509_REQ_sign(req, pkey, EVP_sha256()) <= 0) {
        X509_REQ_free(req);
        goto cleanup;
    }

    BIO *cb = BIO_new(BIO_s_mem());
    if (cb == NULL || PEM_write_bio_X509_REQ(cb, req) != 1) {
        BIO_free(cb);
        X509_REQ_free(req);
        goto cleanup;
    }
    char *cdata = NULL;
    const long clen = BIO_get_mem_data(cb, &cdata);
    if (clen <= 0 || (size_t)clen + 1u > csr_capacity) {
        BIO_free(cb);
        X509_REQ_free(req);
        res = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }
    memcpy(out_csr_pem, cdata, (size_t)clen);
    out_csr_pem[clen] = '\0';
    *out_csr_len = (size_t)clen + 1u;
    BIO_free(cb);
    X509_REQ_free(req);
    res = ESP_OK;

cleanup:
    if (pend_pem != NULL) {
        cockpit_zeroize(pend_pem, pend_cap);
        cockpit_free(pend_pem);
    }
    EVP_PKEY_free(pkey);
    return res;
}

static esp_err_t platform_validate_candidate_cert(
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    const uint8_t *pend_key_pem,
    size_t pend_key_len,
    const uint8_t *ca_bundle_pem,
    size_t ca_bundle_len,
    const char *hostname,
    bool time_trusted)
{
    STACK_OF(X509) *extras = NULL;
    X509 *leaf = openssl_parse_first_cert(cert_pem, cert_pem_len, &extras);
    X509_STORE *xstore = NULL;
    X509_STORE_CTX *sctx = NULL;
    EVP_PKEY *pend_pk = NULL;
    EVP_PKEY *leaf_pk = NULL;
    esp_err_t res = ESP_ERR_INVALID_ARG;

    if (leaf == NULL) {
        goto cleanup;
    }

    int64_t nb = 0, na = 0;
    if (!asn1_time_to_unix(X509_get0_notBefore(leaf), &nb) ||
        !asn1_time_to_unix(X509_get0_notAfter(leaf), &na) ||
        na <= nb) {
        goto cleanup;
    }

    /* Require non-CA leaf. */
    if (X509_check_ca(leaf) != 0) {
        goto cleanup;
    }

    /* Require explicit EKU extension containing id-kp-serverAuth. */
    EXTENDED_KEY_USAGE *eku = (EXTENDED_KEY_USAGE *)X509_get_ext_d2i(leaf, NID_ext_key_usage, NULL, NULL);
    if (eku == NULL) {
        goto cleanup;
    }
    bool has_server_auth = false;
    for (int i = 0; i < sk_ASN1_OBJECT_num(eku); i++) {
        if (OBJ_obj2nid(sk_ASN1_OBJECT_value(eku, i)) == NID_server_auth) {
            has_server_auth = true;
            break;
        }
    }
    EXTENDED_KEY_USAGE_free(eku);
    if (!has_server_auth) {
        goto cleanup;
    }

    if (!openssl_has_matching_dns_san(leaf, hostname)) {
        goto cleanup;
    }

    BIO *kb = BIO_new_mem_buf(pend_key_pem, (int)(pend_key_len - 1u));
    pend_pk = (kb != NULL) ? PEM_read_bio_PrivateKey(kb, NULL, NULL, NULL) : NULL;
    BIO_free(kb);
    leaf_pk = X509_get_pubkey(leaf);
    if (pend_pk == NULL || leaf_pk == NULL || !openssl_pubkeys_equal(leaf_pk, pend_pk)) {
        goto cleanup;
    }

    xstore = X509_STORE_new();
    BIO *cbio = BIO_new_mem_buf(ca_bundle_pem, (int)(ca_bundle_len - 1u));
    if (xstore == NULL || cbio == NULL) {
        BIO_free(cbio);
        goto cleanup;
    }
    int ca_loaded = 0;
    X509 *ca_crt = NULL;
    while ((ca_crt = PEM_read_bio_X509(cbio, NULL, NULL, NULL)) != NULL) {
        if (X509_STORE_add_cert(xstore, ca_crt) == 1) {
            ca_loaded++;
        }
        X509_free(ca_crt);
    }
    BIO_free(cbio);
    if (ca_loaded == 0) {
        goto cleanup;
    }
    if (!time_trusted) {
        X509_STORE_set_verify_cb(xstore, openssl_verify_cb_untrusted_time);
    }

    sctx = X509_STORE_CTX_new();
    if (sctx == NULL || X509_STORE_CTX_init(sctx, xstore, leaf, extras) != 1) {
        goto cleanup;
    }
    if (X509_verify_cert(sctx) != 1) {
        goto cleanup;
    }

    res = ESP_OK;

cleanup:
    X509_STORE_CTX_free(sctx);
    X509_STORE_free(xstore);
    EVP_PKEY_free(leaf_pk);
    EVP_PKEY_free(pend_pk);
    sk_X509_pop_free(extras, X509_free);
    X509_free(leaf);
    return res;
}

#endif /* ESP_PLATFORM */

esp_err_t cockpit_pki_load_active_identity(
    esp_cockpit_handle_t inst,
    uint8_t **out_cert_pem,
    size_t *out_cert_len,
    uint8_t **out_key_pem,
    size_t *out_key_len)
{
    if (inst == NULL || out_cert_pem == NULL || out_cert_len == NULL ||
        out_key_pem == NULL || out_key_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_cert_pem = NULL;
    *out_cert_len = 0u;
    *out_key_pem = NULL;
    *out_key_len = 0u;

    uint8_t *cert = NULL;
    size_t cert_len = 0u;
    uint8_t *key = NULL;
    size_t key_len = 0u;

    cockpit_mutex_lock(&inst->nvs_audit_lock);
    if (inst->has_store) {
        uint8_t slot = 0u;
        uint32_t gen = 0u;
        if (load_meta_safe(&inst->store, &slot, &gen) && (slot == 1u || slot == 2u)) {
            const char *ckey = (slot == 1u) ? COCKPIT_PKI_KEY_CA : COCKPIT_PKI_KEY_CB;
            const char *kkey = (slot == 1u) ? COCKPIT_PKI_KEY_KA : COCKPIT_PKI_KEY_KB;
            if (read_store_blob_alloc(&inst->store, ckey, &cert, &cert_len) != ESP_OK ||
                read_store_blob_alloc(&inst->store, kkey, &key, &key_len) != ESP_OK) {
                cockpit_free(cert);
                if (key != NULL) {
                    cockpit_zeroize(key, key_len);
                }
                cockpit_free(key);
                cert = NULL;
                key = NULL;
                cert_len = 0u;
                key_len = 0u;
            }
        }
    }

    if (cert == NULL && inst->cfg.tls.initial_cert_pem != NULL) {
        cert = cockpit_memdup(inst->cfg.tls.initial_cert_pem, inst->cfg.tls.initial_cert_pem_len);
        cert_len = inst->cfg.tls.initial_cert_pem_len;
        key = cockpit_memdup(inst->cfg.tls.initial_key_pem, inst->cfg.tls.initial_key_pem_len);
        key_len = inst->cfg.tls.initial_key_pem_len;
    }

    bool has_pending = false;
    if (inst->has_store) {
        uint8_t *pend = NULL;
        size_t pend_len = 0u;
        if (read_store_blob_alloc(&inst->store, COCKPIT_PKI_KEY_PEND, &pend, &pend_len) == ESP_OK) {
            if (cert != NULL && pki_pubkeys_match_pem_cert(cert, cert_len, pend, pend_len)) {
                /* Clean up leftover pend_key after a crash right after cert_meta commit. */
                (void)inst->store.erase_key(inst->store.ctx, COCKPIT_PKI_KEY_PEND);
                (void)inst->store.commit(inst->store.ctx);
            } else {
                has_pending = true;
            }
            cockpit_zeroize(pend, pend_len);
            cockpit_free(pend);
        }
    }
    cockpit_mutex_unlock(&inst->nvs_audit_lock);

    esp_cockpit_cert_info_t info;
    memset(&info, 0, sizeof(info));
    bool usable = false;
    bool locked = true;
    cockpit_mutex_lock(&inst->state_lock);
    const bool trusted = inst->time_trusted;
    cockpit_mutex_unlock(&inst->state_lock);

    if (cert != NULL && key != NULL) {
        if (cockpit_pki_parse_cert_info(
                cert, cert_len, trusted, inst->cfg.tls.expiry_warning_days,
                cockpit_time_utc_sec(), &info) == ESP_OK) {
            usable = true;
            locked = info.is_expired;
        }
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->cert_info = info;
    inst->has_pending_csr = has_pending;
    inst->identity_usable = usable;
    inst->https_locked = locked;
    cockpit_mutex_unlock(&inst->state_lock);

    if (!usable) {
        cockpit_free(cert);
        if (key != NULL) {
            cockpit_zeroize(key, key_len);
        }
        cockpit_free(key);
        return ESP_ERR_NOT_FOUND;
    }

    *out_cert_pem = cert;
    *out_cert_len = cert_len;
    *out_key_pem = key;
    *out_key_len = key_len;
    return ESP_OK;
}

esp_err_t cockpit_pki_generate_csr(
    esp_cockpit_handle_t inst,
    bool reuse_pending,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len)
{
    if (inst == NULL || out_csr_pem == NULL || csr_capacity == 0u || out_csr_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->nvs_audit_lock);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (inst->has_store) {
        err = platform_generate_csr_with_key(
            inst->cfg.tls.device_hostname,
            reuse_pending,
            &inst->store,
            out_csr_pem,
            csr_capacity,
            out_csr_len);
    } else {
#ifdef ESP_PLATFORM
        cockpit_nvs_store_t tmp_nvs;
        cockpit_store_ops_t tmp_ops;
        const esp_err_t oerr = cockpit_nvs_store_open(
            &tmp_nvs, inst->cfg.tls.storage_partition, inst->cfg.tls.storage_namespace, &tmp_ops);
        if (oerr == ESP_OK) {
            err = platform_generate_csr_with_key(
                inst->cfg.tls.device_hostname,
                reuse_pending,
                &tmp_ops,
                out_csr_pem,
                csr_capacity,
                out_csr_len);
            cockpit_nvs_store_close(&tmp_nvs);
        } else {
            err = oerr;
        }
#endif
    }
    cockpit_mutex_unlock(&inst->nvs_audit_lock);

    if (err == ESP_OK) {
        cockpit_mutex_lock(&inst->state_lock);
        inst->has_pending_csr = true;
        cockpit_mutex_unlock(&inst->state_lock);
    }
    return err;
}

esp_err_t cockpit_pki_import_certificate_ex(
    esp_cockpit_handle_t inst,
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    bool authenticated_admin)
{
    if (inst == NULL || cert_pem == NULL || cert_pem_len < 2u ||
        cert_pem[cert_pem_len - 1u] != '\0' ||
        memchr(cert_pem, '\0', cert_pem_len - 1u) != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cert_pem_len > COCKPIT_CERT_MAX_PEM_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (inst->cfg.tls.ca_bundle_pem == NULL || inst->cfg.tls.ca_bundle_pem_len < 2u) {
        return ESP_ERR_INVALID_STATE;
    }

    cockpit_mutex_lock(&inst->state_lock);
    const bool time_trusted = inst->time_trusted;
    cockpit_mutex_unlock(&inst->state_lock);

    cockpit_mutex_lock(&inst->nvs_audit_lock);
    const cockpit_store_ops_t *active_store = NULL;
#ifdef ESP_PLATFORM
    cockpit_nvs_store_t tmp_nvs;
    cockpit_store_ops_t tmp_ops;
    bool opened_tmp = false;
#endif
    if (inst->has_store) {
        active_store = &inst->store;
    } else {
#ifdef ESP_PLATFORM
        const esp_err_t oerr = cockpit_nvs_store_open(
            &tmp_nvs, inst->cfg.tls.storage_partition, inst->cfg.tls.storage_namespace, &tmp_ops);
        if (oerr == ESP_OK) {
            opened_tmp = true;
            active_store = &tmp_ops;
        } else {
            cockpit_mutex_unlock(&inst->nvs_audit_lock);
            return oerr;
        }
#else
        cockpit_mutex_unlock(&inst->nvs_audit_lock);
        return ESP_ERR_INVALID_STATE;
#endif
    }

    uint8_t *pend_pem = NULL;
    size_t pend_len = 0u;
    esp_err_t err = read_store_blob_alloc(active_store, COCKPIT_PKI_KEY_PEND, &pend_pem, &pend_len);
    if (err != ESP_OK) {
#ifdef ESP_PLATFORM
        if (opened_tmp) {
            cockpit_nvs_store_close(&tmp_nvs);
        }
#endif
        cockpit_mutex_unlock(&inst->nvs_audit_lock);
        return (err == ESP_ERR_NO_MEM) ? ESP_ERR_NO_MEM : ESP_ERR_NOT_FOUND;
    }

    err = platform_validate_candidate_cert(
        cert_pem,
        cert_pem_len,
        pend_pem,
        pend_len,
        inst->cfg.tls.ca_bundle_pem,
        inst->cfg.tls.ca_bundle_pem_len,
        inst->cfg.tls.device_hostname,
        time_trusted);
    if (err != ESP_OK) {
        cockpit_zeroize(pend_pem, pend_len);
        cockpit_free(pend_pem);
#ifdef ESP_PLATFORM
        if (opened_tmp) {
            cockpit_nvs_store_close(&tmp_nvs);
        }
#endif
        cockpit_mutex_unlock(&inst->nvs_audit_lock);
        return ESP_ERR_INVALID_ARG;
    }

    err = cockpit_pki_promote_cert_ab(active_store, cert_pem, cert_pem_len, pend_pem, pend_len);
    cockpit_zeroize(pend_pem, pend_len);
    cockpit_free(pend_pem);

    if (err == ESP_OK) {
        if (inst->audit_ctx.initialized) {
            (void)cockpit_audit_record(
                &inst->audit_ctx,
                ESP_COCKPIT_AUDIT_CERT_ROTATED,
                authenticated_admin,
                time_trusted,
                time_trusted ? cockpit_time_utc_sec() : 0,
                cockpit_time_us());
        }
#ifdef ESP_PLATFORM
        else if (opened_tmp) {
#if CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT
            cockpit_audit_ctx_t tmp_audit;
            if (cockpit_audit_init(&tmp_audit, active_store, CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY) == ESP_OK) {
                (void)cockpit_audit_record(
                    &tmp_audit,
                    ESP_COCKPIT_AUDIT_CERT_ROTATED,
                    authenticated_admin,
                    time_trusted,
                    time_trusted ? cockpit_time_utc_sec() : 0,
                    cockpit_time_us());
                (void)cockpit_audit_flush(&tmp_audit);
            }
#endif
        }
#endif
    }
#ifdef ESP_PLATFORM
    if (opened_tmp) {
        cockpit_nvs_store_close(&tmp_nvs);
    }
#endif
    cockpit_mutex_unlock(&inst->nvs_audit_lock);

    if (err != ESP_OK) {
        return err;
    }

    esp_cockpit_cert_info_t info;
    if (cockpit_pki_parse_cert_info(
            cert_pem, cert_pem_len, time_trusted,
            inst->cfg.tls.expiry_warning_days, cockpit_time_utc_sec(), &info) == ESP_OK) {
        cockpit_mutex_lock(&inst->state_lock);
        inst->cert_info = info;
        inst->has_pending_csr = false;
        inst->identity_usable = true;
        /* Recompute expiry/https_locked from live time_trusted rather than the pre-lock snapshot. */
        cockpit_pki_refresh_time_status_locked(inst, cockpit_time_utc_sec());
        cockpit_mutex_unlock(&inst->state_lock);
    }

    return ESP_OK;
}

esp_err_t cockpit_pki_import_certificate(
    esp_cockpit_handle_t inst,
    const uint8_t *cert_pem,
    size_t cert_pem_len)
{
    return cockpit_pki_import_certificate_ex(inst, cert_pem, cert_pem_len, true);
}
