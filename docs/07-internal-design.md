# ESP-Cockpit 内部并发模型与模块设计

> **文档状态**：内部设计（已重新冻结 — Phase 1~5 核心模块编码基线，`2026-12-25` 复审通过）。
>
> **文档定位**：本文档定义 ESP-Cockpit 组件内部的目录拆分、6 大子模块可编码级数据结构、四上下文并发与锁全序模型、`esp_https_server` 无死锁异步出站队列、TLS/NVS/PKI 安全落地细节、`ECWP` v1 弱密码表精确字节序与参考测试向量，以及完整 SRAM/PSRAM 内存预算。本文档**不替代**外部规范（RC），也不构成对外兼容契约；所有外部接口、线协议及资源上限语义分别以 [02-spec-c-api.md](./02-spec-c-api.md)、[03-spec-wire-protocol.md](./03-spec-wire-protocol.md) 与 [04-spec-webui.md](./04-spec-webui.md) 为准。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 嵌入式 C 集成规范：[02-spec-c-api.md](./02-spec-c-api.md)
> * 线协议与错误码契约：[03-spec-wire-protocol.md](./03-spec-wire-protocol.md)
> * WebUI 与 `FEXTRA` 规范：[04-spec-webui.md](./04-spec-webui.md) / [FEXTRA-packaging-and-c-validation.md](./FEXTRA-packaging-and-c-validation.md)
> * 实测支持矩阵与 BSP 冒烟：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md) / [BSP-smoke-test.md](./BSP-smoke-test.md)

---

## 1. 文档定位与 Phase 0 准入复审背景

项目阶段评审（`2026-12-25`）对原 `07-internal-design.md` 识别出 8 项 P0 缺陷与 4 项 P1 风险（包括 `ESP-IDF v6.1.1` 下 `httpd_queue_work` 内调用 `httpd_req_async_handler_complete()` 的确定性自锁隐患、缺少锁全序与 Context D、TLS 套件未收敛、`max_resp_headers` 默认 8 槽溢出、缺少 NVS A/B 双槽掉电协议与 `ECWP` 字节序歧义等）。本修订版已针对 `ESP-IDF v6.1.1`（commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`）与 `Mbed TLS 4.1.1`（TF-PSA-Crypto）源码逐项闭环，吸收了快速复审指出的 `CMD_RELOAD_TLS` 异步排空、`stop()` 出站队列 `req*` 回收、`L1 maintenance_lock` 非 Mutex 所有权及 4 项 P1 澄清，并结合 `2026-12-25` 归档实机 BSP 补测数据正式重新冻结为 Phase 1~5 核心编码基线。

---

## 2. 组件目录与内部模块划分

| 目录 / 文件 | 职责范围 | 关键内部约束 |
| :--- | :--- | :--- |
| `CMakeLists.txt` | 组件构建脚本、依赖声明、上游开关校验与构建期生成 | `REQUIRES esp_common`，基础 `PRIV_REQUIRES` 含 `esp_https_server`、`esp_http_server`、`esp_netif`、`esp_event`、`nvs_flash`、`mbedtls`、`esp_timer`、`freertos`；`esp_wifi` 在非早期展开阶段通过 `idf_component_optional_requires(PRIVATE esp_wifi)` 注入（因早期展开阶段 `CONFIG_*` 尚未加载）；FI 源码 `src/core/esp_cockpit_fi.c` 仅在 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y` 时加入 `target_sources()`；调用 `tools/gen_weak_passwords.py` 生成 `weak_passwords_ecwp.bin` 并与 `cmake/webui_embed.cmake` 产物通过 `target_add_binary_data()` 嵌入 `.rodata` |
| `Kconfig` | 编译期功能裁剪与参数配置 | 对齐 `02-spec-c-api.md §6` 全部 14 个符号；`ESP_COCKPIT_ENABLE_CERT_MGMT` 通过 `select MBEDTLS_X509_CREATE_C` 自动开启 `MBEDTLS_X509_CSR_WRITE_C` |
| `idf_component.yml` | ESP Component Registry 清单 | 锁定 `idf: ">=6.1.1"`、`espressif/cjson: "^1.7.19"`、`espressif/zlib: "^1.3.1"`；`files.exclude` 排除 `webui/node_modules/`、`webui/dist/`、`ref/`、`test_apps/`、`test/`、`build*/` |
| `cmake/webui_embed.cmake` | 构建期前端校验与固定符号嵌入 | 纯 CMake 校验 Gzip 魔数、`FEXTRA`、`ECUI`、`protocol_major == 1`、`bundle_version > 0` 并拷贝为固定符号 `_binary_webui_embedded_gz_start/_end` |
| `tools/pack_webui.py` | WebUI 单文件 `FEXTRA` 打包与签名脚本 | 无私钥模式零第三方依赖；LF 换行归一化与严格 CSP 静态检查 |
| `tools/gen_weak_passwords.py` | 离线弱密码拒绝表生成器 | 纯 Python 3 标准库；不解析 `#` 注释；校验零 64 位碰撞与非空输入；输出 `ECWP` v1 二进制（及可选 C 数组） |
| `assets/` | 预构建前端包与合规离线词表 | `webui_default.gz`、`weak_passwords_default.txt`（10,000 条，无 `#` 注释行）、`weak_passwords_default.NOTICE` |
| `include/esp_cockpit.h` | 公共 C API 与描述符声明 | 严格与 `02-spec-c-api.md §1` 一致（30 个公共 API，英文注释） |
| `src/esp_cockpit_internal.h` | 内部跨模块契约与 Kconfig 归一化 | `ESP_PLATFORM` 下未定义 bool `CONFIG_ESP_COCKPIT_*` 一律定义为 `0`（绝不可默认为 `1`）；仅 Host 分支提供默认 `1` |
| `src/core/` | 实例状态机、配额保留、锁全序、事件派发、Context D、`esp_cockpit_fi.c`（仅测试构建） | 负责全部 `new()` 描述符静态校验、`stop()` 排空防 UAF、重入检测与 `maintenance_lock` |
| `src/transport/` | `esp_https_server` / WSS、无死锁出站发送队列、异步 `httpd_req_t` 回收、隔离 SoftAP 与恢复端口 80 | 见第 4 节固化模板与 `ESP-IDF v6.1.1` 必检清单 |
| `src/rpc/` | 严格词法预扫描 + `espressif/cjson` 解析/序列化、路由分发、`Operation` 槽位机 | 见第 6.2 节精确绑定方案 |
| `src/security/` | 会话 LRU、Origin/Host/CSRF、PSA-yielded PBKDF2、`ECWP` v1 二分查表、PKI/CSR/A-B 切换、Encrypted NVS 审计 | 见第 5 节 |
| `src/webui/` | `FEXTRA` 流式验签/防回滚/Zip-Bomb、CSP/ETag 组装、引用计数防 TOCTOU、`frontend_install_*` | 见第 6.4 节 |
| `src/sub/` | 静态脏标位图、三级背压字节账本、1:1 交替调度、频率合并、`FI-01..FI-03` | 见第 6.3 节 |
| `test/include/esp_cockpit_test_fi.h` | 私有白盒故障注入头文件 | 仅 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y` 可包含，严禁进入 `include/` |

---

## 3. 四上下文并发模型、无死锁异步回包与锁全序

### 3.1 执行上下文划分（Context A / B / C / D）

ESP-IDF 原生 `esp_http_server` 默认在单一任务内轮询全部 TCP/TLS socket；此外，经核查 `ESP-IDF v6.1.1` 源码（`httpd_main.c:213-246, 544`、`httpd_txrx.c:715-745`、`httpd_ws.c:832-864`），`hd->ctrl_sock_semaphore` 容量仅为 `CONFIG_LWIP_UDP_RECVMBOX_SIZE`（默认 **6**），且在 `httpd_process_ctrl_msg()` 执行完 `(*msg.hc_work)()` **之后**才调用 `xSemaphoreGive()`。若在 `httpd_queue_work()` 回调（Context A）内调用内部无条件执行 `xSemaphoreTake(..., portMAX_DELAY)` 的 `httpd_req_async_handler_complete()`，当 6 个控制槽占满时将 **100% 自锁死锁**；同时跨任务调用阻塞式 `httpd_ws_send_data()` 也会违背“Context C 绝不阻塞网络等待”并引入停机死锁风险。

因此组件采用 **4 类严格隔离的执行上下文**：

```text
                       [Client HTTPS / WSS]
                                │
                                ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Context A: httpd 单任务事件循环 (栈 10 KiB, 非阻塞 I/O)                    │
│ - TLS 握手/收发、静态页 4 KiB 流式发送、WS 帧接收与预握手 401/403 拒绝        │
│ - POST /rpc 步骤 1~5 预检（公开方法/CSRF/Cookie/词法/参数/ECWP）            │
│ - 出站排空回调（单标志合并唤醒）：httpd_resp_send / httpd_ws_send_frame_async│
└──────────┬────────────────────────┬──────────────────────▲──────────────┘
           │ 异步挂起 req            │ 有界 FIFO RPC 队列    │ 单标志合并唤醒
           │ (KDF 任务队列)          │ (满/超时返 -32006)    │ (最多 1 个 in-flight)
           ▼                        ▼                      │
┌────────────────────────┐ ┌────────────────────────┐ ┌────┴──────────────┐
│ Context B: KDF Worker  │ │ Context C: 唯一应用回调 │ │ 有界出站发送队列    │
│ 固定 2 任务(栈 >=12KiB) │ │ 工作线程 (栈 8 KiB)     │ │ (Outbound Queue)  │
│ - PSA-yielded PBKDF2   │ │ - 1:1 交替调度 RPC 与   │ │ - 待发 HTTP 响应   │
│ - 每2000轮 yield+cancel│ │   脏属性刷新            │ │ - 待发 WSS 通知/帧 │
│ - PSRAM 工作区 + zeroize│ │ - 调回调前放全部内部锁   │ │ - 关闭/1012/4401帧│
└──────────┬─────────────┘ └───────────┬────────────┘ └────────┬──────────┘
           └───────────┬───────────────┘                       │ 发送完成后的 req*
                       ▼                                       ▼ 投入回收队列
              [写结果入出站队列]                    ┌───────────────────────────┐
                                                   │ Context D: 生命周期与定时   │
                                                   │ 调度任务 (栈 6 KiB)        │
                                                   │ - 唯一允许调 async_complete│
                                                   │ - event_handler 派发       │
                                                   │ - 窗口/WS Ping/Op/审计/过期│
                                                   │ - cert.import 异步热重载   │
                                                   │ - set_external_network_ready│
                                                   └───────────────────────────┘
```

### 3.2 无死锁异步回包与 WS 发送铁律

1. **禁止在 Context A 调用 `httpd_req_async_handler_complete()`**：Context A 的出站排空回调执行 `httpd_resp_send()`（必要时带 `Connection: close`）后，**严禁**就地调用 `httpd_req_async_handler_complete(req)`，而是将 `req` 指针推入独立的 `req_reclaim_queue`（容量 **`>= max_open_sockets`**，建议 `16`；基于“每 TCP socket 同时至多 1 个异步 `httpd_req_t`”不变量，保证 Context A `xQueueSend(..., 0)` 永不阻塞、永不溢出），由 **Context D（非 `httpd` 任务）** 统一调用 `httpd_req_async_handler_complete(req)`。
2. **禁止跨任务调用阻塞式 `httpd_ws_send_data()`**：所有 HTTP 异步响应、WSS 通知、Ping 帧、`4401`/`1012` Close 帧统一进入组件有界 `outbound_queue`；入队后通过原子 CAS 将 `outbound_drain_scheduled` 从 `false` 置为 `true`，**仅首次置位成功者**调用一次 `httpd_queue_work(hd, outbound_drain_cb, inst)`。
3. **排空与防饥饿**：`outbound_drain_cb`（在 Context A 执行）每轮最多连续发送 `OUTBOUND_DRAIN_BUDGET`（默认 `8`）条消息；每次向 WSS 发送帧后立即调用 `httpd_sess_update_lru_counter(hd, fd)` 防止 LRU 误驱逐。退出前清除 `outbound_drain_scheduled`，若队列仍非空则再次触发单次调度。
4. **`httpd_queue_work()` 满载退避**：由于 `CONFIG_HTTPD_QUEUE_WORK_BLOCKING=n` 默认快失败，若 `httpd_queue_work()` 返回非 `ESP_OK`，则清除 `outbound_drain_scheduled` 并由 Context D 在 `10 ms` 定时 tick 触发重试唤醒，避免丢消息或忙等。
5. **Context B 取消与零阻塞冷却**：Context B 为固定 2 个常驻 Worker 任务（对应 `max_concurrent_password_verifications = 2`，运行期若配置为 `1` 则以信号量限并发）。`maxLoginDelayMs` 失败冷却窗在 Context A/预分发层基于单调时间戳拦截并返回 HTTP `429`，**严禁在 Context B 内睡眠阻塞**。PBKDF2 每 2,000 轮调用 `vTaskDelay(1)` 并检查原子 `kdf_cancel` 标志；`stop()` 置位 `kdf_cancel` 后可在 `<= ~120 ms` 内安全中断并清零缓冲退出。

### 3.3 严格锁层次（Lock Ordering: L0 → L7）

任意线程同时持有两把及以上锁时，**必须**严格按照编号从小到大顺序获取，严禁反向加锁；**严禁**持任意内部锁调用宿主应用回调（`read`/`write`/`invoke`/`event_handler`）、`httpd_resp_send()`、`httpd_ssl_stop()`、`vTaskDelay()` 或等待其他任务完成：

| 层级 | 锁名称 | 原语 | 保护范围 |
| :---: | :--- | :--- | :--- |
| **L0** | `g_quota_lock` | 全局静态互斥锁 | 进程级活动 Web 服务配额槽位与 `MANAGED_WIFI` 唯一实例计数 |
| **L1** | `maintenance_lock` | **原子占用标志**（或由 `L2 state_lock` 保护的 `bool maintenance_busy` + `owner_tag`；**严禁使用 FreeRTOS Mutex**） | 串行化 `cert.csr.generate`、`cert.import`、`POST /recovery/csr`、`POST /recovery/cert`、`factory_reset`、`frontend_install_*` 与宿主 `maintenance_lock_acquire/release`（非阻塞 CAS 获取，忙则返 `ESP_ERR_INVALID_STATE` / `-32006` / 恢复端点 `503`；因 `cert.import` 涉及 Context C 获取、Context D 释放的显式所有权移交，FreeRTOS Mutex 跨任务 `xSemaphoreGive()` 会触发 `configASSERT(pxCurrentTCB == pxMutexHolder)`） |
| **L2** | `state_lock` | 实例互斥锁 | 生命周期状态、`kdf_cancel`、`network_ready`、窗口状态、事件处理器表、`httpd` 实例句柄与 `active_bundle` 引用计数元数据 |
| **L3** | `session_lock` | 实例互斥锁 | RAM 会话表、LRU 序、登录限流/冷却窗状态、连接表（HTTP/WSS 活跃 fd 与 `session_id` 映射） |
| **L4** | `sub_lock` | 实例互斥锁 | 订阅注册表、静态脏标位图、三级背压字节账本、1:1 轮转游标、`refresh_fault` |
| **L5** | `op_lock` | 实例互斥锁 | `Operation` 槽位池、`generation` 计数器、终态结果/错误拷贝 |
| **L6** | `rpc_queue_lock` | 实例互斥锁 | FIFO RPC 等待队列、参数总字节预算计数、`outbound_queue` 与 `req_reclaim_queue` |
| **L7** | `nvs_audit_lock` | 实例互斥锁 | Encrypted NVS 读写、A/B 证书切换事务、环形审计序号与 RAM 聚合窗口 |

### 3.4 `start()` / `stop()` / `del()` 生命周期、排空防 UAF 与重入拦截

1. **回调内重入拦截**：`esp_cockpit_stop()` 与 `esp_cockpit_del()` 入口立即比较 `xTaskGetCurrentTaskHandle()`；若等于 `inst->worker_task`（Context C）或 `inst->lifecycle_task`（Context D），立即返回 `ESP_ERR_INVALID_STATE`。
2. **`stop()` 确定性排空顺序（严禁 UAF）**：
   1. 在 `L2 state_lock` 下将状态迁移为 `STOPPING`（拒绝新 RPC/WS/KDF 入队；若已为 `STOPPED` 或 `CREATED` 则幂等返回 `ESP_OK`）；
   2. 置位 `kdf_cancel = true`，中止 `rpc_queue` 与 `kdf_queue` 中所有尚未开始执行的挂起项（若带 `httpd_req_t *` 则直投 `req_reclaim_queue`）；**在 `state == STOPPING`（或 `tls_reloading == true`）期间，Context B/C 收尾的 HTTP 异步请求严禁再入 `outbound_queue`，必须直投 `req_reclaim_queue`**；
   3. 向全部活跃 WSS 连接入队关闭通知并唤醒 Context A（最长等待 `200 ms` 刷出）；
   4. 同步等待 Context B 与 Context C 完成当前在途任务并确认 `in_flight_kdf == 0 && worker_busy == false`；随后在 `L6 rpc_queue_lock` 下将 `outbound_queue` 中所有尚未被 Context A 取出的 HTTP `httpd_req_t *` 全部摘出并转投 `req_reclaim_queue`（防止 `outbound_drain_cb` 已停机/退避时 Step 5 死等）；
   5. 等待 Context D 排空全部 `req_reclaim_queue`（确认 `pending_async_reqs == 0`，保证无悬空 `httpd_req_t *`）；
   6. 若恢复 SoftAP 窗口打开，按第 4.4 节对称销毁端口 80 服务、`ap_netif` 与（若组件拥有）Wi-Fi 驱动；否则调用 `httpd_ssl_stop(hd)`（**注意**：加载进 `httpd_ssl_start` 的临时私钥副本已在启动后清零）；
   7. 清空 RAM 会话表、连接表、订阅表、未消费 `outbound_queue`；在 `L5 op_lock` 下使全部在途 `Operation` 槽位递增 `generation` 失效；
   8. 释放 `L0 g_quota_lock` 配额槽位，状态置为 `STOPPED` 并派发状态变化事件。
3. **`stop() → start()` 状态复位边界**：下次 `start()` 成功时清除 `refresh_fault` 与 `kdf_cancel`、重新初始化 `esp_cockpit_sub` 唤醒机制、重新读取 Encrypted NVS 证书与凭据（`Operation` 槽位 `generation` 持续单调递增，不回零）。
4. **`start()` 失败回滚**：任意步骤（NVS 打开、证书加载、配额申请、任务创建、`httpd_ssl_start`）失败均逆序释放已获取资源，释放配额槽位并置回 `STOPPED`（或异步阶段置 `ERROR`），确保零泄漏。

### 3.5 `cert.import` 在 `READY` 态重载 HTTPS/WSS 状态机

`esp_https_server` 不支持运行期热替换 TLS 证书，且严禁在 Context A 内调用 `httpd_ssl_stop()`。`READY` 态执行 `cert.import` 的严格时序如下：

1. 获取 `L1 maintenance_lock`（非阻塞 CAS，忙则返回 `-32006`）；
2. 在 Context C/D 校验新证书链并按第 5.4 节两阶段 NVS A/B 提交新证书/私钥、删除 `pending_key`、写入 `"cert_rotated"` 审计记录；
3. 将 `{"imported": true, "notBeforeUnix": "...", "notAfterUnix": "..."}` 放入 `outbound_queue`，**附带重载触发标志 `trigger_tls_reload = true`**，同时将 `L1 maintenance_lock` 所有权移交 Context D；
4. Context A 将响应刷出到 socket 后，回包完成勾子向 Context D 投递 `CMD_RELOAD_TLS` 事件（HTTP 挂起请求仍由 Context D 完成回收）；
5. Context D 执行重载前安全排空（宿主直接调用 `esp_cockpit_import_certificate()` 同路径）：在 `L2 state_lock` 下置位 `tls_reloading = true`（拒绝新异步 HTTP/WS/KDF 入队）与 `kdf_cancel = true` → 向全部活跃 WSS 连接入队 Close Code **`1012`**（Service Restart）并等待排空最多 `200 ms` → 中止未启动的 `rpc_queue`/`kdf_queue` 挂起项（带 `httpd_req_t *` 直投 `req_reclaim_queue`）→ 等待 `in_flight_kdf == 0 && worker_busy == false`（期间收尾的 HTTP `req *` 严禁再入 `outbound_queue`，直投 `req_reclaim_queue`）→ 在 `L6 rpc_queue_lock` 下将 `outbound_queue` 中残留未发的 HTTP `req *` 全部转投 `req_reclaim_queue` 并等待 `pending_async_reqs == 0`；
6. Context D 调用 `httpd_ssl_stop()`（**保留 RAM 会话表 `sessions[]` 与 `Operation` 槽位**，使前端重连后不登出），随后用新证书/私钥立即调用 `httpd_ssl_start()`（使用后立即 `mbedtls_platform_zeroize()` 临时私钥 PEM 缓冲）；
7. 若重载成功，清零 `tls_reloading` 与 `kdf_cancel`，保持 `READY` 并由 Context D 释放 `L1 maintenance_lock`；若重载失败，清零 `tls_reloading`、切入 `ERROR`、清空临时私钥缓冲、派发 `ESP_COCKPIT_EVENT_STATE_CHANGED` 并释放 `L1 maintenance_lock`。

---

## 4. 传输层、`httpd_ssl_config_t` 固化模板与 `ESP-IDF v6.1.1` 坑点清单

### 4.1 强制 TLS 与 `httpd_ssl_config_t` 初始化模板

对照 `03-spec-wire-protocol.md §1.1` 与 `ESP-IDF v6.1.1` `esp_https_server.h:133-244`、`esp_tls_mbedtls.c:935-956`：

```c
/* Static zero-terminated ECDHE + AEAD whitelist (TLS 1.3 + TLS 1.2). */
static const int k_cockpit_ciphersuites[] = {
#if defined(MBEDTLS_TLS1_3_AES_128_GCM_SHA256)
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
#endif
#if defined(MBEDTLS_TLS1_3_AES_256_GCM_SHA384)
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
#endif
#if defined(MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256)
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
#endif
#if defined(MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
#endif
    0
};

httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
/* Mbed TLS 4.1.1 removed TLS 1.0/1.1; keep ESP_TLS_VER_ANY so TLS 1.3 stays enabled
 * (ESP_TLS_VER_TLS_1_2 caps max version to TLS 1.2 in esp_tls_mbedtls.c:947-948). */
conf.tls_version = ESP_TLS_VER_ANY;
conf.ciphersuites_list = k_cockpit_ciphersuites;
conf.session_tickets = false;
conf.port_secure = inst->config.http.https_port;
conf.httpd.stack_size = 10240;
conf.httpd.max_open_sockets = 12;          /* + 3 internal sockets = 15 <= LWIP_MAX_SOCKETS(>=20) */
conf.httpd.max_resp_headers = 16;          /* Default 8 overflows GET / and Set-Cookie login responses! */
conf.httpd.max_uri_handlers = 8;
conf.httpd.lru_purge_enable = true;
conf.httpd.close_fn = cockpit_https_close_fn;
conf.httpd.open_fn = cockpit_https_open_fn;
if (inst->has_bind_if) {
    conf.httpd.if_name = &inst->bind_ifr;  /* Owned by inst, outlives httpd! */
}
```

> **响应头容量核验**：`GET /` 同时包含 `Content-Encoding`、`Content-Security-Policy`、`Cache-Control`、`ETag`、`X-Content-Type-Options`、`Referrer-Policy`、`X-Frame-Options`、`Strict-Transport-Security`（8 个）；`POST /rpc` 登录还需 `Set-Cookie` 与 `Connection`（9~10 个）。因此 **`max_resp_headers` 必须 `>= 16`**，严禁沿用默认 `8`。

### 4.2 防 `lru_purge_enable` 误驱逐 WSS 与连接准入

实查 `ESP-IDF v6.1.1` `httpd_sess.c:106-119`，`HTTPD_TASK_FIND_LOWEST_LRU` 仅跳过 `for_async_req == true`，**不跳过 `ws_handshake_done == true`**，且 `httpd_ws_send_frame_async()` 不更新 `lru_counter`。因此采用双重防线：
1. 在 Context A 每次向 WSS 连接发送推送或 Ping 后显式调用 `httpd_sess_update_lru_counter(hd, fd)`；
2. 在 URI handler 与 `ws_pre_handshake_cb` 入口层独立统计活跃 HTTP 与 WSS 连接数，超出 `limits.max_http_connections` 或 `limits.max_websocket_connections` 时立即返回 HTTP `503` + `Connection: close`，防止突发短连接挤占触发 LRU 驱逐活跃 WSS（注意：`ESP-IDF v6.1.1` `https_server.c:222` 忽略 `global_ctx->open_fn` 返回值，`open_fn` 仅可用于连接计数统计，不可用于拒连）。

### 4.3 `ws_pre_handshake_cb` 精确 `401`/`403` 与 WSS 帧安全

1. **握手拒接响应**：`ESP-IDF v6.1.1` `httpd_uri.c:341-344` 中 `ws_pre_handshake_cb()` 若直接返回 `ESP_FAIL`，`httpd` 仅断开 TCP 而不发送 HTTP 状态码。组件在拒绝握手时**必须**先调用 `httpd_resp_set_status(req, "403 Forbidden" / "401 Unauthorized")` + 安全响应头 + `httpd_resp_send(req, "", 0)`，再返回 `ESP_FAIL`。
2. **Ping/Pong 与分片帧**：WS 注册项设置 `handle_ws_control_frames = true`；Context D 按 `ws_ping_interval_ms`（默认 `15 s`）入队 `HTTPD_WS_TYPE_PING` 帧，超过 `ws_pong_timeout_ms`（默认 `10 s`）未收到 Pong 则关闭对应 fd 并清理订阅。分片重组缓冲按 `MALLOC_CAP_SPIRAM` 分配，累计字节超过 `limits.max_request_bytes` 时立即发 Close 并断连。
3. **同连接在途重复 `id`**：每路 WSS 连接维护固定大小在途请求 `id` 环/表（深度等于并发限额）；收到与在途请求重复的 `id` 时不执行第二个请求，记录本地诊断并立即断开该 WSS 连接。

### 4.4 本地身份恢复通道与极简单页（`http://192.168.4.1`）

1. **独立极简恢复单页**：与 `webui_default.gz` 完全解耦，作为独立静态 `.rodata` HTML 常量编译进 `src/transport/esp_cockpit_recovery_html.h`（仅包含 CSR 下载按钮、证书文件/PEM 上传表单与状态展示）。页面遵循零外网、零内联事件/样式属性，包含**至多唯一 `<style>` 与唯一 `<script>`**，其 SHA-256 哈希在构建/提交时固化并随 `Content-Security-Policy: default-src 'none'; script-src 'sha256-...'; style-src 'sha256-...'; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'` 下发。
2. **`POST /recovery/cert` 双格式支持**：接受 `application/x-pem-file`（直接读取 NUL 归一化后校验 PEM）与 `application/json`（`{"certPem": "..."}`，经第 6.2 节严格 JSON 校验），均受 `maxRequestBytes` 与 `maintenance_lock` 保护（锁忙返 HTTP `503` + `{"error":"busy",...}`）。
3. **恢复窗口 Wi-Fi 驱动所有权与切换顺序**：
   * 原子切入 `PROVISIONING`，停止常规 HTTPS/WSS 监听；
   * 调用 `esp_wifi_get_mode(&mode)` 判定驱动状态：返回 `ESP_ERR_WIFI_NOT_INIT` 时置 `inst->owns_wifi_driver = true` 并调用 `esp_wifi_init()`；否则 `owns_wifi_driver = false`；
   * 创建自定义键 `"esp_cockpit_rec_ap"` `ap_netif`，配置静态 IP `192.168.4.1/24` 并启动 WPA2-PSK SoftAP 及绑定 `if_name` 的端口 80 服务；
   * 关闭时逆序：销毁端口 80 服务 → `esp_netif_dhcps_stop()` → `esp_wifi_stop()` → `esp_netif_destroy_default_wifi(ap_netif)` → 仅当 `owns_wifi_driver == true` 时调用 `esp_wifi_deinit()` → 释放配额并切回 `WAITING_FOR_NETWORK`。

### 4.5 `ESP-IDF v6.1.1` BSP 冒烟坑点编码必检清单

1. `httpd_config_t.if_name` 仅保存指针，其指向的 `struct ifreq` **必须**嵌入 `struct esp_cockpit` 实例结构体，生命周期长于 `httpd`。
2. 注册 `conf.httpd.close_fn` 后，`esp_http_server` **不再自动关闭 `sockfd`**；`close_fn` 内必须清理连接/订阅映射后显式调用 `close(sockfd)`。
3. 创建隔离 SoftAP 接口时：**严禁清除 `ESP_NETIF_FLAG_AUTOUP`**（必须保留 `ESP_NETIF_INHERENT_DEFAULT_WIFI_AP()` 默认 `AUTOUP | DHCP_SERVER` 标志，否则 `esp_netif_lwip.c:1271` 不会调用 `netif_set_up()` / `netif_set_link_up()` 与 `dhcps_start()`，导致 `192.168.4.1:80` 与 DHCP 不可达）；**必须**调用 `esp_wifi_set_default_wifi_ap_handlers()`（`Config-A` 与 `Config-B` 均不可遗漏，`esp_netif_create_wifi()` 不会自动注册）；修改静态 IP `192.168.4.1/24` 前后必须配对调用 `esp_netif_dhcps_stop()` / `esp_netif_dhcps_start()`；销毁接口必须调用 `esp_netif_destroy_default_wifi(ap_netif)`（防 `20 B/cycle` 泄漏）。
4. `esp32s31` 启用 200 MHz Octal PSRAM 时，RGMII 板级配置须启用 `CONFIG_ETH_EMAC_RGMII_TX_CLK_SRC_APLL=y` 避开 400 MHz MPLL 冲突。
5. WS 升级握手在 `v6.1.1` `httpd_uri.c` 中不再调用 `uri->handler`，必须通过 `ws_pre_handshake_cb` 与 `ws_post_handshake_cb` 鉴权与登记连接。
6. 禁止在 `httpd_queue_work` 回调（Context A）内调用 `httpd_req_async_handler_complete()`（见第 3.2 节）；`esp_https_server` 的 `open_fn` 返回值会被 `https_server.c:222` 忽略，连接限流须在请求 handler / `ws_pre_handshake_cb` 中执行。

---

## 5. 安全核心、Encrypted NVS 掉电原子协议与 `ECWP` v1 精确规格

### 5.1 Session、Cookie、`Origin`/`Host` 与限流冷却窗

1. **Session 表结构（仅存 RAM，`L3 session_lock`）**：
   ```c
   typedef struct {
       bool active;
       uint8_t session_id[32];     /* 256-bit CSPRNG via esp_fill_random() */
       uint8_t csrf_token[32];     /* 256-bit CSPRNG, hex-encoded on wire */
       int64_t created_us;         /* Monotonic esp_timer_get_time() */
       int64_t last_active_us;     /* Immune to SNTP wall-clock jumps */
       uint64_t lru_seq;           /* Monotonic access counter for LRU eviction */
   } cockpit_session_t;
   ```
   * Cookie 解析逐 `;` 拆分，精确匹配 `esp_cockpit_session=`；若出现**多个同名 `esp_cockpit_session` Cookie** 一律拒绝（返 `401`）；
   * 查找会话时遍历全部 `max_sessions` 槽位并使用 `mbedtls_ct_memcmp()` 恒定时间比对 32 字节原始值；
   * 满载新登录按最小 `lru_seq` 淘汰最久未活跃会话，向其绑定 WSS 入队 `4401` Close 帧并记入 `"session_revoked"` 审计；
   * Context D 每 10 s 扫描一次，将空闲 `>= 30 min` 或存续 `>= 24 h` 的会话立即注销并以 `4401` 断开对应 WSS。
2. **`Origin` / `Host` 校验与截断防护**：
   * 调用 `httpd_req_get_hdr_value_len()` 与 `httpd_req_get_hdr_value_str()`；返回值等于 `ESP_ERR_HTTPD_RESULT_TRUNC` 或值内含逗号/空白拼接的多值 `Origin`/`Host` 时一律拒绝（`403` / `400`）。注：`esp_http_server` 公开 API 仅返回首个匹配头行，无法枚举重复同名 HTTP 头行（`struct httpd_req_aux` 为私有），故本层不承诺拦截多条同名 `Origin`/`Host` 行；单 `Cookie` 头内的多个同名 `esp_cockpit_session=` 则严格拆分 `;` 后拒绝；
   * `Origin` 须精确匹配 `https://<device_hostname>`（`https_port == 443`）或 `https://<device_hostname>:<https_port>`（`https_port != 443`），scheme 与 host 大小写不敏感；恢复端点强制 `Host: 192.168.4.1`（`POST /recovery/*` 另强制 `Origin: http://192.168.4.1`）。
3. **登录限流与非阻塞渐进冷却窗（`L3 session_lock`）**：
   * `auth.login` 与 `auth.password.change` 共享固定容量时间戳环（`max_login_attempts_per_minute`）；`login_failure_window_ms` 内累计失败次数 `f`：前 `3` 次无冷却，`f >= 4` 时冷却时间 `delay_ms = min(max_login_delay_ms, 500u << min(f - 4u, 8u))`，设置 `next_allowed_login_us = now_us + delay_ms * 1000`；
   * 冷却窗未到期时在步骤 6 直接返回 HTTP `429`；成功登录后清零 `f` 与冷却时间戳；`auth.initialize` 不受 `login_failure` 冷却窗阻塞（仅受 Context B 并发/排队槽位保护，详见 `03-spec-wire-protocol.md §2` 步骤 6）。
4. **密码首尾空格归一化一致性**：`auth.initialize`、`auth.password.change`（含 `currentPassword` 与 `newPassword`）以及 `auth.login` 统一先裁剪首尾 ASCII 空格 `0x20`（保留内部空格）；`ECWP` 弱密码表查表**仅**作用于设置新密码（`auth.initialize.password` 与 `auth.password.change.newPassword`）。

### 5.2 PBKDF2-HMAC-SHA-256（PSA-yielded）实机校准与敏感缓冲零化

基于 `ESP32-S31NRV16 @ 320 MHz`、`CONFIG_MBEDTLS_HARDWARE_SHA=y`、`Mbed TLS 4.1.1` 实测：

| 实现方式 | 迭代轮数 | 单路耗时 | 2 路并发墙钟 | 备注 |
| :--- | :---: | :---: | :---: | :--- |
| 原生 `psa_key_derivation` | `100,000` | `8,400 ms` | `16,876 ms` | 单核忙等，高轮次饿死 `IDLE0` |
| 原生 `psa_key_derivation` | `150,000` | `12,605 ms` | `25,387 ms` | 触发 `task_wdt` |
| 原生 `psa_key_derivation` | `200,000` | `16,909 ms` | `33,762 ms` | 触发 `task_wdt` |
| **PSA-yielded（冻结选型）** | **`100,000`** | **`6,003 ms`** | **`12,629 ms`** | 每 2,000 轮 `vTaskDelay(1)` + `kdf_cancel` 检查，`hwm=10,464 / 12,288 B`，`max_jitter=0 ms`，零 WDT |

* 默认值：`CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS = 100000`（注：双核 2 路并发 ~13.9 s 超过常见 10 s 客户端超时，通用 WebUI 认证请求须设置 `>= 25 s` 客户端超时，且 Context B 排队与普通 RPC `max_queue_wait_ms` 相互独立）。
* **强制清零清单**：`key_block`、`ipad`、`opad`、`inner_in`、`outer_in`、`u`、`t`、明文密码缓冲、PEM/DER 私钥缓冲、`psa_destroy_key()` 句柄与 `ECWP` 栈上小写折叠缓冲（`<= 128 B`）使用完毕（含取消/出错路径）均**必须**立即调用 `mbedtls_platform_zeroize()`。

### 5.3 `ECWP` v1 离线弱密码拒绝表（字节序已明确 + 参考测试向量）

* **数据源与构建链**：
  * 主源：UK NCSC Top 100k（OGL v3.0，贡献 `1,188` 条）；补充源：SecLists `xato-net-10-million-passwords-1000000.txt`（MIT，贡献 `8,812` 条）；精确 commit SHA 与许可声明见 `assets/weak_passwords_default.NOTICE`；
  * 源文件 `assets/weak_passwords_default.txt` 共 `10,000` 条唯一规范化条目，LF 分隔，**严禁解析 `#` 注释语法**；
  * 生成器 `tools/gen_weak_passwords.py`（纯 Python 3 标准库）支持 `--input`、`--output-bin`、`--max-entries`（相对路径以 `${CMAKE_SOURCE_DIR}` 为基准）；过滤后 `N == 0`、文件不存在或出现 64 位冲突时立即非 0 退出触发构建期 `FATAL_ERROR`。
* **二进制布局（`80,016 B` XIP `.rodata`，`0 B` SRAM / `0 B` PSRAM）**：

  | 偏移 | 字段 | 类型（内存字节序） | 取值 / 语义 |
  | :---: | :--- | :--- | :--- |
  | `0x00` | `magic` | `char[4]` | `"ECWP"`（`0x45, 0x43, 0x57, 0x50`） |
  | `0x04` | `version` | `uint16_t`（小端） | `1` |
  | `0x06` | `flags` | `uint16_t`（小端） | `0x0001`（bit 0 = ASCII 小写折叠；bits 1..15 = `0`） |
  | `0x08` | `entry_count` | `uint32_t`（小端） | `N`（默认 `10,000`） |
  | `0x0C` | `reserved` | `uint32_t`（小端） | `0` |
  | `0x10` | `digests[N]` | `uint64_t[N]`（**小端 `uint64_t` 整数**） | 按数值**严格升序**排列；每项值 = `int.from_bytes(SHA-256("esp-cockpit:weakpw:v1:" \|\| ascii_lower(trimmed_password))[:8], "big")`，以小端 `uint64_t`（`struct.pack("<Q", val)`）写入 |

* **C 端计算与二分查表**：计算 32 字节 SHA-256 后按大端读取 `h[0..7]` 拼装为 `uint64_t key`，随即清零栈缓冲；直接对 `(const uint64_t *)(table + 0x10)`（按小端逐字读取防非对齐访问）执行 `O(log2 N)` 二分查找（至多 14 次比较）。单次撞库假阳性概率约 $10^4 / 2^{64} \approx 5.4 \times 10^{-16}$。
* **实算参考测试向量**（`assets/weak_passwords_default.txt` 已核验）：

  | 输入词（规范化后） | 是否命中默认表 | `digest64`（大端前 8 字节整数值） |
  | :--- | :---: | :---: |
  | `q1w2e3r4t5y6` | **命中**（第 1 条） | `0x14f325ddf4543056` |
  | `pe#5gz29ptzmse` | **命中**（含 `#`） | `0xee0512efb956708a` |
  | `password123456` | **命中** | `0x749edf616ee351ad` |
  | `123456789012` | **命中** | `0x871f6c4d9bf75cf5` |
  | `letmein12345` | 未命中 | `0x94b7d8e45395c095` |

### 5.4 Encrypted NVS 键空间与 A/B 双槽掉电原子协议（`FI-05`）

* **分区打开与加密检测**：`tls.storage_partition != NULL` 时使用 `nvs_open_from_partition(part, ns, NVS_READWRITE, &h)`，否则 `nvs_open(ns, ...)`；若编译期 `!CONFIG_NVS_ENCRYPTION`，`start()` 输出明确安全警告 `ESP_LOGW`（生产构建应强制开启 HMAC Encrypted NVS）。
* **NVS Key Schema（全部 `<= 15 B`）**：

  | Key 名 | 类型 / 大小 | 格式与语义 |
  | :--- | :--- | :--- |
  | `kdf_cred` | blob（`~64 B`） | `[version:u8=1][alg_id:u8=1(PBKDF2-SHA256), 2=reserved Argon2id][reserved:u16=0][iterations:u32 LE][salt:16 B][derived_key:32 B]` |
  | `cert_meta` | blob（`16 B`） | `[magic:u32='CMTA'][version:u16=1][active_slot:u8 (0=none,1=A,2=B)][reserved:u8][generation:u32 LE][crc32:u32 LE]` |
  | `cert_a` / `cert_b` | blob（`<= 4 KiB`） | NUL 结尾 PEM 证书链（槽位 A / B） |
  | `key_a` / `key_b` | blob（`<= 2 KiB`） | NUL 结尾 PEM ECDSA P-256 私钥（槽位 A / B） |
  | `pend_key` | blob（`<= 2 KiB`） | 未消费待轮换私钥 PEM（跨重启与恢复窗口留存；`factory_reset` 擦除，`cert.import` 晋升后擦除） |
  | `aud_meta` | blob（`24 B`） | `[boot_id:u32][next_seq:u64][dropped:u64][head_idx:u32]` |
  | `aud_0000`..`aud_NNNN` | blob（固定 `40 B`） | `[seq:u64][boot_id:u32][uptime_ms:u64][utc_ts:i64][flags:u8(time_valid)][actor:u8][event_type:u8][reserved:u8][count:u32][crc32:u32]` |

* **A/B 双槽掉电原子切换协议（保障 `FI-05`）**：
  1. 确定非活动目标槽位 `target = (active_slot == 1) ? 2 : 1`；
  2. 将新证书链写入 `cert_b`/`cert_a`、待晋升私钥写入 `key_b`/`key_a`，执行第 1 次 `nvs_commit()`（**注入点 `FI-05` 若在此处掉电，重启仍读取原完整 `active_slot`**）；
  3. 更新 `cert_meta.active_slot = target`、`generation++`、重算 CRC32，执行第 2 次 `nvs_commit()`（**若此处掉电，NVS 页事务回滚保证旧槽位或新槽位之一完整**）；
  4. 擦除 `pend_key` 并执行第 3 次 `nvs_commit()`（启动时若发现 `pend_key` 与当前活动槽位公钥完全一致，自动清理残留 `pend_key`）。
* **24 KiB NVS 分区容量核算**：默认 `AUDIT_RING_CAPACITY = 64` 槽约占 `64 × ~96 B ≈ 6 KiB`（含 NVS 页元数据开销），叠加 `kdf_cred` + 双槽证书/私钥 + `pend_key` 共约 `14~18 KiB`，在 `24 KiB` 默认 `nvs` 分区可运行但裕量偏紧；**若产品将 `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY` 调大超过 `128`，必须在分区表中扩容 `nvs`（建议 `>= 64 KiB`）**。
* **`factory_reset()` 原子顺序**：持 `L1 maintenance_lock` → 擦除 `kdf_cred`、`pend_key` 与全部 `aud_*` → 写入首条 `"factory_reset"` 记录 → 单次 `nvs_commit()` → 保留 `cert_meta`、`cert_a/b`、`key_a/b` → 清空全部 RAM 会话并以 `4401` 断开全部 WSS。

### 5.5 Mbed TLS 4.1.1（TF-PSA-Crypto）PKI 完整调用链

1. 启动期调用一次 `psa_crypto_init()`（幂等）。
2. **`generate_csr()` / `POST /recovery/csr`**：
   * `POST /recovery/csr` 若 NVS 已有有效 `pend_key`，先幂等加载复用；否则（及 `generate_csr()` 每次调用）执行：`psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1))`、`psa_set_key_bits(&attr, 256)`、`psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256))`、`psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT)` → `psa_generate_key()` → `mbedtls_pk_copy_from_psa()` → `mbedtls_pk_write_key_pem()` 写 `pend_key` 至 Encrypted NVS；
   * 使用 `mbedtls_x509write_csr_init()` + `mbedtls_x509write_csr_set_md_alg(MBEDTLS_MD_SHA256)` + `set_key()` + `set_subject_name("CN=...")` + 原生 `mbedtls_x509write_csr_set_subject_alternative_name()`（`x509_csr.h:289`，写入 DNS SAN 避免手写 ASN.1 DER）+ `mbedtls_x509write_csr_pem()`（**注意：Mbed TLS 4.1.1 已移除 RNG 回调参数**）；完成后 `psa_destroy_key()` 与 `mbedtls_platform_zeroize()` 清理全部临时缓冲。
3. **`import_certificate()`**：
   * 解析 `ca_bundle_pem` 与输入 `cert_pem`（验证 NUL 结尾与完整链）；
   * 调用 `mbedtls_x509_crt_verify()` 并挂接自定义 `verify_cb`：当 `trusted_utc == false` 时，仅屏蔽 `MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE`，其余错误（签名失败、不可信根、用途不符）一律拒接（但仍独立校验 `valid_to > valid_from`）；
   * **严格 DNS SAN 校验**（遍历 `subject_alt_names`，匹配 `device_hostname` 大小写不敏感，**禁止回退到 CN**）；
   * 校验 `ServerAuth` EKU（`MBEDTLS_OID_SERVER_AUTH`）；
   * 从 `pend_key` 提取公钥并与叶证书公钥逐字节比对（必须为 `SECP_R1` 256 位一致公钥）。

---

## 6. 6 大核心子模块内部数据结构与边界设计

### 6.1 `src/core/` 完整静态校验清单

`esp_cockpit_new()` 在骨架校验基础上，完整实施：`namespace_id`（三段及以上点分小写 ASCII 反向域名、禁 `esp_cockpit` 前缀）、`cluster_id`（`"endpoint/cluster"` 格式、禁重名）、`attribute/command/method` 标识字符集与长度（`<= limits.max_id_bytes`）、各维度数量 `<= limits.max_*`、`enum_values` 非空且与 `enum_labels` 等长、`default_value` 类型及 `min/max` 范围合法性、`initial_cert_pem`/`initial_key_pem` 成对校验、`storage_namespace` `1..15 B` 且非空。

### 6.2 `src/rpc/` 严格词法预扫描器与 `cJSON` 精确绑定 + `Operation`

1. **防 OOM 上限**：预扫描器强制限制 JSON 最大嵌套深度 **`16`**、最大 token 数 **`512`**（防 `cJSON` DOM 内存放大 OOM）、最大请求字节 `limits.max_request_bytes`。
2. **预扫描器与 `cJSON` 节点精确绑定**：
   * 单遍扫描输入 UTF-8 文本，同时完成：(a) 按对象嵌套栈比较**反转义后**的 UTF-8 键名拒绝重复键（拦截 `pass\u0077ord` 绕过）；(b) 显式拒绝字符串内嵌 `\u0000` 及 `< 0x20` 非法控制字节；(c) 遇到每个 JSON 数字 token 时按前序遍历序号记录 1 bit 至 `is_strict_integer` 位图（无 `.`、无 `e`/`E` 且在十进制语法内）；
   * 调用 `cJSON_ParseWithLengthOpts(buf, len, &parse_end, 0)`，要求 `parse_end` 之后仅剩 JSON 空白（` ` `\t` `\r` `\n`）；
   * 校验器按相同前序顺序递增 `num_idx` 查 `is_strict_integer` 位图：期望 `integer` 时若位为 `0` 则返 `-32602`（拦截 `42.0`、`1e2`），范围解析使用 `strtoll()` / `errno`（**严禁使用会饱和截断的 `cJSON.valueint`**）；
   * 64 位整数与 `bootId` 按十进制字符串编解码；响应序列化调用 `cJSON_PrintPreallocated()` 写入受 `max_response_bytes` 约束的 PSRAM 缓冲。
3. **`Operation` 槽位机（`L5 op_lock`）**：定长槽位数组 `[max_operations]`，每槽记录 `{in_use, generation(单调递增且永不为0), state(queued/running/succeeded/failed), created_us, updated_us, completed, total, result_copy, error_code, error_msg}`；`operationId` 编码为 `"<slot>-<generation>"`（防止 ABA/UAF）。
4. **`schema.list` 游标**：游标编码为 `<schemaVersion>:<nextIndex>`（Base64/hex 或 ASCII），校验 `schemaVersion` 不匹配时返 `-32009`（`stale_cursor`）。
5. **Context C 预分配输出缓冲**：实例创建时按 `max_string_bytes + 1`、`max_value_version_bytes + 1`、`max_error_message_bytes + 1` 在 PSRAM 预分配并复用 `read_result`/`write_result`/`callback_error` 的 scratch 缓冲。

### 6.3 `src/sub/` 无分配脏标位图、三级背压账本与 `FI-01..FI-03`

1. **静态脏标位图（零堆分配）**：在 `new()` 期按总可订阅属性数分配定长 `uint8_t dirty_bits[]` 与轮转游标 `refresh_cursor`；`esp_cockpit_attribute_changed()` 仅在 `L4 sub_lock` 下置位并唤醒 Context C（若唤醒信号投递失败或触发 `FI-03`，置 `refresh_fault` 并返 `ESP_FAIL`）。
2. **三级背压字节账本**：维护 `sub->pending_bytes`、`conn->pending_bytes` 与 `inst->pending_bytes`；每条待发通知在**入队 `outbound_queue` 前**原子预扣预算（若任意一级超限：正式订阅发送 `subscription.terminated` 并撤销订阅；临时订阅按 `FI-02` 撤销且不发 `terminated`，返 `-32005` 或断连），在 Context A 发送完成/丢弃后精确归还。
3. **1:1 公平交替调度与速率合并**：Context C 每次处理 `1` 条 FIFO RPC 后检查 `dirty_bits` 处理 `1` 个属性路径；若某订阅距上次推送不足 `1000 / max_updates_per_second_per_subscription` ms，仅更新路径最新快照标记等待下个推送窗口合并发出。
4. **快照竞态微状态机（`FI-01`）**：`subscribe` 先登记“临时订阅”并清零临时脏标 → 释放锁执行初始快照 `read`（若在此期间触发 `attribute_changed()` 则保留脏标并触发 `FI-01` 屏障）→ 快照成功后转为正式订阅并立即将响应入队；若存在脏标，在成功响应**之后**立即再排入一条最新 `subscription.report`，确保零状态丢失。

### 6.4 `src/webui/` 流式校验与防 TOCTOU

1. **引用计数保护 `GET /` 与 `frontend_install_commit()`**：活动前端元数据记录 `{source(fs/embedded), active_readers, pending_swap, bundle_version, etag, csp_hdr, path}`；`GET /` 在 `L2 state_lock` 下检查 `pending_swap`（为 `true` 时临时回退内嵌包或返 `503` 防持续读饥饿）并打开文件成功（失败则立即回退至内嵌包再发响应头）后 `active_readers++`，分 4 KiB 流式发送完毕后 `active_readers--`（归零时通知等待方）；`frontend_install_commit()` 写入 `.tmp` 并完成 `FEXTRA` 验签/防回滚检查后，在 `L2` 下置 `pending_swap = true` 并**立即释放 `L2`**，通过信号量/任务通知等待 `active_readers == 0`（严禁持 `L2` 阻塞等待），再执行 `rename()` 并刷新元数据、清零 `pending_swap`。
2. **掉电残留清理与 `If-None-Match`**：`start()` 自动删除 `fs_bundle_path + ".tmp"` 残留；`If-None-Match` 支持 `*`、逗号分隔列表及弱 ETag（`W/"..."`）剥离前缀后的精确比较。

---

## 7. 完整 SRAM / PSRAM 内存预算与 `cJSON` 碎片化策略

基于 `ESP32-S31NRV16`（16 MB Flash / 16 MB Octal PSRAM，`BLOCK_KEY3` HMAC Encrypted NVS）`2026-12-25` 归档冒烟基准（含 `--lru-stress 10`，`Config-B` Case 6 `internal_min=243,552 B`、`Config-A` `internal_min=216,492 B`，见 `docs/evidence/bsp-smoke-2026-12-25/`），完整组件预算规划如下：

| 模块 / 缓冲 / 任务 | 内存池 | 预算估算 | 说明与分配策略 |
| :--- | :--- | :---: | :--- |
| **Context A (`httpd`)** | Internal SRAM | 栈 `10 KiB` | TLS 缓冲经 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 走 PSRAM |
| **Context B (2× KDF Worker)** | Internal SRAM + PSRAM | 栈 `2 × 12 KiB = 24 KiB` | 中间工作区优先 PSRAM，用后零化 |
| **Context C (回调 Worker)** | Internal SRAM | 栈 `8 KiB` | 压测期以 `uxTaskGetStackHighWaterMark()` 校核 |
| **Context D (生命周期/定时)** | Internal SRAM | 栈 `6 KiB` | 承载 `event_handler`、重连/重载与 `async_complete` |
| **任务栈合计新增（相对裸冒烟）** | Internal SRAM | **约 `38 KiB`（含余量）** | `48 KiB` 总任务栈减去冒烟已有 `10 KiB` `httpd` 栈 = `38 KiB`；`Config-A` 最坏峰值预计仍保留 `~178+ KiB` 内部 SRAM 供 Wi-Fi DMA/宿主使用 |
| **TLS 缓冲（5 路）+ KDF（2 路）** | PSRAM | `~414 KiB` | 冒烟实测 `internal=-1,740 B`, `psram=-413,980 B` |
| **RPC 请求/响应/参数队列/回调缓冲** | PSRAM | `~90 KiB` | 统一 `cockpit_alloc_psram_preferred()`（`>= 256 B`） |
| **通知背压预算 + 出站队列 + Operation** | PSRAM | `~96 KiB` | 受 `limits.max_pending_notification_bytes_per_instance`（默认 `64 KiB`）等约束 |
| **WebUI `FEXTRA` 解压/流缓冲** | PSRAM | `~40 KiB` | `zlib` 自定义 `zalloc`/`zfree` + 4 KiB 发送分块 |
| **`ECWP` v1 弱密码表** | Flash XIP `.rodata` | `80,016 B` | `0 B` SRAM / `0 B` PSRAM |
| **本地极简恢复单页 HTML** | Flash XIP `.rodata` | `< 4 KiB` | `0 B` SRAM / `0 B` PSRAM |

* **`cJSON` 碎片化防护**：不贸然调用全局 `cJSON_InitHooks()` 篡改宿主应用行为；通过第 6.2 节硬性限制最大嵌套深度 `16`、最大 token 数 `512` 与 `max_request_bytes` 约束单次 DOM 节点总量；实机 5+5 长稳压测期间监控内部堆最大连续块（`heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)`），必要时引入组件私有 arena 或评估 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 阈值。
* 最终 34 项 `limits` 生产默认值仍以 [06-qa-and-support-matrix.md §2](./06-qa-and-support-matrix.md) 正式压测回填为准。

---

## 8. 修订与复审记录

* **2026-12-24**：初版定稿（`ODI-05`/`ODI-06` 关闭）。
* **2026-12-25（Phase 0 评审整改修订）**：因阶段评审识别出 8 项 P0 与 4 项 P1 架构/安全缺口，撤回冻结标志并全面扩充：补齐 Context A/B/C/D 四上下文、无死锁出站合并唤醒队列与非 `httpd` 线程 `httpd_req_async_handler_complete()` 回收、L0~L7 锁全序、`stop()` 排空防 UAF、`cert.import` 热重载、`httpd_ssl_config_t` ECDHE+AEAD 套件白名单与 `max_resp_headers=16`、WS 预握手 `401`/`403`、LRU 防误杀 WSS、NVS A/B 双槽掉电原子协议、Mbed TLS 4.1.1 PSA PKI 调用链、`ECWP` v1 小端 `uint64_t` 字节序与参考测试向量、6 大子模块核心数据结构与完整 SRAM/PSRAM 内存预算。
* **2026-12-25（快速复审通过并重新冻结）**：完成全部 3 项新增 P0（`CMD_RELOAD_TLS` 异步排空防 UAF、`stop()` `outbound_queue` 残留 HTTP `req*` 回收顺序、`L1 maintenance_lock` 禁用 FreeRTOS Mutex 改用原子占用标志）、4 项 P1 澄清（`req_reclaim_queue >= max_open_sockets`、`esp_http_server` 首匹配头 API 边界、`frontend_install_commit()` 释放 `L2` 等待、`open_fn` 返回值忽略）与 `2026-12-25` 归档实测数据/原生 SAN API 同步，正式重新冻结为 **Phase 1~5 核心模块编码基线**。
