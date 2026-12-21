#include "esp_cockpit_internal.h"

static bool op_handle_valid(esp_cockpit_operation_handle_t op)
{
    return (op.instance != NULL && op.generation != 0u);
}

esp_err_t esp_cockpit_operation_begin(
    esp_cockpit_handle_t handle,
    esp_cockpit_operation_handle_t *out_operation)
{
    if (handle == NULL || out_operation == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_operation = ESP_COCKPIT_OPERATION_HANDLE_INVALID;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_operation_abort(esp_cockpit_operation_handle_t operation)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_operation_set_progress(
    esp_cockpit_operation_handle_t operation,
    uint32_t completed,
    uint32_t total)
{
    (void)completed;
    (void)total;
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_operation_complete(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_value_t *result)
{
    (void)result;
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_cockpit_operation_fail(
    esp_cockpit_operation_handle_t operation,
    const esp_cockpit_callback_error_t *error)
{
    if (!op_handle_valid(operation)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (error == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
