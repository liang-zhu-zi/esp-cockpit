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

