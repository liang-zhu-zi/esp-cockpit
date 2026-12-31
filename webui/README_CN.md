# ESP-Cockpit 默认 WebUI

> **语言**：[English](./README.md) | 中文

内置通用管理控制台基于 **Preact + TypeScript + Vite** 实现，构建为单一自包含 HTML 文件，并打包为带 RFC 1952 `FEXTRA` 清单（`ECUI`）的 `../assets/webui_default.gz`。

ESP-IDF 固件构建**不**依赖 Node.js，而是通过 `cmake/webui_embed.cmake` 直接嵌入预构建的 `assets/webui_default.gz`。

## 环境要求

- Node.js 22 LTS（或 20+）与 npm
- Python 3（无签名内嵌构建仅需标准库；使用 `--key` 对 Flash FS 资源包签名时才需要 `cryptography`）

## 常用命令

```bash
npm ci          # Install locked dependencies
npm test        # Run Vitest unit tests
npm run typecheck
npm run build   # Type-check and produce dist/index.html (1 <script>, 1 <style>)
npm run pack    # Build and repack ../assets/webui_default.gz via tools/pack_webui.py
```

对接 Mock 或代理设备后端进行本地开发：

```bash
npm run dev
```

## 安全与 CSP 约束

依据 `docs/04-spec-webui.md`：
- 输出 HTML 至多包含**一个**内联 `<script>` 与**一个**内联 `<style>` 标签。
- 禁止内联事件处理器（`on*`）、内联 `style="..."` 属性、`javascript:` URI，以及任何外部 CDN/字体/脚本/样式表引用。
- 禁止使用 `innerHTML`、`dangerouslySetInnerHTML`、`eval()`、`new Function()`、`localStorage` 或 `sessionStorage`。
- CSRF 令牌仅保存在 JS 运行时内存中；会话 Cookie 必须为 `HttpOnly; Secure; SameSite=Strict`。
- 认证请求超时必须满足：登录/初始化 `>= 45 s`，修改密码 `>= 60 s`。
