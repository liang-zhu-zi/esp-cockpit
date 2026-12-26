# ESP-Cockpit

An independent, modular ESP-IDF component for building secure local Web Portals on Espressif SoCs using JSON-RPC 2.0 over HTTPS/WSS.

> **Current Status**: Phase 1–5 implementation and board verification are complete on `esp32s31` (`ESP32-S31-Function-CoreBoard-1`, `ESP-IDF v6.1.1`): pure-logic core/RPC/WebUI/security/subscription modules (Host CTests 15/15 with ASan/UBSan), Preact + TypeScript + Vite single-file WebUI (strict CSP, offline i18n, WCAG 2.2 AA), Gate 2/2.5 BSP smoke, Config-A/B 9/9 E2E, Playwright + axe-core live-board L3 checks, and Config-A/B 30-minute 5+5 stress tests with 34 calibrated `limits` defaults. Hardware configurations remain labeled **Candidate** in `docs/06-qa-and-support-matrix.md` pending multi-hour soak monitoring and the 6-platform manual browser/screen-reader matrix.

## Target Baseline

- **ESP-IDF**: `v6.1.1`
- **SoC / Module**: `esp32s31` (`ESP32-S31-WROOM-3`, 16 MB Flash / 16 MB Octal PSRAM)
- **Board**: `ESP32-S31-Function-CoreBoard-1`

## Repository Layout

- `include/esp_cockpit.h` — Public C API (`ESP_COCKPIT_API_MAJOR = 1`, 31 functions)
- `src/{core,transport,rpc,security,webui,sub}/` — Modular component implementation
- `cmake/webui_embed.cmake` — Pure CMake RFC 1952 Gzip `FEXTRA` validator and embed helper
- `tools/pack_webui.py` — Single-page WebUI packager & ECDSA-SHA256 signer (stdlib-only in unsigned mode)
- `tools/gen_weak_passwords.py` — Offline `ECWP` v1 weak password denylist generator (stdlib-only)
- `webui/` — Default Preact + TypeScript + Vite single-file WebUI source (ESP-IDF firmware builds never require Node.js)
- `assets/` — Prebuilt `webui_default.gz`, Top 10k `weak_passwords_default.txt`, and `weak_passwords_default.NOTICE`
- `examples/basic_external_network/` — Runnable ESP-IDF reference example (Ethernet Config-B default, optional Wi-Fi STA Config-A via Kconfig)
- `test_apps/bsp_smoke_test/` — ESP32-S31 BSP smoke test app and host verifier
- `test_apps/cockpit_e2e_test/` — Component-level E2E, boundary, and 5+5 stress test app (`e2e_verify.py`, `stress_5x5.py`)
- `test/include/esp_cockpit_test_fi.h` — Private white-box fault injection header (test builds only)
- `test/host/` — Linux host tests (Unity, ASan/UBSan, FI hooks, gnu17/gnu23/gnu++20/gnu++26, CMake validator, packager, and ECWP generator tests)
- `test/e2e_webui/` — Playwright + axe-core live-board browser L3 test suite
- `docs/` — Governance, PRD, RC specifications, internal design, QA support matrix, and sanitized evidence archives (start at [docs/00-architecture-and-governance.md](docs/00-architecture-and-governance.md))

## Quick Start (Host Tests)

```bash
cmake -S test/host -B build-host -DESP_COCKPIT_HOST_SANITIZERS=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

## Quick Start (Reference Example)

`examples/basic_external_network` defaults to **Config-B (RGMII Ethernet `YT8531`)** on `ESP32-S31-Function-CoreBoard-1`. It ships with a **development-only** self-signed CA and leaf certificate (`esp-demo.local`)—never reuse them in production.

```bash
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

To run in **Config-A (Wi-Fi STA)** mode, enable `CONFIG_EXAMPLE_NET_WIFI_STA` and set `CONFIG_EXAMPLE_WIFI_SSID` / `CONFIG_EXAMPLE_WIFI_PASSWORD` via `idf.py menuconfig` (or a temporary untracked `sdkconfig.defaults` override).

## Building & Signing the WebUI

Firmware builds consume the prebuilt `assets/webui_default.gz` directly without Node.js. When modifying `webui/`, rebuild and re-pack:

```bash
cd webui
npm ci
npm test
npm run build
cd ..
python3 tools/pack_webui.py \
  --input webui/dist/index.html \
  --output assets/webui_default.gz \
  --protocol-major 1 \
  --bundle-version 1
```

Pass `--key <p256-private-key.pem>` when signing Flash FS update bundles installed via `esp_cockpit_frontend_install_*()` (requires `cryptography`). Verify standard tooling compatibility with `gzip -t <bundle.gz>`.

## Key Kconfig Options

| Option | Default | Description |
| :--- | :--- | :--- |
| `CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT` | `y` | Device ECDSA P-256 CSR export, certificate import, and live TLS reload |
| `CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT` | `y` | Persistent ring buffer security audit log (`audit.list` / `esp_cockpit_audit_read`) |
| `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY` | `64` | Number of audit records retained in encrypted NVS |
| `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP` | `y` | Isolated port-80 SoftAP (`192.168.4.1`) local identity recovery channel |
| `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` | `100000` | PBKDF2-HMAC-SHA-256 iteration count for admin password hashing |
| `CONFIG_ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI` | `n` | Override `assets/webui_default.gz` with a custom `FEXTRA` bundle |
| `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` | `n` | Test-only white-box FI hooks (never enable in production or examples) |

## License

See [LICENSE](LICENSE).
