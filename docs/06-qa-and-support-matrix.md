# ESP-Cockpit 实测支持矩阵与质量验收计划

> **文档状态**：验收记录与测试计划（当前所有目标配置均处于“候选 / 未验收”状态）。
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
| **Config-A: Wi-Fi** | `esp32s31` / ESP32-S31-Function-CoreBoard-1 / `ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, 320 MHz） | ESP-IDF v6.1.1（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）；16 MB Octal PSRAM 200 MHz（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`）；HMAC Encrypted NVS（`BLOCK_KEY3 / BLOCK7`，`FLASH_ENC=off`） | 板载 Wi-Fi 6（`EXTERNAL` 模式，宿主应用管理 STA 接入，支持隔离 SoftAP 恢复） | `Mbed TLS 4.1.1`（TF-PSA-Crypto）+ `CONFIG_MBEDTLS_HARDWARE_SHA=y`；PBKDF2-HMAC-SHA-256 建议基准 `100,000` 轮（PSA-yielded 单路 `5,994 ms`，双核 2 路 `12,529~13,954 ms`；v1.0 不启用 Argon2id） | p95/p99 延迟：未测；34 项 `limits` 数值：未测（见 §1.2 冒烟水位） | **候选 / 未验收**（BSP冒烟：**已通过** 用例 1/2/4(场景2)/5/6；构建：通过；功能：未测；安全：未测；5+5 压测：未测） | `/tmp/bsp_smoke_phase1_run4.log`、`/tmp/bsp_smoke_phase2_boot12.log`、`/tmp/bsp_smoke_phase2_boot3.log`、`/tmp/bsp_smoke_config_a_wifi.log`（待归档至 CI/Release 附件） |
| **Config-B: Ethernet** | `esp32s31` / ESP32-S31-Function-CoreBoard-1 / `ESP32-S31NRV16`（`chip_model=32`, `rev v0.0`, 2 cores, 320 MHz） | ESP-IDF v6.1.1（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）；16 MB Octal PSRAM 200 MHz（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`）；HMAC Encrypted NVS（`BLOCK_KEY3 / BLOCK7`，`FLASH_ENC=off`） | 板载 RGMII Ethernet PHY `YT8531`（`phy_addr=0`, MDC=5, MDIO=6, RST=7, Rx~2 ns / Tx~1.95 ns, `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`, `1000M FULL`）；板载 Wi-Fi 恢复 SoftAP（`ap2`, `192.168.4.1`）已验证隔离 | `Mbed TLS 4.1.1`（TF-PSA-Crypto）+ `CONFIG_MBEDTLS_HARDWARE_SHA=y`；PBKDF2-HMAC-SHA-256 建议基准 `100,000` 轮（PSA-yielded 单路 `5,994 ms`，双核 2 路 `12,529~13,954 ms`；v1.0 不启用 Argon2id） | p95/p99 延迟：未测；34 项 `limits` 数值：未测（见 §1.2 冒烟水位） | **候选 / 未验收**（BSP冒烟：**已通过** 用例 1/2/3/4(场景1)/5/6；构建：通过；功能：未测；安全：未测；5+5 压测：未测） | `/tmp/bsp_smoke_phase1_run4.log`、`/tmp/bsp_smoke_phase2_boot12.log`、`/tmp/bsp_smoke_phase2_boot3.log`（待归档至 CI/Release 附件） |

### 1.1 前置 BSP 与外设驱动冒烟验证门禁（`esp32s31` + ESP-IDF v6.1.1）

由于 `esp32s31` 与 ESP-IDF v6.1.1 属于较新的软硬件基线，在全面开展 5+5 并发压测前，必须先在 `ESP32-S31-Function-CoreBoard-1` 上完成以下前置硬件与底层驱动冒烟验证：

1. **PSRAM 与加密 NVS 稳定性**：验证 16 MB 外部 PSRAM 读写带宽与稳定性，及 `CONFIG_NVS_ENCRYPTION` 开启后的掉电读写一致性。
2. **双网卡独立与共存调度**：验证板载 Wi-Fi 6 STA 接入稳定性、RGMII Ethernet PHY 链路协商与收发稳定性，以及在 `Config-B`（Ethernet 活跃）或 `Config-A`（宿主 Wi-Fi 停止后保留 STA `esp_netif`）下临时拉起自定义键 `"esp_cockpit_rec_ap"` 隔离 SoftAP（`192.168.4.1/24`）并安全销毁还原的驱动兼容性。
3. **PBKDF2 耗时校准、`httpd` Socket/异步与 v6.1.1 符号核验**：实测开启 `CONFIG_MBEDTLS_HARDWARE_SHA=y` 与 PSRAM 工作区下 PBKDF2-HMAC-SHA-256 单路/2 路并发耗时以校准迭代次数，核验 ESP-IDF v6.1.1（Mbed TLS 4.x）实际 Kconfig 符号与 HMAC 加密 NVS（`CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y`）实际占用的 eFuse Key Block ID，并验证 `max_open_sockets >= 12` / `CONFIG_LWIP_MAX_SOCKETS >= 20` 下 `httpd_req_async_handler_begin()` 5+5 并发稳态（含 `lru_purge_enable` 防误驱逐 WSS 观察）。
4. **软硬件基线锁定登记**：冒烟工程构建运行通过后，立即锁定并回填 ESP-IDF v6.1.1 精确 commit/tag、芯片与板卡硬件修订版（Rev）及板载 RGMII PHY 型号至上表，作为后续组件骨架与全面编码的共同基线。

### 1.2 前置 BSP 冒烟实测基线记录（`2026-12-24`）

1. **硬件与工具链精确指纹**：`ESP32-S31NRV16 (revision v0.0)`、`chip_model=32`、2 cores @ `320 MHz`、40 MHz XTAL、MAC `1c:29:04:d0:69:fc`（ETH MAC `1e:29:04:d0:69:fd`）、Flash `16 MB`、Octal PSRAM `16 MB @ 200 MHz`、`ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）、`Mbed TLS 4.1.1`（TF-PSA-Crypto）。
2. **`espefuse` 分配与烧录安全性（`ESP32-S31` 共 5 个密钥块 `BLOCK_KEY0` ~ `BLOCK_KEY4`）**：
   * `BLOCK_KEY3 (BLOCK7)`：`KEY_PURPOSE_3 = HMAC_UP`（`R/-`），`RD_DIS = 0b0001000`（读保护已生效），`WR_DIS = 0x04000800`；
   * `BLOCK_KEY0 (BLOCK4)`、`BLOCK_KEY1 (BLOCK5)`、`BLOCK_KEY2 (BLOCK6)`、`BLOCK_KEY4 (BLOCK8)`：全部保持 `USER` 空闲（`R/W`）；
   * `DIS_DOWNLOAD_MODE = False`、`DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE = False`、`ENABLE_SECURITY_DOWNLOAD = False`、`SECURE_VERSION = 0`；已实测明文 `idf.py -p /dev/ttyACM0 app-flash` 正常工作。
3. **关键内存与性能实测水位（非最终 34 项 `limits`）**：
   * **Case 1**：4 MiB PSRAM `write=65.3 MB/s`, `read_verify=70.0 MB/s`, `errors=0`；`5×TLS(32 KiB)+2×KDF(64 KiB)` 差值 `internal=-1,740 B`, `psram=-413,980 B`，释放后 `+0 B / +0 B`。
   * **Case 2（HMAC Encrypted NVS 最小固件）**：`boot` `internal free=458,575 B` → `post_encrypted_nvs` `456,827 B`（NVS 加密额外占用约 `1,748 B`）；24 KiB `nvs` 分区原始扫描（写入后 `non_ff=3,944`、擦除后 `non_ff=3,976`）`plaintext_leaks=0`；`esp_restart()` 与硬复位/明文复烧后字节一致；`nvs_erase_all()` 后均返 `ESP_ERR_NVS_NOT_FOUND`。
   * **Case 3 / 4（场景 1 & 场景 2）**：`Config-B` `YT8531` `1000M FULL` Ping 20/20 `0% loss`（`avg=3.886 ms`），隔离 SoftAP `ap2`（`192.168.4.1`）期间 `<ETH_IP>:80` 返 `[Errno 111] Connection refused`，20 次循环 `cycle 2~20` 全部 `internal_free=369,103 B`（`max_drift_after_c2=0 B`, `eth_disconnects=0`）；`Config-A` Wi-Fi STA ↔ 隔离 SoftAP 20/20 通过（`ok=20, fail=0`, `avg_reconnect_ms=3,904 ms`, `max_reconnect_ms=10,008 ms`, `max_drift_after_c2=160 B`, cycle 14~20 稳于 `348,259 B`）。
   * **Case 6（5+5 并发冒烟）**：
     * `Config-B（Ethernet）`：启动堆 `internal free=401,771 B (min=369,740)`，`case6_ready` `344,639 B (min=282,420)`；5× 并发 TLS 握手 `[200×5]`（`1,354.5 ms`）；5× 常驻 WSS（25 s）收帧 `{0:23, 1:23, 2:23, 3:22, 4:22}`（`ws_sent=113, ws_fail=0, WSS errors=[]`）；10× 5 路突发异步 HTTPS `ok=50, fail=0`（`avg=1,185.8 ms, max=1,475.4 ms`）；结束后 `internal_free=344,779 B (min=269,264)`, `psram_free=16,748,476 B`。
     * `Config-A（Wi-Fi STA）`：启动堆 `internal free=402,791 B` → `post_encrypted_nvs` `401,043 B`（差值 `-1,748 B`），`case6_ready` `323,787 B (min=291,756)`；Ping 20/20 `0% loss`（`avg=73.888 ms`）；5× 并发 TLS `[200×5]`（`1,446.3 ms`）；5× 常驻 WSS（25 s）收帧 `{0:22, 3:22, 4:21, 2:21, 1:21}`（`ws_sent=107, ws_fail=0, WSS errors=[]`）；10× 5 路突发异步 HTTPS `ok=50, fail=0`（`avg=1,273.6 ms, max=1,454.3 ms`）；结束后 `internal_free=323,863 B (min=232,924)`, `psram_free=16,748,376 B`。
4. **ESP-IDF v6.1.1 实核 Kconfig 符号清单**：
   * `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`、`CONFIG_MBEDTLS_HARDWARE_SHA=y`、`CONFIG_MBEDTLS_PK_WRITE_C=y`、`CONFIG_MBEDTLS_MD_C=y`、`CONFIG_MBEDTLS_X509_CREATE_C=y`（默认 `n`，已由组件 `Kconfig` `select` 自动开启）、`CONFIG_MBEDTLS_X509_CSR_WRITE_C=y`；
   * `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y`（避开 `CONFIG_SPIRAM_SPEED_200M` 占用的 400 MHz MPLL）；
   * `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`、`CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y`（v6.1.1 `httpd_uri.c` 握手不再调用 `uri->handler`）。
5. **待后续跟踪项**：早前 `Run 2`（PBKDF2 栈 8,192 B）偶发 1 次 `Instruction access fault`（扩栈至 12,288 B 后未复现）；Ethernet 5 路 WSS 同时断开瞬间出现的 `httpd_queue_work: ctrl socket queue full` 告警；以及上述日志归档至正式 CI/Release 附件仓库。

## 2. 逐配置实测资源上限（`limits`）登记表

在 `Config-A` 与 `Config-B` 完成 5+5 并发基线及 KDF 压力测试后，必须将实测确定的有限正整数填入下表，作为各配置 `esp_cockpit_limits_config_t` 的生产默认配置（字段语义与单位以 [03-spec-wire-protocol.md](./03-spec-wire-protocol.md) 为准）：

| 资源类别 | 协议字段名（`limits.*`） | 单位 | `Config-A (Wi-Fi)` 实测生产值 | `Config-B (Ethernet)` 实测生产值 |
| :--- | :--- | :--- | :--- | :--- |
| **传输连接** | `maxHttpConnections` / `maxWebSocketConnections` | 连接数 | 待实测（基线 $\ge 5$ / $\ge 5$） | 待实测（基线 $\ge 5$ / $\ge 5$） |
| **报文与缓冲** | `maxRequestBytes` / `maxResponseBytes` / `maxQueuedParameterBytes` | 字节 | 待实测（启用证书管理建议请求 $\ge 8192$） | 待实测（启用证书管理建议请求 $\ge 8192$） |
| **标识与文本** | `maxIdBytes` / `maxStringBytes` / `maxErrorMessageBytes` / `maxValueVersionBytes` | UTF-8 字节 | 待实测（启用证书管理建议字符串 $\ge 4096$） | 待实测（启用证书管理建议字符串 $\ge 4096$） |
| **分页与批处理** | `maxSchemaPageItems` / `maxMultiPathItems` | 项数 | 待实测 | 待实测 |
| **回调等待队列** | `maxQueuedRequests` / `maxQueueWaitMs` | 请求数 / 毫秒 | 待实测 | 待实测 |
| **订阅容量与频率** | `maxSubscriptionsPerConnection` / `maxSubscriptionsPerInstance` / `maxSubscriptionPaths` / `maxUpdatesPerSecondPerSubscription` | 订阅数 / 路径数 / 次每秒 | 待实测 | 待实测 |
| **订阅背压预算** | `maxPendingNotificationBytesPerSubscription` / `PerConnection` / `PerInstance` | 字节 | 待实测 | 待实测 |
| **异步长操作** | `maxOperations` / `operationRetentionMs` / `maxOperationDurationMs` | 个数 / 毫秒 | 待实测 | 待实测 |
| **认证、会话与限速** | `maxConcurrentPasswordVerifications` / `maxQueuedPasswordVerifications` / `maxLoginAttemptsPerMinute` / `loginFailureWindowMs` / `maxLoginDelayMs` / `maxSessions` | 并发数 / 队列数 / 次每分 / 毫秒 / 会话数 | 待基于 KDF 基准确定 | 待基于 KDF 基准确定 |
| **静态注册表** | `maxClusters` / `maxAttributesPerCluster` / `maxCommandsPerCluster` / `maxApplicationMethods` / `maxCapabilities` | 注册项数 | 待实测 | 待实测 |

## 3. 浏览器信任、CSP 与首次使用验收矩阵

首次使用流程要求用户从厂商 HTTPS 指南下载根证书、核对设备/包装标签上的根证书指纹并安装至系统/浏览器信任库后，无警告访问 `https://esp-<factory-id>.local`；同时浏览器必须无任何 CSP 拦截告警正常加载内联单页 WebUI。

> **现代浏览器证书有效期合规红线**：Apple（HT210176）对用户或管理员手动安装的私有根 CA 签发的 TLS 叶证书强制执行最长 **825 天**有效期硬上限；Apple（HT211025）与主流 Chromium 浏览器的 **398 天**限制仅适用于系统/浏览器预置的公共受信任根 CA。产品 PKI **推荐**采用叶证书 $\le 398$ 天策略（且硬上限绝不得超过 825 天），并结合离线 CSR 轮换支撑长期运行。

| 操作系统 / 浏览器组合 | 精确 OS Build / 浏览器版本 | 根证书安装与指纹核对步骤 | 证书链/SAN/有效期校验、严格 CSP（无 `unsafe-inline` 报错）与初始化结果 | 测试日期 / 证据 / 状态 |
| :--- | :--- | :--- | :--- | :--- |
| **Windows / Microsoft Edge** | 待登记 | 待验证 | 未测 | **未验收** |
| **Windows / Google Chrome** | 待登记 | 待验证 | 未测 | **未验收** |
| **macOS / Safari** | 待登记 | 待验证 | 未测 | **未验收** |
| **macOS / Google Chrome** | 待登记 | 待验证 | 未测 | **未验收** |
| **iOS & iPadOS / Safari** | 待登记 | 待验证 | 未测 | **未验收** |
| **Android / Google Chrome** | 待登记 | 待验证 | 未测 | **未验收** |

## 4. 组件首版与产品级信任验收签署表

为严格区分“组件自身代码能力”与“产品量产运营责任”，发布前须按两级门槛分别签署验收（详细责任定义见 [00-architecture-and-governance.md](./00-architecture-and-governance.md#22-核心三方职责边界)）：

| 验收层级 | 验收项 | 责任角色 | 核心通过门槛 | 当前状态 |
| :--- | :--- | :--- | :--- | :--- |
| **组件首版门槛** (v1.0 发布阻塞) | **设备证书 API 与本地轮换** | 组件维护者 | 在 Wi-Fi 与 Ethernet 配置下分别验证 ECDSA P-256 私钥不可导出、CSR 导出与 `pending_key` 跨重启/恢复窗口 NVS 持久化、基于 `ca_bundle_pem` 的错误链/SAN/EKU/过期证书拒绝（`-32012`）、成功原子切换并即时重载 HTTPS/WSS 监听上下文（保留活动 RAM 会话）、`ESP_COCKPIT_EVENT_CERT_EXPIRED` 事件派发及常规管理面无明文 HTTP 降级。 | **未验收** |
| **组件首版门槛** (v1.0 发布阻塞) | **可信时间与本地恢复通道** | 组件维护者 | 验证 `trusted_utc=false`（含无电池后备 RTC 冷启动断电场景）时不误报过期且导入跳过当前时钟比对（仍校验 `not_after > not_before`）、时钟前跳/回拨边界安全、`true` 且过期时关闭常规管理端点；物理触发隔离强密码 SoftAP 恢复窗口（`http://192.168.4.1`）仅开放 `/recovery/*`（`/rpc` 与 `/rpc/ws` 返回 `404`），且端口 80 仅绑定 `"esp_cockpit_rec_ap"` 并校验 `Host: 192.168.4.1`（`Config-B` 以太网在线期间以太网 IP:80 不可达）；验证 `POST /rpc` 与 `GET /rpc/ws` 缺失或不匹配 `Origin` 一律返回 `403`。 | **未验收** |
| **组件首版门槛** (v1.0 发布阻塞) | **掉电一致性与前端包验签** | 组件维护者 | 验证审计日志环形覆盖（`audit.list` 升序返回）与恢复出厂擦除（清理未消费 `pending_key` 但保留活动证书/私钥）的掉电一致性；验证 Flash 前端资源包 `FEXTRA` ECDSA-SHA256 签名失败、Zip-Bomb 超限及启动加载时 `fs.bundle_version < embedded.bundle_version` 安全回退至内嵌前端，且下发的 CSP 哈希头（含全零摘要 `'none'`）在浏览器零报错通过。 | **未验收** |
| **组件首版门槛** (v1.0 发布阻塞) | **无障碍、离线 i18n、示例工程与文档一致性** | 组件维护者 | 在支持矩阵登记的主流桌面与移动浏览器上完成 WCAG 2.2 AA 手动键盘导航与屏幕阅读器实测；验证英文基线及内置多语言完全离线加载（零外网/CDN 请求）；在 Wi-Fi 与 Ethernet 配置下分别跑通端到端参考示例工程完整读写/持久化/冲突合并闭环；验证仓库内文档链接、`esp_cockpit.h` 声明与 34 项 `limits` 字段表 100% 一致且未实测项均标为未验收。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **产品 PKI 策略、库存周转与 15 年轮换** | 产品安全/PKI 负责人 | 书面批准证书有效期（须满足私有根浏览器硬上限 $\le 825$ 天，推荐策略 $\le 398$ 天）、到期告警提前量、硬件 RTC/授时源策略及库存超过所选出厂叶证书有效期的设备的开箱激活恢复指引；完成离线 CSR 轮换与中间 CA 轮换演练，支撑 $\ge 15$ 年离线管理目标。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **工厂身份绑定与标签核对** | 制造负责人 / QA | 试产抽检证明 `factory-id` 唯一、Encrypted NVS 已启用、证书 SAN、设备直达二维码与包装根证书指纹一一对应。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **按键 UX、远程恢复与 RMA/报废运营** | 产品 PKI / 客服负责人 | 验证单/多物理按键触发时序无误触；验证远程恢复门户（一次性恢复码 + 购买账户双重核验后签发新证、旧证停用、恢复码作废）与本地恢复 SoftAP 接入凭据（`recovery_ap_password`）的完整衔接闭环、遗失后的授权维修/RMA 闭环及设备报废/二手流转时的密钥彻底销毁流程。 | **未验收** |
| **产品试产门槛** (量产发布阻塞) | **根 CA 保护与法规合规结论** | 产品安全 / 法规负责人 | 根 CA 私钥离线保护与应急响应演练通过；出具书面法规（如 RED / EN 18031-1）适用性与符合性评估档案。 | **未验收** |

## 5. 测试架构与白盒故障注入桩（Fault Injection Hooks）

### 5.1 测试分层工具链

* **单元测试（Linux Host）**：使用 **Unity / CMock** 在 Linux Host（因 `esp32s31` 暂无 QEMU 仿真支持，CI 强制以 Host 为主，目标板相关项由实机 `pytest-embedded` 覆盖）验证 JSON-RPC 解析器（含 `integer` 词法严格边界、反转义重复键、`\u0000` 拒绝、空/重复多路径拒绝）、Schema 约束校验、版本冲突映射（`CONFLICT` $\rightarrow$ `-32003`）、密码规范化/拒绝列表、环形审计日志升序读取与覆盖、以及 `FEXTRA` Gzip（含外层 `XLEN` 偏移）流式签名/防炸弹、`bundle_version` 防回滚解析、全零摘要 `'none'` CSP 与 `pack_webui.py` HTML 标签/CRLF 归一化边界。
* **实机系统与并发测试**：使用 **pytest-embedded** 在 `ESP32-S31-Function-CoreBoard-1` 上执行 5+5 并发压测（含 5 路突发非对称 TLS 握手、30 分钟持续负载与慢客户端背压断连混合测试）、会话超时（含 WSS Close Code `4401` 主动断连）/CSRF/Origin 渗透测试及冷启动/掉电恢复验证。
* **浏览器端到端自动化测试**：使用 **Playwright** 验证严格 CSP（`script-src 'sha256-...'` / `style-src 'sha256-...'`）无控制台违规告警、静态资源 `ETag` / `304` 协商缓存、初始化/登录/Schema 表单渲染、`-32003` 双栏草稿合并及 WCAG 2.2 AA 自动化扫描。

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