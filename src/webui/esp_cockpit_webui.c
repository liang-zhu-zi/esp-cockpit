#include "esp_cockpit_internal.h"

#include <stdio.h>
#include <string.h>
#include "webui/esp_cockpit_fextra.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#ifdef ESP_PLATFORM
/* Fixed linker symbols emitted by target_add_binary_data() via cmake/webui_embed.cmake. */
extern const uint8_t webui_embedded_gz_start[] asm("_binary_webui_embedded_gz_start");
extern const uint8_t webui_embedded_gz_end[] asm("_binary_webui_embedded_gz_end");
#else
static const uint8_t *s_host_webui_data = NULL;
static size_t s_host_webui_len = 0u;

void esp_cockpit_webui_set_host_embedded_bundle(const uint8_t *data, size_t len)
{
    s_host_webui_data = data;
    s_host_webui_len = (data != NULL) ? len : 0u;
}
#endif

struct esp_cockpit_frontend_installer {
    esp_cockpit_handle_t inst;
    FILE *fp;
    char *tmp_path;
    char *final_path;
    size_t expected_bytes;
    size_t written_bytes;
};

typedef struct {
    FILE *fp;
} file_reader_ctx_t;

static esp_err_t file_read_cb(void *ctx, uint8_t *dst, size_t len, size_t *out_read)
{
    file_reader_ctx_t *f = (file_reader_ctx_t *)ctx;
    const size_t n = fread(dst, 1u, len, f->fp);
    if (n == 0u && ferror(f->fp)) {
        return ESP_FAIL;
    }
    *out_read = n;
    return ESP_OK;
}

esp_err_t esp_cockpit_webui_get_embedded_bundle(const uint8_t **out_data, size_t *out_len)
{
    if (out_data == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef ESP_PLATFORM
    *out_data = webui_embedded_gz_start;
    *out_len = (size_t)(webui_embedded_gz_end - webui_embedded_gz_start);
    return ESP_OK;
#else
    if (s_host_webui_data == NULL || s_host_webui_len == 0u) {
        *out_data = NULL;
        *out_len = 0u;
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out_data = s_host_webui_data;
    *out_len = s_host_webui_len;
    return ESP_OK;
#endif
}

void cockpit_webui_refresh_embedded_meta(esp_cockpit_handle_t inst)
{
    if (inst == NULL) {
        return;
    }

    const uint8_t *data = inst->cfg.frontend.app_embedded_gz;
    size_t len = inst->cfg.frontend.app_embedded_gz_len;
    if (data == NULL) {
        if (esp_cockpit_webui_get_embedded_bundle(&data, &len) != ESP_OK) {
            return;
        }
    }

    cockpit_bundle_meta_t meta;
    if (cockpit_webui_validate_memory(
            data,
            len,
            inst->cfg.frontend.max_uncompressed_bytes,
            COCKPIT_BUNDLE_PROTOCOL_MAJOR,
            1u,
            inst->cfg.frontend.bundle_pubkey_pem,
            inst->cfg.frontend.bundle_pubkey_pem_len,
            false,
            &meta) != ESP_OK) {
        return;
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->webui_ctx.embedded_version = meta.bundle_version;
    inst->webui_ctx.embedded_meta = meta;
    (void)cockpit_webui_build_etag(meta.uncompressed_sha256, inst->webui_ctx.embedded_etag);
    (void)cockpit_webui_build_csp_header(&meta, inst->webui_ctx.embedded_csp, sizeof(inst->webui_ctx.embedded_csp));
    inst->webui_ctx.has_embedded_meta = true;
    const uint32_t emb_ver = meta.bundle_version;
    if (!inst->webui_ctx.is_fs_bundle) {
        inst->webui_ctx.active = true;
        inst->webui_ctx.active_meta = meta;
        memcpy(inst->webui_ctx.active_etag, inst->webui_ctx.embedded_etag, sizeof(inst->webui_ctx.active_etag));
        memcpy(inst->webui_ctx.active_csp, inst->webui_ctx.embedded_csp, sizeof(inst->webui_ctx.active_csp));
    }
    cockpit_mutex_unlock(&inst->state_lock);

    /* Attempt startup Flash FS bundle load; any failure safely falls back to embedded. */
    if (inst->cfg.frontend.fs_bundle_path != NULL &&
        inst->cfg.frontend.bundle_pubkey_pem != NULL &&
        inst->cfg.frontend.bundle_pubkey_pem_len > 0u) {
        FILE *fp = fopen(inst->cfg.frontend.fs_bundle_path, "rb");
        if (fp != NULL) {
            bool fs_ok = false;
            cockpit_bundle_meta_t fs_meta;
            memset(&fs_meta, 0, sizeof(fs_meta));
            if (fseek(fp, 0, SEEK_END) == 0) {
                const long fsz = ftell(fp);
                if (fsz > 0 && fseek(fp, 0, SEEK_SET) == 0) {
                    file_reader_ctx_t rctx = { .fp = fp };
                    if (cockpit_webui_validate_stream(
                            file_read_cb,
                            &rctx,
                            (size_t)fsz,
                            inst->cfg.frontend.max_uncompressed_bytes,
                            COCKPIT_BUNDLE_PROTOCOL_MAJOR,
                            (emb_ver > 0u) ? emb_ver : 1u,
                            inst->cfg.frontend.bundle_pubkey_pem,
                            inst->cfg.frontend.bundle_pubkey_pem_len,
                            true,
                            &fs_meta) == ESP_OK) {
                        fs_ok = true;
                    }
                }
            }
            (void)fclose(fp);

            cockpit_mutex_lock(&inst->state_lock);
            if (fs_ok) {
                inst->webui_ctx.active = true;
                inst->webui_ctx.is_fs_bundle = true;
                inst->webui_ctx.fs_version = fs_meta.bundle_version;
                inst->webui_ctx.active_meta = fs_meta;
                (void)cockpit_webui_build_etag(fs_meta.uncompressed_sha256, inst->webui_ctx.active_etag);
                (void)cockpit_webui_build_csp_header(&fs_meta, inst->webui_ctx.active_csp, sizeof(inst->webui_ctx.active_csp));
            } else {
                inst->webui_ctx.is_fs_bundle = false;
                inst->webui_ctx.fs_version = 0u;
                inst->webui_ctx.active = true;
                inst->webui_ctx.active_meta = inst->webui_ctx.embedded_meta;
                memcpy(inst->webui_ctx.active_etag, inst->webui_ctx.embedded_etag, sizeof(inst->webui_ctx.active_etag));
                memcpy(inst->webui_ctx.active_csp, inst->webui_ctx.embedded_csp, sizeof(inst->webui_ctx.active_csp));
            }
            cockpit_mutex_unlock(&inst->state_lock);
        }
    }
}

esp_err_t cockpit_webui_acquire_reader(
    esp_cockpit_handle_t inst,
    bool *out_is_fs,
    const char **out_etag,
    const char **out_csp)
{
    if (inst == NULL || out_is_fs == NULL || out_etag == NULL || out_csp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (!inst->webui_ctx.active && !inst->webui_ctx.has_embedded_meta) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_NOT_FOUND;
    }
    if (inst->webui_ctx.is_fs_bundle && !inst->webui_ctx.pending_swap) {
        inst->webui_ctx.active_readers++;
        *out_is_fs = true;
        *out_etag = inst->webui_ctx.active_etag;
        *out_csp = inst->webui_ctx.active_csp;
    } else if (inst->webui_ctx.has_embedded_meta) {
        /* Fallback to embedded bundle with embedded bundle's own ETag/CSP during swap. */
        *out_is_fs = false;
        *out_etag = inst->webui_ctx.embedded_etag;
        *out_csp = inst->webui_ctx.embedded_csp;
    } else {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_NOT_FOUND;
    }
    cockpit_mutex_unlock(&inst->state_lock);
    return ESP_OK;
}

esp_err_t cockpit_webui_get_embedded_headers(
    esp_cockpit_handle_t inst,
    const char **out_etag,
    const char **out_csp)
{
    if (inst == NULL || out_etag == NULL || out_csp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (!inst->webui_ctx.has_embedded_meta) {
        cockpit_mutex_unlock(&inst->state_lock);
        return ESP_ERR_NOT_FOUND;
    }
    *out_etag = inst->webui_ctx.embedded_etag;
    *out_csp = inst->webui_ctx.embedded_csp;
    cockpit_mutex_unlock(&inst->state_lock);
    return ESP_OK;
}

void cockpit_webui_release_reader(esp_cockpit_handle_t inst, bool is_fs)
{
    if (inst == NULL || !is_fs) {
        return;
    }
    cockpit_mutex_lock(&inst->state_lock);
    if (inst->webui_ctx.active_readers > 0u) {
        inst->webui_ctx.active_readers--;
    }
    cockpit_mutex_unlock(&inst->state_lock);
}

static void installer_cleanup(esp_cockpit_frontend_installer_handle_t installer, bool remove_tmp)
{
    if (installer == NULL) {
        return;
    }
    if (installer->fp != NULL) {
        (void)fclose(installer->fp);
        installer->fp = NULL;
    }
    if (remove_tmp && installer->tmp_path != NULL) {
        (void)remove(installer->tmp_path);
    }
    if (installer->inst != NULL) {
        (void)cockpit_maint_release_internal(installer->inst, COCKPIT_MAINT_OWNER_FRONTEND_INSTALL);
    }
    cockpit_free(installer->tmp_path);
    cockpit_free(installer->final_path);
    cockpit_free(installer);
}

esp_err_t esp_cockpit_frontend_install_begin(
    esp_cockpit_handle_t handle,
    size_t expected_gz_bytes,
    esp_cockpit_frontend_installer_handle_t *out_installer)
{
    if (handle == NULL || out_installer == NULL || expected_gz_bytes == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_installer = NULL;

    if (handle->cfg.frontend.fs_bundle_path == NULL ||
        handle->cfg.frontend.bundle_pubkey_pem == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = cockpit_maint_acquire_internal(handle, COCKPIT_MAINT_OWNER_FRONTEND_INSTALL);
    if (err != ESP_OK) {
        return err;
    }

    esp_cockpit_frontend_installer_handle_t installer =
        (esp_cockpit_frontend_installer_handle_t)cockpit_calloc_psram_preferred(1u, sizeof(*installer));
    if (installer == NULL) {
        (void)cockpit_maint_release_internal(handle, COCKPIT_MAINT_OWNER_FRONTEND_INSTALL);
        return ESP_ERR_NO_MEM;
    }

    const size_t path_len = strlen(handle->cfg.frontend.fs_bundle_path);
    installer->inst = handle;
    installer->expected_bytes = expected_gz_bytes;
    installer->final_path = cockpit_strdup(handle->cfg.frontend.fs_bundle_path);
    installer->tmp_path = (char *)cockpit_alloc_psram_preferred(path_len + 5u);
    if (installer->final_path == NULL || installer->tmp_path == NULL) {
        installer_cleanup(installer, false);
        return ESP_ERR_NO_MEM;
    }
    (void)snprintf(installer->tmp_path, path_len + 5u, "%s.tmp", handle->cfg.frontend.fs_bundle_path);

    installer->fp = fopen(installer->tmp_path, "wb");
    if (installer->fp == NULL) {
        installer_cleanup(installer, false);
        return ESP_FAIL;
    }

    *out_installer = installer;
    return ESP_OK;
}

esp_err_t esp_cockpit_frontend_install_write(
    esp_cockpit_frontend_installer_handle_t installer,
    const uint8_t *data,
    size_t len)
{
    if (installer == NULL || data == NULL || installer->fp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return ESP_OK;
    }
    if (len > installer->expected_bytes - installer->written_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    const size_t written = fwrite(data, 1u, len, installer->fp);
    if (written != len) {
        return ESP_FAIL;
    }
    installer->written_bytes += written;
    return ESP_OK;
}

esp_err_t esp_cockpit_frontend_install_commit(
    esp_cockpit_frontend_installer_handle_t installer)
{
    if (installer == NULL || installer->inst == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_cockpit_handle_t inst = installer->inst;
    if (installer->fp != NULL) {
        (void)fflush(installer->fp);
        (void)fclose(installer->fp);
        installer->fp = NULL;
    }

    if (installer->written_bytes != installer->expected_bytes) {
        installer_cleanup(installer, true);
        return ESP_ERR_INVALID_SIZE;
    }

    cockpit_mutex_lock(&inst->state_lock);
    const uint32_t min_ver = (inst->webui_ctx.embedded_version > inst->webui_ctx.fs_version)
        ? inst->webui_ctx.embedded_version
        : inst->webui_ctx.fs_version;
    cockpit_mutex_unlock(&inst->state_lock);

    FILE *rfp = fopen(installer->tmp_path, "rb");
    if (rfp == NULL) {
        installer_cleanup(installer, true);
        return ESP_FAIL;
    }

    file_reader_ctx_t rctx = { .fp = rfp };
    cockpit_bundle_meta_t meta;
    const esp_err_t verr = cockpit_webui_validate_stream(
        file_read_cb,
        &rctx,
        installer->expected_bytes,
        inst->cfg.frontend.max_uncompressed_bytes,
        COCKPIT_BUNDLE_PROTOCOL_MAJOR,
        min_ver,
        inst->cfg.frontend.bundle_pubkey_pem,
        inst->cfg.frontend.bundle_pubkey_pem_len,
        true,
        &meta);
    (void)fclose(rfp);

    if (verr != ESP_OK) {
        installer_cleanup(installer, true);
        return verr;
    }

    /* Mark pending_swap so concurrent readers fall back to embedded bundle cleanly. */
    cockpit_mutex_lock(&inst->state_lock);
    inst->webui_ctx.pending_swap = true;
    uint32_t readers = inst->webui_ctx.active_readers;
    cockpit_mutex_unlock(&inst->state_lock);

#ifdef ESP_PLATFORM
    for (int retry = 0; readers > 0u && retry < 50; retry++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        cockpit_mutex_lock(&inst->state_lock);
        readers = inst->webui_ctx.active_readers;
        cockpit_mutex_unlock(&inst->state_lock);
    }
#endif

    if (readers > 0u) {
        /* Refuse to rename out from under an active reader. */
        cockpit_mutex_lock(&inst->state_lock);
        inst->webui_ctx.pending_swap = false;
        cockpit_mutex_unlock(&inst->state_lock);
        installer_cleanup(installer, true);
        return ESP_ERR_INVALID_STATE;
    }

    int ren_rc = rename(installer->tmp_path, installer->final_path);
    if (ren_rc != 0) {
        /* SPIFFS/FATFS fail rename() with EEXIST when final_path already exists. */
        (void)remove(installer->final_path);
        ren_rc = rename(installer->tmp_path, installer->final_path);
    }
    if (ren_rc != 0) {
        cockpit_mutex_lock(&inst->state_lock);
        inst->webui_ctx.pending_swap = false;
        if (inst->webui_ctx.is_fs_bundle && inst->webui_ctx.has_embedded_meta) {
            inst->webui_ctx.is_fs_bundle = false;
            inst->webui_ctx.fs_version = 0u;
            inst->webui_ctx.active = true;
            inst->webui_ctx.active_meta = inst->webui_ctx.embedded_meta;
            memcpy(inst->webui_ctx.active_etag, inst->webui_ctx.embedded_etag, sizeof(inst->webui_ctx.active_etag));
            memcpy(inst->webui_ctx.active_csp, inst->webui_ctx.embedded_csp, sizeof(inst->webui_ctx.active_csp));
        }
        cockpit_mutex_unlock(&inst->state_lock);
        installer_cleanup(installer, true);
        return ESP_FAIL;
    }

    cockpit_mutex_lock(&inst->state_lock);
    inst->webui_ctx.active = true;
    inst->webui_ctx.is_fs_bundle = true;
    inst->webui_ctx.fs_version = meta.bundle_version;
    inst->webui_ctx.active_meta = meta;
    (void)cockpit_webui_build_etag(meta.uncompressed_sha256, inst->webui_ctx.active_etag);
    (void)cockpit_webui_build_csp_header(&meta, inst->webui_ctx.active_csp, sizeof(inst->webui_ctx.active_csp));
    inst->webui_ctx.pending_swap = false;
    cockpit_mutex_unlock(&inst->state_lock);

    installer_cleanup(installer, false);
    return ESP_OK;
}

esp_err_t esp_cockpit_frontend_install_abort(
    esp_cockpit_frontend_installer_handle_t installer)
{
    if (installer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    installer_cleanup(installer, true);
    return ESP_OK;
}
