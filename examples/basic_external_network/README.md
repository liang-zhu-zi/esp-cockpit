# ESP-Cockpit Basic External Network Example

This reference example runs **ESP-Cockpit** in `ESP_COCKPIT_NETWORK_MODE_EXTERNAL` on **ESP32-S31-Function-CoreBoard-1** (`ESP-IDF v6.1.1`) with:

- A sample `0/demo` cluster (`enabled` bool, `setpoint` int32 with optimistic-lock version conflict checking `-32003` and NVS persistence across reboots)
- **Config-B (default)**: RGMII Ethernet (`YT8531` PHY with `APLL` clock)
- **Config-A (optional)**: Wi-Fi STA (application-managed, `EXTERNAL` mode)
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
2. **Map `esp-demo.local` to `<BOARD_IP>`**: this minimal example does not run mDNS, so add a temporary hosts entry on your workstation:
   ```text
   <BOARD_IP> esp-demo.local
   ```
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
