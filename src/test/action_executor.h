/*
 * voip-utility - SIP VoIP Testing Utility
 * Imperative step executor.
 *
 * Performs the "do something" side of a call-flow step (make_call, answer,
 * hangup, wait, send_dtmf, play_audio, record_audio) by driving the core call/
 * dtmf/media APIs. Expectation steps are handled by condition_eval, not here.
 */

#ifndef VU_ACTION_EXECUTOR_H
#define VU_ACTION_EXECUTOR_H

#include "util/error.h"
#include "test/test_parser.h"
#include "core/call.h"
#include "core/account.h"

/*
 * Execute one imperative step.
 *   mgr        - call manager
 *   caller     - the caller account (for make_call)
 *   caller_uri - destination URI (for make_call)
 *   step       - the step to execute
 *   target     - the call the step acts on (ignored by make_call)
 *   out_new    - set to the newly created call for make_call (may be NULL)
 * Returns VU_OK on success. Returns VU_ERR_INVALID_ARG for non-imperative
 * steps (expectations).
 */
vu_error_t vu_action_execute(vu_call_manager_t *mgr, vu_account_t *caller,
                             const char *caller_uri, const vu_step_t *step,
                             vu_call_t *target, vu_call_t **out_new);

#endif /* VU_ACTION_EXECUTOR_H */
