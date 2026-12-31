# ESP-Cockpit

> **Language**: English | [中文](./README_CN.md)

An independent, modular ESP-IDF component for building secure local Web Portals on Espressif SoCs using JSON-RPC 2.0 over HTTPS/WSS.

> **Current Status**: **`v1.1.0` released (`docs/02/03/04/07` promoted to formal frozen baselines; verified on `esp32s31` Config-A Wi-Fi & Config-B Ethernet)**. The upgrade splits cluster addressing into explicit `endpointId` + `clusterId` (with optional `endpointLabel` / `clusterLabel`), expands the data model to 11 types (9 scalars: `boolean`, `integer` + `step`, `number` + `step`/`precision`, `int64`/`uint64` decimal strings + `step`, `enum`, `string`, `bitmap`, `raw`, plus bounded `struct` and `array` with max depth `<= 2`), expands the public C API from 30 to **34** functions (adding 4 `esp_cockpit_arena_alloc_*()` callback arena helpers), and expands `limits` from 34 to **38** fields (`maxRawBytes = 1024`, `maxStructFields = 16`, `maxArrayItems = 32`, `maxValueArenaBytes = 16384`). Automated verification passed Host L1 (**`17/17`**, ASan/UBSan, C17/C23/C++20/C++26 including `test_datamodel_unit` and all 11-type macros), WebUI Vitest (**`18/18`**), reproducible `assets/webui_default.gz` (`102,967 B` raw → **`32,338 B`** gz, incl. adjacent `.save-notice`, inline `.cmd-op-status`, and floating `.ops-bar` UX polish), L3 TypeScript `tsc --noEmit` (0 errors), minimal-trimmed `esp32s31` build (`0xeb7e0 B`, 54% free), `compote component pack` (`475,384 B`, archive audited) + packed-example build (`0x153f90 B`, 34% free), dual-config live-board regression (**Config-A Wi-Fi STA & Config-B Ethernet**: 9/9 E2E including `ch1/io` 6-type read/write & Config-B `ch1_io_wss_push=5/5` composite WSS push, P0-1 boundary checks, white-box `FI-01..FI-05`, Playwright + axe-core L3 including interactive `Extended I/O` edit/save/refresh + post-UX-polish Config-B `playwright_l3_ux_config_b.log` with 0 CSP/WCAG 2.2 AA violations, and full-feature `examples/basic_external_network` w/ mDNS `esp-demo.local`), and Config-B 30-minute `stress_5x5.py` + 3-round Test D (`overall_pass=true`, HTTP `9,002/0`, WSS `17,998` msgs, `0` drops/`seq_err`/fatal/`ctrl queue full`, heap leak-free). Evidence is archived in `docs/evidence/datamodel-upgrade-2026-12-31/`. The 1h 5+5 soaks and 30-minute idle-timeout WSS `4401` verification (Config-B) carry forward from the `v1.0.0` archived baseline. Browser verification for `v1.0.0` ran on Windows Edge/Chrome and iOS Safari (**macOS Safari/Chrome, Android Chrome, and manual screen-reader testing were cancelled for v1.0 due to unavailable test conditions**). Product/manufacturing sign-offs remain manufacturer responsibilities per `docs/06-qa-and-support-matrix.md`.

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
- `test_apps/cockpit_e2e_test/` — Component-level E2E, boundary, and 5+5 stress test app (`e2e_verify.py`, `stress_5x5.py`, `idle_timeout_verify.py`)
- `test/include/esp_cockpit_test_fi.h` — Private white-box fault injection header (test builds only)
- `test/host/` — Linux host tests (Unity, ASan/UBSan, FI hooks, gnu17/gnu23/gnu++20/gnu++26, CMake validator, packager, and ECWP generator tests)
- `test/e2e_webui/` — Playwright + axe-core live-board browser L3 test suite
- `docs/` — Governance, PRD, frozen v1.0 specifications, internal design, QA support matrix, and sanitized evidence archives (start at [docs/00-architecture-and-governance.md](docs/00-architecture-and-governance.md))

## Installation

Add `esp-cockpit` to your component's `idf_component.yml`. Installing directly from Git works immediately without a registry namespace:

```yaml
dependencies:
  esp-cockpit:
    git: "https://github.com/liang-zhu-zi/esp-cockpit.git"
    version: "v1.1.0"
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
| `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH` | `""` | Path to custom `FEXTRA` WebUI bundle when `CUSTOM_EMBEDDED_WEBUI=y` |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH` | `""` | Custom weak password denylist path (defaults to `assets/weak_passwords_default.txt`) |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES` | `10000` | Maximum entries compiled into the `ECWP` v1 denylist table |
| `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` | `n` | Test-only white-box FI hooks (never enable in production or examples) |

## License

See [LICENSE](LICENSE).
