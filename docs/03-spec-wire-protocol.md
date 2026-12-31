# ESP-Cockpit 线协议与错误码契约（v1.0）

> **文档状态**：**冻结规范（v1.0 / 组件 v1.1.0 正式基准）**（适用于 JSON-RPC 应用协议版本 `protocolVersion: {"major": 1, "minor": 0}`，多端点双键寻址、11 类型数据模型与 38 项 `limits` 已完成实机闭环并正式冻结）。
>
> **文档定位**：本文档是 ESP-Cockpit 前后端联调、通用 WebUI 及外部客户端实现的**唯一权威线协议参考**，合并了原《最小互操作基线》《JSON-RPC 协议契约》与《设备身份、恢复与审计线协议契约》中的所有传输规则、方法定义、通知信封、稳定错误码与 `limits` 字典。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与安全边界：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 嵌入式 C 集成与回调契约：[02-spec-c-api.md](./02-spec-c-api.md)
> * 通用 WebUI 渲染与状态机：[04-spec-webui.md](./04-spec-webui.md)
> * 实测资源阈值与支持矩阵：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

## 1. 传输通道、协议信封与版本规则

### 1.1 传输端点与安全边界

| 通道类型 | 固定路径 | 承载协议与方法 | 访问与安全前提 |
| :--- | :--- | :--- | :--- |
| **常规 HTTP RPC** | `POST /rpc` | 单条 JSON-RPC 2.0 请求/响应（`Content-Type` 接受 `application/json` 及 `application/json; charset=utf-8`，参数大小写不敏感） | 强制 HTTPS（**TLS 1.2+ 且仅启用 ECDHE + AEAD 套件**）；校验会话 Cookie、强制校验 `Origin`（须严格匹配 `https://<device_hostname>` 或非 443 时的 `https://<device_hostname>:<https_port>`，缺失或不匹配返 `403`）；除只读查询及登录/初始化外强制校验 `X-CSRF-Token`；响应附带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`Referrer-Policy: no-referrer`、`X-Frame-Options: DENY`（`https_port == 443` 时另附 `Strict-Transport-Security: max-age=31536000`） |
| **常规 WebSocket** | `GET /rpc/ws` (Upgrade) | 双向 JSON-RPC 2.0 请求/响应（允许除仅限 HTTP 的认证方法外的全部已认证方法及订阅管理）及服务端主动 Notification | 强制 WSS（**TLS 1.2+ ECDHE + AEAD**）；Handshake 校验 `SameSite=Strict` 会话 Cookie 与强制 `Origin`（同上，缺失或不匹配返 `403`）；单帧无需 `X-CSRF-Token`；用户发起业务/操作请求按 HTTP 同等规则重置空闲计时器（Ping/Pong、`auth.session.get`、`operation.get` 及服务端主动推送通知 `subscription.report`/`terminated` 均不续期）；关联会话过期/注销/淘汰时服务端立即关闭连接（Close Code `4401`）；`cert.import` 监听重载以 Close Code `1012`（Service Restart）断开（保留 RAM 会话，前端重连不登出） |
| **静态前端资源** | `GET /` 等静态路径 | 单页 gzip 压缩前端资源包 | 强制 HTTPS（TLS 1.2+ ECDHE + AEAD；常规运行与初始化窗口期，顶层页面导航不要求 `Origin`）；附带基于 Manifest 哈希的严格 `Content-Security-Policy`、`X-Content-Type-Options: nosniff`、`Referrer-Policy: no-referrer`、`X-Frame-Options: DENY`（`https_port == 443` 时另附 `Strict-Transport-Security: max-age=31536000`），以及 `Cache-Control: no-cache` + `ETag`（取 `uncompressed_sha256` Hex 摘要） |
| **受限本地身份恢复** | `http://192.168.4.1`（80 端口）：`GET /`, `GET /recovery/*`, `POST /recovery/*` | 仅限本地 CSR 导出与签发证书导入（见第 5 节） | 仅在物理触发后的隔离强密码 WPA2-PSK SoftAP 窗口期内开放（独立于常规管理面 HTTPS/HSTS，不属于明文降级）；端口 80 服务**必须**将 `httpd_config_t.if_name` 显式绑定至 `"esp_cockpit_rec_ap"` 接口（严禁监听 `0.0.0.0`）并对所有恢复端点校验 `Host: 192.168.4.1`；窗口期内卸载 `/rpc` 与 `/rpc/ws`；动态端点附带 `Cache-Control: no-store` |

### 1.2 JSON-RPC 2.0 信封与严格校验规则

1. **协议版本标识**：在能力发现 `protocolVersion` 中表示为 `{"major": 1, "minor": 0}`（非负整数）。主版本 `major` 变更代表破坏性变更；向后兼容的新增方法、可选能力或响应字段递增 `minor`。客户端与设备 `major` 不一致时禁止发起状态变更 RPC。
2. **请求关联 `id` 约束**：
   * 所有客户端发往设备的方法调用**必须**携带非空字符串 `id`，其 UTF-8 字节长度不得超过 `limits.maxIdBytes`。
   * 同一 WebSocket 连接上所有尚未收到响应的在途请求必须使用互不相同的 `id`；若收到与在途请求重复的 `id`，设备不得执行第二个请求，记录本地诊断并立即关闭该连接。
   * **禁止特性**：首版不接受 JSON-RPC Batch 数组、位置参数数组（`params` 必须为命名对象或规定的可省略对象）以及 `id: null`。
   * **客户端 Notification 与 WSS 异常帧处理**：仅限 WSS 上若客户端发送无 `id` 的消息，服务端将其视为 JSON-RPC Notification 直接丢弃、不执行方法、不返回错误信封（连接保持可用）；HTTP `POST /rpc` 缺少 `id` 视为非法请求，在 Step 2 返回 HTTP `200` + `-32600`。WSS 收到超 `limits.maxRequestBytes` 的消息时以 Close Code `1009` 关连，收到 Binary 帧（opcode `0x02`）时以 Close Code `1003` 关连。
3. **严格输入与宽松输出**：服务端严格拒绝未知请求字段、缺少必填字段或类型错误（返回 `-32602`），严禁静默截断字符串或忽略多余字段。除明确允许省略的 `params` 外，`params: null` 不等同于 `{}`。服务端失败位于 `error: {"code": integer, "message": string}`（首版不发送 `error.data`）。客户端必须忽略响应中不认识的新增扩展字段。
4. **数据类型（9 种标量 + 2 种受限组合）、词法边界与编码约定**：
   * **基础标量类型**：
     * `boolean`：严格 JSON `true` / `false`。
     * `integer`（对应 C `INT32`）：有符号 32 位整数（`-2147483648..2147483647`），**JSON 文本层必须为无小数点、无指数部分的纯十进制整数 token**（例如 `42.0` 或 `1e2` 均按类型错误返回 `-32602`）。
     * `number`（对应 C `DOUBLE`）：有限 IEEE-754 双精度浮点数（拒绝 `NaN`/`Infinity`）。
     * `int64` / `uint64`（64 位业务整数）：为避免浏览器 IEEE-754 双精度浮点数与 `cJSON` 的精度丢失，其 `value`、`minimum`、`maximum`、`default`、`step` **一律编码为严格十进制整数字符串**：`int64` 匹配 `^-?(0|[1-9][0-9]*)$`（范围 `-9223372036854775808..9223372036854775807`），`uint64` 匹配 `^(0|[1-9][0-9]*)$`（范围 `0..18446744073709551615`）；协议内固有 64 位计数与时间戳（`sequence`、`recordSeq`、`droppedCount`、`bootId`、`uptimeMs`、`notBeforeUnix`、`notAfterUnix`、`utcTimestamp`）同样遵循十进制整数字符串约定。
     * `enum`：取值须严格命中 Schema 声明的 `enumValues` 字符串数组。
     * `string`：合法 UTF-8 字符串（禁止 `\u0000` 与孤立代理项），UTF-8 字节数受 `maxBytes`（缺省为 `limits.maxStringBytes`）约束。
     * `bitmap`（1~64 位位图掩码）：出站规范编码为**小写十六进制字符串**（`"0x0"` 或 `"0x<1..16 位小写十六进制且无前导零>"`）；入站接受 `^0x[0-9a-fA-F]{1,16}$`，溢出或置位了未声明的保留位（`(val & ~validMask) != 0`）**必须强校验拒绝**（入站返 `-32602`，出站返 `-32000`）。
     * `raw`（受限短二进制）：编码为**严格 RFC 4648 标准 Base64 字符串**（字符集 `A-Za-z0-9+/`、强制 `=` 填充、禁空白符、末字符填充位必须为 0；空字节流为 `""`），解码后字节数 `<= maxBytes`（缺省为 `limits.maxRawBytes`，默认 `1024 B`，Base64 长度 `1368 B`）。WSS Binary 帧（opcode `0x02`）继续禁用（Close Code `1003`）；`> 1 KiB` 大文件/OTA 仍走独立原生 HTTPS 流通道。
   * **受限组合类型（最大容器嵌套深度 `<= 2`）**：
     * `struct`（组合对象）：JSON Object `{ "<fieldId>": <value>, ... }`，字段清单由 Schema `fields` 定义（`1..limits.maxStructFields`）；严格拒绝未知键与缺失 `required: true` 字段（返 `-32602`）。
     * `array`（有界列表）：JSON Array `[<elem0>, ...]`，元素类型由 Schema `element` 定义（仅限标量或 1 层纯标量 `struct`，**严禁 `array<array>`**），长度须满足 `minItems <= len <= maxItems`（`1 <= maxItems <= limits.maxArrayItems`，否则返 `-32602`）。
   * **可空与 UI 提示语义**：任意标量或组合类型在 Schema 声明 `nullable: true` 时均接受 `null`（无返回值命令 `result` 使用 `{"type": "null", "nullable": true}`）。所有数值类型的 `step`、`number` 的 `precision`（`0..6`）以及标量 `default` 均属于 **UI/控制提示**，服务端不在运行期因步进未对齐拒绝合法范围值（`-32602` / `-32000`）；`default` 绝不自动写入，且 `struct`/`array` 顶层禁止声明 `default`。

## 2. 认证、会话管理与安全窗口规则

* **单管理员与 10 分钟物理初始化窗口**：
  * 设备不设用户名、访客或角色（RBAC），全局仅有一个本地管理员身份，允许建立多个并发会话；不内置共享默认密码。
  * 未初始化时，除公开认证方法外的所有常规管理与业务 RPC 均因无有效会话在预分发层统一返回 HTTP `401`（见下方 `POST /rpc` 精确流水线）；调用 `esp_cockpit.auth.login`（`initialized == false`）或非窗口期/已初始化时调用 `esp_cockpit.auth.initialize` 则直接返回 JSON-RPC **`-32008`（`initialization_unavailable`）** 而不消耗 KDF 算力。物理按键开启初始化窗口后持续 **10 分钟**，期间仅开放 `auth.status`、`auth.initialize` 与 `auth.login`。
  * 窗口期内仅允许**首个合法客户端**原子完成 `esp_cockpit.auth.initialize`，成功后窗口立即关闭；**若因密码不符合强度/拒绝列表规范而初始化失败，窗口保持开放直至超时或某次调用成功**。
* **`POST /rpc` 预分发与鉴权精确流水线（强制顺序）**：
  1. **HTTP 层检查**：方法校验（非 `POST` 返 `405`）→ 精确 `Origin` 校验（缺失/不匹配返 `403`）→ `Content-Type` 校验（接受 `application/json` 与 `application/json; charset=utf-8`，否则返 `415`）→ 请求体长度 `<= limits.maxRequestBytes`（超限返 `413`）。
  2. **JSON 严格词法预检与信封解析**：拒绝嵌套深度 `> 16` 或 token 数 `> 1024`、合法 UTF-8 与禁孤立 UTF-16 代理项（`\uD800..\uDFFF`）/ `\u0000` / 反转义重复键；语法或信封错误返 HTTP `200` + `-32700`/`-32600`（不在鉴权前执行通道绑定检查，以免未认证请求泄露通道规则）。
  3. **统一会话门禁**：凡 `method` 不属于公开集合 `{esp_cockpit.auth.status, esp_cockpit.auth.initialize, esp_cockpit.auth.login}`，**无论设备是否已初始化、无论方法是否存在**，一律先校验 `esp_cockpit_session` Cookie；缺失、无效、过期或已被 LRU 淘汰均**直接返回 HTTP `401 Unauthorized`**（不泄露方法清单，并与 WebUI `auth.session.get` 启动探测一致）。
  4. **CSRF 门禁**：免 CSRF 只读方法白名单为 `{esp_cockpit.auth.session.get, esp_cockpit.capabilities.get, esp_cockpit.schema.list, esp_cockpit.read, esp_cockpit.operation.get, esp_cockpit.cert.info.get, esp_cockpit.audit.list}`；其余全部已认证 HTTP 方法（含未知方法与 WSS 专属方法）均 fail-closed 经恒定时间比对校验 `X-CSRF-Token` → 失败返 HTTP `403`。
  5. **方法分发、通道绑定、前置状态与参数校验**：先检查通道绑定（如经 HTTP 调用 `subscribe`/`unsubscribe`，或经已认证 WSS 调用仅限 HTTP 的认证方法 → 返 `-32600`）；未知方法返 `-32601`；`auth.initialize`（已初始化或窗口未开放）与 `auth.login`（`initialized == false`）先检查初始化状态 → 不满足直接返 `-32008`（不消耗 KDF 算力与限速额度）；按 Schema 校验参数结构、类型以及密码长度/可打印 ASCII（`0x20..0x7E`）与（仅新密码）`ECWP` v1 弱密码拒绝列表 → 不合规直接返 `-32602`（不消耗 KDF 算力与限速额度）。
  6. **KDF 限速与 Context B 准入门禁**：仅对已通过步骤 5 且确实需要进入 Context B 执行 PBKDF2 的请求生效——`auth.login` 与 `auth.password.change` 检查全局 `maxLoginAttemptsPerMinute`、渐进冷却窗（`maxLoginDelayMs`）及 Context B 并发/排队槽位（超限直接返 HTTP `429`）；`auth.initialize` **仅**受 Context B 并发/排队槽位保护（超限返 HTTP `429`），不受既有 `login_failure` 冷却窗阻塞（防止未认证登录洪水锁死物理初始化窗口）。通过后投递至 Context B 或 Context C 执行。
* **密码规范化、KDF 存储与强度规则**：
  * **密码归一化与拒绝列表作用域**：所有密码输入（`auth.initialize.password`、`auth.login.password`、`auth.password.change.currentPassword` 与 `newPassword`）统一先去除首尾 ASCII 空格 `0x20`（保留内部空格，拒绝 `< 0x20` 或 `> 0x7E` 非可打印 ASCII 字符、超限不截断），长度约束为 12–128 字节（不合规在步骤 5 直接返 `-32602`，不消耗 KDF）。离线弱密码拒绝列表（默认约 Top 10k 许可证清晰词表，经 `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH` / `_MAX_ENTRIES` 配置）**仅作用于设置新密码**（`auth.initialize.password` 与 `auth.password.change.newPassword`，不合规返回 `-32602`）。**绝不对 `auth.login.password` 或 `auth.password.change.currentPassword` 套用弱密码拒绝列表**，防止未来词表扩充锁死既有合法管理员。
  * 密码存储必须采用带版本头的结构化记录（包含算法标识、16 字节 CSPRNG 随机盐值与成本参数）：首版（v1.0）仅内置实现基于 mbedTLS 的 **PBKDF2-HMAC-SHA-256**（迭代次数由 `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` 配置，下限 $\ge 100,000$，实机校准参数登记于 `06-qa-and-support-matrix.md`）；记录版本头为远期 **Argon2id** 保留算法 ID，v1.0 不引入第三方 Argon2 依赖，确保后续固件升级平滑兼容既有管理员凭据。
* **抗暴力破解、KDF 保护与密码学实现红线**：
  * 在执行高成本密码 KDF 前实施全局限速、渐进冷却窗与并发/排队准入限制；准入拒绝在预分发层直接返回 HTTP `429`（不消耗 KDF 资源）；已分发后的非 KDF 速率限制返回 `-32007`。
  * `auth.password.change` 的 `currentPassword` 校验失败计入防爆破限速与 `login_failure` 审计事件。
  * 失败登录采用渐进式延迟（`maxLoginDelayMs`），**必须基于非阻塞时间戳冷却窗实现，严禁在 Context B KDF Worker 内睡眠阻塞**，且**绝不永久锁定**唯一管理员。
  * 会话 ID 与 `csrfToken` 必须由硬件 CSPRNG 生成（熵 $\ge 128$ bit，建议 256 bit），Token/摘要比对采用恒定时间比较（如 `mbedtls_ct_memcmp`），明文密码与私钥 RAM/PSRAM 缓冲使用完毕后须立即清零（`mbedtls_platform_zeroize`）。
* **Cookie、Origin 与 CSRF 规则**：
  * 登录或初始化成功时旋转会话 ID，下发 host-only Cookie `esp_cockpit_session`（`Path=/; Secure; HttpOnly; SameSite=Strict`），并在 `result.csrfToken` 返回 CSRF 令牌（前端仅保存在 JS 内存变量中，禁止写入 Web Storage）。
  * **严格 `Origin` 校验（防 DNS Rebinding）**：`GET /` 静态页导航不要求 `Origin`；所有 `POST /rpc` 请求（含只读查询与公开认证方法）及 `GET /rpc/ws` 握手**必须**携带 `Origin` 请求头且严格匹配 `https://<device_hostname>`（`https_port == 443`）或 `https://<device_hostname>:<https_port>`（`https_port != 443`，scheme 与 host 大小写不敏感），缺失或不匹配一律直接返回 HTTP `403 Forbidden`（非浏览器 CLI/自动化客户端须显式携带匹配的 `Origin` 请求头）。除 `auth.status`、`auth.initialize`、`auth.login` 及只读查询方法外，所有状态变更 HTTP `POST /rpc` 请求**必须**携带匹配的 `X-CSRF-Token` 请求头；WSS 连接在握手阶段已强制校验精确 `Origin` 与 `SameSite=Strict` 会话 Cookie，其单帧消息无需额外携带 `X-CSRF-Token`。
  * 会话仅存 RAM（重启即失效），受 `limits.maxSessions`（默认 `8`）有界限制；满载时合法新登录按 LRU 淘汰最久未活跃会话，以 `4401` 断开其关联 WSS 连接并记入 `session_revoked` 审计事件。会话在**空闲 30 分钟**或**绝对存续 24 小时**后失效。无论经由 HTTP `POST /rpc` 还是 WSS `/rpc/ws`，仅成功的用户发起业务/操作请求重置 30 分钟空闲计时器；WebSocket Ping/Pong、`auth.session.get`、后台 `operation.get` 轮询及服务端主动推送通知（`subscription.report`/`terminated`）均**不续期**。
  * **会话失效与预分发 `401` 统一拦截**：当 HTTP `POST /rpc`（非公开方法）或 WebSocket Upgrade 请求携带缺失、无效、已过期或已被 LRU 淘汰的 `esp_cockpit_session` Cookie 时，服务端**必须**在预分发层直接返回 **HTTP `401 Unauthorized`**，不得进入 JSON-RPC 分发层。一旦某会话触发 **`esp_cockpit.auth.logout`**、30 分钟空闲超时、24 小时绝对上限、改密、LRU 淘汰或恢复出厂，服务端必须**立即主动关闭**绑定该会话的所有活跃 WebSocket 连接，并下发自定义 Close Code **`4401`**（`session_expired`），禁止保留仅可接收推送的半失效连接。

## 3. 核心 JSON-RPC 方法与通知契约

所有 JSON-RPC 响应（含 `POST /rpc` 及恢复接口动态 JSON 响应）均须附带 `Cache-Control: no-store`；静态前端单页资源则遵循第 1.1 节的 `Cache-Control: no-cache` 与 `ETag` 协商缓存规则。能力发现 `methods` 按 ASCII 字典序列出当前实例实际启用的方法。

### 3.1 认证、发现与数据交互总表

**传输通道绑定规则**：
* **仅限 HTTP `POST /rpc`**：`esp_cockpit.auth.status`、`esp_cockpit.auth.initialize`、`esp_cockpit.auth.login`、`esp_cockpit.auth.logout`、`esp_cockpit.auth.password.change`（经 WSS 调用返回 `-32600`）。
* **仅限 WSS `/rpc/ws`**：`esp_cockpit.subscribe`、`esp_cockpit.unsubscribe`（经 HTTP 调用返回 `-32600`）。
* **HTTP `POST /rpc` 与 WSS `/rpc/ws` 均允许**：其余所有已认证方法（`auth.session.get`、`capabilities.get`、`schema.list`、`read`、`write`、`invoke`、`<app_namespace>.<method>`、`operation.get`、`cert.info.get`、`cert.csr.generate`、`cert.import`、`audit.list`）；走 HTTP 的状态变更方法须携带 `X-CSRF-Token`，走 WSS 无需 CSRF 头（握手已校验 `Origin` 与 `SameSite=Strict` Cookie）。

| 方法名 | 通道、鉴权与 CSRF 要求 | 请求 `params` | 成功 `result` |
| :--- | :--- | :--- | :--- |
| `esp_cockpit.auth.status` | 仅 HTTP；公开（校验 `Origin`） | 省略或 `{}` | `{"initialized": boolean, "initializationAvailable": boolean}` |
| `esp_cockpit.auth.initialize` | 仅 HTTP；需物理初始化窗口开放（校验 `Origin`） | `{"password": string}` | `{"csrfToken": string}`（下发 `Set-Cookie` 并关闭窗口） |
| `esp_cockpit.auth.login` | 仅 HTTP；公开（校验 `Origin`） | `{"password": string}` | `{"csrfToken": string}`（下发 `Set-Cookie`） |
| `esp_cockpit.auth.session.get` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF，不续期） | 省略或 `{}` | `{"authenticated": true, "csrfToken": string}`（F5 刷新恢复 CSRF） |
| `esp_cockpit.auth.logout` | 仅 HTTP；有效会话 Cookie + `Origin` + `X-CSRF-Token` | 省略或 `{}` | `{"loggedOut": true}`（下发 `Max-Age=0` 清除 Cookie，并立即以 Close Code `4401` 关闭该会话关联的全部活跃 WSS 连接） |
| `esp_cockpit.auth.password.change` | 仅 HTTP；有效会话 Cookie + `Origin` + `X-CSRF-Token` | `{"currentPassword": string, "newPassword": string}` | `{"changed": true}`（清除当前 Cookie 并撤销全设备会话与 WS） |
| `esp_cockpit.capabilities.get` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF） | 省略或 `{}` | `{"protocolVersion": {"major": 1, "minor": 0}, "methods": [...], "capabilities": [...], "clusters": [{"endpointId": string, "clusterId": string, "endpointLabel"?: string, "clusterLabel"?: string, "schemaVersion": integer}], "limits": {...}}` |
| `esp_cockpit.schema.list` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF） | `{"endpointId": string, "clusterId": string, "limit": integer, "cursor"?: string}` | `{"endpointId": string, "clusterId": string, "schemaVersion": integer, "items": [...], "nextCursor": string \| null}` |
| `esp_cockpit.read` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF） | `{"items": [{"path": {"endpointId": string, "clusterId": string, "attributeId": string}}]}` | `{"items": [{"path": {...}, "status": "ok" \| "error", "value"?: any, "version"?: string, "error"?: {"code", "message"}}]}` |
| `esp_cockpit.write` | HTTP/WSS；有效会话 Cookie + `Origin`；HTTP 需 `X-CSRF-Token` | `{"items": [{"path": {...}, "value": any, "expectedVersion": string}]}` | `{"items": [{"path": {...}, "status": "ok" \| "error", "version"?: string, "error"?: {"code", "message"}}]}` |
| `esp_cockpit.invoke` | HTTP/WSS；有效会话 Cookie + `Origin`；HTTP 需 `X-CSRF-Token` | `{"endpointId": string, "clusterId": string, "commandId": string, "arguments": object}` | 同步：`{"status": "completed", "result": any}`；长操作：`{"status": "accepted", "operationId": string}` |
| `<app_namespace>.<method>` | HTTP/WSS；有效会话 Cookie + `Origin`；HTTP 需 `X-CSRF-Token` | 命名参数对象 `{...}`（0 参数时允许省略或 `{}`） | 与 `esp_cockpit.invoke` 一致（`completed` 或 `accepted` 信封） |
| `esp_cockpit.operation.get` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF，不续期） | `{"operationId": string}` | `{"operationId": string, "state": "queued" \| "running" \| "succeeded" \| "failed", "progress": null \| {"completed": int, "total": int}, "result": any, "error": null \| {"code": integer, "message": string}}`（`total == 0` 必须输出 `progress: null`，非空 `progress` 满足 `0 <= completed <= total <= INT32_MAX` 且 `total > 0`；非终态 `result: null, error: null`；`"succeeded"` 含 `result` 且 `error: null`；`"failed"` 含 `error` 且 `result: null`；超时 `-32011` 仍保留 `operationRetentionMs` 供查询） |
| `esp_cockpit.subscribe` | 仅限 WSS 会话 | `{"items": [{"path": {...}}]}` | `{"subscriptionId": string, "items": [{"path": {...}, "value": any, "version": string, "sequence": "0"}]}` |
| `esp_cockpit.unsubscribe` | 仅限 WSS 会话 | `{"subscriptionId": string}` | `{"removed": boolean}`（不存在或已终止返回 `removed: false`） |

**核心语义补充**：

* **批量路径与分页边界**：
  * `esp_cockpit.read`、`esp_cockpit.write` 与 `esp_cockpit.subscribe` 均要求 `items` 为非空数组且同一请求内 `(endpointId, clusterId, attributeId)` 路径三元组唯一；空数组、重复路径或信封/类型结构错误一律整条拒绝并返回 `-32602`（`Invalid params`）；条目数超过 `limits.maxMultiPathItems`（`read`/`write`）或 `limits.maxSubscriptionPaths`（`subscribe`）整条拒绝并返回 `-32005`（`resource_limit`）。
  * `read`/`write` 通过整条校验后允许部分成功：未知路径（`-32004`）、只读属性写（`-32002`）、单值类型/范围/`validMask`/组合字段错误（`-32602`）、乐观锁版本冲突（`-32003`）及单路径回调错误均归入对应逐项 `items[].error`，其余合法路径继续执行。
  * `esp_cockpit.schema.list` 要求 `1 <= limit <= limits.maxSchemaPageItems`（`limit <= 0` 返回 `-32602`，超出上限返回 `-32005`）；未知 `(endpointId, clusterId)` 返回 `-32004`，非法 `cursor` 返回 `-32602`，`cursor` 绑定 `schemaVersion` 过期返回 `-32009`；项输出顺序确定（按注册顺序依次输出 `attribute` $\rightarrow$ `command` $\rightarrow$ 归属该 `(endpointId, clusterId)` 的 `method`）；`cursor` 对客户端完全不透明。
  * `esp_cockpit.capabilities.get` 输出的 `methods` 与 `capabilities` 按 ASCII 字典序确定性排列，`clusters` 按 **`(endpointId, clusterId)` ASCII 字典序**排列；若同一 `endpointId` 下任一 Cluster 声明了 `endpoint_label`，则该 `endpointId` 下的所有 Cluster 条目统一输出该 `endpointLabel`（未声明时省略）；`clusterLabel` 仅在声明时输出（内置方法集合包含 §3.1 与 §4 中当前编译启用的全部 `esp_cockpit.*` 方法及已注册 `<app_namespace>.<method>`）。
* **只写属性读取与订阅未知路径**：已认证管理员调用 `read` 查询只写属性时，仅返回 `version` 与状态，不返回 `value`；只写属性不可订阅（`subscribe` 包含只写路径整条拒绝返回 `-32002` `not_authorized`；包含未知路径整条拒绝返回 `-32004` `not_found`）。
* **服务端推送 Notification（无 `id`，仅限 WSS）**：
  * `esp_cockpit.subscription.report`：`params: {"subscriptionId": string, "updates": [{"path": {...}, "value": any, "version": string, "sequence": string}]}`（`esp_cockpit.subscribe` 初始快照响应中每个路径的 `sequence` 固定为 `"0"`；后续变更推送的 `sequence` 从 `"1"` 开始单调递增，跳号表示服务端合并了中间更新，客户端按 `BigInt` 数值比较仅应用 `newSeq > lastSeq` 的最新值）。
  * `esp_cockpit.subscription.terminated`：`params: {"subscriptionId": string, "reason": "resource_limit" | "read_failed"}`。

### 3.2 Schema 条目字段规范

所有参数/属性/子字段/数组元素共享同一约束描述模型，`type` 取值为 `boolean` | `integer` | `number` | `int64` | `uint64` | `enum` | `string` | `bitmap` | `raw` | `struct` | `array`（仅 `command`/`method` 的 `result` 另允许 `null`）：

* **`attribute`**：必填 `kind`（`"attribute"`）、`id`、`type`、`access`（非空数组，成员 `read`/`write`）、`nullable`，以及对应 `type` 的专用约束字段。
* **`command` / `method`**：必填 `kind`、`id`（`command` 为局部标识，`method` 为完整方法名）、`arguments`（对象数组，每项含 `id`、`type`、`required`、`nullable` 及专用约束）、`result`（类型描述对象；无返回值用 `{"type": "null", "nullable": true}`）、`retrySafe`（布尔值，缺失或未知一律视为 `false`）。
* **按 `type` 的专用约束字段**：
  * **`boolean`**：无额外约束。
  * **`integer`（`int32`）**：可选 `minimum`、`maximum`、`step`（正整数 JSON integer；UI/控制提示）。
  * **`number`（`double`）**：可选 `minimum`、`maximum`、`step`（正有限 JSON number；UI 提示）、`precision`（整数 `0..6`；UI 显示小数位数提示，严禁作倍率缩放）。
  * **`int64` / `uint64`**：可选 `minimum`、`maximum`、`step`、`default`（**全部编码为严格十进制整数字符串**；`step` 为正十进制字符串，UI/控制提示）。
  * **`enum`**：必填 `enumValues`（非空字符串数组）；可选 `enumLabels`（与 `enumValues` 等长）。
  * **`string`**：`maxBytes`（UTF-8 字节上限；C 端 `max_bytes == 0` 时输出 `limits.maxStringBytes`）。
  * **`bitmap`**：必填 `bitWidth`（`1..64` 整数）、`validMask`（规范小写 `"0x..."` 十六进制串，非 0）、`bits`（对象数组 `[{"bit": integer, "id": string, "label"?: string}]`，`bit` 严格升序且集合精确等于 `validMask`）。
  * **`raw`**：`maxBytes`（**解码后**原始字节上限；C 端 `max_bytes == 0` 时输出 `limits.maxRawBytes`，且须 `<= limits.maxRawBytes`）。
  * **`struct`**：必填 `fields`（非空子字段描述对象数组，长度 `1..limits.maxStructFields`，每项含 `id`、`type`、`required`、`nullable` 及对应类型约束；嵌套深度 `<= 2`；顶层禁输出 `default`）。
  * **`array`**：必填 `element`（单个元素描述对象，无 `id`/`required`，仅允许标量或 1 层纯标量 `struct`，**禁 `array<array>`**）、`maxItems`（`1..limits.maxArrayItems`）；可选 `minItems`（`0..maxItems`，为 `0` 时可省略；顶层禁输出 `default`）。
  * **通用可选展示字段**：`label`、`unit`、`default`（仅限 9 种标量类型，作 UI 建议，绝不自动写入）。

## 4. 设备证书管理与安全审计 RPC 契约

启用对应能力时，须在 `capabilities.get` 中声明 `"esp_cockpit.cert_management"` 与/或 `"esp_cockpit.security_audit"`；启用证书管理或本地身份恢复 SoftAP 时均要求 `limits.maxStringBytes >= 4096`、`limits.maxRequestBytes >= 8192`。

| 方法名 | 通道、鉴权与 CSRF 要求 | 请求 `params` | 成功 `result` |
| :--- | :--- | :--- | :--- |
| `esp_cockpit.cert.info.get` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF） | 省略或 `{}` | `{"subjectCn": string, "sanDns": string, "notBeforeUnix": string, "notAfterUnix": string, "timeTrusted": boolean, "isExpired": boolean, "expiryWarning": boolean, "hasPendingCsr": boolean}`（依据 `tls.expiry_warning_days` 计算；`timeTrusted=false` 时 `isExpired` 与 `expiryWarning` 恒为 `false`） |
| `esp_cockpit.cert.csr.generate` | HTTP/WSS；有效会话 Cookie + `Origin`；HTTP 需 `X-CSRF-Token` | 省略或 `{}` | `{"csrPem": string, "hasPendingCsr": true}`（设备本地生成 ECDSA NIST P-256 `secp256r1` 私钥并签发 SHA-256 PKCS#10 CSR，私钥永不导出；未消费 `pending_key` 持久化于 Encrypted NVS，跨重启与恢复窗口存活；重复生成覆盖旧未消费 `pending_key`，不影响当前活动证书与私钥） |
| `esp_cockpit.cert.import` | HTTP/WSS；有效会话 Cookie + `Origin`；HTTP 需 `X-CSRF-Token` | `{"certPem": string}` | `{"imported": true, "notBeforeUnix": string, "notAfterUnix": string}`（依据 `ca_bundle_pem` 校验信任链、SAN、ServerAuth EKU、公钥匹配及 `notAfter > notBefore`；`timeTrusted=false` 时跳过当前时钟比对，设备端不硬性拒绝叶证书总有效期上限——浏览器对用户私有根硬上限 825 天，推荐策略 $\le 398$ 天；失败返回 `-32012` 并保留旧证书；成功提交后清理 `pending_key`，并在响应刷出后短暂重载 HTTPS/WSS 监听上下文使新证书即时生效且保留活动 RAM 会话） |
| `esp_cockpit.audit.list` | HTTP/WSS；有效会话 Cookie + `Origin`（免 CSRF） | `{"startSeq"?: string, "limit": integer}`（`startSeq` 为严格无符号十进制数字字符串 `^[0-9]+$`） | `{"items": [{"recordSeq": string, "bootId": string, "uptimeMs": string, "utcTimestamp": string \| null, "timeValid": boolean, "actor": "admin" \| "unauthenticated", "eventType": string, "count": integer}], "nextStartSeq": string \| null, "droppedCount": string}`（按 `recordSeq` **升序**返回 `recordSeq >= startSeq` 条目；省略 `startSeq` 或传 `"0"` 从最早保留条目开始；`1 <= limit <= limits.maxSchemaPageItems`；`nextStartSeq` 为末条 `recordSeq + 1`，无更新条目时为 `null`） |

* **审计隐私与事件枚举**：`eventType` 固定为 `"init"`、`"login_success"`、`"login_failure"`、`"logout"`、`"password_changed"`、`"session_revoked"`、`"cert_rotated"`、`"recovery_window"`、`"factory_reset"`。严禁记录密码、恢复码、Token、Wi-Fi 凭据或客户端 IP；恢复出厂后清空旧日志并写入首条 `"factory_reset"`。审计日志持久化于 Encrypted NVS（`tls.storage_namespace`，默认 64 条环形槽位）；高危状态变更事件立即落盘，连续 `login_failure` 首条落盘后按 60 秒窗口在 RAM 聚合 `count` 写回以防止 Flash 磨损。

## 5. 受限本地身份恢复通道 HTTP 端点契约

当旧设备私钥丢失/缺失或证书已过期导致常规 HTTPS 不可用时，物理按键在 `READY`（含 HTTPS 锁定态）或 `WAITING_FOR_NETWORK` 下触发 `esp_cockpit_open_identity_recovery_window()` 开启强密码隔离 SoftAP（接入凭据由宿主应用传入该设备专属的 `recovery_ap_password`，本地恢复通道本身不采集远程恢复码）。进入恢复窗口时停止所有网卡上的常规 HTTPS/WSS 监听并复用唯一活动 Web 服务配额槽位；窗口关闭后销毁隔离 SoftAP 与 80 端口服务并返回 `WAITING_FOR_NETWORK` 重新评估网络就绪与身份状态。为避免过期/自签证书阻断恢复流程，该隔离恢复通道明确使用 **`http://192.168.4.1`（80 端口）**（由每台设备高熵 WPA2-PSK 密码与仅限 CSR/证书交换的最小界面保护，独立于常规管理面 HTTPS/HSTS，绝不构成常规管理面明文降级）。端口 80 恢复 `esp_http_server` **必须**通过 `esp_netif_get_netif_impl_name()` 将 `httpd_config_t.if_name` 显式绑定至 `"esp_cockpit_rec_ap"` SoftAP 接口（严禁监听 `0.0.0.0`，确保 `Config-B` 以太网 LAN 侧端口 80 不可达）。窗口期内**完全卸载 `/rpc` 与 `/rpc/ws`**，仅挂载以下白名单端点（所有恢复端点含 `GET /`、`GET /recovery/status`、`POST /recovery/*` 均强制校验 `Host: 192.168.4.1` 以防 DNS Rebinding；所有 `POST /recovery/*` 另强制校验精确 `Origin: http://192.168.4.1`；响应均附带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`X-Frame-Options: DENY` 及严格 `Content-Security-Policy`）：

| 方法与路径 | 请求要求 | 成功响应 | 行为与隔离约束 |
| :--- | :--- | :--- | :--- |
| `GET /` | 无请求体 + `Host: 192.168.4.1` | `200 OK` (`text/html; charset=utf-8`) | 返回固件内置极简本地恢复单页（仅含 CSR 下载与证书上传）。 |
| `GET /recovery/status` | 无请求体 + `Host: 192.168.4.1` | `200 OK` (`application/json`) | `{"active": true, "remainingSeconds": integer, "hasPendingCsr": boolean, "deviceHostname": string}`。 |
| `POST /recovery/csr` | 空对象 `{}` + `Host` + 校验 `Origin: http://192.168.4.1` | `200 OK` (`application/x-pem-file`) | 内部受 `maintenance_lock` 保护（锁被占用时返回 HTTP `503` + `{"error": "busy", ...}`）；本地已存在未消费 `pending_key` 时**幂等复用**该私钥重新签发 CSR（区别于 `esp_cockpit.cert.csr.generate` / `esp_cockpit_generate_csr()` 主动覆盖轮换 `pending_key`），无 `pending_key` 时新生成 ECDSA P-256 PKCS#10 CSR（附带 `Content-Disposition: attachment; filename="device.csr"`）；未消费 `pending_key` 持久化于 Encrypted NVS，支持跨恢复窗口重试或重启后完成证书导入。 |
| `POST /recovery/cert` | `application/x-pem-file` 或 `{"certPem": "..."}` + `Host` + `Origin: http://192.168.4.1` | `200 OK` (`{"imported": true}`) | 内部受 `maintenance_lock` 保护（锁被占用时返回 HTTP `503` + `{"error": "busy", ...}`）；依据 `ca_bundle_pem` 执行完整链/SAN/EKU/公钥与 `notAfter > notBefore` 校验（`trusted_utc=false` 时跳过当前时间比对）；校验失败返回 HTTP `422`，成功后原子切换并在发送响应后立即关闭恢复窗口与 SoftAP。 |
| `POST /recovery/cancel` | 空对象 `{}` + `Host` + 校验 `Origin: http://192.168.4.1` | `200 OK` (`{"closed": true}`) | 手动提前关闭恢复窗口并退出恢复模式。 |

## 6. 统一错误码与 HTTP 状态映射总表

### 6.1 传输层 HTTP 状态码映射（预分发与恢复端点）

| HTTP 状态码 | 适用场景 | 响应体约定 |
| :--- | :--- | :--- |
| `200 OK` | 所有已进入 JSON-RPC 分发的常规请求（含协议错误与业务错误），以及恢复端点成功响应 | 常规 RPC 返回标准 JSON-RPC `result` 或 `error` 信封 |
| `304 Not Modified` | 静态前端资源 `GET /` 请求的 `If-None-Match` 命中当前生效资源包的 `ETag`（`uncompressed_sha256`） | 空响应体，附带 `Cache-Control: no-cache`、`ETag` 及完整 `Content-Security-Policy` 哈希白名单头 |
| `400` / `405` / `415` | 非法 HTTP 报文、不支持的 HTTP 方法（如 `GET /rpc`）或错误的 `Content-Type` | 不分发 RPC；恢复端点返回 `{"error": "...", "message": "..."}` |
| `401 Unauthorized` | 常规管理 HTTP RPC 或 WS Upgrade 缺少、无效、已过期或已被 LRU 淘汰的 `esp_cockpit_session` Cookie | 不分发 RPC |
| `403 Forbidden` | 浏览器 `Origin` 不匹配，或状态变更请求缺少/错误 `X-CSRF-Token` | 不分发 RPC |
| `404 Not Found` | 未知路径，或本地身份恢复窗口期间访问 `/rpc`、`/rpc/ws` 等非白名单路径 | 恢复通道下隔离常规接口 |
| `413 Payload Too Large` | 请求体超过 `limits.maxRequestBytes` | 不分发 RPC |
| `422 Unprocessable Entity` | 恢复端点 `POST /recovery/cert` 证书校验失败（`cert_validation_failed`）或无待轮换 CSR（`no_pending_csr`） | `{"error": "<code>", "message": "<text>"}`；保留原身份不变 |
| `429 Too Many Requests` | 预分发层 KDF 全局速率限制、渐进冷却窗或并发/排队准入拒绝 | 不执行 KDF，不分发 RPC |
| `503 Service Unavailable` | Web 服务暂不可用、预分发全局缓冲不足，或恢复端点 `POST /recovery/csr`、`POST /recovery/cert` 遇 `maintenance_lock` 占用（`{"error": "busy", "message": "..."}`） | 不分发 RPC |

### 6.2 JSON-RPC 2.0 稳定错误码字典

标准协议码遵循 JSON-RPC 2.0（`-32700` 解析错误、`-32600` 无效请求、`-32601` 未知方法、`-32602` 无效参数、`-32603` 内部协议错误）。组件保留码固定如下，严禁重用或透传底层 `esp_err_t`：

| Code | 名称 | 触发条件与客户端处理建议 |
| ---: | :--- | :--- |
| `-32000` | `internal_error` | 组件内部错误，或应用回调返回未在声明区间内的错误码 |
| `-32001` | `unauthenticated` | 仅用于已分发认证方法中的凭据校验失败（即 `esp_cockpit.auth.login` 密码错误，或 `esp_cockpit.auth.password.change` 中 `currentPassword` 错误）；会话缺失/无效/过期统一在预分发层返回 HTTP `401` |
| `-32002` | `not_authorized` | 已认证但目标属性/操作拒绝访问 |
| `-32003` | `version_conflict` | `write` 的 `expectedVersion` 与设备当前版本不匹配（仅置于逐项 `items[].error` 中） |
| `-32004` | `not_found` | 未知 `clusterId`、未知 `operationId`（含重启后 RAM 记录丢失）或未知资源 |
| `-32005` | `resource_limit` | 响应超 `maxResponseBytes`、多路径超限、订阅数/预算超限或 Operation 满载 |
| `-32006` | `busy` | 应用回调等待队列满、参数字节预算不足、排队超时（`maxQueueWaitMs`），或设备维护锁（`maintenance_lock`）已被占用（如并发 `cert.csr.generate` / `cert.import` / `factory_reset` / `frontend_install_*`） |
| `-32007` | `rate_limited` | RPC 分发后检测到的非 KDF 操作速率限制（KDF 并发/排队/冷却窗拒绝在预分发层返 HTTP `429`） |
| `-32008` | `initialization_unavailable` | 设备尚未初始化且物理初始化窗口未开放，或设备已完成初始化 |
| `-32009` | `stale_cursor` | `schema.list` 游标绑定的 `schemaVersion` 已变更（客户端须刷新能力并重头分页） |
| `-32010` | `subscription_unavailable` | 订阅刷新子系统内部故障（提示实时更新暂不可用，不自动死循环重试） |
| `-32011` | `operation_timed_out` | 异步 Operation 超过 `maxOperationDurationMs` 运行上限 |
| `-32012` | `cert_validation_failed` | 导入证书链、SAN、ServerAuth EKU、有效期或公钥匹配校验失败（原证书保留） |
| `-32013` | `no_pending_csr` | 调用 `cert.import` 时设备本地不存在尚未消费的待轮换私钥 |
| `1..INT32_MAX` | 应用业务错误码 | 由各应用根描述符声明的互不重叠正整数区间；未知正整数码按通用业务失败提示 |

## 7. 资源上限（`limits`）字段字典

能力发现 `esp_cockpit.capabilities.get` 的 `limits` 对象必须完整包含以下 **38** 个正整数字段（与 C 结构体 `esp_cockpit_limits_config_t` 一一对应，实测生产阈值登记于 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)）：

| 协议字段名 | 单位与语义边界 |
| :--- | :--- |
| `maxHttpConnections`, `maxWebSocketConnections` | 并发短 HTTP 请求处理数上限、并发持续 WS 连接数上限 |
| `maxRequestBytes`, `maxResponseBytes`, `maxQueuedParameterBytes` | 单次请求/响应最大字节数、等待队列参数副本总字节预算 |
| `maxIdBytes`, `maxStringBytes`, `maxRawBytes`, `maxErrorMessageBytes`, `maxValueVersionBytes` | JSON-RPC `id`、普通字符串、解码后 `raw` 短二进制（默认 `1024 B`，满足 Base64 后 `<= maxStringBytes`）、错误提示、`version` 令牌的字节上限 |
| `maxStructFields`, `maxArrayItems`, `maxValueArenaBytes` | 单个 `struct` 最大字段数（默认 `16`）、单个 `array` 最大元素数（默认 `32`）、Context C 回调线性 Arena 字节预算（默认 `16384 B`） |
| `maxSchemaPageItems`, `maxMultiPathItems`, `maxQueuedRequests` | 单页 Schema 条目上限、单次多路径请求路径数上限、FIFO 等待队列槽位数 |
| `maxQueueWaitMs` | 请求在等待队列中的最长排队毫秒数（超时返回 `-32006`，不中断已开始回调） |
| `maxSubscriptionsPerConnection`, `maxSubscriptionsPerInstance`, `maxSubscriptionPaths` | 单连接订阅数、实例总订阅数、单订阅包含路径数上限 |
| `maxUpdatesPerSecondPerSubscription` | 单订阅每秒最大推送更新频率（超出时按路径合并为最新值） |
| `maxPendingNotificationBytesPerSubscription`, `maxPendingNotificationBytesPerConnection`, `maxPendingNotificationBytesPerInstance` | 单订阅、单连接、全实例待发通知缓冲字节硬上限 |
| `maxOperations`, `operationRetentionMs`, `maxOperationDurationMs` | 活动及终态 Operation 总容量、终态保留毫秒数、最长允许运行毫秒数 |
| `maxConcurrentPasswordVerifications`, `maxQueuedPasswordVerifications` | 并发密码 KDF 校验数、KDF 等待排队上限 |
| `maxLoginAttemptsPerMinute`, `loginFailureWindowMs`, `maxLoginDelayMs`, `maxSessions` | 全局每分钟登录尝试上限、失败计数窗口毫秒数、渐进延迟上限毫秒数、并发管理员会话上限（满载按 LRU 淘汰并 `4401` 断开关联 WSS） |
| `maxClusters`, `maxAttributesPerCluster`, `maxCommandsPerCluster`, `maxApplicationMethods`, `maxCapabilities` | 静态注册表各维度最大条目数量 |

## 8. 修订记录（RC 阶段）

* **v1.0-rc.1（文档评审修订）**：
  * **状态调整（Q1）**：文档状态调整为“候选冻结（RC）”，允许在骨架与首个实现阶段不升主版本修订并记录变更日志。
  * **会话失效与 `-32001` 边界统一（Q5）**：明确 HTTP RPC 与 WS Upgrade 携带缺失、无效、过期或被淘汰会话 Cookie 时一律在预分发层返回 HTTP `401`；`-32001` 收敛为仅用于 `auth.login` 与 `auth.password.change` 的密码凭据校验失败。
* **v1.0-rc.2（全量文档交叉评审修订）**：
  * **`Origin` 严格校验边界**：明确 `GET /` 静态页不要求 `Origin`，`POST /rpc` 与 `GET /rpc/ws` 必须携带 `Origin` 且严格匹配 `https://<device_hostname>[:<https_port>]`，缺失或不匹配返回 `403`。
  * **批量路径、分页与未初始化登录边界**：明确 `read`/`write`/`subscribe` 拒绝空数组或重复路径（`-32602`），`schema.list` 输出顺序与 `limit` 边界，以及未初始化状态调用 `auth.login` 直接返回 `-32008`。
  * **CSR 持久化、重载保活与审计顺序**：冻结 ECDSA P-256 CSR 与 `pending_key` NVS 持久化；明确 `cert.import` 重载监听保留 RAM 会话；明确 `audit.list` 按 `recordSeq` 升序分页。
* **v1.0-rc.3（BSP 冒烟与工程骨架准入评审修订）**：
  * **恢复端口 80 单网卡隔离（B-3）**：强制端口 80 恢复服务将 `httpd_config_t.if_name` 绑定至 `"esp_cockpit_rec_ap"` 并对所有恢复端点校验 `Host: 192.168.4.1`，防止 `Config-B` 以太网旁路暴露。
  * **`POST /rpc` 精确流水线与安全红线收口（M-3）**：冻结 `POST /rpc` 6 步判定顺序彻底解决 `401` vs `-32008` 冲突；弱密码拒绝列表仅作用于设置新密码（`auth.login` 与 `currentPassword` 不套用）；`maxLoginDelayMs` 强制采用非阻塞冷却窗；补齐 `auth.logout` 以 `4401` 断 WSS、常规 HTTPS 安全响应头与 TLS 1.2+ ECDHE+AEAD 基线、Token CSPRNG 熵/恒定时间比对/敏感缓冲清零；`cert.import` 重载使用 WS Close Code `1012`；`POST /recovery/csr` 纳入 `maintenance_lock` 且幂等复用 `pending_key`。
  * **批量校验与字段展开（M-3）**：明确 `read`/`write` 整条拒绝与逐项 `items[].error` 边界、`subscribe` 只写路径返 `-32002`、`429` vs `-32007` 分工，并展开 `maxPendingNotificationBytesPerConnection` / `PerInstance` 完整字段名。
* **v1.0-rc.4（Phase 0 阶段评审整改修订）**：
  * **修复 `POST /rpc` 步骤 5/6 顺序冲突**：将方法分发、前置状态校验（`-32008`）与参数/弱密码校验（`-32602`）前移至步骤 5；步骤 6 仅对需进入 Context B 执行 PBKDF2 的合法请求执行限速与准入（`429`），并明确 `auth.initialize` 仅受并发/排队槽位保护、不受 `login_failure` 冷却窗阻塞。
  * **锁冲突与表述精度**：补充 `maintenance_lock` 冲突映射（常规 RPC `-32006`、恢复端点 HTTP `503`）；修正 `bootId` 位宽表述、统一 `auth.logout` 参数为 `省略或 {}`，并限定 `maxStringBytes >= 4096` / `maxRequestBytes >= 8192` 仅在启用证书管理时强制。
* **v1.0-rc.5（Phase 0.5 评审门禁闭环修订）**：
  * **修复 `POST /rpc` Step 2 vs Step 3 通道绑定冲突（M-2）**：将 HTTP 通道绑定检查后移至 Step 5（Cookie `401` 与 CSRF `403` 门禁之后），杜绝未认证请求绕过 `401` 返回 `-32600`。
  * **补齐 Phase 1 `src/rpc` 与安全边界细节（M-4/m-1）**：明确 0 参数方法可省略 `params`、`Operation` 非终态/终态字段互斥、`schema.list` 错误码与 `maxBytes`/`enum` 输出、`capabilities.get` 字典序确定性、全路径密码去首尾 `0x20` 与 `0x20..0x7E` 校验、`subscribe` 未知路径 `-32004`、`audit.list.startSeq` 格式与恢复 `422` JSON 结构，并同步启用 `ENABLE_IDENTITY_RECOVERY_AP=y` 时的 `maxStringBytes >= 4096` / `maxRequestBytes >= 8192` 约束。
* **v1.0（正式冻结发布，2026-12-27）**：
  * 通过 `esp32s31`（`ESP-IDF v6.1.1`）双配置组件首版发布门禁（含 31 分钟实机空闲超时主动 `4401` 验证），文档状态由“候选冻结（RC）”正式晋升为“冻结规范（v1.0）”。
* **v1.1.0（正式冻结发布，2026-12-31，零存量窗口期统一升级）**：
  * **双键寻址与展示名**：`capabilities.get`、`schema.list`、`read`、`write`、`invoke`、`subscribe` 与 `subscription.report` 统一采用显式 `endpointId` + `clusterId`（支持可选 `endpointLabel` 与 `clusterLabel`），按 `(endpointId, clusterId)` ASCII 字典序排列。
  * **11 种数据类型与预检扩容**：扩展至 9 种标量（含 `integer.step`、`number.step`/`precision`、`int64`/`uint64` 十进制字符串 + `step`、`bitmap` 规范小写 `"0x..."` + 强制 `validMask` 校验、`raw` 严格 Base64 + 默认 `maxRawBytes = 1024`）及 2 种受限组合（`struct`/`array`，最大嵌套深度 `<= 2`，禁 `array<array>` 与顶层 `default`）；JSON 预检上限由 `512` token 提升至 `1024` token（深度仍为 `16`）；`limits` 字典由 34 项增至 38 项（新增 `maxRawBytes`、`maxStructFields`、`maxArrayItems`、`maxValueArenaBytes`）。