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

自定义分区表 `partitions.csv` **无需 `nvs_key` 分区**，仅保留以下基础分区：

```csv
# Name,   Type, SubType, Offset,  Size, Flags
nvs,      data, nvs,     ,        0x6000,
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
2. 同时建立 5 路常驻 WSS 连接（通过 `ws_post_handshake_cb` 登记连接 fd；推送任务须通过线程安全的 `httpd_ws_send_data()` 经 `httpd_queue_work` 序列化至 `httpd` 任务发送，每路以 1 Hz 接收推送），并发向短连接 HTTP 端点突发发送 5 路请求，该 HTTP handler 调用 `httpd_req_async_handler_begin()` 挂起请求至工作任务延迟 50 ms 后经 `httpd_queue_work()` 回包并调用 `httpd_req_async_handler_complete()`；额外观察短连接突发冲击下 `lru_purge_enable = true` 是否会误驱逐静默接收推送的 WSS 长连接。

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

## 四、 实机冒烟实测摘要（`2026-12-25` 修订版全量补测归档，`ESP32-S31-Function-CoreBoard-1`）

> 测试工程：[test_apps/bsp_smoke_test/](../test_apps/bsp_smoke_test/)；归档日志：[docs/evidence/bsp-smoke-2026-12-25/](./evidence/bsp-smoke-2026-12-25/)（含 [SHA256SUMS.txt](./evidence/bsp-smoke-2026-12-25/SHA256SUMS.txt)）；精确基线：`ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）、`ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, `320 MHz`, 40 MHz XTAL, 16 MB Flash / 16 MB Octal PSRAM 200 MHz）、`Mbed TLS 4.1.1`（TF-PSA-Crypto）。

| 用例 | 关键实测结果 | 状态 |
| :--- | :--- | :---: |
| **用例 1：PSRAM 与 TLS 水位** | 4 MiB PSRAM `write=65.3 MB/s`、`read_verify=70.0 MB/s`、`errors=0`；`5×TLS(32 KiB)+2×KDF(64 KiB)` 分配差值 `internal=-1,740 B`、`psram=-413,980 B`，释放后 `+0 B / +0 B`。 | **PASS** |
| **用例 2：Encrypted NVS（HMAC）** | （`2026-12-24` Phase 2 基线）`CONFIG_NVS_ENCRYPTION=y` + `CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y` + `CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3`（`BLOCK_KEY3 / BLOCK7`，Flash Encryption 关闭）；Boot 1 烧录 `HMAC_UP`（`RD_DIS=0b0001000`），写 `PEM + KDF` 后原始 24 KiB `nvs` 分区 `plaintext_leaks=0`；Boot 2/3 校验一致；`nvs_erase_all()` 后均返 `ESP_ERR_NVS_NOT_FOUND`。 | **PASS** |
| **用例 3：RGMII Ethernet（YT8531）** | `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`，MDC=5 / MDIO=6 / RST=7，`phy_addr=0`，Rx ~2 ns / Tx ~1.95 ns，`1000M FULL`；**5 分钟持续高频 Ping `1314/1314` `0% loss`**（`min/avg/max/mdev = 1.932/4.263/136.617/4.877 ms`）+ **TCP `7000` 回环 `300.0 s` `4,470` 帧 / `4,577,280 B` / `122.1 kbps` / `errors=0`**，`eth_disc=0`。 | **PASS** |
| **用例 4 场景 1：Config-B + 隔离 SoftAP** | 保留 `ESP_NETIF_FLAG_AUTOUP` 后，每轮均打印 `DHCP server started on interface esp_cockpit_rec_ap with IP: 192.168.4.1`，`ap_netif_up=1`；外部探测 `<ETH_IP>:80` 返回 `[Errno 111] Connection refused`；板端 `ap_netif` 环回实测 `[CASE4-AP-PROBE] host_valid_200=PASS (HTTP/1.1 200 OK) host_spoof_403=PASS (HTTP/1.1 403 Forbidden)`；20 次循环 `cycle 1~20` 全部 `internal_free=361,291 B`（`max_drift_after_c2=0 B, eth_disconnects=0`）。注：宿主机无 Wi-Fi 网卡，未执行外部射频 STA 关联。 | **PASS** |
| **用例 4 场景 2：STA ↔ 隔离 SoftAP** | **Config-A**：补齐 `esp_wifi_set_default_wifi_ap_handlers()` 并保留 `ESP_NETIF_FLAG_AUTOUP` 后，`ap_netif_up=1`，板端 `ap_netif` 环回实测 `[CASE4-S2-AP-PROBE] host_valid_200=PASS (HTTP/1.1 200 OK) host_spoof_403=PASS (HTTP/1.1 403 Forbidden)`；20/20 通过（`ok=20, fail=0, avg_reconnect_ms=3,932 ms, max_reconnect_ms=8,898 ms, max_drift_after_c2=140 B`）。注：宿主机无 Wi-Fi 网卡，未执行外部射频 STA 关联。 | **PASS** |
| **用例 5：PBKDF2-HMAC-SHA-256** | `Sanity vectors: c=1 PASS, c=4096 PASS (245 ms)`；PSA-yielded `100,000` 轮单路 **`6,003 ms`**（`st=0, hwm=10,464 / 12,288 B`, `max_jitter=0 ms`, 0 WDT），双核 2 路墙钟 **`12,629 ms`**（`core0=12,629 ms, core1=12,040 ms`）。 | **PASS** |
| **用例 6：`esp_https_server` 5+5 + `--lru-stress 10`** | **Config-B（Ethernet）**：5× 并发 TLS `[200×5]`（`1,442.3 ms`）；5× 常驻 WSS（30 s，经 Context A `httpd_ws_send_frame_async` + `httpd_sess_update_lru_counter`）收帧 `{2:37, 4:36, 0:37, 3:36, 1:36}`（`ws_sent=182, ws_fail=0, WSS errors=[]`）；10× 5 路突发异步 HTTPS（独立 `async_reclaim_task` 回收）`ok=50, fail=0`（`avg=1,077.2 ms, max=1,422.9 ms`）；`--lru-stress 10`（总并发 `15 > 12`）`ok=9, fail=1`（1 超时，**零 WSS 被驱逐**）；`internal_free 333,191 -> 332,919 B`（`min=243,552 B`）。<br>**Config-A（Wi-Fi STA）**：Ping 20/20 `0% loss`（`avg=63.038 ms`）；5× 并发 TLS `[200×5]`（`1,698.4 ms`）；5× 常驻 WSS（30 s）收帧 `{2:42, 1:42, 0:41, 4:41, 3:41}`（`ws_sent=207, ws_fail=0, WSS errors=[]`）；10× 5 路突发异步 HTTPS `ok=50, fail=0`（`avg=1,534.2 ms, max=1,849.0 ms`）；`--lru-stress 10` `ok=9, fail=1`（**零 WSS 被驱逐**）；`internal_free 319,147 -> 319,335 B`（`min=216,492 B`）。 | **PASS** |

* **附加发现**：
  1. `test_apps/bsp_smoke_test` 含 Wi-Fi/ETH/HTTPS 的启动堆：`Config-B` `internal free=401,303 B (largest=319,488, min=369,272)`；`Config-A` `internal free=402,775 B -> post_encrypted_nvs 400,271 B`。
  2. 改用 Context A `httpd_ws_send_frame_async()` 后，5 路 WSS 同时断开瞬间仅各出现 1 条 `W httpd: httpd_queue_work: ctrl socket queue full` 告警（无崩溃或 WDT）。
  3. **`ESP_NETIF_FLAG_AUTOUP` 关键实机发现（`2026-12-25`）**：若清除 `ESP_NETIF_FLAG_AUTOUP`，`esp_netif_lwip.c:1271` 不会调用 `netif_set_up()`/`netif_set_link_up()` 与 `dhcps_start()`，板端环回访问 `192.168.4.1:80` 返回 `connect_err=113 (ECONNABORTED)`；保留默认 `AUTOUP` 后立即恢复正常（已同步修正 [07-internal-design.md](./07-internal-design.md) §4.5(3)）。
  4. 早前 `Run 2` 偶发 `Instruction access fault`（`MEPC=0x0000b762`）；鉴于 12,288 B 栈下实测 `hwm=10,464`（仅耗 `~1.8 KiB`），后续长稳压测仍持续监控 `esp32s31 rev v0.0` 双核并发稳定性。
  5. **重要源码发现（Phase 0）**：`ESP-IDF v6.1.1` 下 `httpd_req_async_handler_complete()` 内部无条件获取容量仅为 `CONFIG_LWIP_UDP_RECVMBOX_SIZE`（默认 6）的 `ctrl_sock_semaphore`，而在 `httpd_queue_work` 回调（Context A）内返回前信号量尚未归还，高并发满载时会导致确定性自锁；正式组件与冒烟工程均由独立非 `httpd` 任务调用 `httpd_req_async_handler_complete()`。
