# FEXTRA 打包与 C 端校验参考实现

> **文档状态**：工程参考实现（与 `04-spec-webui.md` 及 `tools/pack_webui.py` 对齐，不替代对外规范契约）。

## 1. Gzip `FEXTRA` 二进制布局与偏移契约

为严格符合 RFC 1952（第 2.3.1.1 节）与 `04-spec-webui.md` 第 1.2 节规范，当 Gzip 标志位 `FLG.FEXTRA`（`0x04`）置位时，紧随 10 字节基础 Gzip 头之后的是 2 字节外层扩展区总长度 **`XLEN`**，其后才是 `'E' 'C'` 子字段与 Manifest 载荷：

| 字节偏移 | 字段名 | 长度 | 字节序 / 编码 | 取值与校验约束 |
| --- | --- | --- | --- | --- |
| `0..1` | `ID1`, `ID2` | 2 B | 固定魔数 | `0x1F`, `0x8B` |
| `2` | `CM` | 1 B | `uint8` | `0x08`（Deflate 压缩方法） |
| `3` | `FLG` | 1 B | 位掩码 | 必须包含 `0x04`（`FEXTRA`）；构建脚本固定输出 `0x04` |
| `4..7` | `MTIME` | 4 B | 小端 `uint32` | 建议填 `0x00000000` 以保证确定性构建 |
| `8..9` | `XFL`, `OS` | 2 B | `uint8` × 2 | `0x02`（最高压缩比）, `0xFF`（未知 OS） |
| **`10..11`** | **`XLEN`** | **2 B** | **小端 `uint16`** | **外层扩展区总字节数，单子字段时严格等于 `4 + LEN`** |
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
Dependencies: stdlib only for unsigned mode; `pip install cryptography` required only when --key is provided.
"""

import argparse
import base64
import hashlib
import struct
import zlib
from html.parser import HTMLParser
from pathlib import Path
from typing import List, Optional, Tuple

SIGNED_PAYLOAD_LEN = 106  # 4 + 2 + 4 + 32 + 32 + 32
MAX_SUBFIELD_LEN = 200
DEFAULT_MAX_UNCOMPRESSED_BYTES = 2 * 1024 * 1024
GZIP_ID1_ID2 = b"\x1f\x8b"
GZIP_CM_DEFLATE = 8
GZIP_FLG_FEXTRA = 0x04
SUBFIELD_ID = b"EC"
MANIFEST_MAGIC = b"ECUI"


class StrictCspHtmlInspector(HTMLParser):
    """Inspect HTML tags for strict CSP compliance without false-positives on JS/CSS text."""

    def __init__(self) -> None:
        super().__init__(convert_charrefs=False)
        self.scripts: List[str] = []
        self.styles: List[str] = []
        self._active_tag: Optional[str] = None
        self._active_buf: List[str] = []

    def handle_starttag(self, tag: str, attrs: List[Tuple[str, Optional[str]]]) -> None:
        tag_lower = tag.lower()
        attr_map = {name.lower(): (val or "") for name, val in attrs}
        for attr_name, attr_val in attrs:
            attr_lower = attr_name.lower()
            val_str = attr_val or ""
            if attr_lower.startswith("on"):
                raise ValueError(
                    f"Inline event handler attribute '{attr_name}' on <{tag_lower}> violates strict CSP"
                )
            if attr_lower == "style":
                raise ValueError(
                    f"Inline style=\"...\" attribute on <{tag_lower}> violates strict CSP"
                )
            if tag_lower == "script" and attr_lower == "src":
                raise ValueError("External <script src=...> is forbidden in self-contained bundle")
            if attr_lower in ("href", "src", "action", "formaction"):
                if val_str.lstrip().lower().startswith("javascript:"):
                    raise ValueError(
                        f"javascript: URI in '{attr_name}' on <{tag_lower}> violates strict CSP"
                    )

        if tag_lower == "link":
            rel_tokens = set(attr_map.get("rel", "").lower().split())
            href_val = attr_map.get("href", "").lstrip()
            if rel_tokens & {"stylesheet", "modulepreload", "preload"}:
                if href_val and not href_val.lower().startswith("data:"):
                    raise ValueError(
                        f"External <link rel=\"{attr_map.get('rel', '')}\" href=\"{href_val}\"> "
                        "is forbidden in self-contained bundle"
                    )

        if tag_lower in ("script", "style"):
            if self._active_tag is not None:
                raise ValueError(f"Nested <{tag_lower}> inside <{self._active_tag}> is invalid")
            self._active_tag = tag_lower
            self._active_buf = []

    def handle_data(self, data: str) -> None:
        if self._active_tag is not None:
            self._active_buf.append(data)

    def handle_endtag(self, tag: str) -> None:
        tag_lower = tag.lower()
        if self._active_tag == tag_lower:
            content = "".join(self._active_buf)
            if tag_lower == "script":
                self.scripts.append(content)
            else:
                self.styles.append(content)
            self._active_tag = None
            self._active_buf = []

    def close(self) -> None:
        super().close()
        if self._active_tag is not None:
            raise ValueError(f"Unclosed <{self._active_tag}> tag in HTML bundle")
        if len(self.scripts) > 1:
            raise ValueError(f"HTML must contain at most ONE <script> tag, found {len(self.scripts)}")
        if len(self.styles) > 1:
            raise ValueError(f"HTML must contain at most ONE <style> tag, found {len(self.styles)}")


def normalize_html_bytes(raw_html_bytes: bytes) -> bytes:
    """Strip optional UTF-8 BOM and normalize CRLF/CR line endings to LF to match HTML5 CSP hashing."""
    html_text = raw_html_bytes.decode("utf-8")
    if html_text.startswith("\ufeff"):
        html_text = html_text[1:]
    html_text = html_text.replace("\r\n", "\n").replace("\r", "\n")
    return html_text.encode("utf-8")


def build_fextra_bundle(
    html_bytes: bytes,
    protocol_major: int,
    bundle_version: int,
    private_key_pem: Optional[bytes] = None,
    max_uncompressed_bytes: int = DEFAULT_MAX_UNCOMPRESSED_BYTES,
) -> Tuple[bytes, bytes, bytes, bytes]:
    if not (0 <= protocol_major <= 0xFFFF):
        raise ValueError(f"protocol_major out of uint16 range: {protocol_major}")
    if not (1 <= bundle_version <= 0xFFFFFFFF):
        raise ValueError(f"bundle_version must be in [1, 0xFFFFFFFF], got {bundle_version}")

    normalized_bytes = normalize_html_bytes(html_bytes)
    if len(normalized_bytes) > max_uncompressed_bytes:
        raise ValueError(
            f"Normalized HTML size {len(normalized_bytes)} exceeds limit {max_uncompressed_bytes}"
        )
    html_text = normalized_bytes.decode("utf-8")

    inspector = StrictCspHtmlInspector()
    inspector.feed(html_text)
    inspector.close()

    uncompressed_sha256 = hashlib.sha256(normalized_bytes).digest()
    script_sha256 = (
        hashlib.sha256(inspector.scripts[0].encode("utf-8")).digest()
        if inspector.scripts
        else b"\x00" * 32
    )
    style_sha256 = (
        hashlib.sha256(inspector.styles[0].encode("utf-8")).digest()
        if inspector.styles
        else b"\x00" * 32
    )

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

    # 2. Lazily import cryptography and sign with ECDSA-SHA256 on NIST P-256 (ASN.1 DER) if key provided
    signature = b""
    if private_key_pem is not None:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec

        priv_key = serialization.load_pem_private_key(private_key_pem, password=None)
        if not isinstance(priv_key, ec.EllipticCurvePrivateKey) or not isinstance(
            priv_key.curve, ec.SECP256R1
        ):
            raise TypeError("Private key must be EC NIST P-256 (secp256r1 / prime256v1)")
        signature = priv_key.sign(signed_payload, ec.ECDSA(hashes.SHA256()))

    # 3. Assemble RFC 1952 FEXTRA field: XLEN (2B) + SI1(1B) + SI2(1B) + LEN(2B) + Payload
    subfield_len = len(signed_payload) + len(signature)
    if subfield_len > MAX_SUBFIELD_LEN:
        raise ValueError(f"FEXTRA subfield LEN {subfield_len} exceeds limit {MAX_SUBFIELD_LEN}")
    xlen = 4 + subfield_len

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
    deflate_payload = compressor.compress(normalized_bytes) + compressor.flush()
    crc32_val = zlib.crc32(normalized_bytes) & 0xFFFFFFFF
    isize_val = len(normalized_bytes) & 0xFFFFFFFF
    gzip_trailer = struct.pack("<II", crc32_val, isize_val)

    full_gz = gzip_header + fextra_block + deflate_payload + gzip_trailer
    return full_gz, normalized_bytes, script_sha256, style_sha256


def main() -> None:
    parser = argparse.ArgumentParser(description="Package ESP-Cockpit WebUI into signed Gzip bundle")
    parser.add_argument("--input", "-i", type=Path, required=True, help="Input self-contained index.html")
    parser.add_argument("--output", "-o", type=Path, required=True, help="Output webui.gz")
    parser.add_argument("--key", "-k", type=Path, default=None, help="NIST P-256 private key PEM (optional for embedded)")
    parser.add_argument("--protocol-major", type=int, default=1, help="JSON-RPC protocol major version (default: 1)")
    parser.add_argument("--bundle-version", type=int, required=True, help="Monotonic uint32 bundle version (>= 1)")
    parser.add_argument(
        "--max-uncompressed-bytes",
        type=int,
        default=DEFAULT_MAX_UNCOMPRESSED_BYTES,
        help="Hard uncompressed HTML size cap in bytes (default: 2097152)",
    )
    args = parser.parse_args()

    html_bytes = args.input.read_bytes()
    priv_pem = args.key.read_bytes() if args.key else None

    gz_bytes, normalized_bytes, script_sha, style_sha = build_fextra_bundle(
        html_bytes=html_bytes,
        protocol_major=args.protocol_major,
        bundle_version=args.bundle_version,
        private_key_pem=priv_pem,
        max_uncompressed_bytes=args.max_uncompressed_bytes,
    )

    # Self-verify decompression using Python stdlib zlib (wbits = 16 + MAX_WBITS parses FEXTRA)
    assert zlib.decompress(gz_bytes, wbits=16 + zlib.MAX_WBITS) == normalized_bytes

    args.output.write_bytes(gz_bytes)
    zero_hash = b"\x00" * 32
    script_src = (
        "'none'"
        if script_sha == zero_hash
        else f"'sha256-{base64.b64encode(script_sha).decode('ascii')}'"
    )
    style_src = (
        "'none'"
        if style_sha == zero_hash
        else f"'sha256-{base64.b64encode(style_sha).decode('ascii')}'"
    )
    print(f"Packed {args.output} ({len(normalized_bytes)} B raw -> {len(gz_bytes)} B gz)")
    print(f"script-src {script_src}")
    print(f"style-src  {style_src}")


if __name__ == "__main__":
    main()

```

---

## 3. 嵌入式 C 解析与校验参考实现（ESP-IDF）

以下代码基于 ESP-IDF 内置的 `mbedtls` 与 ESP Component Registry 中的 `zlib` 组件（ESP-IDF 本体不内置 `zlib`，须在组件 `idf_component.yml` 中显式声明并锁定版本）实现：

1. **严格边界解析**：校验 RFC 1952 头、外层 `XLEN` 及子字段 `LEN`，防止畸形包越界读取；
2. **ECDSA-SHA256 验签**：支持可选或强制验签（Flash FS 动态更新包强制验签），使用 `mbedtls_pk_verify` 验证 106 字节定长元数据；

3. **流式防 Zip Bomb 解压与零整包常驻内存**：提供基于流式回调接口的 `esp_cockpit_bundle_verify_stream()`，以及面向 XIP 内嵌资源的 `_mem()` 与面向 Flash FS 文件的 `_file()` 封装；`start()`、`frontend_install_commit()` 及 `GET /` 均无需将整份 Flash FS 资源包读入连续 RAM 缓冲（校验完成后缓存 `ETag` 与 CSP 元数据，`GET /` 按 4 KiB 分块流式发送）；

4. **动态 CSP 响应头生成**：从 Manifest 摘要生成 Base64 哈希并拼装完整 `Content-Security-Policy` 响应头（全零摘要对应 `'none'`）。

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

#define ESP_COCKPIT_CSP_MAX_LEN 320u

typedef struct {
    uint16_t protocol_major;
    uint32_t bundle_version;
    uint8_t  uncompressed_sha256[32];
    uint8_t  script_sha256[32];
    uint8_t  style_sha256[32];
    bool     has_signature;
    bool     signature_verified;
    size_t   uncompressed_size;
} esp_cockpit_bundle_meta_t;

/**
 * @brief Streaming byte reader callback for gzip bundle verification.
 * @return > 0 bytes read, 0 on EOF, < 0 on I/O failure.
 */
typedef int (*esp_cockpit_bundle_read_fn)(void *ctx, uint8_t *buf, size_t max_len);

/**
 * @brief Stream-parse FEXTRA manifest, verify ECDSA-SHA256 signature, and stream-verify deflate payload
 *        with Zip-Bomb protection and SHA-256 / CRC32 integrity checks without full-file buffering.
 * @note When pubkey_pem is non-NULL, pubkey_pem_len must include the trailing NUL byte.
 */
esp_err_t esp_cockpit_bundle_verify_stream(
    esp_cockpit_bundle_read_fn read_fn,
    void *read_ctx,
    size_t total_gz_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta);

/**
 * @brief Convenience wrapper over esp_cockpit_bundle_verify_stream() for in-memory / XIP embedded bundles.
 */
esp_err_t esp_cockpit_bundle_verify_mem(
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
 * @brief Convenience wrapper over esp_cockpit_bundle_verify_stream() for Flash FS bundle files.
 */
esp_err_t esp_cockpit_bundle_verify_file(
    const char *file_path,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta);

/**
 * @brief Format strict Content-Security-Policy header value from verified bundle metadata.
 * @note Emits 'none' for script-src / style-src when the corresponding SHA-256 is all zeros.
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "zlib.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "psa/crypto.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define GZIP_HEADER_BASE_LEN    10u
#define GZIP_TRAILER_LEN        8u
#define GZIP_FLG_FTEXT          (1u << 0)
#define GZIP_FLG_FHCRC          (1u << 1)
#define GZIP_FLG_FEXTRA         (1u << 2)
#define GZIP_FLG_FNAME          (1u << 3)
#define GZIP_FLG_FCOMMENT       (1u << 4)
#define GZIP_FLG_RESERVED       0xE0u

#define FEXTRA_SUBFIELD_HDR_LEN 4u    /* SI1(1) + SI2(1) + LEN(2) */
#define FEXTRA_MAX_XLEN         1024u /* Bounded FEXTRA buffer cap */
#define FEXTRA_MAX_EC_LEN       200u  /* 106-byte header + ASN.1 DER ECDSA P-256 sig */
#define MANIFEST_SIGNED_LEN     106u  /* magic(4) + major(2) + ver(4) + 3*sha256(96) */
#define STREAM_CHUNK_BYTES      4096u

static void *bundle_alloc(size_t size)
{
    if (size == 0u) {
        return NULL;
    }
#ifdef ESP_PLATFORM
    void *ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != NULL) {
        return ptr;
    }
#endif
    return malloc(size);
}

static void bundle_free(void *ptr)
{
    if (ptr != NULL) {
#ifdef ESP_PLATFORM
        heap_caps_free(ptr);
#else
        free(ptr);
#endif
    }
}

static voidpf bundle_zalloc(voidpf opaque, uInt items, uInt size)
{
    (void)opaque;
    if (items != 0u && size > (uInt)(SIZE_MAX / items)) {
        return Z_NULL;
    }
    return bundle_alloc((size_t)items * (size_t)size);
}

static void bundle_zfree(voidpf opaque, voidpf address)
{
    (void)opaque;
    bundle_free(address);
}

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

static bool is_all_zero_32(const uint8_t hash[32])
{
    uint8_t acc = 0;
    for (size_t i = 0; i < 32u; i++) {
        acc |= hash[i];
    }
    return acc == 0u;
}

static esp_err_t read_exact(
    esp_cockpit_bundle_read_fn read_fn,
    void *ctx,
    uint8_t *dst,
    size_t len)
{
    size_t done = 0;
    while (done < len) {
        int n = read_fn(ctx, dst + done, len - done);
        if (n < 0) {
            return ESP_FAIL;
        }
        if (n == 0) {
            return ESP_ERR_INVALID_SIZE;
        }
        done += (size_t)n;
    }
    return ESP_OK;
}

static esp_err_t skip_cstring_stream(
    esp_cockpit_bundle_read_fn read_fn,
    void *ctx,
    size_t *consumed,
    size_t max_allowed_end)
{
    uint8_t ch = 0;
    while (*consumed < max_allowed_end) {
        esp_err_t err = read_exact(read_fn, ctx, &ch, 1u);
        if (err != ESP_OK) {
            return err;
        }
        (*consumed)++;
        if (ch == 0u) {
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_SIZE;
}

static esp_err_t verify_ecdsa_p256_sha256(
    const uint8_t *signed_payload,
    size_t signed_len,
    const uint8_t *sig_der,
    size_t sig_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len)
{
    if (pubkey_pem == NULL || pubkey_pem_len == 0u ||
        pubkey_pem[pubkey_pem_len - 1u] != '\0' || sig_len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    /* ESP-IDF v6.1.1 ships Mbed TLS 4.1.1 / TF-PSA-Crypto: SHA-256 uses psa/crypto.h, while
     * ASN.1 DER ECDSA verification continues through mbedtls_pk_verify() (psa_verify_hash()
     * expects raw fixed-length r || s, not DER). Ensure psa_crypto_init() ran at startup. */
    uint8_t digest[32];
    size_t digest_len = 0u;
    if (psa_hash_compute(
            PSA_ALG_SHA_256,
            signed_payload,
            signed_len,
            digest,
            sizeof(digest),
            &digest_len) != PSA_SUCCESS ||
        digest_len != sizeof(digest)) {
        return ESP_FAIL;
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;

    esp_err_t err = ESP_ERR_INVALID_ARG;
    int ret = mbedtls_pk_parse_public_key(&pk, pubkey_pem, pubkey_pem_len);
    if (ret != 0) {
        goto cleanup;
    }

    /* Strictly enforce NIST P-256 (secp256r1 / prime256v1) via PSA key attributes. */
    if (mbedtls_pk_get_psa_attributes(&pk, PSA_KEY_USAGE_VERIFY_HASH, &attr) != 0) {
        goto cleanup;
    }
    const psa_key_type_t key_type = psa_get_key_type(&attr);
    const size_t key_bits = psa_get_key_bits(&attr);
    psa_reset_key_attributes(&attr);

    if (key_type != PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1) ||
        key_bits != 256u) {
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    ret = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof(digest), sig_der, sig_len);
    err = (ret == 0) ? ESP_OK : ESP_ERR_INVALID_STATE;

cleanup:
    psa_reset_key_attributes(&attr);
    mbedtls_pk_free(&pk);
    return err;
}

esp_err_t esp_cockpit_bundle_verify_stream(
    esp_cockpit_bundle_read_fn read_fn,
    void *read_ctx,
    size_t total_gz_len,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta)
{
    if (read_fn == NULL || out_meta == NULL || max_uncompressed_bytes == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (total_gz_len < GZIP_HEADER_BASE_LEN + 2u + FEXTRA_SUBFIELD_HDR_LEN + MANIFEST_SIGNED_LEN + GZIP_TRAILER_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t *xextra_buf = NULL;
    uint8_t *in_buf = NULL;
    uint8_t *out_buf = NULL;
    bool zlib_inited = false;
    bool sha_inited = false;
    z_stream strm = {0};
    psa_hash_operation_t sha_op = PSA_HASH_OPERATION_INIT;
    esp_err_t result = ESP_OK;

    /* 1. Read and validate RFC 1952 base header + 2-byte XLEN */
    uint8_t base_hdr[GZIP_HEADER_BASE_LEN + 2u];
    esp_err_t err = read_exact(read_fn, read_ctx, base_hdr, sizeof(base_hdr));
    if (err != ESP_OK) {
        return err;
    }
    if (base_hdr[0] != 0x1Fu || base_hdr[1] != 0x8Bu || base_hdr[2] != 8u) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t flg = base_hdr[3];
    if ((flg & GZIP_FLG_RESERVED) != 0u || (flg & GZIP_FLG_FEXTRA) == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint16_t xlen = read_le16(&base_hdr[GZIP_HEADER_BASE_LEN]);
    size_t consumed = sizeof(base_hdr);
    if (xlen < FEXTRA_SUBFIELD_HDR_LEN + MANIFEST_SIGNED_LEN ||
        xlen > FEXTRA_MAX_XLEN ||
        consumed + (size_t)xlen + GZIP_TRAILER_LEN > total_gz_len) {
        return ESP_ERR_INVALID_SIZE;
    }

    /* 2. Heap-allocate FEXTRA buffer (PSRAM-preferred) sized to actual XLEN */
    xextra_buf = (uint8_t *)bundle_alloc((size_t)xlen);
    if (xextra_buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = read_exact(read_fn, read_ctx, xextra_buf, (size_t)xlen);
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    consumed += (size_t)xlen;

    size_t pos = 0;
    const uint8_t *ec_payload = NULL;
    uint16_t ec_len = 0;

    while (pos < (size_t)xlen) {
        if (pos + FEXTRA_SUBFIELD_HDR_LEN > (size_t)xlen) {
            result = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        const uint8_t si1 = xextra_buf[pos];
        const uint8_t si2 = xextra_buf[pos + 1u];
        const uint16_t slen = read_le16(&xextra_buf[pos + 2u]);
        pos += FEXTRA_SUBFIELD_HDR_LEN;

        if (pos + (size_t)slen > (size_t)xlen) {
            result = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        if (si1 == (uint8_t)'E' && si2 == (uint8_t)'C') {
            if (ec_payload != NULL) {
                result = ESP_ERR_INVALID_ARG; /* Duplicate EC subfield forbidden */
                goto cleanup;
            }
            ec_payload = &xextra_buf[pos];
            ec_len = slen;
        }
        pos += (size_t)slen;
    }

    if (ec_payload == NULL || ec_len < MANIFEST_SIGNED_LEN || ec_len > FEXTRA_MAX_EC_LEN) {
        result = (ec_payload == NULL || ec_len < MANIFEST_SIGNED_LEN)
            ? ESP_ERR_NOT_FOUND
            : ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    /* 3. Parse 106-byte fixed Manifest fields */
    if (memcmp(ec_payload, "ECUI", 4u) != 0) {
        result = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    esp_cockpit_bundle_meta_t meta = {0};
    meta.protocol_major = read_le16(&ec_payload[4]);
    meta.bundle_version = read_le32(&ec_payload[6]);
    memcpy(meta.uncompressed_sha256, &ec_payload[10], 32u);
    memcpy(meta.script_sha256, &ec_payload[42], 32u);
    memcpy(meta.style_sha256, &ec_payload[74], 32u);

    const size_t sig_len = (size_t)ec_len - MANIFEST_SIGNED_LEN;
    meta.has_signature = (sig_len > 0u);
    meta.signature_verified = false;

    if (require_signature && !meta.has_signature) {
        result = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    /* Verify signature before checking version metadata so any 1-bit flip fails signature first. */
    if (require_signature || (meta.has_signature && pubkey_pem != NULL && pubkey_pem_len > 0u)) {
        esp_err_t sig_err = verify_ecdsa_p256_sha256(
            ec_payload,
            MANIFEST_SIGNED_LEN,
            &ec_payload[MANIFEST_SIGNED_LEN],
            sig_len,
            pubkey_pem,
            pubkey_pem_len);
        if (sig_err != ESP_OK) {
            result = sig_err;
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

    bundle_free(xextra_buf);
    xextra_buf = NULL;

    /* 4. Skip optional RFC 1952 fields (FNAME, FCOMMENT, FHCRC) if present */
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

    /* 5. Streaming raw Deflate decompression (PSRAM-preferred heap) + Zip-Bomb & SHA-256/CRC32 checks */
    if (consumed >= max_hdr_end) {
        result = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }
    size_t deflate_remaining = max_hdr_end - consumed;

    in_buf = (uint8_t *)bundle_alloc(STREAM_CHUNK_BYTES);
    out_buf = (uint8_t *)bundle_alloc(STREAM_CHUNK_BYTES);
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

    if (psa_hash_setup(&sha_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        result = ESP_FAIL;
        goto cleanup;
    }
    sha_inited = true;

    uLong running_crc = crc32(0L, Z_NULL, 0);
    size_t total_out = 0;

    while (true) {
        if (strm.avail_in == 0u && deflate_remaining > 0u) {
            size_t to_read = deflate_remaining < STREAM_CHUNK_BYTES ? deflate_remaining : STREAM_CHUNK_BYTES;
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

        int zret = inflate(&strm, Z_NO_FLUSH);
        size_t produced = STREAM_CHUNK_BYTES - (size_t)strm.avail_out;

        if (produced > 0u) {
            if (produced > max_uncompressed_bytes - total_out) {
                result = ESP_ERR_NO_MEM; /* Zip-Bomb budget exceeded */
                goto cleanup;
            }
            total_out += produced;
            running_crc = crc32(running_crc, out_buf, (uInt)produced);
            if (psa_hash_update(&sha_op, out_buf, produced) != PSA_SUCCESS) {
                result = ESP_FAIL;
                goto cleanup;
            }
        }

        if (zret == Z_STREAM_END) {
            if (deflate_remaining != 0u || strm.avail_in != 0u) {
                result = ESP_ERR_INVALID_ARG; /* Trailing garbage before trailer */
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
    size_t actual_sha256_len = 0u;
    sha_inited = false;
    if (psa_hash_finish(&sha_op, actual_sha256, sizeof(actual_sha256), &actual_sha256_len) != PSA_SUCCESS ||
        actual_sha256_len != sizeof(actual_sha256)) {
        result = ESP_FAIL;
        goto cleanup;
    }

    /* 6. Read and validate 8-byte Gzip trailer (CRC32 + ISIZE) */
    uint8_t trailer[GZIP_TRAILER_LEN];
    err = read_exact(read_fn, read_ctx, trailer, sizeof(trailer));
    if (err != ESP_OK) {
        result = err;
        goto cleanup;
    }
    const uint32_t expected_crc32 = read_le32(&trailer[0]);
    const uint32_t expected_isize = read_le32(&trailer[4]);

    if ((size_t)expected_isize > max_uncompressed_bytes) {
        result = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    if (total_out != (size_t)expected_isize || (uint32_t)running_crc != expected_crc32) {
        result = ESP_ERR_INVALID_CRC;
        goto cleanup;
    }
    if (memcmp(actual_sha256, meta.uncompressed_sha256, 32u) != 0) {
        result = ESP_ERR_INVALID_CRC;
        goto cleanup;
    }

    meta.uncompressed_size = total_out;
    *out_meta = meta;
    result = ESP_OK;

cleanup:
    if (sha_inited) {
        psa_hash_abort(&sha_op);
    }
    if (zlib_inited) {
        inflateEnd(&strm);
    }
    bundle_free(out_buf);
    bundle_free(in_buf);
    bundle_free(xextra_buf);
    return result;
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t offset;
} mem_reader_ctx_t;

static int mem_read_cb(void *ctx, uint8_t *buf, size_t max_len)
{
    mem_reader_ctx_t *m = (mem_reader_ctx_t *)ctx;
    size_t rem = m->len - m->offset;
    size_t n = rem < max_len ? rem : max_len;
    if (n > 0u) {
        memcpy(buf, m->data + m->offset, n);
        m->offset += n;
    }
    return (int)n;
}

esp_err_t esp_cockpit_bundle_verify_mem(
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
    if (gz_data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mem_reader_ctx_t ctx = {
        .data = gz_data,
        .len = gz_len,
        .offset = 0u,
    };
    return esp_cockpit_bundle_verify_stream(
        mem_read_cb,
        &ctx,
        gz_len,
        pubkey_pem,
        pubkey_pem_len,
        require_signature,
        expected_proto_major,
        min_bundle_version,
        max_uncompressed_bytes,
        out_meta);
}

static int file_read_cb(void *ctx, uint8_t *buf, size_t max_len)
{
    FILE *f = (FILE *)ctx;
    size_t n = fread(buf, 1u, max_len, f);
    if (n == 0u && ferror(f)) {
        return -1;
    }
    return (int)n;
}

esp_err_t esp_cockpit_bundle_verify_file(
    const char *file_path,
    const uint8_t *pubkey_pem,
    size_t pubkey_pem_len,
    bool require_signature,
    uint16_t expected_proto_major,
    uint32_t min_bundle_version,
    size_t max_uncompressed_bytes,
    esp_cockpit_bundle_meta_t *out_meta)
{
    if (file_path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *f = fopen(file_path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_size < 0) {
        fclose(f);
        return ESP_FAIL;
    }

    esp_err_t err = esp_cockpit_bundle_verify_stream(
        file_read_cb,
        f,
        (size_t)st.st_size,
        pubkey_pem,
        pubkey_pem_len,
        require_signature,
        expected_proto_major,
        min_bundle_version,
        max_uncompressed_bytes,
        out_meta);
    fclose(f);
    return err;
}

esp_err_t esp_cockpit_bundle_format_csp(
    const esp_cockpit_bundle_meta_t *meta,
    char *out_csp,
    size_t csp_capacity)
{
    if (meta == NULL || out_csp == NULL || csp_capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    char script_directive[64];
    char style_directive[64];
    unsigned char b64[48] = {0};
    size_t olen = 0;

    if (is_all_zero_32(meta->script_sha256)) {
        snprintf(script_directive, sizeof(script_directive), "'none'");
    } else {
        if (mbedtls_base64_encode(b64, sizeof(b64), &olen, meta->script_sha256, 32u) != 0) {
            return ESP_FAIL;
        }
        snprintf(script_directive, sizeof(script_directive), "'sha256-%s'", (const char *)b64);
    }

    if (is_all_zero_32(meta->style_sha256)) {
        snprintf(style_directive, sizeof(style_directive), "'none'");
    } else {
        if (mbedtls_base64_encode(b64, sizeof(b64), &olen, meta->style_sha256, 32u) != 0) {
            return ESP_FAIL;
        }
        snprintf(style_directive, sizeof(style_directive), "'sha256-%s'", (const char *)b64);
    }

    int written = snprintf(
        out_csp,
        csp_capacity,
        "default-src 'none'; "
        "script-src %s; "
        "style-src %s; "
        "img-src 'self' data:; "
        "connect-src 'self' wss:; "
        "form-action 'self'; "
        "frame-ancestors 'none'; "
        "base-uri 'none'",
        script_directive,
        style_directive);

    if (written < 0 || (size_t)written >= csp_capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

```

---

## 4. 单元测试与边界用例清单（Unity / Host 侧）

建议将以下 8 组用例纳入 Unity 单元测试与 `pytest` 打包测试套，用于验证打包脚本与 C 解析器的互操作性：

1. **标准签名包正向通过**：使用 `pack_webui.py` 生成带 P-256 签名的 `.gz`，验证 `esp_cockpit_bundle_verify_mem()` / `_file()` 返回 `ESP_OK`，且 `esp_cockpit_bundle_format_csp()` 输出与浏览器实测哈希完全一致。
2. **`XLEN` 篡改与截断防护**：将偏移 `10..11` 的 `XLEN` 改小（`< 110`）或改大超出文件总长度，验证 C 解析器在读取扩展字段前即返回 `ESP_ERR_INVALID_SIZE`，无越界读。
3. **106 字节元数据任意 1 bit 翻转**：篡改 `bundle_version`、`script_sha256` 或 `uncompressed_sha256` 中的任意 1 位，验证 `mbedtls_pk_verify()` 返回 `ESP_ERR_INVALID_STATE`（拒绝加载并触发回退）。

4. **协议主版本不兼容**：打包 `protocol_major = 2` 的合法签名包，验证 `expected_proto_major = 1` 时返回 `ESP_ERR_INVALID_VERSION`。

5. **高压缩比 Zip-Bomb 拦截**：构造尾部 `ISIZE` 伪造为 `1024` 字节、但实际 Deflate 流解压后超过 `max_uncompressed_bytes`（`2 MiB`）的恶意包，验证解压循环在累计字节超限时立即中止并返回 `ESP_ERR_NO_MEM`。

6. **标准 `gunzip` 工具兼容性**：对 `pack_webui.py` 输出产物执行 Linux 标准 `gzip -t` 与 `gunzip -c`，验证标准工具可无警告完整还原原始 `index.html`。

7. **`bundle_version` 防回滚拦截**：传入 `min_bundle_version = 10`，验证合法签名的 `bundle_version = 9` 包被拒绝并返回 `ESP_ERR_INVALID_VERSION`；`bundle_version = 10` 允许通过（支持同版本重装）。

8. **全零摘要 `'none'` 与 JS 标识符安全检查**：验证无 `<script>` / `<style>` 时 `esp_cockpit_bundle_format_csp()` 输出 `script-src 'none'` / `style-src 'none'`（而非 `'sha256-AAAA...'`）；同时验证 `pack_webui.py` 对 `<script>const one = 1; btn.onclick = () => {};</script>` 正常打包通过，而对 `<button onclick="alert(1)">` 或 `<div style="color:red">` 抛出 `ValueError`。
