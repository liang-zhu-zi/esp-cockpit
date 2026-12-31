# ESP-Cockpit 首版产品需求基线（v1.0 MVP）

> **文档状态**：需求基线（规范性产品范围、质量要求与验收门槛；不代表功能已实现或已通过验证）。  
> **v1.1.x 扩展说明**：本文记录首版（v1.0）MVP 范围基线；`v1.1.x` 已在此基础上完成多 Endpoint 双键寻址、`11` 种数据类型（含受限 `struct`/`array`/`raw`）及 `38` 项 `limits` 扩展，最新契约以 `02-spec-c-api.md`、`03-spec-wire-protocol.md` 与 `04-spec-webui.md` 为准。
> **文档定位**：本文档定义 ESP-Cockpit 首版（v1.0）的**产品边界、非目标（Non-Goals）、安全信任责任划分与整体验收门槛**。为保持单一事实来源（SSOT），具体协议报文、C API 签名及前端渲染细则不再在本文重复展开，请直接查阅以下对应规范：
> - 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> - 嵌入式 C 集成规范：[02-spec-c-api.md](./02-spec-c-api.md)
> - 线协议与错误码契约：[03-spec-wire-protocol.md](./03-spec-wire-protocol.md)
> - 通用 WebUI 渲染与打包规范：[04-spec-webui.md](./04-spec-webui.md)
> - 远期与可选插件规范（OTA / 托管配网等）：[05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md)
> - 实测数据与支持矩阵：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

---

## 1. 产品定位与首版硬件范围

### 1.1 产品定位

ESP-Cockpit 是一个独立、低耦合、可裁剪的 ESP-IDF 组件，用于为乐鑫 SoC 设备快速构建本地 Web Portal。组件提供通用 WebUI、基于 JSON-RPC 2.0 的控制与订阅机制及内建安全核心；具体设备业务逻辑、硬件控制及应用参数持久化由宿主应用（Application）通过注册接口接入。

### 1.2 首版唯一支持硬件与软件基线

首版目标范围严格收敛于以下单一硬件平台与软件环境，不得将其验证结果外推至其他芯片变体、板卡或外部网络控制器：

| 维度 | 首版限定配置 | 边界与排除项 |
| :--- | :--- | :--- |
| **软件框架** | **ESP-IDF v6.1.1** | 不承诺跨 ESP-IDF 主/次版本或不同工具链的二进制 ABI 兼容。 |
| **目标芯片与模组** | **`esp32s31`**（ESP32-S31-WROOM-3，16 MB Flash / 16 MB PSRAM） | 同系列其他未测试 SoC 变体默认不支持。 |
| **开发板卡** | **ESP32-S31-Function-CoreBoard-1** | 依赖板卡实际硬件版本与实测登记。 |
| **首版网络接口** | 1. 板载 **Wi-Fi 6**<br>2. 板载 **RGMII Ethernet PHY / RJ45**（须保留板载 Wi-Fi 射频及天线以支持隔离 SoftAP 身份恢复） | **明确排除**：SPI Ethernet 等外部以太网控制器、外接 Wi-Fi 协处理器、RMII/MII 板卡。 |

> **支持声明原则**：目标范围已确认不等于生产支持。Wi-Fi 与 Ethernet 两条配置必须在 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md) 登记完整的实测证据后，方可对外宣称受支持。

---

## 2. 首版交付范围与非目标（Non-Goals）

### 2.1 首版交付物清单

1. **ESP-Cockpit 核心组件库**：
   - 支持 **外部网络模式（External Network Mode）** 的生命周期控制器（首版默认运行模式）。
   - HTTPS / WSS 服务端与静态资源托管引擎（支持组件默认前端、应用编译期替换前端、以及 Flash 文件系统签名 Gzip 单页前端的动态更新与回退）。
   - 受 Matter 交互模型启发的混合 JSON-RPC 2.0 分发器（通用 `Read` / `Write` / `Invoke` / `Subscribe` + 专用应用 `Method` + 设备级长操作 `Operation`）。
   - **首版安全核心**：单管理员本地认证、有界并发会话、CSRF/Origin 防护、KDF 密码存储与防爆破限速、设备本地私钥/CSR 生成与证书原子轮换、物理触发的 10 分钟初始化窗口与受限本地身份恢复通道、以及有界本地安全审计日志。
2. **通用 WebUI 前端资源包**：内置首次物理初始化引导、管理员登录/改密、基于设备能力发现与受限标量 Schema 的自动控制面板、设备证书状态与离线 CSR 轮换界面，以及安全审计日志查看器；满足离线多语言（英文基线）与 WCAG 2.2 AA 无障碍标准。
3. **端到端示例工程（Reference Example）**：基于外部网络模式，演示完整生命周期启停、通过 JSON-RPC 2.0 读取设备状态、修改并由示例应用持久化配置项，以及完整的加载/成功/冲突/失败交互闭环。

### 2.2 首版明确排除项（Non-Goals）

为确保首版快速收敛并高质量交付，以下能力**不纳入**首版交付与发布门禁（其设计约束归档于 [05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md)）：

- **开箱即用网络配网（Wi-Fi Provisioning / SoftAP 引导 / Captive Portal）**：首版默认由宿主应用负责联网并通知组件网络就绪；组件内置的托管 Wi-Fi 插件留待后续版本启用。
- **HTTP OTA 固件升级与通用大文件流插件**：首版不实现固件上传/分区切换/回滚插件及通用文件导入导出端点（仅保留设备安全核心专用的小型 CSR/证书文件交换）。
- **其他可选业务插件**：系统日志查看器、芯片/任务运行信息面板、网络参数配置器（静态 IP/DNS/mDNS）、业务协议适配器（MQTT / Modbus / BACnet）及通用 NVS 持久化辅助模块。
- **通信协议排除项**：不支持 JSON-RPC Batch 数组、不支持 Server-Sent Events（SSE）、不支持云端中继/公网穿透代理、不支持多用户/RBAC 角色体系、不支持 Webhook 任意 URL 回调。

---

## 3. 核心功能需求

| 编号 | 需求域 | 核心业务要求 | 权威规范引用 |
| :--- | :--- | :--- | :--- |
| **FUNC-01** | **前后端解耦与资源覆盖** | 组件默认内嵌基础 WebUI；宿主应用可在编译期替换为自定义默认前端，亦可在运行时通过 Flash 文件系统更新单文件 Gzip 资源包（须通过数字签名、防回滚与完整性校验，失败时自动安全回退）。 | [04-spec-webui.md §1](./04-spec-webui.md) |
| **FUNC-02** | **设备能力与 Schema 发现** | 客户端连接后先获取实例实际启用的方法、能力清单、Cluster 版本及资源硬上限（`limits`），再按需分页加载受限标量 Schema 渲染界面；未编译或未启用的入口自动隐藏。 | [03-spec-wire-protocol.md §3](./03-spec-wire-protocol.md) |
| **FUNC-03** | **通用状态读写与并发控制** | 支持多路径批量 `Read` 与 `Write`（允许部分成功）；通过不透明运行时路径版本号（`version`）实现乐观锁并发冲突检测（`-32003`），冲突时保留用户草稿由人工裁决，禁止静默覆盖。 | [03-spec-wire-protocol.md §3](./03-spec-wire-protocol.md)<br>[04-spec-webui.md §4](./04-spec-webui.md) |
| **FUNC-04** | **命令调用与长操作追踪** | 支持同步 `Invoke` 命令及跨异步周期的设备级 `Operation`（`queued` / `running` / `succeeded` / `failed`）；支持与通用路径正交的应用命名空间专用 RPC 方法。 | [02-spec-c-api.md §1（Operation API）](./02-spec-c-api.md)<br>[03-spec-wire-protocol.md §3](./03-spec-wire-protocol.md) |
| **FUNC-05** | **实时状态订阅** | 基于 WebSocket 提供单连接生命周期的状态订阅；支持有界背压与按路径合并更新（只推最新状态，不承诺逐条事件日志），断线后由客户端重新订阅获取最新快照。 | [03-spec-wire-protocol.md §3](./03-spec-wire-protocol.md) |
| **FUNC-06** | **应用持久化解耦** | 组件**不自动**将通用 Schema 属性写入 NVS；`Write` 成功仅代表应用内存态接受，同步落盘或延迟落盘状态（`Applied`/`Pending`/`Persisted`/`Failed`）由应用自行管理并通过 Schema 暴露。 | [02-spec-c-api.md §2](./02-spec-c-api.md) |
| **FUNC-07** | **网络与系统资源边界** | 严格遵循“单一资源所有者”原则：外部网络模式下绝不修改应用管理的网络接口、IP 或共享全局事件循环；进程内实行单托管实例与单活动 Web 服务配额保护。 | [02-spec-c-api.md §2](./02-spec-c-api.md) |

---

## 4. 质量与性能基线

### 4.1 并发连接与负载验收基准（5+5 模型）

首版 Wi-Fi 与 Ethernet 两条硬件配置**必须分别**在启用完整 HTTPS/WSS 与认证策略的条件下通过以下基准测试：

1. **突发 HTTP 并发**：5 个客户端同时发起短 HTTP 请求，验证服务端无崩溃、无死锁、有序排队或按 `limits` 明确拒绝（`busy` / `429` / `503`）。
2. **持续 HTTP 负载（30 分钟）**：5 个客户端各以约 `1 RPS`（总计约 `5 RPS`，允许 TLS Session Resumption）持续发起标准 `esp_cockpit.read` 请求（4 个标量属性，响应约 `256–512 B`），持续 30 分钟。
3. **持续 WebSocket 长连接（30 分钟）**：5 个 WebSocket 客户端同时保持连接 30 分钟，每客户端以约 `1 notification/s` 接收标准 `esp_cockpit.subscription.report`（2 个路径更新，单帧约 `192–384 B`），期间不得发生非预期断连。
4. **完整 TLS 握手突发**：独立验证 5 路并发完整非对称 TLS 握手，记录峰值 RAM/PSRAM 占用与握手延迟。
5. **背压与慢客户端断连混合压测**：在 5 路 WebSocket 持续订阅推送期间，模拟其中 1 路慢速消费端停止读取 TCP 接收窗口以触发 `maxPendingNotificationBytesPerConnection` 背压上限，同时并发发起 2 路登录 KDF 请求与断线重连；验证慢连接被精准关闭且无内存泄漏，其余 4 路订阅不受影响。

> **门槛确定原则**：不预设未经实测的跨芯片硬编码数值。p95/p99 延迟上限、最低空闲 RAM/PSRAM 安全余量及 `limits` 结构体各字段生产默认值，须基于上述实机基线测量后登记至 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)。

### 4.2 可访问性与国际化

- **离线多语言（i18n）**：英文（`en`）为强制内置基线语言，随固件离线打包，严禁联网请求翻译或 CDN 资源。
- **无障碍标准（WCAG 2.2 AA）**：核心管理与表单流程须通过键盘全导航、可见焦点、标签/错误关联、颜色对比度（`>= 4.5:1`）及自动化 axe-core 扫描（`wcag2a`/`wcag2aa`/`wcag21a`/`wcag21aa`/`wcag22aa`）；主流屏幕阅读器手动实测因不具备测试条件在 v1.0 中取消。

---

## 5. 安全性与信任责任边界

### 5.1 核心安全控制红线

1. **强制加密传输，严禁静默降级**：常规管理面（静态页、HTTP RPC、WebSocket）仅通过 **HTTPS / WSS** 提供服务。TLS 初始化失败或证书过期时必须明确拒绝服务，绝不降级为明文 HTTP。（物理触发的隔离强密码 WPA2-PSK SoftAP 恢复通道 `http://192.168.4.1` 仅挂载 CSR/证书交换页面、完全卸载 `/rpc` 与 `/rpc/ws`，不属于常规管理面明文降级。）
2. **单管理员与物理信任建立**：
   - 设备无用户名、无访客或 RBAC 角色，仅设单一本地管理员；出厂无共享默认密码。
   - 首次初始化必须经**物理按键触发**开启限时 **10 分钟**初始化窗口，窗口内仅允许首个客户端原子完成初始化，成功或超时立即关闭。
3. **会话与 Web 防护**：
   - 浏览器会话使用 `Secure; HttpOnly; SameSite=Strict` Cookie（仅存易失 RAM，重启全失效；受 `limits.maxSessions` 有界限制，满载时按 LRU 淘汰最旧会话；空闲 30 分钟 / 绝对 24 小时过期；后台心跳与轮询不续期，会话失效或被淘汰时主动以 `4401` 断开关联 WSS 连接）。
   - 密码须经规范化校验（12–128 字节 ASCII + 基于 Kconfig 可配置的内嵌固定规模、许可证清晰词表的离线弱密码拒绝列表）与基于 mbedTLS 的 **PBKDF2-HMAC-SHA-256**（迭代次数经 `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` 配置且下限 $\ge 100,000$，凭据记录版本头为远期 Argon2id 预留算法 ID）加盐存储；KDF 执行前实施限速与全局并发排队上限。
   - HTTP `POST /rpc`（含只读与公开认证方法）及 WSS `/rpc/ws` 握手强制携带并精确校验 `Origin`（严格匹配 `https://<device_hostname>[:<https_port>]`，缺失或不匹配返回 `403`）；状态变更 HTTP `POST /rpc` 另强制校验 `X-CSRF-Token`；实施严格 CSP（基于构建期脚本/样式 SHA-256 哈希白名单，无对应内联标签时输出 `'none'`，禁止未签名内联脚本与第三方 CDN），所有 API 响应设置 `Cache-Control: no-store`（静态单页前端资源使用 `Cache-Control: no-cache` 配合 `ETag`）。
4. **设备本地身份与离线 15 年生命周期支持**：
   - 设备本地生成唯一 ECDSA NIST P-256 私钥（永不导出；未消费的待轮换 `pending_key` 持久化于 Encrypted NVS）与 SHA-256 PKCS#10 CSR；导入签发证书时依据 `ca_bundle_pem` 严格校验信任链、SAN 主机名（`esp-<factory-id>.local`）、TLS Server Auth EKU、公钥匹配及 `not_after > not_before`（`trusted_utc=false` 时跳过当前时钟比对；设备端不硬性拦截叶证书总有效期上限——浏览器对用户安装私有根的硬上限为 Apple 825 天，厂商推荐策略为 $\le 398$ 天），失败回滚保留原证书；`READY` 态导入成功后短暂重载 HTTPS/WSS 监听上下文使新证书即时生效并保留活动 RAM 会话。
   - 常规 HTTPS 不可用时，支持**物理按键触发**开启受设备独立高熵密码保护的限时隔离 SoftAP 恢复通道（仅挂载 CSR 导出与证书导入端点，不暴露常规 RPC）。
   - 执行本地恢复出厂设置时，组件清除自身管理的管理员凭据、活动会话（以 `4401` 断开关联 WSS）、审计历史、未消费 `pending_key` 与托管 Wi-Fi 凭据，但**保留当前活动设备证书/私钥与稳定主机名**；宿主应用自身的业务持久化数据由应用在收到 `ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED` 事件后自行清理。
5. **有界安全审计**：设备本地持久化有界安全事件日志（不记录明文凭据、Token 或客户端 IP），时钟未校准时明确标记 `time_valid=false`。

### 5.2 责任划分：组件维护者 vs 产品厂商 / 制造方

本组件提供通用加密与状态机机制，**不内置云端依赖或 CA 运营系统**。双方责任边界严格划分如下：

| 职责域 | ESP-Cockpit 组件维护者责任（首版交付） | 产品厂商 / 制造方责任（产品试产与运营） |
| :--- | :--- | :--- |
| **PKI 与根信任** | 提供本地私钥/CSR 生成、证书链/SAN/有效期校验与原子切换 API；提供可信时间状态注入接口。 | 运营专用根 CA 与中间 CA；发布厂商 HTTPS 根证书与安装指引；制定证书有效期（须满足私有根浏览器硬上限 $\le 825$ 天，推荐策略 $\le 398$ 天）与 15 年离线续期运营策略。 |
| **产线制造与库存周转** | 支持应用注入出厂初始证书/私钥与固定 `device_hostname`。 | 分配全局唯一 `factory-id`；产线启用 Flash/NVS 加密以保护持久化的设备私钥、KDF 凭据与设备专属恢复 AP 密钥，触发生成 CSR 并完成签发绑定；印制设备专属地址二维码、包装指南二维码及根证书指纹标签；管控渠道库存周期或为库存超过所选出厂叶证书有效期的滞销设备提供激活恢复指引。 |
| **按键 UX 与身份恢复** | 提供物理触发的初始化窗口、隔离 SoftAP 本地恢复通道（基于应用传入的设备独立 `recovery_ap_password` 接入，仅做本地 CSR/证书文件交换，组件不收集远程恢复码）及本地恢复出厂抽象 API。 | 定义单/多物理按键触发时序（防误触区分初始化、恢复窗口与恢复出厂）；运营远程恢复门户、一次性高熵恢复码与原购买账户/订单双重核验（通过核验后在云端下发新签发证书，并按产品选型通过机身铭牌、带屏显示或账户记录向用户提供对应设备的 `recovery_ap_password`）；提供授权维修点 / RMA 及设备报废/二手流转时的密钥销毁流程。 |
| **合规与认证** | 提供符合现代安全基线的 TLS / KDF / 会话防护实现。 | 依据目标销售地区与产品形态，完成 RED / EN 18031-1 等适用法规的正式合规评估与认证签署。 |

---

## 6. 首版发布门禁（Release Gate）

开发按两步推进：首先完成 **BSP 冒烟验证 + 组件工程骨架**（锁定 ESP-IDF v6.1.1 精确 commit、板卡 Rev、RGMII PHY 型号，验证 `esp_cockpit.h` 桩可编译）及内部设计文档（[07-internal-design.md](./07-internal-design.md)）冻结；随后进入全面功能编码与以下发布门禁验收。

只有在以下全部条件满足并归档至 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md) 后，ESP-Cockpit v1.0 方可对外发布并声明生产支持：

1. **构建、单元测试与 BSP 冒烟门禁**：在 ESP-IDF v6.1.1 下完成 `esp32s31` 构建；通过 Unity / CMock 单元测试及开启白盒故障注入桩（Fault Injection Hooks）的并发边界测试；在 `ESP32-S31-Function-CoreBoard-1` 上完成板载 Wi-Fi 6、RGMII Ethernet PHY 驱动、Ethernet 模式下临时拉起隔离 SoftAP 恢复通道、PBKDF2 硬件加速耗时校准及 `esp_https_server` 5+5 Socket/异步 handler 冒烟验证。
2. **实机双接口性能与功能门禁**：在 `ESP32-S31-Function-CoreBoard-1` 的 **Wi-Fi** 与 **Ethernet** 两种配置上分别完成：
   - 核心 WebUI、JSON-RPC 读写/订阅/长操作、示例工程端到端验收；
   - 首版安全核心验收（初始化窗口、KDF 限速压测、CSR 签发导入回滚、可信时间边界、物理恢复通道、审计日志覆盖与恢复出厂）；
   - 正式 **5+5 并发与 30 分钟持续负载基线测试**（含背压慢客户端混合压测），并冻结公布两条配置的 `limits` 生产默认值。
3. **浏览器与无障碍门禁**：在具备测试条件的桌面与移动主流浏览器稳定版（Windows Edge、Windows Chrome、iOS Safari）上使用测试根证书完成零警告链验证与严格 CSP 兼容验证，并通过双配置实机 Chromium Playwright + axe-core WCAG 2.2 AA 自动化验收；macOS Safari/Chrome、Android Chrome 及手动屏幕阅读器实测因不具备测试条件在 v1.0 中取消（已同步记录于 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)）。
4. **文档一致性门禁**：仓库内所有规范文档链接有效，`esp_cockpit.h` 声明与 `limits` 字段表 100% 一致，未完成实测的配置均明确标注“未验收”。