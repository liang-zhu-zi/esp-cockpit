#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * 1. Version & Access Flag Macros
 * ========================================================================== */

#define ESP_COCKPIT_API_MAJOR    1
#define ESP_COCKPIT_ACCESS_READ  (1u << 0)
#define ESP_COCKPIT_ACCESS_WRITE (1u << 1)

/* ==========================================================================
 * 2. Opaque Instance & Operation Handles
 * ========================================================================== */

typedef struct esp_cockpit *esp_cockpit_handle_t;

/**
 * @brief Generation-tagged value handle for async operations (prevents ABA/UAF across timeout or stop/start).
 * @note A valid handle always has instance != NULL and generation != 0.
 */
typedef struct {
    esp_cockpit_handle_t instance;
    uint32_t slot;
    uint32_t generation;
} esp_cockpit_operation_handle_t;

#ifdef __cplusplus
#define ESP_COCKPIT_OPERATION_HANDLE_INVALID (esp_cockpit_operation_handle_t{ NULL, 0u, 0u })
#else
#define ESP_COCKPIT_OPERATION_HANDLE_INVALID ((esp_cockpit_operation_handle_t){ NULL, 0u, 0u })
#endif

/* ==========================================================================
 * 3. Data Model Scalar Types & Registration Descriptors
 * ========================================================================== */

typedef struct esp_cockpit_struct_field_value esp_cockpit_struct_field_value_t;
typedef struct esp_cockpit_value_arena esp_cockpit_value_arena_t;

typedef enum {
    ESP_COCKPIT_VALUE_NULL = 0,
    ESP_COCKPIT_VALUE_BOOL = 1,
    ESP_COCKPIT_VALUE_INT32 = 2,
    ESP_COCKPIT_VALUE_DOUBLE = 3,
    ESP_COCKPIT_VALUE_STRING = 4,
    ESP_COCKPIT_VALUE_INT64 = 5,
    ESP_COCKPIT_VALUE_UINT64 = 6,
    ESP_COCKPIT_VALUE_BITMAP = 7,
    ESP_COCKPIT_VALUE_RAW = 8,
    ESP_COCKPIT_VALUE_STRUCT = 9,
    ESP_COCKPIT_VALUE_ARRAY = 10,
} esp_cockpit_value_type_t;

typedef struct esp_cockpit_value {
    esp_cockpit_value_type_t type;
    union {
        bool boolean;
        int32_t int32;
        double number;
        int64_t int64;
        uint64_t uint64;
        uint64_t bitmap;
        struct {
            const char *data;
            size_t length;
        } string;
        struct {
            const uint8_t *data;
            size_t length;
        } raw;
        struct {
            const esp_cockpit_struct_field_value_t *fields;
            size_t field_count;
        } object;
        struct {
            const struct esp_cockpit_value *items;
            size_t item_count;
        } array;
    } as;
} esp_cockpit_value_t;

struct esp_cockpit_struct_field_value {
    const char *id;
    bool present;
    esp_cockpit_value_t value;
};

typedef struct {
    const char *data;
    size_t length;
} esp_cockpit_text_t;

typedef struct {
    uint8_t bit;                    /* Bit index in 0..63 (must be strictly ascending within bitmap_bits) */
    const char *id;                 /* Machine-readable bit identifier */
    const char *label;              /* Optional display label */
} esp_cockpit_bitmap_bit_descriptor_t;

typedef struct esp_cockpit_parameter_descriptor {
    const char *id;
    esp_cockpit_value_type_t type;
    uint32_t access;                /* Attributes: ESP_COCKPIT_ACCESS_READ / _WRITE; arguments/fields/elements/results: 0 */
    bool required;                  /* Applies to arguments & struct fields; attributes/elements/results must set true */
    bool nullable;
    bool has_default;               /* Defaults are UI suggestions only, never implicit writes; disallowed on STRUCT/ARRAY */
    esp_cockpit_value_t default_value;
    bool has_minimum;
    bool has_maximum;
    int32_t int32_min;
    int32_t int32_max;
    int32_t int32_step;             /* INT32 only; 0 means unset (UI/control hint; static divisibility check when bounded) */
    double number_min;
    double number_max;
    double number_step;             /* DOUBLE only; 0.0 means unset (UI hint only) */
    bool has_precision;             /* DOUBLE only; UI display fraction digits hint */
    uint8_t number_precision;       /* DOUBLE only; valid range 0..6 when has_precision is true */
    int64_t int64_min;
    int64_t int64_max;
    int64_t int64_step;             /* INT64 only; 0 means unset (UI/control hint; serialized as decimal string) */
    uint64_t uint64_min;
    uint64_t uint64_max;
    uint64_t uint64_step;           /* UINT64 only; 0 means unset (UI/control hint; serialized as decimal string) */
    size_t max_bytes;               /* STRING/RAW only; 0 means fallback to limits.max_string_bytes / limits.max_raw_bytes */
    const char *const *enum_values; /* Non-NULL with enum_value_count > 0 & type == STRING serializes as wire type "enum" */
    size_t enum_value_count;
    const char *const *enum_labels; /* Optional; if non-NULL, count must match enum_value_count */
    size_t enum_label_count;
    uint8_t bitmap_width;           /* BITMAP only; 1..64 */
    uint64_t bitmap_valid_mask;     /* BITMAP only; non-zero mask matching declared bitmap_bits */
    const esp_cockpit_bitmap_bit_descriptor_t *bitmap_bits;
    size_t bitmap_bit_count;
    const struct esp_cockpit_parameter_descriptor *fields;  /* STRUCT only; 1..limits.max_struct_fields */
    size_t field_count;
    const struct esp_cockpit_parameter_descriptor *element; /* ARRAY only; scalar or depth-1 STRUCT (no ARRAY of ARRAY) */
    size_t min_items;               /* ARRAY only; 0..max_items */
    size_t max_items;               /* ARRAY only; 1..limits.max_array_items */
    const char *label;              /* Optional display label */
    const char *unit;               /* Optional numeric unit */
} esp_cockpit_parameter_descriptor_t;

typedef esp_cockpit_parameter_descriptor_t esp_cockpit_attribute_descriptor_t;

/**
 * @brief Internal full-field initializer for esp_cockpit_parameter_descriptor_t.
 * @note Explicitly initializes every member in declaration order so C++20/23/26 builds
 *       with -Wall -Wextra -Werror (including ESP-IDF v6.1.1 defaults) emit zero
 *       -Wmissing-field-initializers diagnostics.
 */
#define _ESP_COCKPIT_PARAM_INIT( \
    _id, _type, _access, _required, _nullable, \
    _has_min, _has_max, \
    _i32_min, _i32_max, _i32_step, \
    _n_min, _n_max, _n_step, _has_prec, _n_prec, \
    _i64_min, _i64_max, _i64_step, \
    _u64_min, _u64_max, _u64_step, \
    _max_bytes, _enum_vals, _enum_val_cnt, _enum_lbls, _enum_lbl_cnt, \
    _bm_width, _bm_mask, _bm_bits, _bm_cnt, \
    _fields, _field_cnt, _elem, _min_items, _max_items, \
    _label, _unit) { \
    .id = (_id), \
    .type = (_type), \
    .access = (_access), \
    .required = (_required), \
    .nullable = (_nullable), \
    .has_default = false, \
    .default_value = { .type = ESP_COCKPIT_VALUE_NULL, .as = { .boolean = false } }, \
    .has_minimum = (_has_min), \
    .has_maximum = (_has_max), \
    .int32_min = (_i32_min), \
    .int32_max = (_i32_max), \
    .int32_step = (_i32_step), \
    .number_min = (_n_min), \
    .number_max = (_n_max), \
    .number_step = (_n_step), \
    .has_precision = (_has_prec), \
    .number_precision = (_n_prec), \
    .int64_min = (_i64_min), \
    .int64_max = (_i64_max), \
    .int64_step = (_i64_step), \
    .uint64_min = (_u64_min), \
    .uint64_max = (_u64_max), \
    .uint64_step = (_u64_step), \
    .max_bytes = (_max_bytes), \
    .enum_values = (_enum_vals), \
    .enum_value_count = (_enum_val_cnt), \
    .enum_labels = (_enum_lbls), \
    .enum_label_count = (_enum_lbl_cnt), \
    .bitmap_width = (_bm_width), \
    .bitmap_valid_mask = (_bm_mask), \
    .bitmap_bits = (_bm_bits), \
    .bitmap_bit_count = (_bm_cnt), \
    .fields = (_fields), \
    .field_count = (_field_cnt), \
    .element = (_elem), \
    .min_items = (_min_items), \
    .max_items = (_max_items), \
    .label = (_label), \
    .unit = (_unit), \
}

/**
 * @brief Convenience initializers for static attribute descriptors (non-nullable defaults).
 */
#define ESP_COCKPIT_ATTR_BOOL(_id, _access, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_BOOL, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_INT32(_id, _access, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT32, (_access), true, false, \
        true, true, (_min), (_max), 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_INT32_STEP(_id, _access, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT32, (_access), true, false, \
        true, true, (_min), (_max), (_step), 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_DOUBLE(_id, _access, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_DOUBLE, (_access), true, false, \
        true, true, 0, 0, 0, (_min), (_max), 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_DOUBLE_EX(_id, _access, _min, _max, _step, _has_prec, _prec, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_DOUBLE, (_access), true, false, \
        true, true, 0, 0, 0, (_min), (_max), (_step), (_has_prec), (_prec), \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_INT64(_id, _access, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT64, (_access), true, false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        (_min), (_max), 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_INT64_STEP(_id, _access, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT64, (_access), true, false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        (_min), (_max), (_step), 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_UINT64(_id, _access, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_UINT64, (_access), true, false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, (_min), (_max), 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_UINT64_STEP(_id, _access, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_UINT64, (_access), true, false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, (_min), (_max), (_step), 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ATTR_STRING(_id, _access, _max_bytes, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRING, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, (_max_bytes), NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_ENUM(_id, _access, _values, _labels, _count, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRING, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, \
        (_values), (_count), (_labels), ((const void *)(_labels) != NULL ? (_count) : 0), \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_BITMAP(_id, _access, _width, _mask, _bits, _bit_cnt, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_BITMAP, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        (_width), (_mask), (_bits), (_bit_cnt), NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_RAW(_id, _access, _max_bytes, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_RAW, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, (_max_bytes), NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_STRUCT(_id, _access, _fields, _field_cnt, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRUCT, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, (_fields), (_field_cnt), NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ATTR_ARRAY(_id, _access, _elem, _min_items, _max_items, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_ARRAY, (_access), true, false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, (_elem), (_min_items), (_max_items), (_label), NULL)

/**
 * @brief Convenience initializers for command/method arguments, struct fields, array elements, and return results.
 */
#define ESP_COCKPIT_RESULT_VOID() \
    _ESP_COCKPIT_PARAM_INIT( \
        NULL, ESP_COCKPIT_VALUE_NULL, 0, true, true, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, NULL, NULL)

#define ESP_COCKPIT_ARG_BOOL(_id, _required, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_BOOL, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_INT32(_id, _required, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT32, 0, (_required), false, \
        true, true, (_min), (_max), 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_INT32_STEP(_id, _required, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT32, 0, (_required), false, \
        true, true, (_min), (_max), (_step), 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_DOUBLE(_id, _required, _min, _max, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_DOUBLE, 0, (_required), false, \
        true, true, 0, 0, 0, (_min), (_max), 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_DOUBLE_EX(_id, _required, _min, _max, _step, _has_prec, _prec, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_DOUBLE, 0, (_required), false, \
        true, true, 0, 0, 0, (_min), (_max), (_step), (_has_prec), (_prec), \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_INT64(_id, _required, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_INT64, 0, (_required), false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        (_min), (_max), (_step), 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_UINT64(_id, _required, _min, _max, _step, _unit, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_UINT64, 0, (_required), false, \
        true, true, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, (_min), (_max), (_step), 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), (_unit))

#define ESP_COCKPIT_ARG_STRING(_id, _required, _max_bytes, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRING, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, (_max_bytes), NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_ENUM(_id, _required, _values, _labels, _count, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRING, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, \
        (_values), (_count), (_labels), ((const void *)(_labels) != NULL ? (_count) : 0), \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_BITMAP(_id, _required, _width, _mask, _bits, _bit_cnt, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_BITMAP, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        (_width), (_mask), (_bits), (_bit_cnt), NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_RAW(_id, _required, _max_bytes, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_RAW, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, (_max_bytes), NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_STRUCT(_id, _required, _fields, _field_cnt, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_STRUCT, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, (_fields), (_field_cnt), NULL, 0, 0, (_label), NULL)

#define ESP_COCKPIT_ARG_ARRAY(_id, _required, _elem, _min_items, _max_items, _label) \
    _ESP_COCKPIT_PARAM_INIT( \
        (_id), ESP_COCKPIT_VALUE_ARRAY, 0, (_required), false, \
        false, false, 0, 0, 0, 0.0, 0.0, 0.0, false, 0, \
        0, 0, 0, 0u, 0u, 0u, 0, NULL, 0, NULL, 0, \
        0, 0u, NULL, 0, NULL, 0, (_elem), (_min_items), (_max_items), (_label), NULL)

/* Struct child field aliases (identical layout to ESP_COCKPIT_ARG_*). */
#define ESP_COCKPIT_FIELD_BOOL      ESP_COCKPIT_ARG_BOOL
#define ESP_COCKPIT_FIELD_INT32     ESP_COCKPIT_ARG_INT32
#define ESP_COCKPIT_FIELD_INT32_STEP ESP_COCKPIT_ARG_INT32_STEP
#define ESP_COCKPIT_FIELD_DOUBLE    ESP_COCKPIT_ARG_DOUBLE
#define ESP_COCKPIT_FIELD_DOUBLE_EX ESP_COCKPIT_ARG_DOUBLE_EX
#define ESP_COCKPIT_FIELD_INT64     ESP_COCKPIT_ARG_INT64
#define ESP_COCKPIT_FIELD_UINT64    ESP_COCKPIT_ARG_UINT64
#define ESP_COCKPIT_FIELD_STRING    ESP_COCKPIT_ARG_STRING
#define ESP_COCKPIT_FIELD_ENUM      ESP_COCKPIT_ARG_ENUM
#define ESP_COCKPIT_FIELD_BITMAP    ESP_COCKPIT_ARG_BITMAP
#define ESP_COCKPIT_FIELD_RAW       ESP_COCKPIT_ARG_RAW
#define ESP_COCKPIT_FIELD_STRUCT    ESP_COCKPIT_ARG_STRUCT
#define ESP_COCKPIT_FIELD_ARRAY     ESP_COCKPIT_ARG_ARRAY

typedef struct {
    const char *id;
    bool present;                   /* Always true for declared required arguments */
    esp_cockpit_value_t value;
} esp_cockpit_argument_t;

typedef enum {
    ESP_COCKPIT_CALLBACK_OK = 0,
    ESP_COCKPIT_CALLBACK_ACCEPTED = 1,
    ESP_COCKPIT_CALLBACK_CONFLICT = 2,
    ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT = 3,
    ESP_COCKPIT_CALLBACK_ERROR = 4,
} esp_cockpit_callback_status_t;

typedef struct {
    int32_t code;                   /* 0 or an application-owned positive error code */
    esp_cockpit_text_t message;     /* Optional UTF-8 message; absent is {NULL, 0}; may point to message_buffer or static literal */
    char *message_buffer;           /* Component-owned writable scratch buffer (capacity >= limits.max_error_message_bytes + 1) */
    size_t message_capacity;
} esp_cockpit_callback_error_t;

typedef struct {
    bool has_value;                 /* false only for version-only Read on write-only attributes */
    esp_cockpit_value_t value;      /* Meaningful only when has_value is true */
    char *string_buffer;            /* Component-owned, pre-allocated for STRING output */
    size_t string_capacity;
    uint8_t *raw_buffer;            /* Component-owned, pre-allocated for RAW output (NULL if non-RAW) */
    size_t raw_capacity;
    esp_cockpit_value_arena_t *arena; /* Component-owned per-callback linear arena for STRUCT/ARRAY output (auto-reset after callback) */
    char *version_buffer;           /* Component-owned writable scratch buffer (capacity >= limits.max_value_version_bytes + 1) */
    size_t version_capacity;
    esp_cockpit_text_t version;     /* Required opaque runtime version token (may point to version_buffer or static literal) */
} esp_cockpit_read_result_t;

typedef esp_cockpit_callback_status_t (*esp_cockpit_read_fn)(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx);

typedef struct {
    char *version_buffer;           /* Component-owned writable scratch buffer (capacity >= limits.max_value_version_bytes + 1) */
    size_t version_capacity;
    esp_cockpit_text_t version;     /* Required new opaque runtime version token on OK (may point to version_buffer or static literal) */
} esp_cockpit_write_result_t;

/**
 * @brief Application attribute write callback.
 * @note The host application owns optimistic-locking version conflict detection and must compare
 *       expected_version, apply the write, and generate out->version atomically under the same
 *       business lock. Return ESP_COCKPIT_CALLBACK_CONFLICT on mismatch; the component only
 *       passes expected_version through and maps CONFLICT to JSON-RPC -32003.
 */
typedef esp_cockpit_callback_status_t (*esp_cockpit_write_fn)(
    const char *attribute_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx);

typedef struct {
    esp_cockpit_value_t value;      /* Result value when returning ESP_COCKPIT_CALLBACK_OK */
    char *string_buffer;            /* Component-owned, pre-allocated for STRING result (NULL if non-STRING) */
    size_t string_capacity;
    uint8_t *raw_buffer;            /* Component-owned, pre-allocated for RAW result (NULL if non-RAW) */
    size_t raw_capacity;
    esp_cockpit_value_arena_t *arena; /* Component-owned per-callback linear arena for STRUCT/ARRAY result (auto-reset after callback) */
} esp_cockpit_invoke_result_t;

typedef esp_cockpit_callback_status_t (*esp_cockpit_invoke_fn)(
    const esp_cockpit_argument_t *arguments,  /**< Descriptor declaration order; length == descriptor->argument_count; omitted optional args have present=false and value.type=ESP_COCKPIT_VALUE_NULL */
    size_t argument_count,
    esp_cockpit_invoke_result_t *out_result,
    esp_cockpit_operation_handle_t *out_operation,
    esp_cockpit_callback_error_t *error,
    void *user_ctx);

typedef struct {
    const char *id;
    const esp_cockpit_parameter_descriptor_t *arguments;
    size_t argument_count;
    esp_cockpit_parameter_descriptor_t result;
    bool retry_safe;
    esp_cockpit_invoke_fn invoke;
    void *user_ctx;
} esp_cockpit_command_descriptor_t;

typedef struct {
    const char *endpoint_id;        /* Logical endpoint identifier (lowercase [a-z0-9_-]+) */
    const char *cluster_id;         /* Logical cluster identifier (lowercase [a-z0-9_-]+) */
    const char *endpoint_label;     /* Optional UTF-8 display label for endpoint; consistent across clusters sharing endpoint_id */
    const char *cluster_label;      /* Optional UTF-8 display label for cluster */
    uint32_t schema_version;
    const esp_cockpit_attribute_descriptor_t *attributes;
    size_t attribute_count;
    const esp_cockpit_command_descriptor_t *commands;
    size_t command_count;
    esp_cockpit_read_fn read;
    esp_cockpit_write_fn write;
    void *user_ctx;
} esp_cockpit_cluster_descriptor_t;

typedef struct {
    const char *method;             /* Full RPC method name under app namespace */
    const char *endpoint_id;        /* Owning endpoint identifier */
    const char *cluster_id;         /* Owning cluster identifier */
    const esp_cockpit_parameter_descriptor_t *arguments;
    size_t argument_count;
    esp_cockpit_parameter_descriptor_t result;
    bool retry_safe;
    esp_cockpit_invoke_fn invoke;
    void *user_ctx;
} esp_cockpit_method_descriptor_t;

typedef struct esp_cockpit_app_descriptor {
    const char *namespace_id;       /* Stable reverse-DNS style prefix (e.g., "com.acme.greenhouse") */
    const esp_cockpit_cluster_descriptor_t *clusters;
    size_t cluster_count;
    const esp_cockpit_method_descriptor_t *methods;
    size_t method_count;
    const char *const *capabilities;
    size_t capability_count;
    int32_t app_error_first;        /* {0, 0} disables app error codes; otherwise 1 <= app_error_first <= app_error_last */
    int32_t app_error_last;
} esp_cockpit_app_descriptor_t;

/* ==========================================================================
 * 4. Network Lifecycle Modes, States & Refresh Fault Info
 * ========================================================================== */

/**
 * @brief Instance network ownership mode (mutually exclusive, immutable after creation).
 */
typedef enum {
    ESP_COCKPIT_NETWORK_MODE_UNSPECIFIED = 0, /**< Default unset value (new() returns ESP_ERR_INVALID_ARG) */
    ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI,    /**< Component manages Wi-Fi provisioning & STA lifecycle */
    ESP_COCKPIT_NETWORK_MODE_EXTERNAL,        /**< Application/external manager owns network (v1.0 default) */
} esp_cockpit_network_mode_t;

/**
 * @brief Lifecycle controller states.
 */
typedef enum {
    ESP_COCKPIT_STATE_CREATED = 0,          /**< Instance created, not yet started */
    ESP_COCKPIT_STATE_WAITING_FOR_NETWORK,  /**< Started, waiting for network readiness */
    ESP_COCKPIT_STATE_PROVISIONING,         /**< Managed SoftAP provisioning or local recovery window active */
    ESP_COCKPIT_STATE_STARTING_WEB,         /**< Starting HTTPS/WSS listeners */
    ESP_COCKPIT_STATE_READY,                /**< Web Portal and JSON-RPC endpoints active */
    ESP_COCKPIT_STATE_STOPPING,             /**< Stopping services and draining active callbacks */
    ESP_COCKPIT_STATE_STOPPED,              /**< Stopped; can be restarted via esp_cockpit_start() */
    ESP_COCKPIT_STATE_ERROR,                /**< Asynchronous startup or fatal runtime lifecycle error */
} esp_cockpit_state_t;

/**
 * @brief Subscription refresh internal fault reasons (queried independently from lifecycle state).
 */
typedef enum {
    ESP_COCKPIT_REFRESH_FAULT_NONE = 0,           /**< No fault */
    ESP_COCKPIT_REFRESH_FAULT_SIGNAL_FAILED,      /**< Internal worker wakeup/signal delivery failed */
    ESP_COCKPIT_REFRESH_FAULT_INTERNAL_INVARIANT, /**< Internal refresh state machine violation */
} esp_cockpit_refresh_fault_reason_t;

typedef struct {
    bool faulted;                                /**< True if refresh subsystem is in fault state */
    esp_cockpit_refresh_fault_reason_t reason;   /**< Stable machine-readable fault category */
    int32_t internal_code;                       /**< Local diagnostic code only; never expose to clients */
} esp_cockpit_refresh_fault_info_t;

/* ==========================================================================
 * 5. Resource Limits & Instance Configuration
 * ========================================================================== */

/**
 * @brief Hard resource limits (all fields must be positive integers; 0 is invalid).
 */
typedef struct {
    uint32_t max_http_connections;
    uint32_t max_websocket_connections;
    size_t   max_request_bytes;
    size_t   max_response_bytes;
    size_t   max_queued_parameter_bytes;
    size_t   max_id_bytes;
    size_t   max_string_bytes;
    size_t   max_raw_bytes;
    size_t   max_error_message_bytes;
    size_t   max_value_version_bytes;
    uint32_t max_struct_fields;
    uint32_t max_array_items;
    size_t   max_value_arena_bytes;
    uint32_t max_schema_page_items;
    uint32_t max_multi_path_items;
    uint32_t max_queued_requests;
    uint32_t max_queue_wait_ms;
    uint32_t max_subscriptions_per_connection;
    uint32_t max_subscriptions_per_instance;
    uint32_t max_subscription_paths;
    uint32_t max_updates_per_second_per_subscription;
    size_t   max_pending_notification_bytes_per_subscription;
    size_t   max_pending_notification_bytes_per_connection;
    size_t   max_pending_notification_bytes_per_instance;
    uint32_t max_operations;
    uint32_t operation_retention_ms;
    uint32_t max_operation_duration_ms;
    uint32_t max_concurrent_password_verifications;
    uint32_t max_queued_password_verifications;
    uint32_t max_login_attempts_per_minute;
    uint32_t login_failure_window_ms;
    uint32_t max_login_delay_ms;
    uint32_t max_sessions;
    uint32_t max_clusters;
    uint32_t max_attributes_per_cluster;
    uint32_t max_commands_per_cluster;
    uint32_t max_application_methods;
    uint32_t max_capabilities;
} esp_cockpit_limits_config_t;

/**
 * @brief Conservative baseline resource limits for development and unit testing.
 * @note Production deployments must override these values with board-verified limits from the Support Matrix.
 */
#define ESP_COCKPIT_LIMITS_MINIMAL_DEFAULT() { \
    .max_http_connections = 5, \
    .max_websocket_connections = 5, \
    .max_request_bytes = 8192, \
    .max_response_bytes = 16384, \
    .max_queued_parameter_bytes = 16384, \
    .max_id_bytes = 64, \
    .max_string_bytes = 4096, \
    .max_raw_bytes = 1024, \
    .max_error_message_bytes = 256, \
    .max_value_version_bytes = 64, \
    .max_struct_fields = 16, \
    .max_array_items = 32, \
    .max_value_arena_bytes = 16384, \
    .max_schema_page_items = 32, \
    .max_multi_path_items = 16, \
    .max_queued_requests = 16, \
    .max_queue_wait_ms = 5000, \
    .max_subscriptions_per_connection = 8, \
    .max_subscriptions_per_instance = 32, \
    .max_subscription_paths = 32, \
    .max_updates_per_second_per_subscription = 10, \
    .max_pending_notification_bytes_per_subscription = 4096, \
    .max_pending_notification_bytes_per_connection = 16384, \
    .max_pending_notification_bytes_per_instance = 65536, \
    .max_operations = 16, \
    .operation_retention_ms = 300000, \
    .max_operation_duration_ms = 600000, \
    .max_concurrent_password_verifications = 2, \
    .max_queued_password_verifications = 4, \
    .max_login_attempts_per_minute = 10, \
    .login_failure_window_ms = 60000, \
    .max_login_delay_ms = 5000, \
    .max_sessions = 8, \
    .max_clusters = 32, \
    .max_attributes_per_cluster = 64, \
    .max_commands_per_cluster = 32, \
    .max_application_methods = 32, \
    .max_capabilities = 32, \
}

/**
 * @brief Managed Wi-Fi mode configuration (must not contain plaintext STA credentials).
 */
typedef struct {
    const char *softap_ssid_prefix;     /**< Provisioning SoftAP SSID prefix */
    const char *softap_password;        /**< Per-device high-entropy SoftAP password (required, non-empty) */
    uint32_t portal_timeout_ms;         /**< Overall provisioning portal timeout */
    uint32_t online_grace_window_ms;    /**< Grace window before closing SoftAP after STA reaches ONLINE */
} esp_cockpit_managed_wifi_config_t;

/**
 * @brief External network mode configuration.
 */
typedef struct {
    const char *bind_if_key;            /**< Optional: explicit esp_netif key for single-interface binding (resolved internally via esp_netif_get_netif_impl_name() into httpd_config_t.if_name); NULL binds all interfaces */
} esp_cockpit_external_network_config_t;

/**
 * @brief HTTPS / WSS server and keepalive configuration.
 */
typedef struct {
    uint16_t https_port;                /**< Management HTTPS/WSS listening port (default: 443) */
    uint32_t ws_ping_interval_ms;       /**< WebSocket server Ping interval (does not renew admin session) */
    uint32_t ws_pong_timeout_ms;        /**< WebSocket Pong timeout before reclaiming dead connection */
} esp_cockpit_http_config_t;

/**
 * @brief Device identity and inbound TLS initial configuration.
 * @note Rotated certificates stored in protected NVS take precedence over initial configuration.
 */
typedef struct {
    const char *device_hostname;        /**< Stable hostname (e.g., "esp-<factory-id>.local"), must match cert SAN */
    const uint8_t *initial_cert_pem;    /**< Factory/initial certificate chain in PEM format (NUL-terminated); must be NULL (len 0) if initial_key_pem is NULL */
    size_t initial_cert_pem_len;        /**< Certificate byte length including trailing NUL (0 if initial_cert_pem is NULL) */
    const uint8_t *initial_key_pem;     /**< Initial private key in PEM; if both initial_cert_pem and initial_key_pem are NULL and no rotated key exists in protected NVS, start() succeeds with regular HTTPS locked until recovery imports a valid cert */
    size_t initial_key_pem_len;         /**< Private key byte length including trailing NUL (0 if initial_key_pem is NULL) */
    const uint8_t *ca_bundle_pem;       /**< Vendor trust-anchor Root CA PEM bundle (NUL-terminated; supports concatenated multi-root PEMs) */
    size_t ca_bundle_pem_len;           /**< CA bundle byte length including trailing NUL (required when cert management or recovery is enabled) */
    const char *storage_partition;      /**< Optional: Encrypted NVS partition label; NULL uses default "nvs" partition */
    const char *storage_namespace;      /**< Protected NVS namespace (non-empty, <= 15 bytes) for rotated certs, KDF credentials, and audit ring */
    uint32_t expiry_warning_days;       /**< Days before not_after_unix to assert expiryWarning (default: 30; 0 disables) */
} esp_cockpit_tls_config_t;

/**
 * @brief Frontend static asset loading and integrity verification configuration.
 */
typedef struct {
    const uint8_t *app_embedded_gz;     /**< Optional: app-embedded single-page gzip asset (overrides build-time embedded asset; borrowed read-only/XIP memory, must remain valid until esp_cockpit_del() returns) */
    size_t app_embedded_gz_len;         /**< App-embedded asset byte length */
    const char *fs_bundle_path;         /**< Optional: Flash FS runtime bundle path (e.g., "/spiffs/webui.gz") */
    const uint8_t *bundle_pubkey_pem;   /**< Optional: product public key PEM (NIST P-256, NUL-terminated) to verify FEXTRA manifest signature */
    size_t bundle_pubkey_pem_len;       /**< Public key byte length including trailing NUL (0 if bundle_pubkey_pem is NULL) */
    size_t max_uncompressed_bytes;      /**< Hard decompression budget for Flash FS gzip bundle (default: 2097152) */
} esp_cockpit_frontend_config_t;

/**
 * @brief Root configuration structure for an ESP-Cockpit instance.
 * @note esp_cockpit_new() performs a deep copy of this struct and all pointed-to buffers/strings,
 *       except frontend.app_embedded_gz which is borrowed zero-copy (read-only/XIP) until esp_cockpit_del() returns.
 */
typedef struct {
    esp_cockpit_network_mode_t mode;
    union {
        esp_cockpit_managed_wifi_config_t managed_wifi;
        esp_cockpit_external_network_config_t external;
    } network;
    esp_cockpit_http_config_t http;
    esp_cockpit_tls_config_t tls;
    esp_cockpit_frontend_config_t frontend;
    esp_cockpit_limits_config_t limits;
} esp_cockpit_config_t;

/**
 * @brief Default configuration initializer (leaves mode UNSPECIFIED to force explicit selection).
 */
#define ESP_COCKPIT_CONFIG_DEFAULT() { \
    .mode = ESP_COCKPIT_NETWORK_MODE_UNSPECIFIED, \
    .network = { \
        .external = { \
            .bind_if_key = NULL, \
        }, \
    }, \
    .http = { \
        .https_port = 443, \
        .ws_ping_interval_ms = 15000, \
        .ws_pong_timeout_ms = 10000, \
    }, \
    .tls = { \
        .device_hostname = NULL, \
        .initial_cert_pem = NULL, \
        .initial_cert_pem_len = 0, \
        .initial_key_pem = NULL, \
        .initial_key_pem_len = 0, \
        .ca_bundle_pem = NULL, \
        .ca_bundle_pem_len = 0, \
        .storage_partition = NULL, \
        .storage_namespace = NULL, \
        .expiry_warning_days = 30, \
    }, \
    .frontend = { \
        .app_embedded_gz = NULL, \
        .app_embedded_gz_len = 0, \
        .fs_bundle_path = NULL, \
        .bundle_pubkey_pem = NULL, \
        .bundle_pubkey_pem_len = 0, \
        .max_uncompressed_bytes = 2097152, \
    }, \
    .limits = ESP_COCKPIT_LIMITS_MINIMAL_DEFAULT(), \
}

/* ==========================================================================
 * 6. Core Lifecycle, Attribute Notification & Operation APIs
 * ========================================================================== */

esp_err_t esp_cockpit_new(
    const esp_cockpit_config_t *config,
    const esp_cockpit_app_descriptor_t *app,
    esp_cockpit_handle_t *out_handle);

esp_err_t esp_cockpit_start(esp_cockpit_handle_t handle);

esp_err_t esp_cockpit_stop(esp_cockpit_handle_t handle);

esp_err_t esp_cockpit_del(esp_cockpit_handle_t handle);

/**
 * @brief Notify component that a subscribable attribute value has changed (non-blocking, task context only).
 */
esp_err_t esp_cockpit_attribute_changed(
    esp_cockpit_handle_t handle,
    const char *endpoint_id,
    size_t endpoint_id_len,
    const char *cluster_id,
    size_t cluster_id_len,
    const char *attribute_id,
    size_t attribute_id_len);

/**
 * @brief Allocate structured field slots from the component-owned callback arena (read_fn/invoke_fn only).
 * @note Returned memory is zero-initialized and automatically reclaimed after the callback and serialization finish.
 *       Returns NULL if arena is NULL, count == 0, or max_value_arena_bytes is exhausted.
 */
esp_cockpit_struct_field_value_t *esp_cockpit_arena_alloc_fields(
    esp_cockpit_value_arena_t *arena,
    size_t count);

/**
 * @brief Allocate array element slots from the component-owned callback arena (read_fn/invoke_fn only).
 */
esp_cockpit_value_t *esp_cockpit_arena_alloc_items(
    esp_cockpit_value_arena_t *arena,
    size_t count);

/**
 * @brief Allocate raw byte storage from the component-owned callback arena (read_fn/invoke_fn only).
 */
uint8_t *esp_cockpit_arena_alloc_bytes(
    esp_cockpit_value_arena_t *arena,
    size_t len);

/**
 * @brief Allocate a NUL-terminated UTF-8 string buffer of length len + 1 from the callback arena.
 */
char *esp_cockpit_arena_alloc_string(
    esp_cockpit_value_arena_t *arena,
    size_t len);

esp_err_t esp_cockpit_operation_begin(
    esp_cockpit_handle_t handle,
    esp_cockpit_operation_handle_t *out_operation);

/**
 * @brief Release an operation slot reserved via esp_cockpit_operation_begin() if invoke_fn fails
 *        before returning ESP_COCKPIT_CALLBACK_ACCEPTED.
 */
esp_err_t esp_cockpit_operation_abort(esp_cockpit_operation_handle_t operation);

esp_err_t esp_cockpit_operation_set_progress(
    esp_cockpit_operation_handle_t operation,
    uint32_t completed,
    uint32_t total);

esp_err_t esp_cockpit_operation_complete(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_value_t *result);

/**
 * @brief Mark an async operation as failed.
 * @note On input, only error->code and error->message are read and deep-copied;
 *       error->message_buffer and error->message_capacity are ignored.
 */
esp_err_t esp_cockpit_operation_fail(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_callback_error_t *error);

/* ==========================================================================
 * 7. High-Level Events & Network State Control APIs
 * ========================================================================== */

typedef enum {
    ESP_COCKPIT_EVENT_STATE_CHANGED = 0,        /**< Lifecycle controller state transitioned */
    ESP_COCKPIT_EVENT_INIT_WINDOW_OPENED,       /**< 10-minute physical admin initialization window opened */
    ESP_COCKPIT_EVENT_INIT_WINDOW_CLOSED,       /**< Admin initialization window closed (completed or timed out) */
    ESP_COCKPIT_EVENT_RECOVERY_WINDOW_OPENED,   /**< Restricted local identity recovery window opened */
    ESP_COCKPIT_EVENT_RECOVERY_WINDOW_CLOSED,   /**< Restricted local identity recovery window closed */
    ESP_COCKPIT_EVENT_REFRESH_FAULT,            /**< Internal subscription refresh fault occurred */
    ESP_COCKPIT_EVENT_ADMIN_INITIALIZED,        /**< First local administrator credential created */
    ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED,  /**< Local user data and admin credentials wiped */
    ESP_COCKPIT_EVENT_CERT_EXPIRED,             /**< Active certificate expired under trusted UTC; regular HTTPS locked */
} esp_cockpit_event_id_t;

typedef struct {
    esp_cockpit_event_id_t event_id;
    union {
        struct {
            esp_cockpit_state_t old_state;
            esp_cockpit_state_t new_state;
            esp_err_t last_error;
        } state_changed;
        struct {
            bool completed;                     /**< true if initialized successfully; false if timed out */
        } init_window_closed;
        esp_cockpit_refresh_fault_info_t refresh_fault;
    } data;
} esp_cockpit_event_data_t;

/**
 * @brief High-level event callback signature (must not block or recursively call stop/del).
 */
typedef void (*esp_cockpit_event_handler_t)(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *event,
    void *user_ctx);

esp_err_t esp_cockpit_register_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler,
    void *user_ctx);

esp_err_t esp_cockpit_unregister_event_handler(
    esp_cockpit_handle_t handle,
    esp_cockpit_event_handler_t handler);

/**
 * @brief Report external network serviceability in EXTERNAL mode (idempotent, async dispatch).
 * @note In multi-NIC setups, the app must report true only when the configured bind_if_key interface is ready.
 */
esp_err_t esp_cockpit_set_external_network_ready(
    esp_cockpit_handle_t handle,
    bool ready);

esp_err_t esp_cockpit_get_state(
    esp_cockpit_handle_t handle,
    esp_cockpit_state_t *out_state);

/**
 * @brief Query subscription refresh internal fault status (persists across stop() until next successful start()).
 */
esp_err_t esp_cockpit_get_refresh_fault(
    esp_cockpit_handle_t handle,
    esp_cockpit_refresh_fault_info_t *out_fault);

/**
 * @brief Current security, identity, and physical window status snapshot.
 */
typedef struct {
    bool admin_initialized;       /**< True if local administrator credential has been initialized */
    bool init_window_open;        /**< True if 10-minute physical initialization window is currently open */
    bool recovery_window_open;    /**< True if restricted local identity recovery window is currently open */
    bool https_locked;            /**< True if regular HTTPS/WSS is locked (unusable identity or expired cert under trusted UTC) */
    bool identity_usable;         /**< True if a valid device certificate and matching private key are loaded */
} esp_cockpit_security_status_t;

/**
 * @brief Query current security and window status (persisted flags survive reboots; safe for button UX decisions).
 */
esp_err_t esp_cockpit_get_security_status(
    esp_cockpit_handle_t handle,
    esp_cockpit_security_status_t *out_status);

/* ==========================================================================
 * 8. Physical Security Windows & Factory Reset APIs
 * ========================================================================== */

/**
 * @brief Open 10-minute physical administrator initialization window (no separate claim code).
 */
esp_err_t esp_cockpit_open_init_window(esp_cockpit_handle_t handle);

typedef struct {
    const char *recovery_ap_ssid;       /**< Isolated recovery SoftAP SSID */
    const char *recovery_ap_password;   /**< Per-device high-entropy SoftAP password (required, non-empty; provisioned by product app) */
    uint32_t window_duration_ms;        /**< Maximum recovery window duration */
} esp_cockpit_recovery_window_config_t;

/**
 * @brief Open restricted local identity recovery channel when old HTTPS private key/cert is missing or unusable.
 * @note Callable from READY (including HTTPS-locked/cert-expired states) or WAITING_FOR_NETWORK.
 *       Transitions to PROVISIONING, stops regular HTTPS/WSS listeners across all interfaces, and reuses the
 *       single active web-service quota slot for the port-80 recovery server. The port-80 recovery esp_http_server
 *       must bind httpd_config_t.if_name strictly to the isolated "esp_cockpit_rec_ap" SoftAP interface (never
 *       0.0.0.0) and enforce Host: 192.168.4.1 so Ethernet and other interfaces cannot reach recovery endpoints.
 *       Upon closing (success, timeout, or cancel), destroys the recovery SoftAP/server and returns to
 *       WAITING_FOR_NETWORK to re-evaluate network readiness and identity status. Exposes only local CSR export
 *       and certificate import endpoints; never exposes RPC or collects remote recovery codes. The application must
 *       supply the per-device high-entropy recovery_ap_password (e.g., from protected factory NVS or displayed on
 *       device screen/LEDs) so the user can join the SoftAP and exchange CSR/cert with the vendor recovery portal.
 *       Wi-Fi driver ownership: if the Wi-Fi driver is not yet initialized (e.g., Ethernet-only Config-B), the
 *       component calls esp_wifi_init() internally and calls esp_wifi_deinit() only for the part it initialized
 *       upon closing. In EXTERNAL Wi-Fi mode, the application must stop its own STA/AP activity and destroy its
 *       WIFI_IF_AP netif (if any) before invoking this API without needing to deinit the driver; upon closing,
 *       the component leaves the pre-existing Wi-Fi driver in the stopped state for the app to resume.
 *       Returns ESP_ERR_NOT_SUPPORTED if SoftAP recovery capability is not compiled in.
 */
esp_err_t esp_cockpit_open_identity_recovery_window(
    esp_cockpit_handle_t handle,
    const esp_cockpit_recovery_window_config_t *config);

/**
 * @brief Wipe component-managed admin credentials, active sessions, audit logs, unconsumed pending CSR key, and managed Wi-Fi credentials.
 * @note Callable in any non-STOPPING state (returns ESP_ERR_INVALID_STATE in STOPPING or if maintenance_lock is busy).
 *       Acquires and releases maintenance_lock internally, revokes all active sessions and disconnects associated
 *       WSS connections with Close Code 4401, preserves active factory/rotated device certificate, active private key,
 *       and stable device_hostname (while clearing any unconsumed pending CSR private key), and does not touch host
 *       application business data (the app handles its own data cleanup upon receiving
 *       ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED).
 */
esp_err_t esp_cockpit_factory_reset(esp_cockpit_handle_t handle);

/* ==========================================================================
 * 9. Device Certificate Rotation & Trusted Time APIs
 * ========================================================================== */

typedef struct {
    char subject_cn[65];                /**< Leaf Common Name (RFC 5280 ub-common-name=64 chars + trailing NUL) */
    char san_dns[128];
    int64_t not_before_unix;            /**< Certificate validity start (UTC seconds) */
    int64_t not_after_unix;             /**< Certificate validity end (UTC seconds) */
    bool time_trusted;                  /**< True if system UTC clock is currently trusted */
    bool is_expired;                    /**< True if expired under trusted UTC time */
    bool expiry_warning;                /**< True if trusted UTC time is within expiry_warning_days of not_after_unix */
    bool has_pending_csr;               /**< True if a newly generated private key awaits certificate import */
} esp_cockpit_cert_info_t;

/**
 * @brief Generate a new device-local ECDSA NIST P-256 (secp256r1 / prime256v1) private key and SHA-256 PKCS#10 CSR.
 * @note Internally acquires and releases maintenance_lock (returns ESP_ERR_INVALID_STATE if busy) to serialize
 *       NVS pending_key updates against import_certificate() and factory_reset(). Private key is never exported.
 *       Persists the unconsumed pending private key in Encrypted NVS (tls.storage_partition / tls.storage_namespace)
 *       so it survives reboots and recovery window restarts. Repeated calls overwrite the unconsumed pending key
 *       without affecting the active certificate or key.
 */
esp_err_t esp_cockpit_generate_csr(
    esp_cockpit_handle_t handle,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len);

/**
 * @brief Validate and atomically switch to a newly signed device certificate chain.
 * @note Callable in CREATED, WAITING_FOR_NETWORK, READY, PROVISIONING (recovery window), or STOPPED states.
 *       Returns ESP_ERR_NOT_SUPPORTED if CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT is disabled.
 *       Internally acquires and releases maintenance_lock (returns ESP_ERR_INVALID_STATE if busy or state invalid).
 *       cert_pem must be a NUL-terminated PEM chain and cert_pem_len must include the trailing NUL byte.
 *       Requires an unconsumed pending_key in Encrypted NVS (returns ESP_ERR_NOT_FOUND, mapped to -32013 / HTTP 422
 *       no_pending_csr, when absent). Validates chain against tls.ca_bundle_pem, SAN, ServerAuth EKU, pending
 *       public key match, and not_after > not_before (skips wall-clock comparison when trusted_utc == false; does
 *       not hard-reject leaf certificates by a fixed max lifetime -- browsers enforce an 825-day hard cap for
 *       user-installed private roots while <= 398 days is the recommended vendor policy). Validation failures return
 *       ESP_ERR_INVALID_ARG (mapped to -32012 / HTTP 422 cert_validation_failed). Atomically promotes the pending
 *       key + new cert to active and clears the pending key. In READY state, briefly reloads the HTTPS/WSS
 *       listener immediately after commit (and RPC response flush) so the new cert takes effect immediately while
 *       preserving active RAM admin sessions.
 */
esp_err_t esp_cockpit_import_certificate(
    esp_cockpit_handle_t handle,
    const uint8_t *cert_pem,
    size_t cert_pem_len);

esp_err_t esp_cockpit_get_certificate_info(
    esp_cockpit_handle_t handle,
    esp_cockpit_cert_info_t *out_info);

/**
 * @brief Inform component whether system UTC clock is synchronized from a trusted time source.
 */
esp_err_t esp_cockpit_set_time_trusted(
    esp_cockpit_handle_t handle,
    bool trusted_utc);

/* ==========================================================================
 * 10. Local Security Audit & Device Maintenance Lock APIs
 * ========================================================================== */

typedef enum {
    ESP_COCKPIT_AUDIT_INIT = 1,
    ESP_COCKPIT_AUDIT_LOGIN_SUCCESS,
    ESP_COCKPIT_AUDIT_LOGIN_FAILURE,
    ESP_COCKPIT_AUDIT_LOGOUT,
    ESP_COCKPIT_AUDIT_PASSWORD_CHANGED,
    ESP_COCKPIT_AUDIT_SESSION_REVOKED,
    ESP_COCKPIT_AUDIT_CERT_ROTATED,
    ESP_COCKPIT_AUDIT_RECOVERY_WINDOW,
    ESP_COCKPIT_AUDIT_FACTORY_RESET,
} esp_cockpit_audit_event_type_t;

/**
 * @brief Single security audit record (never stores credentials, tokens, or client IP addresses).
 */
typedef struct {
    uint64_t record_seq;                        /**< Monotonically increasing sequence number */
    uint32_t boot_id;                           /**< Device boot counter */
    uint64_t uptime_ms;                         /**< Monotonic uptime in milliseconds */
    int64_t  utc_timestamp;                     /**< UTC seconds (valid only when time_valid is true) */
    bool     time_valid;                        /**< True if system UTC clock was trusted at event time */
    bool     authenticated_admin;               /**< True for admin actions; false for unauthenticated attempts */
    esp_cockpit_audit_event_type_t event_type;
    uint32_t aggregated_count;                  /**< Coalesced count for high-frequency repeated events (default: 1) */
} esp_cockpit_audit_entry_t;

/**
 * @brief Read persisted security audit entries in ascending record_seq order (record_seq >= start_seq;
 *        start_seq == 0 starts from the oldest retained entry).
 */
esp_err_t esp_cockpit_audit_read(
    esp_cockpit_handle_t handle,
    uint64_t start_seq,
    esp_cockpit_audit_entry_t *out_entries,
    size_t max_entries,
    size_t *out_count,
    uint64_t *out_dropped);

/**
 * @brief Acquire device-wide maintenance mutex (shared with OTA, cert rotation, and factory reset; fails immediately with ESP_ERR_INVALID_STATE if busy).
 */
esp_err_t esp_cockpit_maintenance_lock_acquire(esp_cockpit_handle_t handle);

/**
 * @brief Release device-wide maintenance mutex.
 */
esp_err_t esp_cockpit_maintenance_lock_release(esp_cockpit_handle_t handle);

/* ==========================================================================
 * 11. Flash FS Frontend Bundle Atomic Install APIs
 * ========================================================================== */

typedef struct esp_cockpit_frontend_installer *esp_cockpit_frontend_installer_handle_t;

/**
 * @brief Begin atomic streaming install of a signed FEXTRA gzip WebUI bundle to fs_bundle_path.
 * @note Internally acquires maintenance_lock, stages to a temp file, and fails with
 *       ESP_ERR_INVALID_STATE if maintenance_lock is busy or fs_bundle_path is not configured.
 */
esp_err_t esp_cockpit_frontend_install_begin(
    esp_cockpit_handle_t handle,
    size_t expected_gz_bytes,
    esp_cockpit_frontend_installer_handle_t *out_installer);

esp_err_t esp_cockpit_frontend_install_write(
    esp_cockpit_frontend_installer_handle_t installer,
    const uint8_t *data,
    size_t len);

/**
 * @brief Verify FEXTRA ECDSA-SHA256 signature, anti-rollback bundle_version, Zip-Bomb budget, CRC32/SHA-256,
 *        and atomically rename into place.
 * @note Rejects candidate bundles whose bundle_version is lower than the currently installed valid Flash bundle
 *       (or the firmware-embedded bundle) with ESP_ERR_INVALID_VERSION; equal bundle_version is allowed for
 *       reinstallation, and rolling back requires re-signing with a higher bundle_version. Always releases
 *       maintenance_lock and removes the staging file on error; installer handle is consumed.
 */
esp_err_t esp_cockpit_frontend_install_commit(
    esp_cockpit_frontend_installer_handle_t installer);

/**
 * @brief Abort an in-progress bundle install, delete the staging temp file, and release maintenance_lock.
 */
esp_err_t esp_cockpit_frontend_install_abort(
    esp_cockpit_frontend_installer_handle_t installer);

#ifdef __cplusplus
}
#endif
