#!/usr/bin/env python3
"""Host tests for tools/pack_webui.py and committed assets/webui_default.gz."""

import builtins
import subprocess
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
PACK_SCRIPT = REPO_ROOT / "tools" / "pack_webui.py"
DEFAULT_HTML = REPO_ROOT / "webui" / "index.html"
DEFAULT_GZ = REPO_ROOT / "assets" / "webui_default.gz"


def load_pack_module_without_cryptography() -> dict:
    code = PACK_SCRIPT.read_text(encoding="utf-8")
    ns = {"__name__": "pack_webui_host_test"}
    real_import = builtins.__import__

    def guarded_import(name, *args, **kwargs):
        if name.startswith("cryptography"):
            raise AssertionError("cryptography must not be imported in unsigned mode")
        return real_import(name, *args, **kwargs)

    builtins.__import__ = guarded_import
    try:
        exec(compile(code, str(PACK_SCRIPT), "exec"), ns)
    finally:
        builtins.__import__ = real_import
    return ns


def main() -> None:
    ns = load_pack_module_without_cryptography()

    # 1. Verify committed assets/webui_default.gz is self-consistent and CSP-compliant
    #    without requiring Node.js in C/ESP-IDF test environments.
    actual_gz = DEFAULT_GZ.read_bytes()
    subprocess.run(["gzip", "-t", str(DEFAULT_GZ)], check=True)
    gunzipped = subprocess.check_output(["gunzip", "-c", str(DEFAULT_GZ)])
    inspector = ns["StrictCspHtmlInspector"]()
    inspector.feed(gunzipped.decode("utf-8"))
    inspector.close()
    assert len(inspector.scripts) <= 1 and len(inspector.styles) <= 1

    rebuilt_gz, rebuilt_html, _, _ = ns["build_fextra_bundle"](
        html_bytes=gunzipped,
        protocol_major=1,
        bundle_version=1,
        private_key_pem=None,
    )
    assert rebuilt_html == gunzipped
    assert actual_gz == rebuilt_gz, "assets/webui_default.gz failed FEXTRA round-trip verification"

    # 2. Verify Vite HTML entry exists.
    assert DEFAULT_HTML.is_file(), "webui/index.html missing"

    # 3. Verify BOM stripping & CRLF -> LF normalization.
    crlf_html = (
        "\ufeff<!doctype html>\r\n<html><head><style>body{margin:0;}\r\n</style></head>"
        "<body><script>const x = 1; el.onclick = () => {};\r\n</script></body></html>\r\n"
    )
    gz_bytes, norm_bytes, _, _ = ns["build_fextra_bundle"](
        html_bytes=crlf_html.encode("utf-8"),
        protocol_major=1,
        bundle_version=1,
        private_key_pem=None,
    )
    assert b"\r" not in norm_bytes
    assert not norm_bytes.startswith(b"\xef\xbb\xbf")

    with tempfile.TemporaryDirectory() as tmp:
        out_path = Path(tmp) / "test.gz"
        out_path.write_bytes(gz_bytes)
        subprocess.run(["gzip", "-t", str(out_path)], check=True)
        assert subprocess.check_output(["gunzip", "-c", str(out_path)]) == norm_bytes

    # 4. Verify strict CSP negative cases.
    bad_cases = [
        ("ext stylesheet", '<html><head><link rel="stylesheet" href="https://example.com/a.css"></head></html>'),
        ("ext modulepreload", '<html><head><link rel="modulepreload" href="/assets/x.js"></head></html>'),
        ("javascript href", '<html><body><a href="javascript:alert(1)">x</a></body></html>'),
        ("inline onclick", '<html><body><button onclick="x()">x</button></body></html>'),
        ("inline style", '<html><body><div style="color:red">x</div></body></html>'),
    ]
    for label, html in bad_cases:
        try:
            ns["build_fextra_bundle"](html.encode("utf-8"), 1, 1, None)
        except ValueError:
            pass
        else:
            raise AssertionError(f"Expected ValueError for negative case: {label}")

    print("test_pack_webui: PASS")


if __name__ == "__main__":
    main()
