/*
 * Unit tests for configuration defaults and enum parsing.
 * Pins the documented assumptions about default values and transport/SRTP
 * string parsing.
 */

#include "unity.h"
#include "config/config.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

void test_beep_defaults(void)
{
    vu_config_t c = vu_config_defaults();
    TEST_ASSERT_FLOAT_WITHIN(1e-6, -40.0, (float)c.beep.min_level_db);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 0.05, (float)c.beep.min_duration_sec);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 5.0, (float)c.beep.max_duration_sec);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 0.0, (float)c.beep.target_freq_hz);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 50.0, (float)c.beep.freq_tolerance_hz);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, 0.1, (float)c.beep.gap_duration_sec);
}

void test_audio_and_misc_defaults(void)
{
    vu_config_t c = vu_config_defaults();
    TEST_ASSERT_EQUAL_UINT32(16000, c.audio.sample_rate);
    TEST_ASSERT_EQUAL_UINT32(20, c.audio.frame_duration_ms);
    TEST_ASSERT_EQUAL_STRING("PCMU", c.audio.default_codec);
    TEST_ASSERT_EQUAL_STRING("info", c.log_level);
    TEST_ASSERT_FALSE(c.json_output);
    TEST_ASSERT_FALSE(c.tls_verify_server);
    TEST_ASSERT_EQUAL_INT(0, c.account_count);
}

void test_transport_from_string(void)
{
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_TCP, vu_transport_from_string("tcp"));
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_TCP, vu_transport_from_string("TCP"));
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_TLS, vu_transport_from_string("tls"));
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_UDP, vu_transport_from_string("udp"));
    /* Unknown / typo / NULL fall back to UDP. */
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_UDP, vu_transport_from_string("wss"));
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_UDP, vu_transport_from_string(NULL));
}

void test_transport_name_roundtrip(void)
{
    TEST_ASSERT_EQUAL_STRING("udp", vu_transport_name(VU_TRANSPORT_UDP));
    TEST_ASSERT_EQUAL_STRING("tcp", vu_transport_name(VU_TRANSPORT_TCP));
    TEST_ASSERT_EQUAL_STRING("tls", vu_transport_name(VU_TRANSPORT_TLS));
}

void test_srtp_from_string(void)
{
    TEST_ASSERT_EQUAL_INT(VU_SRTP_OPTIONAL, vu_srtp_mode_from_string("optional"));
    TEST_ASSERT_EQUAL_INT(VU_SRTP_MANDATORY, vu_srtp_mode_from_string("mandatory"));
    TEST_ASSERT_EQUAL_INT(VU_SRTP_MANDATORY, vu_srtp_mode_from_string("required"));
    TEST_ASSERT_EQUAL_INT(VU_SRTP_DISABLED, vu_srtp_mode_from_string("disabled"));
    TEST_ASSERT_EQUAL_INT(VU_SRTP_DISABLED, vu_srtp_mode_from_string("bogus"));
    TEST_ASSERT_EQUAL_INT(VU_SRTP_DISABLED, vu_srtp_mode_from_string(NULL));
}

void test_find_account_on_defaults_is_null(void)
{
    vu_config_t c = vu_config_defaults();
    TEST_ASSERT_NULL(vu_config_find_account(&c, "nope"));
}

void test_load_from_string_parses_accounts(void)
{
    const char *json =
        "{\"accounts\":[{\"id\":\"alice\",\"username\":\"1001\","
        "\"password\":\"secret\",\"server\":\"pbx.example.com\","
        "\"port\":5062,\"transport\":\"tls\",\"srtp\":\"mandatory\"}],"
        "\"log_level\":\"debug\"}";

    vu_config_t c;
    TEST_ASSERT_EQUAL_INT(VU_OK, vu_config_load_from_string(&c, json));
    TEST_ASSERT_EQUAL_INT(1, c.account_count);

    const vu_account_config_t *a = vu_config_find_account(&c, "alice");
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_STRING("1001", a->username);
    TEST_ASSERT_EQUAL_STRING("secret", a->password);
    TEST_ASSERT_EQUAL_STRING("pbx.example.com", a->server);
    TEST_ASSERT_EQUAL_UINT16(5062, a->port);
    TEST_ASSERT_EQUAL_INT(VU_TRANSPORT_TLS, a->transport);
    TEST_ASSERT_EQUAL_INT(VU_SRTP_MANDATORY, a->srtp);
    /* Fields not in the document keep their defaults. */
    TEST_ASSERT_EQUAL_STRING("debug", c.log_level);
    TEST_ASSERT_EQUAL_UINT32(16000, c.audio.sample_rate);
}

void test_load_from_string_rejects_bad_json(void)
{
    vu_config_t c;
    TEST_ASSERT_EQUAL_INT(VU_ERR_CONFIG_PARSE, vu_config_load_from_string(&c, "{not json"));
}

void test_load_from_string_null_args(void)
{
    vu_config_t c;
    TEST_ASSERT_EQUAL_INT(VU_ERR_INVALID_ARG, vu_config_load_from_string(&c, NULL));
    TEST_ASSERT_EQUAL_INT(VU_ERR_INVALID_ARG, vu_config_load_from_string(NULL, "{}"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_beep_defaults);
    RUN_TEST(test_audio_and_misc_defaults);
    RUN_TEST(test_transport_from_string);
    RUN_TEST(test_transport_name_roundtrip);
    RUN_TEST(test_srtp_from_string);
    RUN_TEST(test_find_account_on_defaults_is_null);
    RUN_TEST(test_load_from_string_parses_accounts);
    RUN_TEST(test_load_from_string_rejects_bad_json);
    RUN_TEST(test_load_from_string_null_args);
    return UNITY_END();
}
