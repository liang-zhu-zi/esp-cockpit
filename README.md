# ESP-Cockpit

An independent, modular ESP-IDF component for building secure local Web Portals on Espressif SoCs using JSON-RPC 2.0 over HTTPS/WSS.

> **Current Status**: Phase 0 complete (`v1.0-rc.4` specifications, `docs/07-internal-design.md` re-frozen on 2026-12-25, BSP smoke evidence archived under `docs/evidence/bsp-smoke-2026-12-25/`), ready for Phase 1 core implementation. All public API entry points currently compile and link as stubs returning `ESP_ERR_NOT_SUPPORTED` (after basic parameter validation in `esp_cockpit_new()`). No hardware configuration is yet marked as production-supported.

## Target Baseline

- **ESP-IDF**: `v6.1.1`
- **SoC / Module**: `esp32s31` (`ESP32-S31-WROOM-3`, 16 MB Flash / 16 MB PSRAM)
- **Board**: `ESP32-S31-Function-CoreBoard-1`

## Repository Layout

- `include/esp_cockpit.h` — Public C API (`ESP_COCKPIT_API_MAJOR = 1`)
- `src/{core,transport,rpc,security,webui,sub}/` — Modular component skeleton
- `cmake/webui_embed.cmake` — Pure CMake RFC 1952 Gzip `FEXTRA` validator and embed helper
- `tools/pack_webui.py` — Single-page WebUI packager & ECDSA-SHA256 signer (stdlib-only in unsigned mode)
- `tools/gen_weak_passwords.py` — Offline `ECWP` v1 weak password denylist generator (stdlib-only)
- `webui/` — Default WebUI source (currently a strict-CSP placeholder; ESP-IDF builds never require Node.js)
- `assets/` — Prebuilt `webui_default.gz`, Top 10k `weak_passwords_default.txt`, and `weak_passwords_default.NOTICE`
- `examples/basic_external_network/` — Minimal ESP-IDF integration example
- `test_apps/bsp_smoke_test/` — ESP32-S31 BSP smoke test app and host verifier
- `test/include/esp_cockpit_test_fi.h` — Private white-box fault injection header (test builds only)
- `test/host/` — Linux host tests (Unity, ASan/UBSan, FI hooks, gnu17/gnu23/gnu++20/gnu++26, CMake validator, packager, and ECWP generator tests)
- `docs/` — Governance, PRD, RC specifications, internal design, and BSP smoke test guide (start at [docs/00-architecture-and-governance.md](docs/00-architecture-and-governance.md))

## Quick Start (Host Verification)

```bash
cmake -S test/host -B build-host
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

## Quick Start (ESP-IDF Example)

```bash
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
```

## Packaging a WebUI Bundle

```bash
python3 tools/pack_webui.py \
  --input webui/index.html \
  --output assets/webui_default.gz \
  --protocol-major 1 \
  --bundle-version 1
```

Pass `--key <p256-private-key.pem>` when signing Flash FS update bundles (requires `cryptography`).

## License

See [LICENSE](LICENSE).
