# 项目协作规范

## 文档语言

- 需求文档和设计文档使用中文编写，保留必要的 English 专业术语、API 名称、协议名和代码标识；首次出现时可用中英文说明。
- 面向组件使用者的文档（例如安装/配置指南、API 使用指南和示例说明）默认使用英文，除非用户明确要求其他语言。
- **双语 `README.md` / `README_CN.md` 强制同步规则**：
  - 项目自身（排除外部/第三方组件与构建产物）的所有 `README.md` 必须使用英文编写，不得夹杂中文正文。
  - 每个 `README.md` 所在同级目录必须配套提供一份内容完全一致的中文版 `README_CN.md`（保留英文代码、变量、标识符、描述符、命令与路径）。
  - 每对 `README.md` 与 `README_CN.md` 标题下方必须提供可相互跳转的语言切换链接：`> **Language**: English | [中文](./README_CN.md)` 与 `> **语言**：[English](./README.md) | 中文`。
  - 后续每次修改任意 `README.md` 或 `README_CN.md` 时，必须在同一次变更中同步更新其配对文件。
- 用户对特定文档或任务提出语言要求时，以该要求为准。

## 代码注释

- 源代码中的注释使用英文，包括行注释、块注释、doc comment 和 API 注释。
- 注释应简洁，并解释意图、约束或非显而易见的行为；避免复述代码本身。

## 构建与常用指令

- 当前仓库已正式发布 **`v1.1.0`**（规范 `02/03/04/07` 已晋升为正式冻结基准，包含多 Endpoint 双键寻址、11 类型数据模型、34 个公共 API、38 项 `limits`、WebUI 体验优化及双语 README 同步；`docs/06-qa-and-support-matrix.md` 中 `Config-A` Wi-Fi 与 `Config-B` Ethernet 均已标记为“组件支持（Supported — v1.1.0）”，产品试产与量产运营门槛仍由产品厂商独立签署）。证据归档位于 `docs/evidence/`（`bsp-smoke-2026-12-25-gate2/`、`bsp-smoke-2026-12-25-gate2.5/`、`phase3-e2e-2026-12-25/`、`phase5-stress-5x5-2026-12-26/`、`phase5-p0-closure-2026-12-26/`、`wave3-closure-2026-12-26/`、`datamodel-upgrade-2026-12-31/`，含实机 `FI-01..FI-05`、E2E、P0-1、Playwright L3、4h 预修复 + 双配置 1h 修复后长稳、31 min 空闲超时 `4401`、双配置示例验证，以及双键 + 11 类型升级的双配置 E2E/FI/P0-1/L3/示例回归、Config-B 30 min `stress_5x5.py`、最小裁剪构建与 `compote` 打包验证）；Playwright + axe-core L3 套件位于 `test/e2e_webui/`；macOS Safari/Chrome、Android Chrome 与手动读屏实测因不具备测试条件已在 v1.0 取消；根目录已提供 `CMakeLists.txt`、`Kconfig`、`idf_component.yml`、`cmake/webui_embed.cmake`、`include/esp_cockpit.h`、`tools/pack_webui.py`、`tools/gen_weak_passwords.py`、`assets/webui_default.gz`、`assets/weak_passwords_default.txt`、`assets/weak_passwords_default.NOTICE`、`test_apps/bsp_smoke_test/`、`test_apps/cockpit_e2e_test/` 与 `examples/basic_external_network/`。
- 首版目标基线为 `ESP-IDF v6.1.1`、`esp32s31`（开发板 `ESP32-S31-Function-CoreBoard-1`，16 MB Flash / 16 MB PSRAM）；本机 `ESP-IDF v6.1.1` 安装于 `/home/liangz/.espressif/`，激活环境与构建示例工程命令：
  ```bash
  source /home/liangz/.espressif/tools/activate_idf_v6.1.1.sh
  cd examples/basic_external_network
  idf.py set-target esp32s31
  idf.py build
  ```
- 内置通用 WebUI 采用 `Preact + TypeScript + Vite` 单文件构建并经 `tools/pack_webui.py` 打包为预构建 `assets/webui_default.gz` 提交入库，ESP-IDF 固件构建不依赖 Node.js（`cmake/webui_embed.cmake` 使用纯 CMake 校验魔数与 `FEXTRA` 头并拷贝为固定嵌入符号）。
- 前端单文件 Gzip（`FEXTRA`）打包参考实现见 `docs/FEXTRA-packaging-and-c-validation.md`，生成产物可用 `gzip -t <bundle.gz>` 与 `gunzip -c <bundle.gz>` 验证标准工具兼容性。

## 测试约定

- **L1 单元测试（Linux Host + WebUI Vitest）**：
  ```bash
  cmake -S test/host -B build-host -DESP_COCKPIT_HOST_SANITIZERS=ON
  cmake --build build-host
  ctest --test-dir build-host --output-on-failure
  ```
  `test/host/`（`17/17`）覆盖 C17/C23（`gnu17`/`gnu23`）/ C++20/C++26（`gnu++20`/`gnu++26`，含 11 类型宏覆盖）编译、ASan/UBSan、Unity 2.6.0、线程安全 FI 钩子（`FI-01..FI-05`）、同源 `cJSON` / `zlib`、Host 态 `ECWP` v1 / WebUI / PKI / KDF / Session / Audit / RPC / Subscription / DataModel（`test_datamodel_unit`）全模块单测、34 个公共 API 符号链接、`cmake/webui_embed.cmake` 正反校验、`tools/pack_webui.py` 与 `tools/gen_weak_passwords.py` 测试；故障注入桩私有头文件位于 `test/include/esp_cockpit_test_fi.h`，仅通过测试专用 Kconfig `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` 启用，生产与示例构建严禁开启。前端 `webui/` 另有 Vitest 单测（`npm test`，`18/18`）。
- **L2 实机与压测**：已落地于 `test_apps/bsp_smoke_test/`（`host_verify.py`）与 `test_apps/cockpit_e2e_test/`（`e2e_verify.py`、`p0_boundary_verify.py`、`fi_verify.py`、`stress_5x5.py`、`verify_example.py`）；实机门禁与 `FI-01..FI-05` 覆盖要求以 `docs/06-qa-and-support-matrix.md` 为准。
- **L3 浏览器端到端**：已落地于 `test/e2e_webui/`（Playwright + axe-core，严格 CSP 与 WCAG 2.2 AA）。

## 代码风格与开发惯例

- 当前仓库未配置格式化或 Lint 规则文件（如 `.clang-format`、`.editorconfig` 等）；后续引入配置后以配置文件为准。
- 文档治理以 `docs/00-architecture-and-governance.md` 为唯一入口与冲突裁决依据，避免跨文档复制规范细节；严禁在无实测证据前于 `docs/06-qa-and-support-matrix.md` 填入猜测数据或标记为“生产支持（Supported）”。
- C 代码遵循 ESP-IDF 风格与 `docs/02-spec-c-api.md` 冻结规范（v1.0）契约（`esp_cockpit_*` / `ESP_COCKPIT_*` 命名、返回 `esp_err_t`；大尺寸 TLS 缓冲与 KDF 工作区优先从 PSRAM 分配；禁止在回调内阻塞或调用 `esp_cockpit_stop()` / `esp_cockpit_del()`）。
- WebUI 代码遵循 `docs/04-spec-webui.md` 严格 CSP 约束（至多单一内联 `<script>` 与 `<style>`，禁止内联事件/样式属性及 `innerHTML` 等不安全注入）。

## 参考资料

- `ref/` 路径下文件仅供参考。
- ESP-IDF 文档可通过 esp-cn-docs MCP Server 查询。
