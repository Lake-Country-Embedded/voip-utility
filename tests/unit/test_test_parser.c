/*
 * Unit tests for the JSON test-definition parser.
 * Pins the schema defaults, action-name aliases, and the action cap.
 */

#include "unity.h"
#include "test/test_parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

/* Write json to a temp file and parse it; caller frees the returned def. */
static vu_test_definition_t *parse_json(const char *json)
{
    char tmpl[] = "/tmp/vu_test_XXXXXX";
    int fd = mkstemp(tmpl);
    TEST_ASSERT_TRUE(fd >= 0);
    ssize_t n = write(fd, json, strlen(json));
    TEST_ASSERT_EQUAL_INT((ssize_t)strlen(json), n);
    close(fd);

    vu_test_definition_t *def = vu_test_parse_file(tmpl);
    unlink(tmpl);
    return def;
}

void test_minimal_defaults(void)
{
    vu_test_definition_t *def = parse_json("{}");
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_EQUAL_STRING("Unnamed Test", def->name);
    TEST_ASSERT_EQUAL_INT(60, def->timeout_sec);
    TEST_ASSERT_TRUE(def->expect_connected);      /* default true even absent */
    TEST_ASSERT_EQUAL_INT(0, def->expect_beep_count);
    TEST_ASSERT_EQUAL_INT(0, def->caller.action_count);
    TEST_ASSERT_EQUAL_INT(0, def->receiver.action_count);
    vu_test_definition_free(def);
}

void test_basic_fields(void)
{
    const char *json =
        "{ \"name\": \"My Test\", \"timeout\": 30,"
        "  \"caller\": { \"account\": \"ext1\", \"uri\": \"sip:2@h\","
        "    \"actions\": [ {\"action\":\"send_dtmf\",\"digits\":\"123\"},"
        "                   {\"action\":\"hangup\",\"code\":486} ] },"
        "  \"receiver\": { \"account\": \"ext2\", \"auto_answer\": true },"
        "  \"expect\": { \"connected\": true, \"beep_count\": 2 } }";
    vu_test_definition_t *def = parse_json(json);
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_EQUAL_STRING("My Test", def->name);
    TEST_ASSERT_EQUAL_INT(30, def->timeout_sec);
    TEST_ASSERT_EQUAL_STRING("ext1", def->caller.account_id);
    TEST_ASSERT_EQUAL_STRING("sip:2@h", def->caller.uri);
    TEST_ASSERT_TRUE(def->receiver.auto_answer);
    TEST_ASSERT_EQUAL_INT(2, def->expect_beep_count);

    TEST_ASSERT_EQUAL_INT(2, def->caller.action_count);
    TEST_ASSERT_EQUAL_INT(VU_ACTION_SEND_DTMF, def->caller.actions[0].type);
    TEST_ASSERT_EQUAL_STRING("123", def->caller.actions[0].value);
    TEST_ASSERT_EQUAL_INT(VU_ACTION_HANGUP, def->caller.actions[1].type);
    TEST_ASSERT_EQUAL_INT(486, def->caller.actions[1].int_value);
    vu_test_definition_free(def);
}

void test_action_aliases(void)
{
    const char *json =
        "{ \"caller\": { \"actions\": ["
        "   {\"action\":\"play\",\"file\":\"a.wav\"},"
        "   {\"action\":\"record\",\"file\":\"b.wav\"} ] } }";
    vu_test_definition_t *def = parse_json(json);
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_EQUAL_INT(2, def->caller.action_count);
    TEST_ASSERT_EQUAL_INT(VU_ACTION_PLAY_AUDIO, def->caller.actions[0].type);
    TEST_ASSERT_EQUAL_INT(VU_ACTION_RECORD_AUDIO, def->caller.actions[1].type);
    /* canonical names */
    TEST_ASSERT_EQUAL_STRING("play_audio", vu_action_type_name(VU_ACTION_PLAY_AUDIO));
    TEST_ASSERT_EQUAL_STRING("record_audio", vu_action_type_name(VU_ACTION_RECORD_AUDIO));
    vu_test_definition_free(def);
}

void test_action_cap(void)
{
    /* Build 40 wait actions; parser must cap at VU_MAX_TEST_ACTIONS (32). */
    char json[4096];
    size_t off = 0;
    off += (size_t)snprintf(json + off, sizeof(json) - off,
                            "{ \"caller\": { \"actions\": [");
    for (int i = 0; i < 40; i++) {
        off += (size_t)snprintf(json + off, sizeof(json) - off,
                                "%s{\"action\":\"wait\",\"seconds\":1}",
                                i ? "," : "");
    }
    snprintf(json + off, sizeof(json) - off, "] } }");

    vu_test_definition_t *def = parse_json(json);
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_EQUAL_INT(VU_MAX_TEST_ACTIONS, def->caller.action_count);
    vu_test_definition_free(def);
}

void test_steps_schema(void)
{
    const char *json =
        "{ \"name\": \"Flow\","
        "  \"caller\": { \"account\": \"a\", \"uri\": \"sip:x\" },"
        "  \"receiver\": { \"account\": \"b\", \"auto_answer\": true },"
        "  \"steps\": ["
        "    {\"action\":\"make_call\",\"expect\":\"accepted\",\"timeout_ms\":8000},"
        "    {\"action\":\"expect_state\",\"state\":\"connected\",\"max_ms\":3000},"
        "    {\"action\":\"play_audio\",\"role\":\"receiver\",\"file\":\"b.wav\"},"
        "    {\"action\":\"expect_beep\",\"count\":3,\"frequency\":1000,\"tolerance\":150,\"cadence_ms\":1000},"
        "    {\"action\":\"send_dtmf\",\"digits\":\"12\",\"inter_digit_ms\":200,"
        "     \"method\":\"info\",\"duration_ms\":250},"
        "    {\"action\":\"expect_hangup\",\"min_ms\":1000,\"max_ms\":9000} ] }";
    vu_test_definition_t *def = parse_json(json);
    TEST_ASSERT_NOT_NULL(def);
    TEST_ASSERT_EQUAL_INT(6, def->step_count);

    TEST_ASSERT_EQUAL_INT(VU_STEP_MAKE_CALL, def->steps[0].type);
    TEST_ASSERT_EQUAL_STRING("accepted", def->steps[0].str);
    TEST_ASSERT_EQUAL_INT(8000, def->steps[0].timeout_ms);

    TEST_ASSERT_EQUAL_INT(VU_STEP_EXPECT_STATE, def->steps[1].type);
    TEST_ASSERT_EQUAL_STRING("connected", def->steps[1].str);
    TEST_ASSERT_EQUAL_INT(3000, def->steps[1].max_ms);

    TEST_ASSERT_EQUAL_INT(VU_STEP_PLAY_AUDIO, def->steps[2].type);
    TEST_ASSERT_EQUAL_INT(VU_ROLE_RECEIVER, def->steps[2].role);
    TEST_ASSERT_EQUAL_STRING("b.wav", def->steps[2].str);

    TEST_ASSERT_EQUAL_INT(VU_STEP_EXPECT_BEEP, def->steps[3].type);
    TEST_ASSERT_EQUAL_INT(3, def->steps[3].count);
    TEST_ASSERT_FLOAT_WITHIN(0.1, 1000.0, def->steps[3].frequency_hz);
    TEST_ASSERT_FLOAT_WITHIN(0.1, 150.0, def->steps[3].tolerance_hz);
    TEST_ASSERT_EQUAL_INT(1000, def->steps[3].cadence_ms);

    TEST_ASSERT_EQUAL_INT(VU_STEP_SEND_DTMF, def->steps[4].type);
    TEST_ASSERT_EQUAL_STRING("12", def->steps[4].str);
    TEST_ASSERT_EQUAL_INT(200, def->steps[4].inter_digit_ms);
    TEST_ASSERT_EQUAL_STRING("info", def->steps[4].dtmf_method);
    TEST_ASSERT_EQUAL_INT(250, def->steps[4].dtmf_duration_ms);

    TEST_ASSERT_EQUAL_INT(VU_STEP_EXPECT_HANGUP, def->steps[5].type);
    TEST_ASSERT_EQUAL_INT(1000, def->steps[5].min_ms);
    TEST_ASSERT_EQUAL_INT(9000, def->steps[5].max_ms);

    /* Legacy fields remain usable / defaulted. */
    TEST_ASSERT_EQUAL_STRING("a", def->caller.account_id);
    TEST_ASSERT_TRUE(def->receiver.auto_answer);
    vu_test_definition_free(def);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_minimal_defaults);
    RUN_TEST(test_basic_fields);
    RUN_TEST(test_action_aliases);
    RUN_TEST(test_action_cap);
    RUN_TEST(test_steps_schema);
    return UNITY_END();
}
