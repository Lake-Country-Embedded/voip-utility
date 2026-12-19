/*
 * voip-utility - SIP VoIP Testing Utility
 * Test execution engine implementation
 */

#include "test/test_engine.h"
#include "test/test_parser.h"
#include "test/condition_eval.h"
#include "test/action_executor.h"
#include "core/sip_ua.h"
#include "core/account.h"
#include "core/call.h"
#include "core/dtmf.h"
#include "core/media.h"
#include "core/event_bus.h"
#include "core/media_tap.h"
#include "audio/analyzer.h"
#include "audio/beep_detector.h"
#include "util/log.h"
#include "util/time_util.h"
#include "util/json_output.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int vu_is_running(void);

struct vu_test_engine {
    const vu_config_t *config;
    uint16_t sip_port;
    const char *codecs;
    vu_test_definition_t *test_def;
    vu_test_result_t result;

    vu_account_manager_t acc_mgr;
    vu_call_manager_t call_mgr;

    vu_account_t *caller_account;
    vu_account_t *receiver_account;
    vu_call_t *caller_call;
    vu_call_t *receiver_call;

    int caller_action_index;
    int receiver_action_index;
    uint64_t test_start_time_ms;

    /* Step-engine state (used when the test uses the "steps" format). */
    vu_event_bus_t *bus;
    vu_media_tap_t *tap;
};

const char *vu_test_status_name(vu_test_status_t status)
{
    switch (status) {
    case VU_TEST_PENDING:  return "pending";
    case VU_TEST_RUNNING:  return "running";
    case VU_TEST_PASSED:   return "passed";
    case VU_TEST_FAILED:   return "failed";
    case VU_TEST_TIMEOUT:  return "timeout";
    case VU_TEST_ERROR:    return "error";
    default:               return "unknown";
    }
}

/* Callback for incoming calls */
static vu_test_engine_t *g_engine = NULL;

static void on_incoming_call(int call_id, const char *from_uri, const char *to_uri)
{
    if (!g_engine) return;

    VU_LOG_INFO("Test: Incoming call from %s to %s", from_uri, to_uri);

    vu_call_t *call = vu_call_find_by_pjsua_id(&g_engine->call_mgr, call_id);
    if (!call) {
        pjsua_call_info ci;
        pjsua_call_get_info(call_id, &ci);
        call = vu_call_on_incoming(&g_engine->call_mgr, call_id, &ci);
    }

    if (call && g_engine->test_def) {
        g_engine->receiver_call = call;

        if (g_engine->test_def->receiver.auto_answer) {
            VU_LOG_INFO("Test: Auto-answering call");
            vu_call_answer(call, 200);
        }
    }
}

static void on_dtmf_digit(int call_id, char digit, int duration_ms,
                          vu_dtmf_method_t method)
{
    if (!g_engine) return;

    vu_call_t *call = vu_call_find_by_pjsua_id(&g_engine->call_mgr, call_id);
    if (call) {
        vu_call_on_dtmf_digit(call, digit, duration_ms, method);
    }
}

/* ---------------------------------------------------------------------------
 * Step-engine (new "steps" format): PJSUA callbacks push events onto the bus,
 * and the step loop drains them through condition_eval criteria.
 * ------------------------------------------------------------------------- */

static int map_call_state(int pjsip_state)
{
    switch (pjsip_state) {
    case PJSIP_INV_STATE_CALLING:      return VU_CS_CALLING;
    case PJSIP_INV_STATE_INCOMING:     return VU_CS_CALLING;
    case PJSIP_INV_STATE_EARLY:        return VU_CS_RINGING;
    case PJSIP_INV_STATE_CONNECTING:   return VU_CS_CALLING;
    case PJSIP_INV_STATE_CONFIRMED:    return VU_CS_CONNECTED;
    case PJSIP_INV_STATE_DISCONNECTED: return VU_CS_DISCONNECTED;
    default:                           return VU_CS_IDLE;
    }
}

static void eng_on_call_state(int call_id, int state, int code, const char *reason)
{
    (void)reason;
    if (!g_engine || !g_engine->bus) return;
    int cs = map_call_state(state);

    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_CALL_STATE;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.call_state.state = cs;
    e.u.call_state.last_status = code;
    vu_event_bus_push(g_engine->bus, &e);

    if (cs == VU_CS_DISCONNECTED) {
        vu_event_t end;
        memset(&end, 0, sizeof(end));
        end.type = VU_EV_CALL_ENDED;
        end.call_id = call_id;
        end.ts_ms = e.ts_ms;
        end.u.ended.code = code;
        vu_event_bus_push(g_engine->bus, &end);
    }
}

static void eng_on_media_state(int call_id, int media_status)
{
    if (!g_engine || !g_engine->bus) return;
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_MEDIA_STATE;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.media_state.media_status = media_status;
    vu_event_bus_push(g_engine->bus, &e);
}

static void eng_on_dtmf(int call_id, char digit, int duration_ms,
                        vu_dtmf_method_t method)
{
    if (!g_engine) return;
    vu_call_t *call = vu_call_find_by_pjsua_id(&g_engine->call_mgr, call_id);
    if (call) vu_call_on_dtmf_digit(call, digit, duration_ms, method);   /* keep buffer too */

    if (!g_engine->bus) return;
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_DTMF;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.dtmf.digit = digit;
    e.u.dtmf.duration_ms = duration_ms;
    vu_event_bus_push(g_engine->bus, &e);
}

static void eng_on_incoming(int call_id, const char *from_uri, const char *to_uri)
{
    if (!g_engine) return;

    vu_call_t *call = vu_call_find_by_pjsua_id(&g_engine->call_mgr, call_id);
    if (!call) {
        pjsua_call_info ci;
        pjsua_call_get_info(call_id, &ci);
        call = vu_call_on_incoming(&g_engine->call_mgr, call_id, &ci);
    }
    if (!call) return;
    g_engine->receiver_call = call;

    if (g_engine->bus) {
        vu_event_t e;
        memset(&e, 0, sizeof(e));
        e.type = VU_EV_INCOMING_CALL;
        e.call_id = call_id;
        e.ts_ms = vu_time_now_ms();
        strncpy(e.u.incoming.from, from_uri ? from_uri : "", sizeof(e.u.incoming.from) - 1);
        strncpy(e.u.incoming.to, to_uri ? to_uri : "", sizeof(e.u.incoming.to) - 1);
        vu_event_bus_push(g_engine->bus, &e);
    }

    if (g_engine->test_def && g_engine->test_def->receiver.auto_answer) {
        VU_LOG_INFO("Test: auto-answering incoming call");
        vu_call_answer(call, 200);
    }
}

static bool is_expectation_step(vu_step_type_t t)
{
    return t == VU_STEP_EXPECT_STATE || t == VU_STEP_EXPECT_DTMF ||
           t == VU_STEP_EXPECT_BEEP  || t == VU_STEP_EXPECT_AUDIO ||
           t == VU_STEP_EXPECT_HANGUP;
}

/* vu_call_state_t -> vu_call_status_t (event-space). */
static int map_vu_call_state(vu_call_state_t s)
{
    switch (s) {
    case VU_CALL_STATE_CALLING:      return VU_CS_CALLING;
    case VU_CALL_STATE_EARLY:        return VU_CS_RINGING;
    case VU_CALL_STATE_CONNECTING:   return VU_CS_CALLING;
    case VU_CALL_STATE_CONFIRMED:    return VU_CS_CONNECTED;
    case VU_CALL_STATE_DISCONNECTED: return VU_CS_DISCONNECTED;
    default:                         return VU_CS_IDLE;
    }
}

/* expect_state "state" string -> vu_call_status_t (mirrors condition_eval). */
static int status_from_name(const char *s)
{
    if (!s) return VU_CS_CONNECTED;
    if (strcmp(s, "connected") == 0) return VU_CS_CONNECTED;
    if (strcmp(s, "ringing") == 0)   return VU_CS_RINGING;
    if (strcmp(s, "calling") == 0)   return VU_CS_CALLING;
    if (strcmp(s, "idle") == 0 || strcmp(s, "disconnected") == 0) return VU_CS_DISCONNECTED;
    return VU_CS_CONNECTED;
}

/* Discard queued events so an expectation only sees events from now on. */
static void flush_bus(vu_test_engine_t *engine)
{
    vu_event_t ev;
    while (vu_event_bus_try_pop(engine->bus, &ev)) { /* drop */ }
}

/* Lazily create + attach the live analysis tap to the caller call. */
static void ensure_caller_tap(vu_test_engine_t *engine)
{
    if (engine->tap || !engine->caller_call) return;

    vu_beep_config_t bc = engine->config->beep;
    engine->tap = vu_media_tap_create(engine->bus, 16000, 512, &bc,
                                      engine->caller_call->pjsua_id);
    if (!engine->tap) {
        VU_LOG_WARN("Test: failed to create analysis tap");
        return;
    }
    for (int i = 0; i < 30 && vu_is_running(); i++) {
        if (vu_media_start_tap(engine->caller_call, engine->tap) == VU_OK) {
            VU_LOG_INFO("Test: analysis tap attached");
            return;
        }
        vu_sleep_ms(100);   /* wait for media to become active */
    }
    VU_LOG_WARN("Test: could not attach analysis tap (no active media)");
}

/* Run an expectation criterion, draining events until it resolves or its
 * deadline passes. Returns true on pass; fills reason_out/actual_out. */
static bool run_expectation(vu_test_engine_t *engine, const vu_step_t *st,
                            int call_id, uint64_t overall_deadline,
                            char *reason_out, size_t reason_sz, double *actual_out)
{
    flush_bus(engine);

    uint64_t start = vu_time_now_ms();
    vu_criterion_t *c = vu_criterion_create(st, call_id, start);
    if (!c) {
        snprintf(reason_out, reason_sz, "internal: step is not an expectation");
        return false;
    }
    uint64_t dl = vu_criterion_deadline(c);
    if (dl > overall_deadline) dl = overall_deadline;

    vu_crit_status_t vs = vu_criterion_status(c, vu_time_now_ms());
    while (vs == VU_CRIT_PENDING && vu_is_running()) {
        uint64_t now = vu_time_now_ms();
        if (now >= dl) break;
        int wait_ms = (int)(dl - now);
        if (wait_ms > 100) wait_ms = 100;

        vu_event_t ev;
        if (vu_event_bus_wait(engine->bus, wait_ms, &ev)) {
            vu_criterion_on_event(c, &ev, vu_time_now_ms());
        }
        vs = vu_criterion_status(c, vu_time_now_ms());
    }
    vs = vu_criterion_status(c, vu_time_now_ms());

    strncpy(reason_out, vu_criterion_reason(c), reason_sz - 1);
    reason_out[reason_sz - 1] = '\0';
    *actual_out = vu_criterion_actual_ms(c);

    if (st->type == VU_STEP_EXPECT_BEEP && vs == VU_CRIT_PASSED) {
        engine->result.beeps_detected = st->count;
    }
    vu_criterion_destroy(c);
    return vs == VU_CRIT_PASSED;
}

/* Execute the ordered step list, recording per-step pass/fail + timing. */
static void run_steps(vu_test_engine_t *engine)
{
    vu_test_definition_t *def = engine->test_def;
    uint64_t overall_ms = (uint64_t)(def->timeout_sec > 0 ? def->timeout_sec : 60) * 1000;
    uint64_t overall_deadline = engine->test_start_time_ms + overall_ms;

    bool all_passed = true;
    int failed = 0;

    for (int i = 0; i < def->step_count && vu_is_running(); i++) {
        vu_step_t *st = &def->steps[i];
        const char *tname = vu_step_type_name(st->type);

        char label[128];
        snprintf(label, sizeof(label), "%s%s%s", tname,
                 st->label[0] ? " " : "", st->label);
        VU_LOG_INFO("Step %d/%d: %s", i + 1, def->step_count, label);
        vu_json_output(vu_json_event_step_started(label));

        vu_call_t *target = (st->role == VU_ROLE_RECEIVER)
                            ? engine->receiver_call : engine->caller_call;

        bool ok = true;
        char reason[192] = "";
        double actual = 0;

        if (st->type == VU_STEP_MAKE_CALL) {
            vu_call_t *newc = NULL;
            vu_error_t e = vu_action_execute(&engine->call_mgr, engine->caller_account,
                                             def->caller.uri, st, NULL, &newc);
            if (e != VU_OK || !newc) {
                ok = false;
                snprintf(reason, sizeof(reason), "make_call failed: %s", vu_get_last_error()->message);
            } else {
                engine->caller_call = newc;
                ok = run_expectation(engine, st, newc->pjsua_id, overall_deadline,
                                     reason, sizeof(reason), &actual);
                if (ok && strcmp(st->str, "rejected") != 0) {
                    engine->result.connected = true;
                    ensure_caller_tap(engine);
                }
            }
        } else if (st->type == VU_STEP_EXPECT_STATE && target &&
                   map_vu_call_state(target->state) == status_from_name(st->str)) {
            /* Already in the requested state (e.g. connected right after a
             * make_call): no further transition event will fire, so pass. */
            ok = true;
            snprintf(reason, sizeof(reason), "already in state '%s'", st->str);
            VU_LOG_INFO("  (already in state '%s')", st->str);
        } else if (st->type == VU_STEP_EXPECT_HANGUP && target &&
                   target->state == VU_CALL_STATE_DISCONNECTED) {
            /* Remote already hung up before this step armed (the CALL_ENDED
             * event was drained and the call id invalidated). Pass. */
            ok = true;
            snprintf(reason, sizeof(reason), "call already hung up");
            VU_LOG_INFO("  (call already hung up)");
        } else if (st->type == VU_STEP_EXPECT_DTMF && target && st->str[0] &&
                   strstr(vu_call_get_dtmf_digits(target), st->str)) {
            /* Digits sent by a preceding send_dtmf step were already received
             * and buffered before this step armed. Match against the buffer. */
            ok = true;
            snprintf(reason, sizeof(reason), "DTMF '%s' already received", st->str);
            VU_LOG_INFO("  (DTMF '%s' already received)", st->str);
        } else if (is_expectation_step(st->type)) {
            if ((st->type == VU_STEP_EXPECT_BEEP || st->type == VU_STEP_EXPECT_AUDIO) &&
                st->role == VU_ROLE_CALLER) {
                ensure_caller_tap(engine);
            }
            int cid = target ? target->pjsua_id : -1;
            ok = run_expectation(engine, st, cid, overall_deadline,
                                 reason, sizeof(reason), &actual);
        } else {
            vu_error_t e = vu_action_execute(&engine->call_mgr, engine->caller_account,
                                             def->caller.uri, st, target, NULL);
            if (e != VU_OK) {
                ok = false;
                snprintf(reason, sizeof(reason), "%s failed: %s", tname, vu_get_last_error()->message);
            }
        }

        if (ok) {
            if (actual > 0)
                VU_LOG_INFO("  PASS (%.0f ms)", actual);
            else
                VU_LOG_INFO("  PASS");
        } else {
            all_passed = false;
            failed++;
            VU_LOG_ERROR("  FAIL: %s", reason);
            if (!engine->result.error_message[0]) {
                snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                         "step %d (%s): %s", i + 1, tname, reason);
            }
        }
        vu_json_output(vu_json_event_step_completed(label, ok, ok ? "" : reason));

        /* No call to continue with after a failed make_call. */
        if (!ok && st->type == VU_STEP_MAKE_CALL) break;
    }

    engine->result.status = all_passed ? VU_TEST_PASSED : VU_TEST_FAILED;
    if (!all_passed && !engine->result.error_message[0]) {
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                 "%d step(s) failed", failed);
    }
}

vu_test_engine_t *vu_test_engine_create(const vu_config_t *config)
{
    vu_test_engine_t *engine = calloc(1, sizeof(vu_test_engine_t));
    if (!engine) return NULL;

    engine->config = config;
    engine->result.status = VU_TEST_PENDING;

    return engine;
}

void vu_test_engine_set_ua_options(vu_test_engine_t *engine, uint16_t sip_port,
                                   const char *codecs)
{
    if (!engine) return;
    engine->sip_port = sip_port;
    engine->codecs = codecs;
}

void vu_test_engine_destroy(vu_test_engine_t *engine)
{
    if (!engine) return;

    if (engine->test_def) {
        vu_test_definition_free(engine->test_def);
    }

    free(engine);
}

vu_error_t vu_test_engine_load(vu_test_engine_t *engine, const char *test_file)
{
    if (!engine || !test_file) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid arguments");
        return VU_ERR_INVALID_ARG;
    }

    if (engine->test_def) {
        vu_test_definition_free(engine->test_def);
    }

    engine->test_def = vu_test_parse_file(test_file);
    if (!engine->test_def) {
        return VU_ERR_CONFIG_PARSE;
    }

    return VU_OK;
}

/* Execute a single action */
static vu_error_t execute_action(vu_test_engine_t *engine, vu_call_t *call,
                                  const vu_action_t *action)
{
    if (!action || action->type == VU_ACTION_NONE) {
        return VU_OK;
    }

    VU_LOG_INFO("Test: Executing action '%s'", vu_action_type_name(action->type));

    switch (action->type) {
    case VU_ACTION_WAIT:
        /* Use vu_ua_poll to process PJSIP events while waiting */
        {
            int wait_ms = (int)(action->float_value * 1000);
            while (wait_ms > 0 && vu_is_running()) {
                int poll_ms = (wait_ms > 100) ? 100 : wait_ms;
                vu_ua_poll(poll_ms);
                wait_ms -= poll_ms;
            }
        }
        break;

    case VU_ACTION_SEND_DTMF:
        if (call && action->value[0]) {
            vu_dtmf_send(call, action->value, NULL);
        }
        break;

    case VU_ACTION_EXPECT_DTMF:
        /* DTMF verification is done post-call - skip during action execution */
        break;

    case VU_ACTION_PLAY_AUDIO:
        if (call && action->value[0]) {
            vu_media_play_file(call, action->value, action->int_value != 0);
        }
        break;

    case VU_ACTION_RECORD_AUDIO:
        if (call && action->value[0]) {
            vu_media_start_recording(call, action->value);
        }
        break;

    case VU_ACTION_EXPECT_BEEPS:
        /* Beep detection is done post-call on recorded audio */
        break;

    case VU_ACTION_HANGUP:
        if (call) {
            vu_call_hangup(call, action->int_value ? action->int_value : 200);
        }
        break;

    default:
        break;
    }

    return VU_OK;
}

vu_error_t vu_test_engine_run(vu_test_engine_t *engine)
{
    if (!engine || !engine->test_def) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "No test loaded");
        return VU_ERR_INVALID_ARG;
    }

    vu_test_definition_t *def = engine->test_def;
    engine->result.status = VU_TEST_RUNNING;
    engine->test_start_time_ms = vu_time_now_ms();

    VU_LOG_INFO("=== Running test: %s ===", def->name);

    /* Initialize UA */
    vu_ua_config_t ua_cfg = vu_ua_default_config();
    strncpy(ua_cfg.tls_ca_file, engine->config->tls_ca_file, sizeof(ua_cfg.tls_ca_file) - 1);
    strncpy(ua_cfg.tls_cert_file, engine->config->tls_cert_file, sizeof(ua_cfg.tls_cert_file) - 1);
    strncpy(ua_cfg.tls_key_file, engine->config->tls_key_file, sizeof(ua_cfg.tls_key_file) - 1);
    ua_cfg.tls_verify_server = engine->config->tls_verify_server;
    ua_cfg.sip_port = engine->sip_port;
    vu_error_t err = vu_ua_init(&ua_cfg);
    if (err != VU_OK) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Failed to initialize SIP UA");
        return err;
    }
    if (engine->codecs) {
        err = vu_ua_set_codec_filter(engine->codecs);
        if (err != VU_OK) {
            engine->result.status = VU_TEST_ERROR;
            snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                    "Failed to apply codec filter '%s'", engine->codecs);
            vu_ua_shutdown();
            return err;
        }
    }

    /* Set up callbacks. The step format drives everything off the event bus;
     * the legacy format uses the simpler buffering callbacks. */
    g_engine = engine;
    bool step_mode = def->step_count > 0;
    vu_ua_callbacks_t callbacks = {0};
    if (step_mode) {
        engine->bus = vu_event_bus_create();
        if (!engine->bus) {
            engine->result.status = VU_TEST_ERROR;
            snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                    "Failed to create event bus");
            goto cleanup;
        }
        callbacks.on_incoming_call = eng_on_incoming;
        callbacks.on_dtmf_digit = eng_on_dtmf;
        callbacks.on_call_state = eng_on_call_state;
        callbacks.on_call_media_state = eng_on_media_state;
    } else {
        callbacks.on_incoming_call = on_incoming_call;
        callbacks.on_dtmf_digit = on_dtmf_digit;
    }
    vu_ua_set_callbacks(&callbacks);

    /* Initialize managers */
    vu_account_manager_init(&engine->acc_mgr, NULL);
    vu_call_manager_init(&engine->call_mgr);
    vu_ua_set_account_manager(&engine->acc_mgr);
    vu_ua_set_call_manager(&engine->call_mgr);

    /* Find and register accounts */
    vu_account_config_t *caller_cfg = vu_config_find_account((vu_config_t *)engine->config,
                                                              def->caller.account_id);
    vu_account_config_t *receiver_cfg = vu_config_find_account((vu_config_t *)engine->config,
                                                                def->receiver.account_id);

    if (!caller_cfg || !receiver_cfg) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Account not found: caller=%s receiver=%s",
                def->caller.account_id, def->receiver.account_id);
        goto cleanup;
    }

    vu_account_add(&engine->acc_mgr, receiver_cfg);
    vu_account_add(&engine->acc_mgr, caller_cfg);

    engine->receiver_account = &engine->acc_mgr.accounts[0];
    engine->caller_account = &engine->acc_mgr.accounts[1];

    /* Register accounts */
    err = vu_account_register(engine->receiver_account);
    if (err != VU_OK) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Failed to register receiver account");
        goto cleanup;
    }

    err = vu_account_register(engine->caller_account);
    if (err != VU_OK) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Failed to register caller account");
        goto cleanup;
    }

    /* Wait for registrations */
    err = vu_account_wait_registration(engine->receiver_account, 10);
    if (err != VU_OK) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Receiver registration failed");
        goto cleanup;
    }

    err = vu_account_wait_registration(engine->caller_account, 10);
    if (err != VU_OK) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Caller registration failed");
        goto cleanup;
    }

    VU_LOG_INFO("Test: Both accounts registered");

    /* Step format: run the event-driven step loop and finish. */
    if (step_mode) {
        run_steps(engine);
        goto cleanup;
    }

    /* --- Legacy format below (caller/receiver/actions/expect) --- */

    /* Make the call */
    engine->caller_call = vu_call_make(&engine->call_mgr, engine->caller_account,
                                        def->caller.uri);
    if (!engine->caller_call) {
        engine->result.status = VU_TEST_ERROR;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Failed to make call");
        goto cleanup;
    }

    /* Wait for call to connect */
    err = vu_call_wait_connected(engine->caller_call, def->caller.timeout_sec);
    if (err != VU_OK) {
        engine->result.connected = false;
        if (def->expect_connected) {
            engine->result.status = VU_TEST_FAILED;
            snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                    "Call failed to connect");
            goto cleanup;
        } else {
            VU_LOG_INFO("Test: Call failed to connect (expected)");
            goto evaluate;
        }
    }

    engine->result.connected = true;
    VU_LOG_INFO("Test: Call connected");

    /* Execute receiver actions first (recording, etc.) */
    for (int i = 0; i < def->receiver.action_count; i++) {
        err = execute_action(engine, engine->receiver_call, &def->receiver.actions[i]);
        if (err != VU_OK) {
            engine->result.status = VU_TEST_FAILED;
            goto cleanup;
        }
    }

    /* Execute caller actions */
    for (int i = 0; i < def->caller.action_count; i++) {
        if (!vu_is_running()) break;

        err = execute_action(engine, engine->caller_call, &def->caller.actions[i]);
        if (err != VU_OK) {
            engine->result.status = VU_TEST_FAILED;
            goto cleanup;
        }
    }

    /* Wait a moment for things to settle */
    vu_ua_poll(500);

    /* Collect DTMF results */
    if (engine->receiver_call) {
        const char *dtmf = vu_call_get_dtmf_digits(engine->receiver_call);
        if (dtmf && dtmf[0]) {
            strncpy(engine->result.dtmf_received, dtmf, VU_MAX_DTMF_DIGITS);
            engine->result.dtmf_received[VU_MAX_DTMF_DIGITS] = '\0';
            engine->result.dtmf_received_count = strlen(dtmf);
        }
    }

    /* Analyze recording for beeps if needed */
    if (def->expect_beep_count > 0) {
        /* Find recording path from receiver actions */
        const char *recording_path = NULL;
        for (int i = 0; i < def->receiver.action_count; i++) {
            if (def->receiver.actions[i].type == VU_ACTION_RECORD_AUDIO) {
                recording_path = def->receiver.actions[i].value;
                break;
            }
        }

        if (recording_path && recording_path[0]) {
            VU_LOG_INFO("Test: Analyzing recording %s for beeps", recording_path);

            vu_analyzer_config_t analyzer_cfg = vu_analyzer_default_config();
            vu_analysis_t analysis;
            bool ok = vu_analyzer_analyze_file_full(recording_path, &analyzer_cfg, &analysis);

            if (ok && analysis.count > 0) {
                /* Use the recording's actual sample rate, not an assumed one. */
                vu_beep_config_t beep_cfg = engine->config->beep;
                vu_beep_detector_t *detector = vu_beep_detector_create(&beep_cfg, analysis.sample_rate);

                if (detector) {
                    double frame_duration = vu_analysis_frame_duration_sec(&analysis);
                    vu_level_result_t level = {0};

                    for (size_t i = 0; i < analysis.count; i++) {
                        double time = i * frame_duration;
                        level.rms_db = analysis.frames[i].magnitude_db;
                        level.is_silence = !analysis.frames[i].valid;

                        vu_beep_event_t event;
                        vu_beep_detector_process(detector, &analysis.frames[i], &level, time, &event);
                    }
                    /* Emit a beep still active at end-of-recording. */
                    vu_beep_event_t tail;
                    vu_beep_detector_flush(detector, analysis.count * frame_duration, &tail);

                    const vu_beep_result_t *beep_result = vu_beep_detector_get_result(detector);
                    engine->result.beeps_detected = beep_result->valid_beep_count;

                    if (beep_result->beeps && beep_result->valid_beep_count > 0) {
                        engine->result.beep_frequency = beep_result->beeps[0].frequency_hz;
                    }

                    VU_LOG_INFO("Test: Detected %d beeps (%u Hz recording)",
                                engine->result.beeps_detected, analysis.sample_rate);
                    vu_beep_detector_destroy(detector);
                }

                vu_analysis_free(&analysis);
            }
        }
    }

evaluate:
    /* Evaluate test results */
    engine->result.duration_sec = (double)(vu_time_now_ms() - engine->test_start_time_ms) / 1000.0;

    bool test_passed = true;

    if (def->expect_connected && !engine->result.connected) {
        test_passed = false;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Expected call to connect but it didn't");
    }

    if (!def->expect_connected && engine->result.connected) {
        test_passed = false;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Expected call to NOT connect but it did");
    }

    if (def->expect_beep_count > 0 && engine->result.beeps_detected != def->expect_beep_count) {
        test_passed = false;
        snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                "Expected %d beeps, detected %d",
                def->expect_beep_count, engine->result.beeps_detected);
    }

    /* Check DTMF expectations from receiver actions */
    for (int i = 0; i < def->receiver.action_count && test_passed; i++) {
        if (def->receiver.actions[i].type == VU_ACTION_EXPECT_DTMF) {
            const char *expected = def->receiver.actions[i].value;
            const char *received = engine->result.dtmf_received;

            if (!received || strlen(received) < strlen(expected) ||
                strncmp(received, expected, strlen(expected)) != 0) {
                test_passed = false;
                snprintf(engine->result.error_message, sizeof(engine->result.error_message),
                        "Expected DTMF '%s', received '%s'",
                        expected, received ? received : "(none)");
            } else {
                VU_LOG_INFO("Test: DTMF pattern '%s' verified", expected);
            }
        }
    }

    engine->result.status = test_passed ? VU_TEST_PASSED : VU_TEST_FAILED;

cleanup:
    g_engine = NULL;

    /* Hangup any active calls (also detaches the analysis tap port). */
    vu_call_hangup_all(&engine->call_mgr);
    vu_ua_poll(500);

    /* Tear down step-engine resources: the tap feeds the bus, so stop it
     * first (this joins its analysis thread), then free the bus. */
    if (engine->tap) {
        vu_media_tap_destroy(engine->tap);
        engine->tap = NULL;
    }
    if (engine->bus) {
        vu_event_bus_destroy(engine->bus);
        engine->bus = NULL;
    }

    /* Clear managers */
    vu_ua_set_call_manager(NULL);
    vu_ua_set_account_manager(NULL);
    vu_call_manager_cleanup(&engine->call_mgr);
    vu_account_manager_cleanup(&engine->acc_mgr);
    vu_ua_shutdown();

    engine->result.duration_sec = (double)(vu_time_now_ms() - engine->test_start_time_ms) / 1000.0;

    VU_LOG_INFO("=== Test %s: %s (%.2fs) ===",
               def->name,
               vu_test_status_name(engine->result.status),
               engine->result.duration_sec);

    if (engine->result.error_message[0]) {
        VU_LOG_INFO("Error: %s", engine->result.error_message);
    }

    return engine->result.status == VU_TEST_PASSED ? VU_OK : VU_ERR_TEST_FAILED;
}

const vu_test_result_t *vu_test_engine_get_result(const vu_test_engine_t *engine)
{
    if (!engine) return NULL;
    return &engine->result;
}
