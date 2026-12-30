# ESP-Cockpit 可选插件与远期演进规范

> **文档状态**：扩展规范（非首版交付阻塞项；仅在后续产品版本显式启用对应插件时生效）。
>
> **文档定位**：本文档将**非首版（v1.0 MVP）交付**的内置可选插件（HTTP OTA、托管 Wi-Fi SoftAP 配网、Captive Portal 引导、运行信息/日志与未来 NVS 持久化辅助模块）从核心基线中隔离出来，沉淀其已明确的架构约束与安全红线，避免干扰首版核心交付。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与非目标：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 嵌入式 C 集成规范：[02-spec-c-api.md](./02-spec-c-api.md)
> * 验收支持矩阵与 OTA 登记表：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md#6-可选-ota-能力支持矩阵非首版门槛远期启用适用)

## 1. 插件启用与裁剪总则

1. **Kconfig 编译期控制**：所有内置可选插件默认关闭（`default n`），由产品按需通过 Kconfig 显式启用。未编译或未启用的插件在 `esp_cockpit.capabilities.get` 中完全省略，通用 WebUI 自动隐藏其入口；调用其关联 C API 返回 `ESP_ERR_NOT_SUPPORTED`。
2. **禁止静默降级**：启用插件但缺少构建期必要依赖（如未启用 A/B 回滚分区却启用 OTA）时，必须在构建期或启动期硬性报错，严禁静默绕过安全检查。

## 2. 内置 HTTP OTA 插件规范（远期可选）

### 2.1 传输分离与两阶段安全安装模型

* **独立原生 HTTP 流通道**：固件上传使用独立的原生 HTTPS 端点（`Content-Type: application/octet-stream`），与 JSON-RPC 控制面分离；严禁将二进制固件编码进 JSON-RPC 消息。
* **离线两阶段安装流程**：
  1. **阶段一（创建与有界上传）**：管理员创建 OTA 任务（仅接受正整数 `expected_bytes` 与防重放 `request_id`，不信任客户端声明的版本或芯片型号），获取 `task_id` 并占用全局设备级维护锁（与 `esp_cockpit_maintenance_lock_acquire()` 共用，冲突时立即返回 `busy`，不排队、不抢占）。任务创建后须在 **2 分钟**内开始上传，否则超时释放互斥锁。上传时 `Content-Length` 必须严格等于 `expected_bytes`，接收过程按配置上限与非活动 OTA 分区容量双重校验，不支持断点续传。
  2. **阶段二（校验与人工确认）**：完整接收后进入 `validating`，设备调用 ESP-IDF 原生镜像/签名校验机制及可选板级只读兼容回调，解析出镜像内嵌的 `app_version`、目标兼容性与完整性状态，进入 `awaiting_install_confirmation`（最长保留 **10 分钟**，超时自动取消并释放锁）。管理员在界面核对校验结果并点击“确认安装”后，设备持久化 `setting_boot_partition`、切换启动分区并重启。
* **严禁未签名旁路**：组件绝不提供接受未签名映像的调试旁路；固件签名私钥必须保留在受控发布环境中，与设备入站 HTTPS CA 严格分离。

### 2.2 版本比较、A/B 回滚与跨重启状态恢复

* **严格 SemVer 比较**：正式版本采用三段非负十进制 `MAJOR.MINOR.PATCH`（由构建期 `PROJECT_VER` 校验格式）。拒绝低于当前版本的降级包；同版本映像仅在校验通过且管理员明确确认后允许重装。应用版本与芯片防回滚 `secure_version`（eFuse）独立管理。
* **本地健康检查与原生回滚**：新固件启动后执行有界的本地关键健康检查（关键驱动初始化、配置迁移可回退、管理服务可启动，不依赖云端/互联网）。通过后立即调用 `esp_ota_mark_app_valid_cancel_rollback()`；失败则触发 ESP-IDF Bootloader 自动回滚。
* **跨重启状态对账**：OTA 任务记录持久化于受保护存储（不复用仅驻留 RAM 的通用 `Operation`）。设备重启后，组件必须依据实际运行分区与 ESP-IDF OTA 状态机校正任务记录（进入 `health_check`、`rolled_back` 或中断 `failed`），防止掉电导致状态不一致。
* **数据迁移与支持矩阵门禁**：若跨版本配置迁移失败，新固件必须保留升级前的原始配置、拒绝完成健康确认并回滚至旧固件。启用 OTA 的产品版本必须按 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md#6-可选-ota-能力支持矩阵非首版门槛远期启用适用) 维护逐配置 OTA 支持等级与可直接迁移的数据格式名单。

## 3. 托管 Wi-Fi 配网与 Captive Portal 规范（远期可选）

首版（v1.0）默认采用 `EXTERNAL` 外部网络模式。仅当后续产品启用 `MANAGED_WIFI` 模式并编译 Wi-Fi 配网插件时，适用以下状态机与安全约束：

### 3.1 托管 Wi-Fi 逻辑状态机

| 逻辑状态 | 行为与资源所有权约定 |
| :--- | :--- |
| `PORTAL_STARTING` / `PROVISIONING` | 仅在首次无有效配置或物理维护触发时开启 SoftAP；**必须使用每台设备唯一的强随机 AP 密码**（禁止开放免密 AP 或全产品共享密码），并受总超时时间窗限制。 |
| `CONNECTING` | 受理配网请求后立即返回异步受理状态，由网络任务执行 STA 关联；若单射频 AP+STA 切换信道导致前端暂时断连，客户端重连后可通过状态查询恢复进度。 |
| `ONLINE` | STA 成功关联路由器并取得有效 IP（不要求互联网或云端可达）。进入 `ONLINE` 后启动有界过渡窗口（`online_grace_window_ms`），到期自动关闭 SoftAP。 |
| `FAILED` / `RETRY_WAIT` | 首次配网失败时在门户限时窗口内保持 SoftAP 供修正重试；**设备曾进入 `ONLINE` 后若发生断网，按退避策略自动重连 STA，严禁因断网自动重开 SoftAP**（必须经物理按键或已认证操作重新触发）。 |

### 3.2 Captive Portal 探测安全红线

* 若产品启用 Captive Portal 引导，仅允许在受设备独立密码保护的隔离 SoftAP 配网窗口内开放受限明文 HTTP 端点，为常见 OS 探测路径提供适配响应。
* **严禁伪造证书或透明劫持 HTTPS 流量**；配网门户内绝不暴露常规 JSON-RPC 接口，也不传输管理员密码或长期会话 Token。

## 4. 其他可选扩展模块规划

| 模块名称 | 远期职责边界与设计约束 |
| :--- | :--- |
| **运行信息与系统诊断插件** | 通过标准只读 Cluster 暴露 ESP-IDF 版本、芯片修订版、Bootloader/固件版本、FreeRTOS 任务列表与实时 RAM/PSRAM 水位；严禁将其混入核心 `capabilities.get` 契约。 |
| **系统日志查看/转发插件** | 提供有界环形缓冲区日志查询；日志输出前必须经过脱敏过滤，严禁包含密码、KDF 摘要、会话 Cookie 或私钥材料。 |
| **NVS 持久化辅助模块（ODI-04）** | 核心组件默认不替应用持久化通用 Schema 属性。若未来提供可选持久化辅助插件，须要求应用为属性指定不超过 **15 字符**的稳定短 `persist_id`（符合 ESP-IDF NVS Key 长度限制，禁止对长路径做截断或无碰撞检测的哈希），并明确定义 `volatile` / `debounced` / `immediate` 写回策略。 |

## 5. 后续演进执行顺序与前置任务（v1.1+ 待办）

### 5.1 前置里程碑：设计并评审插件扩展框架

在推进 `HTTP_OTA`、`MANAGED_WIFI`、`SYSINFO`、`SYSLOG` 任一内置可选插件实现之前，**必须先完成组件内部插件扩展框架的设计与评审**（关联议题见 [00-architecture-and-governance.md §4 ODI-07](./00-architecture-and-governance.md#4-开放设计议题跟踪open-design-issues)）：

* **内部扩展接缝**：统一定义原生 HTTPS 流式端点/路由挂钩、Cluster 与 JSON-RPC 方法描述符注册、`esp_cockpit.capabilities.get` 能力通告机制，以及实例启停/重载生命周期钩子。
* **并发与锁边界**：明确插件与 `L1 maintenance_lock`（`owner_tag` 扩展与释放责任）、Context C（单工作线程串行回调）与 Context D（唯一生命周期/启停执行者）的协作约束，严禁插件阻塞 Context A 或破坏既有锁全序。
* **构建护栏解除条件**：明确解除 `CMakeLists.txt` 中对应 `CONFIG_ESP_COCKPIT_PLUGIN_*` 的 `FATAL_ERROR` 构建期护栏所需的前置条件（含依赖校验、Kconfig 约束、Host L1 单元/裁剪测试与实机 L2 验收矩阵登记）。
* **兼容性要求**：保持 `ESP_COCKPIT_API_MAJOR = 1` 公共 C API 源码向后兼容，以及线协议 `minor` 向后兼容（未启用插件时能力与入口完全省略）。

### 5.2 分批推进顺序（框架落地后执行）

1. **首批低风险验证载体（`SYSINFO` / `SYSLOG`）**：优先基于插件扩展框架落地只读运行信息与系统诊断插件（`SYSINFO`）及带脱敏过滤的有界环形缓冲日志插件（`SYSLOG`），用于验证扩展槽、能力通告与裁剪机制。
2. **第二批（`HTTP_OTA`）**：先闭环 [00-architecture-and-governance.md §4 ODI-03](./00-architecture-and-governance.md#4-开放设计议题跟踪open-design-issues)（REST/流式 URL、任务状态 JSON 字段与错误码枚举），再严格按本文 §2 实现两阶段安全安装、A/B 回滚与跨重启状态对账。
3. **第三批（`MANAGED_WIFI`）**：严格按本文 §3 实现每设备独立强随机 SoftAP 密码、单射频 AP+STA 切换与 Captive Portal 安全红线，并同步补齐 [06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md) 对应实机验收矩阵。
