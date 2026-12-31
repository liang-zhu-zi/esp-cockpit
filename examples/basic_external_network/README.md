# ESP-Cockpit Basic External Network Example

> **Language**: English | [中文](./README_CN.md)

This reference example runs **ESP-Cockpit** in `ESP_COCKPIT_NETWORK_MODE_EXTERNAL` on **ESP32-S31-Function-CoreBoard-1** (`ESP-IDF v6.1.1`) with:

- Two endpoints/clusters (`0/demo` labeled **Device / Demo Control**, and `ch1/io` labeled **Channel 1 / Extended Data Types**) showcasing **all 11 ESP-Cockpit data types**:
  - `0/demo`: `enabled` (`boolean`), `setpoint` (`integer` with `step = 1`, optimistic-lock `-32003` and NVS persistence), `temperature` (`number` with `step = 0.5` and `precision = 1`), `mode` (`enum`), `device_name` (`string`), write-only `api_token` (`string`, value never returned on read), and read-only `uptime_sec` (`uint64`, live-pushed every 2 s via WSS `esp_cockpit_attribute_changed()`).
  - `ch1/io`: `pulse_counter` (`int64` with `step = 1000`), `energy_wh` (`uint64` with `step = 10`), `alarm_mask` (`bitmap`), `calib_blob` (`raw`), `schedule` (`struct` with optional `note` field), `pwm_curve` (`array<integer>`), and read-only `presets` (`array<struct>`, depth-2 table).
- Cluster **commands** (`esp_cockpit_cluster_descriptor_t.commands`):
  - `0/demo`: `reset_defaults` (sync) and `self_test` (async operation with progress updates via `esp_cockpit_operation_*()`).
  - `ch1/io`: `apply_calib` (sync `raw` payload command).
- Application-level **methods**, **capabilities**, and custom **app error range** (`1000..1999`):
  - `com.example.esp_cockpit_demo.ping` (optional string arg -> string result)
  - `com.example.esp_cockpit_demo.get_summary` (struct result via `esp_cockpit_arena_alloc_*()`, or returns app error code `1001` when `simulate_error = true`)
  - Capabilities: `demo.all_data_types`, `demo.async_operations`, `demo.nvs_persistence`
- **Config-B (default)**: RGMII Ethernet (`YT8531` PHY with `APLL` clock)
- **Config-A (optional)**: Wi-Fi STA (application-managed, `EXTERNAL` mode)
- **mDNS advertisement**: broadcasts `esp-demo.local` (`_https._tcp:443`) on the LAN
- Development-only self-signed CA and leaf certificate (`main/certs/demo_ca.pem`, `demo_device_cert.pem`, `demo_device_key.pem`) for `esp-demo.local`

> [!WARNING]
> **Irreversible eFuse Burn Risk**: `sdkconfig.defaults` enables HMAC Encrypted NVS:
>
> ```ini
> CONFIG_NVS_ENCRYPTION=y
> CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y
> CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3
> ```
>
> On first boot, ESP-IDF generates an HMAC key and **permanently burns eFuse `BLOCK_KEY3`** on your chip. This cannot be undone.
>
> If you do **not** want to burn eFuse on a development board, create an untracked override file (for example `/tmp/no_nvs_enc.defaults` containing `CONFIG_NVS_ENCRYPTION=n`) and pass `-DSDKCONFIG_DEFAULTS="<abs>/sdkconfig.defaults;/tmp/no_nvs_enc.defaults"` when configuring. Never disable NVS encryption in production firmware.

> [!CAUTION]
> The certificates in `main/certs/` are **strictly for local development and testing**. Do not reuse `demo_ca.pem` or `demo_device_key.pem` in any shipped product.

## Hardware & Software Baseline

- **Target**: `esp32s31` (`ESP32-S31-Function-CoreBoard-1`, 16 MB Flash / 16 MB Octal PSRAM)
- **ESP-IDF**: `v6.1.1`

## Build & Flash

### Config-B: RGMII Ethernet (Default)

```bash
source /path/to/esp-idf/export.sh
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

### Config-A: Wi-Fi STA (Application-Managed)

Run `idf.py menuconfig`, open **ESP-Cockpit Example Configuration**, select **Config-A: Wi-Fi STA (Application-managed / EXTERNAL mode)**, and set `Wi-Fi STA SSID` and `Wi-Fi STA Password`. Alternatively, pass a temporary untracked defaults file via `-DSDKCONFIG_DEFAULTS`.

## First-Time Browser Setup

1. **Record the board IP** from the serial log line:
   ```text
   ESP-Cockpit example ready (ip=<BOARD_IP>, enabled=..., setpoint=...)
   ```
2. **Resolve `esp-demo.local` via mDNS**: the example advertises `esp-demo.local` (`_https._tcp:443`) automatically. If your workstation blocks mDNS, add a temporary hosts entry mapping `<BOARD_IP> esp-demo.local`.
3. **Trust the development CA** (`main/certs/demo_ca.pem`) in your OS/browser root store so `https://esp-demo.local` loads with zero TLS warnings. Remove the dev CA after testing.
4. **Open the 10-minute admin initialization window** over the serial console by typing:
   ```text
   INIT_OPEN
   ```
   Expected log: `[EX-CMD] INIT_OPEN err=0x0`.
5. **Open `https://esp-demo.local`** in your browser, create an administrator password (12–128 printable ASCII characters, common weak passwords rejected), and sign in.

## Serial Console Commands

| Command | Action |
| :--- | :--- |
| `PING` | Logs `[EX-CMD] PONG ip=... state=... admin=... init_win=...` |
| `INIT_OPEN` | Calls `esp_cockpit_open_init_window()` to allow first-time admin password setup |

## What to Verify

- `GET /` serves the embedded single-file WebUI with strict CSP headers (`script-src 'sha256-...'`, `style-src 'sha256-...'`, zero console CSP errors).
- Updating `enabled` and `setpoint` persists across board reset (stored in NVS).
- Writing with a stale `expectedVersion` triggers `-32003` conflict detection and opens the dual-column merge UI in the WebUI.
