/*
 * voip-utility - SIP VoIP Testing Utility
 * Daemon command: run the D-Bus control service.
 */

#include "cli/cli.h"
#include "daemon/dbus_service.h"
#include "util/log.h"

int vu_cmd_daemon(const vu_cli_args_t *args, vu_config_t *config)
{
    if (!args || !config) return 1;

    bool system_bus = args->cmd.daemon.system_bus;
    const char *bus_name = args->cmd.daemon.bus_name ? args->cmd.daemon.bus_name : VU_DBUS_NAME;
    VU_LOG_INFO("Starting voip-utility daemon on the %s bus (%s)",
                system_bus ? "system" : "session", bus_name);

    uint16_t sip_port = args->global.sip_port > 0 ? (uint16_t)args->global.sip_port : 0;
    return vu_daemon_run(config, system_bus, bus_name, sip_port,
                         args->global.codecs) == VU_OK ? 0 : 1;
}
