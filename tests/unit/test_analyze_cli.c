/*
 * CLI-level tests for the `analyze` subcommand.
 *
 * Exercises the actual built binary (path from $VU_BIN) end to end: generates
 * WAV fixtures at runtime (no committed audio), runs `voip-utility analyze ...`
 * via popen, and asserts the output, exit codes, and dynamic sample-rate
 * reporting. `analyze` is offline, so this needs no PBX.
 */

#include "unity.h"
#include "wav_fixtures.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static const char *g_bin;

void setUp(void) {}
void tearDown(void) {}

/* Run `<bin> analyze <flags> <path>` capturing stdout+stderr; returns exit code. */
static int run_analyze(const char *flags, const char *path, char *out, size_t outsz)
{
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "'%s' analyze %s '%s' 2>&1", g_bin, flags, path);
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = fread(out, 1, outsz - 1, fp);
    out[n] = '\0';
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Make a temp file path (content written by the caller). */
static void temp_path(char *buf, size_t sz)
{
    char t[] = "/tmp/vu_an_XXXXXX";
    int fd = mkstemp(t);
    if (fd >= 0) close(fd);
    snprintf(buf, sz, "%s", t);
}

static void write_silence_wav(const char *path, uint32_t rate, double sec)
{
    size_t n = (size_t)(rate * sec);
    int16_t *buf = calloc(n, sizeof(int16_t));
    vu_test_write_wav(path, buf, n, rate, 1, 16);
    free(buf);
}

void test_detects_three_beeps(void)
{
    char p[64]; temp_path(p, sizeof(p));
    TEST_ASSERT_EQUAL_INT(0, vu_test_write_beep_wav(p, 3, 1000.0, 200.0, 150.0, 8000));
    char out[8192];
    int rc = run_analyze("-b", p, out, sizeof(out));
    unlink(p);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Detected beeps: 3"), out);
}

void test_detects_single_beep(void)
{
    char p[64]; temp_path(p, sizeof(p));
    vu_test_write_beep_wav(p, 1, 1000.0, 250.0, 150.0, 8000);
    char out[8192];
    int rc = run_analyze("-b", p, out, sizeof(out));
    unlink(p);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Detected beeps: 1"), out);
}

void test_silence_zero_beeps(void)
{
    char p[64]; temp_path(p, sizeof(p));
    write_silence_wav(p, 8000, 1.0);
    char out[8192];
    int rc = run_analyze("-b", p, out, sizeof(out));
    unlink(p);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Detected beeps: 0"), out);
}

/* Dynamic sample rate: a 16 kHz file is reported as 16 kHz (not the old 8k). */
void test_reports_actual_sample_rate(void)
{
    char p[64]; temp_path(p, sizeof(p));
    vu_test_write_beep_wav(p, 3, 1000.0, 200.0, 150.0, 16000);
    char out[8192];
    int rc = run_analyze("-b", p, out, sizeof(out));
    unlink(p);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "16000 Hz"), out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Detected beeps: 3"), out);
}

/* Default (no flag) prints stats including an average frequency near the tone. */
void test_stats_mode(void)
{
    char p[64]; temp_path(p, sizeof(p));
    int16_t buf[8000];
    vu_test_gen_sine(buf, 8000, 1000.0, 8000, 0.8);   /* 1 s @1000 Hz */
    vu_test_write_wav(p, buf, 8000, 8000, 1, 16);
    char out[8192];
    int rc = run_analyze("", p, out, sizeof(out));    /* no flag -> stats */
    unlink(p);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Audio statistics"), out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Average frequency"), out);
}

void test_missing_file_exit_1(void)
{
    char out[2048];
    int rc = run_analyze("-b", "/tmp/vu_does_not_exist_zzz.wav", out, sizeof(out));
    TEST_ASSERT_EQUAL_INT(1, rc);
}

/* Hardened reader: a stereo file is rejected cleanly (exit 1), not mis-read. */
void test_unsupported_format_exit_1(void)
{
    char p[64]; temp_path(p, sizeof(p));
    int16_t buf[4000];
    for (size_t i = 0; i < 4000; i++) buf[i] = 500;
    vu_test_write_wav(p, buf, 4000, 16000, 2 /* stereo */, 16);
    char out[2048];
    int rc = run_analyze("-b", p, out, sizeof(out));
    unlink(p);
    TEST_ASSERT_EQUAL_INT(1, rc);
}

int main(void)
{
    g_bin = getenv("VU_BIN");
    if (!g_bin) g_bin = "voip-utility";

    UNITY_BEGIN();
    RUN_TEST(test_detects_three_beeps);
    RUN_TEST(test_detects_single_beep);
    RUN_TEST(test_silence_zero_beeps);
    RUN_TEST(test_reports_actual_sample_rate);
    RUN_TEST(test_stats_mode);
    RUN_TEST(test_missing_file_exit_1);
    RUN_TEST(test_unsupported_format_exit_1);
    return UNITY_END();
}
