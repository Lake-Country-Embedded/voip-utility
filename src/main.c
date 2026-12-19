/*
 * voip-utility - SIP VoIP Testing Utility
 * Main entry point
 */

#include "cli/cli.h"
#include "config/config.h"
#include "util/log.h"
#include "util/error.h"
#include "util/json_output.h"
#include "core/dtmf.h"
#include "core/sip_ua.h"
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>

/* Global running flag */
static volatile sig_atomic_t g_running = 1;

/* Signal handler — must stay async-signal-safe: no logging/stdio here, just
 * flip the flag and let the main loop notice. */
static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

/* DTMF and redirect options apply process-wide, to every command. */
static int apply_signaling_options(const vu_global_opts_t *g)
{
    vu_dtmf_opts_t d = vu_dtmf_default_opts();
    if (g->dtmf_method && !vu_dtmf_method_parse(g->dtmf_method, &d.method)) {
        VU_LOG_ERROR("Unknown --dtmf-method '%s' (rfc4733, inband, info)", g->dtmf_method);
        return 1;
    }
    if (g->dtmf_info_type && !vu_dtmf_info_type_parse(g->dtmf_info_type, &d.info_type)) {
        VU_LOG_ERROR("Unknown --dtmf-info-type '%s' (dtmf-relay, dtmf)", g->dtmf_info_type);
        return 1;
    }
    if (g->dtmf_duration_ms < 0 || g->dtmf_duration_ms > 10000) {
        VU_LOG_ERROR("--dtmf-duration must be 1..10000 ms");
        return 1;
    }
    if (g->dtmf_duration_ms > 0) d.duration_ms = g->dtmf_duration_ms;
    if (g->dtmf_gap_ms >= 0) d.gap_ms = g->dtmf_gap_ms;
    vu_dtmf_set_defaults(&d);
    vu_dtmf_set_inband_detect(g->detect_inband_dtmf);
    vu_ua_set_follow_redirects(g->follow_redirects);
    return 0;
}

int main(int argc, char **argv)
{
    int exit_code = 0;
    vu_cli_args_t args;
    vu_config_t config;

    /* Initialize logging with defaults first */
    vu_log_init(NULL);

    /* Parse command line */
    vu_error_t err = vu_cli_parse(argc, argv, &args);
    if (err != VU_OK) {
        fprintf(stderr, "Error: %s\n", vu_get_last_error()->message);
        fprintf(stderr, "Try '%s --help' for usage.\n", argv[0]);
        return 1;
    }

    /* Handle help and version before anything else */
    if (args.command == VU_CMD_HELP) {
        vu_cli_print_help(argv[0]);
        return 0;
    }

    if (args.command == VU_CMD_VERSION) {
        vu_cli_print_version();
        return 0;
    }

    /* Configure logging based on arguments */
    vu_log_config_t log_config = vu_log_default_config();

    if (args.global.verbose) {
        log_config.level = VU_LOG_DEBUG;
    } else if (args.global.quiet) {
        log_config.level = VU_LOG_ERROR;
    } else if (args.global.log_level) {
        log_config.level = vu_log_level_from_string(args.global.log_level);
    }

    log_config.json_output = args.global.json_output;
    vu_log_init(&log_config);

    /* Initialize JSON output if requested */
    if (args.global.json_output) {
        vu_json_output_init(stdout);
    }

    /* Load configuration. --config-json (inline document) wins over --config;
     * a config path of "-" is handled by vu_config_load reading stdin. */
    if (args.global.config_json) {
        err = vu_config_load_from_string(&config, args.global.config_json);
        if (err != VU_OK) {
            VU_LOG_ERROR("Failed to load inline config: %s", vu_get_last_error()->message);
            return 1;
        }
    } else {
        err = vu_config_load(&config, args.global.config_file);
        if (err != VU_OK && args.global.config_file) {
            /* Config file was explicitly specified but failed to load */
            VU_LOG_ERROR("Failed to load config: %s", vu_get_last_error()->message);
            return 1;
        }
    }

    /* Override config log level if set via CLI */
    if (!args.global.log_level && !args.global.verbose && !args.global.quiet) {
        vu_log_set_level(vu_log_level_from_string(config.log_level));
    }

    if (apply_signaling_options(&args.global) != 0) {
        return 1;
    }

    /* Setup signal handlers */
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    VU_LOG_DEBUG("voip-utility starting, command: %s", vu_command_name(args.command));

    /* Dispatch to command handler */
    switch (args.command) {
    case VU_CMD_REGISTER:
        exit_code = vu_cmd_register(&args, &config);
        break;

    case VU_CMD_CALL:
        exit_code = vu_cmd_call(&args, &config);
        break;

    case VU_CMD_RECEIVE:
        exit_code = vu_cmd_receive(&args, &config);
        break;

    case VU_CMD_TEST:
        exit_code = vu_cmd_test(&args, &config);
        break;

    case VU_CMD_INTERACTIVE:
        exit_code = vu_cmd_interactive(&args, &config);
        break;

    case VU_CMD_ANALYZE:
        exit_code = vu_cmd_analyze(&args, &config);
        break;

    case VU_CMD_DAEMON:
        exit_code = vu_cmd_daemon(&args, &config);
        break;

    default:
        VU_LOG_ERROR("Unknown command");
        exit_code = 1;
    }

    VU_LOG_DEBUG("voip-utility exiting with code %d", exit_code);
    return exit_code;
}

/* Export running flag for other modules */
int vu_is_running(void)
{
    return g_running;
}

void vu_request_shutdown(void)
{
    g_running = 0;
}
