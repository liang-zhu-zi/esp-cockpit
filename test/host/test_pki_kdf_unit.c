#include <string.h>
#include <time.h>
#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "esp_cockpit_test_fi.h"
#include "mock_store.h"
#include "security/esp_cockpit_kdf.h"
#include "security/esp_cockpit_pki.h"

extern const uint8_t esp_cockpit_weak_passwords_ecwp_host[];
extern const size_t esp_cockpit_weak_passwords_ecwp_host_len;

typedef struct {
    EVP_PKEY *pkey;
    X509 *cert;
    char pem[4096];
    size_t pem_len; /* Includes trailing NUL */
} test_ca_t;

static void x509_to_pem_buf(X509 *crt, char *buf, size_t cap, size_t *out_len)
{
    BIO *b = BIO_new(BIO_s_mem());
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL_INT(1, PEM_write_bio_X509(b, crt));
    char *data = NULL;
    const long len = BIO_get_mem_data(b, &data);
    TEST_ASSERT_GREATER_THAN_INT(0, (int)len);
    TEST_ASSERT_LESS_THAN_size_t(cap, (size_t)len + 1u);
    memcpy(buf, data, (size_t)len);
    buf[len] = '\0';
    *out_len = (size_t)len + 1u;
    BIO_free(b);
}

static EVP_PKEY *gen_p256_key(void)
{
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    TEST_ASSERT_NOT_NULL(kctx);
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_keygen_init(kctx));
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx, NID_X9_62_prime256v1));
    EVP_PKEY *pk = NULL;
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_keygen(kctx, &pk));
    EVP_PKEY_CTX_free(kctx);
    return pk;
}

static void add_ext(X509 *cert, X509 *issuer, int nid, const char *val)
{
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, cert, NULL, NULL, 0);
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, &ctx, nid, val);
    TEST_ASSERT_NOT_NULL(ext);
    TEST_ASSERT_EQUAL_INT(1, X509_add_ext(cert, ext, -1));
    X509_EXTENSION_free(ext);
}

static void make_test_ca(test_ca_t *ca, const char *cn)
{
    memset(ca, 0, sizeof(*ca));
    ca->pkey = gen_p256_key();
    ca->cert = X509_new();
    TEST_ASSERT_NOT_NULL(ca->cert);
    TEST_ASSERT_EQUAL_INT(1, X509_set_version(ca->cert, 2));
    ASN1_INTEGER_set(X509_get_serialNumber(ca->cert), 1);
    X509_gmtime_adj(X509_get_notBefore(ca->cert), -3600);
    X509_gmtime_adj(X509_get_notAfter(ca->cert), 86400 * 365);
    X509_NAME *name = X509_get_subject_name(ca->cert);
    TEST_ASSERT_EQUAL_INT(1, X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC, (const unsigned char *)cn, -1, -1, 0));
    TEST_ASSERT_EQUAL_INT(1, X509_set_issuer_name(ca->cert, name));
    TEST_ASSERT_EQUAL_INT(1, X509_set_pubkey(ca->cert, ca->pkey));
    add_ext(ca->cert, ca->cert, NID_basic_constraints, "critical,CA:TRUE");
    add_ext(ca->cert, ca->cert, NID_key_usage, "critical,keyCertSign,cRLSign");
    TEST_ASSERT_GREATER_THAN_INT(0, X509_sign(ca->cert, ca->pkey, EVP_sha256()));
    x509_to_pem_buf(ca->cert, ca->pem, sizeof(ca->pem), &ca->pem_len);
}

static void free_test_ca(test_ca_t *ca)
{
    X509_free(ca->cert);
    EVP_PKEY_free(ca->pkey);
    memset(ca, 0, sizeof(*ca));
}

static void sign_leaf_from_csr(
    const test_ca_t *ca,
    const char *csr_pem,
    EVP_PKEY *override_pubkey,
    const char *san_dns,
    bool include_eku,
    bool is_ca,
    long nb_offset_sec,
    long na_offset_sec,
    char *out_pem,
    size_t out_cap,
    size_t *out_len)
{
    BIO *b = BIO_new_mem_buf(csr_pem, -1);
    X509_REQ *req = PEM_read_bio_X509_REQ(b, NULL, NULL, NULL);
    BIO_free(b);
    TEST_ASSERT_NOT_NULL(req);

    EVP_PKEY *req_pk = (override_pubkey != NULL) ? override_pubkey : X509_REQ_get_pubkey(req);
    TEST_ASSERT_NOT_NULL(req_pk);

    X509 *crt = X509_new();
    TEST_ASSERT_NOT_NULL(crt);
    TEST_ASSERT_EQUAL_INT(1, X509_set_version(crt, 2));
    ASN1_INTEGER_set(X509_get_serialNumber(crt), 42);
    X509_gmtime_adj(X509_get_notBefore(crt), nb_offset_sec);
    X509_gmtime_adj(X509_get_notAfter(crt), na_offset_sec);
    TEST_ASSERT_EQUAL_INT(1, X509_set_subject_name(crt, X509_REQ_get_subject_name(req)));
    TEST_ASSERT_EQUAL_INT(1, X509_set_issuer_name(crt, X509_get_subject_name(ca->cert)));
    TEST_ASSERT_EQUAL_INT(1, X509_set_pubkey(crt, req_pk));
    add_ext(crt, ca->cert, NID_basic_constraints, is_ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
    if (include_eku) {
        add_ext(crt, ca->cert, NID_ext_key_usage, "serverAuth");
    }
    if (san_dns != NULL) {
        char san_val[128];
        (void)snprintf(san_val, sizeof(san_val), "DNS:%s", san_dns);
        add_ext(crt, ca->cert, NID_subject_alt_name, san_val);
    }
    TEST_ASSERT_GREATER_THAN_INT(0, X509_sign(crt, ca->pkey, EVP_sha256()));
    x509_to_pem_buf(crt, out_pem, out_cap, out_len);

    X509_free(crt);
    if (override_pubkey == NULL) {
        EVP_PKEY_free(req_pk);
    }
    X509_REQ_free(req);
}

static esp_cockpit_handle_t make_pki_instance(mock_store_t *ms, const test_ca_t *ca)
{
    mock_store_init(ms);
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "cockpit-test.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = (const uint8_t *)ca->pem;
    cfg.tls.ca_bundle_pem_len = ca->pem_len;

    static const esp_cockpit_app_descriptor_t k_app = {
        .namespace_id = "com.acme.pkitest",
        .clusters = NULL,
        .cluster_count = 0u,
        .methods = NULL,
        .method_count = 0u,
        .capabilities = NULL,
        .capability_count = 0u,
        .app_error_first = 0,
        .app_error_last = 0,
    };

    esp_cockpit_handle_t inst = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &k_app, &inst));
    inst->store = mock_store_ops(ms);
    inst->has_store = true;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_init(&inst->audit_ctx, &inst->store, 8u));
    return inst;
}

void setUp(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
}

void tearDown(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
}

static void test_pbkdf2_rfc6070_and_kdf_cred(void)
{
    /* RFC 7914 / RFC 6070-style SHA-256 test vectors. */
    static const uint8_t k_expect_c1[32] = {
        0x12, 0x0f, 0xb6, 0xcf, 0xfc, 0xf8, 0xb3, 0x2c,
        0x43, 0xe7, 0x22, 0x52, 0x56, 0xc4, 0xf8, 0x37,
        0xa8, 0x65, 0x48, 0xc9, 0x2c, 0xcc, 0x35, 0x48,
        0x08, 0x05, 0x98, 0x7c, 0xb7, 0x0b, 0xe1, 0x7b,
    };
    static const uint8_t k_expect_c4096[32] = {
        0xc5, 0xe4, 0x78, 0xd5, 0x92, 0x88, 0xc8, 0x41,
        0xaa, 0x53, 0x0d, 0xb6, 0x84, 0x5c, 0x4c, 0x8d,
        0x96, 0x28, 0x93, 0xa0, 0x01, 0xce, 0x4e, 0x11,
        0xa4, 0x96, 0x38, 0x73, 0xaa, 0x98, 0x13, 0x4a,
    };

    uint8_t dk[32];
    volatile bool cancel = false;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pbkdf2_hmac_sha256(
        (const uint8_t *)"password", 8u, (const uint8_t *)"salt", 4u, 1u, &cancel, dk));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(k_expect_c1, dk, 32u);

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pbkdf2_hmac_sha256(
        (const uint8_t *)"password", 8u, (const uint8_t *)"salt", 4u, 4096u, &cancel, dk));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(k_expect_c4096, dk, 32u);

    cancel = true;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, cockpit_pbkdf2_hmac_sha256(
        (const uint8_t *)"password", 8u, (const uint8_t *)"salt", 4u, 10000u, &cancel, dk));

    /* kdf_cred encode + constant-time verify. */
    cancel = false;
    uint8_t cred[COCKPIT_KDF_CRED_BYTES];
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_kdf_create_cred("CorrectHorse#99", 15u, 1000u, &cancel, cred));
    bool match = false;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_kdf_verify_cred(cred, sizeof(cred), "CorrectHorse#99", 15u, &cancel, &match));
    TEST_ASSERT_TRUE(match);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_kdf_verify_cred(cred, sizeof(cred), "WrongPassword#1", 15u, &cancel, &match));
    TEST_ASSERT_FALSE(match);

    /* Iteration count sanity bounds (reject 0, below min, and above max). */
    uint8_t bad_cred[COCKPIT_KDF_CRED_BYTES];
    memcpy(bad_cred, cred, sizeof(bad_cred));
    cockpit_write_le32(bad_cred + 4u, 0u);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_kdf_verify_cred(bad_cred, sizeof(bad_cred), "CorrectHorse#99", 15u, &cancel, &match));
    cockpit_write_le32(bad_cred + 4u, COCKPIT_KDF_MIN_VERIFY_ITERATIONS - 1u);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_kdf_verify_cred(bad_cred, sizeof(bad_cred), "CorrectHorse#99", 15u, &cancel, &match));
    cockpit_write_le32(bad_cred + 4u, COCKPIT_KDF_MAX_VERIFY_ITERATIONS + 1u);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_kdf_verify_cred(bad_cred, sizeof(bad_cred), "CorrectHorse#99", 15u, &cancel, &match));
}

static void test_cert_meta_codec_and_crc(void)
{
    uint8_t raw[COCKPIT_CERT_META_BYTES];
    cockpit_pki_encode_cert_meta(2u, 7u, raw);
    uint8_t slot = 0u;
    uint32_t gen = 0u;
    TEST_ASSERT_TRUE(cockpit_pki_decode_cert_meta(raw, &slot, &gen));
    TEST_ASSERT_EQUAL_UINT8(2u, slot);
    TEST_ASSERT_EQUAL_UINT32(7u, gen);

    /* Tampering fails CRC check. */
    raw[0x08] ^= 0x01u;
    TEST_ASSERT_FALSE(cockpit_pki_decode_cert_meta(raw, &slot, &gen));
}

static bool csr_pubkeys_equal(const char *csr_a, const char *csr_b)
{
    BIO *ba = BIO_new_mem_buf(csr_a, -1);
    BIO *bb = BIO_new_mem_buf(csr_b, -1);
    X509_REQ *ra = (ba != NULL) ? PEM_read_bio_X509_REQ(ba, NULL, NULL, NULL) : NULL;
    X509_REQ *rb = (bb != NULL) ? PEM_read_bio_X509_REQ(bb, NULL, NULL, NULL) : NULL;
    EVP_PKEY *pa = (ra != NULL) ? X509_REQ_get_pubkey(ra) : NULL;
    EVP_PKEY *pb = (rb != NULL) ? X509_REQ_get_pubkey(rb) : NULL;
    const bool eq = (pa != NULL && pb != NULL && EVP_PKEY_eq(pa, pb) == 1);
    EVP_PKEY_free(pb);
    EVP_PKEY_free(pa);
    X509_REQ_free(rb);
    X509_REQ_free(ra);
    BIO_free(bb);
    BIO_free(ba);
    return eq;
}

static void test_csr_reuse_and_cert_import_validation(void)
{
    test_ca_t good_ca, bad_ca;
    make_test_ca(&good_ca, "Good CA");
    make_test_ca(&bad_ca, "Bad CA");

    mock_store_t ms;
    esp_cockpit_handle_t inst = make_pki_instance(&ms, &good_ca);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_set_time_trusted(inst, true));

    /* Importing without pending CSR returns ESP_ERR_NOT_FOUND. */
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND,
        esp_cockpit_import_certificate(inst, (const uint8_t *)good_ca.pem, good_ca.pem_len));

    /* Generate CSR via public API and verify idempotent reuse preserves key/CSR. */
    char csr1[2048], csr2[2048], csr3[2048];
    size_t l1 = 0u, l2 = 0u, l3 = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_generate_csr(inst, csr1, sizeof(csr1), &l1));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pki_generate_csr(inst, true, csr2, sizeof(csr2), &l2));
    TEST_ASSERT_TRUE(csr_pubkeys_equal(csr1, csr2));

    /* reuse_pending=false rotates pending key. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pki_generate_csr(inst, false, csr3, sizeof(csr3), &l3));
    TEST_ASSERT_FALSE(csr_pubkeys_equal(csr1, csr3));

    char leaf_pem[4096];
    size_t leaf_len = 0u;
    EVP_PKEY *other_key = gen_p256_key();

    /* Reject wrong CA. */
    sign_leaf_from_csr(&bad_ca, csr3, NULL, "cockpit-test.local", true, false, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject wrong DNS SAN. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, "other.local", true, false, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject CN-only without DNS SAN. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, NULL, true, false, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject missing ServerAuth EKU. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, "cockpit-test.local", false, false, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject CA:TRUE leaf. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, "cockpit-test.local", true, true, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject wrong public key. */
    sign_leaf_from_csr(&good_ca, csr3, other_key, "cockpit-test.local", true, false, -3600, 86400, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject not_after <= not_before. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, "cockpit-test.local", true, false, 3600, 3600, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    /* Reject expired cert when time_trusted == true, accept when time_trusted == false. */
    sign_leaf_from_csr(&good_ca, csr3, NULL, "cockpit-test.local", true, false, -7200, -3600, leaf_pem, sizeof(leaf_pem), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_set_time_trusted(inst, false));
    /* Bad CA must still fail even when time_trusted == false. */
    char bad_exp_pem[4096];
    size_t bad_exp_len = 0u;
    sign_leaf_from_csr(&bad_ca, csr3, NULL, "cockpit-test.local", true, false, -7200, -3600, bad_exp_pem, sizeof(bad_exp_pem), &bad_exp_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)bad_exp_pem, bad_exp_len));

    /* Valid chain with expired window succeeds when time_trusted == false. */
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_pem, leaf_len));
    TEST_ASSERT_FALSE(mock_store_has_key(&ms, COCKPIT_PKI_KEY_PEND));
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, COCKPIT_PKI_KEY_META));

    /* Confirm cert_rotated audit event recorded. */
    esp_cockpit_audit_entry_t entries[4];
    size_t count = 0u;
    uint64_t dropped = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_read_entries(&inst->audit_ctx, 0u, entries, 4u, &count, &dropped));
    TEST_ASSERT_EQUAL_size_t(1u, count);
    TEST_ASSERT_EQUAL(ESP_COCKPIT_AUDIT_CERT_ROTATED, entries[0].event_type);

    EVP_PKEY_free(other_key);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
    free_test_ca(&good_ca);
    free_test_ca(&bad_ca);
}

static void test_fi05_ab_cert_swap_power_loss_and_stale_pend_cleanup(void)
{
    test_ca_t ca;
    make_test_ca(&ca, "Swap CA");
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_pki_instance(&ms, &ca);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_set_time_trusted(inst, true));

    /* Install initial cert into slot A. */
    char csr_a[2048], leaf_a[4096];
    size_t csr_a_len = 0u, leaf_a_len = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_generate_csr(inst, csr_a, sizeof(csr_a), &csr_a_len));
    sign_leaf_from_csr(&ca, csr_a, NULL, "cockpit-test.local", true, false, -3600, 86400, leaf_a, sizeof(leaf_a), &leaf_a_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_a, leaf_a_len));

    /* FI-05 Step 1: crash after writing inactive slot B, before cert_meta commit. */
    char csr_b[2048], leaf_b[4096];
    size_t csr_b_len = 0u, leaf_b_len = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_generate_csr(inst, csr_b, sizeof(csr_b), &csr_b_len));
    sign_leaf_from_csr(&ca, csr_b, NULL, "cockpit-test.local", true, false, -3600, 172800, leaf_b, sizeof(leaf_b), &leaf_b_len);

    esp_cockpit_test_fi_arm_countdown(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        0u,
        true);
    TEST_ASSERT_EQUAL(ESP_FAIL, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_b, leaf_b_len));

    /* Active identity must still be cert A and pend_key still present. */
    uint8_t *acert = NULL, *akey = NULL;
    size_t acert_len = 0u, akey_len = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pki_load_active_identity(inst, &acert, &acert_len, &akey, &akey_len));
    TEST_ASSERT_EQUAL_STRING(leaf_a, (const char *)acert);
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, COCKPIT_PKI_KEY_PEND));
    cockpit_free(acert);
    cockpit_zeroize(akey, akey_len);
    cockpit_free(akey);

    /* FI-05 Step 2: crash after flipping cert_meta to slot B, before erasing pend_key. */
    esp_cockpit_test_fi_arm_countdown(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_CERT_PROMOTE,
        1u,
        true);
    TEST_ASSERT_EQUAL(ESP_FAIL, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf_b, leaf_b_len));
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, COCKPIT_PKI_KEY_PEND));

    /* Reboot load_active_identity() loads cert B and auto-erases matching stale pend_key. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_pki_load_active_identity(inst, &acert, &acert_len, &akey, &akey_len));
    TEST_ASSERT_EQUAL_STRING(leaf_b, (const char *)acert);
    TEST_ASSERT_FALSE(mock_store_has_key(&ms, COCKPIT_PKI_KEY_PEND));
    TEST_ASSERT_FALSE(inst->has_pending_csr);
    cockpit_free(acert);
    cockpit_zeroize(akey, akey_len);
    cockpit_free(akey);

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
    free_test_ca(&ca);
}

static void test_trusted_time_expiry_and_https_lock(void)
{
    test_ca_t ca;
    make_test_ca(&ca, "Time CA");
    mock_store_t ms;
    esp_cockpit_handle_t inst = make_pki_instance(&ms, &ca);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_set_time_trusted(inst, false));

    char csr[2048], leaf[4096];
    size_t csr_len = 0u, leaf_len = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_generate_csr(inst, csr, sizeof(csr), &csr_len));
    sign_leaf_from_csr(&ca, csr, NULL, "cockpit-test.local", true, false, -3600, 86400, leaf, sizeof(leaf), &leaf_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_import_certificate(inst, (const uint8_t *)leaf, leaf_len));

    esp_cockpit_cert_info_t info;
    esp_cockpit_security_status_t st;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_get_certificate_info(inst, &info));
    TEST_ASSERT_FALSE(info.is_expired);
    TEST_ASSERT_TRUE(info.not_after_unix > 0);

    /* Simulate trusted UTC well past not_after_unix via internal locked refresh helper. */
    cockpit_mutex_lock(&inst->state_lock);
    inst->time_trusted = true;
    cockpit_pki_refresh_time_status_locked(inst, info.not_after_unix + 3600);
    const bool locked_when_expired = inst->https_locked;
    const bool expired_flag = inst->cert_info.is_expired;
    cockpit_mutex_unlock(&inst->state_lock);
    TEST_ASSERT_TRUE(expired_flag);
    TEST_ASSERT_TRUE(locked_when_expired);

    /* Warning window before expiry. */
    cockpit_mutex_lock(&inst->state_lock);
    cockpit_pki_refresh_time_status_locked(inst, info.not_after_unix - 86400);
    const bool warn_flag = inst->cert_info.expiry_warning;
    const bool locked_when_warn = inst->https_locked;
    cockpit_mutex_unlock(&inst->state_lock);
    TEST_ASSERT_TRUE(warn_flag);
    TEST_ASSERT_FALSE(locked_when_warn);

    /* Not-yet-valid certificate (now < not_before) must also lock HTTPS when trusted. */
    cockpit_mutex_lock(&inst->state_lock);
    cockpit_pki_refresh_time_status_locked(inst, info.not_before_unix - 3600);
    const bool not_before_expired = inst->cert_info.is_expired;
    const bool not_before_locked = inst->https_locked;
    cockpit_mutex_unlock(&inst->state_lock);
    TEST_ASSERT_TRUE(not_before_expired);
    TEST_ASSERT_TRUE(not_before_locked);

    /* Clearing trusted_utc unlocks HTTPS even when expired wall-clock was set. */
    cockpit_mutex_lock(&inst->state_lock);
    cockpit_pki_refresh_time_status_locked(inst, info.not_after_unix + 3600);
    TEST_ASSERT_TRUE(inst->https_locked);
    inst->time_trusted = false;
    cockpit_pki_refresh_time_status_locked(inst, info.not_after_unix + 3600);
    cockpit_mutex_unlock(&inst->state_lock);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_get_security_status(inst, &st));
    TEST_ASSERT_FALSE(st.https_locked);

    /* Embedded NUL inside PEM buffer must be rejected. */
    char nul_pem[64] = "-----BEGIN CERTIFICATE-----\n";
    const size_t nlen = strlen(nul_pem) + 4u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, esp_cockpit_import_certificate(inst, (const uint8_t *)nul_pem, nlen));

    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(inst));
    free_test_ca(&ca);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_pbkdf2_rfc6070_and_kdf_cred);
    RUN_TEST(test_cert_meta_codec_and_crc);
    RUN_TEST(test_csr_reuse_and_cert_import_validation);
    RUN_TEST(test_fi05_ab_cert_swap_power_loss_and_stale_pend_cleanup);
    RUN_TEST(test_trusted_time_expiry_and_https_lock);
    return UNITY_END();
}
