# ESP-Cockpit 文档治理规则与系统架构总览

> **文档状态**：治理规则与架构总览（仓库根入口文档）。
>
> **文档定位**：本文档是 ESP-Cockpit 仓库文档体系的唯一导航与治理规则说明，同时沉淀系统分层架构、职责边界及核心架构决策记录（ADR）。本文不替代具体产品需求、冻结接口规范或硬件实测记录；任何规范性契约均以对应权威文档为唯一事实来源（SSOT）。

## 0. 按角色快速导读矩阵

| 你的角色 | 必读规范文档 | 关注重点 |
| :--- | :--- | :--- |
| **嵌入式固件 / 宿主应用开发** | `02-spec-c-api.md` + `03-spec-wire-protocol.md` | `esp_cockpit.h` 接口、生命周期状态机、内存所有权、单工作线程回调与错误码映射。 |
| **Web 前端 / 构建工具开发** | `03-spec-wire-protocol.md` + `04-spec-webui.md` | JSON-RPC 方法契约、Cookie/CSRF 会话恢复、Schema 渲染、`-32003` 冲突合并与 `FEXTRA` 签名打包。 |
| **产品经理 / 安全与合规评估** | `01-prd-v1-scope.md` + `05-plugins-and-roadmap.md` | 首版（v1.0）交付边界、组件 vs 厂商 PKI/运营责任划分、远期 OTA 与托管配网插件约束。 |
| **QA 测试 / BSP 与发布负责人** | `01-prd-v1-scope.md` + `06-qa-and-support-matrix.md` | 5+5 并发压测基线、`limits` 实测阈值登记、浏览器信任矩阵（私有根 825 天硬上限 / 398 天推荐策略）与白盒故障注入桩。 |

## 1. 文档地图与治理规则

### 1.1 文档状态定义

文档状态仅描述其**规范效力**，绝不代表代码已实现或硬件已通过验收。实现与验收状态必须由实测证据和验收矩阵证明。

| 状态标签 | 规范效力 | 可否作为编码实现依据 | 变更与生效规则 |
| :--- | :--- | :--- | :--- |
| **治理与架构** | 定义仓库文档结构、冲突裁决规则与架构设计理由（ADR） | 仅用于理解边界与维护文档 | 随架构或文档结构调整同步更新 |
| **需求基线** | 对产品范围、非目标、安全责任与验收门槛作规范性约束 | 可以；不得据此宣称已实现 | 范围或门槛变更需产品与架构评审 |
| **候选冻结（RC）** | 规范性接口与协议契约已基本定型，待骨架验证与首个实现检验 | **必须** | 骨架与首个实现阶段允许不升主版本修订并须在文档末尾记录变更日志；通过 v1.0 发布门禁后正式晋升为“冻结规范” |
| **冻结规范** | 规范性接口与协议契约已冻结；兼容实现必须严格遵守 | **必须** | 破坏性变更须提升主版本号并记录迁移方案 |
| **扩展规范** | 非首版交付的可选插件（如 OTA、托管配网）设计约束 | 仅在启用对应插件时适用 | 晋升为首版或正式发布前须补齐矩阵验收 |
| **内部设计** | 定义组件内部模块划分、任务/队列并发模型、异步 HTTP/KDF 调度与内存预算 | 仅指导组件内部实现，不对外构成兼容契约 | 骨架阶段起草，全面编码前冻结 |
| **验收记录** | 登记特定硬件/网络/浏览器配置的实际测试结果与证据 | 仅用于判定已记录配置的验证状态 | 严禁预填推测值；无证据一律标记为未验收 |

### 1.2 仓库权威文档地图（核心文档体系）

| 文档路径 | 状态 | 目标读者 | 唯一权威范围（SSOT） |
| :--- | :--- | :--- | :--- |
| [**00-architecture-and-governance.md**](./00-architecture-and-governance.md) | 治理与架构 | 全体研发与审阅者 | 文档地图、状态定义、冲突裁决、系统分层图、职责边界与架构决策记录（ADR）。 |
| [**01-prd-v1-scope.md**](./01-prd-v1-scope.md) | 需求基线 | 产品、QA、硬件与合规 | 首版（v1.0）硬件范围、非目标（Non-Goals）、5+5 并发压测基准、信任责任划分与发布门槛。 |
| [**02-spec-c-api.md**](./02-spec-c-api.md) | 冻结规范（v1.0 / 组件 v1.1.x 正式基准） | 嵌入式 C / ESP-IDF 开发者 | 完整 `esp_cockpit.h` 声明、内存所有权矩阵、实例生命周期状态机、单工作线程调度及 C 错误码。 |
| [**03-spec-wire-protocol.md**](./03-spec-wire-protocol.md) | 冻结规范（v1.0 / 组件 v1.1.x 正式基准） | 前后端联调与客户端开发者 | HTTPS/WSS 端点映射、Cookie/CSRF 会话规则、全部 JSON-RPC 方法与通知、本地恢复端点、错误码总表与 `limits` 字典。 |
| [**04-spec-webui.md**](./04-spec-webui.md) | 冻结规范（v1.0 / 组件 v1.1.x 正式基准） | Web 前端与构建工具开发者 | WebUI 启动加载状态机、Schema 控件映射、`-32003` 版本冲突草稿合并、i18n/WCAG 2.2 AA 规则及单文件 Gzip `FEXTRA` 签名打包。 |
| [**05-plugins-and-roadmap.md**](./05-plugins-and-roadmap.md) | 扩展规范 | 插件开发者与远期规划 | 非首版交付的 HTTP OTA 两阶段安装/回滚、托管 Wi-Fi SoftAP 配网状态机、Captive Portal 边界及未来 NVS `persist_id` 辅助模块。 |
| [**06-qa-and-support-matrix.md**](./06-qa-and-support-matrix.md) | 验收记录 | 测试、集成与发布负责人 | 逐板卡/网络配置实测记录、`limits` 生产默认值、浏览器信任矩阵、产品信任签署表及白盒故障注入桩清单。 |
| [**07-internal-design.md**](./07-internal-design.md) | 内部设计（已冻结） | 组件核心开发者 | 组件目录/模块拆分、Context A/B/C/D 并发与锁全序、无死锁异步回包/KDF/热重载、TLS/NVS/PKI 细节、`ECWP` v1 字节序与完整 SRAM/PSRAM 预算（不构成外部兼容契约）。 |

**配套工程指南与参考实现（非对外规范契约）**：

| 文档路径 | 类型 | 目标读者 | 覆盖内容 |
| :--- | :--- | :--- | :--- |
| [**BSP-smoke-test.md**](./BSP-smoke-test.md) | 工程指南 | 嵌入式 / BSP 工程师 | `ESP32-S31-Function-CoreBoard-1`（ESP-IDF v6.1.1）PSRAM、加密 NVS、RGMII/SoftAP 切换、PBKDF2 耗时与 `httpd` 异步/socket 冒烟步骤。 |
| [**FEXTRA-packaging-and-c-validation.md**](./FEXTRA-packaging-and-c-validation.md) | 参考实现 | 前端构建与嵌入式工程师 | RFC 1952 `FEXTRA` 二进制布局、`pack_webui.py` 打包脚本及流式 C 端校验参考实现。 |

### 1.3 冲突裁决与变更规则

1. **按主题裁决冲突**：协议字段、错误码与传输行为以 `03-spec-wire-protocol.md` 为准；C 结构体、签名与内存生命周期以 `02-spec-c-api.md` 为准；前端交互与资源校验以 `04-spec-webui.md` 为准；产品范围与发布门禁以 `01-prd-v1-scope.md` 为准。ADR 说明与架构图示不得覆盖规范性契约。
2. **禁止跨文档复制规范细节**：其他文档引用协议方法、C API 或资源阈值时，仅作摘要说明并链接至对应权威文档，严禁维护第二份字段表或头文件副本。
3. **双轨独立版本演进**：
   * **线协议版本（`protocolVersion: {major, minor}`）**：删除/重命名方法或破坏既有语义须递增 `major`；向后兼容的新增方法、可选能力或响应字段递增 `minor`（客户端必须忽略未知响应字段）。
   * **公共 C API 版本（`ESP_COCKPIT_API_MAJOR`）**：在同一主版本内保持源码兼容；不承诺跨 ESP-IDF、工具链或构建配置的二进制 ABI 兼容。
4. **证据红线**：在 `06-qa-and-support-matrix.md` 登记可复核的实测数据与不可变证据归档前，任何候选配置均不得宣称为“生产支持（Supported）”。

## 2. 系统分层架构与职责边界

### 2.1 逻辑分层架构

```text
┌──────────────────────────────────────────────────────────────────────┐
│        Web 前端（默认 Preact+TS，支持任意自包含单页 HTML 替换）      │
│    加载优先级：Flash 文件系统签名 Gzip 包 > 应用编译内嵌 > 组件默认资源  │
└──────────────────────────────────┬───────────────────────────────────┘
                 ┌─────────────────┴────────────────────┐
                 │                                      │
     HTTPS POST /rpc + Static               WSS /rpc/ws (双向 + 通知)
     单条 JSON-RPC 请求/响应                 实时状态订阅与服务端推送
                 │                                      │
┌────────────────▼──────────────────────────────────────▼──────────────┐
│                 ESP-Cockpit 传输与安全核心（HTTPS/WSS）               │
├──────────────────┬──────────────────┬────────────────────────────────┤
│ 静态资源服务     │ 会话认证 / CSRF  │ JSON-RPC 2.0 校验与路由分发     │
│ (FEXTRA 验签)    │ 限速 / 审计日志  │ (受限物理恢复窗口隔离端点)       │
├──────────────────┴──────────────────┴────────────────┬───────────────┤
│          可选插件扩展槽（Kconfig 裁剪，首版仅提供扩展接口）             │
│          [Wi-Fi Manager]   [HTTP OTA 流]   [运行信息 / 日志]          │
└──────────────────────────────────────────────────────┼───────────────┘
                                                       │ 有界 FIFO 队列
                                                       │ (单工作线程串行)
┌──────────────────────────────────────────────────────▼───────────────┐
│              Param / State Registry（静态只读描述符注册表）            │
└──────────────────────────┬───────────────────────┬───────────────────┘
                           │                       │
                  ┌────────▼────────┐     ┌────────▼────────┐
                  │ 可选内置插件    │     │ 宿主设备应用    │
                  │ (启用时挂载)    │     │ 业务回调与持久化 │
                  └─────────────────┘     └─────────────────┘
```

### 2.2 核心三方职责边界

| 责任域 | ESP-Cockpit 组件（通用基础设施） | 宿主应用 / 平台集成层 | 产品厂商 / 制造商（运营与合规） |
| :--- | :--- | :--- | :--- |
| **全局基础设施** | 按实例注册/注销自身事件处理器；绝不销毁共享事件循环或 NVS。 | 初始化 `nvs_flash`、`esp_netif`、默认事件循环及板级硬件。 | — |
| **网络接入与 IP** | `EXTERNAL` 模式（首版默认）下仅观察就绪状态并监听指定网络接口（或全部接口）；不修改接口配置。 | 管理 Wi-Fi / RGMII Ethernet 驱动、连接状态机、DHCP/静态 IP 与 mDNS 发布。 | 提供外部网络接入方案或产品级配网体验。 |
| **业务数据与持久化** | 提供静态 Schema 注册表、类型/范围校验、单工作线程回调调度，以及 `expected_version` 透传与冲突错误码（`-32003`）映射。 | 实现 `read`/`write`/`invoke` 回调、属性版本冲突检测与原子更新（在同一业务锁内完成比较、写入与版本递增）及 NVS/Flash 持久化。 | 定义产品数据模型与跨版本配置迁移策略。 |
| **设备身份与 PKI** | 提供 HTTPS/WSS 服务、本地私钥/CSR 生成（私钥永不导出）、证书链/SAN/有效期校验与原子切换。 | 注入初始设备证书/密钥存储与可信 UTC 时钟状态（SNTP/RTC）。 | 运营专用根/中间 CA、工厂 `factory-id` 绑定、根证书分发、标签指纹与恢复门户/RMA。 |
| **安全访问与窗口** | 执行单管理员 KDF 认证、Cookie/CSRF/Origin 校验、限速、安全审计及物理安全窗口隔离。 | 检测物理按键/维护动作并调用 `open_init_window()` / `factory_reset()` 等抽象接口。 | 定义按键交互 UX、发布支持矩阵与法规（如 RED/EN 18031-1）符合性评估。 |

## 3. 核心架构决策记录（ADR）

* **ADR-01（控制面 JSON-RPC 2.0 + 大文件原生 HTTP 流）**：控制与配置采用 JSON-RPC 2.0 单条消息（`POST /rpc` 与 `/rpc/ws`），订阅绑定 WS 连接；首版不支持 Batch、SSE 或 Webhook `callback_url`。控制面 JSON-RPC 支持受限短二进制 `raw`（解码后 `<= limits.maxRawBytes`，默认 `1024 B`，严格 RFC 4648 Base64 编码）及深度受限组合类型（`struct`/`array`，最大嵌套深度 `<= 2`）；`> 1 KiB` 的大文件/OTA 仍严格使用独立原生 HTTP 流（`Content-Type: application/octet-stream`），WSS 禁止 Binary 帧（Close Code `1003`）；不预设 CBOR 优于 JSON。
* **ADR-02（Matter-inspired 四类交互，非 Matter 兼容）**：采用 `Read`、`Write`（乐观锁 `expectedVersion`）、`Invoke`（支持异步 `Operation`）和 `Subscribe` 四类原语，与少量具名 RPC 并存。使用自有 ASCII 路径与 JSON 编码，不声明 Matter 协议合规或互操作性。
* **ADR-03（应用命名空间与数据路径正交）**：数据路径采用显式双键 `endpointId` + `clusterId`（均为小写 ASCII、数字、`_`、`-`，禁含 `'/'` 与 `esp_cockpit` 保留前缀），并在 `capabilities.get` 中支持可选展示名 `endpointLabel` 与 `clusterLabel`（支撑多通道/多子设备分组与复用）；应用 `namespace_id` 采用三段以上点分小写 ASCII 反向域名（如 `"com.acme.greenhouse"`），仅标记方法、Capability ID 与业务错误码（`1..INT32_MAX`）归属，不嵌入数据路径。
* **ADR-04（单一资源所有者与互斥网络模式）**：实例创建时显式二选一（`EXTERNAL` 或 `MANAGED_WIFI`），运行期不可切换。Kconfig 仅控制编译裁剪，不隐式选择实例模式。
* **ADR-05（单工作线程串行与无状态持久化）**：每实例唯一工作线程按 FIFO 串行执行应用回调，并与待刷新属性路径 1:1 交替调度。组件不自动写 NVS 持久化业务属性，持久化策略与迁移由宿主应用负责。

## 4. 开放设计议题跟踪（Open Design Issues）

| 议题编号 | 所属模块 | 待决定设计事项 | 归口规范文档 | 当前状态 |
| :--- | :--- | :--- | :--- | :--- |
| **ODI-01** | 构建与前端注入 | 确定编译期应用替换默认前端资源包的 CMake 变量/Kconfig 选项名及构建期 Gzip 校验规则。 | [04-spec-webui.md §1.1](./04-spec-webui.md) | **已关闭（已纳入 v1.0 冻结规范）** |
| **ODI-02** | Kconfig 依赖树 | 确定各可选模块及测试专用故障注入桩（`CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION`）的精确 Kconfig 符号名与依赖约束。 | [02-spec-c-api.md §6](./02-spec-c-api.md) | **已关闭（已纳入 v1.0 冻结规范）** |
| **ODI-03** | HTTP OTA 插件 | 确定远期启用 OTA 插件时的具体 REST/流式 URL 路径、任务状态 JSON 字段与错误码枚举。 | [05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md) | 远期可选（不阻塞 v1.0） |
| **ODI-04** | 可选持久化辅助模块 | 若未来立项独立的 NVS 持久化辅助插件，需定义 15 字符短 `persist_id` 映射、碰撞检查与写回策略。 | [05-plugins-and-roadmap.md](./05-plugins-and-roadmap.md) | 远期可选（不阻塞 v1.0） |
| **ODI-05** | 内部并发与模块设计 | `07-internal-design.md` 已完成 Phase 0.5 评审门禁闭环修订并重新冻结（统一 Context D 串行生命周期与主动泵排空、`conn_gen` 防 FD 复用、`cred_gen` 防 KDF TOCTOU、L6→L4 锁序、控制帧/关连隔离、`cJSON` 预扫绑定表、`aud_meta` CRC 与断电自愈、5+5 内存预算与 `cJSON` SRAM、`FI-04`/分层测试接缝及 6 子模块核心结构体）。 | [07-internal-design.md](./07-internal-design.md) | **已关闭（Phase 0.5 重新冻结）** |
| **ODI-06** | 软硬件基线锁定 | 已锁定 `ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）、`ESP32-S31NRV16 rev v0.0`、`YT8531` RGMII PHY（`APLL`）、`48 KiB` HMAC NVS（`BLOCK_KEY3`）与 `espressif/mdns 1.16.1`；**Gate 2**（`docs/evidence/bsp-smoke-2026-12-25-gate2/`）与 **Gate 2.5**（`docs/evidence/bsp-smoke-2026-12-25-gate2.5/`，含外部 Wi-Fi STA 射频直连 SoftAP、Case 2 物理拔电冷启与双配置 Keep-Alive LRU `ws_evicted=0`）均已归档闭环。Wave 3 双配置干净提交长稳压测已闭环归档；后续量产芯片修订（`rev > v0.0`）到来后仍需复核时序与稳定性。 | [06-qa-and-support-matrix.md §1](./06-qa-and-support-matrix.md) | **已锁定（Gate 2 / 2.5 / Wave 3 闭环归档）** |
| **ODI-07** | 插件扩展框架设计 | 在推进 `HTTP_OTA`、`MANAGED_WIFI`、`SYSINFO`、`SYSLOG` 任一内置可选插件前，须先设计并评审统一的内部插件扩展框架（路由/流式挂钩、Cluster/RPC 描述符与 `capabilities.get` 注册、生命周期与 `L1` 锁边界、构建护栏解除条件）。 | [05-plugins-and-roadmap.md §5](./05-plugins-and-roadmap.md#5-后续演进执行顺序与前置任务v12-待办) | 远期规划（v1.2+ 待启动） |

> **v1.0.0 发布状态**：Phase 1–5、Wave 1（C 运行时 11 项 P0 + WebUI P1 修复）、Wave 2（治理纠偏、插件护栏与 CI 加固）、Wave 3（双配置 `Config-A` Wi-Fi 与 `Config-B` Ethernet 干净提交实机 `FI-01..FI-05`、加固版 9/9 E2E、P0-1 边界、Playwright+axe-core L3、4h 预修复长稳定位并修复 WS `ping_sent_us` 误断、双配置各 1h 修复后长稳、31 分钟实机空闲超时主动 `4401` 及示例工程实机）与 Wave 4（`02/03/04` 晋升冻结规范、`idf_component.yml` 升版 `1.0.0`、`docs/06-qa-and-support-matrix.md` 组件首版门槛签署与 `v1.0.0` tag）均已完成。因不具备测试条件，macOS Safari/Chrome、Android Chrome 与手动读屏实测已在 v1.0 中取消；产品试产与量产运营门槛仍按 §2.2 由产品厂商独立签署。
>
> **v1.1.0 数据模型与多端点统一升级（已正式冻结发布，2026-12-31）**：鉴于当前除本仓库外尚无外部存量用户、存量客户端或存量前端，项目组已完成**就地升级并以 `v1.1.0` 正式发布**（保持 `ESP_COCKPIT_API_MAJOR = 1`、`protocolVersion = {"major": 1, "minor": 0}`、`FEXTRA protocol_major = 1`）：拆分 `endpointId` + `clusterId`（支持可选 `endpointLabel` / `clusterLabel`），扩展至 11 种数据类型（9 种标量含 `int32+step`、`number+step+precision`、`int64/uint64+step`、`bitmap`、默认 `1024 B` 的 `raw`，以及嵌套深度 `<= 2` 的 `struct`/`array`），并引入 `esp_cockpit_value_arena_t` 与 `limits` 38 项上限（预扫描器 `max_tokens = 1024`）。`02/03/04/07` 已由修订候选稿正式晋升为冻结基准；双配置实机验证与 Config-B 30 分钟长稳证据已归档于 `docs/evidence/datamodel-upgrade-2026-12-31/` 并登记于 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)。
