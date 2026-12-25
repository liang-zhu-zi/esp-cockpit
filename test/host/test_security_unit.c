#include <string.h>
#include "unity.h"
#include "esp_cockpit_internal.h"
#include "esp_cockpit_test_fi.h"
#include "mock_store.h"
#include "security/esp_cockpit_audit.h"
#include "security/esp_cockpit_ecwp.h"
#include "security/esp_cockpit_session.h"

extern const uint8_t esp_cockpit_weak_passwords_ecwp_host[];
extern const size_t esp_cockpit_weak_passwords_ecwp_host_len;

void setUp(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
}

void tearDown(void)
{
    esp_cockpit_test_fi_reset();
    cockpit_osal_host_set_mock_time_us(false, 0);
}

static void test_password_normalize_rules(void)
{
    char out[COCKPIT_PASSWORD_MAX_LEN + 1u];
    size_t out_len = 0u;

    /* Trim outer spaces while preserving inner spaces. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_password_normalize("   hello world!   ", 18u, out, &out_len));
    TEST_ASSERT_EQUAL_size_t(12u, out_len);
    TEST_ASSERT_EQUAL_STRING("hello world!", out);

    /* Reject < 12 bytes after trimming. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_password_normalize("  12345678901  ", 15u, out, &out_len));

    /* Reject > 128 bytes. */
    char too_long[130];
    memset(too_long, 'a', 129u);
    too_long[129] = '\0';
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_password_normalize(too_long, 129u, out, &out_len));

    /* Reject non-printable ASCII. */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_password_normalize("abcdef\tghijkl", 13u, out, &out_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_password_normalize("abcdefghijk\x7f", 12u, out, &out_len));
}

static void test_ecwp_v1_reference_vectors(void)
{
    struct vec {
        const char *word;
        bool expect_weak;
    };
    static const struct vec k_vecs[] = {
        { "q1w2e3r4t5y6", true },
        { "Q1W2E3R4T5Y6", true },      /* ASCII lowercase folding */
        { "pe#5gz29ptzmse", true },    /* Leading/inner '#' preserved */
        { "password123456", true },
        { "123456789012", true },
        { "letmein12345", false },
        { "CorrectHorseBatteryStaple#99", false },
    };

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_ecwp_validate_table(
        esp_cockpit_weak_passwords_ecwp_host,
        esp_cockpit_weak_passwords_ecwp_host_len));

    for (size_t i = 0u; i < sizeof(k_vecs) / sizeof(k_vecs[0]); i++) {
        bool weak = !k_vecs[i].expect_weak;
        TEST_ASSERT_EQUAL(ESP_OK, cockpit_ecwp_is_weak_password(
            esp_cockpit_weak_passwords_ecwp_host,
            esp_cockpit_weak_passwords_ecwp_host_len,
            k_vecs[i].word,
            strlen(k_vecs[i].word),
            &weak));
        TEST_ASSERT_EQUAL(k_vecs[i].expect_weak, weak);
    }

    /* Corrupted magic / truncated table must fail. */
    uint8_t bad[16] = {0};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, cockpit_ecwp_validate_table(bad, sizeof(bad)));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, cockpit_ecwp_validate_table(esp_cockpit_weak_passwords_ecwp_host, 10u));
}

static void test_audit_ring_coalesce_and_fi05_power_loss(void)
{
    mock_store_t ms;
    mock_store_init(&ms);
    cockpit_store_ops_t ops = mock_store_ops(&ms);

    cockpit_audit_ctx_t actx;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_init(&actx, &ops, 4u));

    /* Consecutive login failures within 60 s coalesce onto the same record. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&actx, ESP_COCKPIT_AUDIT_LOGIN_FAILURE, false, true, 1700000000, 1000000));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&actx, ESP_COCKPIT_AUDIT_LOGIN_FAILURE, false, true, 1700000010, 11000000));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&actx, ESP_COCKPIT_AUDIT_LOGIN_FAILURE, false, true, 1700000020, 21000000));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_flush(&actx));

    esp_cockpit_audit_entry_t entries[8];
    size_t count = 0u;
    uint64_t dropped = 0u;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_read_entries(&actx, 0u, entries, 8u, &count, &dropped));
    TEST_ASSERT_EQUAL_size_t(1u, count);
    TEST_ASSERT_EQUAL_UINT64(0u, dropped);
    TEST_ASSERT_EQUAL_UINT32(3u, entries[0].aggregated_count);

    /* Fill past capacity 4 to test ring overwrite and dropped counter. */
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_record(&actx, ESP_COCKPIT_AUDIT_LOGIN_SUCCESS, true, false, 0, 70000000 + i * 1000000));
    }
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_read_entries(&actx, 0u, entries, 8u, &count, &dropped));
    TEST_ASSERT_EQUAL_size_t(4u, count);
    TEST_ASSERT_EQUAL_UINT64(2u, dropped);
    TEST_ASSERT_EQUAL_UINT64(3u, entries[0].record_seq);
    TEST_ASSERT_EQUAL_UINT64(6u, entries[3].record_seq);

    /* FI-05: simulate crash after writing slot aud_0002 before aud_meta commit. */
    esp_cockpit_test_fi_arm_countdown(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_AUDIT_WRITE,
        0u,
        true);
    TEST_ASSERT_EQUAL(ESP_FAIL, cockpit_audit_record(&actx, ESP_COCKPIT_AUDIT_CERT_ROTATED, true, false, 0, 80000000));

    /* Reboot and re-init against store: self-heals next_seq, dropped, and boot_id from CRC slots. */
    cockpit_audit_ctx_t actx2;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_init(&actx2, &ops, 4u));
    TEST_ASSERT_EQUAL_UINT64(8u, actx2.next_seq);
    TEST_ASSERT_EQUAL_UINT64(3u, actx2.dropped);
    TEST_ASSERT_EQUAL_UINT32(2u, actx2.boot_id);

    /* FI-05: simulate crash during factory_reset after step 1 (rst_pend=1, kdf_cred erased). */
    const uint8_t kdf_dummy[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t cert_dummy[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
    TEST_ASSERT_EQUAL(ESP_OK, ops.set_blob(ops.ctx, "kdf_cred", kdf_dummy, sizeof(kdf_dummy)));
    TEST_ASSERT_EQUAL(ESP_OK, ops.set_blob(ops.ctx, "cert_a", cert_dummy, sizeof(cert_dummy)));
    TEST_ASSERT_EQUAL(ESP_OK, ops.commit(ops.ctx));

    esp_cockpit_test_fi_arm_countdown(
        ESP_COCKPIT_FI_NVS_COMMIT_POWER_LOSS,
        ESP_COCKPIT_FI_NVS_FACTORY_RESET,
        0u,
        true);
    TEST_ASSERT_EQUAL(ESP_FAIL, cockpit_audit_factory_reset_wipe(&actx2, false, 0, 90000000));
    TEST_ASSERT_FALSE(mock_store_has_key(&ms, "kdf_cred"));
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, "rst_pend"));
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, "cert_a"));

    /* Reboot completes factory reset cleanup and writes initial FACTORY_RESET audit record. */
    cockpit_audit_ctx_t actx3;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_init(&actx3, &ops, 4u));
    TEST_ASSERT_FALSE(mock_store_has_key(&ms, "rst_pend"));
    TEST_ASSERT_TRUE(mock_store_has_key(&ms, "cert_a"));
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_audit_read_entries(&actx3, 0u, entries, 8u, &count, &dropped));
    TEST_ASSERT_EQUAL_size_t(1u, count);
    TEST_ASSERT_EQUAL_UINT64(1u, entries[0].record_seq);
    TEST_ASSERT_EQUAL(ESP_COCKPIT_AUDIT_FACTORY_RESET, entries[0].event_type);
}

static void test_session_lru_expiry_and_cooldown(void)
{
    cockpit_session_mgr_t mgr;
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_mgr_init(&mgr, 2u, 10u, 60000u, 5000u));

    char s1[65], c1[65], s2[65], c2[65], s3[65], c3[65], ev[65], csrf_out[65];
    bool evicted = false;
    int64_t t = 1000000;

    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&mgr, t, s1, c1, &evicted, ev));
    TEST_ASSERT_FALSE(evicted);
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&mgr, t + 1000, s2, c2, &evicted, ev));
    TEST_ASSERT_FALSE(evicted);

    /* Touch s1 so s2 becomes LRU. */
    TEST_ASSERT_TRUE(cockpit_session_validate(&mgr, s1, 64u, true, t + 2000, csrf_out));
    TEST_ASSERT_TRUE(cockpit_session_verify_csrf(c1, csrf_out, 64u));

    /* Creating s3 evicts s2. */
    TEST_ASSERT_EQUAL(ESP_OK, cockpit_session_create(&mgr, t + 3000, s3, c3, &evicted, ev));
    TEST_ASSERT_TRUE(evicted);
    TEST_ASSERT_EQUAL_STRING(s2, ev);
    TEST_ASSERT_FALSE(cockpit_session_validate(&mgr, s2, 64u, false, t + 4000, NULL));

    /* renew_idle = false does not extend idle deadline (30 min). */
    TEST_ASSERT_TRUE(cockpit_session_validate(&mgr, s1, 64u, false, t + COCKPIT_SESSION_IDLE_US - 1000, NULL));
    TEST_ASSERT_FALSE(cockpit_session_validate(&mgr, s1, 64u, false, t + 2000 + COCKPIT_SESSION_IDLE_US, NULL));

    /* Absolute expiry (24 h) kills even an actively renewed session. */
    for (int64_t step = 0; step < COCKPIT_SESSION_ABSOLUTE_US; step += 20LL * 60LL * 1000000LL) {
        (void)cockpit_session_validate(&mgr, s3, 64u, true, t + 3000 + step, NULL);
    }
    TEST_ASSERT_FALSE(cockpit_session_validate(&mgr, s3, 64u, true, t + 3000 + COCKPIT_SESSION_ABSOLUTE_US, NULL));

    /* Progressive non-blocking login cooldown: 3 free failures, 4th triggers 500 ms. */
    int64_t lt = 10000000;
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(cockpit_login_allow_attempt(&mgr, lt));
        cockpit_login_record_failure(&mgr, lt);
        lt += 10000;
    }
    TEST_ASSERT_TRUE(cockpit_login_allow_attempt(&mgr, lt));
    cockpit_login_record_failure(&mgr, lt);
    TEST_ASSERT_FALSE(cockpit_login_allow_attempt(&mgr, lt + 200000));
    TEST_ASSERT_TRUE(cockpit_login_allow_attempt(&mgr, lt + 500000));
    cockpit_login_record_success(&mgr);
    TEST_ASSERT_TRUE(cockpit_login_allow_attempt(&mgr, lt + 501000));

    cockpit_session_mgr_deinit(&mgr);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_password_normalize_rules);
    RUN_TEST(test_ecwp_v1_reference_vectors);
    RUN_TEST(test_audit_ring_coalesce_and_fi05_power_loss);
    RUN_TEST(test_session_lru_expiry_and_cooldown);
    return UNITY_END();
}
