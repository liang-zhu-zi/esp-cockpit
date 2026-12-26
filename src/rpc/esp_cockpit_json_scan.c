#include "rpc/esp_cockpit_json_scan.h"

#include <limits.h>
#include <math.h>
#include <string.h>
#include "core/esp_cockpit_osal.h"

typedef struct {
    char *text;
    size_t len;
} scan_key_t;

typedef struct {
    const char *buf;
    size_t len;
    size_t pos;
    uint32_t depth;
    uint32_t node_count;
    cockpit_json_scan_ctx_t *out;
} scanner_t;

static bool is_ws(unsigned char c)
{
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static void skip_ws(scanner_t *s)
{
    while (s->pos < s->len && is_ws((unsigned char)s->buf[s->pos])) {
        s->pos++;
    }
}

static bool count_node(scanner_t *s)
{
    if (s->node_count >= COCKPIT_JSON_MAX_TOKENS) {
        return false;
    }
    s->node_count++;
    return true;
}

static int hex_val(unsigned char c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A' + 10);
    }
    return -1;
}

static bool parse_hex4(scanner_t *s, uint16_t *out)
{
    if (s->pos + 4u > s->len) {
        return false;
    }
    uint16_t v = 0u;
    for (size_t i = 0u; i < 4u; i++) {
        const int h = hex_val((unsigned char)s->buf[s->pos + i]);
        if (h < 0) {
            return false;
        }
        v = (uint16_t)((v << 4) | (uint16_t)h);
    }
    s->pos += 4u;
    *out = v;
    return true;
}

static bool append_byte(char **dst, size_t *cap, size_t *len, char b)
{
    if (dst == NULL) {
        return true;
    }
    if (*len + 1u >= *cap) {
        const size_t new_cap = (*cap == 0u) ? 64u : (*cap * 2u);
        if (new_cap < *cap || new_cap > 65536u) {
            return false;
        }
        char *nb = (char *)cockpit_alloc_psram_preferred(new_cap);
        if (nb == NULL) {
            return false;
        }
        if (*dst != NULL && *len > 0u) {
            memcpy(nb, *dst, *len);
        }
        cockpit_free(*dst);
        *dst = nb;
        *cap = new_cap;
    }
    (*dst)[(*len)++] = b;
    return true;
}

static bool append_utf8_cp(char **dst, size_t *cap, size_t *len, uint32_t cp)
{
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    if (cp <= 0x7Fu) {
        return append_byte(dst, cap, len, (char)cp);
    }
    if (cp <= 0x7FFu) {
        return append_byte(dst, cap, len, (char)(0xC0u | (cp >> 6))) &&
               append_byte(dst, cap, len, (char)(0x80u | (cp & 0x3Fu)));
    }
    if (cp <= 0xFFFFu) {
        return append_byte(dst, cap, len, (char)(0xE0u | (cp >> 12))) &&
               append_byte(dst, cap, len, (char)(0x80u | ((cp >> 6) & 0x3Fu))) &&
               append_byte(dst, cap, len, (char)(0x80u | (cp & 0x3Fu)));
    }
    return append_byte(dst, cap, len, (char)(0xF0u | (cp >> 18))) &&
           append_byte(dst, cap, len, (char)(0x80u | ((cp >> 12) & 0x3Fu))) &&
           append_byte(dst, cap, len, (char)(0x80u | ((cp >> 6) & 0x3Fu))) &&
           append_byte(dst, cap, len, (char)(0x80u | (cp & 0x3Fu)));
}

static bool scan_utf8_seq(scanner_t *s, char **dst, size_t *cap, size_t *len)
{
    const unsigned char b0 = (unsigned char)s->buf[s->pos];
    if (b0 < 0x80u) {
        s->pos++;
        return append_byte(dst, cap, len, (char)b0);
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (s->pos + 2u > s->len) {
            return false;
        }
        const unsigned char b1 = (unsigned char)s->buf[s->pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) {
            return false;
        }
        const uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        if (cp < 0x80u) {
            return false;
        }
        s->pos += 2u;
        return append_byte(dst, cap, len, (char)b0) && append_byte(dst, cap, len, (char)b1);
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (s->pos + 3u > s->len) {
            return false;
        }
        const unsigned char b1 = (unsigned char)s->buf[s->pos + 1u];
        const unsigned char b2 = (unsigned char)s->buf[s->pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            return false;
        }
        const uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                            ((uint32_t)(b1 & 0x3Fu) << 6) |
                            (uint32_t)(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        s->pos += 3u;
        return append_byte(dst, cap, len, (char)b0) &&
               append_byte(dst, cap, len, (char)b1) &&
               append_byte(dst, cap, len, (char)b2);
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (s->pos + 4u > s->len) {
            return false;
        }
        const unsigned char b1 = (unsigned char)s->buf[s->pos + 1u];
        const unsigned char b2 = (unsigned char)s->buf[s->pos + 2u];
        const unsigned char b3 = (unsigned char)s->buf[s->pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            return false;
        }
        const uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                            ((uint32_t)(b1 & 0x3Fu) << 12) |
                            ((uint32_t)(b2 & 0x3Fu) << 6) |
                            (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            return false;
        }
        s->pos += 4u;
        return append_byte(dst, cap, len, (char)b0) &&
               append_byte(dst, cap, len, (char)b1) &&
               append_byte(dst, cap, len, (char)b2) &&
               append_byte(dst, cap, len, (char)b3);
    }
    return false;
}

static bool scan_string(scanner_t *s, char **out_unescaped, size_t *out_len)
{
    if (s->pos >= s->len || s->buf[s->pos] != '"') {
        return false;
    }
    s->pos++;

    char *dst = NULL;
    size_t cap = 0u;
    size_t len = 0u;
    char **dst_ptr = (out_unescaped != NULL) ? &dst : NULL;

    while (s->pos < s->len) {
        const unsigned char c = (unsigned char)s->buf[s->pos];
        if (c == '"') {
            s->pos++;
            if (out_unescaped != NULL) {
                if (!append_byte(&dst, &cap, &len, '\0')) {
                    cockpit_free(dst);
                    return false;
                }
                *out_unescaped = dst;
                *out_len = len - 1u;
            }
            return true;
        }
        if (c < 0x20u) {
            cockpit_free(dst);
            return false;
        }
        if (c != '\\') {
            if (!scan_utf8_seq(s, dst_ptr, &cap, &len)) {
                cockpit_free(dst);
                return false;
            }
            continue;
        }

        s->pos++;
        if (s->pos >= s->len) {
            cockpit_free(dst);
            return false;
        }
        const unsigned char esc = (unsigned char)s->buf[s->pos++];
        char mapped = '\0';
        switch (esc) {
        case '"':  mapped = '"'; break;
        case '\\': mapped = '\\'; break;
        case '/':  mapped = '/'; break;
        case 'b':  mapped = '\b'; break;
        case 'f':  mapped = '\f'; break;
        case 'n':  mapped = '\n'; break;
        case 'r':  mapped = '\r'; break;
        case 't':  mapped = '\t'; break;
        case 'u': {
            uint16_t u1 = 0u;
            if (!parse_hex4(s, &u1)) {
                cockpit_free(dst);
                return false;
            }
            if (u1 == 0u) {
                /* Reject embedded NUL (\u0000). */
                cockpit_free(dst);
                return false;
            }
            uint32_t cp = u1;
            if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                /* Reject lone low surrogate. */
                cockpit_free(dst);
                return false;
            }
            if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                if (s->pos + 2u > s->len || s->buf[s->pos] != '\\' || s->buf[s->pos + 1u] != 'u') {
                    cockpit_free(dst);
                    return false;
                }
                s->pos += 2u;
                uint16_t u2 = 0u;
                if (!parse_hex4(s, &u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                    cockpit_free(dst);
                    return false;
                }
                cp = 0x10000u + (((uint32_t)(u1 - 0xD800u) << 10) | (uint32_t)(u2 - 0xDC00u));
            }
            if (!append_utf8_cp(dst_ptr, &cap, &len, cp)) {
                cockpit_free(dst);
                return false;
            }
            continue;
        }
        default:
            cockpit_free(dst);
            return false;
        }

        if (!append_byte(dst_ptr, &cap, &len, mapped)) {
            cockpit_free(dst);
            return false;
        }
    }

    cockpit_free(dst);
    return false;
}

/* Overflow-safe RFC 8259 number scanner (never calls strtoll() on non-NUL slices). */
static bool scan_number(scanner_t *s)
{
    if (s->out->num_count >= COCKPIT_JSON_MAX_TOKENS) {
        return false;
    }

    bool neg = false;
    if (s->pos < s->len && s->buf[s->pos] == '-') {
        neg = true;
        s->pos++;
    }
    if (s->pos >= s->len) {
        return false;
    }

    uint64_t mag = 0u;
    bool int_overflow = false;
    const uint64_t max_mag = neg ? ((uint64_t)INT32_MAX + 1u) : (uint64_t)INT32_MAX;

    if (s->buf[s->pos] == '0') {
        s->pos++;
        /* Leading zeros like 01 are forbidden in RFC 8259. */
        if (s->pos < s->len && s->buf[s->pos] >= '0' && s->buf[s->pos] <= '9') {
            return false;
        }
    } else if (s->buf[s->pos] >= '1' && s->buf[s->pos] <= '9') {
        while (s->pos < s->len && s->buf[s->pos] >= '0' && s->buf[s->pos] <= '9') {
            const uint64_t d = (uint64_t)(s->buf[s->pos] - '0');
            if (mag > (max_mag - d) / 10u) {
                int_overflow = true;
            } else {
                mag = (mag * 10u) + d;
            }
            s->pos++;
        }
    } else {
        return false;
    }

    bool is_strict_int = true;
    if (s->pos < s->len && s->buf[s->pos] == '.') {
        is_strict_int = false;
        s->pos++;
        if (s->pos >= s->len || s->buf[s->pos] < '0' || s->buf[s->pos] > '9') {
            return false;
        }
        while (s->pos < s->len && s->buf[s->pos] >= '0' && s->buf[s->pos] <= '9') {
            s->pos++;
        }
    }
    if (s->pos < s->len && (s->buf[s->pos] == 'e' || s->buf[s->pos] == 'E')) {
        is_strict_int = false;
        s->pos++;
        if (s->pos < s->len && (s->buf[s->pos] == '+' || s->buf[s->pos] == '-')) {
            s->pos++;
        }
        if (s->pos >= s->len || s->buf[s->pos] < '0' || s->buf[s->pos] > '9') {
            return false;
        }
        while (s->pos < s->len && s->buf[s->pos] >= '0' && s->buf[s->pos] <= '9') {
            s->pos++;
        }
    }

    cockpit_num_meta_t meta = { .is_strict_int = is_strict_int, .fits_int32 = false, .i32_val = 0 };
    if (is_strict_int && !int_overflow) {
        meta.fits_int32 = true;
        if (neg) {
            meta.i32_val = (mag == (uint64_t)INT32_MAX + 1u) ? INT32_MIN : -(int32_t)mag;
        } else {
            meta.i32_val = (int32_t)mag;
        }
    }

    s->out->nums[s->out->num_count++] = meta;
    return true;
}

static bool scan_literal(scanner_t *s, const char *lit, size_t lit_len)
{
    if (s->pos + lit_len > s->len) {
        return false;
    }
    if (memcmp(s->buf + s->pos, lit, lit_len) != 0) {
        return false;
    }
    s->pos += lit_len;
    return true;
}

static bool scan_value(scanner_t *s);

static void free_keys(scan_key_t *keys, size_t count)
{
    for (size_t i = 0u; i < count; i++) {
        cockpit_free(keys[i].text);
    }
    cockpit_free(keys);
}

static bool scan_object(scanner_t *s)
{
    if (s->depth >= COCKPIT_JSON_MAX_DEPTH) {
        return false;
    }
    s->depth++;
    s->pos++; /* skip '{' */
    skip_ws(s);

    if (s->pos < s->len && s->buf[s->pos] == '}') {
        s->pos++;
        s->depth--;
        return true;
    }

    scan_key_t *keys = NULL;
    size_t keys_cap = 0u;
    size_t keys_count = 0u;
    bool ok = false;

    for (;;) {
        skip_ws(s);
        if (!count_node(s)) {
            goto done;
        }
        char *key_str = NULL;
        size_t key_len = 0u;
        if (!scan_string(s, &key_str, &key_len)) {
            goto done;
        }

        /* Reject duplicate object keys after JSON unescaping. */
        for (size_t i = 0u; i < keys_count; i++) {
            if (keys[i].len == key_len && memcmp(keys[i].text, key_str, key_len) == 0) {
                cockpit_free(key_str);
                goto done;
            }
        }
        if (keys_count == keys_cap) {
            const size_t new_cap = (keys_cap == 0u) ? 8u : (keys_cap * 2u);
            scan_key_t *nk = (scan_key_t *)cockpit_alloc_psram_preferred(new_cap * sizeof(scan_key_t));
            if (nk == NULL) {
                cockpit_free(key_str);
                goto done;
            }
            if (keys != NULL && keys_count > 0u) {
                memcpy(nk, keys, keys_count * sizeof(scan_key_t));
            }
            cockpit_free(keys);
            keys = nk;
            keys_cap = new_cap;
        }
        keys[keys_count].text = key_str;
        keys[keys_count].len = key_len;
        keys_count++;

        skip_ws(s);
        if (s->pos >= s->len || s->buf[s->pos] != ':') {
            goto done;
        }
        s->pos++;
        skip_ws(s);

        if (!scan_value(s)) {
            goto done;
        }
        skip_ws(s);
        if (s->pos >= s->len) {
            goto done;
        }
        if (s->buf[s->pos] == '}') {
            s->pos++;
            ok = true;
            goto done;
        }
        if (s->buf[s->pos] != ',') {
            goto done;
        }
        s->pos++;
    }

done:
    free_keys(keys, keys_count);
    s->depth--;
    return ok;
}

static bool scan_array(scanner_t *s)
{
    if (s->depth >= COCKPIT_JSON_MAX_DEPTH) {
        return false;
    }
    s->depth++;
    s->pos++; /* skip '[' */
    skip_ws(s);

    if (s->pos < s->len && s->buf[s->pos] == ']') {
        s->pos++;
        s->depth--;
        return true;
    }

    bool ok = false;
    for (;;) {
        skip_ws(s);
        if (!scan_value(s)) {
            goto done;
        }
        skip_ws(s);
        if (s->pos >= s->len) {
            goto done;
        }
        if (s->buf[s->pos] == ']') {
            s->pos++;
            ok = true;
            goto done;
        }
        if (s->buf[s->pos] != ',') {
            goto done;
        }
        s->pos++;
    }

done:
    s->depth--;
    return ok;
}

static bool scan_value(scanner_t *s)
{
    if (!count_node(s) || s->pos >= s->len) {
        return false;
    }
    const char c = s->buf[s->pos];
    if (c == '{') {
        return scan_object(s);
    }
    if (c == '[') {
        return scan_array(s);
    }
    if (c == '"') {
        return scan_string(s, NULL, NULL);
    }
    if (c == 't') {
        return scan_literal(s, "true", 4u);
    }
    if (c == 'f') {
        return scan_literal(s, "false", 5u);
    }
    if (c == 'n') {
        return scan_literal(s, "null", 4u);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        return scan_number(s);
    }
    return false;
}

static bool bind_numbers_preorder(
    cockpit_json_scan_ctx_t *ctx,
    const cJSON *node,
    size_t *num_idx)
{
    if (node == NULL) {
        return true;
    }
    if (cJSON_IsNumber(node)) {
        if (!isfinite(node->valuedouble) ||
            *num_idx >= ctx->num_count || ctx->binding_count >= COCKPIT_JSON_MAX_TOKENS) {
            return false;
        }
        ctx->bindings[ctx->binding_count].node = node;
        ctx->bindings[ctx->binding_count].meta = ctx->nums[*num_idx];
        ctx->binding_count++;
        (*num_idx)++;
        return true;
    }
    if (cJSON_IsObject(node) || cJSON_IsArray(node)) {
        const cJSON *child = node->child;
        while (child != NULL) {
            if (!bind_numbers_preorder(ctx, child, num_idx)) {
                return false;
            }
            child = child->next;
        }
    }
    return true;
}

esp_err_t cockpit_json_parse_strict(
    cockpit_json_scan_ctx_t *ctx,
    const char *buf,
    size_t len,
    cJSON **out_root)
{
    if (ctx == NULL || buf == NULL || out_root == NULL || len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_root = NULL;
    ctx->num_count = 0u;
    ctx->binding_count = 0u;

    scanner_t s = {
        .buf = buf,
        .len = len,
        .pos = 0u,
        .depth = 0u,
        .node_count = 0u,
        .out = ctx,
    };

    skip_ws(&s);
    if (!scan_value(&s)) {
        return ESP_ERR_INVALID_ARG;
    }
    skip_ws(&s);
    if (s.pos != s.len) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(buf, len, &parse_end, 0);
    if (root == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (parse_end != NULL) {
        const char *p = parse_end;
        const char *end = buf + len;
        while (p < end && is_ws((unsigned char)*p)) {
            p++;
        }
        if (p != end) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
    }

    size_t num_idx = 0u;
    if (!bind_numbers_preorder(ctx, root, &num_idx) || num_idx != ctx->num_count) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }

    *out_root = root;
    return ESP_OK;
}

bool cockpit_json_lookup_num(
    const cockpit_json_scan_ctx_t *ctx,
    const cJSON *node,
    cockpit_num_meta_t *out_meta)
{
    if (ctx == NULL || node == NULL || out_meta == NULL) {
        return false;
    }
    for (size_t i = 0u; i < ctx->binding_count; i++) {
        if (ctx->bindings[i].node == node) {
            *out_meta = ctx->bindings[i].meta;
            return true;
        }
    }
    return false;
}
