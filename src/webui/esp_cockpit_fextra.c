#include "webui/esp_cockpit_fextra.h"

#include <stdio.h>
#include <string.h>
#include "zlib.h"
#include "core/esp_cockpit_osal.h"
#include "security/esp_cockpit_crypto.h"

#define GZIP_FIXED_HDR_LEN   10u
#define GZIP_TRAILER_LEN     8u
#define GZIP_FLG_FHCRC       (1u << 1)
#define GZIP_FLG_FEXTRA      (1u << 2)
#define GZIP_FLG_FNAME       (1u << 3)
#define GZIP_FLG_FCOMMENT    (1u << 4)
#define GZIP_FLG_RESERVED    0xE0u
#define STREAM_CHUNK_BYTES   4096u

static void *bundle_zalloc(void *opaque, uInt items, uInt size)
{
    (void)opaque;
    return cockpit_calloc_psram_preferred((size_t)items, (size_t)size);
}

static void bundle_zfree(void *opaque, void *address)
{
    (void)opaque;
    cockpit_free(address);
}

static esp_err_t read_exact(
    cockpit_bundle_read_fn read_fn,
    void *ctx,
    uint8_t *dst,
    size_t len)
{
    size_t got = 0u;
    while (got < len) {
        size_t chunk = 0u;
        const esp_err_t err = read_fn(ctx, dst + got, len - got, &chunk);
        if (err != ESP_OK) {
            return err;
        }
        if (chunk == 0u || chunk > (len - got)) {
            return ESP_ERR_INVALID_SIZE;
        }
        got += chunk;
    }
    return ESP_OK;
}

static esp_err_t skip_cstring_stream(
    cockpit_bundle_read_fn read_fn,
    void *ctx,
    size_t *consumed,
    size_t max_end)
{
    uint8_t b = 0u;
    while (*consumed < max_end) {
        const esp_err_t err = read_exact(read_fn, ctx, &b, 1u);
        if (err != ESP_OK) {
            return err;
        }
        (*consumed)++;
        if (b == 0u) {
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_SIZE;
}

static bool is_all_zero32(const uint8_t buf[32])
{
    uint8_t acc = 0u;
    for (size_t i = 0u; i < 32u; i++) {
        acc |= buf[i];
    }
    return (acc == 0u);
}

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
    cockpit_bundle_meta_t *out_meta)
{
    if (read_fn == NULL || out_meta == NULL || max_uncompressed_bytes == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (total_gz_len < (GZIP_FIXED_HDR_LEN + 2u + GZIP_TRAILER_LEN)) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t *xextra_buf = NULL;
    uint8_t *in_buf = NULL;
    uint8_t *out_buf = NULL;
    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    bool zlib_inited = false;
    cockpit_sha256_ctx_t sha_ctx;
    memset(&sha_ctx, 0, sizeof(sha_ctx));
    esp_err_t result = ESP_FAIL;

    /* 1. Fixed 10-byte RFC 1952 header. */
    uint8_t hdr[GZIP_FIXED_HDR_LEN];
    esp_err_t err = read_exact(read_fn, read_ctx, hdr, sizeof(hdr));
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    size_t consumed = sizeof(hdr);

    if (hdr[0] != 0x1Fu || hdr[1] != 0x8Bu || hdr[2] != 0x08u) {
        result = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }
    const uint8_t flg = hdr[3];
    if ((flg & GZIP_FLG_RESERVED) != 0u) {
        result = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }
    if ((flg & GZIP_FLG_FEXTRA) == 0u) {
        result = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }

    /* 2. Read XLEN and locate unique 'EC' subfield. */
    uint8_t xlen_raw[2];
    err = read_exact(read_fn, read_ctx, xlen_raw, sizeof(xlen_raw));
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    consumed += 2u;

    const uint16_t xlen = cockpit_read_le16(xlen_raw);
    if (xlen == 0u || xlen > COCKPIT_FEXTRA_MAX_XLEN ||
        consumed + (size_t)xlen + GZIP_TRAILER_LEN > total_gz_len) {
        result = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    xextra_buf = (uint8_t *)cockpit_alloc_psram_preferred((size_t)xlen);
    if (xextra_buf == NULL) {
        result = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    err = read_exact(read_fn, read_ctx, xextra_buf, (size_t)xlen);
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    consumed += (size_t)xlen;

    size_t pos = 0u;
    const uint8_t *ec_payload = NULL;
    uint16_t ec_len = 0u;

    while (pos < (size_t)xlen) {
        if (pos + 4u > (size_t)xlen) {
            result = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        const uint8_t si1 = xextra_buf[pos];
        const uint8_t si2 = xextra_buf[pos + 1u];
        const uint16_t slen = cockpit_read_le16(xextra_buf + pos + 2u);
        pos += 4u;

        if (pos + (size_t)slen > (size_t)xlen) {
            result = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        if (si1 == (uint8_t)'E' && si2 == (uint8_t)'C') {
            if (ec_payload != NULL) {
                result = ESP_ERR_INVALID_ARG;
                goto cleanup;
            }
            ec_payload = xextra_buf + pos;
            ec_len = slen;
        }
        pos += (size_t)slen;
    }

    if (ec_payload == NULL) {
        result = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }
    if (ec_len < COCKPIT_FEXTRA_MANIFEST_LEN || ec_len > COCKPIT_FEXTRA_MAX_EC_LEN) {
        result = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    /* 3. Parse fixed 106-byte ECUI Manifest. */
    if (memcmp(ec_payload, "ECUI", 4u) != 0) {
        result = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    cockpit_bundle_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.protocol_major = cockpit_read_le16(ec_payload + 4u);
    meta.bundle_version = cockpit_read_le32(ec_payload + 6u);
    memcpy(meta.uncompressed_sha256, ec_payload + 10u, 32u);
    memcpy(meta.script_sha256, ec_payload + 42u, 32u);
    memcpy(meta.style_sha256, ec_payload + 74u, 32u);

    const size_t sig_len = (size_t)ec_len - COCKPIT_FEXTRA_MANIFEST_LEN;
    meta.has_signature = (sig_len > 0u);
    meta.signature_verified = false;

    if (require_signature && !meta.has_signature) {
        result = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    /* Verify signature before version checks so any bit flip fails signature first. */
    if (require_signature || (meta.has_signature && pubkey_pem != NULL && pubkey_pem_len > 0u)) {
        const esp_err_t sig_err = cockpit_ecdsa_p256_sha256_verify(
            ec_payload,
            COCKPIT_FEXTRA_MANIFEST_LEN,
            ec_payload + COCKPIT_FEXTRA_MANIFEST_LEN,
            sig_len,
            pubkey_pem,
            pubkey_pem_len);
        if (sig_err != ESP_OK) {
            result = (sig_err == ESP_ERR_NO_MEM) ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        meta.signature_verified = true;
    }

    if (meta.protocol_major != expected_proto_major) {
        result = ESP_ERR_INVALID_VERSION;
        goto cleanup;
    }
    if (meta.bundle_version == 0u ||
        (min_bundle_version > 0u && meta.bundle_version < min_bundle_version)) {
        result = ESP_ERR_INVALID_VERSION;
        goto cleanup;
    }

    cockpit_free(xextra_buf);
    xextra_buf = NULL;

    /* 4. Skip optional RFC 1952 header fields (FNAME, FCOMMENT, FHCRC). */
    const size_t max_hdr_end = total_gz_len - GZIP_TRAILER_LEN;
    if ((flg & GZIP_FLG_FNAME) != 0u) {
        err = skip_cstring_stream(read_fn, read_ctx, &consumed, max_hdr_end);
        if (err != ESP_OK) {
            result = err;
            goto cleanup;
        }
    }
    if ((flg & GZIP_FLG_FCOMMENT) != 0u) {
        err = skip_cstring_stream(read_fn, read_ctx, &consumed, max_hdr_end);
        if (err != ESP_OK) {
            result = err;
            goto cleanup;
        }
    }
    if ((flg & GZIP_FLG_FHCRC) != 0u) {
        if (consumed + 2u > max_hdr_end) {
            result = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        uint8_t hcrc[2];
        err = read_exact(read_fn, read_ctx, hcrc, sizeof(hcrc));
        if (err != ESP_OK) {
            result = err;
            goto cleanup;
        }
        consumed += 2u;
    }

    /* 5. Streaming raw deflate decompression with Zip-Bomb guard, CRC32, and SHA-256. */
    if (consumed >= max_hdr_end) {
        result = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }
    size_t deflate_remaining = max_hdr_end - consumed;

    in_buf = (uint8_t *)cockpit_alloc_psram_preferred(STREAM_CHUNK_BYTES);
    out_buf = (uint8_t *)cockpit_alloc_psram_preferred(STREAM_CHUNK_BYTES);
    if (in_buf == NULL || out_buf == NULL) {
        result = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    strm.zalloc = bundle_zalloc;
    strm.zfree = bundle_zfree;
    strm.opaque = Z_NULL;
    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
        result = ESP_FAIL;
        goto cleanup;
    }
    zlib_inited = true;

    err = cockpit_sha256_init(&sha_ctx);
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }

    uLong running_crc = crc32(0L, Z_NULL, 0);
    size_t total_out = 0u;

    for (;;) {
        if (strm.avail_in == 0u && deflate_remaining > 0u) {
            const size_t to_read = (deflate_remaining < STREAM_CHUNK_BYTES)
                ? deflate_remaining
                : STREAM_CHUNK_BYTES;
            err = read_exact(read_fn, read_ctx, in_buf, to_read);
            if (err != ESP_OK) {
                result = err;
                goto cleanup;
            }
            deflate_remaining -= to_read;
            strm.next_in = in_buf;
            strm.avail_in = (uInt)to_read;
        }

        strm.next_out = out_buf;
        strm.avail_out = STREAM_CHUNK_BYTES;

        const int zret = inflate(&strm, Z_NO_FLUSH);
        const size_t produced = STREAM_CHUNK_BYTES - (size_t)strm.avail_out;

        if (produced > 0u) {
            if (produced > max_uncompressed_bytes - total_out) {
                result = ESP_ERR_NO_MEM;
                goto cleanup;
            }
            total_out += produced;
            running_crc = crc32(running_crc, out_buf, (uInt)produced);
            err = cockpit_sha256_update(&sha_ctx, out_buf, produced);
            if (err != ESP_OK) {
                result = err;
                goto cleanup;
            }
        }

        if (zret == Z_STREAM_END) {
            if (deflate_remaining != 0u || strm.avail_in != 0u) {
                result = ESP_ERR_INVALID_ARG;
                goto cleanup;
            }
            break;
        }
        if (zret != Z_OK) {
            result = ESP_ERR_INVALID_ARG;
            goto cleanup;
        }
    }

    uint8_t actual_sha256[32];
    err = cockpit_sha256_finish(&sha_ctx, actual_sha256);
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }

    /* 6. Validate 8-byte Gzip trailer (CRC32 + ISIZE mod 2^32) and uncompressed SHA-256. */
    uint8_t trailer[GZIP_TRAILER_LEN];
    err = read_exact(read_fn, read_ctx, trailer, sizeof(trailer));
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    const uint32_t expected_crc32 = cockpit_read_le32(trailer);
    const uint32_t expected_isize = cockpit_read_le32(trailer + 4u);

    if ((uint32_t)(total_out & 0xFFFFFFFFu) != expected_isize ||
        (uint32_t)running_crc != expected_crc32 ||
        memcmp(actual_sha256, meta.uncompressed_sha256, 32u) != 0) {
        result = ESP_ERR_INVALID_CRC;
        goto cleanup;
    }

    meta.uncompressed_size = total_out;
    *out_meta = meta;
    result = ESP_OK;

cleanup:
    cockpit_sha256_abort(&sha_ctx);
    if (zlib_inited) {
        (void)inflateEnd(&strm);
    }
    cockpit_free(out_buf);
    cockpit_free(in_buf);
    cockpit_free(xextra_buf);
    return result;
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t offset;
} mem_reader_ctx_t;

static esp_err_t mem_read_cb(void *ctx, uint8_t *dst, size_t len, size_t *out_read)
{
    mem_reader_ctx_t *m = (mem_reader_ctx_t *)ctx;
    const size_t avail = (m->offset < m->len) ? (m->len - m->offset) : 0u;
    const size_t take = (len < avail) ? len : avail;
    if (take > 0u) {
        memcpy(dst, m->data + m->offset, take);
        m->offset += take;
    }
    *out_read = take;
    return ESP_OK;
}

esp_err_t cockpit_webui_validate_memory(
    const uint8_t *gz_data,
    size_t gz_len,
    size_t max_uncompressed_bytes,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    cockpit_bundle_meta_t *out_meta)
{
    if (gz_data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mem_reader_ctx_t ctx = { .data = gz_data, .len = gz_len, .offset = 0u };
    return cockpit_webui_validate_stream(
        mem_read_cb,
        &ctx,
        gz_len,
        max_uncompressed_bytes,
        expected_proto_major,
        min_bundle_version,
        pubkey_pem,
        pubkey_pem_len,
        require_signature,
        out_meta);
}

esp_err_t cockpit_webui_build_csp_header(
    const cockpit_bundle_meta_t *meta,
    char *out,
    size_t out_cap)
{
    if (meta == NULL || out == NULL || out_cap == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    char script_src[80];
    char style_src[80];

    if (is_all_zero32(meta->script_sha256)) {
        (void)snprintf(script_src, sizeof(script_src), "'none'");
    } else {
        char b64[48];
        const esp_err_t err = cockpit_base64_encode(meta->script_sha256, 32u, b64, sizeof(b64), NULL);
        if (err != ESP_OK) {
            return err;
        }
        (void)snprintf(script_src, sizeof(script_src), "'sha256-%s'", b64);
    }

    if (is_all_zero32(meta->style_sha256)) {
        (void)snprintf(style_src, sizeof(style_src), "'none'");
    } else {
        char b64[48];
        const esp_err_t err = cockpit_base64_encode(meta->style_sha256, 32u, b64, sizeof(b64), NULL);
        if (err != ESP_OK) {
            return err;
        }
        (void)snprintf(style_src, sizeof(style_src), "'sha256-%s'", b64);
    }

    const int n = snprintf(
        out,
        out_cap,
        "default-src 'none'; script-src %s; style-src %s; "
        "img-src 'self' data:; connect-src 'self' wss:; "
        "form-action 'self'; frame-ancestors 'none'; base-uri 'none'",
        script_src,
        style_src);
    if (n < 0 || (size_t)n >= out_cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t cockpit_webui_build_etag(const uint8_t sha256[32], char out[67])
{
    if (sha256 == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '"';
    const esp_err_t err = cockpit_hex_encode_lower(sha256, 32u, out + 1u, 65u);
    if (err != ESP_OK) {
        return err;
    }
    out[65] = '"';
    out[66] = '\0';
    return ESP_OK;
}

static const char *skip_ows(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

bool cockpit_webui_if_none_match_hit(
    const char *if_none_match,
    const char *current_etag)
{
    if (if_none_match == NULL || current_etag == NULL || current_etag[0] == '\0') {
        return false;
    }

    const char *cur = current_etag;
    if (cur[0] == 'W' && cur[1] == '/') {
        cur += 2;
    }
    const size_t cur_len = strlen(cur);

    const char *p = if_none_match;
    while (*p != '\0') {
        p = skip_ows(p);
        if (*p == '\0') {
            break;
        }
        const char *tok_start = p;
        bool in_quote = false;
        while (*p != '\0' && (in_quote || *p != ',')) {
            if (*p == '"') {
                in_quote = !in_quote;
            }
            p++;
        }
        const char *tok_end = p;
        while (tok_end > tok_start && (tok_end[-1] == ' ' || tok_end[-1] == '\t')) {
            tok_end--;
        }

        if ((tok_end - tok_start) == 1 && tok_start[0] == '*') {
            return true;
        }
        if ((tok_end - tok_start) >= 2 && tok_start[0] == 'W' && tok_start[1] == '/') {
            tok_start += 2;
        }
        if ((size_t)(tok_end - tok_start) == cur_len &&
            memcmp(tok_start, cur, cur_len) == 0) {
            return true;
        }

        if (*p == ',') {
            p++;
        }
    }
    return false;
}
