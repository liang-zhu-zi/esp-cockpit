# ESP-Cockpit 实测支持矩阵与质量验收计划

> **文档状态**：`v1.1.1` 已验收（`Config-A: Wi-Fi` 与 `Config-B: Ethernet` 均已通过 `v1.1.1` 干净提交全套实机回归，并标记为“组件支持（Supported — v1.1.1）”；产品试产与量产运营门槛仍由产品厂商按 §4 独立签署）。
>
> **文档定位**：本文档是 ESP-Cockpit 硬件配置、资源阈值（`limits` 生产默认值）、浏览器兼容性、产品级信任签署、可选 OTA 支持矩阵与测试验收计划的**唯一权威记录**。在完成对应实机测试并归档不可变证据（构建日志、压测报告、抓包/安全审计记录）前，严禁填入猜测数值或将配置标记为“生产支持（Supported）”。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与 5+5 压测基线：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 嵌入式 C 集成规范：[02-spec-c-api.md](./02-spec-c-api.md)
> * 线协议与 `limits` 字段字典：[03-spec-wire-protocol.md](./03-spec-wire-protocol.md)
> * 可选插件与远期演进规范：[05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md)

## 1. 首版硬件与网络接入支持矩阵

首版候选范围严格限定为 **ESP-IDF v6.1.1**、`esp32s31` target 与 **ESP32-S31-Function-CoreBoard-1**（ESP32-S31-WROOM-3 模组，16 MB Flash / 16 MB PSRAM）上的两条独立网络接口配置。两条配置必须分别完成全套验收：

| 接入配置 | SoC / 板卡 / 硬件修订 | ESP-IDF 与 PSRAM/NVS 配置 | 网络接口与硬件引脚/天线配置 | TLS 后端与 KDF 参数 | 延迟、内存余量与 `limits` 阈值 | 验收状态（BSP冒烟/构建/功能/安全/5+5） | 不可变证据归档链接 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Config-A: Wi-Fi** | `esp32s31` / ESP32-S31-Function-CoreBoard-1 / `ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, 320 MHz） | ESP-IDF v6.1.1（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）；16 MB Octal PSRAM 200 MHz（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`）；HMAC Encrypted NVS（`BLOCK_KEY3 / BLOCK7`，`48 KiB` 分区，`FLASH_ENC=off`） | 板载 Wi-Fi 6（`EXTERNAL` 模式，宿主应用管理 STA 接入，支持隔离 SoftAP 恢复） | `Mbed TLS 4.1.1`（TLS 1.3 + TLS 1.2 固化套件）+ `CONFIG_MBEDTLS_HARDWARE_SHA=y`；PBKDF2-HMAC-SHA-256 建议基准 `100,000` 轮（Wave 3 `ffce396` init `6,001.5 ms`；1h 修复后 3 轮 Test D 并发 2 路稳定 `6,884.0–7,554.8 ms`；`v1.1.0` init `6,021.7 ms`；`v1.1.1` `388bf23` init `6,168.9 ms`，5 min 2 轮 Test D 并发 2 路 `6,504.8–7,068.2 ms`；v1.0 不启用 Argon2id） | Wave 3 1h 修复后（`ffce396`）HTTP `p50=68.8 / p95=156.3 / p99=347.1 ms`（`18,003/0`）、WSS `35,999` 消息（**0 丢包/0 乱序**）；`v1.1.1` `388bf23` 5 min 含 `ch1/io` 11 类型压测 HTTP `p50=62.4 / p95=190.5 / p99=321.3 ms`（`1,502/0`）、WSS `2,996` 消息（**0 丢包/0 乱序**），`final free_int=249,739 B`（`min_int=140,444 B` / `min_psram=16,379,440 B`）；**38 项 `limits`** 已实测校准（见 §2） | **组件支持（Supported — v1.1.1）**（BSP冒烟：**已通过** Gate 2 / 2.5；构建：**CI 矩阵通过**；Wave 3 干净提交 `ffce396`：**已闭环**；`v1.1.1` 干净提交 `388bf23`（无 `-dirty`）Config-A 回归：**已通过**（9/9 E2E 含 `ch1_io_wss_push=5/5`、Keep-Alive `429` 冷却与 SoftAP 恢复、P0-1、`FI-01..FI-05` 含 `FI-03` 恢复、Playwright+axe-core L3 `2 passed` WebUI v2 `33,236 B`、全特性示例 + NVS 硬复位持久化、5 min 含 `ch1/io` 11 类型压测 + 2 轮 Test D）；30 min 空闲超时 `4401` 已于 Config-B 实机验证；浏览器/读屏矩阵：**3/3 有效平台已通过**（Windows Edge/Chrome、iOS Safari；macOS Safari/Chrome、Android Chrome 与手动读屏实测因不具备测试条件取消）） | [bsp-smoke-2026-12-25-gate2](./evidence/bsp-smoke-2026-12-25-gate2/)、[bsp-smoke-2026-12-25-gate2.5](./evidence/bsp-smoke-2026-12-25-gate2.5/)、[phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)、[phase5-stress-5x5-2026-12-26](./evidence/phase5-stress-5x5-2026-12-26/)、[phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)、[wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)、[datamodel-upgrade-2026-12-31](./evidence/datamodel-upgrade-2026-12-31/)、[v1.1.1-closure-2026-12-31](./evidence/v1.1.1-closure-2026-12-31/) |
| **Config-B: Ethernet** | `esp32s31` / ESP32-S31-Function-CoreBoard-1 / `ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, 320 MHz） | ESP-IDF v6.1.1（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）；16 MB Octal PSRAM 200 MHz（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`）；HMAC Encrypted NVS（`BLOCK_KEY3 / BLOCK7`，`48 KiB` 分区，`FLASH_ENC=off`） | 板载 RGMII Ethernet PHY `YT8531`（`phy_addr=0`, MDC=5, MDIO=6, RST=7, Rx~2 ns / Tx~1.95 ns, `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`, `1000M FULL`）；板载 Wi-Fi 恢复 SoftAP（`192.168.4.1`）已验证隔离 | `Mbed TLS 4.1.1`（TLS 1.3 + TLS 1.2 固化套件）+ `CONFIG_MBEDTLS_HARDWARE_SHA=y`；PBKDF2-HMAC-SHA-256 建议基准 `100,000` 轮（Wave 3 `bb9e19d` init `5,781.8 ms`；`2026-12-31` 升级回归 init `6,133.2 ms`；`v1.1.1` `8a93791` init `5,808.6 ms`，5 min 2 轮 Test D 并发 2 路 `6,417.2–6,987.6 ms`；v1.0 不启用 Argon2id） | Wave 3 1h 修复后（`bb9e19d`）HTTP `p50=32.6 / p95=38.4 / p99=62.8 ms`（`18,000/0`）、WSS `35,990` 消息（**0 丢包/0 乱序**）；`v1.1.0` 30 min 压测 HTTP `p50=35.5 / p95=40.2 / p99=50.7 ms`（`9,002/0`）、WSS `17,998` 消息（**0 丢包/0 乱序**）；`v1.1.1` `8a93791` 5 min 含 `ch1/io` 11 类型压测 HTTP `p50=38.7 / p95=48.6 / p99=91.9 ms`（`1,501/0`）、WSS `2,994` 消息（**0 丢包/0 乱序**），`final free_int=274,155 B`（`min_int=170,028 B` / `min_psram=16,413,552 B`）；**38 项 `limits`** 已实测校准（见 §2） | **组件支持（Supported — v1.1.1）**（BSP冒烟：**已通过** Gate 2 / 2.5；构建：**CI 矩阵通过**；Wave 3 干净提交 `2d33a11`/`bb9e19d`/`fcc271a`：**已闭环**；`v1.1.1` 干净提交 `8a93791`（无 `-dirty`）Config-B 回归：**已通过**（9/9 E2E 含 `ch1_io_wss_push=5/5`、Keep-Alive `429` 冷却与 SoftAP 恢复、P0-1、`FI-01..FI-05` 含 `FI-03` 恢复、Playwright+axe-core L3 `2 passed` WebUI v2 `33,236 B`、全特性示例 + NVS 硬复位持久化、5 min 含 `ch1/io` 11 类型压测 + 2 轮 Test D、`compote` 打包 `488,027 B`）；浏览器/读屏矩阵：**3/3 有效平台已通过**（Windows Edge/Chrome、iOS Safari；macOS Safari/Chrome、Android Chrome 与手动读屏实测因不具备测试条件取消）） | [bsp-smoke-2026-12-25-gate2](./evidence/bsp-smoke-2026-12-25-gate2/)、[bsp-smoke-2026-12-25-gate2.5](./evidence/bsp-smoke-2026-12-25-gate2.5/)、[phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)、[phase5-stress-5x5-2026-12-26](./evidence/phase5-stress-5x5-2026-12-26/)、[phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)、[wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)、[datamodel-upgrade-2026-12-31](./evidence/datamodel-upgrade-2026-12-31/)、[v1.1.1-closure-2026-12-31](./evidence/v1.1.1-closure-2026-12-31/) |

### 1.1 前置 BSP 与外设驱动冒烟验证门禁（`esp32s31` + ESP-IDF v6.1.1）

由于 `esp32s31` 与 ESP-IDF v6.1.1 属于较新的软硬件基线，在全面开展 5+5 并发压测前，必须先在 `ESP32-S31-Function-CoreBoard-1` 上完成以下前置硬件与底层驱动冒烟验证：

1. **PSRAM 与加密 NVS 稳定性**：验证 16 MB 外部 PSRAM 读写带宽与稳定性，及 `CONFIG_NVS_ENCRYPTION` 开启后的掉电读写一致性。
2. **双网卡独立与共存调度**：验证板载 Wi-Fi 6 STA 接入稳定性、RGMII Ethernet PHY 链路协商与收发稳定性，以及在 `Config-B`（Ethernet 活跃）或 `Config-A`（宿主 Wi-Fi 停止后保留 STA `esp_netif`）下临时拉起自定义键 `"esp_cockpit_rec_ap"` 隔离 SoftAP（`192.168.4.1/24`）并安全销毁还原的驱动兼容性。
3. **PBKDF2 耗时校准、`httpd` Socket/异步与 v6.1.1 符号核验**：实测开启 `CONFIG_MBEDTLS_HARDWARE_SHA=y` 与 PSRAM 工作区下 PBKDF2-HMAC-SHA-256 单路/2 路并发耗时以校准迭代次数，核验 ESP-IDF v6.1.1（Mbed TLS 4.x）实际 Kconfig 符号与 HMAC 加密 NVS（`CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y`）实际占用的 eFuse Key Block ID，并验证 `max_open_sockets >= 12` / `CONFIG_LWIP_MAX_SOCKETS >= 20` 下 `httpd_req_async_handler_begin()` 5+5 并发稳态（含 `lru_purge_enable` 防误驱逐 WSS 观察）。
4. **软硬件基线锁定登记**：冒烟工程构建运行通过后，立即锁定并回填 ESP-IDF v6.1.1 精确 commit/tag、芯片与板卡硬件修订版（Rev）及板载 RGMII PHY 型号至上表，作为后续组件骨架与全面编码的共同基线。

### 1.2 前置 BSP 冒烟实测基线记录（`2026-12-25` Gate 2 干净提交闭环归档）

1. **硬件与工具链精确指纹**：`ESP32-S31NRV16 (revision v0.0)`、`chip_model=32`、2 cores @ `320 MHz`、40 MHz XTAL、MAC `1c:29:04:d0:69:fc`（ETH MAC `1e:29:04:d0:69:fd`）、Flash `16 MB`、Octal PSRAM `16 MB @ 200 MHz`、`ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）、`Mbed TLS 4.1.1`（TF-PSA-Crypto）、`espressif/mdns 1.16.1`。
2. **`espefuse` 分配与烧录安全性（原始证据：[espefuse_summary.log](./evidence/bsp-smoke-2026-12-25-gate2/espefuse_summary.log)）**：
   * `BLOCK_KEY3 (BLOCK7)`：`Purpose = HMAC_UP`，`RD_DIS = 0b0001000`（读保护生效），`WR_DIS = 0x04000800`；
   * `BLOCK_KEY0 (BLOCK4)`、`BLOCK_KEY1 (BLOCK5)`、`BLOCK_KEY2 (BLOCK6)`、`BLOCK_KEY4 (BLOCK8)`：全部保持 `USER` 空闲；
   * `DIS_DOWNLOAD_MODE = False`、`ENABLE_SECURITY_DOWNLOAD = False`、`SECURE_VERSION = 0`。
3. **Gate 2 关键内存与性能实测水位（全部无 `-dirty`；归档见 `docs/evidence/bsp-smoke-2026-12-25-gate2/`，非最终 38 项 `limits`）**：
   * **Case 1（`6a30e82`）**：4 MiB PSRAM `write=65.3 MB/s`, `read_verify=70.0 MB/s`, `errors=0`；`5×TLS(32 KiB)+2×KDF(64 KiB)` 合成差值 `internal=-1,740 B`, `psram=-414,140 B`，释放后 `+0 B / +0 B`。
   * **Case 2（`53415a1`，48 KiB `nvs` 分区，[case2_nvs_serial.log](./evidence/bsp-smoke-2026-12-25-gate2/case2_nvs_serial.log)）**：`boot` `internal free=458,575 B` → `post_encrypted_nvs` `456,511 B`（Boot 1）/ `456,315 B`（Boot 2/3）；原始 49,152 B 扫描（写入后 `non_ff=522`、擦除后 `non_ff=555`）均 `plaintext_leaks=0`；Boot 2（`esp_restart()`）与 Boot 3（USB 硬复位+明文复烧，无程控物理断电开关）均 `PEM_match=OK KDF_match=OK`；`nvs_erase_all()` 后均返 `ESP_ERR_NVS_NOT_FOUND` → `[CASE2] ALL PASS`。
   * **Case 5（`6a30e82`，PBKDF2-HMAC-SHA-256 `100,000` 轮，`vec100k=PASS`）**：`c=1` / `c=4096`（`245 ms`）`PASS`；PSA-yielded（SRAM 工作区）1-way `6,003 ms`（`hwm=11,040 / 12,288 B`），2-way 双核墙钟 `13,359 ms`（`core0=13,359, core1=11,480, max_jitter=0 ms`）；PSA-yielded（PSRAM 工作区）1-way `6,003 ms`；原生 `psa_key_derivation` 1-way `8,362 ms`（`hwm=10,728 B`，零 WDT）。
   * **Case 7（`6a30e82`，Mbed TLS 4.1.1 PKI + `espressif/mdns`）**：`key/csr_write/csr_parse/san_dns/crt_parse/ct_memcmp=PASS`（`delta internal=-280 B psram=-708 B`），现场实证无 EKU 证书 `eku_ext_present=0` 时 `eku_check_rc=0`；`mDNS PASS: esp-smoke-test.local resolved to 192.168.99.183`。
   * **Case 3 / 4（`6a30e82`）**：
     * `Config-B` `YT8531` `1000M FULL`：60 s 提速 Ping `266/266` `0% loss`（`1.768/3.429/89.794/5.376 ms`）+ TCP `7000` `7,455` 帧 / `7,633,920 B` / `1,017.8 kbps` / `errors=0`（首轮 5 min `1314/1314` `0% loss` 见 `bsp-smoke-2026-12-25/`）。
     * `Config-B` 隔离 SoftAP 20 轮切换期间并发以太网 Ping `190/190` `0% loss` + TCP `7000` `2,406` 帧 / `2,463,744 B` / `492.6 kbps` / `errors=0`，`eth_disconnects=0`；外部 `<ETH_IP>:80` 返 `[Errno 111] Connection refused`；Cycle 1 与 Cycle 20 环回均 `200/403` PASS；17/20 轮 `internal_free=352,007 B`（Cycle 9 在途帧瞬时 `345,243 B`，Cycle 10 回落至 `352,007 B`）。
     * `Config-A` Wi-Fi STA ↔ 隔离 SoftAP 20/20 通过（`avg_reconnect_ms=3,594 ms, max_reconnect_ms=4,466 ms, max_drift_after_c2=568 B`）；Cycle 1 与 Cycle 20 环回均 `200/403` PASS。
     * *测试环境限制说明*：本宿主机仅配备以太网口 `enp0s3`（无 Wi-Fi 网卡），外部 Wi-Fi 终端射频直连 SoftAP `192.168.4.1` 仍待带 Wi-Fi 网卡/手机环境复验。
   * **Case 6（`6a30e82`，TLS 1.3 + 固化套件 + `ws_pre_handshake_cb` + 合并出站退避 + 真 Keep-Alive LRU + 2 轮 PSRAM 观测）**：
     * `Config-B（Ethernet）`：协商 `TLSv1.3 (TLS_AES_256_GCM_SHA384)`、强制 `TLSv1.2 (ECDHE-ECDSA-AES128-GCM-SHA256)`、弱套件 `AES128-SHA` 拒连；WS `403/401/101` + Ping/Pong PASS；5× 并发 TLS `1,149.1 ms`；5× 常驻 WSS `ws_sent=162, ws_fail=0, ws_evicted=0`；10×5 突发 `ok=50, fail=0`（`avg=882.6 ms, max=1,138.1 ms`）；真 Keep-Alive LRU（`5+10=15>12`）`peak_open_sockets=12, evicted_keepalive=10`；总计 `async_ok=70, async_fail=0, ctrl_retries=0`（零 `ctrl socket queue full`）；`internal_min=233,804 B`；PSRAM `R1=-4,232 B, R2=+0 B`。
     * `Config-A（Wi-Fi STA）`：Ping `20/20 0% loss`（`avg=77.502 ms`）；TLS 1.3/1.2/弱套件拒连与 WS `403/401/101` + Ping/Pong PASS；5× 并发 TLS `1,857.0 ms`；5× 常驻 WSS `ws_sent=207, ws_fail=0, ws_evicted=0`；10×5 突发 `ok=50, fail=0`（`avg=1,559.3 ms, max=1,988.0 ms`）；真 Keep-Alive LRU `peak_open_sockets=12, evicted_keepalive=10`；总计 `async_ok=70, async_fail=0, ctrl_retries=0`（零 `ctrl socket queue full`）；`internal_min=207,768 B`；PSRAM `R1=-4,232 B, R2=+0 B`。
4. **ESP-IDF v6.1.1 实核 Kconfig 符号清单**：
   * `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`、`CONFIG_MBEDTLS_HARDWARE_SHA=y`、`CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y`、`CONFIG_MBEDTLS_PK_WRITE_C=y`、`CONFIG_MBEDTLS_PEM_WRITE_C=y`、`CONFIG_MBEDTLS_MD_C=y`、`CONFIG_MBEDTLS_X509_CREATE_C=y`（默认 `n`，已由组件 `Kconfig` 在 `ENABLE_CERT_MGMT` 与 `ENABLE_IDENTITY_RECOVERY_AP` 均 `select` 自动开启）、`CONFIG_MBEDTLS_X509_CSR_WRITE_C=y`；
   * `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`（避开 `CONFIG_SPIRAM_SPEED_200M` 占用的 400 MHz MPLL）；
   * `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`、`CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y`（v6.1.1 `httpd_uri.c` 握手不再调用 `uri->handler`）；
   * 隔离 SoftAP **必须保留 `ESP_NETIF_FLAG_AUTOUP`** 并调用 `esp_wifi_set_default_wifi_ap_handlers()`。
5. **待后续长稳压测跟踪项**：首轮 `ctrl socket queue full` 经原始时间戳复核确认为 `--lru-stress 10` 期间未做合并退避导致 `ctrl_sock` 满及 `async_fail=1`（非 WSS 断连瞬间），Gate 2 改用合并出站 + `10 ms` 退避后已归零；PSRAM 差值已确认 `R1=-4,232 B` 为一次性懒分配、`R2=+0 B` 零泄漏。仍需跟踪：早前 `Run 2` 偶发 `Instruction access fault`（`MEPC=0x0000b762`）、中间调试轮观测到的一次 `rev v0.0` PBKDF2 2× 偏慢现象，以及带 Wi-Fi 网卡客户端对 SoftAP `192.168.4.1` 的外部射频直连复验。

## 2. 逐配置实测资源上限（`limits`）登记表

在 `Config-A` 与 `Config-B` 完成 5+5 并发基线及 KDF 压力测试后，必须将实测确定的有限正整数填入下表，作为各配置 `esp_cockpit_limits_config_t` 的生产默认配置（字段语义与单位以 [03-spec-wire-protocol.md](./03-spec-wire-protocol.md) 为准）：

| 资源类别 | 协议字段名（`limits.*`） | 单位 | `Config-A (Wi-Fi)` 实测生产值 | `Config-B (Ethernet)` 实测生产值 |
| :--- | :--- | :--- | :--- | :--- |
| **传输连接** | `maxHttpConnections` / `maxWebSocketConnections` | 连接数 | `5` / `5` | `5` / `5` |
| **报文与缓冲** | `maxRequestBytes` / `maxResponseBytes` / `maxQueuedParameterBytes` | 字节 | `8192` / `16384` / `16384` | `8192` / `16384` / `16384` |
| **标识与文本** | `maxIdBytes` / `maxStringBytes` / `maxRawBytes` / `maxErrorMessageBytes` / `maxValueVersionBytes` | UTF-8 字节 / 字节 | `64` / `4096` / `1024` / `256` / `64` | `64` / `4096` / `1024` / `256` / `64` |
| **复合类型与工作区** | `maxStructFields` / `maxArrayItems` / `maxValueArenaBytes` | 字段数 / 元素数 / 字节 | `16` / `32` / `16384` | `16` / `32` / `16384` |
| **分页与批处理** | `maxSchemaPageItems` / `maxMultiPathItems` | 项数 | `32` / `16` | `32` / `16` |
| **回调等待队列** | `maxQueuedRequests` / `maxQueueWaitMs` | 请求数 / 毫秒 | `16` / `5000` | `16` / `5000` |
| **订阅容量与频率** | `maxSubscriptionsPerConnection` / `maxSubscriptionsPerInstance` / `maxSubscriptionPaths` / `maxUpdatesPerSecondPerSubscription` | 订阅数 / 路径数 / 次每秒 | `8` / `32` / `32` / `10` | `8` / `32` / `32` / `10` |
| **订阅背压预算** | `maxPendingNotificationBytesPerSubscription` / `maxPendingNotificationBytesPerConnection` / `maxPendingNotificationBytesPerInstance` | 字节 | `4096` / `16384` / `65536` | `4096` / `16384` / `65536` |
| **异步长操作** | `maxOperations` / `operationRetentionMs` / `maxOperationDurationMs` | 个数 / 毫秒 | `16` / `300000` / `600000` | `16` / `300000` / `600000` |
| **认证、会话与限速** | `maxConcurrentPasswordVerifications` / `maxQueuedPasswordVerifications` / `maxLoginAttemptsPerMinute` / `loginFailureWindowMs` / `maxLoginDelayMs` / `maxSessions` | 并发数 / 队列数 / 次每分 / 毫秒 / 会话数 | `2` / `4` / `10` / `60000` / `5000` / `8` | `2` / `4` / `10` / `60000` / `5000` / `8` |
| **静态注册表** | `maxClusters` / `maxAttributesPerCluster` / `maxCommandsPerCluster` / `maxApplicationMethods` / `maxCapabilities` | 注册项数 | `32` / `64` / `32` / `32` / `32` | `32` / `64` / `32` / `32` / `32` |

## 3. 浏览器信任、CSP 与首次使用验收矩阵

首次使用流程要求用户从厂商 HTTPS 指南下载根证书、核对设备/包装标签上的根证书指纹并安装至系统/浏览器信任库后，无警告访问 `https://esp-<factory-id>.local`；同时浏览器必须无任何 CSP 拦截告警正常加载内联单页 WebUI。

> **现代浏览器证书有效期合规红线**：Apple（HT210176）对用户或管理员手动安装的私有根 CA 签发的 TLS 叶证书强制执行最长 **825 天**有效期硬上限；Apple（HT211025）与主流 Chromium 浏览器的 **398 天**限制仅适用于系统/浏览器预置的公共受信任根 CA。产品 PKI **推荐**采用叶证书 $\le 398$ 天策略（且硬上限绝不得超过 825 天），并结合离线 CSR 轮换支撑长期运行。

> **v1.0 范围调整说明（2026-12-27）**：因不具备对应硬件/环境测试条件，**macOS Safari**、**macOS Google Chrome**、**Android Google Chrome** 及**手动屏幕阅读器（NVDA/VoiceOver/TalkBack）实测**在 v1.0 中正式取消（保留 3 个已实机通过的平台与双配置自动化 Playwright + axe-core WCAG 2.2 AA 扫描作为首版验收依据，未测平台严禁宣称“已验证”）。

| 操作系统 / 浏览器组合 | 精确 OS Build / 浏览器版本 | 根证书安装与指纹核对步骤 | 证书链/SAN/有效期校验、严格 CSP（无 `unsafe-inline` 报错）与初始化结果 | 测试日期 / 证据 / 状态 |
| :--- | :--- | :--- | :--- | :--- |
| **Windows / Microsoft Edge** | Windows 11 家庭版 26H2 (OS Build `26300.10253`) / Microsoft Edge `159.0.4402.78` (64 位) | 安装 `ESP-Cockpit E2E Test CA` 至“受信任的根证书颁发机构”并核对 SHA-256 指纹 | `https://esp-cockpit-e2e.local` 无 TLS 警告、严格 CSP 0 报错、DevTools Console/Issues 0 告警（首次未登录 `/rpc` `401` 属预分发探测预期行为，登录后刷新 0 告警）、`-32003` 双栏冲突合并与离线 i18n 通过（基于 `2026-12-26` Wave 1 前 `24,165 B` 包实机人工验收；`v1.0.x` 与 `v1.1.x` 新增 UI 由自动化 Chromium Playwright + axe-core L3 含明暗/移动端视口与 Vitest 回归覆盖） | `2026-12-26` / 实机人工验收（Wave 1 前包） / **已通过（v1.0.0）** |
| **Windows / Google Chrome** | Windows 11 家庭版 26H2 (OS Build `26300.10253`) / Google Chrome `159.0.8154.113` (64 位) | 安装 `ESP-Cockpit E2E Test CA` 至“受信任的根证书颁发机构”并核对 SHA-256 指纹 | `https://esp-cockpit-e2e.local` 无 TLS 警告、严格 CSP 0 报错、修复 `<label for>` 错配后 DevTools Console/Issues 0 告警（首次未登录 `/rpc` `401` 属预分发探测预期行为）、初始化/登录/读写/`-32003` 双栏冲突合并与离线 i18n 通过（基于 `2026-12-26` Wave 1 前 `24,165 B` 包实机人工验收；`v1.0.x` 与 `v1.1.x` 新增 UI 由自动化 Chromium Playwright + axe-core L3 含明暗/移动端视口与 Vitest 回归覆盖） | `2026-12-26` / 实机人工验收（Wave 1 前包） / **已通过（v1.0.0）** |
| **macOS / Safari** | — | — | 因不具备测试条件取消 | `2026-12-27` / **已取消（不具备测试条件）** |
| **macOS / Google Chrome** | — | — | 因不具备测试条件取消 | `2026-12-27` / **已取消（不具备测试条件）** |
| **iOS & iPadOS / Safari** | iOS `27.3.1` / Safari（系统内置） | Safari 下载 `.cer` 描述文件安装，并开启“关于本机 → 证书信任设置”完全信任 | `https://esp-cockpit-e2e.local`（mDNS）无 TLS 警告、登录/读写/`-32003` 双栏冲突合并与离线 i18n 通过（基于 `2026-12-26` Wave 1 前 `24,165 B` 包实机人工验收；`v1.1.x` 新增多端点与 11 类型 UI 尚待 iOS Safari 真机复验） | `2026-12-26` / 实机人工验收（Wave 1 前包） / **已通过（v1.0.0，v1.1.x 待复验）** |
| **Android / Google Chrome** | — | — | 因不具备测试条件取消 | `2026-12-27` / **已取消（不具备测试条件）** |

## 4. 组件首版与产品级信任验收签署表

为严格区分“组件自身代码能力”与“产品量产运营责任”，发布前须按两级门槛分别签署验收（详细责任定义见 [00-architecture-and-governance.md](./00-architecture-and-governance.md#22-核心三方职责边界)）：

| 验收层级 | 验收项 | 责任角色 | 核心通过门槛 | 当前状态 |
| :--- | :--- | :--- | :--- | :--- |
| **组件首版门槛** (v1.0 发布阻塞) | **设备证书 API 与本地轮换** | 组件维护者 | 在 Wi-Fi 与 Ethernet 配置下分别验证 ECDSA P-256 私钥不可导出、CSR 导出与 `pending_key` 跨重启/恢复窗口 NVS 持久化、基于 `ca_bundle_pem` 的错误链/SAN/EKU/过期证书拒绝（`-32012`）、成功原子切换并即时重载 HTTPS/WSS 监听上下文（保留活动 RAM 会话）、`ESP_COCKPIT_EVENT_CERT_EXPIRED` 事件派发及常规管理面无明文 HTTP 降级。 | **已验收（组件实机闭环）**（[phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)、[phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)、[wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)） |
| **组件首版门槛** (v1.0 发布阻塞) | **可信时间与本地恢复通道** | 组件维护者 | 验证 `trusted_utc=false`（含无电池后备 RTC 冷启动断电场景）时不误报过期且导入跳过当前时钟比对（仍校验 `not_after > not_before`）、时钟前跳/回拨边界安全、`true` 且过期时关闭常规管理端点；物理触发隔离强密码 SoftAP 恢复窗口（`http://192.168.4.1`）仅开放 `/recovery/*`（`/rpc` 与 `/rpc/ws` 返回 `404`），且端口 80 仅绑定 `"esp_cockpit_rec_ap"` 并校验 `Host: 192.168.4.1`（`Config-B` 以太网在线期间以太网 IP:80 不可达）；验证 `POST /rpc` 与 `GET /rpc/ws` 缺失或不匹配 `Origin` 一律返回 `403`。 | **已验收（组件实机闭环）**（[bsp-smoke-2026-12-25-gate2.5](./evidence/bsp-smoke-2026-12-25-gate2.5/)、[phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)、[phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)、[wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)） |
| **组件首版门槛** (v1.0 发布阻塞) | **掉电一致性与前端包验签** | 组件维护者 | 验证审计日志环形覆盖（`audit.list` 升序返回）与恢复出厂擦除（清理未消费 `pending_key` 但保留活动证书/私钥）的掉电一致性；验证 Flash 前端资源包 `FEXTRA` ECDSA-SHA256 签名失败、Zip-Bomb 超限及启动加载时 `fs.bundle_version < embedded.bundle_version` 安全回退至内嵌前端，且下发的 CSP 哈希头（含全零摘要 `'none'`）在浏览器零报错通过。 | **已验收（组件实机与 Host FI-05 闭环）**（[bsp-smoke-2026-12-25-gate2.5](./evidence/bsp-smoke-2026-12-25-gate2.5/)、[phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)、[phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)、[wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)） |
| **组件首版门槛** (v1.0 发布阻塞) | **无障碍、离线 i18n、示例工程与文档一致性** | 组件维护者 | 在具备测试条件的桌面与移动浏览器上完成验证，并通过自动化 WCAG 2.2 AA（axe-core）扫描；验证英文基线及内置多语言完全离线加载（零外网/CDN 请求）；在 Wi-Fi 与 Ethernet 配置下分别跑通端到端参考示例工程完整读写/持久化/冲突合并闭环；验证仓库内文档链接、`esp_cockpit.h` 声明（34 个 API）与 38 项 `limits` 字段表 100% 一致且未实测项均标为未验收或已取消。 | **已验收（范围裁剪后闭环：Windows Edge/Chrome、iOS Safari 与双配置 Chromium Playwright + axe-core WCAG 2.2 AA 通过；macOS Safari/Chrome、Android Chrome 及手动读屏实测因不具备测试条件取消）**（Wave 3 与 `2026-12-31` 升级回归双配置示例、Playwright/axe-core、离线 i18n、34 API 与 38-`limits` 一致性已闭环，见 [wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)、[datamodel-upgrade-2026-12-31](./evidence/datamodel-upgrade-2026-12-31/)） |
| **产品试产门槛** (量产发布阻塞) | **产品 PKI 策略、库存周转与 15 年轮换** | 产品安全/PKI 负责人 | 书面批准证书有效期（须满足私有根浏览器硬上限 $\le 825$ 天，推荐策略 $\le 398$ 天）、到期告警提前量、硬件 RTC/授时源策略及库存超过所选出厂叶证书有效期的设备的开箱激活恢复指引；完成离线 CSR 轮换与中间 CA 轮换演练，支撑 $\ge 15$ 年离线管理目标。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **工厂身份绑定与标签核对** | 制造负责人 / QA | 试产抽检证明 `factory-id` 唯一、Encrypted NVS 已启用、证书 SAN、设备直达二维码与包装根证书指纹一一对应。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **按键 UX、远程恢复与 RMA/报废运营** | 产品 PKI / 客服负责人 | 验证单/多物理按键触发时序无误触；验证远程恢复门户（一次性恢复码 + 购买账户双重核验后签发新证、旧证停用、恢复码作废）与本地恢复 SoftAP 接入凭据（`recovery_ap_password`）的完整衔接闭环、遗失后的授权维修/RMA 闭环及设备报废/二手流转时的密钥彻底销毁流程。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **根 CA 保护与法规合规结论** | 产品安全 / 法规负责人 | 根 CA 私钥离线保护与应急响应演练通过；出具书面法规（如 RED / EN 18031-1）适用性与符合性评估档案。 | **未验收** |

## 5. 测试架构与白盒故障注入桩（Fault Injection Hooks）

### 5.1 测试分层工具链与阶段退出标准（L1 / L2 / L3）

* **L1 单元测试（Linux Host，Phase 1 退出门槛）**：使用 **Unity / Host Mock 接缝**（因 `esp32s31` 暂无 QEMU 仿真支持，CI 强制以 Host + `ASan/UBSan` 为主），要求零编译告警（`-Wall -Wextra -Wpedantic -Werror`）、零 ASan/UBSan 报告且 100% 用例通过，必测矩阵覆盖：
  1. `src/core/`：`esp_cockpit_new()` 全部正反静态校验（含 `initial_cert_pem`/`initial_key_pem` 双 `NULL` 允许与单 `NULL` 拒绝、标识符词法、`device_hostname`、`limits` 单调性与 `INT32_MAX` 边界、回调完整性、状态迁移矩阵）；
  2. `src/rpc/`：JSON-RPC 严格词法预扫描（深度 `> 16`、token `> 1024`、`integer` 拒绝 `42.0`/`1e2`、反转义重复键、`\u0000`/孤立代理项、`isfinite()`、`cJSON` 任意键序绑定）、`POST /rpc` Step 1~6 顺序（未认证通道绑定必返 `401`）、`schema.list`/`capabilities.get` 确定性输出、`Operation` 槽位机与代际防 ABA、`FI-04` 只写拦截；
  3. `src/security/`：密码归一化与 `ECWP` v1 二分查表（5/5 参考向量）、Host 模拟 KV/NVS 事务下的 `aud_meta` CRC 与 `FI-05` 掉电自愈；
  4. `src/webui/`：`FEXTRA`（含多子字段 `XLEN`、`bundle_version == 0` 拒绝）流式校验、Zip-Bomb 防护、全零摘要 `'none'` CSP、`pack_webui.py` 与 `gen_weak_passwords.py` 边界。
* **L2 实机系统与并发测试（Phase 2/3 启动前闭环剩余硬件边界，Phase 3/5 退出门槛）**：使用**独立 Python 验证脚本**（`host_verify.py`、`e2e_verify.py`、`p0_boundary_verify.py`、`fi_verify.py`、`stress_5x5.py`、`idle_timeout_verify.py`、`verify_example.py`）在 `ESP32-S31-Function-CoreBoard-1` 上执行：
  * **Gate 2 已闭环归档项**（见 `docs/evidence/bsp-smoke-2026-12-25-gate2/`，干净提交 `53415a1`/`6a30e82`）：`espefuse`（`BLOCK_KEY3` `HMAC_UP`）、Case 2 USB 硬复位 NVS 持久化、Case 5 PBKDF2 `100,000` 轮（SRAM/PSRAM 均为 `6,003 ms`，2 路 `13,359 ms`）、Case 7 PKI+mDNS、并发以太网 Case 4、TLS 1.3 + `ws_pre_handshake_cb` 403/401、PSRAM 2 轮差值（`R1=-4,232 B, R2=+0 B`）；
  * **Gate 2.5 / L2 必测补验项**：
    * **Config-B 以太网实机复测已闭环归档**（见 `docs/evidence/bsp-smoke-2026-12-25-gate2.5/`，`SHA256SUMS.txt` 已校验）：
      * 修正 `host_verify.py` Keep-Alive 完整响应体读取，并针对复测暴露的 `esp_https_server` 单线程 TLS 握手饥饿 LRU 刷新问题（初跑 `ws_evicted=1`），在 `open_fn` 中刷新全部活跃 WSS `fd` 的 `httpd_sess_update_lru_counter()`（已同步落入 `src/transport/esp_cockpit_transport.c` 与 `docs/07-internal-design.md` §4.2）；复跑结果为 **`alive_after=7`、`evicted_keepalive=3`**（`7 + 5 WSS = 12` 满载槽位）、**`ws_evicted=0`、`WSS errors: []`（5 路各 32 条消息）、`async_ok=70`/`async_fail=0`、`peak_open_sockets=12`、`PSRAM delta R1=-4232 B, R2=+0 B`、串口 `-0x0050`/`write error` 为 `0`**，`host_verify.py` 退出码 `0`；
      * TLS 1.3（`TLS_AES_256_GCM_SHA384`）与强制 TLS 1.2（`ECDHE-ECDSA-AES128-GCM-SHA256`）握手通过，弱套件 `AES128-SHA:@SECLEVEL=0` 与 `ECDHE-ECDSA-AES128-SHA:@SECLEVEL=0` 均被拒连；`ws_pre_handshake_cb` 403/401/101 + Ping/Pong 通过；
      * Case 7 PKI：`mbedtls_x509_crt_verify()` 自签正校验（`flags=0x0`）与 `CN` 不匹配负校验（`flags=0x4`）均 `PASS`，8 KiB 任务栈高水位 **`stack_hwm=3840 B`**（峰值使用 `4352 B`），mDNS `esp-smoke-test.local -> 192.168.99.183` 解析通过；
      * Case 4 端口 80 隔离（`192.168.99.183:80` 拒连，`host_valid_200=PASS`、`host_spoof_403=PASS`、20 轮 `max_drift_after_c2=424 B`、`eth_disc=0`）；
      * **外部 Wi-Fi 终端射频直连 SoftAP + DHCP + HTTP 200**（见 `case4_softap_rf_serial.log`，180 s 保持窗口）：外部客户端真实接入（`STACONNECTED aid=1`、`rssi=-32`），DHCP 分配 `192.168.4.2`，浏览器访问 `http://192.168.4.1/` 返回 `status=200`（同期以太网口 `192.168.99.183:80` 保持拒连），窗口结束后干净断开（`STADISCONNECTED reason=2`）；
      * **Case 2 真实物理断电冷启动**（见 `case2_powercut_serial.log`）：`BOOT1` 写加密 NVS（零明文泄漏）→ `esp_restart()` → `BOOT2` 校验 `PEM_match=OK KDF_match=OK` 并停在 `[CASE2-READY-FOR-REFLASH]` → **物理拔掉 USB 供电约 5 秒再重插上电** → 板子上电自动执行 `BOOT3` 通过全项校验并提交 `case2_done=1`（随后串口复位确认 `[CASE2] Already completed in previous boot; idle.`）；
      * **Config-A Wi-Fi 实机复测与 mDNS**（见 `config_a_wifi_host.log` / `config_a_wifi_serial.log`）：Case 4 Scenario 2 20 轮 STA↔SoftAP 切换 `ok=20 fail=0 max_drift_after_c2=424 B avg_reconnect_ms=3920 max_reconnect_ms=9496`；**Wi-Fi mDNS `esp-smoke-test.local -> 192.168.99.200` 解析通过**；Ping `20/20`（0% 丢包）；TLS 1.3 + 强制 TLS 1.2 通过，弱套件 `AES128-SHA:@SECLEVEL=0` 与 `ECDHE-ECDSA-AES128-SHA:@SECLEVEL=0` 均被拒连；Keep-Alive LRU 饱和 **`alive_after=7`、`evicted_keepalive=3`**（`7 + 5 WSS = 12`）、**`ws_evicted=0`、`WSS errors: []`（5 路各 41–42 条消息）、`async_ok=70`/`async_fail=0`、`peak_open_sockets=12`、`PSRAM delta R1=-4232 B, R2=+0 B`、串口 `-0x0050`/`write error` 为 `0`**，`host_verify.py` 退出码 `0`；
      * **CI 3 矩阵交叉编译（`ESP-IDF v6.1.1`，`esp32s31`，组件零警告）**：`examples/basic_external_network` 全功能 `0x127800` B（剩余 42%，含 Phase 3 CSP、`global_user_ctx_free_fn` 及恢复窗口事件/审计补齐）、最小裁剪（关闭 `CERT_MGMT`/`SECURITY_AUDIT`/`RECOVERY_AP`/`MANAGED_WIFI`）`0xb95f0` B（剩余 64%）、故障注入矩阵（`CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y`）`0x127810` B（剩余 42%）；全部 `docs/evidence/` 目录已完成路径/SSID/密码/BSSID/客户端 MAC 脱敏并重签 `SHA256SUMS.txt`；
    * **Phase 3 组件级 E2E 实机闭环（Config-A Wi-Fi STA & Config-B Ethernet，`test_apps/cockpit_e2e_test`，见 [phase3-e2e-2026-12-25](./evidence/phase3-e2e-2026-12-25/)）**：
      * **Config-B（Ethernet）**单次连续跑通全部 9 项端到端用例（`=== ALL 9 E2E FLOWS PASSED ===`，`free_int=281,087 B`、`free_psram=16,744,532 B`，固件 `0x145ff0` B / 剩余 36%）：
        1. `GET /` gzip（`551 B -> 714 B`）、完整严格 CSP（含 `base-uri 'none'`）、`ETag`/`304` 与 mDNS `esp-cockpit-e2e.local` 解析；
        2. 异常 `Origin` `403`、未认证 `POST /rpc` `401`、未认证 `/rpc/ws` `401`；
        3. `auth.status` → `INIT_OPEN` → 弱密码 `-32602` → 100k PBKDF2-HMAC-SHA-256 初始化（实测 `7,291.0 ms`）+ `init_window_closed(completed=1)` + `ADMIN_INITIALIZED`；
        4. `capabilities.get`、`schema.list`、`read`（只写属性省略 `value`）、`write`（缺失 CSRF `403`、版本冲突 `-32003`、正常写入）、`invoke`（同步 `42`、异步 `154` 经 `operation.get` 完成）、自定义方法 `com.acme.e2e.ping`（`"pong"`）、`audit.list` 升序；
        5. WSS `/rpc/ws` 订阅 + `ATTR_BUMP` → 实时 `subscription.report`（`sequence="1"`, `val=56`, `ver=s3`）；
        6. `cert.csr.generate` + 非法证书 `-32012` + 合法签发证书 `cert.import` → 活跃 WSS 收到 `1012` → HTTPS 重载至端口 `443` 且证书 `serial 1 -> 2`（Python 3.14 严格校验通过），**RAM 会话保留**；
        7. `auth.password.change`（错密 `-32001`、改密 `Max-Age=0` + WSS `4401` + 旧 Cookie `401`）→ `auth.login` → `auth.logout`（旧 Cookie `401`）；
        8. `FACTORY_RESET` → WSS `4401`、`initialized=false`、证书 `serial=2` 保留；
        9. `RECOVERY_OPEN` → 以太网 `:80`/`:443` 隔离不可达 → `RECOVERY_PROBE` 全项通过（`if=ap2 root200_csp=1 badhost403=1 status200=1 rpc404=1 csr_noorig403=1 csr200=1 cancel200=1 ALL=PASS`）→ 恢复退出后 HTTPS `serial=2` 正常恢复 `READY`。
      * **Config-A（Wi-Fi STA）**单次连续跑通全部 9 项端到端用例（`=== ALL 9 E2E FLOWS PASSED ===`，`free_int=256,639 B`、`free_psram=16,744,436 B`，固件 `0x138bb0` B / 剩余 39%）：Wi-Fi mDNS `esp-cockpit-e2e.local` 解析、PBKDF2 100k 初始化（`6,001.9 ms`）、Flows 1–8 全项通过，Flow 9 暂停 STA → `RECOVERY_PROBE` 全项通过（`if=ap2 ... ALL=PASS`）→ 触发 `ESP_COCKPIT_EVENT_RECOVERY_WINDOW_CLOSED` 后 STA 自动重连、HTTPS `serial=2` 恢复 `READY`（`free_int=252,275 B`）。
      * 实机 E2E 期间同步修复 CSP 缓冲截断（`256 -> 384 B`）、`global_user_ctx_free_fn`（防 `httpd_stop()` 释放 `inst`）、5 项预审传输层/RPC 缺陷，以及 `ESP_COCKPIT_EVENT_RECOVERY_WINDOW_OPENED`/`CLOSED` 事件派发与 `ESP_COCKPIT_AUDIT_RECOVERY_WINDOW` 审计；回归 Host CTests `15/15` 全通过。
    * **Phase 5 组件级 5+5 并发与背压压测（Config-A Wi-Fi STA & Config-B Ethernet，`test_apps/cockpit_e2e_test/stress_5x5.py`，见 [phase5-stress-5x5-2026-12-26](./evidence/phase5-stress-5x5-2026-12-26/)）**：
      * 压测期间真实捕获并修复了活跃会话 30 分钟空闲续期缺陷（`src/rpc/esp_cockpit_rpc_dispatch.{h,c}` 新增 `renew_session_idle`，仅在成功返回 `"result"` 的用户业务/操作 RPC 上续期，`auth.*`/`auth.session.get`/`operation.get` 及顶层错误不续期；`src/transport/esp_cockpit_transport.c` 据此调用 `cockpit_session_validate(..., renew_idle=true, ...)`）；Host CTests **15/15** 回归通过。
      * **Config-B（Ethernet，`overall_pass=true`，`fatal_serial_errors=0`，零 `ctrl socket queue full`）**：
        * **Test A（5 路并发完整 TLS 握手突发）**：`5/5` 成功，`burst_wall=1,100.9 ms`，`tls_p50=583.4 / max=1,002.7 ms`，`total_p50=851.1 / max=1,088.5 ms`；
        * **Test B（5×10 HTTP Keep-Alive 突发）**：`50/50` 成功（0 次 `503`/失败），`p50=112.4 / p95=143.4 / p99=172.1 ms`；
        * **Test C（1800 s 持续 5 HTTP 1 RPS + 5 WSS 1 Hz 双路径）**：`http=9,003/0`（`0` 重连），`p50=29.9 / p95=35.6 / p99=61.6 / max=627.6 ms`；`ws_msgs=18,000`（`[3600×5]`，均值 `205.1 B`，`drops=0`，`seq_err=0`）；跨 1800 s 会话空闲续期通过；Test C 阶段内存持平（`baseline free_int=277,787 B` → `post_C 277,775 B`，`t=120..1740s` 平坦 `239,943 B`，`min_int=192,124 B`）；
        * **Test D（慢客户端 `SO_RCVBUF=4096` 背压 + 2 路并发 100k PBKDF2 登录 + 重连）**：`slow_client_isolated=true`（`tcp_closed`），健康客户端 `healthy_msgs=[195,195,194,191]` / `healthy_drops=0`，2 路登录均 `200`（`18,778.5 / 18,951.1 ms`），`reconnect_ok=true`，**`final_heap.free_int=252,295 B`（较 `post_C 277,775 B` 下降 `25,480 B`，未做回落等待与堆回归断言）**，`min_int=183,320 B / min_psram=16,424,752 B`。
      * **Config-A（Wi-Fi STA，`overall_pass=true`，`fatal_serial_errors=0`，零 `ctrl socket queue full`）**：
        * **Test A（5 路并发完整 TLS 握手突发）**：`5/5` 成功，`burst_wall=1,103.2 ms`，`tls_p50=596.0 / max=1,012.0 ms`，`total_p50=857.3 / max=1,092.4 ms`；
        * **Test B（5×10 HTTP Keep-Alive 突发）**：`50/50` 成功（0 次 `503`/失败），`p50=133.3 / p95=222.3 / p99=230.2 ms`；
        * **Test C（1800 s 持续 5 HTTP 1 RPS + 5 WSS 1 Hz 双路径）**：`http=9,001/0`（`0` 重连），`p50=69.2 / p95=146.9 / p99=281.1 / max=681.3 ms`；`ws_msgs=17,991`（`[3599, 3598, 3598, 3598, 3598]`，均值 `205.1 B`，`drops=0`，`seq_err=0`）；跨 1800 s 会话空闲续期通过；内存零泄漏（`baseline free_int=253,391 B` → `post_C 253,011 B`，`t=120..1740s` 平坦 `~215,107 B`，`min_int=151,520 B`）；
        * **Test D（慢客户端 `SO_RCVBUF=4096` 背压 + 2 路并发 100k PBKDF2 登录 + 重连）**：`slow_client_isolated=true`（`tcp_closed`），健康客户端 `healthy_msgs=[73,72,70,70]` / `healthy_drops=0`，2 路登录均 `200`（`7,029.2 / 7,206.2 ms`），`reconnect_ok=true`，`final min_int=142,616 B / min_psram=16,423,268 B`。
      * *差异与异常留档*：(1) Test D 中 `Config-B` 2 路 PBKDF2 耗时（`18.8~19.0 s`）约为 `Config-A`（`7.0~7.2 s`）的 2.6×，健康客户端推送条数比例（`~194 / ~71`）与耗时比例一致，可能与 `esp32s31 rev v0.0` 双核调度/时序波动有关；(2) `Config-B` Test D 结束即采样时 `final_heap.free_int` 较 `post_C` 低 `25,480 B`（`277,775 -> 252,295 B`），须在 Wave 3 排查瞬态回收或泄漏并增加堆回归断言；(3) Gate 2.5 串口仍出现少量 `ctrl socket queue full` 告警（Config-B 3 次、Config-A 1 次），且 Gate 2.5/P0 收口存在 `-dirty` 构建记录，须在 Wave 3 干净提交上全量复测归档。
    * **Phase 5 P0 收口实机边界与参考示例闭环（见 [phase5-p0-closure-2026-12-26](./evidence/phase5-p0-closure-2026-12-26/)）**：
      * **P0-1 实机边界（`cockpit_e2e_test/p0_boundary_verify.py`，19 s 全过）**：补齐实时可信 UTC 过期锁定/解锁与 `ESP_COCKPIT_EVENT_CERT_EXPIRED` 派发（`esp_cockpit_pki.c` / `esp_cockpit_security.c` / `esp_cockpit_transport.c`）及启动阶段 Flash FS 前端包校验回退（`esp_cockpit_webui.c`）；实机通过坏签拒收（`0x103`）、合法签名 v2 在线切换（新 ETag + 全零 `'none'` CSP）、低版本降级拦截（`0x10a` = `ESP_ERR_INVALID_VERSION`）、损坏 FS 重启安全回退至内嵌 WebUI、`trusted=0` 超期不误锁、`trusted=1` 30 天到期告警（`warning=1`）、`trusted=1` 超期派发 `CERT_EXPIRED` 并关闭 443 端口、恢复 `trusted=0` 自动解锁并恢复 HTTPS `200`。
      * **P0-2 参考示例工程（`examples/basic_external_network`）**：升级支持 Config-B 以太网（默认）与 Config-A Wi-Fi STA（Kconfig 可选）及应用 NVS 持久化；`ESP-IDF v6.1.1` 全矩阵交叉编译通过（`default 0x13e160`、`minimal-trimmed 0xd5720`、`fault-injection 0x13e2e0`、`config_a_wifi 0x130910`），**Config-B 与 Config-A 均实机通过** `GET /` 200+严格 CSP、`auth.initialize`、读写、陈旧版本 `-32003` 冲突拦截、硬重启 NVS 持久化（`enabled=True, setpoint=77`）。
    * **真实浏览器矩阵阶段记录（`2026-12-26`）**：已完成 **Windows 11（Chrome `159.0.8154.113`、Edge `159.0.4402.78`）** 与 **iOS `27.3.1`（Safari）** 3/6 平台实机验收（均无 TLS 警告、严格 CSP 0 报错、`-32003` 双栏冲突合并与离线 i18n 通过）；期间在 Chrome DevTools 捕获并修复了 `<label for=...>` 错配告警（`webui/src/components/ClusterView.tsx`、`webui/src/App.tsx`，重打包 `assets/webui_default.gz`：原始 HTML `74,354 B` → Gzip `24,165 B`），修复后 Chrome/Edge 登录后刷新 Console 与 Issues 均为 0 告警。后续 Wave 1 修复 WebUI P1 后已重新打包 `assets/webui_default.gz`（原始 HTML `79,212 B` → Gzip `25,517 B`），并经 Wave 3 双配置 Chromium Playwright + axe-core L3 自动化回归通过；`v1.0.1` WebUI 修复经 Vitest 与单文件打包回归覆盖（手工真实浏览器未针对 `25,517 B` 及 `v1.0.1` 包单独复测）。
    * **Wave 3 干净提交 `Config-B` 实机闭环与长稳根因修复（见 [wave3-closure-2026-12-26](./evidence/wave3-closure-2026-12-26/)，`SHA256SUMS.txt` 已校验，全部 `App version` 无 `-dirty`）**：
      * **Phase 5 两项异常根因闭环**：(1) **Test D `free_int` `-25,480 B`**：3 轮连续 Test D 采样证实为 `esp-tls`/LwIP 连接瞬态回收延迟（Round 3 `+0s=249,255 B` → `+1s=249,571 B` → `+2s=274,927 B`，与 `r3_before=274,907 B` 持平，`free_psram` 零漂移）；连续登录偶见的 `-132 B` 步进为 ESP-IDF NVS `HashListBlock` 随新审计键增长的有界缓存（6 次 TLS 握手 `0 B` 变化）。`stress_5x5.py` 已补 `+0/+2/+5/+10s` 回落采样、`ctrl_queue_full_count` 与 `heap_no_leak_ok` 硬断言。(2) **PBKDF2 `2.6×` 波动（`18.8–19.0 s`）**：在当前代码上未复现；空闲 1-way `5,753.8 ms`、2-way 4 轮墙钟 `6,339.0–7,063.3 ms`，`PUSH_START 100` 9 轮 `7,237.2–8,494.7 ms`，且在随后 4h 预修复 + 1h 修复后合计 6 轮 Test D 中均稳定在 `6,782.1–7,563.4 ms`（无需修改 KDF 核亲和性）。
      * **实机白盒故障注入 `FI-01..FI-05`（干净提交 `2d33a11`，临时 scratch FI 构建，生产 `sdkconfig.defaults` 保持关闭）**：`fi_verify.py` 全项一次通过（5 次启动均 `App version: 2d33a11`）：`FI-01` 快照竞态（`val=60, ver=s2, seq=1, h1=1`）、`FI-02` 临时订阅预算耗尽（`-32005, terminated=0, ghost=0, h2=1`）、`FI-03` 刷新唤醒失败 + `STOP_START` 恢复（`ws_disc=1, sub_err=-32010, recovered=1`）、`FI-04` 只写越权拦截（`-32000, no_value_key=1, h4=1`）、`FI-05a/b/c/d` 真实 `esp_restart()`（Step 1 保原证 `serial=1`、Step 2 留新证 `serial=11`、审计写入 `1..7` 升序无损、恢复出厂 `rst_pend` 自愈且 `serial=11` 保留）。
      * **4 小时预修复长稳（`2d33a11`）真实捕获并修复 WS Ping/Pong 保活竞态**：`stress_4h_pre_fix_2d33a11_*` 跑满 `14400 s`（HTTP `72,001/0`、`0` 重连、`p50=31.8 / p95=38.0 / p99=71.5 ms`、`baseline_int=275,259 -> post_C=275,259 B` 零漂移、`fatal=0`、`ctrl_queue_full=0`、3 轮 Test D 全过 `6.79–7.48 s`），在 `t=991 s` 与 `t=6407 s` 触发 `ws_drops=5`；定位根因为 `src/transport/esp_cockpit_transport.c` 在 `ws_ping_interval_ms=15000 > ws_pong_timeout_ms=10000` 下于入队时即置位 `awaiting_pong=true` 并以旧 `last_pong_us` 判超时，导致 1 s 周期巡检偶发误踢 `1001`。已于 `bb9e19d` 修复为仅在实际发送 `PING` 时记录 `ping_sent_us` 并按 `now_us - ping_sent_us >= pong_us` 判超时（Host L1 `15/15` + WebUI Vitest `12/12` 回归通过）。
      * **修复后统一干净提交 `bb9e19d` `Config-B` 全量回归（全部 `App version: bb9e19d`，无 `-dirty`）**：
        * **加固版 9/9 E2E + Wave 1 回归**：`ALL 9 E2E FLOWS PASSED`（严格 mDNS `esp-cockpit-e2e.local` 一致、正式 Wave 1 WebUI `gzip_len=25,517 B`、`PBKDF2 init=5,781.8 ms`、严格 Cookie `401/401`、WS `PING`/`PONG` 负载回显与分片 `TEXT`、KDF 转义 ID 与 `429` 限速、`RECOVERY_PROBE ALL=PASS`）；
        * **P0-1 边界（含 `now < notBefore`）**：`ALL P0-1 BOUNDARY CHECKS PASSED`（含 `4e` `utc=946684800 trusted=1` 锁死 `locked=1 expired=1` 并关闭 `443` 端口及 `4f` 恢复）；
        * **Playwright + axe-core L3 实机**：`2 passed (16.0s)`（严格 CSP 零违规、WCAG 2.2 AA 零违规、零外网请求、零 Web Storage）；
        * **修复后 1 小时（`3600 s`）5+5 长稳 + 3 轮 Test D**：`overall_pass=true`（`Test A 5/5`、`Test B 50/50 p99=221.8 ms`、`Test C http=18,000/0 p50=32.6 / p95=38.4 / p99=62.8 ms`、`ws_msgs=35,990`、**`drops=0`、`seq_err=0`**、`post_int=275,263 -> final=275,003 B`、`min_int=171,040 B`、`fatal=0`、`ctrl_queue_full=0`、`heap_no_leak_ok=true`；3 轮 Test D `6,782.1–7,563.4 ms`，Round 1 `+0s=249,799 -> +2s=275,135 B` 完全回落）；
        * **参考示例 `examples/basic_external_network`**：`EXAMPLE config_b_eth VERIFICATION PASSED`（`0x13f900 B` / 剩余 38%，硬重启 NVS 持久化 `enabled=True, setpoint=77`）。
      * **Wave 3 干净提交 `Config-A`（Wi-Fi STA，`ffce396`）全量闭环（全部 `App version: ffce396`，无 `-dirty`，凭据与 AP BSSID 已脱敏）**：
        * **实机白盒故障注入 `FI-01..FI-05`**：5 次启动均无 `-dirty`，`FI-01`（`val=60, ver=s2, seq=1, h1=1`）、`FI-02`（`-32005, terminated=0, ghost=0, h2=1`）、`FI-03 + STOP_START`（`ws_disc=1, sub_err=-32010, recovered=1`）、`FI-04`（`-32000, no_value_key=1, h4=1`）、`FI-05a/b/c/d` 真实 `esp_restart()`（`serial=1`、`serial=11`、审计 `1..6` 升序、`rst_pend` 自愈且 `serial=11` 保留）全过；
        * **加固版 9/9 E2E + Wave 1 回归**：`ALL 9 E2E FLOWS PASSED`（严格 mDNS `esp-cockpit-e2e.local` 一致、正式 Wave 1 WebUI `gzip_len=25,517 B`、`PBKDF2 init=6,001.5 ms`、严格 Cookie `401/401`、WS `PING`/`PONG` 负载回显与分片 `TEXT`、KDF 转义 ID 与 `429` 限速、`RECOVERY_PROBE ALL=PASS`）；
        * **P0-1 边界（含 `now < notBefore`）**：`ALL P0-1 BOUNDARY CHECKS PASSED`（含 `4e` 锁死与 `4f` 恢复）；
        * **Playwright + axe-core L3 实机**：`2 passed (18.1s)`（严格 CSP 零违规、WCAG 2.2 AA 零违规、零外网请求、零 Web Storage）；
        * **修复后 1 小时（`3600 s`）5+5 长稳 + 3 轮 Test D**：`overall_pass=true`（`Test A 5/5`、`Test B 50/50 p99=254.3 ms`、`Test C http=18,003/0 p50=68.8 / p95=156.3 / p99=347.1 ms`、`ws_msgs=35,999`、**`drops=0`、`seq_err=0`**、`baseline=246,275 -> post_C=250,579 -> final=250,187 B`、`min_int=142,444 B`、`min_psram=16,406,276 B`、`fatal=0`、`ctrl_queue_full=0`、`heap_no_leak_ok=true`；3 轮 Test D `6,884.0–7,554.8 ms`，Round 1 `+0s=221,251 -> +2s=250,455 B` 完全回落）；
        * **参考示例 `examples/basic_external_network`**：`EXAMPLE config_a_wifi VERIFICATION PASSED`（`0x1320b0 B` / 剩余 40%，硬重启 NVS 持久化 `enabled=True, setpoint=77`）。
      * **实机 30 分钟空闲会话超时主动 `4401` 验证（方案 A 补测，`fcc271a`）**：`idle_timeout_4401_config_b_{host,serial}.log`（2 次启动均 `App version: fcc271a`，无 `-dirty`）验证期间共自动回复 **`120` 次服务端 `PING`/`PONG`**、每 300 s 调用 **`5` 次 `auth.session.get`**（均返回 `200 authenticated=true` 且**未续期**）；在 **`t=1800.7 s`** 准时收到服务端主动下发的 **WSS `Close 4401`**，随后携带失效 Cookie 调用 `auth.session.get` 立即返回 **HTTP `401`**，彻底闭环“后台心跳与状态轮询不续期 + 空闲到期主动踢 `4401`”。
      * **Wave 4 豁免与发布签署记录（2026-12-27）**：
        1. **干净提交 ROM `POWERON` 断电冷启日志（豁免）**：因开发板内置 USB-Serial/JTAG（`/dev/ttyACM0`）拔电重插重枚举耗时必然错过 ROM 前 50 ms 首行（无外部 UART0 转接器），以 Gate 2.5 真实物理拔线冷启（`case2_powercut_serial.log`）+ Wave 3 双配置干净提交 `FI-05a/b/c/d` 与示例硬复位持久化联合覆盖；
        2. **修复后双配置各 4–8 小时单次长稳（豁免）**：以双配置修复后各 1h 零故障跑次（`bb9e19d`/`ffce396`，合计 HTTP `36,003/0`、WSS `71,989` 消息、`0` 丢包、`0` 崩溃、`0` `ctrl socket queue full`、`0` 泄漏、6 轮 Test D `6.78–7.56 s`，达到 PRD 30 min 门槛的 2×）外加 `Config-B` 4h 预修复 HTTP 长稳/缺陷定位跑次（`2d33a11`，HTTP `72,001/0`、3 轮 Test D `6.79–7.48 s`，捕获并修复 WS `ping_sent_us` 误断缺陷）联合结案；
        3. **组件首版发布签署**：规范 `02/03/04` 已晋升为“冻结规范（v1.0）”，`idf_component.yml` 已升至 `1.0.0`，§4 四项组件首版门槛全部**已验收**；产品试产与量产运营门槛仍按职责边界留待产品厂商独立签署。
    * **`2026-12-31` 双键寻址与 11 类型数据模型原地升级实机闭环（见 [datamodel-upgrade-2026-12-31](./evidence/datamodel-upgrade-2026-12-31/)，`SHA256SUMS.txt` 已校验，`v1.1.0` 封版前实机验证归档）**：
      * **Host / WebUI / 裁剪与打包矩阵**：Host L1 **`17/17`**（ASan/UBSan，含 `test_datamodel_unit` 及 C++20/C++26 11 类型宏覆盖）；WebUI `tsc --noEmit` + Vitest **`18/18`**；`assets/webui_default.gz` `102,967 B` → **`32,338 B`**（实机 axe-core 修复 `array` 元素显式 `<label for>`，并合入贴近 `.save-bar` 的 `.save-notice`、内联 `.cmd-op-status` 与右下悬浮 `.ops-bar` 体验优化，日志见 `webui_ux_pack_and_host_l1.log`）；最小裁剪 `esp32s31` 构建 **`0xeb7e0 B`**（`964,576 B` / 剩余 `54%`）；`compote component pack` 产出 `esp-cockpit_1.0.2.tgz`（`475,384 B`，清单审计通过）且解压引用构建 **`0x153f90 B`**（剩余 `34%`）。
      * **Config-A（Wi-Fi STA）升级回归**：9/9 E2E（含 `ch1/io` 6 个新类型读写回环，`PBKDF2 init=6,021.7 ms`）、P0-1 边界、`FI-01..FI-05`、Playwright + axe-core L3 **`2 passed (40.1 s)`**、全特性 `examples/basic_external_network`（含 11 类型、同步/异步命令、`ping`/`get_summary`、应用错误码 `1001` 与 mDNS `esp-demo.local`）全部通过。
      * **Config-B（Ethernet）升级回归 + 30 min 5+5 长稳**：9/9 E2E（严格 mDNS，含 **`ch1_io_wss_push=5/5`** 复合类型 PSRAM arena WSS 实时推送，`PBKDF2 init=6,133.2 ms`）、P0-1 边界、`FI-01..FI-05`、Playwright + axe-core L3 **`2 passed (39.6 s)`**（含 `Extended I/O` 面板 `int64`/`bitmap`/`raw` Base64↔Hex/`struct`/`array` 交互编辑、`5 saved, 0 failed` 与刷新持久化；UX 优化后补跑 **`2 passed (41.6 s)`**，增验 `.save-notice` / `.cmd-op-status` 及 `cluster-view-with-async-op` 无障碍扫描，见 `playwright_l3_ux_config_b.log`）、全特性示例 + mDNS 全部通过；`stress_5x5.py` `1800 s` + 3 轮 Test D：**`overall_pass=true`**（`Test A 5/5`、`Test B 50/50 p99=286.2 ms`、`Test C http=9,002/0 p50=35.5 / p95=40.2 / p99=50.7 ms`、`ws_msgs=17,998` 均值 `220.1 B`、`drops=0`、`seq_err=0`；3 轮 Test D `6,444.6–7,205.1 ms`；`baseline_int=270,823 -> post_C=275,047 -> final=274,775 B`，`min_int=170,184 B`，`min_psram=16,393,688 B`，`fatal=0`，`ctrl_queue_full=0`，`heap_no_leak_ok=true`）。
    * **`2026-12-31` `v1.1.1` 双配置干净提交收口回归（Config-B `8a93791` / Config-A `388bf23`，见 [v1.1.1-closure-2026-12-31](./evidence/v1.1.1-closure-2026-12-31/)，31 份日志 + `sdkconfig` 全部配对且 `SHA256SUMS.txt` 已校验，零 `-dirty` / 零凭据泄露）**：
      * **回归期间发现并修复 2 项真实问题**：① `e2e_verify.py` Flow 7 在 `500 ms` 冷却窗口内新建 TLS 1.3 握手（~500–550 ms）引发偶发竞态（已提交 `4dbb3a7` 改用 Keep-Alive 复用）；② `lifecycle_task_fn()` 在 `do_enter_rec` 进入 `PROVISIONING` 后仍使用过期 `cur_st == READY` 触发证书有效期重启 HTTPS（`ctrl socket 112` → `ERROR`，已提交 `8a93791` 修复 `cur_st` 同步并加 `entered_rec` 护栏）。
      * **Config-B（Ethernet，`8a93791`）全套干净提交实机验证**：9/9 E2E（`gzip_len=33,236 B`、`ch1_io_wss_push=5/5`、`PBKDF2 init=5,808.6 ms`、Flow 6 `1012` 热重载保会话、Flow 7 `429` + `4401`、Flow 9 SoftAP 恢复隔离 `ALL=PASS`）、P0-1 边界（WebUI v2 / `0x103` / `0x10a` / 损坏回退 / `trusted_utc` 锁闭与解锁，针对板卡当前叶证书）、Playwright + axe-core L3 **`2 passed (40.9 s)`**（WebUI v2 `33,236 B`，零 CSP / WCAG 2.2 AA 违规）、`FI-01..FI-05a/b/c/d` 全过（含 `FI-03` `stop()/start()` `refresh_fault` 恢复与掉电自愈）、`examples/basic_external_network` 全特性 + 硬复位 NVS 持久化通过；5 min `stress_5x5.py`（含 `ch1/io` 11 类型读/订阅）+ 2 轮 Test D **`overall_pass=true`**（`Test A 5/5`、`Test B 50/50 p95=226.4 ms`、`Test C http=1,501/0 p50=38.7 / p95=48.6 / p99=91.9 ms`、`ws_msgs=2,994 drops=0 seq_err=0`；2 轮 Test D `6,417.2–6,987.6 ms`；`final free_int=274,155 B`，`min_int=170,028 B`，`min_psram=16,413,552 B`，`fatal=0`，`ctrl_queue_full=0`）；`compote component pack` 产出 `esp-cockpit_1.1.1.tgz`（`488,027 B`，排除 `.github`/`AGENTS.md`/`esp_cockpit_fi.c`）且解包示例构建 **`1,396,960 B`**（`0x1550e0`）。
      * **Config-A（Wi-Fi STA，`388bf23`）全套干净提交实机验证**：9/9 E2E（`gzip_len=33,236 B`、`ch1_io_wss_push=5/5`、`PBKDF2 init=6,168.9 ms`、Flow 6 `1012` 热重载保会话、Flow 7 `429` + `4401`、Flow 9 SoftAP 恢复隔离 `ALL=PASS`）、P0-1 边界、Playwright + axe-core L3 **`2 passed (1.2 m)`**（WebUI v2 `33,236 B`，零 CSP / WCAG 2.2 AA 违规）、`FI-01..FI-05a/b/c/d` 全过（含 `FI-03` 恢复与掉电自愈）、`examples/basic_external_network` 全特性 + 硬复位 NVS 持久化通过；5 min `stress_5x5.py`（含 `ch1/io` 11 类型读/订阅）+ 2 轮 Test D **`overall_pass=true`**（`Test A 5/5`、`Test B 50/50 p95=266.0 ms`、`Test C http=1,502/0 p50=62.4 / p95=190.5 / p99=321.3 ms`、`ws_msgs=2,996 drops=0 seq_err=0`；2 轮 Test D `6,504.8–7,068.2 ms`；`final free_int=249,739 B`，`min_int=140,444 B`，`min_psram=16,379,440 B`，`fatal=0`，`ctrl_queue_full=0`）。
* **L3 浏览器端到端自动化测试（Phase 4/5 退出门槛）**：使用 **Playwright** 验证严格 CSP（`script-src 'sha256-...'` / `style-src 'sha256-...'`）无控制台违规告警、静态资源 `ETag` / `304` 协商缓存、初始化/登录（`>= 45 s`、`auth.password.change >= 60 s` 超时）/Schema 表单渲染、`-32003` 双栏草稿合并及 WCAG 2.2 AA 自动化扫描。

### 5.2 必需的白盒故障注入桩清单

组件必须提供受 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION`（`bool`，默认 `n`，仅测试构建启用，私有头文件 `esp_cockpit_test_fi.h`）控制的内部故障注入接口，用于确定性复现高并发微状态机竞态边界：

| 注入桩标识 | 注入时机与模拟故障 | 预期系统行为与验收断言 |
| :--- | :--- | :--- |
| **FI-01：订阅快照竞态** | 在 `esp_cockpit.subscribe` 登记临时订阅后、读取初始快照期间，并发触发 `esp_cockpit_attribute_changed()` | 初始快照读取完成后保留脏标记，成功响应排入发送队列并生效后，立即推送最新变更的 `subscription.report`，**不丢失中间状态变化**。 |
| **FI-02：临时订阅预算耗尽** | 模拟临时订阅转为正式订阅前，连接级或实例级待发通知字节预算耗尽 | 撤销临时订阅、释放内存且不发送 `subscription.terminated`；能安全发送时返回 `-32005`，否则有序关闭该 WebSocket 连接，不留下客户端未知的幽灵订阅。 |
| **FI-03：刷新唤醒信号失败** | 模拟 `esp_cockpit_attribute_changed()` 内部唤醒工作线程的信号投递失败 | `attribute_changed()` 返回 `ESP_FAIL`；生命周期保持 `READY`，受影响 WebSocket 断连清理，后续 `subscribe` 返回 `-32010`，`get_refresh_fault()` 可查准确原因，执行 `stop()` $\rightarrow$ `start()` 后完全恢复。 |
| **FI-04：只写属性越权返回** | 模拟应用 `read` 回调在 `version_only = true` 时违规设置 `out->has_value = true` 并填入敏感值 | 组件拦截该值、记录不含敏感值的本地诊断，并在该路径返回 `-32000`（`internal_error`），**绝不向网络发送敏感值**。 |
| **FI-05：持久化提交阶段掉电** | 在证书原子切换、审计日志环形写入或恢复出厂擦除的 NVS 提交窗口触发模拟掉电/复位 | 重启后加载原证书或完整新证书（无半写入损坏）、审计日志序列号连续无乱码、恢复出厂后不残留管理员凭据。 |

## 6. 可选 OTA 能力支持矩阵（非首版门槛，远期启用适用）

> **适用范围说明**：OTA 不属于 ESP-Cockpit 组件首版（v1.0）交付或发布阻塞项。仅当后续产品版本通过 Kconfig 显式启用内置 HTTP OTA 插件时，须按本节规则维护下表并将其作为对应产品版本的发布门禁（设计约束见 [05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md#2-内置-http-ota-插件规范远期可选)）。

### 6.1 OTA 支持等级与发布回归规则

1. **三级支持状态定义**：
   * **构建兼容**：组件可为该 target 构建，但尚未完成实机 OTA 验证；正式产品构建禁止启用，仅允许在明确标记的测试构建中使用。
   * **OTA 验证中**：实机 OTA 验收尚在进行中，或因完整回归测试暴露缺陷而被降级暂停；不得据此宣称生产 OTA 支持。
   * **生产 OTA 支持**：已完成对应产品生产配置的全部适用硬件验收并留存证据；其他硬件或构建配置不得从同 target 结果外推。
2. **完整验收与发布回归门槛**：
   * 进入“生产 OTA 支持”前，硬件报告与测试日志（作为正式发布附件归档）必须覆盖：(a) 有效签名映像升级并健康启动；(b) 无效签名、低版本降级或产品/硬件型号不匹配映像被拒绝；(c) 健康检查失败回滚与传输/切换阶段掉电恢复；(d) 配置的映像大小上限与上传空闲超时边界；(e) 列入“可直接迁移的数据格式”成功迁移，未列入格式明确拒绝，且迁移失败时保留原配置并触发旧固件回滚。
   * **发布回归与降级处置**：每个正式版本在每个已支持生产配置上须至少实测一次升级成功并正常启动；若 OTA 代码或影响签名/启动/回滚的配置变更，须重跑完整验收。验收发现回归时，受影响配置立即退回“OTA 验证中”，保留“最后已知可用版本”记录，待修复并通过完整验收后方可恢复。

### 6.2 逐产品配置 OTA 支持登记表

| 产品 / 硬件版本 | IDF target / SoC revision | 生产构建配置 | OTA 支持等级 | 最近验证版本 | 最后已知可用版本 | 可直接迁移的数据格式 | 验收证据（发布附件引用） |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| *（首版 v1.0 未启用 OTA，暂无登记项）* | — | — | — | — | — | — | — |