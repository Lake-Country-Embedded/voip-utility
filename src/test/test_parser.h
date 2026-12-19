/*
 * voip-utility - SIP VoIP Testing Utility
 * Test definition parser
 */

#ifndef VU_TEST_PARSER_H
#define VU_TEST_PARSER_H

#include "util/error.h"
#include <stdbool.h>

/* Maximum values */
#define VU_MAX_TEST_ACTIONS 32
#define VU_MAX_ACTION_VALUE_LEN 256
#define VU_MAX_STEPS 64

/* Action types */
typedef enum {
    VU_ACTION_NONE = 0,
    VU_ACTION_WAIT,           /* Wait N seconds */
    VU_ACTION_SEND_DTMF,      /* Send DTMF digits */
    VU_ACTION_EXPECT_DTMF,    /* Expect DTMF pattern */
    VU_ACTION_PLAY_AUDIO,     /* Play audio file */
    VU_ACTION_RECORD_AUDIO,   /* Start recording */
    VU_ACTION_EXPECT_BEEPS,   /* Expect N beeps */
    VU_ACTION_HANGUP          /* Hangup call */
} vu_action_type_t;

/* Single action */
typedef struct vu_action {
    vu_action_type_t type;
    char value[VU_MAX_ACTION_VALUE_LEN];  /* File path, DTMF digits, etc. */
    int int_value;                         /* Count, timeout, etc. */
    double float_value;                    /* Duration, frequency, etc. */
} vu_action_t;

/* Role configuration (caller or receiver) */
typedef struct vu_role_config {
    char account_id[64];
    char uri[256];           /* Caller only: destination URI */
    bool auto_answer;        /* Receiver only */
    int timeout_sec;         /* Wait timeout */

    vu_action_t actions[VU_MAX_TEST_ACTIONS];
    int action_count;
} vu_role_config_t;

/*
 * Step-based call-flow model (new format). A test is an ordered list of steps,
 * each with its own pass/fail criteria and timing windows. Present when the
 * test JSON has a top-level "steps" array; otherwise the legacy caller/
 * receiver/actions model above is used.
 */
typedef enum {
    VU_STEP_NONE = 0,
    /* Imperative */
    VU_STEP_MAKE_CALL,      /* place a call from caller to uri */
    VU_STEP_ANSWER,         /* answer the target call */
    VU_STEP_HANGUP,         /* hang up the target call */
    VU_STEP_WAIT,           /* pause */
    VU_STEP_SEND_DTMF,      /* send DTMF (optionally spaced) */
    VU_STEP_PLAY_AUDIO,     /* play a WAV into the call */
    VU_STEP_RECORD_AUDIO,   /* start recording the call */
    /* Expectations (carry pass/fail criteria) */
    VU_STEP_EXPECT_STATE,   /* call reaches state within [min_ms,max_ms] */
    VU_STEP_EXPECT_DTMF,    /* DTMF pattern received within timeout */
    VU_STEP_EXPECT_BEEP,    /* N beeps @freq (±tol), cadence, within window */
    VU_STEP_EXPECT_AUDIO,   /* sustained audio >= level for >= duration */
    VU_STEP_EXPECT_HANGUP   /* remote hangs up within [min_ms,max_ms] */
} vu_step_type_t;

/* Which call leg a step acts on. */
typedef enum {
    VU_ROLE_CALLER = 0,
    VU_ROLE_RECEIVER
} vu_step_role_t;

typedef struct vu_step {
    vu_step_type_t type;
    vu_step_role_t role;        /* target leg (default caller) */
    char label[64];             /* optional human label for reporting */

    char str[256];              /* digits / pattern / file / uri / state / outcome */
    int count;                  /* beep count */
    int code;                   /* SIP code for answer/hangup */

    /* timing (milliseconds) */
    int timeout_ms;
    int min_ms;
    int max_ms;
    int window_ms;
    int inter_digit_ms;
    int min_duration_ms;
    int cadence_ms;
    int cadence_tol_ms;

    /* audio / frequency */
    double frequency_hz;
    double tolerance_hz;
    double min_level_db;
    double wait_sec;

    /* send_dtmf: "rfc4733" | "inband" | "info" ("" = the run's default) */
    char dtmf_method[16];
    int dtmf_duration_ms;       /* 0 = the run's default */
} vu_step_t;

/* Complete test definition */
typedef struct vu_test_definition {
    char name[256];
    char description[512];
    int timeout_sec;         /* Overall test timeout */

    vu_role_config_t caller;
    vu_role_config_t receiver;

    /* Step-based format (used when step_count > 0). */
    vu_step_t steps[VU_MAX_STEPS];
    int step_count;

    /* Expected results (legacy format) */
    bool expect_connected;
    int expect_beep_count;
    double expect_beep_freq_hz;
} vu_test_definition_t;

/*
 * Parse test definition from JSON file
 * Returns NULL on error (check vu_get_last_error)
 */
vu_test_definition_t *vu_test_parse_file(const char *path);

/*
 * Free test definition
 */
void vu_test_definition_free(vu_test_definition_t *def);

/*
 * Get action type name
 */
const char *vu_action_type_name(vu_action_type_t type);

/*
 * Get step type name (canonical string).
 */
const char *vu_step_type_name(vu_step_type_t type);

#endif /* VU_TEST_PARSER_H */
