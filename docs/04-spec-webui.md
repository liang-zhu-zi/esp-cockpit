# ESP-Cockpit 通用 WebUI 交互与资源打包规范

> **文档状态**：**冻结规范（v1.0 / 组件 v1.1.0 正式基准）**（适用于通用 WebUI 及前端构建工具，Endpoint 分组、11 类型渲染与 WCAG 2.2 AA 约束已完成实机闭环并正式冻结）。
>
> **文档定位**：本文档是 ESP-Cockpit Web 前端开发与构建打包的**唯一权威参考**，合并了原《通用 WebUI 交互与 Schema 渲染补充规范》与《需求与初步设计》第 6.4 节中的前端加载优先级、单文件 Gzip `FEXTRA` 签名格式、解压防炸弹保护及版本兼容回退规则。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与安全边界：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 线协议与错误码契约：[03-spec-wire-protocol.md](./03-spec-wire-protocol.md)
> * 浏览器信任矩阵与无障碍验收：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

## 1. 前端资源分层加载与单文件 Gzip 签名规范

### 1.1 三级资源优先级与回退链

ESP-Cockpit 前端以**自包含的单页 HTML（内联单一确定性 `<script>`、单一 `<style>`、内联 SVG 图标与离线 i18n 字典）**构建，并打包为带有 `FEXTRA` Manifest 的单一 `.gz` 文件。设备运行时的加载优先级如下：

$$\text{Flash 文件系统签名资源包（如 } \texttt{/spiffs/webui.gz}\text{）} > \text{应用编译期嵌入资源} > \text{组件默认内置资源}$$

* **构建期二选一注入（CMake / Kconfig 契约）**：
  * 组件提供 Kconfig 开关 `CONFIG_ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI`（`bool`，默认 `n`）及路径配置 `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH`（`string`，相对于 `${CMAKE_SOURCE_DIR}`）；同时支持宿主应用在主工程 `CMakeLists.txt` 中设置缓存变量 `ESP_COCKPIT_CUSTOM_WEBUI_GZ`。**联动优先级**：若 `ESP_COCKPIT_CUSTOM_WEBUI_GZ` 非空（相对路径以 `${CMAKE_SOURCE_DIR}` 为基准），则自动启用自定义前端并覆盖 Kconfig 配置；否则当 `CONFIG_ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI=y` 时使用 `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH`；两者均未启用时使用组件预构建默认包 `assets/webui_default.gz`。
  * **默认内置 WebUI 技术栈与分发约定**：组件内置通用 WebUI 采用 **Preact + TypeScript + Vite 单文件构建 + `tools/pack_webui.py`**，并在组件仓库中提交经 CI 校验源码一致性的预构建默认资源包（`assets/webui_default.gz`），确保 ESP-IDF C 固件开发与编译期不依赖 Node.js。
  * **固定链接符号与跳过默认资源**：由组件 `cmake/webui_embed.cmake` 通过 `CMAKE_CONFIGURE_DEPENDS` 追踪源 `.gz` 文件变更，统一拷贝至构建目录固定路径 `${CMAKE_CURRENT_BINARY_DIR}/webui_embedded.gz`，再调用 `target_add_binary_data` 嵌入（C 端恒定引用 `_binary_webui_embedded_gz_start` / `_end`，避免符号名随自定义文件名漂移），同时**跳过组件默认前端资源的链接**，避免两份资源同时占用固件 Flash。
  * **构建期前置校验（零外部依赖）**：CMake 配置阶段须采用纯 CMake `file(READ ... HEX)` 执行存在性与头部校验（不依赖 Node.js 或第三方 Python `cryptography`）——若指定文件不存在、为空、前 2 字节不等于 Gzip 魔数（`0x1F 0x8B`）或缺少合法 `FEXTRA` Manifest 头（`FLG.FEXTRA = 1`、`'E''C'` 与 `"ECUI"`），构建系统必须立即触发 `message(FATAL_ERROR ...)` 中止编译，防止生成无可用前端的固件。
  * **运行时代码覆盖**：若运行期调用 `esp_cockpit_new()` 时在 `esp_cockpit_frontend_config_t.app_embedded_gz` 中显式传入非空指针（须为包含合法 `FEXTRA` Manifest 的单文件 `.gz`；该指针为**零拷贝借用只读/XIP 内存**，须在 `esp_cockpit_del()` 返回前保持有效），则运行时指针优先于构建期链接的内嵌资源。
* **运行时失败回退与版本校验**：当 Flash 文件系统资源不存在，或读取、Gzip 校验、`FEXTRA` 签名验证、解压防炸弹检查、协议主版本兼容性任一检查失败时，组件必须自动回退至固件内嵌前端，并记录本地诊断日志。启动加载阶段若检测到 `fs.bundle_version < embedded.bundle_version`（例如固件升级后内嵌前端已更新），同样必须自动回退使用更新的固件内嵌包并记录本地诊断日志，但不自动删除 Flash 文件系统中的旧包。

### 1.2 单文件 Gzip `FEXTRA` Manifest 封装与签名规范

为确保前端资源包既是标准的 RFC 1952 Gzip 流（可直接由 HTTP Server 零拷贝发送并附带 `Content-Encoding: gzip`），又能携带完整签名、兼容版本及 CSP 哈希元数据，前端构建工具必须为 **所有层级的前端包（组件默认、应用内嵌与 Flash FS 更新包）** 将固定结构的二进制 Manifest 写入 Gzip 头部的可选扩展字段 `FEXTRA`（`FLG.FEXTRA = 1`）。

遵循 RFC 1952 第 2.3.1.1 节规范，紧随 10 字节 Gzip 固定头部之后，首先写入 2 字节整体扩展区总长度 **`XLEN`**，随后写入标识为 `'E'` (`0x45`), `'C'` (`0x43`) 的子字段：

| 偏移 / 字段 | 长度 | 内容与校验规则 |
| :--- | :--- | :--- |
| `XLEN` | 2 字节 | RFC 1952 标准外层扩展区总字节数（小端 `uint16_t`，支持多子字段 `XLEN <= 1024`；仅含 `'EC'` 单子字段时等于 `4 + LEN`） |
| `SI1`, `SI2` | 2 字节 | 固定子字段标识 `'E'` (`0x45`), `'C'` (`0x43`) |
| `LEN` | 2 字节 | 小端无符号整数（`uint16_t`），表示后续子字段 Manifest 载荷字节数（须满足 `106 <= LEN <= 200`） |
| `magic` | 4 字节 | 固定魔数 `"ECUI"` |
| `protocol_major` | 2 字节 | 小端 `uint16_t`，该前端包适配的 JSON-RPC 协议主版本（首版为 `1`） |
| `bundle_version` | 4 字节 | 小端 `uint32_t`，单调递增的前端资源包构建序号（**必须 `>= 1`，严禁 `0`**；安装时强制执行防回滚校验） |
| `uncompressed_sha256` | 32 字节 | 解压后单页 HTML 原始字节流的 SHA-256 摘要（同时用于静态资源 `ETag`） |
| `script_sha256` | 32 字节 | HTML 中唯一内联 `<script>` 标签内部原始 UTF-8 字节流的 SHA-256 摘要（用于服务端生成 CSP hash 白名单；无内联脚本时填全 `0`，服务端对应生成 `script-src 'none'`） |
| `style_sha256` | 32 字节 | HTML 中唯一内联 `<style>` 标签内部原始 UTF-8 字节流的 SHA-256 摘要（用于服务端生成 CSP hash 白名单；无内联样式时填全 `0`，服务端对应生成 `style-src 'none'`） |
| `signature` | 变长 | 非对称数字签名（Flash FS 动态资源包必填；固件内嵌包可选） |

**签名算法与验签覆盖范围（v1.0 冻结契约）**：

* **算法标准**：采用 **ECDSA-SHA256 on NIST P-256 (`prime256v1`)**，签名编码为标准 **ASN.1 DER** 格式；`bundle_pubkey_pem` 为对应的 SubjectPublicKeyInfo (`PEM`) 公钥。
* **签名输入消息**：对 Manifest 中紧随 `LEN` 之后、签名字段之前的所有定长元数据字段按顺序拼接求 SHA-256 并签名，即：
  $$\text{SignedPayload} = \texttt{magic}\,(4\text{B}) \parallel \texttt{protocol\_major}\,(2\text{B}) \parallel \texttt{bundle\_version}\,(4\text{B}) \parallel \texttt{uncompressed\_sha256}\,(32\text{B}) \parallel \texttt{script\_sha256}\,(32\text{B}) \parallel \texttt{style\_sha256}\,(32\text{B})$$
  （总计精确 **106 字节**）。

**原子更新、预验证、协商缓存与解压防炸弹（Zip Bomb）红线**：

1. **Flash 前端包原子安装入口与预验证**：首版（v1.0）仅通过组件 C API（`esp_cockpit_frontend_install_begin/write/commit/abort`，内部自动获取 `maintenance_lock`）向 `fs_bundle_path` 写入新资源包，不开放网页端二进制上传端点（留待远期插件扩展）。接收新资源包时必须先写入临时文件，流式解压验证 Gzip 尾部 `CRC32`/`ISIZE`、校验 `uncompressed_sha256`、验证 `FEXTRA` ECDSA-SHA256 数字签名并执行 `bundle_version` 防回滚校验（拒绝 `bundle_version` 小于当前已安装有效 Flash 资源包或当前固件内嵌资源包的候选包并返回 `ESP_ERR_INVALID_VERSION`；`bundle_version` 相等时允许同版本重装；确需回退旧前端内容时须以更高 `bundle_version` 重新签名打包），全部通过后才执行原子文件替换（`rename`）；任一步骤失败立即删除临时文件并保留旧包。
2. **解压防炸弹硬上限**：流式解压校验过程中必须累计实际解压输出字节数；一旦累计字节数超过 `esp_cockpit_frontend_config_t.max_uncompressed_bytes`（默认 `2 MiB`）预算上限，必须立即中止解压并拒绝该资源包；解压至 `Z_STREAM_END` 后严格比对 Gzip 尾部声明的 `ISIZE`（mod $2^{32}$）与 `CRC32`，防止恶意高压缩比文件耗尽设备 CPU 与内存。
3. **响应头与协商缓存**：HTTP Server 必须在发送 `200 OK` 响应头前确认当前选定前端包可读且合法，从其 `FEXTRA` Manifest 读取 `script_sha256` 与 `style_sha256` 动态组装 `Content-Security-Policy` 响应头，并下发 `Cache-Control: no-cache` 与 `ETag: "<HEX_UNCOMPRESSED_SHA256>"`；若客户端携带匹配的 `If-None-Match`，直接返回 `304 Not Modified` 避免重复传输整包；绝不允许在发送部分响应体后因 I/O 错误导致浏览器白屏。
   1. 静态前端包引入 `Cache-Control: no-cache` 与 `ETag` 后，当固件返回 `304 Not Modified` 时，部分浏览器会更新缓存条目的响应头。故即便是 `304` 响应，HTTP Server 也必须从 `FEXTRA` 读取摘要并附带完整的 `Content-Security-Policy` 哈希白名单头，防止缓存刷新后 CSP 策略丢失。

## 2. 启动、能力发现与 Schema 加载状态机

1. **会话恢复与协议版本门禁**：
   * **浏览器整页刷新（F5）**：前端先调用 `esp_cockpit.auth.session.get`（凭 `HttpOnly` Cookie 恢复内存中的 `csrfToken`）；任意已认证 HTTP `POST /rpc` 请求（包括 `auth.session.get`）若返回 HTTP `401 Unauthorized`，均判定为会话缺失、失效或已被淘汰，前端须立即清除内存中的 `csrfToken` 并调用 `esp_cockpit.auth.status` 判断进入“等待物理初始化窗口”或“管理员登录”视图（JSON-RPC `-32001` 仅出现在登录密码错误或改密 `currentPassword` 错误场景）。
   * **WebSocket 关闭码分流**：
     * 收到 Close Code **`4401`**（会话过期/注销/淘汰或 `factory_reset()`）：严禁自动重连，立即清空内存中的 `csrfToken` 并**直接调用 `esp_cockpit.auth.status`** 分流至“等待物理初始化窗口”或“管理员登录”视图（避免 `factory_reset()` 后误将未初始化设备渲染成管理员登录页）；
     * 收到 Close Code **`1012`**（`cert.import` 监听重载）或普通网络异常断连：保留既有会话状态，允许指数退避重连并重新调用 `capabilities.get`。
   * 每次建立新会话（`auth.login` / `auth.initialize`）或 WebSocket 断线重连后，前端**必须**立即调用 `esp_cockpit.capabilities.get` 重新拉取能力清单，禁止回退使用旧会话缓存。
   * **版本兼容检查**：若设备返回的 `protocolVersion.major` 与前端支持的协议主版本不一致，WebUI 必须进入**只读诊断模式**：清晰展示双端版本与能力差异及升级指引，全局禁用所有 `Write`、`Invoke` 及状态变更操作。
2. **动态入口裁剪与 Endpoint 分组侧边栏**：
   * 仅当 `capabilities.get` 的 `methods` 或 `capabilities` 中包含对应标识时，才渲染相应功能模块入口；未编译或未启用的入口必须完全隐藏。
   * **多 Endpoint 分组折叠导航**：前端按 `capabilities.get.clusters[].endpointId` 对 Cluster 聚合分组；侧边栏组标题优先展示 `endpointLabel ?? endpointId`（存在 Label 时辅以等宽 `endpointId` 提示），组内 Cluster 项优先展示 `clusterLabel ?? clusterId`（内部路由、状态 Map 与 Preact `key` 仍可拼合复合键 `${endpointId}/${clusterId}`）；多 Endpoint 场景下支持 `<button aria-expanded>` 键盘可访问折叠/展开。
3. **按需分页加载与单次自动重试**：
   * 用户导航或展开目标 Cluster 时，按 `{"endpointId", "clusterId", "limit"}` 调用 `esp_cockpit.schema.list`（`limit <= limits.maxSchemaPageItems`）逐页加载直至 `nextCursor === null`。
   * **完整性门禁**：只有当该 `(endpointId, clusterId)` 的全部 Schema 分页均加载完毕，或当前会话内存在对应 `schemaVersion` 未变化的完整缓存时，才允许渲染表单控件；加载期间展示骨架屏。
   * **版本漂移单次重试**：若分页过程中发现 `schemaVersion` 变化或服务端返回 `-32009`（`stale_cursor`），前端必须丢弃本轮已拉取的所有页面、重新调用 `capabilities.get` 并从头重新分页（每次用户操作最多自动重试 **1** 次；若重试仍失败则停止自动重试并展示手动重试按钮）。
4. **Cluster 级异常隔离**：已知类型集合涵盖 11 种类型：`boolean`、`integer`、`number`、`int64`、`uint64`、`enum`、`string`、`bitmap`、`raw`、`struct`、`array`（仅 `command`/`method` 的无返回值 `result` 另允许合法类型 `{"type": "null", "nullable": true}`）。若某 Cluster 包含未知 `kind`（除 `attribute`、`command`、`method` 外）、未知 `type`、未知 `access`、非法的 `bitmap`/`struct`/`array` 约束（含嵌套深度 `> 2`、`array<array>` 或缺失必填描述字段）、影响数据含义的未知校验规则，或者分页读取失败，WebUI 必须**仅隔离该受影响的 `(endpointId, clusterId)` Cluster**，其他兼容 Cluster 仍保持正常可用。

## 3. Schema 类型与 UI 控件映射规范

| Schema `type` | 附加约束条件 | 只读（`access: ["read"]`）渲染 | 可写（含 `"write"`）渲染控件 | 前端输入校验与格式化规则 |
| :--- | :--- | :--- | :--- | :--- |
| `boolean` | 无 | 状态徽章（如 `On` / `Off`） | 开关组件（`<input type="checkbox" role="switch">`） | 提交严格 JSON 布尔值 `true` / `false`。 |
| `integer` | 完整 `[minimum, maximum]` 且 `(max - min) % (step ?? 1) === 0` 且档位数 `(max - min) / (step ?? 1) <= 1000` | 带 `unit` 后缀的整数文本 | 滑块（`<input type="range" step={step ?? 1}>`）与数字框（`<input type="number" step={step ?? 1}>`）联动 | 必须为有符号 `int32`（`-2147483648..2147483647`），且在 `[minimum, maximum]` 闭区间内；步进锚点为 `minimum ?? 0`（`step` 为 UI 提示，不阻止合规范围手输）；**属性与 `command`/`method` 参数框均须绑定 `min`、`max`、`step`**。 |
| `integer` | 无完整边界、`(max - min) % step !== 0` 或档位数 `> 1000` | 带 `unit` 后缀的整数文本 | 数字输入框（`<input type="number" step={step ?? 1}>`） | 同上；禁止输入小数点或科学计数法，提交前拦截越界输入。若不整除则降级为数字框确保 `maximum` 可达。 |
| `number` | 可选 `minimum`、`maximum`、`step`、`precision`（`0..6`） | 带 `unit` 后缀的数值文本（存在 `precision` 时按固定小数位格式化，不改写编辑草稿） | 数字输入框（`<input type="number" step={step ?? "any"}>`）；有界且 `step > 0` 且 `(max - min) / step <= 1000` 时可联动滑块（`onInput` 经 `toPrecision(12)` 消除浮点尾数噪声） | 必须为有限浮点数（拒绝 `NaN`/`Infinity`），且在 `[minimum, maximum]` 闭区间内。`step` 与 `precision` 仅为 UI 提示，**严禁做浮点取模硬拦截，且 `styles.css` 不得对 `:invalid` 添加红框**以免误伤手动输入。 |
| `int64` / `uint64` | 全部边界、`step`、`default` 均为严格十进制整数字符串 | 带 `unit` 后缀的十进制整数文本（等宽 `.mono`） | `<input type="text" inputmode="numeric">` + 无障碍 `−` / `+` 步进按钮；若存在 `min`/`max`/`step` 且 `(BigInt(max) - BigInt(min)) / BigInt(step) <= 1000n`，可联动序号映射滑块 `0..N` | 全程使用 **`BigInt`** 精确校验符号与范围（严禁经 `<input type="number">` 或 `Number()` 转换防 53-bit 丢精）；提交严格十进制字符串。 |
| `enum` | 非空 `enumValues` 与可选等长 `enumLabels` | `enumLabels[i]`（缺省显示 `enumValues[i]`） | 下拉选择器（`<select>`；选项数 `<= 5` 时可选单选组 `radiogroup`） | 界面展示 `enumLabels[i]`，线协议传输与值比较严格使用 `enumValues[i]`。 |
| `string` | `maxBytes`（缺省为 `limits.maxStringBytes`） | 纯文本展示（保留内部空白） | 单行文本框（`<input type="text">`；`maxBytes > 128` 时使用 `<textarea>`） | 实时以 `new TextEncoder().encode(val).length` 计算 **UTF-8 字节数**；超限阻止提交并提示，**严禁前端自动截断**。 |
| `bitmap` | `bitWidth`（`1..64`）、`validMask`、`bits[]` | 置 1 位的状态徽章组 + 规范小写 `0x...` 掩码（值为 `0` 显示 `None (0x0)`） | **`<fieldset><legend>`** + 原生复选框组（`<input type="checkbox">`），严禁对容器 `<div>` 使用 `<label for>` | 内部位运算**全程使用 `BigInt`**（防 JS 32-bit 截断与符号位 pitfall）；提交规范小写 `"0x..."` 且严格禁止置位未声明保留位。 |
| `raw` | `maxBytes`（解码后原始字节数，`<= limits.maxRawBytes`，默认 `1024 B`） | 等宽分组十六进制 Hex（如 `01 A2 FF 00`）+ 字节计数徽章；长载荷（`> 64 B`）支持折叠展开、复制与 CSP 安全 `.bin` 下载 | 等宽 `<textarea>` 默认 **Hex 编辑模式**（支持切换 Base64 视图、实时原始字节计数 `N / maxBytes B`、`<input type="file">` 本地小文件载入与 `.bin` 导出） | 内置零依赖纯 TS RFC 4648 Base64 / Hex 严格编解码器；遇到奇数 Hex、非法字符、错误填充或超 `maxBytes` 阻止提交并报错，**严禁静默截断**。 |
| `struct` | `fields[]`（`1..limits.maxStructFields`，深度 `<= 2`） | 紧凑键值卡片（`<dl>`），各字段复用对应简单类型格式化 | **`<fieldset><legend>`** 容器，内部递归复用各子字段简单类型或深度-2 子控件 | 按子字段逐项校验（区分可选子字段“省略”与“显式 `null`”）；整块共享 `expectedVersion` 原子保存。 |
| `array` | `element`（标量或深度-2 纯标量 `struct`）、`minItems`、`maxItems`（`1..limits.maxArrayItems`） | `array<scalar>` 渲染有序列表；`array<struct>` 渲染 **`<table>`**（表头 `<th scope="col">` 取 `fields[].label` + `unit`） | `array<scalar>` 渲染条目控件 + 上移/下移/删除 + 新增按钮（`N / maxItems`）；`array<struct>` 渲染可展开卡片/行表单列表（`minItems === maxItems` 定长时隐藏增删按钮） | 校验 `minItems <= length <= maxItems` 及每项元素约束；严格禁止 `array<array>`。 |

**特殊语义渲染规则**：

* **可空值（`nullable: true`）**：可写控件旁提供显式“设为空值（Set to Null）”切换控件；`Command`/`Method` 的可选参数（`required: false`）必须区分“未启用该参数（请求中省略该键）”与“启用并显式设为 `null`（请求中发送 `"param": null`）”。
* **默认值（`default`）仅作建议**：绝不在页面加载时自动触发 `esp_cockpit.write`；仅当属性当前值为 `null` 或用户点击“填入建议值”时才填入本地草稿框。
* **只写属性（`access: ["write"]`）**：不加入 `subscribe`，输入框默认为空白占位符，不回显旧值；**加载该 Cluster 表单时**静默调用 `esp_cockpit.read` 获取当前基线 `version` 令牌（禁止在提交前静默重新拉取覆盖，以免破坏 `-32003` 并发冲突保护）。
* **延迟持久化状态徽章**：若 Cluster 包含表达持久化状态的只读属性（`Applied`、`Pending`、`Persisted`、`Failed`），须在设置区旁醒目展示状态徽章，提醒未落盘前掉电可能丢失修改。

## 4. 多路径编辑与版本冲突（`-32003`）草稿合并规范

1. **分批切片与部分成功处理**：
   * 用户点击“保存更改”时，收集所有脏字段（`isDirty === true`），若超过 `limits.maxMultiPathItems` 则按顺序拆分为多个 `esp_cockpit.write` 请求依次发送。
   * 收到响应 `result.items` 后逐项更新：返回 `"ok"` 的字段更新其 `deviceVersion` 与 `deviceValue` 并清除 `isDirty`；返回 `"error"` 的字段保留用户草稿。顶部提示栏必须准确汇报部分成功统计，严禁表述为全有或全无。
2. **版本冲突（`-32003`）人工合并流程**：
   * 前端**严禁**静默读取新版本并自动覆盖用户草稿，必须保留用户输入并执行以下合并交互：
   * **可读属性**：立即通过 `esp_cockpit.read` 获取最新 `remoteValue` 与 `remoteVersion`（若尚未通过 WS 推送更新），在控件旁展开**双栏对比面板**，提供两个显式按钮：**“采用设备值（放弃草稿）”**与**“保留草稿并准备覆盖”**（仅更新本地 `deviceVersion` 为 `remoteVersion`，保持 `isDirty = true`）。对于 **`struct` / `array`**，双栏面板按**逐字段 / 逐元素索引**高亮差异；对于可读 **`raw`**，双栏展示分组 **Hex** 差异与字节长度对比。
   * **只写属性**：提示 *“该属性为只写安全属性，无法展示设备当前值，但自您打开页面后该值已被修改”*（对只写 `raw`/`struct`/`array` 同样严禁泄露旧值），提供**“取消修改”**与**“获取最新版本并确认覆盖”**按钮。
   * **仅重提冲突路径**：用户确认后再次点击“保存更改”时，前端**仅**提交仍处于 `isDirty === true` 的路径，绝不重复提交前一次已成功的路径。
3. **后台推送到达时的草稿保护**：用户正在编辑某字段（`isDirty === true`）期间，若收到该路径的 `subscription.report`，不得覆盖输入框内容，而应在控件旁显示非阻塞提示（“设备值已在后台更新为 X”）。

## 5. 实时订阅、长操作轮询与异常降级

* **订阅生命周期与序号合并**：仅对当前正在查看的 Cluster 中具备 `"read"` 权限的属性发起 `esp_cockpit.subscribe`；切换页面时主动调用 `unsubscribe`。收到 `subscription.report` 时将 `sequence` 转为 `BigInt` 比较，仅应用 `newSeq > lastSeq` 的更新；发生跳号直接应用最新值，不触发额外 `read`。
* **订阅故障降级（`-32010` / `terminated`）**：收到 `subscription.terminated` 或 `-32010` 时，立即移除“实时同步中”绿色指示灯，切换为“实时更新不可用（当前为静态快照）”警告横幅，严禁后台死循环重连（仅提供手动“重新订阅”按钮）。
* **长操作（`Operation`）轮询**：`invoke` 返回 `{status: "accepted", operationId}` 后，纳入非阻塞任务栏并以 **1000 ms** 固定间隔轮询 `esp_cockpit.operation.get`（后台轮询不重置会话空闲计时）。`progress != null` 时显示确定性进度条，`progress === null` 时显示旋转指示器；首版不渲染取消按钮。若返回 `-32004`（设备重启导致 RAM 记录丢失），提示“任务记录已随设备重启清除，请刷新设备当前状态”。
* **网络超时安全边界**：`Write` 或 `Invoke` 因超时/断连导致结果未知时，保留草稿并提示刷新状态；**仅当** Schema 明确声明 `retrySafe === true` 时才显示“重试”按钮。认证类 RPC 在硬件 2 路并发 PBKDF2 下耗时较长（实测基准见 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)），客户端请求超时**必须满足 `auth.login`/`auth.initialize` `>= 45 s`、`auth.password.change`（双次 PBKDF2）`>= 60 s`**。
* **证书导入即时生效重载**：在 `READY` 态通过 `esp_cockpit.cert.import` 成功导入新证书并收到 `{"imported": true}` 响应后，设备端立即短暂重载 HTTPS/WSS 监听上下文以启用新证书且**保留当前 RAM 管理员会话**；WebUI 容忍该预期内的短暂断连并在重连后直接沿用既有会话 Cookie 与 `csrfToken` 自动调用 `esp_cockpit.cert.info.get` 核对新证书状态（无需重新登录）。
* **安全审计日志展示**：`esp_cockpit.audit.list` 线协议按 `recordSeq` 升序分页返回；WebUI 拉取后可在本地界面按最新优先（倒序）渲染展示。

## 6. 本地化（i18n）、安全存储与无障碍（WCAG 2.2 AA）

### 6.1 离线 i18n 与防 XSS 纯文本渲染

* **离线语言包**：所有 UI 字典必须随单页 Gzip 包离线提供，禁止请求在线翻译服务。英文（`en`）为强制内置基线；初始化按 `navigator.languages` 匹配固件打包语言（支持 `zh-CN` $\rightarrow$ `zh` 降级），无匹配时回退 `en`，页脚提供手动切换器。
* **Schema 展示文本解析优先级（5 级回退，支持跨 Endpoint 复用 Cluster 翻译）**：
  * 属性/命令/方法标签：(1) `schema.<endpointId>.<clusterId>.<id>.label` $\rightarrow$ (2) `schema.<clusterId>.<id>.label` $\rightarrow$ (3) C 描述符 `label` 本身命中的字典键 $\rightarrow$ (4) Schema 返回的 `label` 原文 $\rightarrow$ (5) 兜底展示 `id`。
  * 枚举项 / 位图位 / 结构体子字段：同理按 `schema.<endpointId>.<clusterId>.<id>.{enum.<val>|bit.<bitId>|field.<fieldId>}` $\rightarrow$ `schema.<clusterId>.<id>.{...}` $\rightarrow$ 原始 label 字典键 $\rightarrow$ 原始 label $\rightarrow$ 值/ID 回退。
  * Endpoint 与 Cluster 标题：优先查 `endpoint.<endpointId>.label`（或 `cluster.<endpointId>.<clusterId>.label` $\rightarrow$ `cluster.<clusterId>.label`），再使用 `capabilities.get` 返回的 `endpointLabel` / `clusterLabel`，最后兜底展示 ID。
* **防注入红线**：来自设备 Schema 的 `endpointLabel`、`clusterLabel`、`label`、`unit`、`enumLabels`、`bits[].label` 与错误 `message` 属于不可信数据，**必须**使用框架纯文本插值或 `textContent` 渲染，严禁使用 `innerHTML` / `dangerouslySetInnerHTML` / `v-html`。

### 6.2 浏览器安全存储与 CSP

* **零 Web Storage 原则**：会话凭据完全由 `HttpOnly; Secure; SameSite=Strict` Cookie 承载；`csrfToken` **仅允许保存在 JS 运行时内存变量中**，严禁写入 `localStorage`、`sessionStorage` 或 URL 查询参数。
* **基于哈希白名单的严格 CSP 策略**：为兼顾单文件零额外往返与防 XSS 注入，构建产物须将所有 JS 与 CSS 分别打包进单页 HTML 内的**唯一 `<script>`** 与**唯一 `<style>`** 标签中，并在 `FEXTRA` Manifest 写入其 **32 字节原始二进制 SHA-256 摘要**（HTTP Server 下发响应头时再执行 Base64 编码；若无对应内联标签则填 32 字节全 `0`，HTTP Server 必须生成 `'none'` 而非对全 `0` 做 Base64 编码）。HTTP Server 在下发单页 HTML 时动态设置严格哈希白名单策略（严禁使用 `'unsafe-inline'`）：
  ```http
  Content-Security-Policy: default-src 'none'; script-src 'sha256-<BASE64_SCRIPT_SHA256>'; style-src 'sha256-<BASE64_STYLE_SHA256>'; img-src 'self' data:; connect-src 'self' wss:; form-action 'self'; frame-ancestors 'none'; base-uri 'none'
  ```
  构建产物严禁使用 `eval()`、`new Function()`、内联事件属性（如 `onclick="..."`）、内联 `style="..."` 属性及任何第三方 CDN。
* **密码管理器友好**：登录与改密表单必须正确设置 `autocomplete="current-password"` 与 `autocomplete="new-password"`，严禁禁用粘贴或自动填充。

### 6.3 WCAG 2.2 AA 无障碍实现细则

* 所有动态生成的控件必须绑定 `<label for="...">`；多控件组（`bitmap`、`struct`、单选组）必须使用 `<fieldset>` + `<legend>`；只读 `array<struct>` 表格必须使用 `<th scope="col">`；校验错误与帮助文本通过 `aria-describedby` 关联，校验失败时设置 `aria-invalid="true"`。
* `array` 增删/排序按钮（新增、上移、下移、删除）及 `int64`/`uint64` 的 `−`/`+` 微调按钮必须携带清晰上下文 `aria-label`（如 `"Move item 2 up"`）。
* 所有交互控件与模态框支持纯键盘操作（`Tab` / `Shift+Tab` / `Enter` / `Space` / `Esc`），保持清晰焦点轮廓（`:focus-visible` 对比度 `>= 3:1`），正文对比度 `>= 4.5:1`。
* 保存结果、版本冲突警报与 Operation 状态变化必须挂载至 `aria-live="polite"` 或 `role="alert"` 区域供屏幕阅读器实时播报。

## 7. 修订记录（RC 阶段）

* **v1.0-rc.1（文档评审修订）**：
  * **状态调整（Q1）**：文档状态调整为“候选冻结（RC）”，允许在骨架与首个实现阶段不升主版本修订并记录变更日志。
  * **HTTP `401` 会话失效处理统一（Q5）**：明确所有已认证 HTTP RPC 返回 `401` 时均按会话失效清空 `csrfToken` 并转入 `auth.status` 流程，`-32001` 仅用于登录/改密凭据校验失败。
  * **前端包防回滚（Q6）**：明确 `bundle_version` 在 Flash 包安装提交时强制执行防回滚校验（相等允许重装，回退须以更高版本号重新签名）。
* **v1.0-rc.2（全量文档交叉评审修订）**：
  * **运行期防回滚补充**：启动加载阶段当 `fs.bundle_version < embedded.bundle_version` 时自动回退使用固件内嵌包（不删除 Flash 文件）。
  * **全零摘要 CSP 修正**：明确 `script_sha256` / `style_sha256` 为全 `0` 时输出 `'none'` 而非 `'sha256-AAAA...'`。
  * **重载保活与审计顺序**：明确 `cert.import` 监听重载后保留 RAM 会话无需重新登录，以及 `audit.list` 升序分页与前端本地倒序渲染约定。
* **v1.0-rc.3（BSP 冒烟与工程骨架准入评审修订）**：
  * **CMake 自定义前端契约闭合（B-7）**：明确 `ESP_COCKPIT_CUSTOM_WEBUI_GZ` 与 Kconfig 联动优先级、`cmake/webui_embed.cmake` 纯 CMake 校验与固定拷贝路径（固定符号 `_binary_webui_embedded_gz_start/_end`）及 `assets/webui_default.gz` / `tools/pack_webui.py` 约定。
  * **内部与跨文档语义冲突修复（M-4）**：统一 F5 刷新（先调 `auth.session.get`）与 WS `4401`（严禁重连，清 `csrfToken` 后直接调 `auth.status` 分流）及 WS `1012`（重载自动重连）；§6.2 修正 `FEXTRA` 写入 32 字节原始 SHA-256 摘要（响应头再 Base64）；只写属性改为加载表单时获取基线 `version`；允许 Void 命令 `result` 的 `type: "null"`；明确 `app_embedded_gz` 为零拷贝借用只读内存且优先于构建期内嵌资源。
* **v1.0-rc.5（Phase 0.5 评审门禁闭环修订）**：
  * **对齐 `bundle_version >= 1`、`XLEN` 多子字段与流式 `ISIZE` 检查时机（M-6/m-3）**：明确 `bundle_version` 严禁为 `0`，流式解压实时限制 `max_uncompressed_bytes` 并在 `Z_STREAM_END` 后比对尾部 `ISIZE`/`CRC32`。
  * **认证客户端超时要求（m-1）**：原要求 `>= 25 s`（后经实机双路并发 PBKDF2 基准复核于下方 `v1.0-rc.5.1` 上调）。
* **v1.0-rc.5.1（Phase 5 / Wave 2 规范与实现同步补录）**：
  * **上调认证客户端超时（§5）**：依据 `esp32s31` 实机双路并发 100k PBKDF2 耗时基准（见 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)），将 `auth.login`/`auth.initialize` 客户端超时下限上调至 `>= 45 s`、`auth.password.change`（双次 PBKDF2）上调至 `>= 60 s`，与 `webui/src/rpc.ts` 保持一致。
* **v1.0（正式冻结发布，2026-12-27）**：
  * 通过双配置实机 Playwright + axe-core WCAG 2.2 AA L3 与 Windows Edge/Chrome、iOS Safari 实机验收（macOS Safari/Chrome、Android Chrome 及手动读屏实测因不具备测试条件在 v1.0 取消），文档状态正式晋升为“冻结规范（v1.0）”。
* **v1.1.0（正式冻结发布，2026-12-31，零存量窗口期统一升级）**：
  * **Endpoint 分组与 5 级 i18n 回退**：侧边栏按 `endpointId` 折叠分组并展示可选 `endpointLabel`/`clusterLabel`；i18n 升级为支持跨 Endpoint 共享 `<clusterId>` 字典的 5 级回退，并覆盖 `.bit.*` / `.field.*`。
  * **11 种类型渲染、冲突合并与无障碍规范**：补齐 `integer.step`（含命令参数框绑定 `min`/`max`/`step` 与 `(max - min) % step === 0` 滑块门禁）、`number.step`/`precision`、`int64`/`uint64`（`BigInt` + 序号映射滑块）、`bitmap`（`BigInt` + `<fieldset>` 复选框组）、`raw`（默认分组 Hex + Base64 切换 + CSP 安全导入导出）、`struct`（`<dl>` / `<fieldset>` 递归表单）及 `array`（`<table>` / 可增删排序列表），以及 `-32003` 逐字段/Hex 差异合并规则。