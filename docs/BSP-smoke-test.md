# ESP32-S31 BSP 冒烟验证指南与首轮实测记录

> **文档状态**：工程指南与首轮冒烟记录（配套 `test_apps/bsp_smoke_test/`；不替代 `06-qa-and-support-matrix.md` 最终验收）。

执行 `ESP32-S31-Function-CoreBoard-1`（`ESP-IDF v6.1.1`）的 BSP 冒烟验证，核心目的是在正式编写组件业务代码前，把底层硬件驱动（RGMII 与 Wi-Fi 射频切换）、外部 PSRAM 内存分配及加密 NVS 的隐患暴露出来。

建议按以下 **3 个阶段、6 项核心冒烟测试用例**搭建独立冒烟工程并执行验证：

---

## 一、 搭建冒烟工程与 `sdkconfig` 基线配置

创建一个最小化的 ESP-IDF 工程（如 `bsp_smoke_test`），设定目标芯片为 `esp32s31`（模组为 ESP32-S31-WROOM-3，16 MB Flash / 16 MB PSRAM）：

```bash
idf.py set-target esp32s31
idf.py menuconfig

```

> **ESP-IDF v6.1.1（Mbed TLS 4.1.1 / TF-PSA-Crypto）前置符号核验**：在正式冻结组件 `Kconfig` 前，先在目标环境的 `menuconfig` / `sdkconfig` 中核验并记录实际存在的硬件 SHA、PSRAM 分配及 X.509 CSR/PK 写入符号（如 `MBEDTLS_X509_CREATE_C`、`MBEDTLS_X509_CSR_WRITE_C`、`MBEDTLS_PK_WRITE_C` 或等价的 `PSA_WANT_*` 选项，以及 `CONFIG_MBEDTLS_HARDWARE_SHA`），避免组件 `Kconfig` 依赖已迁移或默认关闭的符号。

### 1. 启用 16 MB Flash、自定义分区表、16 MB PSRAM 与 mbedTLS 外部内存分配

规范要求大尺寸 TLS 缓冲区与密码 KDF 工作区必须优先从外部 PSRAM 分配，避免挤占内部 SRAM 导致 Wi-Fi/DMA 异常。由于 2 MB `factory` 分区经对齐后总镜像布局超过默认 2 MB Flash 容量，须在 `sdkconfig.defaults` 中显式固化 16 MB Flash 与自定义分区表开关：

```ini
# Flash 与自定义分区表（必需，否则分区表校验失败）
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"

# 启用 PSRAM
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y          # 依据 WROOM-3 模组实际接口选择 Octal/Quad
CONFIG_SPIRAM_BOOT_INIT=y

# 强制 mbedTLS 握手与加解密缓冲区分配至外部 PSRAM
CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y

```

(注：对于组件自建的 PBKDF2 工作区（及远期预留的 KDF 工作区），在 C 代码中显式使用 `heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` 分配。)

### 2. 配置 Encrypted NVS（加密存储 — HMAC 方案）

规范要求生产部署启用 `CONFIG_NVS_ENCRYPTION` 以保护轮换后的设备私钥与 KDF 凭据。冒烟验证统一采用 **HMAC 外设方案**（`CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y`）：

* **不启用全局 Flash Encryption**：开发板可持续通过 UART 正常执行 `idf.py flash` 明文烧录，不会封锁下载模式；
* **无需 `nvs_key` 分区**：运行时由硬件 HMAC 外设基于 eFuse 密钥块动态派生 AES-XTS 密钥；
* **eFuse 消耗说明**：会**永久消耗 1 个 eFuse Key Block**（例如 `BLOCK_KEY3`），但不影响其他 Key Block 与日常开发。注：`ESP32-S31` 共有 **5 个密钥块**（`BLOCK_KEY0` ~ `BLOCK_KEY4`，对应 `BLOCK4` ~ `BLOCK8`）。首次使用前请先执行 `espefuse --chip esp32s31 -p <PORT> summary` 确认目标块空闲（按需调整 `CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID`）。

在 `sdkconfig.defaults` 中固化以下配置：

```ini
CONFIG_NVS_ENCRYPTION=y
CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y
CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3
# 明确保持全局 Flash Encryption 关闭，确保开发板可持续经 UART 正常明文烧录
# CONFIG_SECURE_FLASH_ENC_ENABLED is not set

```

自定义分区表 `partitions.csv` **无需 `nvs_key` 分区**。最小冒烟可使用 `0x6000`（24 KiB），但与 Wi-Fi/PHY + 加密 NVS + 64 条审计日志共用时裕量偏紧；Gate 2 冒烟工程已扩容至 **`0xC000`（48 KiB）**，生产部署推荐 `>= 48 KiB`（建议 `64 KiB`）：

```csv
# Name,   Type, SubType, Offset,  Size, Flags
nvs,      data, nvs,     ,        0xC000,
phy_init, data, phy,     ,        0x1000,
factory,  app,  factory, ,        2M,

```

### 3. 启用 HTTPS/WSS、RGMII Ethernet、Wi-Fi 共存、硬件 SHA 与 LwIP Socket 容量

`esp_https_server` 与 WebSocket 支持在 ESP-IDF 中默认关闭，且 `esp_http_server` 内部固定占用 3 个 socket（1 个 listen + 2 个 `ctrl_fd`）。当 `httpd_config_t.max_open_sockets = 12` 时，仅 HTTP 服务即占用 `12 + 3 = 15` 个 socket，故需将 `CONFIG_LWIP_MAX_SOCKETS` 设为 `>= 20` 以为 DHCP/SNTP/mDNS 及宿主应用预留安全余量：

```ini
CONFIG_ESP_HTTPS_SERVER_ENABLE=y
CONFIG_HTTPD_WS_SUPPORT=y
# ESP-IDF v6.1.1 在 WS 握手时不再调用 uri->handler，须启用握手前后回调
CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y
CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y
CONFIG_ETH_USE_ESP32_EMAC=y
# 避免 CONFIG_SPIRAM_SPEED_200M 占用 MPLL (400 MHz) 导致 RGMII 125 MHz 分频冲突
CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y
CONFIG_ESP_WIFI_ENABLED=y
CONFIG_MBEDTLS_HARDWARE_SHA=y
CONFIG_LWIP_MAX_SOCKETS=20

```

---

## 二、 编写 6 项核心冒烟测试用例

在 `main/` 中编写自动化测试任务（可基于 Unity 框架），依次执行以下 6 项验证：

### 用例 1：PSRAM 分配与内部 SRAM 水位基线验证

* **测试动作**：

1. 启动后记录初始空闲内存：`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 与 `heap_caps_get_free_size(MALLOC_CAP_SPIRAM)`。
2. 初始化 5 路并行的 `mbedtls_ssl_context`（模拟 `5+5` 并发模型中的 5 路完整非对称 TLS 握手突发），同时分配 2 路 KDF 工作区（模拟 `max_concurrent_password_verifications = 2`）。

* **通过标准**：
* 内部 SRAM（`MALLOC_CAP_INTERNAL`）下降幅度极小（TLS 握手缓冲与 KDF 工作区均成功落入 PSRAM）；

* 释放所有上下文后，内部 SRAM 与 PSRAM 均 100% 回归初始水位，无内存泄漏。

### 用例 2：Encrypted NVS（HMAC）加密初始化与掉电一致性验证

* **测试动作**：

1. 调用 `nvs_flash_init()`（HMAC 方案下自动经硬件 HMAC + eFuse 密钥块派生 AES-XTS 密钥并初始化加密 NVS；若需显式控制分区初始化，也可使用 `nvs_sec_provider_register_hmac()` + `nvs_flash_read_security_cfg_v2()` / `nvs_flash_generate_keys_v2()` + `nvs_flash_secure_init(&cfg)`）；

2. 在自定义命名空间（模拟 `tls.storage_namespace`）中写入一段模拟的 ECC P-256 私钥 PEM 与带版本头的 KDF 哈希记录，调用 `nvs_commit()`；

3. 通过 `esp_partition_read()` 读取 `nvs` 分区原始 Flash 字节，扫描确认不含明文 PEM 头（如 `-----BEGIN`）或测试特征串，证实数据以密文落盘；

4. 触发软件重启（`esp_restart()`）及物理断电重启，重新初始化并读取核对字节一致性；

5. 调用 `nvs_erase_all()`（擦除目标命名空间下全部键）并 `nvs_commit()` 模拟恢复出厂擦除，确认敏感数据彻底清除。

* **通过标准**：
* 冷启动/热启动后加解密读写字节完全一致；
* 原始 Flash `nvs` 分区扫描无明文泄露，擦除命名空间后重新读取确认敏感数据已清除；
* 确认未启用全局 Flash Encryption 且 `idf.py flash` 经 UART 烧录完全正常。

### 用例 3：RGMII Ethernet 驱动与引脚时钟冒烟

* **测试动作**：

1. 依据 `ESP32-S31-Function-CoreBoard-1` 原理图配置 RGMII PHY 型号、MDC/MDIO 引脚及 PHY 复位引脚；
2. 启动以太网驱动，等待 `ETHERNET_EVENT_CONNECTED` 与 `IP_EVENT_ETH_GOT_IP`；
3. 在 PC 端持续对该板卡 IP 执行高频 Ping 与 TCP 回环收发（持续 5 分钟）。

* **通过标准**：
* RGMII 协商速率正常（100M/1000M 全双工），5 分钟内 0 丢包，无 EMAC DMA 溢出报错。

### 用例 4：RGMII 与隔离 SoftAP 恢复窗口切换稳定性（核心高风险项）

规范要求在 `Config-B (Ethernet)` 配置下必须保留板载 Wi-Fi 射频用于物理触发的隔离 SoftAP 恢复通道（固定接口键 `"esp_cockpit_rec_ap"`，网段 `192.168.4.1/24`）；在 `Config-A (EXTERNAL Wi-Fi)` 下则需先停止宿主 Wi-Fi 再开启恢复 AP。需针对这两条路径分别执行 **20 次循环切换压测**：

1. **模拟 Ethernet 在线 + 动态拉起/销毁隔离 SoftAP（20 次循环）**：

* 保持 RGMII Ethernet 持续与外部 PC 通信；
* 当 Wi-Fi 驱动尚未初始化时，由恢复流程调用 `esp_wifi_init()`；使用 `esp_netif_inherent_config_t`（`if_key = "esp_cockpit_rec_ap"`）配合 `esp_netif_create_wifi(WIFI_IF_AP, &inherent_cfg)` 创建独立隔离 AP 接口（禁用 `esp_netif_create_default_wifi_ap()`，避免占用宿主 `WIFI_AP_DEF`），配置静态 IP `192.168.4.1/24` 并启动 DHCP Server 与强密码 WPA2-PSK SoftAP；
* 启动端口 80 恢复 `esp_http_server`，**必须**经 `esp_netif_get_netif_impl_name()` 获取 `"esp_cockpit_rec_ap"` 接口名并显式绑定至 `httpd_config_t.if_name`（严禁默认 `NULL` 监听 `0.0.0.0`），同时对所有恢复请求强制校验请求头 `Host: 192.168.4.1`；
* 从外部 Ethernet PC 侧探测 `<Ethernet_IP>:80` 确认不可达；随后用手机/PC 连接该 SoftAP 并携带 `Host: 192.168.4.1` 请求一次测试 HTTP 页面；
* 停止恢复 HTTP 服务与 Wi-Fi AP、调用 `esp_netif_destroy_default_wifi(ap_netif)`（**严禁**裸调 `esp_netif_destroy()`，否则每轮会泄漏约 20 B `wifi_netif_driver_t` 句柄）销毁该接口，并在自身初始化过驱动时调用 `esp_wifi_deinit()`，确保绝不影响已有的 Ethernet `esp_netif` 与默认事件循环。

2. **模拟 External Wi-Fi STA 与恢复 SoftAP 互斥切换（20 次循环）**：

* 宿主 STA 连接路由器并获取 IP $\rightarrow$ 停止宿主 STA/AP 活动（**保留宿主 STA `esp_netif` 且不反初始化 Wi-Fi 驱动**；若宿主此前创建了自身 `WIFI_IF_AP` netif 则销毁之）$\rightarrow$ 创建并启动自定义键 `"esp_cockpit_rec_ap"` 隔离 SoftAP (`192.168.4.1/24`) $\rightarrow$ 停止并销毁 `"esp_cockpit_rec_ap"`（保留 Wi-Fi 驱动处于已停止状态）$\rightarrow$ 宿主重新调用 `esp_wifi_start()` 恢复 STA 并重连路由器。

* **通过标准**：
* 20 次循环切换无任何 `ESP_ERR_WIFI_STATE`、`esp_netif` 键名冲突或 Watchdog 复位；
* **`Config-B` 隔离必检断言**：Ethernet 保持在线期间，从外部 PC 访问 `<Ethernet_IP>:80` 必须连接失败/不可达，仅接入隔离 SoftAP 后访问 `http://192.168.4.1:80` 可达（验证 `httpd_config_t.if_name` 单网卡绑定与 `Host: 192.168.4.1` 校验在 ESP-IDF v6.1.1 / LwIP 下真实生效）；
* 每次销毁恢复 AP 后，内部 SRAM 自由内存水位保持平稳（允许波动 `< 512 B`），且 RGMII Ethernet 通信全程不中断。

### 用例 5：PBKDF2-HMAC-SHA-256 硬件加速耗时与并发基线

* **测试动作**：

1. 开启 `CONFIG_MBEDTLS_HARDWARE_SHA=y` 与外部 PSRAM KDF 工作区，在 `esp32s31` 上分别实测 `100,000`、`150,000`、`200,000` 轮 PBKDF2-HMAC-SHA-256 的单路耗时；
2. 创建 2 个独立任务并发执行上述计算（模拟 `max_concurrent_password_verifications = 2`），记录双路并发耗时及 CPU 调度对其他后台任务的影响。

* **通过标准**：
* 形成清晰的“迭代次数 $\leftrightarrow$ 单路/双路耗时”实测对照表，据此校准 `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` 生产默认值并写入 `07-internal-design.md`。

### 用例 6：`esp_https_server` 5+5 Socket 容量与异步 Handler 冒烟

* **测试动作**：

1. 在 `CONFIG_LWIP_MAX_SOCKETS >= 20` 下启动 `esp_https_server`（`max_open_sockets = 12`、`lru_purge_enable = true`）；
2. 同时建立 5 路常驻 WSS 连接（通过 `ws_pre_handshake_cb` 校验 `Origin`/`Cookie` 返回 `403`/`401`、通过 `ws_post_handshake_cb` 登记连接 fd；推送任务须在 Context A 通过 `httpd_ws_send_frame_async()` 经单标志合并唤醒 `httpd_queue_work` 发送，并调用 `httpd_sess_update_lru_counter()`，每路以 1 Hz 接收推送），并发向短连接 HTTP 端点突发发送 5 路请求，该 HTTP handler 调用 `httpd_req_async_handler_begin()` 挂起请求至工作任务延迟 50 ms 后经合并唤醒的 `outbound_drain_work` 回包，并将 `req` 投递至独立回收任务调用 `httpd_req_async_handler_complete()`；额外通过 10 路 Keep-Alive TLS 长连接（总需求 `5 + 10 = 15 > max_open_sockets(12)`）验证 `lru_purge_enable = true` 仅驱逐空闲 HTTP 连接而零误驱逐常驻 WSS。

* **通过标准**：
* 5 路 WSS 心跳/推送零超时、零断连（未被 LRU 误驱逐），5 路突发异步 HTTP 请求全部成功返回且无 socket 耗尽报错或内存泄漏。

---

## 三、 登记实测证据至支持矩阵

冒烟测试全部通过后，立即将以下硬件与底层参数实测值回填至 `06-qa-and-support-matrix.md` 第 1 节与 `07-internal-design.md` 第 4 节中，正式解除后续组件开发的硬件前置风险：

1. **精确基线信息**：`ESP-IDF v6.1.1` 的精确 Git Commit Hash、`esp32s31` 芯片修订版（Chip Rev）及开发板硬件版本；

2. **RGMII 与天线实测配置**：板载 RGMII PHY 具体芯片型号、复位 GPIO 编号，以及板载 Wi-Fi 恢复天线在屏蔽箱/桌面环境下的实际连通性；

3. **内存安全水位基线**：开启 PSRAM 与 Encrypted NVS 后的初始空闲内部 SRAM 字节数，作为后续配置 34 项 `limits` 生产阈值的基准依据；

4. **PBKDF2 校准与 Socket 容量基线**：单路/双路 PBKDF2 实测耗时及建议迭代次数，以及 `max_open_sockets >= 12` / `CONFIG_LWIP_MAX_SOCKETS >= 20` 下的 5+5 异步 handler 实测水位与 `lru_purge_enable` 行为记录；

5. **ESP-IDF v6.1.1（Mbed TLS 4.x）实核 Kconfig 符号清单与 HMAC 加密 NVS 记录**：登记目标环境实际存在的 X.509 CSR/PK 写入、硬件 SHA 与 PSRAM 分配 Kconfig 符号名，以及 HMAC 加密 NVS 实际占用的 eFuse Key Block ID（`CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID`）并确认未启用全局 Flash Encryption。

---

## 四、 实机冒烟实测摘要（`2026-12-25` Gate 2 干净提交闭环归档，`ESP32-S31-Function-CoreBoard-1`）

> 测试工程：[test_apps/bsp_smoke_test/](../test_apps/bsp_smoke_test/)；Gate 2 归档证据：[docs/evidence/bsp-smoke-2026-12-25-gate2/](./evidence/bsp-smoke-2026-12-25-gate2/)（含 `espefuse_summary.log`、3 份脱敏 `sdkconfig` 与 [SHA256SUMS.txt](./evidence/bsp-smoke-2026-12-25-gate2/SHA256SUMS.txt)，全部无 `-dirty`：Case 2 `App version: 53415a1`，Config-B/Config-A `App version: 6a30e82`）；后续 **Gate 2.5 补测归档**见 [docs/evidence/bsp-smoke-2026-12-25-gate2.5/](./evidence/bsp-smoke-2026-12-25-gate2.5/)（补齐外部 Wi-Fi STA 射频直连 SoftAP `case4_softap_rf_serial.log`、物理断电冷启动 `case2_powercut_serial.log` 及 Config-A/B Keep-Alive LRU 饱和 `ws_evicted=0`，详见 [06-qa-and-support-matrix.md §5.1](./06-qa-and-support-matrix.md)）；首轮归档仍保留于 [docs/evidence/bsp-smoke-2026-12-25/](./evidence/bsp-smoke-2026-12-25/) 供追溯。精确基线：`ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）、`ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, `320 MHz`, 40 MHz XTAL, 16 MB Flash / 16 MB Octal PSRAM 200 MHz）、`Mbed TLS 4.1.1`（TF-PSA-Crypto）、`espressif/mdns 1.16.1`。

| 用例 | Gate 2 关键实测结果（干净提交归档） | 状态 |
| :--- | :--- | :---: |
| **用例 1：PSRAM 与 TLS 水位** | 4 MiB PSRAM `write=65.3 MB/s`、`read_verify=70.0 MB/s`、`errors=0`；`5×TLS(32 KiB)+2×KDF(64 KiB)` 合成差值 `internal=-1,740 B`、`psram=-414,140 B`，释放后 `+0 B / +0 B`。 | **PASS** |
| **用例 2：Encrypted NVS（HMAC，48 KiB 分区）** | `App version: 53415a1`，`CONFIG_NVS_ENCRYPTION=y` + `BLOCK_KEY3 / BLOCK7`（`HMAC_UP`, `RD_DIS=0b0001000`, `FLASH_ENC=off`）；`boot` `internal free=458,575 B` → `post_encrypted_nvs` `456,511 B`（Boot 1）/ `456,315 B`（Boot 2/3）；Boot 1 写 `PEM(165 B)+KDF(77 B)` 后 49,152 B 原始扫描（`non_ff=522`）`plaintext_leaks=0`；Boot 2（`esp_restart()`）与 Boot 3（USB 硬复位+明文复烧；注：无程控物理断电开关）均 `PEM_match=OK KDF_match=OK`；`nvs_erase_all()` 后均返 `ESP_ERR_NVS_NOT_FOUND`，擦除后扫描（`non_ff=555`）`plaintext_leaks=0` → `[CASE2] ALL PASS`。 | **PASS（USB 硬复位边界）** |
| **用例 3：RGMII Ethernet（YT8531）** | `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`，`1000M FULL`；Gate 2（60 s 提速回环）Ping `266/266` **`0% loss`**（`1.768/3.429/89.794/5.376 ms`）+ TCP `7000` `7,455` 帧 / `7,633,920 B` / **`1,017.8 kbps`** / `errors=0`（首轮 5 分钟 `1314/1314` `0% loss` 见 `bsp-smoke-2026-12-25/`）。 | **PASS** |
| **用例 4 场景 1：Config-B 并发以太网 + 隔离 SoftAP** | 20 轮切换期间全程并发以太网 Ping `190/190` **`0% loss`**（`1.880/3.883/90.727/6.497 ms`）+ TCP `7000` `2,406` 帧 / `2,463,744 B` / `492.6 kbps` / `errors=0`，`eth_disconnects=0`；外部 `<ETH_IP>:80` 返 `[Errno 111] Connection refused`；**Cycle 1 与 Cycle 20** 板端 `ap_netif` 环回均 `host_valid_200=PASS` / `host_spoof_403=PASS`；17/20 轮精准 `internal_free=352,007 B`（Cycle 9 在途帧瞬时 `345,243 B`，Cycle 10 回落至 `352,007 B`）。注：宿主机无 Wi-Fi 网卡，未执行外部射频 STA 关联。 | **PASS（环回边界）** |
| **用例 4 场景 2：Config-A STA ↔ 隔离 SoftAP** | **Cycle 1 与 Cycle 20** 板端 `ap_netif` 环回均 `host_valid_200=PASS` / `host_spoof_403=PASS`；20/20 通过（`ok=20, fail=0, avg_reconnect_ms=3,594 ms, max_reconnect_ms=4,466 ms, max_drift_after_c2=568 B`，较 `< 512 B` 目标略高 56 B，含第 20 轮探针瞬时分配）。注：宿主机无 Wi-Fi 网卡，未执行外部射频 STA 关联。 | **PASS（环回边界）** |
| **用例 5：PBKDF2-HMAC-SHA-256** | `Sanity vectors: c=1 PASS, c=4096 PASS (245 ms)`；`100,000` 轮全路径 `vec100k=PASS`：PSA-yielded（SRAM 工作区）1-way **`6,003 ms`**（`hwm=11,040 / 12,288 B`），2-way 双核墙钟 **`13,359 ms`**（`core0=13,359, core1=11,480, max_jitter=0 ms`）；PSA-yielded（PSRAM 工作区）1-way **`6,003 ms`**（`hwm=11,040 B`）；原生 `psa_key_derivation` 1-way **`8,362 ms`**（`hwm=10,728 B`，无 WDT）。 | **PASS** |
| **用例 6：TLS 1.3 + 固化套件 + `ws_pre_handshake_cb` + 真 Keep-Alive LRU** | **Config-B（Ethernet）**：默认协商 `TLSv1.3 (TLS_AES_256_GCM_SHA384)`、强制 `TLSv1.2 (ECDHE-ECDSA-AES128-GCM-SHA256)`、弱套件 `AES128-SHA` 拒连；`ws_pre_handshake_cb` 无 `Origin` 返 `403`、无 `Cookie` 返 `401`、合法返 `101` + Ping/Pong PASS；5× 并发 TLS `1,149.1 ms`；5× 常驻 WSS `ws_sent=162, ws_fail=0, ws_evicted=0`；10×5 突发异步 `ok=50, fail=0`（`avg=882.6 ms, max=1,138.1 ms`）；真 Keep-Alive LRU（`5+10=15>12`）`peak_open_sockets=12, opened_ok=10, evicted_keepalive=10`；总计 `async_ok=70, async_fail=0, ctrl_retries=0`，**零 `ctrl socket queue full`**；`internal_min=233,804 B`；PSRAM **`R1=-4,232 B, R2=+0 B`**。<br>**Config-A（Wi-Fi STA）**：Ping `20/20 0% loss`（`avg=77.502 ms`）；TLS 1.3/1.2/弱套件拒连与 WS `403/401/101` + Ping/Pong 全 PASS；5× 并发 TLS `1,857.0 ms`；5× 常驻 WSS `ws_sent=207, ws_fail=0, ws_evicted=0`；10×5 突发异步 `ok=50, fail=0`（`avg=1,559.3 ms, max=1,988.0 ms`）；真 Keep-Alive LRU `peak_open_sockets=12, evicted_keepalive=10`；总计 `async_ok=70, async_fail=0, ctrl_retries=0`，**零 `ctrl socket queue full`**；`internal_min=207,768 B`；PSRAM **`R1=-4,232 B, R2=+0 B`**。 | **PASS** |
| **用例 7：Mbed TLS 4.1.1 PKI + `espressif/mdns`** | `App version: 6a30e82`：`[CASE7-PKI] key=PASS csr_write=PASS csr_parse=PASS san_dns=PASS crt_parse=PASS eku_ext_present=0 eku_check_rc=0 ct_memcmp=PASS | delta internal=-280 B psram=-708 B`（实证缺少 EKU 时 `check_extended_key_usage()` 返回 `0`，必须配合 `mbedtls_x509_crt_has_ext_type()`）；`[CASE7-MDNS]` 广播后 Host UDP 组播解析 **`mDNS PASS: esp-smoke-test.local -> 192.168.99.183`**。 | **PASS** |

* **历史误判更正与附加实机发现**：
  1. **更正首轮 `ctrl socket queue full` 根因归因**：`2026-12-25` 首轮归档（`docs/evidence/bsp-smoke-2026-12-25/`）中，原始时间戳证实 `ctrl socket queue full` 实际发生于 `--lru-stress 10` 第 10 次握手后 **50 ms**（`async_worker_task` 逐条调用 `httpd_queue_work()` 撑满 6 槽 `ctrl_sock`），直接导致 `async_fail=1` 与 10 s 读超时后触发 5 路 WSS 断连（而非“WSS 同时断开瞬间触发”）。Gate 2 在 `bsp_smoke_test` 改为受互斥锁保护的单标志合并唤醒 `outbound_drain_work` + `10 ms` 退避重试后，**双配置均实现零告警、`async_fail=0`、`ctrl_retries=0`**。
  2. **PSRAM 2 轮差值结论**：Config-B 与 Config-A 在 Round 1 均呈现完全一致的 `-4,232 B` PSRAM 净变化（一次性懒分配），Round 2 复跑 5 路并发异步均为 **`+0 B`**，证实无递增内存泄漏。
  3. **`esp32s31 rev v0.0` 异常观测留档**：(a) 在中间调试轮（未归档）曾观测到一次启动周期内 PBKDF2 运行约 2× 偏慢（`c=4096 = 573 ms`、`native = 16,272 ms` 并触及 15 s TWDT），而在干净提交 `6a30e82` 中未复现（`245 ms` / `6,003 ms` / `8,362 ms`）；(b) 早前 `Run 2` 偶发 `Instruction access fault`（`MEPC=0x0000b762`）；上述两项均需在 Phase 5 长稳压测持续监控。
  4. **`ESP_NETIF_FLAG_AUTOUP` 关键实机发现**：清除 `ESP_NETIF_FLAG_AUTOUP` 会导致 `esp_netif_lwip.c:1271` 跳过 `netif_set_up()` 与 `dhcps_start()`，隔离 SoftAP 必须保留默认 `AUTOUP` 并调用 `esp_wifi_set_default_wifi_ap_handlers()`。
  5. **重要源码发现**：`ESP-IDF v6.1.1` 下 `httpd_req_async_handler_complete()` 内部无条件获取容量仅为 `CONFIG_LWIP_UDP_RECVMBOX_SIZE`（默认 6）的 `ctrl_sock_semaphore`，正式组件与冒烟工程均由独立非 `httpd` 任务调用 `httpd_req_async_handler_complete()`。
