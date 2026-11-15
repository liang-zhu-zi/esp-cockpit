# ESP-Cockpit 线协议与错误码契约（v1.0 统一冻结版）

> **文档状态**：冻结规范（统一整合版，适用于 JSON-RPC 应用协议版本 `protocolVersion: {"major": 1, "minor": 0}`）。
>
> **文档定位**：本文档是 ESP-Cockpit 前后端联调、通用 WebUI 及外部客户端实现的**唯一权威线协议参考**，合并了原《最小互操作基线》《JSON-RPC 协议契约》与《设备身份、恢复与审计线协议契约》中的所有传输规则、方法定义、通知信封、稳定错误码与 `limits` 字典。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与安全边界：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 嵌入式 C 集成与回调契约：[02-spec-c-api.md](./02-spec-c-api.md)
> * 通用 WebUI 渲染与状态机：[04-spec-webui.md](./04-spec-webui.md)
> * 实测资源阈值与支持矩阵：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

---

## 1. 传输通道、协议信封与版本规则

### 1.1 传输端点与安全边界

| 通道类型 | 固定路径 | 承载协议与方法 | 访问与安全前提 |
| :--- | :--- | :--- | :--- |
| **常规 HTTP RPC** | `POST /rpc` | 单条 JSON-RPC 2.0 请求/响应（`Content-Type: application/json; charset=utf-8`） | 强制 HTTPS；校验会话 Cookie、精确 `Origin`；除只读查询及登录/初始化外强制校验 `X-CSRF-Token` |
| **常规 WebSocket** | `GET /rpc/ws` (Upgrade) | 双向 JSON-RPC 2.0 请求/响应及服务端主动 Notification | 强制 WSS；Handshake 校验会话 Cookie 与精确 `Origin`；服务端保活 Ping/Pong 不续期管理员会话 |
| **静态前端资源** | `GET /` 等静态路径 | 单页 gzip 压缩前端资源包 | 强制 HTTPS（常规运行与初始化窗口期） |
| **受限本地身份恢复** | `GET /`, `GET /recovery/*`, `POST /recovery/*` | 仅限本地 CSR 导出与签发证书导入（见第 6 节） | 仅在物理触发后的隔离强密码 SoftAP 窗口期内开放；窗口期内关闭 `/rpc` 与 `/rpc/ws` |

### 1.2 JSON-RPC 2.0 信封与严格校验规则

1. **协议版本标识**：在能力发现 `protocolVersion` 中表示为 `{"major": 1, "minor": 0}`（非负整数）。主版本 `major` 变更代表破坏性变更；向后兼容的新增方法、可选能力或响应字段递增 `minor`。客户端与设备 `major` 不一致时禁止发起状态变更 RPC。
2. **请求关联 `id` 约束**：
   * 所有客户端发往设备的方法调用**必须**携带非空字符串 `id`，其 UTF-8 字节长度不得超过 `limits.maxIdBytes`。
   * 同一 WebSocket 连接上所有尚未收到响应的在途请求必须使用互不相同的 `id`；若收到与在途请求重复的 `id`，设备不得执行第二个请求，记录本地诊断并立即关闭该连接。
   * **禁止特性**：首版不接受 JSON-RPC Batch 数组、位置参数数组（`params` 必须为命名对象或规定的可省略对象）以及 `id: null`。
   * **客户端 Notification 处理**：若客户端发送无 `id` 的消息，服务端将其视为 JSON-RPC Notification 直接丢弃、不执行方法、不返回错误信封（连接保持可用）。
3. **严格输入与宽松输出**：
   * 服务端严格拒绝未知请求字段、缺少必填字段或类型错误（返回 `-32602`），严禁静默截断字符串或忽略多余字段。除明确允许省略的 `params` 外，`params: null` 不等同于 `{}`。
   * 服务端成功结果位于 `result`，RPC 失败位于 `error: {"code": integer, "message": string}`（首版不发送 `error.data`）。客户端必须忽略响应中不认识的新增扩展字段。
4. **数据类型与大整数约定**：
   * 协议标量类型限于 `boolean`、有符号 32 位 `integer`（`-2147483648..2147483647`）、有限 `number`（拒绝 `NaN`/`Infinity`）、合法 UTF-8 `string`（字节数受 `limits.maxStringBytes` 及字段 `maxBytes` 约束）及 Schema 允许时的 `null`。
   * **64 位整数编码约定**：为避免浏览器 IEEE-754 双精度浮点数（53 位尾数）发生精度丢失，所有 64 位无符号/有符号序列号、计数与时间戳（`sequence`、`recordSeq`、`droppedCount`、`bootId`、`uptimeMs`、`notBeforeUnix`、`notAfterUnix`、`utcTimestamp`）在 JSON 中统一编码为**十进制整数字符串**。

---

## 2. 认证、会话管理与安全窗口规则

### 2.1 单管理员与物理初始化窗口

* **账户模型**：设备不设用户名、访客或角色（RBAC），全局仅有一个本地管理员身份，允许该身份建立多个并发会话；不内置共享默认密码。
* **10 分钟物理初始化窗口**：
  * 未初始化的设备拒绝任何常规管理与业务 RPC（返回 `-32008` `initialization_unavailable`）。
  * 用户触发设备物理按键开启初始化窗口后，窗口持续 **10 分钟**；期间仅开放 `esp_cockpit.auth.status`、`esp_cockpit.auth.initialize` 与 `esp_cockpit.auth.login`。
  * 窗口期内仅允许**首个合法客户端**原子完成 `esp_cockpit.auth.initialize`，成功后窗口立即关闭并派发审计事件；超时未完成则自动关闭，重新开放须再次物理触发。
* **密码规范化与强度规则**：`auth.initialize`、`auth.login` 与 `auth.password.change` 的新密码在去除首尾 ASCII 空格（`0x20`）后，必须为 **12–128 字节**可打印 ASCII 字符（保留内部空格，拒绝控制字符，超限明确报错不截断），且不得命中固件内置离线弱密码拒绝列表。
* **抗暴力破解与 KDF 保护**：在执行高成本密码 KDF（如 Argon2id / PBKDF2）前实施全局限速与并发/排队准入限制；准入拒绝在预分发层直接返回 HTTP `429`（不消耗 KDF 资源）；已分发后的速率限制返回 `-32007`；失败登录采用渐进式延迟，但**绝不永久锁定**唯一管理员。

### 2.2 会话 Cookie、CSRF 与生命周期

* **Cookie 属性**：登录或初始化成功时旋转会话 ID，下发 host-only Cookie `esp_cockpit_session`（`Path=/; Secure; HttpOnly; SameSite=Strict`），并在 RPC `result.csrfToken` 返回 CSRF 令牌（前端仅保存在 JS 内存变量中，禁止写入 Web Storage）。
* **CSRF 与 Origin 豁免矩阵**：
  * **所有**浏览器 HTTP 请求（含只读查询）与 WebSocket 握手均须精确校验 `Origin`（匹配 scheme/host/port，不匹配返回 HTTP `403`）。
  * 除 `auth.status`、`auth.initialize`、`auth.login` 以及只读查询方法（`auth.session.get`、`capabilities.get`、`schema.list`、`read`、`operation.get`、`cert.info.get`、`audit.list`）外，所有具有状态变更语义的 HTTP `POST /rpc` 请求（`auth.logout`、`auth.password.change`、`write`、`invoke`、应用自定义 `method`、`cert.csr.generate`、`cert.import`）**必须**携带匹配的 `X-CSRF-Token` 请求头（缺失或不匹配返回 HTTP `403`）。
* **会话过期与全局撤销**：
  * 会话存储在易失 RAM 中，**设备任何重启后全部失效**。
  * 会话在**空闲 30 分钟**或**绝对存续 24 小时**后失效。仅成功的用户发起 RPC 业务/操作请求重置空闲计时器；WebSocket Ping/Pong、`auth.session.get`、后台 `operation.get` 轮询与自动重连**不续期**。
  * 调用 `auth.logout` 撤销当前会话并下发 `Max-Age=0` 清除 Cookie；调用 `auth.password.change` 或执行物理恢复出厂时，**立即撤销全部活动会话并关闭所有关联 WebSocket 连接**。

---

## 3. 核心 JSON-RPC 方法契约

能力发现的 `methods` 列表必须按 ASCII 字典序报告当前实例实际启用的方法。所有方法响应均须附带 `Cache-Control: no-store`。

### 3.1 认证与会话管理方法

| 方法名 | 鉴权与 CSRF 要求 | 请求 `params` | 成功 `result` |
| :--- | :--- | :--- | :--- |
| `esp_cockpit.auth.status` | 公开（校验 `Origin`，免 Cookie/CSRF） | 省略或 `{}` | `{"initialized": boolean, "initializationAvailable": boolean}` |
| `esp_cockpit.auth.initialize` | 需物理初始化窗口开放（校验 `Origin`，免 Cookie/CSRF） | `{"password": string}` | `{"csrfToken": string}`（同时下发 `Set-Cookie`） |
| `esp_cockpit.auth.login` | 公开（校验 `Origin`，免 Cookie/CSRF） | `{"password": string}` | `{"csrfToken": string}`（同时下发 `Set-Cookie`） |
| `esp_cockpit.auth.session.get` | 需有效会话 Cookie + `Origin`（免 CSRF，不重置空闲计时） | 省略或 `{}` | `{"authenticated": true, "csrfToken": string}`（用于页面 F5 刷新后恢复内存 CSRF 令牌） |
| `esp_cockpit.auth.logout` | 需有效会话 Cookie + `Origin` + `X-CSRF-Token` | `{}` | `{"loggedOut": true}`（下发 `Max-Age=0` 清除 Cookie） |
| `esp_cockpit.auth.password.change` | 需有效会话 Cookie + `Origin` + `X-CSRF-Token` | `{"currentPassword": string, "newPassword": string}` | `{"changed": true}`（清除当前 Cookie 并撤销全设备所有会话与 WS） |

### 3.2 能力发现与 Schema 分页方法

本节方法要求**已认证管理员会话**（免 CSRF）。

#### `esp_cockpit.capabilities.get`

* **请求 `params`**：省略或 `{}`。
* **成功 `result`**（必须在单次响应中完整返回，超出 `limits.maxResponseBytes` 直接返回 `-32005`，严禁分页或截断）：

  ```json
  {
    "protocolVersion": { "major": 1, "minor": 0 },
    "methods": [
      "com.acme.greenhouse.calibrate",
      "esp_cockpit.audit.list",
      "esp_cockpit.auth.initialize"
    ],
    "capabilities": [
      "com.acme.greenhouse.telemetry",
      "esp_cockpit.cert_management",
      "esp_cockpit.security_audit"
    ],
    "clusters": [
      { "id": "room1/temperature", "schemaVersion": 1 }
    ],
    "limits": {
      "maxHttpConnections": 5
    }
  }
  ```

  * `methods`、`capabilities`、`clusters` 均按标识符 ASCII 字典序排列；未编译或未启用的功能完全省略。

#### `esp_cockpit.schema.list`

* **请求 `params`**：`{"clusterId": string, "limit": integer, "cursor"?: string}`（`1 <= limit <= limits.maxSchemaPageItems`）。
* **成功 `result`**：
  
  ```json
  {
    "clusterId": "room1/temperature",
    "schemaVersion": 1,
    "items": [
      {
        "kind": "attribute",
        "id": "target_temp",
        "type": "number",
        "access": ["read", "write"],
        "nullable": false,
        "minimum": 5.0,
        "maximum": 40.0,
        "unit": "°C",
        "label": "Target Temperature",
        "default": 22.5
      }
    ],
    "nextCursor": "opaque_cursor_or_null"
  }
  ```
  
  * **Schema 条目约束**：
    * `attribute`：必填 `kind`、`id`、`type`（`boolean` | `integer` | `number` | `string` | `enum`）、`access`（`["read"]` | `["write"]` | `["read", "write"]`）、`nullable`。可选 `minimum`、`maximum`、`maxBytes`、`enumValues`（非空字符串数组）、`enumLabels`（与 `enumValues` 等长）、`label`、`unit`、`default`（仅作 UI 建议，绝不隐式写入）。
    * `command` 与 `method`：必填 `kind`、`id`（`command` 为 Cluster 内局部标识，`method` 为完整应用 RPC 方法名）、`arguments`（对象数组，每项含 `id`、`type`、`required`、`nullable` 及可选约束/元数据）、`result`（类型描述对象，无业务返回值时为 `{"type": "null", "nullable": true}`）、`retrySafe`（布尔值，缺失或未知一律视为 `false`）。
  * 若游标对应的 `schemaVersion` 已变更，服务端返回 `-32009`（`stale_cursor`）。

### 3.3 通用数据模型交互与长操作方法

本节方法均要求**已认证管理员会话**；`write`、`invoke` 及应用专用 `method` 经 HTTP 调用时必须携带 `X-CSRF-Token`。

| 方法名 | 请求 `params` | 成功 `result` | 关键语义约束 |
| :--- | :--- | :--- | :--- |
| `esp_cockpit.read` | `{"items": [{"path": {"clusterId": string, "attributeId": string}}]}` | `{"items": [{"path": {...}, "status": "ok"|"error", "value"?: any, "version"?: string, "error"?: {"code", "message"}}]}` | `1 <= items.length <= limits.maxMultiPathItems`，禁止重复路径。逐项 best-effort，不保证跨路径原子快照。**只写属性**仅返回 `version`，严禁返回 `value`。 |
| `esp_cockpit.write` | `{"items": [{"path": {...}, "value": any, "expectedVersion": string}]}` | `{"items": [{"path": {...}, "status": "ok"|"error", "version"?: string, "error"?: {"code", "message"}}]}` | 逐项校验权限、Schema 约束与 `expectedVersion`；版本过期返回逐项 `-32003`；仅实际值改变时推进 `version`；允许部分成功。 |
| `esp_cockpit.invoke` | `{"clusterId": string, "commandId": string, "arguments": object}` | 同步完成：`{"status": "completed", "result": any}`<br>异步长操作：`{"status": "accepted", "operationId": string}` | 区分省略的可选参数与显式 `null`；不自动填充 `default`。应用专用 `method` 直接作为顶层 `method` 调用，返回同款信封。 |
| `esp_cockpit.subscribe` | `{"items": [{"path": {...}}]}` | `{"subscriptionId": string, "items": [{"path": {...}, "value": any, "version": string, "sequence": "1"}]}` | **仅限 WebSocket**。全有或全无（任一路径不可读/不存在/只写则整体拒绝）。成功响应保证先于首条推送通知发出。 |
| `esp_cockpit.unsubscribe` | `{"subscriptionId": string}` | `{"removed": boolean}` | **仅限 WebSocket**。对格式有效但不存在/已终止的 ID 返回 `{"removed": false}`（幂等 no-op）。 |
| `esp_cockpit.operation.get` | `{"operationId": string}` | `{"operationId": string, "state": "queued"|"running"|"succeeded"|"failed", "progress": null|{"completed": int, "total": int}, "result": any, "error": null|{"code", "message"}}` | Operation 仅驻留 RAM，重启后返回 `-32004`。超时后标记 `failed`（`-32011`）。活动项不可驱逐，容量满时仅回收最旧终态。 |

### 3.4 服务端推送通知（仅限 WebSocket，无 `id` 字段）

* **`esp_cockpit.subscription.report`**：
  
  ```json
  {
    "jsonrpc": "2.0",
    "method": "esp_cockpit.subscription.report",
    "params": {
      "subscriptionId": "sub_1",
      "updates": [
        {
          "path": { "clusterId": "room1/temperature", "attributeId": "current_temp" },
          "value": 23.4,
          "version": "18",
          "sequence": "4"
        }
      ]
    }
  }
  ```

  * `sequence` 为按路径独立递增的无符号十进制整数字符串（从 `"1"` 开始）。慢客户端触发更新合并时允许跳号，客户端忽略 `<= lastSeq` 的旧通知。

* **`esp_cockpit.subscription.terminated`**：
  
  ```json
  {
    "jsonrpc": "2.0",
    "method": "esp_cockpit.subscription.terminated",
    "params": {
      "subscriptionId": "sub_1",
      "reason": "resource_limit"
    }
  }
  ```

  * `reason` 固定为 `"resource_limit"`（单订阅待发字节持续超限）或 `"read_failed"`（后台刷新读取失败）。

---

## 4. 设备证书轮换与安全审计 RPC 契约

本节方法属于首版内建安全核心能力，挂载在常规 HTTPS/WSS 端点上，要求**已认证管理员会话**；状态变更方法需携带 `X-CSRF-Token`。启用后在能力发现 `capabilities` 中声明 `"esp_cockpit.cert_management"` 与 `"esp_cockpit.security_audit"`。

| 方法名 | 鉴权与 CSRF | 请求 `params` | 成功 `result` 与核心规则 |
| :--- | :--- | :--- | :--- |
| `esp_cockpit.cert.info.get` | 会话 + `Origin`（免 CSRF） | 省略或 `{}` | `{"subjectCn": string, "sanDns": string, "notBeforeUnix": string, "notAfterUnix": string, "timeTrusted": boolean, "isExpired": boolean, "expiryWarning": boolean, "hasPendingCsr": boolean}`<br>当 `timeTrusted == false` 时，`isExpired` 与 `expiryWarning` 固定为 `false`。 |
| `esp_cockpit.cert.csr.generate` | 会话 + `Origin` + `X-CSRF-Token` | 省略或 `{}` | `{"csrPem": string, "hasPendingCsr": true}`<br>在设备本地生成新私钥与 PKCS#10 CSR（私钥永不导出）；重复调用覆盖未消费的待轮换私钥，不影响当前活动 TLS 证书。 |
| `esp_cockpit.cert.import` | 会话 + `Origin` + `X-CSRF-Token` | `{"certPem": string}` | `{"imported": true, "notBeforeUnix": string, "notAfterUnix": string}`<br>校验待轮换私钥存在（否则 `-32013`）、CA 链、SAN 匹配 `device_hostname`、TLS Server Auth EKU、有效期及公钥匹配（失败返回 `-32012` 并保留旧证书）；成功后原子切换并记录 `cert_rotated` 审计。 |
| `esp_cockpit.audit.list` | 会话 + `Origin`（免 CSRF） | `{"startSeq"?: string, "limit": integer}` | `{"items": [{"recordSeq": string, "bootId": string, "uptimeMs": string, "utcTimestamp": string|null, "timeValid": boolean, "actor": "admin"|"unauthenticated", "eventType": string, "count": integer}], "nextStartSeq": string|null, "droppedCount": string}`<br>`startSeq` 省略或 `"0"` 表示从当前最旧保留记录开始。`timeValid == false` 时 `utcTimestamp` 固定为 `null`。**严禁记录密码、Token、恢复码或客户端 IP**。 |

* `audit.list` 的 `eventType` 枚举固定为：`"init"`、`"login_success"`、`"login_failure"`、`"logout"`、`"password_changed"`、`"session_revoked"`、`"cert_rotated"`、`"recovery_window"`、`"factory_reset"`。

---

## 5. 受限本地身份恢复通道 HTTP 端点契约

当旧设备私钥丢失/损坏或证书过期导致常规 HTTPS 不可建立连接时，用户通过物理按键开启受设备独立强密码保护的隔离 SoftAP 恢复窗口。窗口期内**不挂载** `/rpc`、`/rpc/ws` 及登录接口（一律返回 `404`），不收集恢复码或远程账户凭据，所有响应均携带 `Cache-Control: no-store`、`X-Content-Type-Options: nosniff`、`X-Frame-Options: DENY` 及限制性 CSP：

| HTTP 方法与路径 | 请求要求 | 成功响应 | 职责与安全行为 |
| :--- | :--- | :--- | :--- |
| `GET /` | 无请求体 | `200 OK` (`text/html; charset=utf-8`) | 返回固件内置的极简身份恢复单页（仅含 CSR 下载与证书上传界面）。 |
| `GET /recovery/status` | 无请求体 | `200 OK` (`application/json`) | `{"active": true, "remainingSeconds": integer, "hasPendingCsr": boolean, "deviceHostname": string}` |
| `POST /recovery/csr` | `{}` (`application/json`)；校验 `Origin` 匹配 SoftAP 主机 | `200 OK` (`application/x-pem-file`) | 生成本地密钥与 CSR（若已有未消费的 `hasPendingCsr` 则**幂等返回**同一 CSR，防止误刷新页面导致刚下载的 CSR 失效），附带 `Content-Disposition: attachment; filename="device.csr"`。 |
| `POST /recovery/cert` | `application/x-pem-file` 或 `application/json` (`{"certPem": "..."}`)；校验 `Origin` | `200 OK` (`application/json`) `{"imported": true}` | 执行与 `esp_cockpit.cert.import` 相同的完整校验；成功后原子切换身份、记录 `cert_rotated` 审计，并在响应发送后立即关闭恢复窗口与 SoftAP。 |
| `POST /recovery/cancel` | `{}` (`application/json`)；校验 `Origin` | `200 OK` (`application/json`) `{"closed": true}` | 手动提前退出恢复模式并关闭 SoftAP。 |

* **恢复端点 HTTP 错误码**：`400` (`invalid_request`)、`403` (`forbidden_origin`)、`404` (`not_found`)、`405` (`method_not_allowed`)、`413` (`payload_too_large`)、`415` (`unsupported_media_type`)、`422` (`cert_validation_failed` 或 `no_pending_csr`)、`429` (`rate_limited`)。

---

## 6. 稳定错误码与 HTTP 状态映射总表

### 6.1 传输层（预分发）HTTP 状态码映射

在请求进入 JSON-RPC 分发器之前发生的传输、认证或准入失败，直接返回对应 HTTP 状态码（**不包装为 JSON-RPC 信封**）：

| HTTP 状态码 | 触发场景 |
| :--- | :--- |
| `200 OK` | 请求已成功进入 JSON-RPC 分发器处理（**即使返回 JSON-RPC `error` 对象也必须使用 HTTP `200`**） |
| `400 Bad Request` | 非法 HTTP 报文格式 |
| `401 Unauthorized` | 访问受保护 RPC 或 `/rpc/ws` Upgrade 时缺少有效管理员会话 Cookie 或会话已过期/被撤销 |
| `403 Forbidden` | `Origin` 请求头缺失或不匹配；状态变更 HTTP 请求缺少或携带错误的 `X-CSRF-Token` |
| `404 Not Found` | 访问未定义路径，或在本地身份恢复窗口内访问 `/rpc` 等常规管理路径 |
| `405 Method Not Allowed` | 对 `POST /rpc` 使用 `GET` 等不支持的 HTTP 方法 |
| `413 Payload Too Large` | HTTP 请求体字节数超过 `limits.maxRequestBytes` |
| `415 Unsupported Media Type` | `POST /rpc` 未指定 `application/json` |
| `429 Too Many Requests` | 登录准入限速器在执行密码 KDF 前拒绝请求 |
| `503 Service Unavailable` | Web 服务暂不可用或预分发系统资源不足 |

### 6.2 JSON-RPC 标准错误码与组件保留错误码（`-32000..-32013`）

禁止重用或修改以下任何错误码的语义；底层 `esp_err_t` 错误码严禁直接透传给客户端：

| 错误码 | 名称 | 归属层级 | 触发条件与客户端处理规则 |
| ---: | :--- | :--- | :--- |
| `-32700` | `Parse error` | JSON-RPC 标准 | 非法 JSON 语法 |
| `-32600` | `Invalid Request` | JSON-RPC 标准 | 非法 JSON-RPC 2.0 信封、非字符串/超长 `id`、Batch 数组或位置参数 |
| `-32601` | `Method not found` | JSON-RPC 标准 | 请求未在当前实例启用或未注册的方法 |
| `-32602` | `Invalid params` | JSON-RPC 标准 | 未知参数字段、缺少必填参数、类型/范围/字节超限、多路径重复路径、非法分页 `limit` |
| `-32603` | `Internal error` | JSON-RPC 标准 | JSON-RPC 协议层内部异常 |
| `-32000` | `internal_error` | 组件保留 | 组件内部错误、应用回调返回未声明区间外的错误码，或只写属性读取意外返回 `value` |
| `-32001` | `unauthenticated` | 组件保留 | 登录凭据校验失败（密码错误或命中弱密码拒绝列表），或 WS 会话失效 |
| `-32002` | `not_authorized` | 组件保留 | 已认证但无权访问目标属性（如读取无写入权限的只写属性版本）或操作 |
| `-32003` | `version_conflict` | 组件保留 | `write` 携带的 `expectedVersion` 与设备当前版本不匹配（**仅用于多路径 `write` 逐项错误**） |
| `-32004` | `not_found` | 组件保留 | 目标 `clusterId`、`attributeId`、`commandId` 或 `operationId` 不存在（含重启后查询旧 Operation） |
| `-32005` | `resource_limit` | 组件保留 | 能力发现响应超限、多路径条目超限、订阅数/字节超限、Operation 槽位满或 PEM 字符串超限 |
| `-32006` | `busy` | 组件保留 | 应用回调等待队列满、排队参数字节预算不足，或排队等待超过 `maxQueueWaitMs`（客户端不得自动重试） |
| `-32007` | `rate_limited` | 组件保留 | RPC 分发后触发的操作或认证速率限制 |
| `-32008` | `initialization_unavailable` | 组件保留 | 物理初始化窗口未开放/已关闭（调用 `auth.initialize`），或设备尚未初始化（调用 `auth.login` 或业务 RPC） |
| `-32009` | `stale_cursor` | 组件保留 | `schema.list` 游标绑定的 `schemaVersion` 已发生变化（客户端须重新拉取 `capabilities.get` 后重头分页） |
| `-32010` | `subscription_unavailable` | 组件保留 | 设备订阅刷新子系统发生内部故障，暂不可建立订阅（客户端须提示实时同步不可用，禁止死循环重试） |
| `-32011` | `operation_timed_out` | 组件保留 | 异步长操作超过 `limits.maxOperationDurationMs` 运行期限 |
| `-32012` | `cert_validation_failed` | 组件保留 | 导入的证书链、SAN 主机名、TLS Server Auth 用途、有效期或公钥匹配校验失败（原有效证书保持不变） |
| `-32013` | `no_pending_csr` | 组件保留 | 调用 `cert.import` 时设备本地不存在尚未消费的待轮换私钥 |
| `1..2147483647` | 应用业务错误码 | 应用命名空间 | 由各应用在 `[app_error_first, app_error_last]` 声明的不重叠正整数业务错误码 |

---

## 7. `limits` 能力发现字段字典

`esp_cockpit.capabilities.get` 返回的 `limits` 对象必须完整包含以下 33 个字段（与 C 结构体 `esp_cockpit_limits_config_t` 1:1 对应），所有值均为设备当前实际生效的**有限正整数**（`0`、负数或 `null` 均非法；具体实测数值见 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)）：

| JSON 字段名 | 对应 C 字段名 | 单位与语义说明 |
| :--- | :--- | :--- |
| `maxHttpConnections` | `max_http_connections` | 同时处理的短 HTTP 连接/请求上限 |
| `maxWebSocketConnections` | `max_websocket_connections` | 同时维持的活动 WebSocket 连接上限 |
| `maxRequestBytes` | `max_request_bytes` | 单次 HTTP 请求体或单帧 WS 消息最大字节数 |
| `maxResponseBytes` | `max_response_bytes` | 单次 RPC 响应最大字节数（含 `capabilities.get` 完整响应） |
| `maxQueuedParameterBytes` | `max_queued_parameter_bytes` | 实例级等待队列中所有已拷贝请求参数的总字节预算 |
| `maxIdBytes` | `max_id_bytes` | JSON-RPC 请求 `id` 及标识符的 UTF-8 字节上限 |
| `maxStringBytes` | `max_string_bytes` | 协议普通字符串默认 UTF-8 字节上限 |
| `maxErrorMessageBytes` | `max_error_message_bytes` | `error.message` 错误提示 UTF-8 字节上限 |
| `maxValueVersionBytes` | `max_value_version_bytes` | 属性运行期不透明 `version` 字符串 UTF-8 字节上限 |
| `maxSchemaPageItems` | `max_schema_page_items` | 单次 `schema.list` 分页最大返回条目数 |
| `maxMultiPathItems` | `max_multi_path_items` | 单条 `read` / `write` / `subscribe` 请求允许的最大路径数 |
| `maxQueuedRequests` | `max_queued_requests` | 实例级应用回调等待队列最大排队请求数（不含正在执行项） |
| `maxQueueWaitMs` | `max_queue_wait_ms` | 请求在等待队列中的最长排队毫秒数（超时返回 `-32006`） |
| `maxSubscriptionsPerConnection` | `max_subscriptions_per_connection` | 单条 WebSocket 连接允许创建的活动订阅数上限 |
| `maxSubscriptionsPerInstance` | `max_subscriptions_per_instance` | 整个组件实例允许的活动订阅总数上限 |
| `maxSubscriptionPaths` | `max_subscription_paths` | 单个订阅允许包含的最大路径数 |
| `maxUpdatesPerSecondPerSubscription` | `max_updates_per_second_per_subscription` | 单个订阅每秒最大推送更新频率（超出按路径合并最新值） |
| `maxPendingNotificationBytesPerSubscription` | `max_pending_notification_bytes_per_subscription` | 单个订阅待发送通知缓冲字节上限（持续超限终止该订阅） |
| `maxPendingNotificationBytesPerConnection` | `max_pending_notification_bytes_per_connection` | 单条 WS 连接所有订阅待发送通知总字节上限（超限关闭连接） |
| `maxPendingNotificationBytesPerInstance` | `max_pending_notification_bytes_per_instance` | 整个实例待发送通知总字节预算上限 |
| `maxOperations` | `max_operations` | 内存中活动及已保留终态 `Operation` 记录总数上限 |
| `operationRetentionMs` | `operation_retention_ms` | 终态 `Operation` 记录在内存中的最长保留毫秒数 |
| `maxOperationDurationMs` | `max_operation_duration_ms` | 单个异步长操作最长允许执行毫秒数（超时标记 `-32011`） |
| `maxConcurrentPasswordVerifications` | `max_concurrent_password_verifications` | 全局同时执行的密码 KDF 计算任务上限 |
| `maxQueuedPasswordVerifications` | `max_queued_password_verifications` | 全局等待执行密码 KDF 的排队请求上限 |
| `maxLoginAttemptsPerMinute` | `max_login_attempts_per_minute` | 设备全局每分钟允许的登录尝试次数上限 |
| `loginFailureWindowMs` | `login_failure_window_ms` | 连续登录失败计数统计窗口（毫秒） |
| `maxLoginDelayMs` | `max_login_delay_ms` | 连续登录失败触发渐进式延迟的封顶毫秒数 |
| `maxClusters` | `max_clusters` | 实例允许注册的最大 Cluster 数量 |
| `maxAttributesPerCluster` | `max_attributes_per_cluster` | 单个 Cluster 允许注册的最大属性数量 |
| `maxCommandsPerCluster` | `max_commands_per_cluster` | 单个 Cluster 允许注册的最大命令数量 |
| `maxApplicationMethods` | `max_application_methods` | 应用允许注册的最大专用 RPC 方法数量 |
| `maxCapabilities` | `max_capabilities` | 实例允许声明的最大 `capabilities` 标识数量 |
