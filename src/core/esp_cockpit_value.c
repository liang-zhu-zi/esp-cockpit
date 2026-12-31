#include "esp_cockpit_internal.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ==========================================================================
 * Linear Bump Arena (Context C callback-scoped, zero per-request malloc)
 * ========================================================================== */

esp_err_t cockpit_arena_init(esp_cockpit_value_arena_t *arena, size_t capacity)
{
    if (arena == NULL || capacity == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t *buf = (uint8_t *)cockpit_alloc_psram_preferred(capacity);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    arena->base = buf;
    arena->capacity = capacity;
    arena->offset = 0u;
    arena->active = false;
    return ESP_OK;
}

void cockpit_arena_deinit(esp_cockpit_value_arena_t *arena)
{
    if (arena == NULL) {
        return;
    }
    cockpit_free(arena->base);
    arena->base = NULL;
    arena->capacity = 0u;
    arena->offset = 0u;
    arena->active = false;
}

void cockpit_arena_reset(esp_cockpit_value_arena_t *arena)
{
    if (arena == NULL) {
        return;
    }
    arena->offset = 0u;
    arena->active = false;
}

static void *arena_alloc_aligned(esp_cockpit_value_arena_t *arena, size_t size, size_t align)
{
    if (arena == NULL || !arena->active || arena->base == NULL || size == 0u) {
        return NULL;
    }
    const size_t rem = arena->offset % align;
    const size_t pad = (rem == 0u) ? 0u : (align - rem);
    if (pad > arena->capacity - arena->offset) {
        return NULL;
    }
    const size_t start = arena->offset + pad;
    if (size > arena->capacity - start) {
        return NULL;
    }
    arena->offset = start + size;
    return arena->base + start;
}

esp_cockpit_struct_field_value_t *esp_cockpit_arena_alloc_fields(
    esp_cockpit_value_arena_t *arena,
    size_t count)
{
    if (count == 0u || count > SIZE_MAX / sizeof(esp_cockpit_struct_field_value_t)) {
        return NULL;
    }
    const size_t total = count * sizeof(esp_cockpit_struct_field_value_t);
    void *ptr = arena_alloc_aligned(arena, total, _Alignof(esp_cockpit_struct_field_value_t));
    if (ptr != NULL) {
        memset(ptr, 0, total);
    }
    return (esp_cockpit_struct_field_value_t *)ptr;
}

esp_cockpit_value_t *esp_cockpit_arena_alloc_items(
    esp_cockpit_value_arena_t *arena,
    size_t count)
{
    if (count == 0u || count > SIZE_MAX / sizeof(esp_cockpit_value_t)) {
        return NULL;
    }
    const size_t total = count * sizeof(esp_cockpit_value_t);
    void *ptr = arena_alloc_aligned(arena, total, _Alignof(esp_cockpit_value_t));
    if (ptr != NULL) {
        memset(ptr, 0, total);
    }
    return (esp_cockpit_value_t *)ptr;
}

uint8_t *esp_cockpit_arena_alloc_bytes(
    esp_cockpit_value_arena_t *arena,
    size_t len)
{
    if (len == 0u) {
        return NULL;
    }
    return (uint8_t *)arena_alloc_aligned(arena, len, 1u);
}

char *esp_cockpit_arena_alloc_string(
    esp_cockpit_value_arena_t *arena,
    size_t len)
{
    if (len == SIZE_MAX) {
        return NULL;
    }
    char *ptr = (char *)arena_alloc_aligned(arena, len + 1u, 1u);
    if (ptr != NULL) {
        ptr[len] = '\0';
    }
    return ptr;
}

/* ==========================================================================
 * UTF-8 & Strict Scalar Codecs (int64, uint64, bitmap hex, RFC 4648 Base64)
 * ========================================================================== */

bool cockpit_is_valid_utf8_no_nul(const char *data, size_t len)
{
    size_t i = 0u;
    while (i < len) {
        const unsigned char b0 = (unsigned char)data[i];
        if (b0 == 0x00u) {
            return false;
        }
        if (b0 < 0x80u) {
            i++;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 2u > len) {
                return false;
            }
            const unsigned char b1 = (unsigned char)data[i + 1u];
            if ((b1 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp < 0x80u) {
                return false;
            }
            i += 2u;
            continue;
        }
        if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 3u > len) {
                return false;
            }
            const unsigned char b1 = (unsigned char)data[i + 1u];
            const unsigned char b2 = (unsigned char)data[i + 2u];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                                ((uint32_t)(b1 & 0x3Fu) << 6) |
                                (uint32_t)(b2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                return false;
            }
            i += 3u;
            continue;
        }
        if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 4u > len) {
                return false;
            }
            const unsigned char b1 = (unsigned char)data[i + 1u];
            const unsigned char b2 = (unsigned char)data[i + 2u];
            const unsigned char b3 = (unsigned char)data[i + 3u];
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
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

bool cockpit_parse_uint64_str(const char *s, size_t len, uint64_t *out)
{
    if (s == NULL || len == 0u || out == NULL) {
        return false;
    }
    if (s[0] == '0') {
        if (len != 1u) {
            return false;
        }
        *out = 0u;
        return true;
    }
    uint64_t v = 0u;
    for (size_t i = 0u; i < len; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t d = (uint64_t)(c - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = (v * 10u) + d;
    }
    *out = v;
    return true;
}

void cockpit_format_uint64_str(uint64_t v, char *buf, size_t cap)
{
    if (buf != NULL && cap > 0u) {
        (void)snprintf(buf, cap, "%" PRIu64, v);
    }
}

bool cockpit_parse_int64_str(const char *s, size_t len, int64_t *out)
{
    if (s == NULL || len == 0u || out == NULL) {
        return false;
    }
    bool neg = false;
    size_t pos = 0u;
    if (s[0] == '-') {
        neg = true;
        pos = 1u;
        if (pos >= len || s[pos] == '0') {
            /* Reject "-" and "-0" and "-01". */
            return false;
        }
    } else if (s[0] == '0') {
        if (len != 1u) {
            return false;
        }
        *out = 0;
        return true;
    }

    const uint64_t max_mag = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    uint64_t mag = 0u;
    for (size_t i = pos; i < len; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t d = (uint64_t)(c - '0');
        if (mag > (max_mag - d) / 10u) {
            return false;
        }
        mag = (mag * 10u) + d;
    }

    if (neg) {
        *out = (mag == (uint64_t)INT64_MAX + 1u) ? INT64_MIN : -(int64_t)mag;
    } else {
        *out = (int64_t)mag;
    }
    return true;
}

void cockpit_format_int64_str(int64_t v, char *buf, size_t cap)
{
    if (buf != NULL && cap > 0u) {
        (void)snprintf(buf, cap, "%" PRId64, v);
    }
}

static int hex_digit_val(unsigned char c)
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

bool cockpit_parse_bitmap_hex(const char *s, size_t len, uint64_t *out)
{
    if (s == NULL || out == NULL || len < 3u || len > 18u) {
        return false;
    }
    if (s[0] != '0' || s[1] != 'x') {
        return false;
    }
    uint64_t v = 0u;
    for (size_t i = 2u; i < len; i++) {
        const int d = hex_digit_val((unsigned char)s[i]);
        if (d < 0) {
            return false;
        }
        v = (v << 4) | (uint64_t)d;
    }
    *out = v;
    return true;
}

void cockpit_format_bitmap_hex(uint64_t v, char *buf, size_t cap)
{
    if (buf != NULL && cap > 0u) {
        (void)snprintf(buf, cap, "0x%" PRIx64, v);
    }
}

static int b64_char_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (int)(c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return (int)(c - 'a' + 26);
    }
    if (c >= '0' && c <= '9') {
        return (int)(c - '0' + 52);
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

size_t cockpit_b64_encoded_len(size_t raw_len)
{
    if (raw_len == 0u) {
        return 0u;
    }
    return ((raw_len + 2u) / 3u) * 4u;
}

bool cockpit_base64_decode_strict(
    const char *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_cap,
    size_t *out_len)
{
    if (out_len == NULL) {
        return false;
    }
    if (src_len == 0u) {
        *out_len = 0u;
        return true;
    }
    if (src == NULL || (src_len % 4u) != 0u) {
        return false;
    }

    size_t pad = 0u;
    if (src[src_len - 1u] == '=') {
        pad++;
        if (src[src_len - 2u] == '=') {
            pad++;
        }
    }
    const size_t decoded_len = (src_len / 4u) * 3u - pad;
    if (decoded_len > dst_cap) {
        return false;
    }
    if (decoded_len > 0u && dst == NULL) {
        return false;
    }

    size_t out_pos = 0u;
    const size_t groups = src_len / 4u;
    for (size_t g = 0u; g < groups; g++) {
        const unsigned char c0 = (unsigned char)src[g * 4u + 0u];
        const unsigned char c1 = (unsigned char)src[g * 4u + 1u];
        const unsigned char c2 = (unsigned char)src[g * 4u + 2u];
        const unsigned char c3 = (unsigned char)src[g * 4u + 3u];
        const bool is_last = (g == groups - 1u);

        const int v0 = b64_char_val(c0);
        const int v1 = b64_char_val(c1);
        if (v0 < 0 || v1 < 0) {
            return false;
        }

        if (is_last && pad == 2u) {
            if (c2 != '=' || c3 != '=') {
                return false;
            }
            /* Canonical RFC 4648: bottom 4 padding bits must be zero. */
            if ((v1 & 0x0F) != 0) {
                return false;
            }
            dst[out_pos++] = (uint8_t)((v0 << 2) | (v1 >> 4));
        } else if (is_last && pad == 1u) {
            const int v2 = b64_char_val(c2);
            if (v2 < 0 || c3 != '=') {
                return false;
            }
            /* Canonical RFC 4648: bottom 2 padding bits must be zero. */
            if ((v2 & 0x03) != 0) {
                return false;
            }
            dst[out_pos++] = (uint8_t)((v0 << 2) | (v1 >> 4));
            dst[out_pos++] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
        } else {
            const int v2 = b64_char_val(c2);
            const int v3 = b64_char_val(c3);
            if (v2 < 0 || v3 < 0) {
                return false;
            }
            dst[out_pos++] = (uint8_t)((v0 << 2) | (v1 >> 4));
            dst[out_pos++] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
            dst[out_pos++] = (uint8_t)(((v2 & 0x03) << 6) | v3);
        }
    }

    *out_len = out_pos;
    return true;
}

bool cockpit_b64_encode(
    const uint8_t *src,
    size_t src_len,
    char *dst,
    size_t dst_cap,
    size_t *out_len)
{
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t enc_len = cockpit_b64_encoded_len(src_len);
    if (enc_len + 1u > dst_cap || dst == NULL) {
        return false;
    }
    if (src_len > 0u && src == NULL) {
        return false;
    }

    size_t i = 0u;
    size_t o = 0u;
    while (i + 3u <= src_len) {
        const uint32_t triple = ((uint32_t)src[i] << 16) |
                                ((uint32_t)src[i + 1u] << 8) |
                                (uint32_t)src[i + 2u];
        dst[o++] = k_b64[(triple >> 18) & 0x3Fu];
        dst[o++] = k_b64[(triple >> 12) & 0x3Fu];
        dst[o++] = k_b64[(triple >> 6) & 0x3Fu];
        dst[o++] = k_b64[triple & 0x3Fu];
        i += 3u;
    }
    const size_t rem = src_len - i;
    if (rem == 1u) {
        const uint32_t triple = (uint32_t)src[i] << 16;
        dst[o++] = k_b64[(triple >> 18) & 0x3Fu];
        dst[o++] = k_b64[(triple >> 12) & 0x3Fu];
        dst[o++] = '=';
        dst[o++] = '=';
    } else if (rem == 2u) {
        const uint32_t triple = ((uint32_t)src[i] << 16) | ((uint32_t)src[i + 1u] << 8);
        dst[o++] = k_b64[(triple >> 18) & 0x3Fu];
        dst[o++] = k_b64[(triple >> 12) & 0x3Fu];
        dst[o++] = k_b64[(triple >> 6) & 0x3Fu];
        dst[o++] = '=';
    }
    dst[o] = '\0';
    if (out_len != NULL) {
        *out_len = o;
    }
    return true;
}

/* ==========================================================================
 * Recursive Value Validation (all 11 types)
 * ========================================================================== */

bool cockpit_validate_value_for_desc(
    const esp_cockpit_parameter_descriptor_t *desc,
    const esp_cockpit_value_t *val,
    size_t max_string_bytes,
    size_t max_raw_bytes)
{
    if (desc == NULL || val == NULL) {
        return false;
    }
    if (val->type == ESP_COCKPIT_VALUE_NULL) {
        return (desc->nullable || desc->type == ESP_COCKPIT_VALUE_NULL);
    }
    if (val->type != desc->type) {
        return false;
    }

    switch (desc->type) {
    case ESP_COCKPIT_VALUE_BOOL:
        return true;

    case ESP_COCKPIT_VALUE_INT32:
        if (desc->has_minimum && val->as.int32 < desc->int32_min) {
            return false;
        }
        if (desc->has_maximum && val->as.int32 > desc->int32_max) {
            return false;
        }
        /* step is a UI/control hint only; never hard-rejected at runtime. */
        return true;

    case ESP_COCKPIT_VALUE_DOUBLE:
        if (!isfinite(val->as.number)) {
            return false;
        }
        if (desc->has_minimum && val->as.number < desc->number_min) {
            return false;
        }
        if (desc->has_maximum && val->as.number > desc->number_max) {
            return false;
        }
        /* step and precision are UI hints only. */
        return true;

    case ESP_COCKPIT_VALUE_INT64:
        if (desc->has_minimum && val->as.int64 < desc->int64_min) {
            return false;
        }
        if (desc->has_maximum && val->as.int64 > desc->int64_max) {
            return false;
        }
        return true;

    case ESP_COCKPIT_VALUE_UINT64:
        if (desc->has_minimum && val->as.uint64 < desc->uint64_min) {
            return false;
        }
        if (desc->has_maximum && val->as.uint64 > desc->uint64_max) {
            return false;
        }
        return true;

    case ESP_COCKPIT_VALUE_BITMAP:
        /* Strict reserved-bit protection. */
        return ((val->as.bitmap & ~desc->bitmap_valid_mask) == 0u);

    case ESP_COCKPIT_VALUE_RAW: {
        const size_t max_len = (desc->max_bytes > 0u) ? desc->max_bytes : max_raw_bytes;
        if (val->as.raw.length > max_len) {
            return false;
        }
        if (val->as.raw.length > 0u && val->as.raw.data == NULL) {
            return false;
        }
        return true;
    }

    case ESP_COCKPIT_VALUE_STRING: {
        if (val->as.string.length > 0u && val->as.string.data == NULL) {
            return false;
        }
        const size_t max_len = (desc->max_bytes > 0u) ? desc->max_bytes : max_string_bytes;
        if (val->as.string.length > max_len) {
            return false;
        }
        if (!cockpit_is_valid_utf8_no_nul(val->as.string.data, val->as.string.length)) {
            return false;
        }
        if (desc->enum_values != NULL && desc->enum_value_count > 0u) {
            for (size_t i = 0u; i < desc->enum_value_count; i++) {
                const char *ev = desc->enum_values[i];
                if (strlen(ev) == val->as.string.length &&
                    (val->as.string.length == 0u ||
                     memcmp(ev, val->as.string.data, val->as.string.length) == 0)) {
                    return true;
                }
            }
            return false;
        }
        return true;
    }

    case ESP_COCKPIT_VALUE_STRUCT: {
        if (val->as.object.fields == NULL || val->as.object.field_count != desc->field_count) {
            return false;
        }
        for (size_t i = 0u; i < desc->field_count; i++) {
            const esp_cockpit_parameter_descriptor_t *fd = &desc->fields[i];
            const esp_cockpit_struct_field_value_t *fv = &val->as.object.fields[i];
            if (fv->id == NULL || strcmp(fv->id, fd->id) != 0) {
                return false;
            }
            if (!fv->present) {
                if (fd->required) {
                    return false;
                }
                continue;
            }
            if (!cockpit_validate_value_for_desc(fd, &fv->value, max_string_bytes, max_raw_bytes)) {
                return false;
            }
        }
        return true;
    }

    case ESP_COCKPIT_VALUE_ARRAY: {
        if (val->as.array.item_count < desc->min_items ||
            val->as.array.item_count > desc->max_items) {
            return false;
        }
        if (val->as.array.item_count > 0u && val->as.array.items == NULL) {
            return false;
        }
        for (size_t i = 0u; i < val->as.array.item_count; i++) {
            if (!cockpit_validate_value_for_desc(
                    desc->element, &val->as.array.items[i], max_string_bytes, max_raw_bytes)) {
                return false;
            }
        }
        return true;
    }

    default:
        return false;
    }
}

/* ==========================================================================
 * Recursive JSON <-> esp_cockpit_value_t Conversion
 * ========================================================================== */

bool cockpit_json_to_value(
    const cockpit_json_scan_ctx_t *scan,
    const cJSON *node,
    const esp_cockpit_parameter_descriptor_t *desc,
    size_t max_string_bytes,
    size_t max_raw_bytes,
    esp_cockpit_value_arena_t *arena,
    esp_cockpit_value_t *out_val)
{
    if (node == NULL || desc == NULL || out_val == NULL) {
        return false;
    }
    memset(out_val, 0, sizeof(*out_val));

    if (cJSON_IsNull(node)) {
        if (!desc->nullable) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_NULL;
        return true;
    }

    switch (desc->type) {
    case ESP_COCKPIT_VALUE_BOOL:
        if (!cJSON_IsBool(node)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_BOOL;
        out_val->as.boolean = cJSON_IsTrue(node);
        return true;

    case ESP_COCKPIT_VALUE_INT32: {
        cockpit_num_meta_t meta = { .is_strict_int = false, .fits_int32 = false, .i32_val = 0 };
        if (!cJSON_IsNumber(node) || scan == NULL ||
            !cockpit_json_lookup_num(scan, node, &meta) ||
            !meta.is_strict_int || !meta.fits_int32) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_INT32;
        out_val->as.int32 = meta.i32_val;
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);
    }

    case ESP_COCKPIT_VALUE_DOUBLE:
        if (!cJSON_IsNumber(node) || !isfinite(node->valuedouble)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_DOUBLE;
        out_val->as.number = node->valuedouble;
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);

    case ESP_COCKPIT_VALUE_INT64: {
        if (!cJSON_IsString(node) || node->valuestring == NULL) {
            return false;
        }
        int64_t v = 0;
        if (!cockpit_parse_int64_str(node->valuestring, strlen(node->valuestring), &v)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_INT64;
        out_val->as.int64 = v;
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);
    }

    case ESP_COCKPIT_VALUE_UINT64: {
        if (!cJSON_IsString(node) || node->valuestring == NULL) {
            return false;
        }
        uint64_t v = 0u;
        if (!cockpit_parse_uint64_str(node->valuestring, strlen(node->valuestring), &v)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_UINT64;
        out_val->as.uint64 = v;
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);
    }

    case ESP_COCKPIT_VALUE_BITMAP: {
        if (!cJSON_IsString(node) || node->valuestring == NULL) {
            return false;
        }
        uint64_t v = 0u;
        if (!cockpit_parse_bitmap_hex(node->valuestring, strlen(node->valuestring), &v)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_BITMAP;
        out_val->as.bitmap = v;
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);
    }

    case ESP_COCKPIT_VALUE_RAW: {
        if (!cJSON_IsString(node) || node->valuestring == NULL) {
            return false;
        }
        const size_t slen = strlen(node->valuestring);
        const size_t max_len = (desc->max_bytes > 0u) ? desc->max_bytes : max_raw_bytes;
        if (slen == 0u) {
            out_val->type = ESP_COCKPIT_VALUE_RAW;
            out_val->as.raw.data = NULL;
            out_val->as.raw.length = 0u;
            return true;
        }
        if ((slen % 4u) != 0u || arena == NULL) {
            return false;
        }
        size_t pad = 0u;
        if (node->valuestring[slen - 1u] == '=') {
            pad++;
            if (slen >= 2u && node->valuestring[slen - 2u] == '=') {
                pad++;
            }
        }
        const size_t expected_len = (slen / 4u) * 3u - pad;
        if (expected_len > max_len) {
            return false;
        }
        uint8_t *dst = NULL;
        if (expected_len > 0u) {
            dst = esp_cockpit_arena_alloc_bytes(arena, expected_len);
            if (dst == NULL) {
                return false;
            }
        }
        size_t decoded_len = 0u;
        if (!cockpit_base64_decode_strict(node->valuestring, slen, dst, expected_len, &decoded_len)) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_RAW;
        out_val->as.raw.data = dst;
        out_val->as.raw.length = decoded_len;
        return true;
    }

    case ESP_COCKPIT_VALUE_STRING: {
        if (!cJSON_IsString(node) || node->valuestring == NULL) {
            return false;
        }
        out_val->type = ESP_COCKPIT_VALUE_STRING;
        out_val->as.string.data = node->valuestring;
        out_val->as.string.length = strlen(node->valuestring);
        return cockpit_validate_value_for_desc(desc, out_val, max_string_bytes, max_raw_bytes);
    }

    case ESP_COCKPIT_VALUE_STRUCT: {
        if (!cJSON_IsObject(node) || arena == NULL) {
            return false;
        }
        /* Strict key whitelist: reject any unknown key. */
        const cJSON *child = NULL;
        cJSON_ArrayForEach(child, node) {
            bool known = false;
            for (size_t i = 0u; i < desc->field_count; i++) {
                if (child->string != NULL && strcmp(child->string, desc->fields[i].id) == 0) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                return false;
            }
        }

        esp_cockpit_struct_field_value_t *fvals =
            esp_cockpit_arena_alloc_fields(arena, desc->field_count);
        if (fvals == NULL) {
            return false;
        }
        for (size_t i = 0u; i < desc->field_count; i++) {
            const esp_cockpit_parameter_descriptor_t *fd = &desc->fields[i];
            fvals[i].id = fd->id;
            const cJSON *fn = cJSON_GetObjectItemCaseSensitive(node, fd->id);
            if (fn == NULL) {
                if (fd->required) {
                    return false;
                }
                fvals[i].present = false;
                fvals[i].value.type = ESP_COCKPIT_VALUE_NULL;
                continue;
            }
            fvals[i].present = true;
            if (!cockpit_json_to_value(
                    scan, fn, fd, max_string_bytes, max_raw_bytes, arena, &fvals[i].value)) {
                return false;
            }
        }
        out_val->type = ESP_COCKPIT_VALUE_STRUCT;
        out_val->as.object.fields = fvals;
        out_val->as.object.field_count = desc->field_count;
        return true;
    }

    case ESP_COCKPIT_VALUE_ARRAY: {
        if (!cJSON_IsArray(node)) {
            return false;
        }
        const int n_int = cJSON_GetArraySize(node);
        if (n_int < 0) {
            return false;
        }
        const size_t n = (size_t)n_int;
        if (n < desc->min_items || n > desc->max_items) {
            return false;
        }
        esp_cockpit_value_t *items = NULL;
        if (n > 0u) {
            if (arena == NULL) {
                return false;
            }
            items = esp_cockpit_arena_alloc_items(arena, n);
            if (items == NULL) {
                return false;
            }
            for (size_t i = 0u; i < n; i++) {
                const cJSON *elem = cJSON_GetArrayItem(node, (int)i);
                if (!cockpit_json_to_value(
                        scan, elem, desc->element, max_string_bytes, max_raw_bytes, arena, &items[i])) {
                    return false;
                }
            }
        }
        out_val->type = ESP_COCKPIT_VALUE_ARRAY;
        out_val->as.array.items = items;
        out_val->as.array.item_count = n;
        return true;
    }

    default:
        return false;
    }
}

cJSON *cockpit_value_to_cjson(
    const esp_cockpit_value_t *val,
    const esp_cockpit_parameter_descriptor_t *desc)
{
    if (val == NULL) {
        return cJSON_CreateNull();
    }
    switch (val->type) {
    case ESP_COCKPIT_VALUE_NULL:
        return cJSON_CreateNull();

    case ESP_COCKPIT_VALUE_BOOL:
        return cJSON_CreateBool(val->as.boolean);

    case ESP_COCKPIT_VALUE_INT32:
        return cJSON_CreateNumber((double)val->as.int32);

    case ESP_COCKPIT_VALUE_DOUBLE:
        if (!isfinite(val->as.number)) {
            return NULL;
        }
        return cJSON_CreateNumber(val->as.number);

    case ESP_COCKPIT_VALUE_INT64: {
        char buf[24];
        cockpit_format_int64_str(val->as.int64, buf, sizeof(buf));
        return cJSON_CreateString(buf);
    }

    case ESP_COCKPIT_VALUE_UINT64: {
        char buf[24];
        cockpit_format_uint64_str(val->as.uint64, buf, sizeof(buf));
        return cJSON_CreateString(buf);
    }

    case ESP_COCKPIT_VALUE_BITMAP: {
        char buf[24];
        cockpit_format_bitmap_hex(val->as.bitmap, buf, sizeof(buf));
        return cJSON_CreateString(buf);
    }

    case ESP_COCKPIT_VALUE_RAW: {
        if (val->as.raw.length == 0u) {
            return cJSON_CreateString("");
        }
        const size_t enc_cap = cockpit_b64_encoded_len(val->as.raw.length) + 1u;
        char *b64 = (char *)cockpit_alloc_psram_preferred(enc_cap);
        if (b64 == NULL) {
            return NULL;
        }
        cJSON *res = NULL;
        if (cockpit_b64_encode(val->as.raw.data, val->as.raw.length, b64, enc_cap, NULL)) {
            res = cJSON_CreateString(b64);
        }
        cockpit_free(b64);
        return res;
    }

    case ESP_COCKPIT_VALUE_STRING: {
        const size_t len = val->as.string.length;
        char *tmp = (char *)cockpit_alloc_psram_preferred(len + 1u);
        if (tmp == NULL) {
            return NULL;
        }
        if (len > 0u) {
            memcpy(tmp, val->as.string.data, len);
        }
        tmp[len] = '\0';
        cJSON *s = cJSON_CreateString(tmp);
        cockpit_free(tmp);
        return s;
    }

    case ESP_COCKPIT_VALUE_STRUCT: {
        cJSON *obj = cJSON_CreateObject();
        if (obj == NULL) {
            return NULL;
        }
        for (size_t i = 0u; i < val->as.object.field_count; i++) {
            const esp_cockpit_struct_field_value_t *fv = &val->as.object.fields[i];
            if (!fv->present) {
                continue;
            }
            const esp_cockpit_parameter_descriptor_t *fd =
                (desc != NULL && i < desc->field_count) ? &desc->fields[i] : NULL;
            cJSON *cj = cockpit_value_to_cjson(&fv->value, fd);
            if (cj == NULL) {
                cJSON_Delete(obj);
                return NULL;
            }
            cJSON_AddItemToObject(obj, fv->id, cj);
        }
        return obj;
    }

    case ESP_COCKPIT_VALUE_ARRAY: {
        cJSON *arr = cJSON_CreateArray();
        if (arr == NULL) {
            return NULL;
        }
        const esp_cockpit_parameter_descriptor_t *ed = (desc != NULL) ? desc->element : NULL;
        for (size_t i = 0u; i < val->as.array.item_count; i++) {
            cJSON *cj = cockpit_value_to_cjson(&val->as.array.items[i], ed);
            if (cj == NULL) {
                cJSON_Delete(arr);
                return NULL;
            }
            cJSON_AddItemToArray(arr, cj);
        }
        return arr;
    }

    default:
        return NULL;
    }
}
