# ESP-Cockpit 基础外部网络示例

> **语言**：[English](./README.md) | 中文

该参考示例在 **ESP32-S31-Function-CoreBoard-1**（`ESP-IDF v6.1.1`）上以 `ESP_COCKPIT_NETWORK_MODE_EXTERNAL` 模式运行 **ESP-Cockpit**，演示以下能力：

- 两个 Endpoint / Cluster（`0/demo` 展示名为 **Device / Demo Control**，`ch1/io` 展示名为 **Channel 1 / Extended Data Types**），覆盖**全部 11 种 ESP-Cockpit 数据类型**：
  - `0/demo`：`enabled`（`boolean`）、`setpoint`（`integer`，`step = 1`，乐观锁 `-32003` 与 NVS 持久化）、`temperature`（`number`，`step = 0.5`，`precision = 1`）、`mode`（`enum`）、`device_name`（`string`）、只写属性 `api_token`（`string`，读取时不返回 `value`）以及只读属性 `uptime_sec`（`uint64`，后台每 2 s 通过 WSS `esp_cockpit_attribute_changed()` 实时推送）。
  - `ch1/io`：`pulse_counter`（`int64`，`step = 1000`）、`energy_wh`（`uint64`，`step = 10`）、`alarm_mask`（`bitmap`）、`calib_blob`（`raw`）、`schedule`（`struct`，含可选字段 `note`）、`pwm_curve`（`array<integer>`）以及只读 `presets`（`array<struct>`，深度 2 表格）。
- Cluster **命令**（`esp_cockpit_cluster_descriptor_t.commands`）：
  - `0/demo`：`reset_defaults`（同步）与 `self_test`（通过 `esp_cockpit_operation_*()` 上报进度的异步长操作）。
  - `ch1/io`：`apply_calib`（同步 `raw` 载荷命令）。
- 应用级 **自定义方法**、**能力声明（`capabilities`）** 与自定义 **应用错误码范围**（`1000..1999`）：
  - `com.example.esp_cockpit_demo.ping`（可选 string 入参 → string 返回值）
  - `com.example.esp_cockpit_demo.get_summary`（通过 `esp_cockpit_arena_alloc_*()` 返回 struct；当 `simulate_error = true` 时返回应用错误码 `1001`）
  - Capabilities：`demo.all_data_types`、`demo.async_operations`、`demo.nvs_persistence`
- **Config-B（默认）**：RGMII 以太网（`YT8531` PHY，使用 `APLL` 时钟）
- **Config-A（可选）**：Wi-Fi STA（应用托管，`EXTERNAL` 模式）
- **mDNS 广播**：在局域网内广播 `esp-demo.local`（`_https._tcp:443`）
- 仅限开发测试的自签名 CA 与叶证书（`main/certs/demo_ca.pem`、`demo_device_cert.pem`、`demo_device_key.pem`），对应域名 `esp-demo.local`

> [!WARNING]
> **不可逆 eFuse 烧录风险**：`sdkconfig.defaults` 默认启用了 HMAC 加密 NVS：
>
> ```ini
> CONFIG_NVS_ENCRYPTION=y
> CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y
> CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3
> ```
>
> 首次启动时，ESP-IDF 会生成 HMAC 密钥并**永久烧录芯片的 eFuse `BLOCK_KEY3`**，此操作不可撤销。
>
> 若不想在开发板上烧录 eFuse，请创建未跟踪的覆盖文件（例如包含 `CONFIG_NVS_ENCRYPTION=n` 的 `/tmp/no_nvs_enc.defaults`），并在配置时传入 `-DSDKCONFIG_DEFAULTS="<abs>/sdkconfig.defaults;/tmp/no_nvs_enc.defaults"`。生产固件严禁禁用 NVS 加密。

> [!CAUTION]
> `main/certs/` 中的证书**严格仅限本地开发与测试使用**。严禁在任何量产产品中复用 `demo_ca.pem` 或 `demo_device_key.pem`。

## 硬件与软件基线

- **目标芯片**：`esp32s31`（`ESP32-S31-Function-CoreBoard-1`，16 MB Flash / 16 MB Octal PSRAM）
- **ESP-IDF**：`v6.1.1`

## 构建与烧录

### Config-B：RGMII 以太网（默认）

```bash
source /path/to/esp-idf/export.sh
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

### Config-A：Wi-Fi STA（应用托管）

运行 `idf.py menuconfig`，打开 **ESP-Cockpit Example Configuration**，选择 **Config-A: Wi-Fi STA (Application-managed / EXTERNAL mode)**，并设置 `Wi-Fi STA SSID` 和 `Wi-Fi STA Password`。也可以通过 `-DSDKCONFIG_DEFAULTS` 传入临时的未跟踪覆盖文件。

## 首次浏览器访问与初始化

1. **从串口日志记录开发板 IP**：
   ```text
   ESP-Cockpit example ready (ip=<BOARD_IP>, enabled=..., setpoint=...)
   ```
2. **通过 mDNS 解析 `esp-demo.local`**：示例会自动广播 `esp-demo.local`（`_https._tcp:443`）。若工作站屏蔽了 mDNS，可临时在 hosts 文件中添加 `<BOARD_IP> esp-demo.local` 映射。
3. **信任开发用 CA**：将 `main/certs/demo_ca.pem` 导入系统/浏览器受信任的根证书存储，以无 TLS 警告加载 `https://esp-demo.local`。测试结束后请移除该开发用 CA。
4. **通过串口打开 10 分钟管理员初始化窗口**：
   ```text
   INIT_OPEN
   ```
   预期日志：`[EX-CMD] INIT_OPEN err=0x0`。
5. **在浏览器打开 `https://esp-demo.local`**，创建管理员密码（12–128 个可打印 ASCII 字符，拒绝常见弱密码）并登录。

## 串口控制台命令

| 命令 | 作用 |
| :--- | :--- |
| `PING` | 打印 `[EX-CMD] PONG ip=... state=... admin=... init_win=...` |
| `INIT_OPEN` | 调用 `esp_cockpit_open_init_window()` 开启首次管理员密码设置窗口 |

## 验证要点

- `GET /` 返回带严格 CSP 响应头的内嵌单文件 WebUI（`script-src 'sha256-...'`、`style-src 'sha256-...'`，控制台零 CSP 报错）。
- 修改 `enabled` 与 `setpoint` 在开发板复位后依然保留（存储在 NVS 中）。
- 使用陈旧的 `expectedVersion` 写入会触发 `-32003` 冲突检测，并在 WebUI 中打开双栏合并界面。
