#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include "zlib.h"
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "security/esp_cockpit_crypto.h"
#include "webui/esp_cockpit_fextra.h"

static uint8_t *build_fextra_bundle(
    const char *html,
    uint16_t proto_major,
    uint32_t bundle_ver,
    EVP_PKEY *sign_key,
    bool add_dummy_subfield,
    bool dup_ec,
    size_t *out_len)
{
    const size_t html_len = strlen(html);
    uint8_t html_sha[32];
    (void)cockpit_sha256((const uint8_t *)html, html_len, html_sha);

    /* Compute raw deflate payload via zlib. */
    uint8_t comp[4096];
    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    TEST_ASSERT_EQUAL_INT(Z_OK, deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY));
    strm.next_in = (Bytef *)html;
    strm.avail_in = (uInt)html_len;
    strm.next_out = comp;
    strm.avail_out = sizeof(comp);
    TEST_ASSERT_EQUAL_INT(Z_STREAM_END, deflate(&strm, Z_FINISH));
    const size_t comp_len = sizeof(comp) - strm.avail_out;
    deflateEnd(&strm);

    /* Build 106-byte ECUI manifest. */
    uint8_t manifest[COCKPIT_FEXTRA_MAX_EC_LEN];
    memset(manifest, 0, sizeof(manifest));
    memcpy(manifest, "ECUI", 4u);
    cockpit_write_le16(manifest + 4u, proto_major);
    cockpit_write_le32(manifest + 6u, bundle_ver);
    memcpy(manifest + 10u, html_sha, 32u);
    /* script_sha256 non-zero, style_sha256 all-zero to test 'none' CSP output. */
    memset(manifest + 42u, 0x42, 32u);

    size_t ec_len = COCKPIT_FEXTRA_MANIFEST_LEN;
    if (sign_key != NULL) {
        EVP_MD_CTX *md = EVP_MD_CTX_new();
        size_t sig_len = sizeof(manifest) - COCKPIT_FEXTRA_MANIFEST_LEN;
        TEST_ASSERT_EQUAL_INT(1, EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, sign_key));
        TEST_ASSERT_EQUAL_INT(1, EVP_DigestSign(md, manifest + COCKPIT_FEXTRA_MANIFEST_LEN, &sig_len, manifest, COCKPIT_FEXTRA_MANIFEST_LEN));
        EVP_MD_CTX_free(md);
        ec_len += sig_len;
    }

    uint8_t xextra[512];
    size_t xlen = 0u;
    if (add_dummy_subfield) {
        xextra[xlen++] = 'X';
        xextra[xlen++] = 'X';
        cockpit_write_le16(xextra + xlen, 2u);
        xlen += 2u;
        xextra[xlen++] = 0xDE;
        xextra[xlen++] = 0xAD;
    }
    xextra[xlen++] = 'E';
    xextra[xlen++] = 'C';
    cockpit_write_le16(xextra + xlen, (uint16_t)ec_len);
    xlen += 2u;
    memcpy(xextra + xlen, manifest, ec_len);
    xlen += ec_len;

    if (dup_ec) {
        xextra[xlen++] = 'E';
        xextra[xlen++] = 'C';
        cockpit_write_le16(xextra + xlen, (uint16_t)ec_len);
        xlen += 2u;
        memcpy(xextra + xlen, manifest, ec_len);
        xlen += ec_len;
    }

    const size_t total = 10u + 2u + xlen + comp_len + 8u;
    uint8_t *gz = (uint8_t *)malloc(total);
    TEST_ASSERT_NOT_NULL(gz);
    size_t p = 0u;
    gz[p++] = 0x1Fu; gz[p++] = 0x8Bu; gz[p++] = 0x08u; gz[p++] = 0x04u;
    memset(gz + p, 0, 6u); p += 6u;
    cockpit_write_le16(gz + p, (uint16_t)xlen); p += 2u;
    memcpy(gz + p, xextra, xlen); p += xlen;
    memcpy(gz + p, comp, comp_len); p += comp_len;
    const uLong c = crc32(crc32(0L, Z_NULL, 0), (const Bytef *)html, (uInt)html_len);
    cockpit_write_le32(gz + p, (uint32_t)c); p += 4u;
    cockpit_write_le32(gz + p, (uint32_t)html_len); p += 4u;
    *out_len = p;
    return gz;
}

static EVP_PKEY *gen_p256_key(char pub_pem_out[512], size_t *pub_len_out)
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    EVP_PKEY *pkey = NULL;
    TEST_ASSERT_NOT_NULL(ctx);
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_keygen_init(ctx));
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1));
    TEST_ASSERT_EQUAL_INT(1, EVP_PKEY_keygen(ctx, &pkey));
    EVP_PKEY_CTX_free(ctx);

    BIO *bio = BIO_new(BIO_s_mem());
    TEST_ASSERT_EQUAL_INT(1, PEM_write_bio_PUBKEY(bio, pkey));
    char *data = NULL;
    const long len = BIO_get_mem_data(bio, &data);
    TEST_ASSERT_TRUE(len > 0 && (size_t)len < 511u);
    memcpy(pub_pem_out, data, (size_t)len);
    pub_pem_out[len] = '\0';
    *pub_len_out = (size_t)len + 1u;
    BIO_free(bio);
    return pkey;
}

void setUp(void) {}
void tearDown(void) {}

static void test_fextra_validation_positive_and_negative(void)
{
    char pub_pem[512];
    size_t pub_len = 0u;
    EVP_PKEY *pkey = gen_p256_key(pub_pem, &pub_len);

    size_t gz_len = 0u;
    uint8_t *gz = build_fextra_bundle("<!doctype html><html>ok</html>", 1u, 5u, pkey, true, false, &gz_len);
    cockpit_bundle_meta_t meta;

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_validate_memory(
        gz, gz_len, 4096u, 1u, 5u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    TEST_ASSERT_TRUE(meta.signature_verified);
    TEST_ASSERT_EQUAL_UINT32(5u, meta.bundle_version);

    /* CSP emits 'sha256-...' for non-zero script hash and 'none' for zero style hash. */
    char csp[256];
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_build_csp_header(&meta, csp, sizeof(csp)));
    TEST_ASSERT_NOT_NULL(strstr(csp, "script-src 'sha256-"));
    TEST_ASSERT_NOT_NULL(strstr(csp, "style-src 'none'"));

    /* ETag & If-None-Match matching (strong, weak, list, wildcard). */
    char etag[67];
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_build_etag(meta.uncompressed_sha256, etag));
    TEST_ASSERT_TRUE(cockpit_webui_if_none_match_hit(etag, etag));
    TEST_ASSERT_TRUE(cockpit_webui_if_none_match_hit("*", etag));
    char weak_hdr[128];
    (void)snprintf(weak_hdr, sizeof(weak_hdr), "\"other\", W/%s", etag);
    TEST_ASSERT_TRUE(cockpit_webui_if_none_match_hit(weak_hdr, etag));
    TEST_ASSERT_FALSE(cockpit_webui_if_none_match_hit("\"mismatch\"", etag));

    /* Anti-rollback rejects version < min_bundle_version. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_VERSION, cockpit_webui_validate_memory(
        gz, gz_len, 4096u, 1u, 6u, (const uint8_t *)pub_pem, pub_len, true, &meta));

    /* Zip-Bomb limit returns ESP_ERR_NO_MEM. */
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, cockpit_webui_validate_memory(
        gz, gz_len, 8u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));

    /* Tampered reserved GZIP FLG bit (0x20) rejected with ESP_ERR_INVALID_ARG. */
    uint8_t *bad_flg = (uint8_t *)malloc(gz_len);
    memcpy(bad_flg, gz, gz_len);
    bad_flg[3] |= 0x20u;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_webui_validate_memory(
        bad_flg, gz_len, 4096u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    free(bad_flg);

    /* Tampered ISIZE (even huge 0xFFFFFFFF) returns ESP_ERR_INVALID_CRC, not ESP_ERR_NO_MEM. */
    uint8_t *bad_isize = (uint8_t *)malloc(gz_len);
    memcpy(bad_isize, gz, gz_len);
    cockpit_write_le32(bad_isize + gz_len - 4u, 0xFFFFFFFFu);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, cockpit_webui_validate_memory(
        bad_isize, gz_len, 4096u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    free(bad_isize);
    free(gz);

    /* Unsigned bundle rejected when require_signature=true. */
    gz = build_fextra_bundle("<html>unsigned</html>", 1u, 1u, NULL, false, false, &gz_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, cockpit_webui_validate_memory(
        gz, gz_len, 4096u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    free(gz);

    /* Duplicate 'EC' subfield rejected. */
    gz = build_fextra_bundle("<html>dup</html>", 1u, 1u, pkey, false, true, &gz_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_webui_validate_memory(
        gz, gz_len, 4096u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    free(gz);

    /* bundle_version == 0 rejected. */
    gz = build_fextra_bundle("<html>v0</html>", 1u, 0u, pkey, false, false, &gz_len);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_VERSION, cockpit_webui_validate_memory(
        gz, gz_len, 4096u, 1u, 1u, (const uint8_t *)pub_pem, pub_len, true, &meta));
    free(gz);

    /* Missing 'EC' subfield returns ESP_ERR_NOT_FOUND. */
    static const uint8_t k_no_ec_gz[] = {
        0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x06, 0x00, 'X', 'X', 0x02, 0x00, 0x01, 0x02,
        0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, cockpit_webui_validate_memory(
        k_no_ec_gz, sizeof(k_no_ec_gz), 4096u, 1u, 1u, NULL, 0u, false, &meta));

    /* Truncated 'EC' subfield (< 106 B) returns ESP_ERR_INVALID_SIZE. */
    static const uint8_t k_short_ec_gz[] = {
        0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x08, 0x00, 'E', 'C', 0x04, 0x00, 'E', 'C', 'U', 'I',
        0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, cockpit_webui_validate_memory(
        k_short_ec_gz, sizeof(k_short_ec_gz), 4096u, 1u, 1u, NULL, 0u, false, &meta));

    /* Real repository asset assets/webui_default.gz validates cleanly. */
#ifdef ESP_COCKPIT_REPO_ROOT
    const char *asset_path = ESP_COCKPIT_REPO_ROOT "/assets/webui_default.gz";
#else
    const char *asset_path = "assets/webui_default.gz";
#endif
    FILE *afp = fopen(asset_path, "rb");
    TEST_ASSERT_NOT_NULL(afp);
    TEST_ASSERT_EQUAL_INT(0, fseek(afp, 0, SEEK_END));
    const long asset_sz = ftell(afp);
    TEST_ASSERT_TRUE(asset_sz > 0);
    rewind(afp);
    uint8_t *asset_buf = (uint8_t *)malloc((size_t)asset_sz);
    TEST_ASSERT_NOT_NULL(asset_buf);
    TEST_ASSERT_EQUAL_size_t((size_t)asset_sz, fread(asset_buf, 1u, (size_t)asset_sz, afp));
    (void)fclose(afp);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_validate_memory(
        asset_buf, (size_t)asset_sz, 2097152u, 1u, 1u, NULL, 0u, false, &meta));
    TEST_ASSERT_EQUAL_UINT16(1u, meta.protocol_major);
    TEST_ASSERT_TRUE(meta.bundle_version >= 1u);
    free(asset_buf);

    EVP_PKEY_free(pkey);
}

static void test_frontend_install_atomic_lifecycle(void)
{
    char pub_pem[512];
    size_t pub_len = 0u;
    EVP_PKEY *pkey = gen_p256_key(pub_pem, &pub_len);

    char tmp_dir[] = "/tmp/esp_cockpit_webui_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmp_dir));
    char bundle_path[256];
    char staging_path[264];
    (void)snprintf(bundle_path, sizeof(bundle_path), "%s/webui.gz", tmp_dir);
    (void)snprintf(staging_path, sizeof(staging_path), "%s/webui.gz.tmp", tmp_dir);

    static const uint8_t k_ca[] = "DUMMY-CA";
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-webui.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca);
    cfg.frontend.fs_bundle_path = bundle_path;
    cfg.frontend.bundle_pubkey_pem = (const uint8_t *)pub_pem;
    cfg.frontend.bundle_pubkey_pem_len = pub_len;

    const esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.acme.webui",
        .clusters = NULL, .cluster_count = 0u,
        .methods = NULL, .method_count = 0u,
        .capabilities = NULL, .capability_count = 0u,
        .app_error_first = 0, .app_error_last = 0,
    };
    esp_cockpit_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));

    /* Install v2 successfully. */
    size_t gz2_len = 0u;
    uint8_t *gz2 = build_fextra_bundle("<html>v2</html>", 1u, 2u, pkey, false, false, &gz2_len);
    esp_cockpit_frontend_installer_handle_t inst = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_begin(h, gz2_len, &inst));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, esp_cockpit_maintenance_lock_acquire(h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_write(inst, gz2, gz2_len));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_commit(inst));
    TEST_ASSERT_EQUAL(0, access(bundle_path, F_OK));
    TEST_ASSERT_NOT_EQUAL(0, access(staging_path, F_OK));
    free(gz2);

    /* Second upgrade (v3 overwriting existing v2) succeeds cleanly. */
    size_t gz3_len = 0u;
    uint8_t *gz3 = build_fextra_bundle("<html>v3</html>", 1u, 3u, pkey, false, false, &gz3_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_begin(h, gz3_len, &inst));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_write(inst, gz3, gz3_len));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_commit(inst));
    TEST_ASSERT_EQUAL_UINT32(3u, h->webui_ctx.fs_version);
    TEST_ASSERT_EQUAL(0, access(bundle_path, F_OK));
    TEST_ASSERT_NOT_EQUAL(0, access(staging_path, F_OK));
    free(gz3);

    /* Reject rollback to v1 and ensure staging file removed + lock released. */
    size_t gz1_len = 0u;
    uint8_t *gz1 = build_fextra_bundle("<html>v1</html>", 1u, 1u, pkey, false, false, &gz1_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_begin(h, gz1_len, &inst));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_frontend_install_write(inst, gz1, gz1_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_VERSION, esp_cockpit_frontend_install_commit(inst));
    TEST_ASSERT_NOT_EQUAL(0, access(staging_path, F_OK));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_maintenance_lock_acquire(h));
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_maintenance_lock_release(h));
    free(gz1);

    /* Reader falls back to embedded bundle's own ETag/CSP when pending_swap == true. */
    size_t emb_len = 0u;
    uint8_t *emb = build_fextra_bundle("<html>embedded</html>", 1u, 1u, NULL, false, false, &emb_len);
    esp_cockpit_webui_set_host_embedded_bundle(emb, emb_len);
    cockpit_webui_refresh_embedded_meta(h);
    bool is_fs = false;
    const char *etag = NULL;
    const char *csp = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_acquire_reader(h, &is_fs, &etag, &csp));
    TEST_ASSERT_TRUE(is_fs);
    cockpit_webui_release_reader(h, is_fs);

    char fs_etag[67];
    strncpy(fs_etag, etag, sizeof(fs_etag));
    fs_etag[sizeof(fs_etag) - 1u] = '\0';

    cockpit_mutex_lock(&h->state_lock);
    h->webui_ctx.pending_swap = true;
    cockpit_mutex_unlock(&h->state_lock);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_acquire_reader(h, &is_fs, &etag, &csp));
    TEST_ASSERT_FALSE(is_fs);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(etag, fs_etag));
    TEST_ASSERT_EQUAL_STRING(h->webui_ctx.embedded_etag, etag);
    TEST_ASSERT_EQUAL_STRING(h->webui_ctx.embedded_csp, csp);
    cockpit_webui_release_reader(h, is_fs);
    cockpit_mutex_lock(&h->state_lock);
    h->webui_ctx.pending_swap = false;
    cockpit_mutex_unlock(&h->state_lock);
    esp_cockpit_webui_set_host_embedded_bundle(NULL, 0u);
    free(emb);

    (void)unlink(bundle_path);
    (void)rmdir(tmp_dir);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));
    EVP_PKEY_free(pkey);
}

static void test_startup_fs_load_and_fallback(void)
{
    char pub_pem[512];
    size_t pub_len = 0u;
    EVP_PKEY *pkey = gen_p256_key(pub_pem, &pub_len);

    char tmp_dir[] = "/tmp/esp_cockpit_webui_boot_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmp_dir));
    char bundle_path[256];
    (void)snprintf(bundle_path, sizeof(bundle_path), "%s/webui.gz", tmp_dir);

    size_t emb1_len = 0u, emb3_len = 0u, fs2_len = 0u, bad2_len = 0u;
    uint8_t *emb1 = build_fextra_bundle("<html>emb-v1</html>", 1u, 1u, NULL, false, false, &emb1_len);
    uint8_t *emb3 = build_fextra_bundle("<html>emb-v3</html>", 1u, 3u, NULL, false, false, &emb3_len);
    uint8_t *fs2 = build_fextra_bundle("<html>fs-v2</html>", 1u, 2u, pkey, false, false, &fs2_len);
    uint8_t *bad2 = (uint8_t *)malloc(fs2_len);
    TEST_ASSERT_NOT_NULL(bad2);
    memcpy(bad2, fs2, fs2_len);
    bad2_len = fs2_len;
    bad2[10u + 2u + 4u + COCKPIT_FEXTRA_MANIFEST_LEN] ^= 0xFFu;

    static const uint8_t k_ca[] = "DUMMY-CA";
    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-webui-boot.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = k_ca;
    cfg.tls.ca_bundle_pem_len = sizeof(k_ca);
    cfg.frontend.fs_bundle_path = bundle_path;
    cfg.frontend.bundle_pubkey_pem = (const uint8_t *)pub_pem;
    cfg.frontend.bundle_pubkey_pem_len = pub_len;
    const esp_cockpit_app_descriptor_t app = {
        .namespace_id = "com.acme.webui.boot",
        .clusters = NULL, .cluster_count = 0u,
        .methods = NULL, .method_count = 0u,
        .capabilities = NULL, .capability_count = 0u,
        .app_error_first = 0, .app_error_last = 0,
    };

    /* 1. Valid signed FS v2 >= embedded v1 is selected at startup. */
    FILE *fp = fopen(bundle_path, "wb");
    TEST_ASSERT_NOT_NULL(fp);
    TEST_ASSERT_EQUAL_size_t(fs2_len, fwrite(fs2, 1u, fs2_len, fp));
    (void)fclose(fp);
    esp_cockpit_webui_set_host_embedded_bundle(emb1, emb1_len);
    esp_cockpit_handle_t h = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    bool is_fs = false;
    const char *etag = NULL, *csp = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_acquire_reader(h, &is_fs, &etag, &csp));
    TEST_ASSERT_TRUE(is_fs);
    TEST_ASSERT_EQUAL_UINT32(2u, h->webui_ctx.fs_version);
    cockpit_webui_release_reader(h, is_fs);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));

    /* 2. Bad signature in FS falls back to embedded v1. */
    fp = fopen(bundle_path, "wb");
    TEST_ASSERT_NOT_NULL(fp);
    TEST_ASSERT_EQUAL_size_t(bad2_len, fwrite(bad2, 1u, bad2_len, fp));
    (void)fclose(fp);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_acquire_reader(h, &is_fs, &etag, &csp));
    TEST_ASSERT_FALSE(is_fs);
    TEST_ASSERT_EQUAL_STRING(h->webui_ctx.embedded_etag, etag);
    cockpit_webui_release_reader(h, is_fs);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));

    /* 3. Valid signed FS v2 < embedded v3 is rejected (anti-rollback fallback). */
    fp = fopen(bundle_path, "wb");
    TEST_ASSERT_NOT_NULL(fp);
    TEST_ASSERT_EQUAL_size_t(fs2_len, fwrite(fs2, 1u, fs2_len, fp));
    (void)fclose(fp);
    esp_cockpit_webui_set_host_embedded_bundle(emb3, emb3_len);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_new(&cfg, &app, &h));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_webui_acquire_reader(h, &is_fs, &etag, &csp));
    TEST_ASSERT_FALSE(is_fs);
    TEST_ASSERT_EQUAL_UINT32(3u, h->webui_ctx.embedded_version);
    cockpit_webui_release_reader(h, is_fs);
    TEST_ASSERT_EQUAL(ESP_OK, esp_cockpit_del(h));

    esp_cockpit_webui_set_host_embedded_bundle(NULL, 0u);
    (void)unlink(bundle_path);
    (void)rmdir(tmp_dir);
    free(emb1);
    free(emb3);
    free(fs2);
    free(bad2);
    EVP_PKEY_free(pkey);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fextra_validation_positive_and_negative);
    RUN_TEST(test_frontend_install_atomic_lifecycle);
    RUN_TEST(test_startup_fs_load_and_fallback);
    return UNITY_END();
}
