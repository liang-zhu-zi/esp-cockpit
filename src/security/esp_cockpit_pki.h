#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_cockpit.h"
#include "security/esp_cockpit_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COCKPIT_CERT_META_BYTES    16u
#define COCKPIT_CERT_MAX_PEM_BYTES 4096u
#define COCKPIT_KEY_MAX_PEM_BYTES  2048u

#define COCKPIT_PKI_KEY_META "cert_meta"
#define COCKPIT_PKI_KEY_CA   "cert_a"
#define COCKPIT_PKI_KEY_CB   "cert_b"
#define COCKPIT_PKI_KEY_KA   "key_a"
#define COCKPIT_PKI_KEY_KB   "key_b"
#define COCKPIT_PKI_KEY_PEND "pend_key"

/* Encode/decode 16-byte cert_meta with CRC32. */
void cockpit_pki_encode_cert_meta(
    uint8_t active_slot,
    uint32_t generation,
    uint8_t out[COCKPIT_CERT_META_BYTES]);

bool cockpit_pki_decode_cert_meta(
    const uint8_t in[COCKPIT_CERT_META_BYTES],
    uint8_t *out_active_slot,
    uint32_t *out_generation);

/* Power-loss-safe A/B dual-slot promotion (3 commits with FI-05 hook points). */
esp_err_t cockpit_pki_promote_cert_ab(
    const cockpit_store_ops_t *store,
    const uint8_t *cert_pem,
    size_t cert_len,
    const uint8_t *key_pem,
    size_t key_len);

/* Parse cert chain PEM and populate esp_cockpit_cert_info_t (no verification against CA). */
esp_err_t cockpit_pki_parse_cert_info(
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    bool time_trusted,
    uint32_t expiry_warning_days,
    int64_t now_utc_sec,
    esp_cockpit_cert_info_t *out_info);

/* Recompute cert_info time flags and https_locked under inst->state_lock.
 * Resets cert_expired_notified when the certificate is no longer expired;
 * lifecycle task sets cert_expired_notified after dispatching the event. */
void cockpit_pki_refresh_time_status_locked(
    esp_cockpit_handle_t inst,
    int64_t now_utc_sec);

/* Load active identity (NVS A/B slot preferred, falling back to config.tls.initial_*).
 * Automatically clears any stale pend_key matching the active certificate's public key.
 * Caller frees non-NULL *out_cert_pem / *out_key_pem via cockpit_zeroize + cockpit_free. */
esp_err_t cockpit_pki_load_active_identity(
    esp_cockpit_handle_t inst,
    uint8_t **out_cert_pem,
    size_t *out_cert_len,
    uint8_t **out_key_pem,
    size_t *out_key_len);

/* Generate ECDSA P-256 pending key (or idempotently reuse existing pend_key if reuse_pending==true)
 * and emit SHA-256 PKCS#10 CSR PEM with CN and DNS SAN set to device_hostname. */
esp_err_t cockpit_pki_generate_csr(
    esp_cockpit_handle_t inst,
    bool reuse_pending,
    char *out_csr_pem,
    size_t csr_capacity,
    size_t *out_csr_len);

/* Validate candidate certificate chain against ca_bundle_pem, device_hostname DNS SAN,
 * non-CA leaf, explicit ServerAuth EKU, pending key match, and not_after > not_before.
 * Atomically promotes into NVS A/B slots and records cert_rotated audit event. */
esp_err_t cockpit_pki_import_certificate_ex(
    esp_cockpit_handle_t inst,
    const uint8_t *cert_pem,
    size_t cert_pem_len,
    bool authenticated_admin);

esp_err_t cockpit_pki_import_certificate(
    esp_cockpit_handle_t inst,
    const uint8_t *cert_pem,
    size_t cert_pem_len);

#ifdef __cplusplus
}
#endif
