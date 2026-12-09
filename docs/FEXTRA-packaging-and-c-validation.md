# FEXTRA 打包与 C 端校验参考实现

## 1. Gzip `FEXTRA` 二进制布局与偏移契约

为严格符合 RFC 1952（第 2.3.1.1 节）与 `04-spec-webui.md` 第 1.2 节规范，当 Gzip 标志位 `FLG.FEXTRA`（`0x04`）置位时，紧随 10 字节基础 Gzip 头之后的是 2 字节外层扩展区总长度 **`XLEN`**，其后才是 `'E' 'C'` 子字段与 Manifest 载荷：

| 字节偏移 | 字段名 | 长度 | 字节序 / 编码 | 取值与校验约束 |
| --- | --- | --- | --- | --- |
| `0..1` | `ID1`, `ID2` | 2 B | 固定魔数 | `0x1F`, `0x8B` |
| `2` | `CM` | 1 B | `uint8` | `0x08`（Deflate 压缩方法） |
| `3` | `FLG` | 1 B | 位掩码 | 必须包含 `0x04`（`FEXTRA`）；构建脚本固定输出 `0x04` |
| `4..7` | `MTIME` | 4 B | 小端 `uint32` | 建议填 `0x00000000` 以保证确定性构建 |
| `8..9` | `XFL`, `OS` | 2 B | `uint8` × 2 | `0x02`（最高压缩比）, `0xFF`（未知 OS） |
| **`10..11`** | **`XLEN`** | **2 B** | **小端 `uint16**` | **外层扩展区总字节数，单子字段时严格等于 `4 + LEN**` |
| `12..13` | `SI1`, `SI2` | 2 B | ASCII 字符 | `'E'` (`0x45`), `'C'` (`0x43`) |
| `14..15` | `LEN` | 2 B | 小端 `uint16` | 子字段载荷长度，等于 `106 + sig_len`（`106 <= LEN <= 200`） |
| `16..19` | `magic` | 4 B | ASCII 字符 | `"ECUI"` (`0x45, 0x43, 0x55, 0x49`) |
| `20..21` | `protocol_major` | 2 B | 小端 `uint16` | 协议主版本号，首版固定为 `1` |
| `22..25` | `bundle_version` | 4 B | 小端 `uint32` | 单调递增构建版本号（安装时不得低于当前已安装 Flash 包或固件内嵌包版本；相等允许重装） |
| `26..57` | `uncompressed_sha256` | 32 B | 原始摘要 | 解压后单页 HTML 完整字节流的 SHA-256 |
| `58..89` | `script_sha256` | 32 B | 原始摘要 | 唯一内联 `<script>` 标签内部 UTF-8 字节流的 SHA-256（无则全 `0`） |
| `90..121` | `style_sha256` | 32 B | 原始摘要 | 唯一内联 `<style>` 标签内部 UTF-8 字节流的 SHA-256（无则全 `0`） |
| `122..(122+sig_len-1)` | `signature` | `sig_len` B | ASN.1 DER | ECDSA-SHA256（NIST P-256）对偏移 `16..121`（精确 **106 字节**）的签名 |
| 紧随其后 | `Deflate Payload` | 变长 | RFC 1951 | 原始 Deflate 压缩流 |
| 末尾 8 字节 | `CRC32` + `ISIZE` | 8 B | 小端 `uint32` × 2 | 未压缩数据的 IEEE 802.3 CRC32 与原始字节长度（mod $2^{32}$） |

---

## 2. Python 打包与签名脚本（`pack_webui.py`）

该脚本提取单页 HTML 中唯一的 `<script>` 与 `<style>` 内容并计算 SHA-256，使用 NIST P-256 私钥对 106 字节定长元数据生成标准 ASN.1 DER 签名，并封装为严格符合 RFC 1952 的 `.gz` 文件（支持无私钥模式生成固件内嵌包）。

```python
#!/usr/bin/env python3
"""
ESP-Cockpit Single-Page WebUI FEXTRA Packager & Signer
Dependencies: pip install cryptography
"""

import argparse
import base64
import hashlib
import re
import struct
import zlib
from pathlib import Path
from typing import Optional, Tuple

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

SIGNED_PAYLOAD_LEN = 106  # 4 + 2 + 4 + 32 + 32 + 32
GZIP_ID1_ID2 = b"\x1f\x8b"
GZIP_CM_DEFLATE = 8
GZIP_FLG_FEXTRA = 0x04
SUBFIELD_ID = b"EC"
MANIFEST_MAGIC = b"ECUI"


def extract_single_inline_tag(html_text: str, tag_name: str) -> bytes:
    """
    Extract inner UTF-8 bytes of the single inline <script> or <style> tag.
    Enforces strict CSP requirement: at most one inline tag, no external src, no inline event/style attrs.
    """
    pattern = re.compile(
        rf"<{tag_name}\b([^>]*)>(.*?)</{tag_name}>",
        re.IGNORECASE | re.DOTALL,
    )
    matches = list(pattern.finditer(html_text))
    if len(matches) == 0:
        return b"\x00" * 32
    if len(matches) > 1:
        raise ValueError(f"HTML must contain at most ONE <{tag_name}> tag, found {len(matches)}")

    attrs, inner_text = matches[0].group(1), matches[0].group(2)
    if tag_name.lower() == "script" and re.search(r"\bsrc\s*=", attrs, re.IGNORECASE):
        raise ValueError("External <script src=...> is forbidden in self-contained bundle")

    return hashlib.sha256(inner_text.encode("utf-8")).digest()


def build_fextra_bundle(
    html_bytes: bytes,
    protocol_major: int,
    bundle_version: int,
    private_key_pem: Optional[bytes] = None,
) -> Tuple[bytes, bytes, bytes]:
    html_text = html_bytes.decode("utf-8")

    # Enforce no inline event handlers (onclick=...) or inline style="..." attributes
    if re.search(r"\bon[a-z]+\s*=", html_text, re.IGNORECASE):
        raise ValueError("Inline event handler attributes (e.g. onclick=...) violate strict CSP")
    if re.search(r"<[a-z0-9-]+\b[^>]*\bstyle\s*=", html_text, re.IGNORECASE):
        raise ValueError("Inline style=\"...\" attributes violate strict CSP")

    uncompressed_sha256 = hashlib.sha256(html_bytes).digest()
    script_sha256 = extract_single_inline_tag(html_text, "script")
    style_sha256 = extract_single_inline_tag(html_text, "style")

    # 1. Pack 106-byte fixed SignedPayload (little-endian integers)
    signed_payload = struct.pack(
        "<4sHI32s32s32s",
        MANIFEST_MAGIC,
        protocol_major,
        bundle_version,
        uncompressed_sha256,
        script_sha256,
        style_sha256,
    )
    assert len(signed_payload) == SIGNED_PAYLOAD_LEN

    # 2. Sign with ECDSA-SHA256 on NIST P-256 (ASN.1 DER) if private key is provided
    signature = b""
    if private_key_pem is not None:
        priv_key = serialization.load_pem_private_key(private_key_pem, password=None)
        if not isinstance(priv_key, ec.EllipticCurvePrivateKey) or not isinstance(
            priv_key.curve, ec.SECP256R1
        ):
            raise TypeError("Private key must be EC NIST P-256 (secp256r1 / prime256v1)")
        signature = priv_key.sign(signed_payload, ec.ECDSA(hashes.SHA256()))

    # 3. Assemble RFC 1952 FEXTRA field: XLEN (2B) + SI1(1B) + SI2(1B) + LEN(2B) + Payload
    subfield_len = len(signed_payload) + len(signature)
    xlen = 4 + subfield_len
    if xlen > 0xFFFF:
        raise ValueError("FEXTRA XLEN exceeds uint16 maximum")

    fextra_block = (
        struct.pack("<H2sH", xlen, SUBFIELD_ID, subfield_len)
        + signed_payload
        + signature
    )

    # 4. Standard 10-byte RFC 1952 Gzip header with FLG.FEXTRA = 0x04
    gzip_header = struct.pack(
        "<2sBBIBB",
        GZIP_ID1_ID2,
        GZIP_CM_DEFLATE,
        GZIP_FLG_FEXTRA,
        0,     # MTIME = 0 for deterministic builds
        2,     # XFL = 2 (maximum compression)
        0xFF,  # OS = 255 (unknown)
    )

    # 5. Raw Deflate stream (wbits = -15 omits zlib wrapper) + 8-byte Gzip trailer
    compressor = zlib.compressobj(level=9, method=zlib.DEFLATED, wbits=-15)
    deflate_payload = compressor.compress(html_bytes) + compressor.flush()
    crc32_val = zlib.crc32(html_bytes) & 0xFFFFFFFF
    isize_val = len(html_bytes) & 0xFFFFFFFF
    gzip_trailer = struct.pack("<II", crc32_val, isize_val)

    full_gz = gzip_header + fextra_block + deflate_payload + gzip_trailer
    return full_gz, script_sha256, style_sha256


def main() -> None:
    parser = argparse.ArgumentParser(description="Package ESP-Cockpit WebUI into signed Gzip bundle")
    parser.add_argument("--input", "-i", type=Path, required=True, help="Input self-contained index.html")
    parser.add_argument("--output", "-o", type=Path, required=True, help="Output webui.gz")
    parser.add_argument("--key", "-k", type=Path, default=None, help="NIST P-256 private key PEM (optional for embedded)")
    parser.add_argument("--protocol-major", type=int, default=1, help="JSON-RPC protocol major version (default: 1)")
    parser.add_argument("--bundle-version", type=int, required=True, help="Monotonic uint32 bundle version")
    args = parser.parse_args()

    html_bytes = args.input.read_bytes()
    priv_pem = args.key.read_bytes() if args.key else None

    gz_bytes, script_sha, style_sha = build_fextra_bundle(
        html_bytes=html_bytes,
        protocol_major=args.protocol_major,
        bundle_version=args.bundle_version,
        private_key_pem=priv_pem,
    )

    # Self-verify decompression using Python stdlib zlib (wbits = 16 + MAX_WBITS parses FEXTRA)
    assert zlib.decompress(gz_bytes, wbits=16 + zlib.MAX_WBITS) == html_bytes

    args.output.write_bytes(gz_bytes)
    print(f"Packed {args.output} ({len(html_bytes)} B raw -> {len(gz_bytes)} B gz)")
    print(f"script-src 'sha256-{base64.b64encode(script_sha).decode('ascii')}'")
    print(f"style-src  'sha256-{base64.b64encode(style_sha).decode('ascii')}'")


if __name__ == "__main__":
    main()

```

---

## 3. 嵌入式 C 解析与校验参考实现（ESP-IDF）

以下代码基于 ESP-IDF 内置的 `mbedtls` 与 ESP Component Registry 中的 `zlib` 组件（ESP-IDF 本体不内置 `zlib`，须在组件 `idf_component.yml` 中显式声明并锁定版本）实现：

1. **严格边界解析**：校验 RFC 1952 头、外层 `XLEN` 及子字段 `LEN`，防止畸形包越界读取；
2. **ECDSA-SHA256 验签**：支持可选或强制验签（Flash FS 动态更新包强制验签），使用 `mbedtls_pk_verify` 验证 106 字节定长元数据；

3. **流式防 Zip Bomb 解压**：按块流式解压，实时累加解压字节数并与 `max_uncompressed_bytes`（默认 `2 MiB`）及尾部 `ISIZE` 对比，一旦超限立即中止；同时核对 `CRC32` 与 `uncompressed_sha256`；

4. **动态 CSP 响应头生成**：从 Manifest 摘要生成 Base64 哈希并拼装完整 `Content-Security-Policy` 响应头。

### `esp_cockpit_bundle.h`

```c
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t protocol_major;
    uint32_t bundle_version;
    uint8_t  uncompressed_sha256[32];
    uint8_t  script_sha256[32];
    uint8_t  style_sha256[32];
    bool     has_signature;
    size_t   uncompressed_size;
} esp_cockpit_bundle_meta_t;

/**
 * @brief Parse FEXTRA manifest, verify ECDSA-SHA256 signature, and stream-verify deflate payload
 *        with Zip-Bomb protection and SHA-256 / CRC32 integrity checks.
 *
 * @param gz_data                Pointer to complete .gz buffer in memory/mmap.
 * @param gz_len                 Total byte length of .gz buffer.
 * @param pubkey_pem             Optional NUL-terminated NIST P-256 public key PEM.
 * @param pubkey_pem_len         Length of pubkey_pem including trailing NUL (0 if NULL).
 * @param require_signature      True for Flash FS bundles; false for compile-time embedded bundles.
 * @param expected_proto_major   Expected JSON-RPC protocol major version (e.g., 1).
 * @param min_bundle_version     Minimum allowed bundle_version for anti-rollback (e.g., max of currently
 *                               installed Flash bundle and firmware-embedded bundle; 0 disables check).
 *                               Rejects lower versions with ESP_ERR_INVALID_VERSION; equal version is allowed.
 * @param max_uncompressed_bytes Hard decompression budget (e.g., 2097152).
 * @param out_meta               Populated manifest metadata on ESP_OK.
 */
esp_err_t esp_cockpit_bundle_verify(
    const uint8_t *gz_data,
    size_t gz_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta);

/**
 * @brief Format strict Content-Security-Policy header value from verified bundle metadata.
 */
esp_err_t esp_cockpit_bundle_format_csp(
    const esp_cockpit_bundle_meta_t *meta,
    char *out_csp,
    size_t csp_capacity);

#ifdef __cplusplus
}
#endif

```

### `esp_cockpit_bundle.c`

```c
#include "esp_cockpit_bundle.h"

#include <string.h>
#include <stdio.h>
#include "zlib.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"

#define GZIP_HEADER_BASE_LEN    10u
#define GZIP_TRAILER_LEN        8u
#define GZIP_FLG_FTEXT          (1u << 0)
#define GZIP_FLG_FHCRC          (1u << 1)
#define GZIP_FLG_FEXTRA         (1u << 2)
#define GZIP_FLG_FNAME          (1u << 3)
#define GZIP_FLG_FCOMMENT       (1u << 4)
#define GZIP_FLG_RESERVED       0xE0u

#define FEXTRA_SUBFIELD_HDR_LEN 4u    /* SI1(1) + SI2(1) + LEN(2) */
#define MANIFEST_SIGNED_LEN     106u  /* magic(4) + major(2) + ver(4) + 3*sha256(96) */
#define STREAM_CHUNK_BYTES      4096u

static inline uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static esp_err_t verify_ecdsa_p256_sha256(
    const uint8_t *signed_payload,
    size_t signed_len,
    const uint8_t *sig_der,
    size_t sig_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len)
{
    if (pubkey_pem == NULL || pubkey_pem_len == 0 || sig_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t digest[32];
    if (mbedtls_sha256(signed_payload, signed_len, digest, 0) != 0) {
        return ESP_FAIL;
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);

    esp_err_t err = ESP_ERR_INVALID_ARG;
    int ret = mbedtls_pk_parse_public_key(&pk, pubkey_pem, pubkey_pem_len);
    if (ret != 0) {
        goto cleanup;
    }

    /* Enforce 256-bit ECDSA key (NIST P-256 / secp256r1).
     * Note: Under ESP-IDF v6.1.1 (mbedTLS 3.6+ / PSA Crypto), grp.id is hidden behind MBEDTLS_PRIVATE;
     * production code should verify the exact curve via PSA key attributes
     * (PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1)) or mbedtls_ecp_keypair_get_type
     * instead of accessing pk struct fields directly. */
    if (!mbedtls_pk_can_do(&pk, MBEDTLS_PK_ECDSA) ||
        mbedtls_pk_get_bitlen(&pk) != 256u) {
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    ret = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof(digest), sig_der, sig_len);
    err = (ret == 0) ? ESP_OK : ESP_ERR_INVALID_STATE;

cleanup:
    mbedtls_pk_free(&pk);
    return err;
}

esp_err_t esp_cockpit_bundle_verify(
    const uint8_t *gz_data,
    size_t gz_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta)
{
    if (gz_data == NULL || out_meta == NULL || max_uncompressed_bytes == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (gz_len < GZIP_HEADER_BASE_LEN + 2u + FEXTRA_SUBFIELD_HDR_LEN + MANIFEST_SIGNED_LEN + GZIP_TRAILER_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    /* 1. Validate RFC 1952 base header */
    if (gz_data[0] != 0x1Fu || gz_data[1] != 0x8Bu || gz_data[2] != 8u) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t flg = gz_data[3];
    if ((flg & GZIP_FLG_RESERVED) != 0u || (flg & GZIP_FLG_FEXTRA) == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 2. Parse outer XLEN and locate 'E''C' subfield */
    size_t pos = GZIP_HEADER_BASE_LEN;
    const uint16_t xlen = read_le16(&gz_data[pos]);
    pos += 2u;

    if (xlen < FEXTRA_SUBFIELD_HDR_LEN + MANIFEST_SIGNED_LEN ||
        pos + (size_t)xlen + GZIP_TRAILER_LEN > gz_len) {
        return ESP_ERR_INVALID_SIZE;
    }

    const size_t xextra_end = pos + (size_t)xlen;
    const uint8_t *ec_payload = NULL;
    uint16_t ec_len = 0;

    while (pos < xextra_end) {
        if (pos + FEXTRA_SUBFIELD_HDR_LEN > xextra_end) {
            return ESP_ERR_INVALID_SIZE;
        }
        const uint8_t si1 = gz_data[pos];
        const uint8_t si2 = gz_data[pos + 1u];
        const uint16_t slen = read_le16(&gz_data[pos + 2u]);
        pos += FEXTRA_SUBFIELD_HDR_LEN;

        if (pos + (size_t)slen > xextra_end) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (si1 == (uint8_t)'E' && si2 == (uint8_t)'C') {
            if (ec_payload != NULL) {
                return ESP_ERR_INVALID_ARG; /* Duplicate EC subfield forbidden */
            }
            ec_payload = &gz_data[pos];
            ec_len = slen;
        }
        pos += (size_t)slen;
    }

    if (ec_payload == NULL || ec_len < MANIFEST_SIGNED_LEN) {
        return ESP_ERR_NOT_FOUND;
    }

    /* 3. Parse 106-byte fixed Manifest fields */
    if (memcmp(ec_payload, "ECUI", 4u) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_cockpit_bundle_meta_t meta = {0};
    meta.protocol_major = read_le16(&ec_payload[4]);
    meta.bundle_version = read_le32(&ec_payload[6]);
    memcpy(meta.uncompressed_sha256, &ec_payload[10], 32u);
    memcpy(meta.script_sha256, &ec_payload[42], 32u);
    memcpy(meta.style_sha256, &ec_payload[74], 32u);

    if (meta.protocol_major != expected_proto_major) {
        return ESP_ERR_INVALID_VERSION;
    }

    const size_t sig_len = (size_t)ec_len - MANIFEST_SIGNED_LEN;
    meta.has_signature = (sig_len > 0u);

    if (require_signature && !meta.has_signature) {
        return ESP_ERR_INVALID_STATE;
    }
    if (meta.has_signature) {
        esp_err_t sig_err = verify_ecdsa_p256_sha256(
            ec_payload,
            MANIFEST_SIGNED_LEN,
            &ec_payload[MANIFEST_SIGNED_LEN],
            sig_len,
            pubkey_pem,
            pubkey_pem_len);
        if (sig_err != ESP_OK) {
            return sig_err;
        }
    }

    if (min_bundle_version > 0u && meta.bundle_version < min_bundle_version) {
        return ESP_ERR_INVALID_VERSION;
    }

    /* 4. Skip optional RFC 1952 fields (FNAME, FCOMMENT, FHCRC) if present */
    if ((flg & GZIP_FLG_FNAME) != 0u) {
        while (pos < gz_len - GZIP_TRAILER_LEN && gz_data[pos] != 0u) {
            pos++;
        }
        if (pos >= gz_len - GZIP_TRAILER_LEN) {
            return ESP_ERR_INVALID_SIZE;
        }
        pos++;
    }
    if ((flg & GZIP_FLG_FCOMMENT) != 0u) {
        while (pos < gz_len - GZIP_TRAILER_LEN && gz_data[pos] != 0u) {
            pos++;
        }
        if (pos >= gz_len - GZIP_TRAILER_LEN) {
            return ESP_ERR_INVALID_SIZE;
        }
        pos++;
    }
    if ((flg & GZIP_FLG_FHCRC) != 0u) {
        if (pos + 2u > gz_len - GZIP_TRAILER_LEN) {
            return ESP_ERR_INVALID_SIZE;
        }
        pos += 2u;
    }

    /* 5. Streaming raw Deflate decompression with Zip-Bomb guard + SHA256/CRC32 check */
    const size_t deflate_len = (gz_len - GZIP_TRAILER_LEN) - pos;
    const uint8_t *trailer = &gz_data[gz_len - GZIP_TRAILER_LEN];
    const uint32_t expected_crc32 = read_le32(&trailer[0]);
    const uint32_t expected_isize = read_le32(&trailer[4]);

    if ((size_t)expected_isize > max_uncompressed_bytes) {
        return ESP_ERR_NO_MEM;
    }

    uint8_t chunk_buf[STREAM_CHUNK_BYTES];
    z_stream strm = {0};
    strm.next_in = (Bytef *)&gz_data[pos];
    strm.avail_in = (uInt)deflate_len;

    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
        return ESP_FAIL;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    uLong running_crc = crc32(0L, Z_NULL, 0);
    size_t total_out = 0;
    esp_err_t result = ESP_OK;

    while (true) {
        strm.next_out = chunk_buf;
        strm.avail_out = sizeof(chunk_buf);

        int zret = inflate(&strm, Z_NO_FLUSH);
        size_t produced = sizeof(chunk_buf) - (size_t)strm.avail_out;

        if (produced > 0u) {
            total_out += produced;
            if (total_out > max_uncompressed_bytes || total_out > (size_t)expected_isize) {
                result = ESP_ERR_NO_MEM; /* Zip-Bomb / ISIZE mismatch aborted */
                break;
            }
            running_crc = crc32(running_crc, chunk_buf, (uInt)produced);
            mbedtls_sha256_update(&sha_ctx, chunk_buf, produced);
        }

        if (zret == Z_STREAM_END) {
            if (strm.avail_in != 0u) {
                result = ESP_ERR_INVALID_ARG; /* Trailing garbage before trailer */
            }
            break;
        }
        if (zret != Z_OK) {
            result = ESP_ERR_INVALID_ARG;
            break;
        }
    }

    uint8_t actual_sha256[32];
    mbedtls_sha256_finish(&sha_ctx, actual_sha256);
    mbedtls_sha256_free(&sha_ctx);
    inflateEnd(&strm);

    if (result != ESP_OK) {
        return result;
    }
    if ((uint32_t)total_out != expected_isize || (uint32_t)running_crc != expected_crc32) {
        return ESP_ERR_INVALID_CRC;
    }
    if (memcmp(actual_sha256, meta.uncompressed_sha256, 32u) != 0) {
        return ESP_ERR_INVALID_CRC;
    }

    meta.uncompressed_size = total_out;
    *out_meta = meta;
    return ESP_OK;
}

esp_err_t esp_cockpit_bundle_format_csp(
    const esp_cockpit_bundle_meta_t *meta,
    char *out_csp,
    size_t csp_capacity)
{
    if (meta == NULL || out_csp == NULL || csp_capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    unsigned char script_b64[48] = {0};
    unsigned char style_b64[48] = {0};
    size_t olen = 0;

    if (mbedtls_base64_encode(script_b64, sizeof(script_b64), &olen, meta->script_sha256, 32u) != 0 ||
        mbedtls_base64_encode(style_b64, sizeof(style_b64), &olen, meta->style_sha256, 32u) != 0) {
        return ESP_FAIL;
    }

    int written = snprintf(
        out_csp,
        csp_capacity,
        "default-src 'none'; "
        "script-src 'sha256-%s'; "
        "style-src 'sha256-%s'; "
        "img-src 'self' data:; "
        "connect-src 'self' wss:; "
        "form-action 'self'; "
        "frame-ancestors 'none'; "
        "base-uri 'none'",
        (const char *)script_b64,
        (const char *)style_b64);

    if (written < 0 || (size_t)written >= csp_capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

```

---

## 4. 单元测试与边界用例清单（Unity / Host 侧）

建议将以下 7 组用例纳入 Unity 单元测试套，用于验证打包脚本与 C 解析器的互操作性：

1. **标准签名包正向通过**：使用 `pack_webui.py` 生成带 P-256 签名的 `.gz`，验证 `esp_cockpit_bundle_verify()` 返回 `ESP_OK`，且 `esp_cockpit_bundle_format_csp()` 输出与浏览器实测哈希完全一致。
2. **`XLEN` 篡改与截断防护**：将偏移 `10..11` 的 `XLEN` 改小（`< 110`）或改大超出文件总长度，验证 C 解析器在读取扩展字段前即返回 `ESP_ERR_INVALID_SIZE`，无越界读。
3. **106 字节元数据任意 1 bit 翻转**：篡改 `bundle_version`、`script_sha256` 或 `uncompressed_sha256` 中的任意 1 位，验证 `mbedtls_pk_verify()` 返回 `ESP_ERR_INVALID_STATE`（拒绝加载并触发回退）。

4. **协议主版本不兼容**：打包 `protocol_major = 2` 的合法签名包，验证 `expected_proto_major = 1` 时返回 `ESP_ERR_INVALID_VERSION`。

5. **高压缩比 Zip-Bomb 拦截**：构造尾部 `ISIZE` 伪造为 `1024` 字节、但实际 Deflate 流解压后超过 `max_uncompressed_bytes`（`2 MiB`）的恶意包，验证解压循环在累计字节超限时立即中止并返回 `ESP_ERR_NO_MEM`。

6. **标准 `gunzip` 工具兼容性**：对 `pack_webui.py` 输出产物执行 Linux 标准 `gzip -t` 与 `gunzip -c`，验证标准工具可无警告完整还原原始 `index.html`。

7. **`bundle_version` 防回滚拦截**：传入 `min_bundle_version = 10`，验证合法签名的 `bundle_version = 9` 包被拒绝并返回 `ESP_ERR_INVALID_VERSION`；`bundle_version = 10` 允许通过（支持同版本重装）。
