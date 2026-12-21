# ESP-Cockpit Default WebUI Source

This directory hosts the source code for the built-in generic WebUI (`Preact + TypeScript + Vite` single-file build).

## Build Contract

- ESP-IDF firmware builds **never** require Node.js.
- The prebuilt single-file bundle is committed at `../assets/webui_default.gz`.
- Pack and validate updates using `../tools/pack_webui.py`:

```bash
python3 ../tools/pack_webui.py \
  --input index.html \
  --output ../assets/webui_default.gz \
  --protocol-major 1 \
  --bundle-version 1
```

- During the current skeleton phase, `index.html` is a minimal strict-CSP placeholder page (at most one inline `<style>` and one inline `<script>`, LF line endings, no external CDN or inline event/style attributes).
