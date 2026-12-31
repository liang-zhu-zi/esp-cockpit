# ESP-Cockpit 内部并发模型与模块设计

> **文档状态**：**内部设计（已冻结，v1.1.0 正式实现基线）**。
>
> **文档定位**：本文档定义 ESP-Cockpit 组件内部的目录拆分、6 大子模块可编码级数据结构、四上下文并发与锁全序模型、`esp_https_server` 无死锁异步出站队列、TLS/NVS/PKI 安全落地细节、`ECWP` v1 弱密码表精确字节序与参考测试向量，以及完整 SRAM/PSRAM 内存预算。本文档**不替代**外部冻结规范（v1.0），也不构成对外兼容契约；所有外部接口、线协议及资源上限语义分别以 [02-spec-c-api.md](./02-spec-c-api.md)、[03-spec-wire-protocol.md](./03-spec-wire-protocol.md) 与 [04-spec-webui.md](./04-spec-webui.md) 为准。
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
| `CMakeLists.txt` | 组件构建脚本、依赖声明、上游开关校验与构建期生成 | `REQUIRES esp_common`，基础 `PRIV_REQUIRES` 含 `esp_https_server`、`esp_http_server`、`esp_netif`、`esp_event`、`nvs_flash`、`mbedtls`、`esp_timer`、`freertos`、`esp_hw_support`、`heap`、`espressif__cjson`、`espressif__zlib`；`esp_wifi` 在非早期展开阶段通过 `idf_component_optional_requires(PRIVATE esp_wifi)` 注入（因早期展开阶段 `CONFIG_*` 尚未加载）；v1.0 中开启未实现的 4 个远期插件开关（`PLUGIN_MANAGED_WIFI`/`HTTP_OTA`/`SYSINFO`/`SYSLOG`）将在构建期触发 `FATAL_ERROR`；FI 源码 `src/core/esp_cockpit_fi.c` 仅在 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y` 时加入 `target_sources()`；调用 `tools/gen_weak_passwords.py` 生成 `weak_passwords_ecwp.bin` 并与 `cmake/webui_embed.cmake` 产物通过 `target_add_binary_data()` 嵌入 `.rodata` |
| `Kconfig` | 编译期功能裁剪与参数配置 | 对齐 `02-spec-c-api.md §6` 全部 14 个符号；`ESP_COCKPIT_ENABLE_CERT_MGMT` 与 `ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP` 均通过 `select MBEDTLS_X509_CREATE_C` 自动开启 `MBEDTLS_X509_CSR_WRITE_C` |
| `idf_component.yml` | ESP Component Registry 清单 | 锁定 `idf: ">=6.1.1"`、`espressif/cjson: "^1.7.19"`、`espressif/zlib: "^1.3.1"`；`files.exclude` 排除 `webui/node_modules/`、`webui/dist/`、`ref/`、`test_apps/`、`test/`、`build*/` |
| `cmake/webui_embed.cmake` | 构建期前端校验与固定符号嵌入 | 纯 CMake 校验 Gzip 魔数、`FEXTRA`、`ECUI`、`protocol_major == 1`、`bundle_version > 0` 并拷贝为固定符号 `_binary_webui_embedded_gz_start/_end` |
| `tools/pack_webui.py` | WebUI 单文件 `FEXTRA` 打包与签名脚本 | 无私钥模式零第三方依赖；LF 换行归一化与严格 CSP 静态检查 |
| `tools/gen_weak_passwords.py` | 离线弱密码拒绝表生成器 | 纯 Python 3 标准库；不解析 `#` 注释；校验零 64 位碰撞与非空输入；输出 `ECWP` v1 二进制（及可选 C 数组） |
| `assets/` | 预构建前端包与合规离线词表 | `webui_default.gz`、`webui_default.NOTICE`、`weak_passwords_default.txt`（10,000 条，无 `#` 注释行）、`weak_passwords_default.NOTICE` |
| `include/esp_cockpit.h` | 公共 C API 与描述符声明 | 严格与 `02-spec-c-api.md §1` 一致（34 个公共 API，英文注释） |
| `src/esp_cockpit_internal.h` | 内部跨模块契约与 Kconfig 归一化 | `ESP_PLATFORM` 下未定义 bool `CONFIG_ESP_COCKPIT_*` 一律定义为 `0`（绝不可默认为 `1`）；仅 Host 分支提供默认 `1` |
| `src/core/` | 实例状态机、配额保留、锁全序、事件派发、Context D、`esp_cockpit_fi.c`（仅测试构建） | 负责全部 `new()` 描述符静态校验、`stop()` 排空防 UAF、重入检测与 `maintenance_lock` |
| `src/transport/` | `esp_https_server` / WSS、无死锁出站发送队列、异步 `httpd_req_t` 回收、隔离 SoftAP 与恢复端口 80 | 见第 4 节固化模板与 `ESP-IDF v6.1.1` 必检清单 |
| `src/rpc/` | 严格词法预扫描 + `espressif/cjson` 解析/序列化、路由分发、`Operation` 槽位机 | 见第 6.2 节精确绑定方案 |
| `src/security/` | 会话 LRU、Origin/Host/CSRF、PSA-yielded PBKDF2、`ECWP` v1 二分查表、PKI/CSR/A-B 切换、Encrypted NVS 审计 | 见第 5 节 |
| `src/webui/` | `FEXTRA` 流式验签/防回滚/Zip-Bomb、CSP/ETag 组装、引用计数防 TOCTOU、`frontend_install_*` | 见第 6.4 节 |
| `src/sub/` | 静态脏标位图、三级背压字节账本、1:1 交替调度、频率合并、`FI-01..FI-03` | 见第 6.3 节 |
| `test/include/esp_cockpit_test_fi.h` | 私有白盒故障注入头文件 | 仅 `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y` 可包含，严禁进入 `include/` |

---

### 2.1 平台抽象与分层测试接缝（Platform & Testability Seams）

由于 `esp32s31` 暂不支持 QEMU，且 [06-qa-and-support-matrix.md §5.1](./06-qa-and-support-matrix.md) 要求在 Linux Host 上以 Unity + ASan/UBSan 覆盖全部核心纯逻辑与 `FI-01..FI-05`，组件内部**严禁**在纯逻辑模块中直接硬编码 `nvs_*`、`httpd_*`、`esp_timer_get_time()` 或 `esp_fill_random()`，统一通过以下轻量内部接缝隔离：

| 接缝接口 | 职责边界 | 目标端（`ESP_PLATFORM`）实现 | Linux Host L1 实现 |
| :--- | :--- | :--- | :--- |
| `cockpit_osal` | 单调时钟 `now_us()`、CSPRNG `fill_random()`、互斥锁/信号量、PSRAM 偏好分配 `cockpit_alloc_psram_preferred()` | `esp_timer_get_time()`、`esp_fill_random()`、FreeRTOS 原语、`heap_caps_malloc()` | `clock_gettime(CLOCK_MONOTONIC)`、`getrandom()`/`/dev/urandom`、`pthread`、`malloc()` |
| `cockpit_store_ops_t` | KV/NVS 持久化端口（`get_blob` / `set_blob` / `erase_key` / `commit`） | 包装 `nvs_get_blob()` / `nvs_set_blob()` / `nvs_erase_key()` / `nvs_commit()` | 内存事务表模拟，支持在 `FI-05` 钩子触发时精确丢弃未提交/部分提交状态并模拟重启恢复 |
| 纯逻辑协议内核 | `src/rpc/`、`src/sub/`、`src/security/`（Session/Cooldown/ECWP/Audit）与 `src/webui/`（`FEXTRA` 校验器）输入/输出均不依赖 `httpd_req_t` | 由 `src/transport/` 适配 HTTP/WSS 帧调用 | 由 Unity 单测直接喂入字节流、时间戳与 Mock 回调验证 |
| Host 静态资源注入 | `esp_cockpit_security_set_host_weak_password_table()` / `esp_cockpit_webui_set_host_embedded_bundle()` | 使用 `target_add_binary_data()` 固定链接符号（`_binary_*_start/_end`） | 由 `tools/gen_weak_passwords.py --output-c` 与测试夹具在运行期注入，未注入时返回 `ESP_ERR_NOT_SUPPORTED` |

* **白盒故障注入同步与 `FI-04` 埋点**：`src/core/esp_cockpit_fi.c` 对 `s_fi_slots[]` 使用 `portMUX_TYPE`（目标端）或 `pthread_mutex_t`（Host）保护并在**锁外调用测试回调**；`FI-04`（`ESP_COCKPIT_FI_WRITE_ONLY_VALUE_LEAK`）埋设于 `src/rpc/` 的 `esp_cockpit.read` 路径处理中——当 `version_only == true` 且触发 `FI-04` 或宿主回调违规置位 `out->has_value = true` 时，组件丢弃敏感值、记录脱敏本地诊断并向该路径返回 `-32000`（`internal_error`），绝不序列化敏感数据至网络。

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

1. **禁止在 Context A 调用 `httpd_req_async_handler_complete()`**：Context A 的出站排空回调执行 `httpd_resp_send()`（必要时带 `Connection: close`）后，**严禁**就地调用 `httpd_req_async_handler_complete(req)`，而是将 `req` 指针推入独立的 `req_reclaim_queue`（容量 **`>= max_open_sockets`**，建议 `max(16, max_open_sockets)`；基于“每 TCP socket 同时至多 1 个异步 `httpd_req_t`”不变量，保证 Context A `xQueueSend(..., 0)` 永不阻塞、永不溢出），由 **Context D（非 `httpd` 任务）** 统一调用 `httpd_req_async_handler_complete(req)`。
2. **禁止跨任务调用阻塞式 `httpd_ws_send_data()` & 控制动作优先级隔离**：
   * **控制帧独立于通知队列**：每条 WSS 连接在连接表槽位内维护独立控制位（`uint16_t pending_close_code`、`bool pending_ping`、`bool ws_closing`），**绝不与 best-effort 通知混排**，确保 `4401`/`1012` Close 与 Ping 帧永不被通知背压饿死；
   * **RPC 响应与通知双通道**：`outbound_queue` 拆分为 `outbound_resp_queue`（HTTP 异步响应与 WSS RPC 响应，按连接并发额度预留，永不因通知满载丢弃）与 `outbound_notify_queue`（受三级背压预算约束的 WSS 推送通知）；
   * **单唤醒标志保护在 `L6 rpc_queue_lock` 内**：`outbound_drain_scheduled` 由 `L6 rpc_queue_lock` 保护（绝不在锁外做裸原子 CAS 以防丢失唤醒）：入队时若 `outbound_drain_scheduled == false` 则置为 `true` 并记录需唤醒，释放 `L6` 后仅该调用方调用一次 `httpd_queue_work(hd, outbound_drain_cb, inst)`。
3. **排空、防 FD 复用串包（`conn_gen`）与防饥饿**：
   * **连接代际 `conn_gen`**：每次登记新连接/完成 `ws_post_handshake_cb` 时分配单调递增 64 位 `conn_gen`（永不为 `0`）；所有入队 WSS RPC 与 WSS 出站消息必须携带 `(fd, conn_gen)`。Context A 发送前在 `L3 session_lock` 下核验该 `fd` 槽位仍处于活跃状态且 `conn_gen` 精确匹配；不匹配则立即丢弃（彻底杜绝 LwIP 复用最低空闲 `fd` 导致的跨会话数据泄露或误发 `4401`）。
   * **发送预算与 Close 真正断连**：`outbound_drain_cb` 按 `控制帧 → outbound_resp_queue → outbound_notify_queue` 优先级每轮最多发送 `OUTBOUND_DRAIN_BUDGET`（默认 `8`）条消息；每次向 WSS 发送成功立即调用 `httpd_sess_update_lru_counter(hd, fd)` 防止 LRU 误驱逐。`httpd_ws_send_frame_async(CLOSE)` 在 `ESP-IDF v6.1.1` 中**不会**关闭 socket（`httpd_ws.c:621-693`），因此发送 `4401`/`1012` Close 帧后必须立即置位 `ws_closing = true`（丢弃后续入站业务帧）并执行 `shutdown(fd, SHUT_RDWR)`（使 `select()` 立即触发 EOF 经 `httpd_sess_delete()` 正常回收，严禁调占用 `ctrl_sock` 的 `httpd_sess_trigger_close()`）；同步拒接 `413`/`415`/`503` 时回 `Connection: close` 后返回 `ESP_FAIL` 避免 `httpd_req_delete()` 排空大包卡死 Context A。若任意 WSS 发送返回超时或错误，同样立即关连驱逐。
   * **退出重检**：排空回调退出前按合法锁序 **`L3 session_lock -> L6 rpc_queue_lock`** 检查控制动作与两个出站队列是否全部为空（避免在持 `L6` 时获取 `L3` 造成锁序反转或拆锁引发丢失唤醒）；全空则清零 `outbound_drain_scheduled`，非空则依次释放 `L6`、`L3` 后再触发一次 `httpd_queue_work()`。控制位触发唤醒亦统一遵循 `L3 -> L6`。
4. **`httpd_queue_work()` 满载退避**：由于 `CONFIG_HTTPD_QUEUE_WORK_BLOCKING=n` 默认快失败，若 `httpd_queue_work()` 返回非 `ESP_OK`，则在 `L6 rpc_queue_lock` 下清零 `outbound_drain_scheduled`，由 Context D 在 `10 ms` 定时 tick 重试唤醒，避免丢消息或忙等。
5. **Context B 取消与零阻塞冷却**：Context B 为按 `limits.max_concurrent_password_verifications`（强制约束 `1..2`）创建的常驻 Worker 任务（固定 2 任务上限，配置为 `1` 时以信号量限并发）。`maxLoginDelayMs` 失败冷却窗在预分发层基于单调时间戳拦截并返回 HTTP `429`，**严禁在 Context B 内睡眠阻塞**。PBKDF2 每 2,000 轮调用 `vTaskDelay(1)` 并检查原子 `kdf_cancel` 标志；`stop()` 置位 `kdf_cancel` 后可在 `<= ~120 ms` 内安全中断并清零缓冲退出。

### 3.3 严格锁层次（Lock Ordering: L0 → L7）

任意线程同时持有两把及以上锁时，**必须**严格按照编号从小到大顺序获取，严禁反向加锁；**严禁**持任意内部锁调用宿主应用回调（`read`/`write`/`invoke`/`event_handler`）、`httpd_resp_send()`、`httpd_ssl_stop()`、`vTaskDelay()` 或等待其他任务完成：

| 层级 | 锁名称 | 原语 | 保护范围 |
| :---: | :--- | :--- | :--- |
| **L0** | `g_quota_lock` | 全局静态互斥锁 | 进程级活动 Web 服务配额槽位与 `MANAGED_WIFI` 唯一实例计数 |
| **L1** | `maintenance_lock` | **原子占用标志**（或由 `L2 state_lock` 保护的 `bool maintenance_busy` + `owner_tag`；**严禁使用 FreeRTOS Mutex**） | 串行化 `cert.csr.generate`、`cert.import`、`POST /recovery/csr`、`POST /recovery/cert`、`factory_reset`、`frontend_install_*` 与宿主 `maintenance_lock_acquire/release`（非阻塞 CAS 获取，忙则返 `ESP_ERR_INVALID_STATE` / `-32006` / 恢复端点 `503`；`owner_tag` 细分 `OWNER_NONE / OWNER_HOST / OWNER_INTERNAL_SYNC / OWNER_FRONTEND_INSTALL / OWNER_TLS_RELOAD`；`esp_cockpit_maintenance_lock_release()` 必须校验 `owner_tag == OWNER_HOST`，否则返 `ESP_ERR_INVALID_STATE`；因 `cert.import` 涉及 Context C 获取、Context D 释放的显式所有权移交，严禁使用 FreeRTOS Mutex） |
| **L2** | `state_lock` | 实例互斥锁 | 生命周期状态、`kdf_cancel`、`cred_gen`、`network_ready`、窗口状态、事件处理器表、`httpd` 实例句柄、`tls_reloading` 与 `active_bundle` 引用计数元数据 |
| **L3** | `session_lock` | 实例互斥锁 | RAM 会话表、LRU 序、登录限流/冷却窗状态、连接表（含 `conn_gen`、`ws_closing`、`pending_close_code`、`pending_ping` 与 `session_id` 映射） |
| **L4** | `sub_lock` | 实例互斥锁 | 订阅注册表（含 per-sub `pending_paths`、`next_send_allowed_us`）、静态脏标位图、`change_seq[]`、三级背压字节账本、1:1 轮转游标、`refresh_fault` |
| **L5** | `op_lock` | 实例互斥锁 | `Operation` 槽位池、`generation` 计数器、终态结果/错误拷贝 |
| **L6** | `rpc_queue_lock` | 实例互斥锁 | FIFO RPC 等待队列、参数总字节预算计数、`outbound_resp_queue`、`outbound_notify_queue`、`outbound_drain_scheduled` 与 `req_reclaim_queue` |
| **L7** | `nvs_audit_lock` | 实例互斥锁 | Encrypted NVS 读写（经 `cockpit_store_ops_t`）、A/B 证书切换事务、环形审计序号与 RAM 聚合窗口 |

> **禁止 `L6 -> L4` 锁序反转铁律**：出站通知弹出（持有 `L6`）与背压字节归还（需要 `L4`）**必须拆成两步**：先在 `L6` 下弹出消息并**立即释放 `L6`**，随后再获取 `L4` 归还 `pending_bytes`。同理，若需同时校验 `L4` 预算并入队，须严格遵循 `L4 -> L6`（不得反向）。

### 3.4 Context D 唯一生命周期执行者、主动泵排空与任务 Join 协议

1. **铁律：Context D 是所有启停/重载/恢复/过期/停机动作的唯一执行者**：
   * 所有 `httpd_ssl_start()`、`httpd_ssl_stop()`、端口 80 恢复 `httpd_start()`/`httpd_stop()` 与 SoftAP 启停均**仅允许**在 Context D 串行执行；不可丢失的单例控制命令（`reload_tls`、`exit_recovery`、`stop`、`network_ready`、`cert_expired`、`refresh_fault`）采用 `L2 state_lock` 保护的粘滞标志位 + `xTaskNotifyGive(lifecycle_task)` 唤醒，消除 Context A ↔ D `cmd_queue` 满载互锁死锁与丢令风险。
   * **回调内重入拦截**：`esp_cockpit_stop()` 与 `esp_cockpit_del()` 入口立即比较 `xTaskGetCurrentTaskHandle()`；若等于 `inst->worker_task`（Context C）或 `inst->lifecycle_task`（Context D），立即返回 `ESP_ERR_INVALID_STATE`。
2. **共享排空子程序 `cockpit_drain_and_stop_https()`（彻底消除 Context D 自死锁）**：
   * 适用于 `CMD_STOP`、`CMD_RELOAD_TLS`、`CMD_ENTER_RECOVERY`（`READY -> PROVISIONING`）、`CMD_STOP_WEB`（`set_external_network_ready(false)`）与 `CMD_CERT_EXPIRED` 全部停服路径。
   * 步骤：
     1. 在 `L2 state_lock` 下置位 `draining = true`（或 `STOPPING`/`tls_reloading = true`，拒绝新 HTTP/WS/KDF 入队）与 `kdf_cancel = true`；
     2. 在 `L3 session_lock` 下为全部活跃 WSS 设置 `pending_close_code`（`CMD_RELOAD_TLS` 用 `1012`，`CMD_STOP`/`CERT_EXPIRED`/`STOP_WEB` 视场景关闭）并唤醒 Context A（最长等待 `200 ms` 刷出）；
     3. 在 `L6 rpc_queue_lock` 下中止 `rpc_queue` 与 `kdf_queue` 中所有尚未开始执行的挂起项（带 `httpd_req_t *` 直投 `req_reclaim_queue`）；**在 `draining == true` 期间，Context B/C 收尾的 HTTP 异步请求严禁再入 `outbound_resp_queue`，必须直投 `req_reclaim_queue`**；
     4. **主动泵循环（Active Pump Loop）**：Context D **严禁**阻塞等待自身去回收 `req_reclaim_queue`；它在循环内每轮执行：
        * (a) 非阻塞抽干 `req_reclaim_queue`，逐个调用 `httpd_req_async_handler_complete(req)` 并递减 `pending_async_reqs`；
        * (b) 若 `in_flight_kdf == 0 && worker_busy == false`，在 `L6` 下把 `outbound_resp_queue` 残留未发的 HTTP `req *` 全部转投 `req_reclaim_queue`（释放 `L6` 后在下一轮或当轮抽干）；若 `outbound_resp_queue` / 控制位仍待发出且未停服，重试 `httpd_queue_work(outbound_drain_cb)`；
        * (c) 退出条件：`in_flight_kdf == 0 && worker_busy == false && pending_async_reqs == 0`；否则 `vTaskDelay(pdMS_TO_TICKS(5))` 继续泵送（绝无自死锁）。
     5. 调用 `httpd_ssl_stop(hd)`（**注意**：加载进 `httpd_ssl_start` 的临时私钥副本已在启动后清零），清零 `inst->httpd = NULL`。
3. **任务创建顺序与 `stop()` 同步 Join**：
   * `start()` 按顺序创建 **Context D → Context C → Context B(1..N)**（任意步骤失败逆序发送退出通知、等待退出信号量并清理资源，回滚配额置回 `STOPPED`）。
   * `esp_cockpit_stop()` 在调用线程向 Context D 投递同步 `CMD_STOP` 并等待 `stop_done_sem`：Context D 执行 `cockpit_drain_and_stop_https()`（若恢复 SoftAP 打开则对称回收端口 80 服务、`ap_netif` 与组件拥有的 Wi-Fi 驱动；若抢占了进行中的 `CMD_RELOAD_TLS` 则安全释放 `L1 maintenance_lock`）→ 清空 RAM 会话表、连接表、订阅表、未消费出站队列，递增全部在途 `Operation` 槽位 `generation` → 向 Context B/C 置位退出标志并等待其退出完成信号量 → 释放 `L0 g_quota_lock` 配额槽位、置 `STOPPED`、派发状态变更事件 → `xSemaphoreGive(stop_done_sem)` 后调用 `vTaskDelete(NULL)` 自销毁。确保 `esp_cockpit_stop()` 返回时**全部内部任务均已彻底终止**。
4. **`stop() → start()` 状态复位边界**：下次 `start()` 成功时清除 `refresh_fault` 与 `kdf_cancel`、重新初始化 `esp_cockpit_sub` 唤醒机制、重新读取 Encrypted NVS 证书与凭据（`Operation` 槽位 `generation`、`conn_gen`、`cred_gen` 持续单调递增，不回零）。

### 3.5 `cert.import` 在 `READY` 态重载 HTTPS/WSS 状态机

`esp_https_server` 不支持运行期热替换 TLS 证书，且严禁在 Context A 内调用 `httpd_ssl_stop()`。`READY` 态执行 `cert.import` 的严格时序如下：

1. 获取 `L1 maintenance_lock`（`owner_tag = OWNER_INTERNAL`，非阻塞 CAS，忙则返回 `-32006`）；
2. 在 Context C/D 校验新证书链并按第 5.4 节两阶段 NVS A/B 提交新证书/私钥、删除 `pending_key`、写入 `"cert_rotated"` 审计记录；
3. 将 `{"imported": true, "notBeforeUnix": "...", "notAfterUnix": "..."}` 放入 `outbound_resp_queue`，**附带 `trigger_tls_reload = true`**，同时将 `L1 maintenance_lock` 所有权移交 Context D；
4. **保底触发与释放 `L1`**：无论是 Context A 将响应刷出到 socket 后、发送失败/客户端断连，还是 `stop()` 抢占丢弃该响应项，**均必须**向 Context D 投递 `CMD_RELOAD_TLS`（或由 `CMD_STOP` 直接释放 `L1`），严禁因发送失败遗留 `L1` 永久锁死；
5. Context D 调用共享 **`cockpit_drain_and_stop_https()`**（含主动泵循环回收全部 `req_reclaim_queue`，WSS 发送 `1012` Close，**保留 RAM 会话表 `sessions[]` 与 `Operation` 槽位**）；
6. Context D 使用新证书/私钥立即调用 `httpd_ssl_start()`（使用后立即 `mbedtls_platform_zeroize()` 临时私钥 PEM 缓冲）；
7. 重载成功则清零 `tls_reloading`/`draining`/`kdf_cancel`、保持 `READY` 并释放 `L1 maintenance_lock`；重载失败则清零标志、切入 `ERROR`、清空临时私钥缓冲、释放 `L0` 配额并派发 `ESP_COCKPIT_EVENT_STATE_CHANGED`，释放 `L1 maintenance_lock`。

---

## 4. 传输层、`httpd_ssl_config_t` 固化模板与 `ESP-IDF v6.1.1` 坑点清单

### 4.1 强制 TLS 与 `httpd_ssl_config_t` 初始化模板

对照 `03-spec-wire-protocol.md §1.1` 与 `ESP-IDF v6.1.1` `esp_https_server.h:133-244`、`esp_tls_mbedtls.c:935-956`：

```c
/* Static zero-terminated ECDHE + AEAD whitelist (TLS 1.3 + TLS 1.2).
 * Note: MBEDTLS_TLS1_3_* values are unconditional IANA ID macros in ssl_ciphersuites.h. */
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
/* Derive open socket cap from configured limits (+2 headroom), and verify +3 internal <= LWIP_MAX_SOCKETS. */
conf.httpd.max_open_sockets = inst->config.limits.max_http_connections +
                              inst->config.limits.max_websocket_connections + 2u;
conf.httpd.max_resp_headers = 16;          /* Default 8 overflows GET / and Set-Cookie login responses! */
conf.httpd.max_uri_handlers = 8;
conf.httpd.send_wait_timeout = 2;          /* Prevent 1 slow WSS peer from stalling Context A for 40 s */
conf.httpd.recv_wait_timeout = 5;
conf.httpd.lru_purge_enable = true;
conf.httpd.close_fn = cockpit_https_close_fn;
conf.httpd.open_fn = cockpit_https_open_fn;
if (inst->has_bind_if) {
    conf.httpd.if_name = &inst->bind_ifr;  /* Owned by inst, outlives httpd! */
}
```

> **响应头容量核验**：`GET /` 同时包含 `Content-Encoding`、`Content-Security-Policy`、`Cache-Control`、`ETag`、`X-Content-Type-Options`、`Referrer-Policy`、`X-Frame-Options`、`Strict-Transport-Security`（8 个）；`POST /rpc` 登录还需 `Set-Cookie` 与 `Connection`（9~10 个）。因此 **`max_resp_headers` 必须 `>= 16`**，严禁沿用默认 `8`。

### 4.2 防 `lru_purge_enable` 误驱逐 WSS 与连接准入

实查 `ESP-IDF v6.1.1` `httpd_sess.c:106-119`，`HTTPD_TASK_FIND_LOWEST_LRU` 仅跳过 `for_async_req == true`，**不跳过 `ws_handshake_done == true`**，且 `httpd_ws_send_frame_async()` 不更新 `lru_counter`。因此采用三重防线：
1. 在 Context A 每次向 WSS 连接发送推送或 Ping 后显式调用 `httpd_sess_update_lru_counter(hd, fd)`；
2. 在 `open_fn`（`httpd_sess.c:211-218` 在赋予新连接 `lru_counter` 后立即调用）内快照当前所有活跃且非 closing 的 WSS `fd` 并调用 `httpd_sess_update_lru_counter(hd, ws_fd)`，确保即使突发连续 TLS 握手饥饿周期性推送任务，活跃 WSS 连接的 `lru_counter` 仍严格高于新建 HTTP Keep-Alive 连接（Gate 2.5 实机复测发现并闭环）；
3. 在 URI handler 与 `ws_pre_handshake_cb` 入口层独立统计活跃 HTTP 与 WSS 连接数，超出 `limits.max_http_connections` 或 `limits.max_websocket_connections` 时立即返回 HTTP `503` + `Connection: close`，防止突发短连接挤占触发 LRU 驱逐活跃 WSS（注意：`ESP-IDF v6.1.1` `https_server.c:222` 忽略 `global_ctx->open_fn` 返回值，`open_fn` 仅可用于连接计数统计与 WSS LRU 刷新，不可用于拒连）。

### 4.3 `ws_pre_handshake_cb` 精确 `401`/`403` 与 WSS 帧安全

1. **握手拒接响应**：`ESP-IDF v6.1.1` `httpd_uri.c:341-344` 中 `ws_pre_handshake_cb()` 若直接返回 `ESP_FAIL`，`httpd` 仅断开 TCP 而不发送 HTTP 状态码。组件在拒绝握手时**必须**先调用 `httpd_resp_set_status(req, "403 Forbidden" / "401 Unauthorized")` + 安全响应头 + `httpd_resp_send(req, "", 0)`，再返回 `ESP_FAIL`。
2. **Ping/Pong 与分片帧**：WS 注册项设置 `handle_ws_control_frames = true`；Context D 按 `ws_ping_interval_ms`（默认 `15 s`）入队 `HTTPD_WS_TYPE_PING` 帧，超过 `ws_pong_timeout_ms`（默认 `10 s`）未收到 Pong 则关闭对应 fd 并清理订阅。分片重组缓冲按 `MALLOC_CAP_SPIRAM` 分配，累计字节超过 `limits.max_request_bytes` 时立即发 Close 并断连。
3. **同连接在途重复 `id`**：每路 WSS 连接维护固定大小在途请求 `id` 环/表（深度等于并发限额）；收到与在途请求重复的 `id` 时不执行第二个请求，记录本地诊断并立即断开该 WSS 连接。

### 4.4 本地身份恢复通道与极简单页（`http://192.168.4.1`）

1. **独立极简恢复单页**：与 `webui_default.gz` 完全解耦，作为独立静态 `.rodata` HTML 常量编译进 `src/transport/esp_cockpit_recovery_html.h`（仅包含 CSR 下载按钮、证书文件/PEM 上传表单与状态展示）。页面遵循零外网、零内联事件/样式属性，包含**至多唯一 `<style>` 与唯一 `<script>`**，其 SHA-256 哈希在构建/提交时固化并随 `Content-Security-Policy: default-src 'none'; script-src 'sha256-...'; style-src 'sha256-...'; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'` 下发。
2. **`POST /recovery/cert` 双格式支持**：接受 `application/x-pem-file`（直接读取 NUL 归一化后校验 PEM）与 `application/json`（`{"certPem": "..."}`，经第 6.2 节严格 JSON 校验），均受 `maxRequestBytes` 与 `maintenance_lock` 保护（锁忙返 HTTP `503` + `{"error":"busy",...}`）。
3. **恢复窗口 Wi-Fi 驱动所有权、端口 80 配置与切换顺序**：
   * 端口 80 恢复 `httpd_config_t` 必须设置 `stack_size = 10240`（禁止沿用默认 `4096 B` 跑 PKI/CSR）、`max_resp_headers = 16`（覆盖 `Content-Type`、`Content-Disposition`、`Cache-Control`、`X-Content-Type-Options`、`X-Frame-Options`、`CSP`、`Connection`）、`max_uri_handlers = 8`、`send_wait_timeout = 2`、`if_name = &inst->rec_ap_ifr`（绑定 `"esp_cockpit_rec_ap"`）；
   * 由 Context D 执行 `CMD_ENTER_RECOVERY`：原子切入 `PROVISIONING`，若从 `READY` 进入则先执行 `cockpit_drain_and_stop_https()` 停止常规 HTTPS/WSS 监听；
   * 调用 `esp_wifi_get_mode(&mode)` 判定驱动状态：返回 `ESP_ERR_WIFI_NOT_INIT` 时置 `inst->owns_wifi_driver = true` 并调用 `esp_wifi_init()`；否则 `owns_wifi_driver = false`；
   * 创建自定义键 `"esp_cockpit_rec_ap"` `ap_netif`，配置静态 IP `192.168.4.1/24` 并启动 WPA2-PSK SoftAP 及绑定 `rec_ap_ifr` 的端口 80 服务；
   * **延迟关窗交接**：`POST /recovery/cert` 成功与 `POST /recovery/cancel` 在端口 80 Context A 发出 HTTP `200` 响应后，向 Context D 投递 **`CMD_EXIT_RECOVERY`**（禁止在 Context A 直接调 `httpd_stop()`）；
   * 关闭时逆序：等待端口 80 异步回收完成 → 销毁端口 80 服务 → `esp_netif_dhcps_stop()` → `esp_wifi_stop()` → `esp_netif_destroy_default_wifi(ap_netif)` → 仅当 `owns_wifi_driver == true` 时调用 `esp_wifi_deinit()` → 释放配额并切回 `WAITING_FOR_NETWORK` → **立即重评缓存的 `network_ready && identity_usable`**（使 `Config-B` 以太网链路未断开时自动转入 `STARTING_WEB -> READY`）。

### 4.5 `ESP-IDF v6.1.1` BSP 冒烟坑点编码必检清单

1. `httpd_config_t.if_name` 仅保存指针，其指向的 `struct ifreq` **必须**嵌入 `struct esp_cockpit` 实例结构体，生命周期长于 `httpd`。
2. 注册 `conf.httpd.close_fn` 后，`esp_http_server` **不再自动关闭 `sockfd`**；`cockpit_https_close_fn()` 必须严格按序完成：**`L3`** 标记连接失效 → **`L4`** 标记该连接订阅失效 → **`L6`** 清除匹配 `(fd, conn_gen)` 的挂起 RPC/响应/通知并统计被清通知字节（`is_notify == true`）、释放 `L6` → 再次获取 **`L4`** 一次性归还该批字节 → 释放重组缓冲、递减活跃 HTTP/WSS 计数并显式调用 `close(sockfd)`（彻底消除双重归还与 `size_t` 下溢）。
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
4. **密码首尾空格归一化与异步 KDF TOCTOU 二次复核（`cred_gen`）**：
   * `auth.initialize`、`auth.password.change`（含 `currentPassword` 与 `newPassword`）以及 `auth.login` 统一先裁剪首尾 ASCII 空格 `0x20`（保留内部空格）；`ECWP` 弱密码表查表**仅**作用于设置新密码（`auth.initialize.password` 与 `auth.password.change.newPassword`）。
   * **防 TOCTOU 安全竞态**：在 `L2` 维护单调 64 位 `cred_gen`（每次 `auth.initialize`、`auth.password.change`、`factory_reset` 递增）。Context A 投递 Context B 前捕获 `expected_cred_gen`（改密另捕获调用方 `session_id`）。Context B 完成 6~12.6 s PBKDF2 后，**必须**在 `L2 -> L3 -> L7` 锁序下原子二次复核：
     * `auth.initialize`：必须仍满足 `!initialized && init_window_open && cred_gen == expected_cred_gen`；否则严禁写 NVS，直接返 `-32008`（拦截双并发初始化覆盖）；
     * `auth.login`：必须仍满足 `initialized && cred_gen == expected_cred_gen`；否则返 `-32008` / `-32001`（拦截 `factory_reset()` 或改密期间签发幽灵会话）；
     * `auth.password.change`：必须仍满足 `cred_gen == expected_cred_gen` 且调用方会话仍处于 `active`；否则返 HTTP `401` / `-32001`。

### 5.2 PBKDF2-HMAC-SHA-256（PSA-yielded）实机校准与敏感缓冲零化

基于 `ESP32-S31NRV16 @ 320 MHz`、`CONFIG_MBEDTLS_HARDWARE_SHA=y`、`Mbed TLS 4.1.1` Gate 2 干净提交 `6a30e82` 实测（原始证据见 [config_b_eth_serial.log](./evidence/bsp-smoke-2026-12-25-gate2/config_b_eth_serial.log)）：

| 实现方式 | 迭代轮数 | 单路耗时 | 2 路并发墙钟 | 备注 |
| :--- | :---: | :---: | :---: | :--- |
| 原生 `psa_key_derivation` | `100,000` | `8,362 ms` | — | `vec100k=PASS`，`hwm=10,728 / 12,288 B`；单核忙等不让出 `IDLE0`，更高轮次或系统负载抖动易触及 15 s `task_wdt` |
| PSA-yielded（PSRAM 工作区） | `100,000` | `6,003 ms` | — | `vec100k=PASS`，`hwm=11,040 / 12,288 B`（~576 B 热工作区驻留 L1 D-cache，与 SRAM 同速） |
| **PSA-yielded（SRAM 工作区，冻结选型）** | **`100,000`** | **`6,003 ms`** | **`13,359 ms`** | `vec100k=PASS`，每 2,000 轮 `vTaskDelay(1)` + `kdf_cancel` 检查，`hwm=11,040 / 12,288 B`，`max_jitter=0 ms`，零 WDT |

* 默认值：`CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS = 100000`（认证请求客户端超时以 [04-spec-webui.md §5](./04-spec-webui.md#5-实时订阅长操作轮询与异常降级) 为准：`auth.login`/`auth.initialize >= 45 s`、`auth.password.change >= 60 s`；Context B 排队与普通 RPC `max_queue_wait_ms` 相互独立）。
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

* **C 端计算与二分查表**：计算 32 字节 SHA-256 后按大端读取 `h[0..7]` 拼装为 `uint64_t key`，随即清零栈缓冲；因 ESP-IDF `target_add_binary_data()` 生成的 `_binary_*_start` 仅保证 1 字节对齐，**严禁**强转为 `(const uint64_t *)` 直接解引用（触发 UBSan/未对齐 UB），必须按偏移 `0x10 + idx * 8` 用 `memcpy()` / 逐字节小端解码执行 `O(log2 N)` 二分查找（至多 14 次比较）。单次撞库假阳性概率约 $10^4 / 2^{64} \approx 5.4 \times 10^{-16}$。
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
  | `aud_meta` | blob（`36 B`） | `[magic:u32='AUDM'][version:u16=1][reserved:u16=0][boot_id:u32][next_seq:u64][dropped:u64][head_idx:u32][crc32:u32 LE]`（显式小端逐字段序列化） |
  | `aud_0000`..`aud_NNNN` | blob（固定 `40 B`） | `[seq:u64][boot_id:u32][uptime_ms:u64][utc_ts:i64][flags:u8(time_valid)][actor:u8][event_type:u8][reserved:u8][count:u32][crc32:u32]`（显式小端逐字段序列化，避开结构体 4 B 对齐填充） |
  | `rst_pend` | blob（`1 B`，临时） | 仅在 `factory_reset()` 清理阶段存在，清理完 `pend_key`/`aud_*` 并写入首条 `"factory_reset"` 后删除 |

* **A/B 双槽掉电原子切换协议（保障 `FI-05`）**：
  1. 确定非活动目标槽位 `target = (active_slot == 1) ? 2 : 1`；
  2. 将新证书链写入 `cert_b`/`cert_a`、待晋升私钥写入 `key_b`/`key_a`，执行第 1 次 `nvs_commit()`（**注入点 `FI-05` 若在此处掉电，重启仍读取原完整 `active_slot`**）；
  3. 更新 `cert_meta.active_slot = target`、`generation++`、重算 CRC32，执行第 2 次 `nvs_commit()`（**若此处掉电，NVS 页事务回滚保证旧槽位或新槽位之一完整**）；
  4. 擦除 `pend_key` 并执行第 3 次 `nvs_commit()`（启动时若发现 `pend_key` 与当前活动槽位公钥完全一致，自动清理残留 `pend_key`）。
* **审计环形区双键写入与断电自愈（保障 `FI-05`）**：每次追加严格遵循“**先写槽位 `aud_NNNN` → 更新并提交 `aud_meta`**”；启动加载时扫描全部 `aud_0000..aud_NNNN` 有效 CRC 槽位，若发现 `aud_meta` 损坏或存在 `slot.seq >= aud_meta.next_seq` 的合法槽位，则自动自愈重建 `next_seq = max_seq + 1`、`head_idx`、`dropped = (min_valid_seq > 1) ? (min_valid_seq - 1) : 0` 与 `boot_id = max_slot_boot_id + 1`。
* **NVS 分区容量核算**：默认 `AUDIT_RING_CAPACITY = 64` 槽约占 `64 × ~96 B ≈ 6 KiB`（含 NVS 页元数据开销），叠加 `kdf_cred` + 双槽证书/私钥 + `pend_key` 共约 `14~18 KiB`，与 Wi-Fi/PHY 共用 `24 KiB` 分区裕量偏紧；**Gate 2 已验证 `48 KiB`（`0xC000`），生产部署建议 `>= 48 KiB`（推荐 `64 KiB`）；若 `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY > 128`，必须在分区表中进一步扩容**。
* **`factory_reset()` 掉电安全顺序（保障 `FI-05`）**：持 `L1 maintenance_lock` 后按 **`L2 -> L3 -> L7`** 锁序递增 `cred_gen` 并关闭 `init_window_open` → 第 1 步写 1 B `rst_pend = {1}` 并**立即擦除 `kdf_cred` + `nvs_commit()`**（确保任意后续断电都不会残留管理员凭据）→ 第 2 步擦除 `pend_key` 与全部 `aud_*`/`aud_meta` 并写入首条 `"factory_reset"` + `nvs_commit()` → 第 3 步删除 `rst_pend` + `nvs_commit()`；开机若检测到 `rst_pend == {1}` 自动续做清理。保留 `cert_meta`、`cert_a/b`、`key_a/b` → 清空全部 RAM 会话并以 `4401` 断开全部 WSS。

### 5.5 Mbed TLS 4.1.1（TF-PSA-Crypto）PKI 完整调用链

1. 启动期调用一次 `psa_crypto_init()`（幂等）。
2. **`generate_csr()` / `POST /recovery/csr`**：
   * `POST /recovery/csr` 若 NVS 已有有效 `pend_key`，先幂等加载复用；否则（及 `generate_csr()` 每次调用）执行：`psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1))`、`psa_set_key_bits(&attr, 256)`、`psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256))`、`psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT)` → `psa_generate_key()` → `mbedtls_pk_copy_from_psa()` → `mbedtls_pk_write_key_pem()` 写 `pend_key` 至 Encrypted NVS；
   * 使用 `mbedtls_x509write_csr_init()` + `mbedtls_x509write_csr_set_md_alg(MBEDTLS_MD_SHA256)` + `set_key()` + `set_subject_name("CN=...")` + 原生 `mbedtls_x509write_csr_set_subject_alternative_name()`（`x509_csr.h:289`，写入 DNS SAN 避免手写 ASN.1 DER）+ `mbedtls_x509write_csr_pem()`（**注意：Mbed TLS 4.1.1 已移除 RNG 回调参数**）；完成后 `psa_destroy_key()` 与 `mbedtls_platform_zeroize()` 清理全部临时缓冲。
3. **`import_certificate()`**：
   * 解析 `ca_bundle_pem` 与输入 `cert_pem`（验证 NUL 结尾与完整链，严格要求 `mbedtls_x509_crt_parse() == 0`——不可仅判 `< 0`，因尾部证书失败返回正整数）；
   * 调用 `mbedtls_x509_crt_verify()` 并挂接自定义 `verify_cb`：当 `trusted_utc == false` 时，仅屏蔽 `MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE`，其余错误（签名失败、不可信根、用途不符）一律拒接（但仍独立校验 `valid_to > valid_from`）；
   * **严格 DNS SAN 校验**（遍历 `subject_alt_names`，匹配 `device_hostname` 大小写不敏感，**禁止回退到 CN**）；
   * 校验非 CA 叶证书及 `ServerAuth` EKU：因 Mbed TLS 4.1.1 的 `mbedtls_x509_crt_check_extended_key_usage()` 在证书**缺少 EKU 扩展**时仍返回 `0`（`x509_crt.c:1964-1967`，已在 Gate 2 `CASE7-PKI` 实机实证 `eku_ext_present=0 eku_check_rc=0`），**必须**先调用公开辅助函数 `mbedtls_x509_crt_has_ext_type(&leaf, MBEDTLS_X509_EXT_EXTENDED_KEY_USAGE) != 0` 后再调用该函数检查 `MBEDTLS_OID_SERVER_AUTH`；
   * 从 `pend_key` 提取公钥并与叶证书公钥逐字节比对（必须为 `SECP_R1` 256 位一致公钥）。

---

## 6. 6 大核心子模块内部数据结构与边界设计

### 6.0 核心子模块结构体骨架

```c
typedef struct {
    bool is_strict_int;         /* No decimal point, no exponent */
    bool fits_int32;            /* Valid within [INT32_MIN, INT32_MAX] */
    int32_t i32_val;            /* Parsed via strtoll() on raw JSON slice */
} cockpit_num_meta_t;

typedef struct {
    bool active;
    bool is_ws;
    bool ws_closing;            /* True after Close 4401/1012 queued; drops inbound frames */
    int fd;
    uint64_t conn_gen;          /* Monotonic generation preventing LwIP fd-reuse leaks */
    uint8_t session_id[32];
    uint16_t pending_close_code;/* 0 = none, else 4401 / 1012 / 1009 */
    bool pending_ping;
    int64_t last_pong_us;
    uint8_t *ws_reasm_buf;      /* PSRAM-preferred reassembly buffer */
    size_t ws_reasm_len;
    size_t pending_notify_bytes;
} cockpit_conn_t;

typedef struct {
    bool is_ws;
    int fd;
    uint64_t conn_gen;
    void *httpd_req;            /* Non-NULL for HTTP async response */
    uint8_t *payload;           /* PSRAM-preferred serialized JSON */
    size_t payload_len;
    uint16_t http_status;
    bool close_after_send;
    bool trigger_tls_reload;    /* Set on READY cert.import response; fallback fires on error/stop */
    bool is_notify;             /* True iff message accounts against sub/conn/inst pending bytes */
    uint32_t sub_slot;          /* For notify accounting refund after releasing L6 */
    uint64_t sub_gen;           /* Monotonic generation preventing slot-reuse underflow */
} cockpit_outbound_msg_t;

typedef struct {
    bool is_ws;
    int fd;
    uint64_t conn_gen;
    void *httpd_req;
    int64_t enqueue_us;
    uint8_t *param_buf;         /* Compact PSRAM slice; cJSON DOM already freed in Context A */
    size_t param_len;
    char *req_id;               /* Dynamically sized up to limits.max_id_bytes + 1 */
} cockpit_rpc_job_t;

typedef struct {
    void *httpd_req;
    uint64_t expected_cred_gen; /* Re-checked under L2->L3->L7 after PBKDF2 completes */
    uint8_t caller_session_id[32];
    uint8_t kind;               /* init / login / password_change */
    char pw_primary[129];       /* Always zeroized on exit/cancel */
    char pw_secondary[129];
} cockpit_kdf_job_t;

typedef struct {
    bool active;
    bool provisional;           /* True during FI-01 initial snapshot read */
    uint64_t sub_gen;           /* Monotonic non-zero generation preventing ABA/underflow */
    uint32_t conn_slot;
    uint64_t conn_gen;
    uint8_t *pending_paths;     /* Per-sub deferred bitmap for rate-limited flushing */
    int64_t next_send_allowed_us;
    size_t pending_bytes;
} cockpit_sub_t;

typedef struct {
    bool in_use;
    uint32_t generation;        /* Monotonic non-zero generation preventing ABA/UAF */
    uint8_t state;              /* queued / running / succeeded / failed */
    int64_t created_us;
    int64_t updated_us;
    bool has_progress;          /* False when total == 0 (wire outputs progress: null) */
    uint32_t completed;
    uint32_t total;
    const esp_cockpit_parameter_descriptor_t *expected_result_desc;
    char *result_json;          /* Pre-validated serialized JSON result (PSRAM-preferred); supports all 11 types without per-op arena */
    size_t result_json_len;
    int32_t error_code;
    char *error_msg;
} cockpit_op_slot_t;

struct esp_cockpit_value_arena {
    uint8_t *base;              /* Fixed PSRAM-preferred buffer sized limits.max_value_arena_bytes (default 16 KiB) */
    size_t capacity;
    size_t offset;              /* Bump offset; reset before/after every Context C callback */
    bool active;                /* True only inside read_fn / invoke_fn execution window */
};

typedef struct esp_cockpit {
    /* L2-protected state & httpd handle, embedded ifreq structs, L1 atomic maintenance flag,
     * L3..L7 mutexes, task handles (B/C/D), Context D cmd_queue, stop_done_sem,
     * outbound_resp_queue/notify_queue, req_reclaim_queue, active_bundle meta,
     * cockpit_store_ops_t store, preallocated Context C scratch buffers
     * (read_str_buf, read_raw_buf, ver_buf, err_buf, value_arena), and
     * json_scan (nums[1024] + bindings[1024]). */
    uint64_t cred_gen;
    uint64_t next_conn_gen;
    bool draining;
    bool tls_reloading;
    bool https_locked;
    bool identity_usable;
} esp_cockpit_t;
```

### 6.1 `src/core/` 完整静态校验清单

`esp_cockpit_new()` 严格实施 [02-spec-c-api.md §2.4](./02-spec-c-api.md) 全部静态校验：`namespace_id`、双键 `endpoint_id` + `cluster_id` 词法与 `(endpoint_id, cluster_id)` 唯一性、同端点 `endpoint_label` 逐字节一致性、`attribute`/`command`/`argument`/`field`/`bitmap.id`/`method`/`capability` 词法与唯一性、`device_hostname`（`1..64` B RFC 1123）、回调非空、全部 11 种数据类型约束（含 `int32`/`double`/`int64`/`uint64` 的 `step` 合法性与有界整除性、`precision <= 6`、`bitmap` 掩码与严格升序位表精确匹配、`raw.max_bytes <= limits.max_raw_bytes`、`struct`/`array` 嵌套深度 `<= 2` 且禁 `array<array>` 与顶层 `has_default`）、`schema_version` 与线上整型 `<= INT32_MAX`、`((max_raw_bytes + 2) / 3) * 4 <= max_string_bytes`、`max_concurrent_password_verifications`（`1..2`）、`max_open_sockets + 3 <= CONFIG_LWIP_MAX_SOCKETS`、`initial_cert_pem`/`initial_key_pem` **允许双 `NULL`（`len == 0`），仅拒绝单侧 `NULL` 或长度/NUL 不合规**、`storage_namespace` `1..15` B、`ENABLE_CERT_MGMT || ENABLE_IDENTITY_RECOVERY_AP` 下校验 `ca_bundle_pem != NULL` 及 `max_string_bytes >= 4096` / `max_request_bytes >= 8192`。

### 6.2 `src/rpc/` 严格词法预扫描器、`cJSON` 精确绑定、线性 Arena 与 `Operation`

1. **防 OOM 上限与 DOM 瞬时生命周期**：预扫描器强制限制 JSON 最大嵌套深度 **`16`**、最大 JSON 值/键节点数 **`1024`**（`COCKPIT_JSON_MAX_TOKENS = 1024`，对象键与值计入，标点不计；较旧版 `512` 扩容以容纳双键 `endpointId`+`clusterId` 批量请求与 `struct`/`array`）、最大请求字节 `limits.max_request_bytes`；Context A 解析并校验参数后**立即 `cJSON_Delete()`**，仅将紧凑的 PSRAM 参数切片入 `rpc_queue`（严禁把 `cJSON *` DOM 留存在队列中占用 Internal SRAM）。
2. **预扫描器与 `cJSON` 节点精确绑定（消除键序错位、栈溢出与 `strtoll` 误用）**：
   * 单遍扫描输入 UTF-8 原始字节流：(a) 校验合法 UTF-8，拒绝字符串内嵌 `\u0000`、`< 0x20` 控制字节与孤立 UTF-16 代理项（`\uD800..\uDFFF`）；(b) 按对象嵌套栈比较**反转义后**的 UTF-8 键名拒绝重复键；(c) 遇到每个 JSON 数字 token 时**直接在原始文本切片上**按 RFC 8259 数字文法校验（拒前导 `+`/`01` 等）并以溢出安全手写十进制扫描（禁对非 NUL 切片直接调 `strtoll()`）写入**预分配在实例 PSRAM 缓冲**的 `cockpit_num_meta_t nums[1024]`（严禁放栈上）；
   * 调用 `cJSON_ParseWithLengthOpts(buf, len, &parse_end, 0)`，要求 `parse_end` 之后仅剩 JSON 空白（` ` `\t` `\r` `\n`）；
   * 执行单遍文档前序遍历，将 `cJSON` 数值节点与 `nums[]` 绑定至**同样预分配在实例 PSRAM 缓冲**的平行表 `(const cJSON *node, cockpit_num_meta_t meta)`（容量 `1024`）；后续按 Schema 字段名查找时通过 `node` 指针查询对应 `meta`，期望 `integer` 时若 `!is_strict_int || !fits_int32` 返 `-32602`（拦截 `42.0`、`1e2` 与溢出），期望 `number` 时校验 `isfinite(node->valuedouble)`；
   * 64 位业务整数（`int64`/`uint64` 及 `step`）与固有计数/`bootId` 按严格十进制字符串编解码；`bitmap` 通过规范小写十六进制 `"0x..."` 编解码并严格校验 `(val & ~valid_mask) == 0`；`raw` 通过内置严格 RFC 4648 Base64 编解码器处理（拒绝空白、非法字符、缺失填充或非零填充位）；响应序列化调用 `cJSON_PrintPreallocated()` 写入受 `max_response_bytes` 约束的 PSRAM 缓冲。
3. **`cockpit_value_arena_t`（Context C 线性无碎片 Arena）**：
   * 实例创建时按 `limits.max_value_arena_bytes`（默认 `16 KiB`）在 PSRAM 预分配单块连续对齐缓冲，仅由单工作线程 Context C 独占使用。
   * **入站**（`write` / `invoke`）：组件将通过 Schema 校验的 `struct`/`array`/`raw`（Base64 解码字节）直接展开至该 Arena 后传入宿主回调；**出站**（`read` / `invoke` 同步返回）：宿主通过 `esp_cockpit_arena_alloc_{fields,items,bytes,string}()` 在同一 Arena 分配输出节点与嵌套字符串/字节缓冲（8 字节对齐，越界返回 `NULL`），组件完成 Schema 校验与 JSON 序列化后立即 `offset = 0` 整块归零，零零散 `malloc`/`free`、零碎片与零泄漏。
4. **`Operation` 槽位机（`L5 op_lock`）**：定长槽位数组 `[max_operations]`，`operationId` 编码为 `"<slot>-<generation>"`（防止 ABA/UAF）。`operation_begin()` 初始化为 `queued`，首次 `set_progress()` 转入 `running`，`operation_complete()` 同步校验 `result` 并直接序列化为 `result_json` 存入槽位（原生支持全部 11 种类型而无需每槽位独立 Arena），超时（`-32011`）转入 `failed` 并保留 `operation_retention_ms` 后回收递增 `generation`。
5. **`schema.list` 游标**：游标编码为 `<schemaVersion>:<nextIndex>`（ASCII），校验 `schemaVersion` 不匹配时返 `-32009`（`stale_cursor`），格式非法返 `-32602`。
6. **Context C 预分配输出缓冲**：实例创建时按 `max_string_bytes + 1`、`max_raw_bytes`、`max_value_version_bytes + 1`、`max_error_message_bytes + 1` 在 PSRAM 预分配并复用 `read_result`/`write_result`/`callback_error` 的 scratch 缓冲（`read_str_buf`、`read_raw_buf`、`ver_buf`、`err_buf`）。

### 6.3 `src/sub/` 无分配脏标位图、三级背压账本、延迟唤醒与 `FI-01..FI-03`

1. **静态脏标位图（零堆分配）与 `FI-03`**：在 `new()` 期按总可订阅属性数展平分配定长 `cockpit_sub_attr_t attrs[]`、`uint8_t dirty_bits[]`、属性单调序号 `uint64_t change_seq[]`（初始快照 `"0"`，每次有效变更递增，合并发送允许跳号）与轮转游标 `refresh_cursor`；`esp_cockpit_attribute_changed()` 按 `(endpoint_id, cluster_id, attribute_id)` 三段 `memcmp` 定位扁平下标（**位图内存零膨胀**），仅在 `L4 sub_lock` 下置位并递增 `change_seq`、唤醒 Context C；`subscription.report` 输出 `path: {"endpointId", "clusterId", "attributeId"}`；若唤醒信号投递失败或触发 `FI-03`，置 `refresh_fault`、向 Context D 投递故障事件（派发 `ESP_COCKPIT_EVENT_REFRESH_FAULT` 并关闭受影响 WSS）并返 `ESP_FAIL`。
2. **三级背压字节账本（唯一记账所有权不变量）**：维护 `sub->pending_bytes`、`conn->pending_bytes` 与 `inst->pending_bytes`；每条待发通知（`is_notify == true`）在入队 `outbound_notify_queue` 前按 `L4 -> L6` 原子预扣预算。已入队通知字节仅在出队发送/丢弃或被 `close_fn` 从 `L6` 同步移除时精确扣减一次：`inst->pending_bytes` 必减，`conn->pending_bytes` 仅在 `conn->active && conn->conn_gen == msg.conn_gen` 时减，`sub->pending_bytes` 仅在 `sub->active && sub->sub_gen == msg.sub_gen` 时减。
3. **1:1 公平交替调度、per-sub 位图与定时器唤醒**：每个 `cockpit_sub_t` 维护独立 `pending_paths` 位图与 `next_send_allowed_us`。Context C 每次读取脏属性后将其最新快照标入所有受影响订阅的 `pending_paths`：未超限频的订阅立即发送，被限频的订阅保留 `pending_paths` 置位；Context C 采用有界 `xTaskNotifyWait(timeout)`（计算所有非空 `pending_paths` 中最早 `next_send_allowed_us` 的剩余时间），确保突发变更结束后**末次值必在窗口到期时发出**，不会无限滞留。
4. **快照竞态微状态机（`FI-01`）**：`subscribe` 先登记“临时订阅”并记录每路径快照前 `snapshot_seq = change_seq[attr]`（**绝不清空全局 `dirty_bits[]`**）→ 释放 `L4` 后触发 `FI-01` 钩子并执行初始快照 `read`（若在此期间触发 `attribute_changed()` 则 `change_seq` 递增）→ 快照成功后转为正式订阅并立即将响应入队；若任一路径 `change_seq[attr] != snapshot_seq`，在成功响应**之后**立即再排入一条最新 `subscription.report`，确保零状态丢失。

### 6.4 `src/webui/` 流式校验与防 TOCTOU

1. **引用计数保护 `GET /` 与 `frontend_install_commit()`**：活动前端元数据记录 `{source(fs/embedded), active_readers, pending_swap, bundle_version, etag, csp_hdr, path}`；`GET /` 在 `L2 state_lock` 下检查 `pending_swap`（为 `true` 时临时回退内嵌包并**使用内嵌包自身的 `ETag`/`CSP`**，绝不混用 Flash 元数据）并打开文件成功（失败则同样回退内嵌包）后 `active_readers++`，分 4 KiB 流式发送完毕后（**含 `httpd_resp_send_chunk()` 出错路径**）必须 `active_readers--` 并通知等待方；`frontend_install_commit()` 写入 `.tmp` 并完成 `FEXTRA` 验签与防回滚（`min_bundle_version = max(embedded_ver, active_fs_ver)`，且拒绝 `bundle_version == 0`）检查后，在 `L2` 下置 `pending_swap = true` 并**立即释放 `L2`**，等待 `active_readers == 0`，再执行 `rename()` 并刷新元数据、清零 `pending_swap`。启动加载时若 `fs_ver < embedded_ver` 自动回退内嵌包。
2. **掉电残留清理与 `If-None-Match`**：`start()` 自动删除 `fs_bundle_path + ".tmp"` 残留；`If-None-Match` 支持 `*`、逗号分隔列表及弱 ETag（`W/"..."`）剥离前缀后的精确比较。

---

## 7. 完整 SRAM / PSRAM 内存预算与 `cJSON` 碎片化策略

基于 `ESP32-S31NRV16`（16 MB Flash / 16 MB Octal PSRAM，`BLOCK_KEY3` HMAC Encrypted NVS，`48 KiB` 分区）`2026-12-25` Gate 2 干净提交 `6a30e82` 归档冒烟基准（含 TLS 1.3 + `espressif/mdns` + 真 Keep-Alive LRU，`Config-B` `internal_min=233,804 B`、`Config-A` `internal_min=207,768 B`；PSRAM 2 轮差值实证 `R1=-4,232 B` 一次性懒分配、`R2=+0 B` 零泄漏）：

| 模块 / 缓冲 / 任务 | 内存池 | 预算估算 | 说明与分配策略 |
| :--- | :--- | :---: | :--- |
| **Context A (`httpd`)** | Internal SRAM | 栈 `10 KiB` | TLS 缓冲经 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 走 PSRAM |
| **Context B (2× KDF Worker)** | Internal SRAM | 栈 `2 × 12 KiB = 24 KiB` | ~576 B 热工作区驻留 SRAM（用后零化，见 §5.2） |
| **Context C (回调 Worker)** | Internal SRAM | 栈 `8 KiB` | 压测期以 `uxTaskGetStackHighWaterMark()` 校核 |
| **Context D (生命周期/定时)** | Internal SRAM | 栈 `6 KiB` | 承载 `event_handler`、重连/重载与 `async_complete` |
| **瞬时 `cJSON` DOM 峰值（解析/序列化）** | Internal SRAM | `~45–75 KiB`（待 Phase 2 复测） | 默认 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384`，`cJSON` 小节点走 Internal SRAM；`max_tokens` 由 `512` 扩至 `1024`（`maxRawBytes = 1024` Base64 后 `1368 B`，仍远低于 `4096 B` `maxStringBytes`）；Context A 解析完立即 `cJSON_Delete()` |
| **新增 Internal SRAM 合计（相对裸冒烟）** | Internal SRAM | **约 `83–113 KiB`（待 Phase 2 复测）** | `38 KiB` 新增任务栈 + `45–75 KiB` 瞬时 `cJSON` 峰值；`Config-A` 峰值余量仍预期 `~90–120 KiB` |
| **TLS 缓冲（5+5 = 10 路并发会话）+ KDF（2 路）** | PSRAM | **`~680–810 KiB`** | 按 5 WSS + 5 HTTPS 实际 10 路并发核算（`max_open_sockets = 12` 峰值另留余量） |
| **RPC 参数切片队列 / 回调预分配缓冲 / `json_scan` / `value_arena`** | PSRAM | `~125 KiB` | 含 `json_scan` `1024` 项（较 `512` 增约 `+16 KiB`）、`value_arena` `16 KiB`、`read_raw_buf` `1 KiB`；统一 `cockpit_alloc_psram_preferred()` |
| **出站双队列 + 通知背压 + WS 重组 + Op** | PSRAM | **`~350–500 KiB`** | 含 `5×16 KiB` HTTP 响应 + `16×16 KiB` 排队 WS 响应 + `64 KiB` 通知 + `16×4 KiB` Op 结果 + `5×8 KiB` WS 重组 |
| **WebUI `FEXTRA` 解压/流缓冲** | PSRAM | `~40 KiB` | `zlib` 自定义 `zalloc`/`zfree` + 4 KiB 发送分块 |
| **`ECWP` v1 弱密码表** | Flash XIP `.rodata` | `80,016 B` | `0 B` SRAM / `0 B` PSRAM |
| **本地极简恢复单页 HTML** | Flash XIP `.rodata` | `< 4 KiB` | `0 B` SRAM / `0 B` PSRAM |

* **`cJSON` 碎片化防护**：不调用全局 `cJSON_InitHooks()` 篡改宿主行为；通过 `max_depth=16`、`max_tokens=1024` 与 Context A 立即 `cJSON_Delete()` 严控 Internal SRAM 峰值；Phase 2 实机 5+5 压测须重新监控 `heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)`。
* **38** 项 `limits` 生产默认值已完成双配置实机验证并登记于 [06-qa-and-support-matrix.md §2](./06-qa-and-support-matrix.md)。

---

## 8. 修订与复审记录

* **2026-12-24**：初版定稿（`ODI-05`/`ODI-06` 关闭）。
* **2026-12-25（Phase 0 评审整改修订）**：完成四上下文、无死锁出站队列、L0~L7 锁全序、TLS 套件白名单、`max_resp_headers=16`、NVS A/B 双槽与 `ECWP` v1 规范。
* **2026-12-25（快速复审）**：补充 `CMD_RELOAD_TLS` 异步排空、`stop()` `outbound_queue` 残留回收、`L1` 非 Mutex 原子标志与 4 项 P1 澄清。
* **2026-12-25（Phase 0.5 Gate 1 深度闭环并重新冻结）**：
  * **修复 5 项 Blocker**：Context D 唯一生命周期执行者与主动泵排空循环消除 `CMD_RELOAD_TLS` 自死锁（B-1）和 `stop()` 竞态/UAF（B-2）；补齐端口 80 延迟关窗与任务同步 Join；引入 `(fd, conn_gen)` 防 LwIP FD 复用串包（B-3）；引入 `cred_gen` 与 KDF 后 `L2->L3->L7` 二次原子复核防 TOCTOU（B-4）；新增 §2.1 平台抽象与分层测试接缝、补齐 `FI-04` 埋点与 FI 线程安全（B-5）。
  * **修复 7 项 Major 及 6 项 Minor**：拆分 `outbound_resp_queue`/`notify_queue` + 每连接控制位、将 `outbound_drain_scheduled` 纳入 `L6`、`L6` 弹出后释放再拿 `L4` 归还背压字节、发 `4401`/`1012` 后真关 socket、`send_wait_timeout=2` 与 `L1` 保底释放；`cJSON` 原始切片 `strtoll()` 预扫绑定表、`isfinite()` 与孤立代理项校验；`aud_meta` 加 `magic/version/crc32` 与断电自愈、`factory_reset()` `rst_pend`；按 10 路 TLS 与 `cJSON` Internal SRAM 修正 §7 内存预算；同步 `initial_cert_pem`/`initial_key_pem` 双 `NULL`；补齐订阅 per-sub `pending_paths` 延迟唤醒、`change_seq`、`ext_types` EKU 检查、`memcpy()` 防未对齐读取、`12,629 ms` 笔误及 §6.0 6 大子模块核心结构体骨架。
* **2026-12-25（Gate 2 实机证据同步）**：移除无归档证据的原生 PBKDF2 `150k/200k` 行，同步干净提交 `6a30e82` 实测表（原生 `100k = 8,362 ms`，PSA-yielded `SRAM/PSRAM 100k = 6,003 ms`，2 路 `13,359 ms`）；将 NVS 容量建议更新为 `>= 48 KiB`（推荐 `64 KiB`）；将 `ext_types` 改为公开辅助函数 `mbedtls_x509_crt_has_ext_type()`；同步 TLS 1.3 + `mdns` + Keep-Alive LRU 实测水位与 PSRAM `R1=-4,232 B / R2=+0 B` 结论。
* **2026-12-31（v1.1.0 正式冻结，零存量窗口期统一升级）**：更新双键 `(endpoint_id, cluster_id)` 与同端点 `endpoint_label` 一致性校验、11 种类型静态校验、`COCKPIT_JSON_MAX_TOKENS = 1024`、`cockpit_value_arena_t`（Context C 默认 `16 KiB` PSRAM 线性无碎片 Arena）、`read_raw_buf`（`1 KiB`）、`cockpit_op_slot_t.result_json` 预校验 JSON 存储、严格 RFC 4648 Base64 与规范小写 `"0x..."` `bitmap` 编解码，以及 §7 内存预算更新（已通过 `esp32s31` 双配置 E2E/FI/L3 与 Config-B 30 min 5+5 长稳实机复核，证据归档见 `docs/evidence/datamodel-upgrade-2026-12-31/`）。
