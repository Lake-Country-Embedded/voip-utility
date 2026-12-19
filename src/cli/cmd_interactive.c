/*
 * voip-utility - SIP VoIP Testing Utility
 * Interactive REPL: a D-Bus client of the daemon. Commands drive calls; live
 * events are printed asynchronously from a background thread.
 */

#include "cli/cli.h"
#include "daemon/dbus_service.h"
#include "util/log.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

static volatile bool g_repl_running = true;

/* ------- background signal printer (second bus connection) ------- */

static int on_daemon_signal(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)userdata; (void)e;
    const char *member = sd_bus_message_get_member(m);
    if (!member) return 0;

    if (strcmp(member, "CallStateChanged") == 0) {
        int id; const char *st;
        if (sd_bus_message_read(m, "is", &id, &st) >= 0)
            printf("\n[event] call %d -> %s\n> ", id, st);
    } else if (strcmp(member, "IncomingCall") == 0) {
        int id; const char *from, *to;
        if (sd_bus_message_read(m, "iss", &id, &from, &to) >= 0)
            printf("\n[event] incoming call %d from %s\n> ", id, from);
    } else if (strcmp(member, "DtmfReceived") == 0) {
        int id; const char *d;
        const char *method = "";
        int dur = 0;
        if (sd_bus_message_read(m, "issi", &id, &d, &method, &dur) >= 0)
            printf("\n[event] call %d DTMF '%s' (%s, %d ms)\n> ", id, d, method, dur);
    } else if (strcmp(member, "BeepDetected") == 0) {
        int id; double f, dur, lvl;
        if (sd_bus_message_read(m, "iddd", &id, &f, &dur, &lvl) >= 0)
            printf("\n[event] call %d beep %.0f Hz %.2fs %.1f dB\n> ", id, f, dur, lvl);
    } else if (strcmp(member, "CallEnded") == 0) {
        int id, code;
        if (sd_bus_message_read(m, "ii", &id, &code) >= 0)
            printf("\n[event] call %d ended (code %d)\n> ", id, code);
    }
    fflush(stdout);
    return 0;
}

static const char *g_bus_name = VU_DBUS_NAME;

typedef struct { bool system_bus; } signal_thread_arg_t;

static void *signal_thread(void *arg)
{
    signal_thread_arg_t *a = arg;
    sd_bus *bus = NULL;
    int r = a->system_bus ? sd_bus_open_system(&bus) : sd_bus_open_user(&bus);
    if (r < 0) return NULL;

    sd_bus_match_signal(bus, NULL, g_bus_name, VU_DBUS_PATH, VU_DBUS_IFACE,
                        NULL, on_daemon_signal, NULL);

    while (g_repl_running) {
        r = sd_bus_process(bus, NULL);
        if (r < 0) break;
        if (r > 0) continue;           /* more to process */
        sd_bus_wait(bus, 200000);      /* 200 ms, then re-check running */
    }
    sd_bus_unref(bus);
    return NULL;
}

/* --------------------------- command helpers --------------------------- */

static sd_bus *g_cmd_bus;   /* command connection (main thread only) */

#define CALL(...) \
    sd_bus_call_method(g_cmd_bus, g_bus_name, VU_DBUS_PATH, VU_DBUS_IFACE, \
                       __VA_ARGS__)

static void do_make_call(const char *account, const char *uri)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = CALL("MakeCall", &err, &reply, "ss", account, uri);
    if (r < 0) { printf("error: %s\n", err.message ? err.message : strerror(-r)); }
    else { int id = -1; sd_bus_message_read(reply, "i", &id); printf("call id %d\n", id); }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

static void do_bool_call(const char *method, const char *sig, int id, const char *s, int code)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r;
    if (strcmp(sig, "ii") == 0)      r = CALL(method, &err, &reply, "ii", id, code);
    else if (strcmp(sig, "i") == 0)  r = CALL(method, &err, &reply, "i", id);
    else                             r = CALL(method, &err, &reply, "is", id, s);
    if (r < 0) printf("error: %s\n", err.message ? err.message : strerror(-r));
    else { int ok = 0; sd_bus_message_read(reply, "b", &ok); printf("%s\n", ok ? "ok" : "failed"); }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

static void do_register(const char *account)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = CALL("RegisterAccount", &err, &reply, "s", account);
    if (r < 0) printf("error: %s\n", err.message ? err.message : strerror(-r));
    else { int ok = 0; sd_bus_message_read(reply, "b", &ok); printf("%s\n", ok ? "ok" : "failed"); }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

static void do_list(void)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = CALL("ListCalls", &err, &reply, "");
    if (r < 0) { printf("error: %s\n", err.message ? err.message : strerror(-r)); goto out; }
    r = sd_bus_message_enter_container(reply, 'a', "(isss)");
    if (r < 0) goto out;
    int n = 0;
    while (sd_bus_message_enter_container(reply, 'r', "isss") > 0) {
        int id; const char *state, *remote, *account;
        sd_bus_message_read(reply, "isss", &id, &state, &remote, &account);
        printf("  call %d  %-12s  %s  [%s]\n", id, state, remote, account);
        sd_bus_message_exit_container(reply);
        n++;
    }
    sd_bus_message_exit_container(reply);
    if (n == 0) printf("  (no active calls)\n");
out:
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

static void print_help(void)
{
    printf(
        "Commands:\n"
        "  call <account> <uri>     place a call\n"
        "  answer <id> [code]       answer an incoming call (default 200)\n"
        "  hangup <id> [code]       hang up a call (default 200)\n"
        "  dtmf <id> <digits>       send DTMF\n"
        "  play <id> <file>         play a WAV into the call\n"
        "  record <id> <file>       start recording the call\n"
        "  stoprecord <id>          stop recording\n"
        "  register <account>       (re)register an account\n"
        "  list                     list active calls\n"
        "  help                     this help\n"
        "  quit                     exit\n");
}

int vu_cmd_interactive(const vu_cli_args_t *args, vu_config_t *config)
{
    (void)config;
    bool system_bus = args->cmd.interactive.system_bus;
    if (args->cmd.interactive.bus_name) g_bus_name = args->cmd.interactive.bus_name;

    int r = system_bus ? sd_bus_open_system(&g_cmd_bus) : sd_bus_open_user(&g_cmd_bus);
    if (r < 0) {
        fprintf(stderr, "Failed to connect to the %s bus: %s\n",
                system_bus ? "system" : "session", strerror(-r));
        return 1;
    }

    /* Verify the daemon is present. */
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    r = CALL("ListCalls", &err, &reply, "");
    if (r < 0) {
        fprintf(stderr, "Cannot reach the voip-utility daemon (%s).\n"
                        "Start it first:  voip-utility -c <config> daemon%s\n",
                err.message ? err.message : strerror(-r),
                system_bus ? " --system" : "");
        sd_bus_error_free(&err);
        sd_bus_unref(g_cmd_bus);
        return 1;
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);

    signal_thread_arg_t st_arg = { .system_bus = system_bus };
    pthread_t st;
    pthread_create(&st, NULL, signal_thread, &st_arg);

    printf("voip-utility interactive (connected to %s). Type 'help'.\n", g_bus_name);

    char line[512];
    printf("> ");
    fflush(stdout);
    while (g_repl_running && fgets(line, sizeof(line), stdin)) {
        char cmd[64] = "", a1[256] = "", a2[256] = "";
        int nargs = sscanf(line, "%63s %255s %255s", cmd, a1, a2);
        if (nargs <= 0) { printf("> "); fflush(stdout); continue; }

        if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) break;
        else if (strcmp(cmd, "help") == 0) print_help();
        else if (strcmp(cmd, "list") == 0) do_list();
        else if (strcmp(cmd, "call") == 0 && nargs >= 3) do_make_call(a1, a2);
        else if (strcmp(cmd, "answer") == 0 && nargs >= 2) do_bool_call("Answer", "ii", atoi(a1), NULL, a2[0] ? atoi(a2) : 200);
        else if (strcmp(cmd, "hangup") == 0 && nargs >= 2) do_bool_call("Hangup", "ii", atoi(a1), NULL, a2[0] ? atoi(a2) : 200);
        else if (strcmp(cmd, "dtmf") == 0 && nargs >= 3) do_bool_call("SendDtmf", "is", atoi(a1), a2, 0);
        else if (strcmp(cmd, "play") == 0 && nargs >= 3) do_bool_call("PlayFile", "is", atoi(a1), a2, 0);
        else if (strcmp(cmd, "record") == 0 && nargs >= 3) do_bool_call("StartRecord", "is", atoi(a1), a2, 0);
        else if (strcmp(cmd, "stoprecord") == 0 && nargs >= 2) do_bool_call("StopRecord", "i", atoi(a1), "", 0);
        else if (strcmp(cmd, "register") == 0 && nargs >= 2) do_register(a1);
        else printf("unknown or incomplete command; type 'help'\n");

        printf("> ");
        fflush(stdout);
    }

    g_repl_running = false;
    pthread_join(st, NULL);
    sd_bus_unref(g_cmd_bus);
    printf("bye\n");
    return 0;
}
