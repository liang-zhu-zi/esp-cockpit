# ESP-Cockpit 内部并发模型与模块设计

> **文档状态**：内部设计（骨架阶段草案，全面编码前冻结）。
>
> **文档定位**：本文档定义 ESP-Cockpit 组件内部的目录拆分、模块职责、FreeRTOS 任务与队列并发模型、`esp_https_server` 异步请求处理、JSON 严格词法解析选型及内部内存预算约束。本文档**不替代**外部规范（RC），也不构成对外兼容契约；所有外部接口、线协议及资源上限语义分别以 [02-spec-c-api.md](./02-spec-c-api.md)、[03-spec-wire-protocol.md](./03-spec-wire-protocol.md) 与 [04-spec-webui.md](./04-spec-webui.md) 为准。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 嵌入式 C 集成规范：[02-spec-c-api.md](./02-spec-c-api.md)
> * 实测支持矩阵与 BSP 冒烟：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

---

## 1. 文档定位与阶段推进门禁

项目采用分阶段推进，在进入全面功能编码前必须先后完成以下两项前置工作：

1. **BSP 冒烟与基线锁定**：在已就位的 `ESP32-S31-Function-CoreBoard-1` 上按 [BSP-smoke-test.md](./BSP-smoke-test.md) 完成 16 MB PSRAM、Encrypted NVS、RGMII Ethernet 与隔离 SoftAP 切换冒烟，并将 `ESP-IDF v6.1.1` 精确 commit/tag、芯片与板卡 Rev、RGMII PHY 型号回填至 [06-qa-and-support-matrix.md §1](./06-qa-and-support-matrix.md)。
2. **组件工程骨架与内部设计冻结**：建立组件目录、根目录 `CMakeLists.txt`、`Kconfig`、`idf_component.yml`、CI 流水线及可编译通过的 `esp_cockpit.h` 桩实现；在骨架验证通过后，将本文档第 4 节待定稿选型全部冻结并完成一轮文档收口，再启动全面功能编码。

---

## 2. 组件目录与内部模块划分

| 目录 / 文件 | 职责范围 | 关键内部约束 |
| :--- | :--- | :--- |
| `CMakeLists.txt` | 组件构建脚本、依赖声明与上游开关校验 | `idf_component_register()` 最小化 `REQUIRES esp_common`，按需声明 `PRIV_REQUIRES`（`esp_https_server`、`esp_http_server`、`esp_netif`、`esp_event`、`nvs_flash`、`mbedtls`、`esp_timer`、`freertos` 与条件依赖 `esp_wifi`；`espressif/cjson` 与 `espressif/zlib` 由 `idf_component.yml` 声明并自动解析，保持纯逻辑模块可在 Linux Host 解耦编译）；配置期强制检查 `CONFIG_ESP_HTTPS_SERVER_ENABLE`、`CONFIG_HTTPD_WS_SUPPORT`、`CONFIG_LWIP_MAX_SOCKETS >= 20`；调用 `cmake/webui_embed.cmake` |
| `Kconfig` | 编译期功能裁剪与参数配置 | 严格对齐 `02-spec-c-api.md §6` 全部符号、类型与范围约束（Mbed TLS 4.x 相关选项待 BSP 冒烟核验后锁定） |
| `idf_component.yml` | ESP Component Registry 清单 | 声明 `idf: ">=6.1.1"` 并锁定 `espressif/cjson` 与 `espressif/zlib` 版本范围；通过 `files.exclude` 排除 `webui/node_modules/` 及前端构建中间产物（保留 `assets/webui_default.gz`） |
| `cmake/webui_embed.cmake` | 构建期前端校验与固定符号嵌入 | 纯 CMake `file(READ ... HEX)` 校验 Gzip 魔数与 `FEXTRA` 头（零 Node.js / 第三方 Python 依赖）；`CMAKE_CONFIGURE_DEPENDS` 追踪变更；拷贝至 `${CMAKE_CURRENT_BINARY_DIR}/webui_embedded.gz` 后嵌入为固定符号 `_binary_webui_embedded_gz_start/_end` |
| `assets/` | 预构建默认前端包与离线词表 | 存放 `webui_default.gz`（骨架期由 `tools/pack_webui.py` 无签名模式生成的最小合法占位包）及默认弱密码词表文件 |
| `tools/pack_webui.py` | WebUI 单文件 `FEXTRA` 打包与签名脚本 | 无私钥模式零第三方依赖；LF 换行归一化与严格 CSP 静态检查，详见 [FEXTRA-packaging-and-c-validation.md](./FEXTRA-packaging-and-c-validation.md) |
| `webui/` | 默认通用 WebUI 前端源码 | Preact + TypeScript + Vite 单文件源码工程；ESP-IDF 固件构建期绝不触发 Node.js |
| `include/esp_cockpit.h` | 公共 C API 与描述符声明 | 严格与 `02-spec-c-api.md §1` RC 规范契约一致；注释使用英文 |
| `src/core/` | 实例生命周期状态机、进程级配额保留、`maintenance_lock`、事件派发及 `esp_cockpit_get_security_status()` | 控制状态迁移与配额原子性；遵守“先放内部锁再调外部回调”锁层级 |
| `src/transport/` | `esp_https_server` / WSS 会话管理、异步 HTTP 挂起/恢复适配、本地身份恢复 SoftAP 与端口 80 恢复服务 | 单任务 `httpd` 事件循环零阻塞；设置 `httpd_config_t.max_open_sockets >= 12` 与 `CONFIG_LWIP_MAX_SOCKETS >= 20`（`esp_http_server` 内部固定占 3 个 socket）以容纳 5+5 并发及系统余量；外部网络单接口绑定及端口 80 恢复服务均**必须**经 `esp_netif_get_netif_impl_name()` 映射至 `httpd_config_t.if_name`（恢复服务严禁监听 `0.0.0.0` 并校验 `Host: 192.168.4.1`）；恢复窗口复用唯一活动 Web 服务配额槽位 |
| `src/rpc/` | JSON-RPC 2.0 信封校验、严格词法预检 + `cJSON` 容器解析与预分配序列化、方法路由分发、`Operation` 状态机与参数深拷贝队列 | 采用“轻量词法预扫描器 + ESP Component Registry 的 `espressif/cjson` 组件（于 `idf_component.yml` 锁定版本）”方案：预扫描器按对象嵌套层级比较**反转义后**的 UTF-8 键名拒绝重复键、显式拒绝字符串内嵌 `\u0000`、拒绝 `42.0`/`1e2` 作为 `integer` 并限制嵌套深度；`cJSON_ParseWithLengthOpts` 拒绝尾随非空白字节且不依赖会饱和截断的 `cJSON.valueint`；`cJSON_PrintPreallocated` 写入有界响应缓冲；64 位整数统一十进制字符串编解码；HTTP/WSS 通道白名单校验 |
| `src/security/` | 会话 RAM 表（LRU）、严格 `Origin`（缺失/不匹配返 `403`）/ `X-CSRF-Token` 恒定时间校验、PBKDF2-HMAC-SHA-256（mbedTLS）、弱密码拒绝表、ECDSA P-256 CSR/`pending_key` 持久化与原子切换、Encrypted NVS 环形审计 | KDF 在独立并发上下文执行且 `maxLoginDelayMs` 采用非阻塞时间戳冷却窗；Token 由 CSPRNG 生成（熵 >= 128 bit）；明文密码与私钥缓冲经 `mbedtls_platform_zeroize()` 即时清零；`generate_csr()` 与 `POST /recovery/csr` 纳入 `maintenance_lock`（后者幂等复用 `pending_key`）；大尺寸缓冲优先 PSRAM 分配；掉电一致性提交；`cert.import` 重载监听保留活动 RAM 会话（WSS Close Code `1012`） |
| `src/webui/` | `FEXTRA` Gzip 流式解析（`_stream`/`_file`/`_mem`）、ECDSA-SHA256 验签、`bundle_version` 安装期与运行期防回滚校验、Zip-Bomb 防护、`ETag`/`CSP`（全零摘要输出 `'none'`）组装及 `frontend_install_*` 原子替换 | 基于 ESP-IDF v6.1.1（Mbed TLS 4.0 / `psa/crypto.h`）实现流式 SHA-256 与 `SECP_R1` 精确曲线校验；流式解压显式依赖 `espressif/zlib`；所有流缓冲与 `zlib` 自定义 `zalloc`/`zfree` 优先从 PSRAM 堆分配（严禁在任务栈分配大缓冲）；校验不整包占内存并缓存已验签元数据，`GET /` 对 Flash FS 资源包按 4 KiB 分块流式发送；校验逻辑以 [FEXTRA-packaging-and-c-validation.md](./FEXTRA-packaging-and-c-validation.md) 为基线 |
| `src/sub/` | 订阅注册表、有界背压字节账本、脏标记与工作线程 1:1 交替刷新、序号合并与故障隔离（`FI-01` ~ `FI-03`） | 绝不在 `esp_cockpit_attribute_changed()` 调用线程执行回调或网络 I/O |
| `examples/`、`test/` | 端到端示例工程、Linux Host Unity + CMock 单元测试（`esp32s31` 暂不支持 QEMU）、`test_apps/` 实机 `pytest-embedded` 用例与白盒故障注入头文件 `esp_cockpit_test_fi.h`（仅 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y` 启用） | 生产构建严禁编译故障注入桩 |

---

## 3. 任务、队列与异步 HTTP/KDF 并发模型

### 3.1 `esp_http_server` 单任务瓶颈与异步化要求

ESP-IDF 原生 `esp_http_server` / `esp_https_server` 默认在**单一 server 任务**内串行轮询所有 TCP/TLS socket（包含 HTTP 请求与全部活跃 WSS 连接）。若在该任务中直接执行两类耗时操作——**PBKDF2-HMAC-SHA-256 密码校验**（$\ge 100,000$ 轮）或**同步等待应用回调工作线程结果**——将导致整个 `httpd` 主循环阻塞，不仅破坏 `max_concurrent_password_verifications = 2` 的并发能力，也会造成所有 WSS 订阅推送与 5+5 混合压测超时掉线。

因此组件内部采用**三类隔离执行上下文**，耗时 HTTP 请求均通过 ESP-IDF `httpd_req_async_handler_begin()` / `httpd_req_async_handler_complete()` 异步挂起与回包：

```text
[Client HTTPS / WSS]
         │
         ▼
┌──────────────────────────────────────────────────────────────────────────┐
│ Context A: httpd 单任务事件循环（非阻塞 I/O、TLS 收发、静态页、Origin/CSRF）│
├─────────────────────────────┬────────────────────────────────────────────┤
│ 鉴权 / KDF 类请求            │ 常规业务 RPC（HTTP 异步挂起 / WSS 直接投递） │
│ (initialize / login /       │                                            │
│  password.change)           │                                            │
└──────────────┬──────────────┴─────────────────────┬──────────────────────┘
               │ 预分发限速 + 信号量准入               │ 有界 FIFO 等待队列
               ▼ (失败直返 429)                      ▼ (满载/超时直返 -32006)
┌─────────────────────────────┐      ┌─────────────────────────────────────┐
│ Context B: KDF 并发工作上下文 │      │ Context C: 每实例唯一应用回调工作线程 │
│ (独立工作任务池 / Worker)     │      │ (1:1 交替调度 FIFO RPC 与脏属性刷新)  │
│ - 受 max_concurrent_... 限制 │      │ - 串行执行 read / write / invoke     │
│ - PBKDF2 工作区优先 PSRAM    │      │ - 绝不执行 KDF 或阻塞网络同步等待     │
└──────────────┬──────────────┘      └──────────────┬──────────────────────┘
               │ 完成后经异步回复/队列回传             │ 结果写回响应/WSS 发送队列
               └──────────────────────┬───────────────┘
                                      ▼
               [httpd_queue_work / httpd_ws_send_frame_async 回包]
```

### 3.2 核心并发与切换约束

1. **Context B（KDF 并发池）**：受 `limits.max_concurrent_password_verifications`（默认 `2`）与 `limits.max_queued_password_verifications`（默认 `4`）严格限制；超出排队准入上限或处于失败登录渐进冷却窗（`maxLoginDelayMs`）时，在 Context A 预分发层直接返回 HTTP `429`，**严禁在 Context B KDF Worker 内调用 `vTaskDelay()` 阻塞槽位**。KDF 临时缓冲优先从外部 PSRAM（`MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`）分配，使用后经 `mbedtls_platform_zeroize()` 清零。
2. **Context C（应用回调工作线程）**：遵循 `02-spec-c-api.md §4.1` 单工作线程与锁层级约定；工作线程在调用 `read`/`write`/`invoke` 前释放全部组件内部锁。对于 HTTP 挂起的异步请求，使用 `httpd_req_async_handler_begin()` 克隆请求句柄并在结果就绪后通过 `httpd_queue_work()` 回到 Context A 安全完成发送并调用 `httpd_req_async_handler_complete()`；对于 WSS 请求，通过 `httpd_ws_send_frame_async()` 回写结果或推送 `subscription.report`。
3. **本地身份恢复窗口配额切换与 Wi-Fi 驱动归属时序**：当从 `READY` 或 `WAITING_FOR_NETWORK` 调用 `esp_cockpit_open_identity_recovery_window()` 时，组件先原子切入 `PROVISIONING`，停止所有网卡（含 Ethernet 与 STA）上的常规 `esp_https_server` 监听实例，随后检查 Wi-Fi 驱动是否已初始化——若未初始化（如纯 Ethernet 配置 `Config-B`），由组件自行调用 `esp_wifi_init()` 并置位内部所有权标志；接着在同一活动 Web 服务配额槽位上拉起隔离 SoftAP（`"esp_cockpit_rec_ap"`，`192.168.4.1/24`）及端口 80 明文 `esp_http_server`，**必须**经 `esp_netif_get_netif_impl_name()` 将 `httpd_config_t.if_name` 显式绑定至 `"esp_cockpit_rec_ap"`（严禁监听 `0.0.0.0`）并强制校验 `Host: 192.168.4.1`，确保 `Config-B` 以太网 LAN 侧端口 80 不可达。窗口关闭或取消时，先销毁端口 80 服务与 SoftAP `esp_netif`、释放配额槽位，**仅当上述内部所有权标志为真时才执行 `esp_wifi_deinit()`**（否则保留既有的 Wi-Fi 驱动处于已停止状态交还宿主应用），最后统一返回 `WAITING_FOR_NETWORK` 重新评估网络就绪与证书身份状态。
4. **`esp_https_server` Socket 与 LwIP 容量约束**：由于 `esp_http_server` 内部固定占用 3 个 socket（1 个 listen + 2 个 `ctrl_fd`），为满足 5 路持续 WSS 连接 + 5 路突发 HTTPS 请求、`httpd` 内部控制/LRU 淘汰及 DHCP/SNTP/mDNS 系统余量，组件要求 `httpd_config_t.max_open_sockets >= 12` 且依赖 Kconfig `CONFIG_LWIP_MAX_SOCKETS >= 20`（`12 + 3 = 15`，留出至少 5 个系统 socket 余量；同时开启 `httpd_config_t.lru_purge_enable = true` 并在 BSP 冒烟验证其不误驱逐静默 WSS 长连接）。
5. **严格词法 JSON 预检 + `cJSON` 架构（已定稿）**：接收请求体（`<= maxRequestBytes`）后先执行单遍轻量词法预扫描：校验 UTF-8 与嵌套深度、按对象嵌套层级比较**反转义后**的 UTF-8 键名拒绝重复键（防止 Unicode 转义如 `pass\u0077ord` 绕过）、显式拒绝字符串内嵌 `\u0000` 及非法控制字节（防止 `cJSON` NUL 截断），并在 `cJSON_ParseWithLengthOpts()` 前记录数字 token 的原始词法属性（标记是否含 `.` 或 `e`/`E`）；随后由 `cJSON` 完成树构建（通过 `return_parse_end` 拒绝根对象后尾随非空白字节），按词法标记严格拒绝将 `42.0`、`1e2` 传入 `integer` 字段，且 `int32_t` 范围校验严禁使用会饱和钳位的 `cJSON.valueint`；响应阶段使用 `cJSON_PrintPreallocated()` 直接序列化至受 `maxResponseBytes` 约束的有界缓冲中。

---

## 4. 骨架阶段待定稿清单（全面编码前冻结）

以下内部选型中，第 1 项已完成架构拍板；第 2、3 项将在组件工程骨架与 BSP 冒烟阶段完成实测后冻结回填本节：

1. **严格词法 JSON 解析与序列化选型（已定稿）**：采用“轻量单遍词法预扫描器（整数词法标记、重复键拒绝、深度守护）+ ESP-IDF 内置 `cJSON` 容器与 `cJSON_PrintPreallocated` 有界序列化”方案（详见第 2、3.2 节）。
2. **PBKDF2 实机校准与弱密码表规格（待 BSP 冒烟数据）**：基于 `esp32s31`（启用 `CONFIG_MBEDTLS_HARDWARE_SHA=y`）实测单次耗时确定 `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` 生产默认值（满足单次延迟与 2 路并发抗爆破平衡）；选定许可证清晰（如 MIT/BSD/Apache-2.0 兼容）的离线 Top 10k 弱密码数据源及只读段紧凑编码格式（如排序哈希或前缀压缩表）。
3. **内部 SRAM 与 PSRAM 分模块内存预算表（待 BSP 冒烟数据）**：结合 BSP 冒烟记录的初始空闲内部 SRAM 水位与 5+5 并发目标（5 路并发 TLS 会话、2 路并发 KDF、FIFO 队列及订阅背压预算），确定各模块固定栈大小、PSRAM/SRAM 分配边界与 34 项 `limits` 推荐初始默认值。
