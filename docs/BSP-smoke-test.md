# 部分 BSP 冒烟验证

执行 `ESP32-S31-Function-CoreBoard-1`（`ESP-IDF v6.1.1`）的 BSP 冒烟验证，核心目的是在正式编写组件业务代码前，把底层硬件驱动（RGMII 与 Wi-Fi 射频切换）、外部 PSRAM 内存分配及加密 NVS 的隐患暴露出来。

建议按以下 **4 个步骤**搭建独立冒烟工程并执行验证：

---

## 一、 搭建冒烟工程与 `sdkconfig` 基线配置

创建一个最小化的 ESP-IDF 工程（如 `bsp_smoke_test`），设定目标芯片为 `esp32s31`（模组为 ESP32-S31-WROOM-3，16 MB Flash / 16 MB PSRAM）：

```bash
idf.py set-target esp32s31
idf.py menuconfig

```

### 1. 启用 16 MB PSRAM 与 mbedTLS 外部内存分配

规范要求大尺寸 TLS 缓冲区与密码 KDF 工作区必须优先从外部 PSRAM 分配，避免挤占内部 SRAM 导致 Wi-Fi/DMA 异常。在 `sdkconfig.defaults` 中固化以下配置：

```ini
# 启用 PSRAM
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y          # 依据 WROOM-3 模组实际接口选择 Octal/Quad
CONFIG_SPIRAM_BOOT_INIT=y

# 强制 mbedTLS 握手与加解密缓冲区分配至外部 PSRAM
CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y

```

(注：对于组件自建的 PBKDF2 工作区（及远期预留的 KDF 工作区），在 C 代码中显式使用 `heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` 分配。)

### 2. 配置 Encrypted NVS（加密存储）

规范要求生产部署启用 `CONFIG_NVS_ENCRYPTION` 并通过 `nvs_flash_secure_init()` 初始化，以保护轮换后的设备私钥与 KDF 凭据：

```ini
CONFIG_NVS_ENCRYPTION=y
# 开发阶段可使用基于 HMAC 的 NVS 密钥保护方案，无需烧录外部 Flash 加密 eFuse 即可验证加密 NVS 流程
CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y

```

同时在自定义分区表 `partitions.csv` 中添加 `nvs_key` 分区：

```csv
# Name,   Type, SubType, Offset,  Size, Flags
nvs,      data, nvs,     ,        0x6000,
nvs_key,  data, nvs_keys,,        0x1000, encrypted
phy_init, data, phy,     ,        0x1000,
factory,  app,  factory, ,        2M,

```

### 3. 启用 RGMII Ethernet 与 Wi-Fi 共存编译选项

```ini
CONFIG_ETH_USE_ESP32_EMAC=y
CONFIG_ESP_WIFI_ENABLED=y

```

---

## 二、 编写 4 项核心冒烟测试用例

在 `main/` 中编写自动化测试任务（可基于 Unity 框架），依次执行以下 4 项验证：

### 用例 1：PSRAM 分配与内部 SRAM 水位基线验证

* **测试动作**：

1. 启动后记录初始空闲内存：`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 与 `heap_caps_get_free_size(MALLOC_CAP_SPIRAM)`。
2. 初始化 5 路并行的 `mbedtls_ssl_context`（模拟 `5+5` 并发模型中的 5 路完整非对称 TLS 握手突发），同时分配 2 路 KDF 工作区（模拟 `max_concurrent_password_verifications = 2`）。

* **通过标准**：
* 内部 SRAM（`MALLOC_CAP_INTERNAL`）下降幅度极小（TLS 握手缓冲与 KDF 工作区均成功落入 PSRAM）；

* 释放所有上下文后，内部 SRAM 与 PSRAM 均 100% 回归初始水位，无内存泄漏。

### 用例 2：Encrypted NVS 加密初始化与掉电一致性验证

* **测试动作**：

1. 调用 `nvs_flash_secure_init()` 初始化默认 NVS 分区；

2. 在自定义命名空间（模拟 `tls.storage_namespace`） 中写入一段模拟的 ECC P-256 私钥 PEM 与带版本头的 KDF 哈希记录，调用 `nvs_commit()`；

3. 触发软件重启（`esp_restart()`）及物理断电重启，重新初始化并读取核对字节一致性；
4. 调用 `nvs_erase_namespace()` 模拟恢复出厂擦除，确认敏感数据彻底清除。

* **通过标准**：
* 冷启动/热启动后加解密读写正常；若故意擦除 `nvs_key` 分区，`nvs_flash_secure_init()` 能正确返回错误码而非读取出乱码。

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
* 调用 `esp_netif_create_default_wifi_ap()` 创建独立隔离 AP 接口，配置静态 IP `192.168.4.1/24` 并启动 DHCP Server 与强密码 WPA2-PSK SoftAP；
* 手机/PC 连接该 SoftAP 并请求一次测试 HTTP 页面；
* 停止 Wi-Fi AP 并调用 `esp_netif_destroy()` 销毁该接口，确保绝不影响已有的 Ethernet `esp_netif` 与默认事件循环。

1. **模拟 External Wi-Fi STA 与恢复 SoftAP 互斥切换（20 次循环）**：

* 宿主 STA 连接路由器并获取 IP $\rightarrow$ 停止并销毁宿主 STA `esp_netif` $\rightarrow$ 创建并启动隔离 SoftAP (`192.168.4.1/24`) $\rightarrow$ 销毁隔离 SoftAP $\rightarrow$ 重建宿主 STA 并重连路由器。

* **通过标准**：
* 20 次循环切换无任何 `ESP_ERR_WIFI_STATE`、`esp_netif` 键名冲突或 Watchdog 复位；
* 每次销毁恢复 AP 后，内部 SRAM 自由内存水位保持平稳（允许波动 `< 512 B`），且 RGMII Ethernet 通信全程不中断。

---

## 三、 登记实测证据至支持矩阵

冒烟测试全部通过后，立即将以下硬件与底层参数实测值回填至 `06-qa-and-support-matrix.md` 第 1 节表格中，正式解除后续组件开发的硬件前置风险：

1. **精确基线信息**：`ESP-IDF v6.1.1` 的精确 Git Commit Hash、`esp32s31` 芯片修订版（Chip Rev）及开发板硬件版本；

2. **RGMII 与天线实测配置**：板载 RGMII PHY 具体芯片型号、复位 GPIO 编号，以及板载 Wi-Fi 恢复天线在屏蔽箱/桌面环境下的实际连通性；

3. **内存安全水位基线**：开启 PSRAM 与 Encrypted NVS 后的初始空闲内部 SRAM 字节数，作为后续配置 34 项 `limits` 生产阈值的基准依据。
