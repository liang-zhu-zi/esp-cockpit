# ESP-Cockpit Default WebUI

> **Language**: English | [中文](./README_CN.md)

Built-in generic management console implemented with **Preact + TypeScript + Vite**, bundled into a single self-contained HTML file and packaged into `../assets/webui_default.gz` with an RFC 1952 `FEXTRA` manifest (`ECUI`).

ESP-IDF firmware builds do **not** require Node.js; they embed the prebuilt `assets/webui_default.gz` directly via `cmake/webui_embed.cmake`.

## Prerequisites

- Node.js 22 LTS (or 20+) and npm
- Python 3 (stdlib only for unsigned embedded builds; `cryptography` required only when signing Flash FS bundles with `--key`)

## Commands

```bash
npm ci          # Install locked dependencies
npm test        # Run Vitest unit tests
npm run typecheck
npm run build   # Type-check and produce dist/index.html (1 <script>, 1 <style>)
npm run pack    # Build and repack ../assets/webui_default.gz via tools/pack_webui.py
```

For development against a mock or proxied device backend:

```bash
npm run dev
```

## Security & CSP Constraints

Per `docs/04-spec-webui.md`:
- Output HTML must contain at most **one** inline `<script>` and **one** inline `<style>` tag.
- No inline event handlers (`on*`), no inline `style="..."` attributes, no `javascript:` URIs, and no external CDN/font/script/stylesheet references.
- No `innerHTML`, `dangerouslySetInnerHTML`, `eval()`, `new Function()`, `localStorage`, or `sessionStorage`.
- CSRF tokens are held strictly in JS runtime memory; session cookies are `HttpOnly; Secure; SameSite=Strict`.
- Auth request timeouts enforce `>= 45 s` for login/initialize and `>= 60 s` for password change.
