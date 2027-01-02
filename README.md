# ESP-Cockpit

> **Language**: English | [中文](./README_CN.md)

An independent, modular ESP-IDF component for building secure local Web Portals on Espressif SoCs using JSON-RPC 2.0 over HTTPS/WSS.

> **Current Status**: **`v1.1.2` hardening update (P1/P2 review fixes closed; WebUI `--bundle-version 3`; pending next live-board 30-min composite-push regression pass)**. Built on frozen `v1.1.0` specifications `docs/02/03/04/07` (`include/esp_cockpit.h` unchanged: 34 public APIs, 11 types, 38 `limits`), `v1.1.2` resolves all P1/P2 findings from the `v1.1.1` project review (transport shutdown/reload draining races, unbounded worker join, Context A HTTP RPC preflight & `200 OK` `-32006` busy semantics, subscription stale `conn_gen` rejection & oversized report termination, `emit_error()` clamping, static quota locks, `factory_reset()` atomic RAM/event semantics, KDF iteration bounds, PKI/transport secret zeroization, WebUI nullable `struct`/`array`, `WsClient` stale-socket guard, conflict validation/diff fixes, `raw` Copy/`.bin` export, EN/ZH validation i18n, async example event handling, dynamic Flow 6 cert check, and hardware-less mock Playwright + axe-core L3 suite). `v1.1.1` dual-config live-board regression evidence (Config-B Ethernet `8a93791`, Config-A Wi-Fi STA `388bf23`, zero `-dirty`) remains archived in `docs/evidence/v1.1.1-closure-2026-12-31/`. Prior `v1.1.0` Config-B 30-min stress and `v1.0.0` dual-config 1h 5+5 soaks + Config-B 30-min idle-timeout `4401` carry forward. Browser verification for `v1.0.0` ran on Windows Edge/Chrome and iOS Safari (**macOS Safari/Chrome, Android Chrome, and manual screen-reader testing were cancelled for v1.0 due to unavailable test conditions**). Product/manufacturing sign-offs remain manufacturer responsibilities per `docs/06-qa-and-support-matrix.md`.

## Target Baseline

- **ESP-IDF**: `v6.1.1`
- **SoC / Module**: `esp32s31` (`ESP32-S31-WROOM-3`, 16 MB Flash / 16 MB Octal PSRAM)
- **Board**: `ESP32-S31-Function-CoreBoard-1`

## Repository Layout

- `include/esp_cockpit.h` — Public C API (`ESP_COCKPIT_API_MAJOR = 1`, 34 functions)
- `src/{core,transport,rpc,security,webui,sub}/` — Modular component implementation
- `cmake/webui_embed.cmake` — Pure CMake RFC 1952 Gzip `FEXTRA` validator and embed helper
- `tools/pack_webui.py` — Single-page WebUI packager & ECDSA-SHA256 signer (stdlib-only in unsigned mode)
- `tools/gen_weak_passwords.py` — Offline `ECWP` v1 weak password denylist generator (stdlib-only)
- `webui/` — Default Preact + TypeScript + Vite single-file WebUI source (ESP-IDF firmware builds never require Node.js)
- `assets/` — Prebuilt `webui_default.gz`, `webui_default.NOTICE` (Preact MIT), Top 10k `weak_passwords_default.txt`, and `weak_passwords_default.NOTICE`
- `examples/basic_external_network/` — Runnable ESP-IDF reference example (Ethernet Config-B default, optional Wi-Fi STA Config-A via Kconfig)
- `test_apps/bsp_smoke_test/` — ESP32-S31 BSP smoke test app and host verifier
- `test_apps/cockpit_e2e_test/` — Component-level E2E, boundary, and 5+5 stress test app (`e2e_verify.py`, `p0_boundary_verify.py`, `fi_verify.py`, `stress_5x5.py`, `idle_timeout_verify.py`, `verify_example.py`)
- `test/include/esp_cockpit_test_fi.h` — Private white-box fault injection header (test builds only)
- `test/host/` — Linux host tests (Unity, ASan/UBSan, FI hooks, gnu17/gnu23/gnu++20/gnu++26, CMake validator, packager, and ECWP generator tests)
- `test/e2e_webui/` — Playwright + axe-core browser L3 suites (live-board `cockpit.spec.ts` and hardware-less mock `npm run test:mock` / `mock.spec.ts`)
- `docs/` — Governance, PRD, frozen v1.0 / v1.1.x specifications, internal design, QA support matrix, and sanitized evidence archives (start at [docs/00-architecture-and-governance.md](docs/00-architecture-and-governance.md))

## Installation

Add `esp-cockpit` to your component's `idf_component.yml`. Installing directly from Git works immediately without a registry namespace:

```yaml
dependencies:
  esp-cockpit:
    git: "https://github.com/liang-zhu-zi/esp-cockpit.git"
    version: "v1.1.2"
```

When consuming from the ESP Component Registry, specify the published namespace prefix (`<namespace>/esp-cockpit`):

```yaml
dependencies:
  <namespace>/esp-cockpit:
    version: "^1.1.0"
```

### Required Upstream `sdkconfig` Options

ESP-Cockpit checks these prerequisites at CMake configure time:

- `CONFIG_ESP_HTTPS_SERVER_ENABLE=y`
- `CONFIG_HTTPD_WS_SUPPORT=y`
- `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`
- `CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y`
- `CONFIG_LWIP_MAX_SOCKETS >= 20`
- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` (strongly recommended with PSRAM)
- `CONFIG_NVS_ENCRYPTION=y` (strongly recommended for device private keys and admin KDF credentials at rest)

### Minimal C Integration

```c
#include "esp_cockpit.h"

esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
cfg.tls.device_hostname = "esp-demo.local";
cfg.tls.storage_namespace = "cockpit";
cfg.tls.ca_bundle_pem = ca_pem_start;
cfg.tls.ca_bundle_pem_len = (size_t)(ca_pem_end - ca_pem_start);
cfg.tls.initial_cert_pem = cert_pem_start;
cfg.tls.initial_cert_pem_len = (size_t)(cert_pem_end - cert_pem_start);
cfg.tls.initial_key_pem = key_pem_start;
cfg.tls.initial_key_pem_len = (size_t)(key_pem_end - key_pem_start);

esp_cockpit_handle_t cockpit = NULL;
ESP_ERROR_CHECK(esp_cockpit_new(&cfg, &k_app_descriptor, &cockpit));
ESP_ERROR_CHECK(esp_cockpit_register_event_handler(cockpit, on_cockpit_event, NULL));
ESP_ERROR_CHECK(esp_cockpit_start(cockpit));
ESP_ERROR_CHECK(esp_cockpit_set_external_network_ready(cockpit, true));
```

See [examples/basic_external_network/README.md](examples/basic_external_network/README.md) for a full runnable example including callbacks, persistence, and serial commands.

## Quick Start (Host Tests)

```bash
cmake -S test/host -B build-host -DESP_COCKPIT_HOST_SANITIZERS=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

## Quick Start (Reference Example)

`examples/basic_external_network` defaults to **Config-B (RGMII Ethernet `YT8531`)** on `ESP32-S31-Function-CoreBoard-1`. It ships with a **development-only** self-signed CA and leaf certificate (`esp-demo.local`)—never reuse them in production.

> **eFuse Warning**: `examples/basic_external_network/sdkconfig.defaults` enables HMAC Encrypted NVS (`CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3`). Flashing and booting it as-is **permanently burns eFuse `BLOCK_KEY3`** on the target chip. Read [examples/basic_external_network/README.md](examples/basic_external_network/README.md) before flashing if you want to test without burning eFuse.

```bash
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

To run in **Config-A (Wi-Fi STA)** mode, enable `CONFIG_EXAMPLE_NET_WIFI_STA` and set `CONFIG_EXAMPLE_WIFI_SSID` / `CONFIG_EXAMPLE_WIFI_PASSWORD` via `idf.py menuconfig` (or a temporary untracked `sdkconfig.defaults` override). See [examples/basic_external_network/README.md](examples/basic_external_network/README.md) for CA import, `esp-demo.local` mapping, and `INIT_OPEN` serial commands.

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
  --bundle-version 3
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
| `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH` | `""` | Path to custom `FEXTRA` WebUI bundle when `CUSTOM_EMBEDDED_WEBUI=y` |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH` | `""` | Custom weak password denylist path (defaults to `assets/weak_passwords_default.txt`) |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES` | `10000` | Maximum entries compiled into the `ECWP` v1 denylist table |
| `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` | `n` | Test-only white-box FI hooks (never enable in production or examples) |

## License

See [LICENSE](LICENSE).
