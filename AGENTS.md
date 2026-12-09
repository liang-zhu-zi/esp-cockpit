# 项目协作规范

## 文档语言

- 需求文档和设计文档使用中文编写，保留必要的 English 专业术语、API 名称、协议名和代码标识；首次出现时可用中英文说明。
- 面向组件使用者的文档（例如 README、安装/配置指南、API 使用指南和示例说明）默认使用英文，除非用户明确要求其他语言。
- 用户对特定文档或任务提出语言要求时，以该要求为准。

## 代码注释

- 源代码中的注释使用英文，包括行注释、块注释、doc comment 和 API 注释。
- 注释应简洁，并解释意图、约束或非显而易见的行为；避免复述代码本身。

## 构建与常用指令

- 当前仓库处于需求与规范设计阶段，根目录尚未提交构建脚本（如 `CMakeLists.txt`、`Kconfig`）或组件源码；新增可构建工程后请同步更新实际构建命令。
- 首版目标基线为 `ESP-IDF v6.1.1`、`esp32s31`（开发板 `ESP32-S31-Function-CoreBoard-1`，16 MB Flash / 16 MB PSRAM）；文档中约定的基础配置命令为 `idf.py set-target esp32s31`、`idf.py menuconfig`。
- 内置通用 WebUI 采用 `Preact + TypeScript + Vite` 单文件构建并经 `pack_webui.py` 打包为预构建 `webui_default.gz` 提交入库，ESP-IDF 固件构建不依赖 Node.js。
- 前端单文件 Gzip（`FEXTRA`）打包参考实现见 `docs/FEXTRA-packaging-and-c-validation.md`，生成产物可用 `gzip -t <bundle.gz>` 与 `gunzip -c <bundle.gz>` 验证标准工具兼容性。

## 测试约定

- 当前仓库尚未提交测试代码或测试运行器配置；规划中的分层测试工具链以 `docs/06-qa-and-support-matrix.md` 为准：
  - 单元测试（Host / QEMU）：Unity / CMock；故障注入桩仅通过测试专用 Kconfig `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` 启用，生产构建严禁开启。
  - 实机与压测：pytest-embedded（含 `docs/BSP-smoke-test.md` 冒烟用例与 5+5 并发基线）。
  - 浏览器端到端：Playwright（严格 CSP 与 WCAG 2.2 AA）。

## 代码风格与开发惯例

- 当前仓库未配置格式化或 Lint 规则文件（如 `.clang-format`、`.editorconfig` 等）；后续引入配置后以配置文件为准。
- 文档治理以 `docs/00-architecture-and-governance.md` 为唯一入口与冲突裁决依据，避免跨文档复制规范细节；严禁在无实测证据前于 `docs/06-qa-and-support-matrix.md` 填入猜测数据或标记为“生产支持（Supported）”。
- C 代码遵循 ESP-IDF 风格与 `docs/02-spec-c-api.md` 冻结契约（`esp_cockpit_*` / `ESP_COCKPIT_*` 命名、返回 `esp_err_t`；大尺寸 TLS 缓冲与 KDF 工作区优先从 PSRAM 分配；禁止在回调内阻塞或调用 `esp_cockpit_stop()` / `esp_cockpit_del()`）。
- WebUI 代码遵循 `docs/04-spec-webui.md` 严格 CSP 约束（至多单一内联 `<script>` 与 `<style>`，禁止内联事件/样式属性及 `innerHTML` 等不安全注入）。

## 参考资料

- `ref/` 路径下文件仅供参考。
- ESP-IDF 文档可通过 esp-cn-docs MCP Server 查询。
