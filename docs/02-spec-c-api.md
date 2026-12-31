# ESP-Cockpit 嵌入式 C 集成与生命周期规范

> **文档状态**：**冻结规范（v1.0 / 组件 v1.1.0 正式基准）**（适用于 C API 主版本 `ESP_COCKPIT_API_MAJOR = 1`，多端点双键寻址、11 类型数据模型与 34 个公共 API 已完成实机闭环并正式冻结）。
>
> **文档定位**：本文档是 ESP-Cockpit 固件侧 C/ESP-IDF 集成的**唯一权威参考**，合并了原分散在《最小互操作基线》《公共 C API 补充规范》与《网络生命周期设计补充》中的所有公共头文件声明、内存所有权规则、实例生命周期状态机、线程上下文与物理安全窗口行为。
>
> * 治理规则与架构决策：[00-architecture-and-governance.md](./00-architecture-and-governance.md)
> * 首版产品范围与安全边界：[01-prd-v1-scope.md](./01-prd-v1-scope.md)
> * 线协议与错误码契约：[03-spec-wire-protocol.md](./03-spec-wire-protocol.md)
> * 实测资源阈值与支持矩阵：[06-qa-and-support-matrix.md](./06-qa-and-support-matrix.md)

## 1. 公共 C 头文件完整声明（`esp_cockpit.h`）

本节定义组件对外暴露的完整 `esp_cockpit.h` 源码级契约。在 `ESP_COCKPIT_API_MAJOR = 1` 内保持源码兼容，不承诺跨 ESP-IDF 版本、工具链或构建配置的预编译二进制 ABI 兼容。

```c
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
```

## 2. 全局前置条件、进程配额与内存所有权

### 2.1 全局基础设施前置条件

1. **宿主应用准备全局设施**：调用 `esp_cockpit_start()` 前，宿主应用启动层必须已初始化安全加密 NVS（生产部署须启用 `CONFIG_NVS_ENCRYPTION` 并通过 `nvs_flash_secure_init()` 或在指定 `tls.storage_partition != NULL` 时通过 `nvs_flash_secure_init_partition()` 初始化，确保 `tls.storage_namespace` 中的轮换私钥、待轮换私钥与 KDF 凭据加密落盘）、`esp_netif_init()` 及默认事件循环 `esp_event_loop_create_default()`。
2. **禁止销毁共享设施**：组件仅向默认事件循环注册并按实例精确注销自身拥有的 `esp_event_handler_instance_t`，在 `stop()` 或 `del()` 时绝不销毁共享的默认事件循环、NVS 分区或外部网络接口（`esp_netif`）。
3. **外部网络模式与恢复 SoftAP 所有权契约**：
   * 在常规运行下，当 `mode == ESP_COCKPIT_NETWORK_MODE_EXTERNAL` 时，组件绝不调用 `esp_wifi_*` 控制接口或修改接口 IP/DNS 配置；v1.0 仅支持通过 `bind_if_key`（内部经 `esp_netif_get_netif_impl_name()` 映射为 `httpd_config_t.if_name`）绑定单一网络接口，或设为 `NULL` 监听全部接口（不支持按 IP 地址绑定）；多网卡场景下应用仅在 `bind_if_key` 指定接口就绪后调用 `esp_cockpit_set_external_network_ready(handle, true)`。
   * 当编译启用 `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP=y` 且触发 `esp_cockpit_open_identity_recovery_window()` 时，组件将临时创建独立的隔离 SoftAP `esp_netif`（绑定专属接口键 `"esp_cockpit_rec_ap"` 与隔离网段 `192.168.4.1/24`）并在窗口关闭时精确销毁该 `esp_netif` 与停止 AP；端口 80 恢复 `esp_http_server` **必须**经 `esp_netif_get_netif_impl_name()` 将 `httpd_config_t.if_name` 显式绑定至 `"esp_cockpit_rec_ap"`（严禁监听 `0.0.0.0`）并强制校验 `Host: 192.168.4.1`，确保 Ethernet 等其他网卡不可达。若进入恢复窗口时 Wi-Fi 驱动尚未初始化（如纯 Ethernet 配置 `Config-B`），组件将自行调用 `esp_wifi_init()`，并在窗口关闭后仅对自身初始化过的部分执行 `esp_wifi_deinit()`；若宿主应用在 `EXTERNAL` 模式下自身使用板载 Wi-Fi，应用在调用 `open_identity_recovery_window()` 前**必须先停止自身 STA/AP 连接活动并销毁自身的 `WIFI_IF_AP` netif（若存在）**（无需反初始化 Wi-Fi 驱动），窗口关闭销毁恢复 AP 后组件将保留既有 Wi-Fi 驱动处于已停止状态，待应用收到 `ESP_COCKPIT_EVENT_RECOVERY_WINDOW_CLOSED` 后自行恢复自身 Wi-Fi 调度；若固件未编译 SoftAP 恢复能力，该调用返回 `ESP_ERR_NOT_SUPPORTED`。
4. **初始设备证书与私钥规则**：`esp_cockpit_tls_config_t.initial_cert_pem` 与 `initial_key_pem` 必须**成对提供或成对置 `NULL`**：
   * 两者同时非 `NULL`：均须 NUL 结尾且 `*_len >= 2`；作为出厂回退身份（受保护 NVS 命名空间中若已存在轮换后的有效证书/私钥，优先加载 NVS）。
   * 两者同时为 `NULL` 且 `*_len == 0`：合法配置。若受保护 NVS 中已存在轮换身份则正常启动；若首次出厂、私钥丢失或恢复后 NVS 中无可用身份，`esp_cockpit_start()` **仍允许成功启动**，但实例保持常规 HTTPS 锁定状态（`identity_usable = false`, `https_locked = true`），不启动 `httpd_ssl` 且不占用活动 Web 服务配额槽位，仅记录宿主 `network_ready` 状态以便随时经物理按键调用 `esp_cockpit_open_identity_recovery_window()` 生成本地私钥并导入新证书后自动转入 `STARTING_WEB -> READY`。
   * 单侧为 `NULL` 或非 `NULL` 时长度/NUL 结尾不合法（或 `NULL` 时 `*_len != 0`）：`esp_cockpit_new()` 返回 `ESP_ERR_INVALID_ARG`。
5. **安全审计日志 NVS 持久化与防磨损策略**：启用 `CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT` 时，审计环形缓冲区复用 `tls.storage_namespace` 的 Encrypted NVS 存储（默认容量 `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY = 64` 条，通过原子双槽或定长槽位元数据提交保证掉电一致性）。高危状态变更事件（`init`、`password_changed`、`cert_rotated`、`recovery_window`、`factory_reset`）立即提交 `nvs_commit()`；连续 `login_failure` 事件首次立即落盘，后续在 60 秒聚合窗口内于 RAM 累加 `aggregated_count`，窗口到期、发生其他审计事件或 `esp_cockpit_stop()` 时合并写回，避免暴力破解触发 Flash 磨损。

### 2.2 进程级资源配额（原子保留与回滚）

| 资源项 | 进程级上限（首版） | 保留与释放时机 | 冲突行为 |
| :--- | :--- | :--- | :--- |
| **托管 Wi-Fi 模式实例** (`MANAGED_WIFI`) | **1 个** | `esp_cockpit_new()` 时原子检查并保留；仅当 `esp_cockpit_del()` 成功后释放（`stop()` 不释放） | 第二个托管实例创建直接返回 `ESP_ERR_INVALID_STATE` |
| **活动 Web 服务监听实例** (`STARTING_WEB` / `READY` / 恢复 `PROVISIONING`) | **1 个** | 状态机进入 `STARTING_WEB` 或本地身份恢复窗口（`PROVISIONING`）时原子申请；进入 `STOPPED`、`ERROR` 或退出恢复窗口时释放；从 `READY` 进入恢复窗口时先停止所有网卡上的常规 HTTPS/WSS 监听，端口 80 恢复服务复用该唯一配额槽位 | 另一实例尝试启动服务时状态转入 `ERROR` 并派发事件；端口被外部服务占用时传播 `httpd` 绑定失败并回滚配额 |
| **设备级维护互斥锁**（`maintenance_lock`） | **1 个** | `esp_cockpit_maintenance_lock_acquire()` 显式获取，或由 `generate_csr()`（及 `POST /recovery/csr`）/ `import_certificate()` / `factory_reset()` / `esp_cockpit_frontend_install_*()` 在执行期间内部自动获取并释放 | 任一路径占用期间，其他并发维护请求立即失败并返回 `ESP_ERR_INVALID_STATE` / `-32006` (`busy`)，防止并发 NVS/Flash 写入冲突 |

### 2.3 内存所有权与指针生命周期矩阵

| 数据对象 / 参数 | 所有权归属 | 生命周期与不可变性要求 | 允许调用上下文 |
| :--- | :--- | :--- | :--- |
| `esp_cockpit_config_t` 及所有嵌套字符串/证书缓冲指针（不含 `frontend.app_embedded_gz`） | **组件深拷贝** | `esp_cockpit_new()` 返回前完成深拷贝，调用返回后应用可立即释放原始内存 | 仅任务上下文（禁止 ISR） |
| `esp_cockpit_frontend_config_t.app_embedded_gz` | **应用借用（只读/XIP 零拷贝）** | 组件不深拷贝；应用必须保证其在 `esp_cockpit_del()` 成功返回前保持有效且只读不可变 | 仅任务上下文（禁止 ISR） |
| `esp_cockpit_app_descriptor_t` 及其所有子数组、字符串与 `user_ctx` | **应用借用** | 组件不深拷贝；应用必须保证其在 `esp_cockpit_del()` 成功返回前保持有效且只读不可变 | 仅任务上下文 |
| `esp_cockpit_read_fn` 的 `out->string_buffer` / `out->raw_buffer` 与 `esp_cockpit_invoke_fn` 的 `out_result->string_buffer` / `out_result->raw_buffer` | **组件分配** | 仅在本次回调及随后的响应序列化期间有效；期望类型为 `STRING` 时组件预分配 `string_capacity`（预留末尾 `'\0'`，须以 `'\0'` 结尾且 `length` 不含 `'\0'`）；期望类型为 `RAW` 时组件预分配 `raw_capacity`（至少 `limits.max_raw_bytes`）；非对应类型传 `NULL` | 组件单工作线程上下文 |
| `out->arena` / `out_result->arena`（`esp_cockpit_arena_alloc_*()` 分配内存） | **组件线性 Arena 拥有** | 仅在 `read_fn` / `invoke_fn` 回调执行及紧随其后的响应序列化期间有效，组件在回调完成序列化后自动 `arena_reset()` 整块回收（宿主严禁 `free()` 或跨回调保存指针）；嵌套 `STRUCT`/`ARRAY` 内部字符串与短二进制亦通过 `arena_alloc_string` / `arena_alloc_bytes` 分配 | 组件单工作线程上下文 |
| `out->version`（`read`/`write`）与 `error->message` | **组件预分配缓冲 / 可选应用字面量** | 组件在单工作线程中为 `out->version_buffer`（`version_capacity >= limits.max_value_version_bytes + 1`）与 `error->message_buffer`（`message_capacity >= limits.max_error_message_bytes + 1`）预分配可写临时缓冲，彻底消除回调栈局部变量悬空风险；应用可将 `text.data` 指向组件提供的对应 `*_buffer` 或静态只读字面量，**严禁**指向回调栈局部数组，且组件在下次回调执行前完成内部深拷贝 | 组件单工作线程上下文 |
| `esp_cockpit_operation_handle_t` 值句柄 | **组件槽位 + 代际校验** | 值拷贝结构包含 `instance`、`slot` 与非零 `generation`；若操作因 `max_operation_duration_ms` 超时或 `stop()`/`start()` 被回收，滞后调用 `operation_set_progress()` / `complete()` / `fail()` / `abort()` 会因代际不匹配安全返回 `ESP_ERR_INVALID_STATE`（无 ABA/UAF 风险）。调用 `esp_cockpit_del()` 前应用须先同步停止/回收持有句柄的后台任务 | 仅任务上下文（禁止 ISR） |
| `esp_cockpit_write_fn` / `invoke_fn` 的输入 `value` / `arguments` | **组件拥有** | 仅在本次回调执行期间有效；应用若需异步保留必须自行深拷贝 | 组件单工作线程上下文 |
| `esp_cockpit_operation_complete()` / `operation_fail()` 的 `result` / `error` 参数 | **组件深拷贝** | 函数返回前完成同步深拷贝，调用方在返回后可立即释放或传入栈上临时变量 | 仅任务上下文（禁止 ISR） |
| `esp_cockpit_attribute_changed()` 的路径标识指针 | **应用借用** | 仅在函数调用期间读取；组件返回后不再引用，支持应用传入栈上临时变量 | 仅任务上下文（禁止 ISR） |
| `esp_cockpit_event_handler_t` 的 `event` 指针 | **组件拥有** | 仅在回调执行期间有效，严禁保存指针供异步访问 | 组件生命周期控制任务 |

### 2.4 规范化标识符词法、`config` 与 `app_descriptor` 静态不变量

`esp_cockpit_new()` 在实例创建阶段原子完成以下全部静态校验（任一项失败返回 `ESP_ERR_INVALID_ARG`），运行期 `app_descriptor` 保持只读冻结：

* **标识符词法规则**（除特别说明外均要求长度 `1..limits.max_id_bytes` 且非空）：
  * `namespace_id`：至少 3 段点分小写 ASCII 反向域名，每段匹配 `^[a-z][a-z0-9_-]*$`（兼容 `"com.example.esp_cockpit_demo"`），禁止以保留前缀 `esp_cockpit`（精确匹配或其后紧跟 `.`、`/`、`_`、`-`）开头。
  * `endpoint_id` 与 `cluster_id`：各自非空、长度 `1..limits.max_id_bytes`，仅含 `[a-z0-9_-]`（**严禁包含 `'/'`**），均禁止以保留前缀 `esp_cockpit`（精确匹配或其后紧跟 `.`、`/`、`_`、`-`）开头；`(endpoint_id, cluster_id)` 二元组在 `app_descriptor->clusters[]` 中必须全局唯一。
  * `endpoint_label` 与 `cluster_label`：可选 UTF-8 展示名；非 `NULL` 时须非空且字节长 `<= limits.max_string_bytes`。**同一 `endpoint_id` 下多个 Cluster 若均填写了非 `NULL` `endpoint_label`，必须逐字节完全一致（`strcmp == 0`）**，否则返回 `ESP_ERR_INVALID_ARG`；若仅部分 Cluster 填写了 `endpoint_label`，`capabilities.get` 对该 `endpoint_id` 下的所有 Cluster 统一输出该 `endpointLabel`。
  * `attribute.id`、`command.id`、`argument.id`、`struct` 子字段 `id`、`bitmap` 位 `id`：非空，匹配 `^[a-zA-Z0-9_-]+$`。
  * `method.method`：非空，禁止以保留前缀 `esp_cockpit` 开头，必须以 `<namespace_id>.` 为前缀且后缀匹配 `^[a-zA-Z0-9_.-]+$`（不得以 `.` 开头/结尾或含连续 `..`）；`(method.endpoint_id, method.cluster_id)` 必须引用本 `app_descriptor` 中已注册的 Cluster。
  * `capabilities[]`：每项非空，禁止以保留前缀 `esp_cockpit` 开头，不得重复。
  * 同作用域内 `(endpoint_id, cluster_id)` 二元组、Cluster 内 Attribute ID、Cluster 内 Command ID、Command/Method 内 Argument ID、Struct 内子字段 ID、Bitmap 内位索引（严格升序）与位 ID、全局 Method 名、全局 Capability 名均不得重复。
* **网络、TLS 与恢复窗口参数边界**：
  * `tls.device_hostname`：非空，长度 `1..64` 字节（满足 RFC 5280 `ub-common-name` 与 `esp_cockpit_cert_info_t.subject_cn[65]`），仅允许 RFC 1123 域名字符 `[a-zA-Z0-9.-]`，首尾不得为 `.` 或 `-`，严禁 `,`、`=`、空白与控制字符（防止 X.509 RDN 注入）。
  * `http.https_port != 0`、`http.ws_ping_interval_ms > 0`、`http.ws_pong_timeout_ms > 0`、`frontend.max_uncompressed_bytes > 0`、`tls.storage_namespace` 非空且长度 `1..15` 字节。
  * 当 `CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT=y` 或 `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP=y` 时，`tls.ca_bundle_pem` 必须非 `NULL`、NUL 结尾且 `ca_bundle_pem_len >= 2`，同时 `limits.max_string_bytes >= 4096`、`limits.max_request_bytes >= 8192`。
  * `esp_cockpit_recovery_window_config_t`：`recovery_ap_ssid` 必须非 `NULL` 且长度 `1..32` 字节；`recovery_ap_password` 长度 `8..63` 字节可打印 ASCII（`0x20..0x7E`，符合 WPA2-PSK）；`window_duration_ms > 0`。
* **配置指针成对与 `limits` 约束**：
  * `frontend.app_embedded_gz` 与 `frontend.bundle_pubkey_pem`：`(ptr == NULL) != (len == 0)` 视为非法；非 `NULL` 的 `bundle_pubkey_pem` 须 `len >= 2` 且末尾为 `'\0'`。
  * `1 <= limits.max_concurrent_password_verifications <= 2`；`((uint64_t)limits.max_raw_bytes + 2u) / 3u * 4u <= (uint64_t)limits.max_string_bytes`（确保 Base64 编码不突破字符串上限）；在 `ESP_PLATFORM` 目标端构建下须满足 `(uint64_t)limits.max_http_connections + (uint64_t)limits.max_websocket_connections + 5 <= CONFIG_LWIP_MAX_SOCKETS`（预留 `2` 路连接缓冲与 `httpd` 内部 `3` 个 socket）。
* **描述符结构与回调完整性**：
  * `attribute_count > 0` 时 `cluster.read != NULL`；若存在任一含 `ESP_COCKPIT_ACCESS_WRITE` 权限的属性则 `cluster.write != NULL`；所有 `command` 与 `method` 的 `invoke != NULL`。
  * `attribute.access != 0` 且禁含未知高位 bit（`(access & ~(ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE)) == 0`）；`argument.access == 0`、`field.access == 0`、`element.access == 0`、`result.access == 0`；`attribute.required == true`、`element.required == true`、`result.required == true`；属性、参数、`struct` 子字段及 `array` 元素 `type` 均不得为 `ESP_COCKPIT_VALUE_NULL`（仅 `command`/`method` 的 `result.type` 允许 `ESP_COCKPIT_VALUE_NULL` 表示 Void 返回值）。
  * **数值范围、`step` 与 `precision`**：`has_minimum` / `has_maximum` 仅适用于 `INT32` / `DOUBLE` / `INT64` / `UINT64`（其他类型置 `true` 拒绝）；`DOUBLE` 任意启用侧须满足 `isfinite()`；双侧同时启用须满足 `min <= max`。`int32_step >= 0`（非 `INT32` 须为 `0`），若 `int32_step > 0 && has_minimum && has_maximum` 则要求 `((int64_t)int32_max - (int64_t)int32_min) % (int64_t)int32_step == 0`。`number_step >= 0.0 && isfinite(number_step)`（非 `DOUBLE` 须为 `0.0`）。`has_precision` 仅限 `DOUBLE`，为 `true` 时 `number_precision <= 6`。`int64_step >= 0`（非 `INT64` 须为 `0`），若 `int64_step > 0 && has_minimum && has_maximum` 则要求 `((uint64_t)int64_max - (uint64_t)int64_min) % (uint64_t)int64_step == 0u`（防有符号减法溢出 UB）。`uint64_step`（非 `UINT64` 须为 `0`），若 `uint64_step > 0 && has_minimum && has_maximum` 则要求 `(uint64_max - uint64_min) % uint64_step == 0u`。**运行期语义**：所有数值类型的 `step` 与 `DOUBLE` 的 `precision` 均为 **UI/控制提示**，组件不在运行期因未对齐步进返回 `-32602` 或 `-32000`（防止浮点误差与订阅误杀）。
  * **`STRING`、`ENUM` 与 `RAW`**：`max_bytes > 0` 仅限非枚举 `STRING` 或 `RAW` 类型；非枚举 `STRING` 须 `<= limits.max_string_bytes`，`RAW` 须 `<= limits.max_raw_bytes`。`enum_values` 仅用于 `STRING` 类型（`enum_values != NULL && enum_value_count == 0` 或 `enum_labels == NULL && enum_label_count != 0` 拒绝），各项非空唯一且字节长 `<= limits.max_string_bytes`，若 `enum_labels != NULL` 则计数须等于 `enum_value_count` 且各项非空。
  * **`BITMAP`**：`bitmap_width` 须在 `1..64`；`bitmap_valid_mask != 0` 且不得包含超出 `bitmap_width` 的高位 bit（`bitmap_width < 64` 时 `(mask >> bitmap_width) == 0`）；`bitmap_bits != NULL && bitmap_bit_count > 0`，`bit` 索引严格升序且 `< bitmap_width`，`id` 非空唯一，且全部声明 `bit` 组成的掩码须精确等于 `bitmap_valid_mask`。运行期严禁 `(val & ~bitmap_valid_mask) != 0`（入站返 `-32602`，出站返 `-32000`）。
  * **`STRUCT` 与 `ARRAY`（最大容器嵌套深度 `<= 2`）**：`STRUCT` 要求 `fields != NULL && 1 <= field_count <= limits.max_struct_fields`，子字段 `id` 合法唯一且 `access == 0`；`ARRAY` 要求 `element != NULL`、`1 <= max_items <= limits.max_array_items`、`min_items <= max_items`、`element->type != ESP_COCKPIT_VALUE_ARRAY`（**严禁 `array<array>` 二维嵌套**）。容器嵌套深度上限为 **`2`**：顶层 `STRUCT`（深度 1）可含标量、子 `STRUCT`（深度 2，仅含标量字段）或子 `ARRAY`（深度 2，元素仅可为标量）；顶层 `ARRAY`（深度 1）的元素仅可为标量或深度 2 的纯标量 `STRUCT`。
  * **`default` 默认值**：`has_default == true` 仅允许用于全部 9 种标量类型，且默认值须通过类型/范围/枚举/`valid_mask` 校验；**`STRUCT` 与 `ARRAY` 顶层禁止设置 `has_default == true`**（`STRUCT` 的标量子字段可各自声明 `default`）。
  * 各维度数量不得超过 `limits.max_clusters`、`max_attributes_per_cluster`、`max_commands_per_cluster`、`max_application_methods`、`max_capabilities`；且 `schema_version`、`limits.*` 与线上以 `integer` 编码的字段值不得超过 `INT32_MAX`（`2147483647`）。
* **回调参数、`Operation` 与事件处理器语义**：
  * `esp_cockpit_invoke_fn` 的 `arguments[]` 始终按描述符声明顺序传递，长度恒等于 `descriptor->argument_count`；未传入的可选参数 `present = false` 且 `value.type = ESP_COCKPIT_VALUE_NULL`。
  * `esp_cockpit_operation_begin()` 返回后槽位处于 `"queued"` 态；首次调用 `esp_cockpit_operation_set_progress()` 时转入 `"running"` 态（或直接调用 `complete()`/`fail()` 进入终态）。`operation_set_progress()` 要求 `completed <= INT32_MAX` 且 `total <= INT32_MAX`（否则返回 `ESP_ERR_INVALID_ARG`）；`total == 0` 表示不定进度且线协议**必须**输出 `progress: null`，`total > 0` 时要求 `completed <= total`（否则返回 `ESP_ERR_INVALID_ARG`）。`operation_complete(op, NULL)` 与传入 `ESP_COCKPIT_VALUE_NULL` 等价，用于 Void 结果。超时（`-32011`）进入 `"failed"` 终态后仍保留 `operation_retention_ms` 供轮询查询，到期后递增 `generation` 回收槽位。
  * `esp_cockpit_register_event_handler()` 支持多回调（默认上限 8 个）；重复注册同一 `handler` 函数指针返回 `ESP_ERR_INVALID_STATE`；`esp_cockpit_unregister_event_handler()` 按 `handler` 函数指针精确移除。

## 3. 生命周期状态机与物理安全窗口

### 3.1 实例主生命周期状态转换

```text
[esp_cockpit_new()] (静态校验并冻结 config 副本与 app_descriptor 引用)
        │
        ▼
  ┌───────────┐   esp_cockpit_del()
  │  CREATED  │──────────────────────────────► [实例销毁]
  └─────┬─────┘
        │ esp_cockpit_start()
        ▼
  ┌─────────────────────┐  EXTERNAL: ready==true   ┌──────────────┐
  │ WAITING_FOR_NETWORK │─────────────────────────►│ STARTING_WEB │
  └─────┬──────────▲────┘                          └───┬──────┬───┘
        │          │                                   │      │
        │          │ EXTERNAL: ready==false /          │      │ 端口冲突/配额占用
        │          │ 恢复窗口关闭（重新评估网络与身份） │      ▼
        │          │                                   │   ┌───────┐
        │          └───────────────────────────┐       │   │ ERROR │
        │ MANAGED_WIFI /                       │       │   └───┬───┘
        │ open_identity_recovery_window()      │       │       │
        ▼                                      │       ▼       │
  ┌──────────────┐   MANAGED_WIFI 配网完成     │   ┌───────┐   │
  │ PROVISIONING │─────────────────────────────┼──►│ READY │   │
  └──┬────────▲──┘                             │   └───┬─┬─┘   │
     │        │                                │       │ │     │
     │        └────────────────────────────────┼───────┘ │     │
     │         open_identity_recovery_window() │         │     │
     │         (含 HTTPS 锁定态；停 HTTPS 复用配额)      │     │
     └─────────────────────────────────────────┼─────────┴─────┘
                                               │ esp_cockpit_stop() (任意运行态均可触发)
                                               ▼
                                         ┌──────────┐
                                         │ STOPPING │ (拒绝新请求，取消排队项，等待当前活动回调完成)
                                         └────┬─────┘
                                              │ 资源释放完成
                                              ▼
                                         ┌─────────┐   esp_cockpit_start()
                                         │ STOPPED │───────────────────────► [重新进入 WAITING_FOR_NETWORK]
                                         └────┬────┘
                                              │ esp_cockpit_del()
                                              ▼
                                         [实例销毁]
```

**关键并发与重入约束**：

* **递归调用防护**：严禁在 `read`、`write`、`invoke` 或 `event_handler` 回调内部同步调用 `esp_cockpit_stop()` 或 `esp_cockpit_del()`；若在回调内调用 `stop()`，组件必须立即返回 `ESP_ERR_INVALID_STATE` 以防止工作线程自锁。
* **销毁前同步责任**：调用 `esp_cockpit_del()` 前，应用必须先使实例进入 `CREATED` 或 `STOPPED` 状态，同步停止/等待所有仍持有 `esp_cockpit_operation_handle_t` 的应用后台任务结束，并确保应用侧其他任务不再并发调用该句柄的任意 API。
* **恢复出厂前置与清理边界**：`esp_cockpit_factory_reset()` 允许在任意非 `STOPPING` 状态下调用（`STOPPING` 态或维护锁被占用时返回 `ESP_ERR_INVALID_STATE`）；执行期间内部获取并释放 `maintenance_lock`，撤销全部活动会话并以 Close Code `4401` 断开关联 WSS 连接；仅清除组件自身数据（含管理员凭据、活动会话、审计日志、托管 Wi-Fi 凭据与未消费的 `pending_key`，保留当前活动设备证书/私钥与 `device_hostname`），不直接擦除宿主应用业务数据（由应用响应 `ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED` 事件自行清理）。
* **公共 API 允许调用的生命周期状态矩阵（34 个公共 API）**：

| 公共 API | 允许状态 | 关键约束说明 |
| :--- | :--- | :--- |
| `esp_cockpit_new` | —（实例创建前） | 完成全量静态校验、`config` 深拷贝与 `MANAGED_WIFI` 配额保留 |
| `esp_cockpit_start` | `CREATED`、`STOPPED` | 启动内部任务与 NVS/证书加载（`ERROR` 态须先 `stop()`） |
| `esp_cockpit_stop` | 任意已存在实例状态（`CREATED`/`STOPPED` 幂等返回 `ESP_OK`） | 回调内（Context C/D）调用立即返回 `ESP_ERR_INVALID_STATE` |
| `esp_cockpit_del` | `CREATED`、`STOPPED` | 回调内或其他运行态返回 `ESP_ERR_INVALID_STATE` |
| `register_event_handler` / `unregister_event_handler` | 除 `STOPPING` 外任意状态 | 支持多回调（上限 8）；禁止重复注册同一函数指针 |
| `set_external_network_ready` | `CREATED`、`WAITING_FOR_NETWORK`、`STARTING_WEB`、`READY`、`PROVISIONING`、`ERROR`、`STOPPED` | 仅 `EXTERNAL` 模式有效；`identity_usable == false` 时仅更新缓存 `network_ready`，保持 `WAITING_FOR_NETWORK` 且不占 Web 配额 |
| `get_state` / `get_refresh_fault` / `get_security_status` | 任意已存在实例状态 | 无副作用只读快照 |
| `get_certificate_info` / `set_time_trusted` | 除 `STOPPING` 外任意状态 | `CREATED`/`STOPPED` 允许预配置可信时间状态；`identity_usable == false` 时 `get_certificate_info()` 仍返回 `ESP_OK`（置空 `subject_cn`/`san_dns`、时间戳置 `0`、`is_expired`/`expiry_warning` 置 `false`，保留 `time_trusted` 与 `has_pending_csr`） |
| `attribute_changed` | `READY`（其他状态返回 `ESP_ERR_INVALID_STATE`） | 刷新故障态返回 `ESP_FAIL`；只写属性返回 `ESP_ERR_NOT_SUPPORTED` |
| `arena_alloc_fields` / `arena_alloc_items` / `arena_alloc_bytes` / `arena_alloc_string` | 仅限 Context C 的 `read_fn` / `invoke_fn` 回调执行窗口内 | 线性 Arena 分配失败（超 `limits.max_value_arena_bytes` 或 `arena == NULL`）返回 `NULL`；无需手动释放 |
| `operation_begin` / `abort` / `set_progress` / `complete` / `fail` | `READY`（`abort`/`complete`/`fail` 跨 `stop()` 后因代际过期安全返回 `ESP_ERR_INVALID_STATE`） | `operation_begin` 仅在 `invoke_fn` 调用窗口内有效 |
| `open_init_window` | `READY`（且未初始化、`identity_usable == true`、`https_locked == false`） | 其他状态、已初始化或 HTTPS 锁定态返回 `ESP_ERR_INVALID_STATE` |
| `open_identity_recovery_window` | `READY`（含 HTTPS 锁定态）、`WAITING_FOR_NETWORK` | 未编译返回 `ESP_ERR_NOT_SUPPORTED`；`PROVISIONING` 等返回 `ESP_ERR_INVALID_STATE` |
| `factory_reset` | 除 `STOPPING` 外任意状态 | 自动获取/释放 `maintenance_lock` |
| `generate_csr` | `CREATED`、`WAITING_FOR_NETWORK`、`READY`、`PROVISIONING`、`STOPPED` | 自动获取/释放 `maintenance_lock`；未编译返回 `ESP_ERR_NOT_SUPPORTED` |
| `import_certificate` | `CREATED`、`WAITING_FOR_NETWORK`、`READY`、`PROVISIONING`、`STOPPED` | 自动获取/释放 `maintenance_lock`；未编译 `ENABLE_CERT_MGMT` 返回 `ESP_ERR_NOT_SUPPORTED`；`READY` 态触发 HTTPS/WSS 热重载并保留 RAM 会话；`CREATED`/`STOPPED` 仅校验并写入 NVS |
| `audit_read` | 除 `STOPPING` 外任意状态 | `CREATED`/`STOPPED` 可在 NVS 可用时读取历史；未编译返回 `ESP_ERR_NOT_SUPPORTED` |
| `maintenance_lock_acquire` / `release` | 除 `STOPPING` 外任意状态 | `release` 仅允许释放宿主自身获取的锁 |
| `frontend_install_begin` / `write` / `commit` / `abort` | 除 `STOPPING` 外任意状态（须配置 `fs_bundle_path` 与 `bundle_pubkey_pem`） | 自动获取/释放 `maintenance_lock`；`write`/`commit`/`abort` 绑定有效安装器句柄 |

### 3.2 物理安全窗口与端点暴露矩阵

| 安全窗口状态 | 触发条件与生命周期状态 | 持续时间与关闭条件 | 开放的端点白名单 | 被拒绝端点的行为 |
| :--- | :--- | :--- | :--- | :--- |
| **常规运行窗口** | 管理员已初始化，且设备证书在可信时间下有效（`READY`） | 持续有效直至证书过期、网络断开或恢复出厂 | 静态 WebUI、`POST /rpc`、`/rpc/ws`（所有业务 RPC 需有效会话 Cookie） | 未认证访问业务 RPC 返回 HTTP `401` |
| **管理员初始化窗口** | 管理员未初始化时，物理按键调用 `esp_cockpit_open_init_window()`（`READY`） | 固定 **10 分钟**；首个客户端成功完成 `auth.initialize` 后原子关闭，或超时自动关闭（密码不合规报错不关闭窗口） | 静态 WebUI、仅限 `auth.status`、`auth.initialize`、`auth.login` | 非公开方法因无有效会话在预分发层统一返回 HTTP `401`（详见 `03-spec-wire-protocol.md §2` 流水线）；`auth.initialize`（窗口未开或已初始化）与 `auth.login`（设备未初始化）返回 `-32008` (`initialization_unavailable`) |
| **本地身份恢复窗口** | 旧设备私钥丢失/缺失或证书已过期，物理按键在 `READY`（含 HTTPS 锁定态）或 `WAITING_FOR_NETWORK` 下调用 `open_identity_recovery_window()`（切入 `PROVISIONING`） | 限时 `window_duration_ms`；进入时停止所有网卡上的常规 HTTPS/WSS 监听并复用唯一活动 Web 服务配额槽位；成功导入合法新证书或超时/取消后销毁隔离 SoftAP 与端口 80 服务，释放配额并**统一返回 `WAITING_FOR_NETWORK` 重新评估网络就绪与身份状态** | 仅限隔离强密码 WPA2-PSK SoftAP 上绑定 `"esp_cockpit_rec_ap"` 接口的 `http://192.168.4.1`（80 端口，校验 `Host: 192.168.4.1`）：`GET /`、`/recovery/status`、`POST /recovery/csr`、`/recovery/cert`、`/recovery/cancel` | `POST /rpc`、`/rpc/ws` 及常规路径一律未挂载，返回 HTTP `404`；Ethernet 及其他网卡端口 80 不可达（严禁监听 `0.0.0.0`），常规 HTTPS 亦在窗口期间停止 |
| **HTTPS 锁定态（证书过期或无可用身份）** | `trusted_utc == true` 且证书超出 `[not_before, not_after]`（保持 `READY` 并派发 `ESP_COCKPIT_EVENT_CERT_EXPIRED`），或启动时无可用私钥/证书（`identity_usable=false, https_locked=true`） | 持续锁定直至通过本地恢复窗口（或在 `STOPPED` 产线模式下调用 `import_certificate()`）导入有效证书 | 仅响应物理触发的 `open_identity_recovery_window()` | 关闭常规管理 HTTPS/WSS 端点，**严禁静默降级为明文 HTTP** |

## 4. 执行上下文、回调调度与订阅刷新机制

### 4.1 单工作线程串行调度与锁层级规范

* **单工作线程隔离**：每个运行中的 ESP-Cockpit 实例在 `start()` 时创建 **1 个**专属应用回调工作线程（`stop()` 时销毁），所有 `read`、`write` 与 `invoke` 回调均在该单线程上串行执行，不同回调之间绝不并发。
* **锁层级规范（防止 AB-BA 死锁）**：
  1. 组件保证在调用任何应用回调（`read`、`write`、`invoke`、`event_handler`）前已释放所有内部互斥锁。
  2. 宿主应用在 `read`/`write`/`invoke` 回调内部可安全获取自身业务锁；但**严禁在持有应用业务锁期间调用任何同步获取组件内部锁的 `esp_cockpit_*` API**（必须先释放业务锁，再调用 `esp_cockpit_attribute_changed()` 或 `esp_cockpit_operation_*()`）。
* **KDF 与 TLS 内存/线程隔离**：首版（v1.0）仅内置基于 mbedTLS 的 PBKDF2-HMAC-SHA-256（迭代次数由 `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` 配置，下限 `100000`）。高成本 KDF 计算与等待应用工作线程结果的 HTTP RPC 均不得在单任务的 `esp_https_server` 事件循环内同步阻塞，必须通过异步 HTTP handler（`httpd_req_async_handler_*`）与受 `max_concurrent_password_verifications` 信号量限制的独立并发上下文执行（内部线程/队列细节见 [07-internal-design.md](./07-internal-design.md)），**绝不阻塞** `httpd` 主循环（含 WSS 推送）或应用回调工作线程；在启用 PSRAM 的硬件上，大尺寸 TLS 缓冲区与 KDF 工作区优先从外部 PSRAM 分配，避免挤占内部 SRAM 引发 Wi-Fi/DMA 异常。
* **JSON 词法解析约束**：实现协议层 JSON 解析时，禁止直接依赖标准 `cJSON` 的 `valuedouble` 隐式转换来判定 `integer` 类型；必须保留并检查数字字面量的词法特征，严格拒绝带小数点（如 `42.0`）、指数或超出 `int32_t` 范围的输入（返回 `-32602`）。
* **队列准入与背压**：HTTP 与 WebSocket 请求在通过认证、Origin/CSRF、JSON 信封与结构校验、以及（针对多路径 `read`/`write`）整条请求级约束校验（非空 `items`、无重复路径、`<= maxMultiPathItems`）后，深拷贝参数并进入实例级有界 FIFO 等待队列。对于多路径 `read`/`write`，未知路径（`-32004`）、只读属性写（`-32002`）、单值类型/范围错（`-32602`）、版本冲突（`-32003`）与单路径回调错误均归入逐项 `items[].error`，其余合法路径继续执行。若队列槽位满、排队参数字节总预算耗尽或排队等待超过 `max_queue_wait_ms`，组件在调用回调前直接返回 `-32006`（`busy`）。
* **多路径请求原子执行**：单条包含多个路径的 `read` 或 `write` 请求作为一个整体队列项出队，按请求顺序连续执行完所有路径后，工作线程才会处理下一条队列请求（多路径 `write` 允许部分成功，不提供事务回滚）。
* **乐观锁版本冲突职责边界**：`esp_cockpit.write` 的版本冲突检测由宿主应用在 `write_fn` 回调内负责；应用必须在同一把业务锁保护下原子完成“比对 `expected_version` $\rightarrow$ 应用写入 $\rightarrow$ 生成新 `out->version`”，不匹配时返回 `ESP_COCKPIT_CALLBACK_CONFLICT`，组件仅负责透传 `expected_version` 并将其映射为 `-32003`。
* **断连与停止处理**：客户端断连或调用 `stop()` 时，仍在队列中等待的请求被取消并释放预算；**已经开始执行的应用回调不会被强制中断**，工作线程会等待当前请求的所有路径回调自然返回。

### 4.2 回调状态码映射规则

| 应用回调返回状态 | 适用回调类型 | 协议层映射行为 |
| :--- | :--- | :--- |
| `ESP_COCKPIT_CALLBACK_OK` | `read` / `write` / `invoke` | 成功；`invoke` 要求 `*out_operation` 保持无效句柄（`ESP_COCKPIT_OPERATION_HANDLE_INVALID`）；若回调内已调 `operation_begin()` 但随后失败，须先调 `esp_cockpit_operation_abort()` 释放槽位 |
| `ESP_COCKPIT_CALLBACK_ACCEPTED` | 仅限 `invoke` | 异步长操作已受理；应用须在回调内先调用 `esp_cockpit_operation_begin()` 获取有效句柄 |
| `ESP_COCKPIT_CALLBACK_CONFLICT` | 仅限 `write` | 逐项错误码 `-32003` (`version_conflict`)；用于其他回调将触发内部错误诊断 |
| `ESP_COCKPIT_CALLBACK_RESOURCE_LIMIT` | `read` / `write` / `invoke` | 错误码 `-32005` (`resource_limit`) |
| `ESP_COCKPIT_CALLBACK_ERROR` | `read` / `write` / `invoke` | 若 `error->code` 落在应用声明的 `[app_error_first, app_error_last]` 区间内则透传该正整数码；否则强制映射为 `-32000` (`internal_error`)，绝不透传底层 `esp_err_t` |

### 4.3 异步订阅刷新与内部故障隔离

1. **防死锁与合并刷新**：应用在自有锁保护下更新属性值与 `version` 并释放锁后，在任务上下文调用 `esp_cockpit_attribute_changed()`。该函数仅设置该路径对应的预留脏标记（Dirty Flag）并异步唤醒工作线程，**绝不在调用线程内同步执行 `read` 回调或网络 I/O**。
2. **公平交替调度**：当普通 RPC 队列与待刷新属性标记同时存在时，工作线程每执行完 **1 条**普通 RPC 请求后，按轮转顺序处理 **1 个**待刷新属性路径，防止任一类负载饿死另一类。
3. **只写属性与只取版本模式**：只写属性（`access == ESP_COCKPIT_ACCESS_WRITE`）在 `esp_cockpit_attribute_changed()` 中返回 `ESP_ERR_NOT_SUPPORTED`；但在处理 `esp_cockpit.read` 时，组件会以 `version_only = true` 调用其所属 Cluster 的 `read` 回调，应用须设置 `out->has_value = false` 并填充最新 `out->version`。若应用意外设置 `out->has_value = true`，组件将拦截该值并返回 `-32000` 以防敏感数据泄露。
4. **刷新内部故障隔离（`ESP_FAIL`）**：若启动时预留的唤醒信号投递失败或内部状态机异常，刷新子系统进入故障态：`esp_cockpit_attribute_changed()` 立即返回 `ESP_FAIL`；组件关闭受影响的 WebSocket 连接，后续新订阅请求直接拒绝并返回 `-32010`（`subscription_unavailable`）；生命周期状态保持 `READY`，应用可通过 `esp_cockpit_get_refresh_fault()` 查询具体原因，并通过完整的 `esp_cockpit_stop()` $\rightarrow$ `esp_cockpit_start()` 周期恢复服务。

## 5. 公共 C API 标准错误码表

| `esp_err_t` 返回值 | 触发条件与语义 |
| :--- | :--- |
| `ESP_ERR_INVALID_ARG` | 必选指针为 `NULL`；`mode` 未指定或配置字段越界；`initial_cert_pem` 与 `initial_key_pem` 仅单侧为 `NULL`、或非 `NULL` 时 `*_len < 2` / 未 NUL 结尾、或 `NULL` 时 `*_len != 0`（两者同时为 `NULL` 且 `*_len == 0` 合法）；`limits` 包含 `0`、超过 `INT32_MAX`（适用于线上整数编码字段），`max_concurrent_password_verifications > 2`，`((max_raw_bytes + 2) / 3) * 4 > max_string_bytes`，目标端 `(uint64_t)max_http_connections + (uint64_t)max_websocket_connections + 5 > CONFIG_LWIP_MAX_SOCKETS`，启用证书管理或本地身份恢复 SoftAP 时未满足 `max_string_bytes >= 4096` / `max_request_bytes >= 8192` / `ca_bundle_pem != NULL`，或违反订阅/背压单调一致性约束（`max_subscriptions_per_connection <= max_subscriptions_per_instance` 且 `max_pending_notification_bytes_per_subscription <= max_pending_notification_bytes_per_connection <= max_pending_notification_bytes_per_instance`）；`frontend.app_embedded_gz` / `bundle_pubkey_pem` 的 `(ptr == NULL) != (len == 0)` 或公钥未 NUL 结尾；描述符指针为 `NULL` 且 `count > 0`；宿主注册以 `esp_cockpit` 为前缀的 `namespace_id` / `method` / `capability` / `endpoint_id` / `cluster_id`；`endpoint_id` 相同且非 `NULL` 的 `endpoint_label` 不一致；`step` 为负或非有限、 有界 `step` 不整除 `max - min`、`precision > 6`、`bitmap` 掩码/位表不匹配、`raw.max_bytes > limits.max_raw_bytes`、`struct`/`array` 嵌套深度 `> 2`、`array<array>`、`struct`/`array` 顶层设 `has_default == true`；`app_error_first`/`app_error_last` 区间非法（非 `{0,0}` 且不满足 `1 <= first <= last`）；路径标识符或 `device_hostname` 不符合 §2.4 词法规则或超长；`operation_set_progress()` 参数超过 `INT32_MAX` 或在 `total > 0` 时 `completed > total`；`import_certificate()` 证书校验失败（对应 `-32012` / HTTP `422 cert_validation_failed`） |
| `ESP_ERR_INVALID_STATE` | 实例未运行或正在停止时调用运行时 API；在 `STOPPING` 状态下调用 `factory_reset()`；在非 `READY` 且非 `WAITING_FOR_NETWORK` 状态下调用 `open_identity_recovery_window()`；`frontend_install_begin()` 未配置 `fs_bundle_path` 或 `bundle_pubkey_pem`；`frontend_install_commit()` 检测到 `FEXTRA` 签名缺失或验签失败；安装器句柄状态非法；重复注册同一事件处理器；重复创建 `MANAGED_WIFI` 实例；在回调内递归调用 `stop()`；已初始化或未运行状态下调用 `open_init_window()`；操作无效/已终结/代际已过期（超时或重启回收）的 `operation` 句柄；维护锁已被占用或宿主误释放非宿主持有锁 |
| `ESP_ERR_NOT_SUPPORTED` | 选择了未通过 Kconfig 编译进固件的能力（如未编译 Wi-Fi 配网时选择 `MANAGED_WIFI` 或恢复 SoftAP）；对不可订阅属性调用 `attribute_changed()` |
| `ESP_ERR_NOT_FOUND` | 路径格式合法，但未在 `app_descriptor` 中注册；`import_certificate()` 时本地无未消费 `pending_key`（对应 `-32013` / HTTP `422 no_pending_csr`）；`frontend_install_commit()` 中 `FEXTRA` 缺少 `'EC'` 子字段 |
| `ESP_ERR_NO_MEM` | 实例创建深拷贝内存不足；`operation_begin()` 时活动与可回收终态 Operation 槽位已满；`operation_complete()` 序列化结果超缓冲或内存不足；`frontend_install_commit()` 解压字节超出 `max_uncompressed_bytes`（Zip-Bomb 防护）（注：`esp_cockpit_arena_alloc_*()` 耗尽 `limits.max_value_arena_bytes` 时返回 `NULL`） |
| `ESP_ERR_INVALID_SIZE` | `frontend_install_write()` 累计写入字节超过 `expected_gz_bytes`；`frontend_install_commit()` 实际写入字节小于 `expected_gz_bytes`、Gzip / `FEXTRA` 头部截断或 `'EC'` 子字段长度超出 `106..200` 字节 |
| `ESP_ERR_INVALID_CRC` | `frontend_install_commit()` 检测到 Gzip 尾部 `CRC32`、`ISIZE` 或 `uncompressed_sha256` 校验不匹配 |
| `ESP_ERR_INVALID_VERSION` | `frontend_install_commit()` 检测到前端包 `protocol_major` 不匹配、`bundle_version == 0` 或 `bundle_version` 低于防回滚基线 |
| `ESP_FAIL` | 实例处于运行态，但订阅刷新子系统已发生内部故障（需调用 `get_refresh_fault()` 诊断） |

## 6. Kconfig 编译裁剪与能力依赖矩阵

组件通过以下 Kconfig 符号控制功能裁剪；未启用的能力在运行时调用对应 C API 时统一返回 `ESP_ERR_NOT_SUPPORTED`：

**上游 ESP-IDF 前置配置与 v6.1.1（Mbed TLS 4.x）核验约束**：

* 组件运行期强依赖 `CONFIG_ESP_HTTPS_SERVER_ENABLE=y`、`CONFIG_HTTPD_WS_SUPPORT=y`、`CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y`、`CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y`（ESP-IDF v6.1.1 的 `httpd_uri.c` 在 WebSocket 升级握手时不再调用 `uri->handler`，需经握手前后回调完成鉴权与连接登记）及 `CONFIG_LWIP_MAX_SOCKETS >= 20`（`esp_http_server` 内部固定占用 3 个 socket，`max_open_sockets >= 12` 加内部开销达 `15`，须留出系统余量）；上述前置开关由组件 `CMakeLists.txt` 在配置期强制检查，不满足时输出清晰 `FATAL_ERROR`。
* `CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT`（默认 `y`）与 `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP`（默认 `y`，依赖 `ESP_WIFI_ENABLED`）**严禁**使用 `depends on` 依赖默认关闭的 Mbed TLS 符号（否则会被静默隐藏为 `n`）。经 `ESP-IDF v6.1.1`（`Mbed TLS 4.1.1` / TF-PSA-Crypto）实测，`MBEDTLS_PK_WRITE_C`、`MBEDTLS_PEM_WRITE_C` 与 `MBEDTLS_MD_C` 默认均为 `y`，唯独 `MBEDTLS_X509_CREATE_C` 默认 `n`（导致 `MBEDTLS_X509_CSR_WRITE_C` 未自动开启）；组件 `Kconfig` 已通过在这两个开关上均 `select MBEDTLS_X509_CREATE_C` 自动开启 CSR 写入，并由 `CMakeLists.txt` 在任一启用时强制校验 `CONFIG_MBEDTLS_X509_CSR_WRITE_C=y`、`CONFIG_MBEDTLS_PEM_WRITE_C=y` 与 `CONFIG_MBEDTLS_PK_WRITE_C=y`。

| Kconfig 符号 | 类型 / 默认值 / 范围 | 依赖约束 | 控制范围 |
| :--- | :--- | :--- | :--- |
| `CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT` | `bool` / `y` | `select MBEDTLS_X509_CREATE_C` + CMake 校验 `CSR_WRITE_C`/`PEM_WRITE_C`/`PK_WRITE_C` | 本地私钥/CSR 生成与证书轮换（`generate_csr` / `import_certificate`） |
| `CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT` | `bool` / `y` | 无 | 本地持久化环形安全审计日志（`audit_read` 与 `esp_cockpit.audit.list`） |
| `CONFIG_ESP_COCKPIT_AUDIT_RING_CAPACITY` | `int` / `64` / `16..1024` | `ESP_COCKPIT_ENABLE_SECURITY_AUDIT` | Encrypted NVS 审计环形缓冲区槽位上限 |
| `CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP` | `bool` / `y` | `ESP_WIFI_ENABLED` + `select MBEDTLS_X509_CREATE_C` + CMake 校验 `CSR_WRITE_C`/`PEM_WRITE_C`/`PK_WRITE_C` | 物理触发的隔离强密码 SoftAP 本地身份恢复通道（`open_identity_recovery_window`） |
| `CONFIG_ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI` | `bool` / `n` | 无 | 构建期替换组件默认内嵌前端资源包 |
| `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH` | `string` / `""` | `ESP_COCKPIT_CUSTOM_EMBEDDED_WEBUI` | 自定义内嵌前端 `.gz` 路径（相对于 `${CMAKE_SOURCE_DIR}`） |
| `CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI` | `bool` / `n` | `ESP_WIFI_ENABLED` | 远期可选：托管 Wi-Fi SoftAP 配网模式（`ESP_COCKPIT_NETWORK_MODE_MANAGED_WIFI`） |
| `CONFIG_ESP_COCKPIT_PLUGIN_HTTP_OTA` | `bool` / `n` | `BOOTLOADER_APP_ROLLBACK_ENABLE` | 远期可选：内置两阶段 HTTP OTA 固件升级插件 |
| `CONFIG_ESP_COCKPIT_PLUGIN_SYSINFO` | `bool` / `n` | 无 | 远期可选：芯片/任务运行信息只读诊断 Cluster |
| `CONFIG_ESP_COCKPIT_PLUGIN_SYSLOG` | `bool` / `n` | 无 | 远期可选：脱敏系统日志环形缓冲区插件 |
| `CONFIG_ESP_COCKPIT_PBKDF2_ITERATIONS` | `int` / `100000` / `100000..1000000` | 下限 `100000` | 首版 PBKDF2-HMAC-SHA-256 迭代次数（v1.0 仅内置 mbedTLS PBKDF2，Argon2id 仅保留记录头算法 ID；生产默认值按实机基准校准） |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH` | `string` / `""` | 无 | 离线弱密码拒绝列表源文件路径（空串 `""` 表示使用组件内置默认词表，约 Top 10k 许可证清晰来源词表，编译期嵌入只读段） |
| `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES` | `int` / `10000` / `1..100000` | 无 | 内嵌离线弱密码拒绝列表最大条目上限（用于约束 Flash 占用） |
| `CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION` | `bool` / `n` | 仅限测试构建 | 白盒故障注入桩（`FI-01` ~ `FI-05`），生产固件构建严禁开启 |

## 7. 修订记录（RC 阶段）

* **v1.0-rc.1（文档评审修订）**：
  * **状态调整（Q1）**：文档状态调整为“候选冻结（RC）”，允许在骨架与首个实现阶段不升主版本修订并记录变更日志。
  * **乐观锁职责明确（Q2）**：明确版本冲突检测由宿主应用在 `write_fn` 的同一把业务锁内原子完成，组件仅透传 `expected_version` 并映射 `-32003`。
  * **外部网络单接口绑定（Q4b）**：移除 `esp_cockpit_external_network_config_t.bind_addr`，保留 `bind_if_key` 经 `esp_netif_get_netif_impl_name()` 映射至 `httpd_config_t.if_name`（`NULL` 绑定全部接口）。
  * **前端包防回滚（Q6）**：明确 `esp_cockpit_frontend_install_commit()` 校验 `bundle_version` 防回滚并在版本过低时返回 `ESP_ERR_INVALID_VERSION`。
  * **恢复 SoftAP 驱动归属（Q8）**：明确组件在 Wi-Fi 未初始化时自行调用 `esp_wifi_init()`，关闭窗口时仅对自身初始化过的部分执行 `esp_wifi_deinit()`。
* **v1.0-rc.2（全量文档交叉评审修订）**：
  * **防悬空输出缓冲**：为 `esp_cockpit_read_result_t`、`esp_cockpit_write_result_t`（替代原 `out_version` 参数）与 `esp_cockpit_callback_error_t` 增加组件预分配可写 `version_buffer` / `message_buffer`，消除栈指针悬空风险。
  * **值类型代际 Operation 句柄**：将 `esp_cockpit_operation_handle_t` 改为带 `instance + slot + generation` 的值句柄（增加 `ESP_COCKPIT_OPERATION_HANDLE_INVALID`）并补充 `esp_cockpit_operation_abort()`，防止超时/重启槽位复用引起的 ABA/UAF。
  * **CSR 待轮换私钥与算法冻结**：冻结 `generate_csr()` 生成 ECDSA NIST P-256 (`secp256r1`) + SHA-256 CSR，未消费 `pending_key` 持久化于 Encrypted NVS（`factory_reset()` 清理未消费 `pending_key` 但保留活动证书/私钥），`import_certificate()` 重载监听保留 RAM 会话。
  * **NVS 分区与细节补充**：`esp_cockpit_tls_config_t` 新增可选 `storage_partition`；明确 `ENUM` 描述符线协议映射、`app_error_first/last` `{0,0}` 语义、`audit_read()` 升序返回及 `CONFIG_ESP_COCKPIT_CUSTOM_WEBUI_PATH` 独立 Kconfig 行。
* **v1.0-rc.3（BSP 冒烟与工程骨架准入评审修订）**：
  * **C++20/23 兼容修复（B-5）**：修正 `ESP_COCKPIT_ATTR_INT32` / `_DOUBLE` 与 `ESP_COCKPIT_ARG_INT32` / `_DOUBLE` 中 `.label`/`.unit` 初始化顺序以匹配结构体声明；为 `ESP_COCKPIT_OPERATION_HANDLE_INVALID` 增加 `#ifdef __cplusplus` 区分；`ENUM` 宏判空增加 `(const void *)` 转换避免 `-Waddress`。后续 `ESP-IDF v6.1.1`（`-std=gnu++26 -Wall -Wextra -Werror`）实测进一步将全部便利宏与 `ESP_COCKPIT_CONFIG_DEFAULT()` 改为显式初始化全部成员（消除 `-Werror=missing-field-initializers`）。
  * **恢复端口 80 单网卡隔离（B-3）**：强制 `esp_cockpit_open_identity_recovery_window()` 的端口 80 恢复服务将 `httpd_config_t.if_name` 绑定至 `"esp_cockpit_rec_ap"` 并校验 `Host: 192.168.4.1`，严禁监听 `0.0.0.0`。
  * **Kconfig 上游依赖与 v6.1.1 核验（B-4）**：补充 `CONFIG_ESP_HTTPS_SERVER_ENABLE`、`CONFIG_HTTPD_WS_SUPPORT`、`CONFIG_LWIP_MAX_SOCKETS >= 20` CMake 强制校验及 Mbed TLS 4.x 符号核验要求；为各 Kconfig 补充类型与范围约束。
  * **API 契约与错误码收口（M-3 / M-4）**：明确 `initial_key_pem_len` / `bundle_pubkey_pem_len` / `cert_pem_len` 均含末尾 NUL；`storage_namespace <= 15` 字节；`subject_cn[65]`；`frontend.app_embedded_gz` 为零拷贝借用；`generate_csr()` 纳入 `maintenance_lock`；`import_certificate()` 严格要求未消费 `pending_key`（无则返 `ESP_ERR_NOT_FOUND` -> `-32013`，校验失败返 `ESP_ERR_INVALID_ARG` -> `-32012`）；区分多路径整条校验与逐项错误；补充 `esp_cockpit` 保留前缀校验与 `limits` 一致性校验。
  * **BSP 冒烟回填（`ESP-IDF v6.1.1`）**：新增 `CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y` 与 `CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y` 配置期强制校验（匹配 v6.1.1 `httpd_uri.c` 握手回调契约）。
* **v1.0-rc.4（Phase 0 阶段评审整改修订）**：
  * **补齐校验与 Kconfig 范围一致性**：在 §5 `ESP_ERR_INVALID_ARG` 显式列出 3 条订阅/背压单调不等式与 `initial_cert_pem`/`initial_key_pem` 成对提供约束；将 §6 `CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES` 范围同步为 `1..100000`。
* **v1.0-rc.5（Phase 0.5 评审门禁闭环修订）**：
  * **修复 `initial_cert_pem`/`initial_key_pem` 成对 `NULL` 矛盾（B-1）**：明确允许两者同时为 `NULL`（且 `*_len == 0`）以支持 NVS 轮换复用与 `https_locked` 恢复优先启动，仅拒绝单侧 `NULL` 或长度/NUL 结尾不合法；同步更新 `include/esp_cockpit.h` 对应注释。
  * **补齐规范化校验与状态矩阵（M-1/M-4/M-5）**：新增 §2.4 规范化标识符词法、`device_hostname` 64 字节/RFC 1123 约束、`app_descriptor`/`config`/`recovery_window_config` 静态不变量、`invoke_fn` 参数布局、`Operation` 状态转换与 `INT32_MAX` 上界约束；修正 §3.1 状态图旧文案并补齐 30 个公共 API 允许状态矩阵。
  * **补齐 `frontend_install_*` 错误码与 `RECOVERY_AP` 依赖（M-3/M-6）**：在 §5 补全 `ESP_ERR_INVALID_SIZE` / `ESP_ERR_INVALID_CRC` / `ESP_ERR_NO_MEM` / `ESP_ERR_INVALID_STATE` / `ESP_ERR_INVALID_VERSION` 映射；§6 为 `ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP` 补充 `select MBEDTLS_X509_CREATE_C`、`PEM_WRITE_C`/`PK_WRITE_C` 校验与最小 `limits`/CA 约束。
* **v1.0（正式冻结发布，2026-12-27）**：
  * 通过 `esp32s31`（`ESP-IDF v6.1.1`）双配置（`Config-A` Wi-Fi 与 `Config-B` Ethernet）组件首版发布门禁，文档状态由“候选冻结（RC）”正式晋升为“冻结规范（v1.0）”，与 `idf_component.yml` `1.0.0` 同步发布。
* **v1.1.0（正式冻结发布，2026-12-31，零存量窗口期统一升级）**：
  * **双键寻址与展示名**：将原单串 `"endpoint/cluster"` 拆分为显式 `endpoint_id` + `cluster_id`，新增可选 `endpoint_label`（同端点强制字节一致）与 `cluster_label`；`esp_cockpit_attribute_changed()` 扩为 7 参数。
  * **11 种数据类型与 Arena API**：扩展 `esp_cockpit_value_type_t` 至 11 种类型（新增 `INT64`、`UINT64`、`BITMAP`、`RAW`、`STRUCT`、`ARRAY`）；新增 `int32_step`、`number_step`、`has_precision`/`number_precision`、`int64_min/max/step`、`uint64_min/max/step`、`bitmap_*`、`fields`/`element`/`min_items`/`max_items` 及配套便捷宏；`read_result`/`invoke_result` 新增 `raw_buffer`/`raw_capacity`/`arena`；公共 API 由 30 个增至 34 个（新增 4 个 `esp_cockpit_arena_alloc_*()` 回调线性分配 API）。
  * **资源上限扩容（34 → 38）**：新增 `max_raw_bytes`（默认 `1024`）、`max_struct_fields`（默认 `16`）、`max_array_items`（默认 `32`）、`max_value_arena_bytes`（默认 `16384`）及 Base64/字符串长度不变量。