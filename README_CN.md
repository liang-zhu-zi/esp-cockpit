# ESP-Cockpit

> **语言**：[English](./README.md) | 中文

一个独立、模块化的 ESP-IDF 组件，用于通过 HTTPS/WSS 之上的 JSON-RPC 2.0 在 Espressif SoC 上构建安全的本地 Web 管理门户。

> **当前状态**：**`v1.1.0` 已正式发布（规范 `02/03/04/07` 已晋升为正式冻结基准；已在 `esp32s31` Config-A Wi-Fi 与 Config-B Ethernet 上实机验证通过）**。本次升级将 Cluster 寻址拆分为显式的 `endpointId` + `clusterId`（支持可选 `endpointLabel` / `clusterLabel`），将数据模型扩展至 11 种类型（9 种标量：`boolean`、`integer` + `step`、`number` + `step`/`precision`、`int64`/`uint64` 十进制字符串 + `step`、`enum`、`string`、`bitmap`、`raw`，以及嵌套深度 `<= 2` 的受限 `struct` 和 `array`），公共 C API 由 30 个扩展为 **34** 个（新增 4 个 `esp_cockpit_arena_alloc_*()` 回调 arena 分配函数），`limits` 由 34 项扩展为 **38** 项（`maxRawBytes = 1024`、`maxStructFields = 16`、`maxArrayItems = 32`、`maxValueArenaBytes = 16384`）。自动化验证已通过 Host L1（**`17/17`**，ASan/UBSan，C17/C23/C++20/C++26，含 `test_datamodel_unit` 与全部 11 类型宏）、WebUI Vitest（**`18/18`**）、可复现的 `assets/webui_default.gz`（原始 `102,967 B` → Gzip **`32,338 B`**，含贴近保存栏的 `.save-notice`、内联 `.cmd-op-status` 与右下悬浮 `.ops-bar` 体验优化）、L3 TypeScript `tsc --noEmit`（零错误）、最小裁剪 `esp32s31` 构建（`0xeb7e0 B`，剩余 54%）、`compote component pack`（`475,384 B`，清单审计通过）+ 打包引用示例构建（`0x153f90 B`，剩余 34%）、双配置实机回归（**Config-A Wi-Fi STA 与 Config-B Ethernet**：9/9 E2E 含 `ch1/io` 6 类型读写与 Config-B `ch1_io_wss_push=5/5` 复合类型 WSS 推送、P0-1 边界校验、白盒 `FI-01..FI-05`、Playwright + axe-core L3 含 `Extended I/O` 交互编辑/保存/刷新及 UX 优化后 Config-B 回归 `playwright_l3_ux_config_b.log` 且 0 CSP/WCAG 2.2 AA 违规、以及带 mDNS `esp-demo.local` 的全特性 `examples/basic_external_network`）及 Config-B 30 分钟 `stress_5x5.py` + 3 轮 Test D（`overall_pass=true`，HTTP `9,002/0`，WSS `17,998` 消息，`0` 丢包/`seq_err`/致命错误/`ctrl queue full`，堆无泄漏）。证据归档位于 `docs/evidence/datamodel-upgrade-2026-12-31/`。双配置 1h 5+5 长稳与 Config-B 30 分钟空闲超时 WSS `4401` 验证承袭自 `v1.0.0` 归档基线。`v1.0.0` 浏览器人工验收覆盖 Windows Edge/Chrome 与 iOS Safari（**macOS Safari/Chrome、Android Chrome 与手动读屏实测因不具备测试条件已在 v1.0 取消**）。产品/量产签署仍由产品厂商依据 `docs/06-qa-and-support-matrix.md` 独立负责。

## 目标基线

- **ESP-IDF**：`v6.1.1`
- **SoC / 模组**：`esp32s31`（`ESP32-S31-WROOM-3`，16 MB Flash / 16 MB Octal PSRAM）
- **开发板**：`ESP32-S31-Function-CoreBoard-1`

## 仓库目录结构

- `include/esp_cockpit.h` — 公共 C API（`ESP_COCKPIT_API_MAJOR = 1`，34 个函数）
- `src/{core,transport,rpc,security,webui,sub}/` — 模块化组件实现
- `cmake/webui_embed.cmake` — 纯 CMake RFC 1952 Gzip `FEXTRA` 校验与嵌入辅助脚本
- `tools/pack_webui.py` — 单页 WebUI 打包与 ECDSA-SHA256 签名工具（无签名模式仅依赖标准库）
- `tools/gen_weak_passwords.py` — 离线 `ECWP` v1 弱密码黑名单生成工具（仅依赖标准库）
- `webui/` — 内置 Preact + TypeScript + Vite 单文件 WebUI 源码（ESP-IDF 固件构建不依赖 Node.js）
- `assets/` — 预构建 `webui_default.gz`、`webui_default.NOTICE`（Preact MIT）、Top 10k `weak_passwords_default.txt` 与 `weak_passwords_default.NOTICE`
- `examples/basic_external_network/` — 可运行 ESP-IDF 参考示例（默认 Config-B 以太网，可通过 Kconfig 切换至 Config-A Wi-Fi STA）
- `test_apps/bsp_smoke_test/` — ESP32-S31 BSP 冒烟测试工程与宿主机验证脚本
- `test_apps/cockpit_e2e_test/` — 组件级 E2E、边界与 5+5 压测工程（`e2e_verify.py`、`stress_5x5.py`、`idle_timeout_verify.py`）
- `test/include/esp_cockpit_test_fi.h` — 私有白盒故障注入头文件（仅测试构建使用）
- `test/host/` — Linux 宿主机测试（Unity、ASan/UBSan、FI 钩子、`gnu17`/`gnu23`/`gnu++20`/`gnu++26`、CMake 校验器、打包工具与 `ECWP` 生成器测试）
- `test/e2e_webui/` — Playwright + axe-core 实机浏览器 L3 测试套件
- `docs/` — 治理规则、PRD、v1.0 规范、内部设计、QA 支持矩阵与脱敏证据归档（入口：[docs/00-architecture-and-governance.md](docs/00-architecture-and-governance.md)）

## 安装

在组件的 `idf_component.yml` 中添加 `esp-cockpit`。无需注册表命名空间即可直接通过 Git 引用：

```yaml
dependencies:
  esp-cockpit:
    git: "https://github.com/liang-zhu-zi/esp-cockpit.git"
    version: "v1.1.0"
```

从 ESP Component Registry 引用时，请填写发布命名空间前缀（`<namespace>/esp-cockpit`）：

```yaml
dependencies:
  <namespace>/esp-cockpit:
    version: "^1.1.0"
```

### 必需的上游 `sdkconfig` 选项

ESP-Cockpit 会在 CMake 配置阶段检查以下前提选项：

- `CONFIG_ESP_HTTPS_SERVER_ENABLE=y`
- `CONFIG_HTTPD_WS_SUPPORT=y`
- `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`
- `CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y`
- `CONFIG_LWIP_MAX_SOCKETS >= 20`
- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`（使用 PSRAM 时强烈推荐）
- `CONFIG_NVS_ENCRYPTION=y`（保护静态设备私钥与管理员 KDF 凭据，强烈推荐）

### 最小 C 集成示例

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

包含回调、持久化与串口命令的完整可运行示例见 [examples/basic_external_network/README_CN.md](examples/basic_external_network/README_CN.md)。

## 快速开始（Host 单元测试）

```bash
cmake -S test/host -B build-host -DESP_COCKPIT_HOST_SANITIZERS=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

## 快速开始（参考示例）

`examples/basic_external_network` 在 `ESP32-S31-Function-CoreBoard-1` 上默认使用 **Config-B（RGMII Ethernet `YT8531`）**。示例内置的 CA 与叶证书（`esp-demo.local`）**仅限开发测试使用**，严禁复用于生产环境。

> **eFuse 烧录警告**：`examples/basic_external_network/sdkconfig.defaults` 启用了 HMAC 加密 NVS（`CONFIG_NVS_SEC_HMAC_EFUSE_KEY_ID=3`）。按默认配置烧录并首次启动会**永久烧录芯片的 eFuse `BLOCK_KEY3`**。如不想烧录 eFuse，请先阅读 [examples/basic_external_network/README_CN.md](examples/basic_external_network/README_CN.md)。

```bash
cd examples/basic_external_network
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

如需以 **Config-A（Wi-Fi STA）** 模式运行，请通过 `idf.py menuconfig`（或临时的未跟踪 `sdkconfig.defaults` 覆盖文件）启用 `CONFIG_EXAMPLE_NET_WIFI_STA` 并配置 `CONFIG_EXAMPLE_WIFI_SSID` / `CONFIG_EXAMPLE_WIFI_PASSWORD`。CA 导入、`esp-demo.local` 访问与 `INIT_OPEN` 串口命令说明见 [examples/basic_external_network/README_CN.md](examples/basic_external_network/README_CN.md)。

## 构建与签名 WebUI

固件构建直接使用预构建的 `assets/webui_default.gz`，无需 Node.js。修改 `webui/` 后按以下命令重新构建与打包：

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

对通过 `esp_cockpit_frontend_install_*()` 安装的 Flash FS 更新包进行签名时，传入 `--key <p256-private-key.pem>`（需要 `cryptography`）。可使用 `gzip -t <bundle.gz>` 验证标准工具兼容性。

## 关键 Kconfig 选项

| 选项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT` | `y` | 设备 ECDSA P-256 CSR 导出、证书导入与 TLS 热重载 |
| `CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT` | `y` | 持久化环形缓冲区安全审计日志（`audit.list` / `esp_cockpit_audit_read`） |
| `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY` | `64` | 加密 NVS 中保留的审计记录条数 |
| `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP` | `y` | 隔离的 80 端口 SoftAP（`192.168.4.1`）本地身份恢复通道 |
| `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` | `100000` | 管理员密码哈希的 PBKDF2-HMAC-SHA-256 迭代次数 |
| `CONFIG_ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI` | `n` | 使用自定义 `FEXTRA` 资源包覆盖 `assets/webui_default.gz` |
| `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH` | `""` | 启用 `CUSTOM_EMBEDDED_WEBUI=y` 时的自定义 `FEXTRA` WebUI 资源包路径 |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH` | `""` | 自定义弱密码黑名单路径（默认 `assets/weak_passwords_default.txt`） |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES` | `10000` | 编译进 `ECWP` v1 黑名单表的最大条目数 |
| `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` | `n` | 仅限测试的白盒 FI 钩子（生产与示例构建严禁开启） |

## 许可证

请参阅 [LICENSE](LICENSE)。
