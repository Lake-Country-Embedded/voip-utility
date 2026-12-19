/*
 * voip-utility - SIP VoIP Testing Utility
 * D-Bus control daemon: owns the PJSUA UA and exposes call control plus live
 * event signals (bus name com.lce.VoipUtility). Drive it with busctl/dbus-send.
 */

#ifndef VU_DBUS_SERVICE_H
#define VU_DBUS_SERVICE_H

#include "config/config.h"
#include "util/error.h"
#include <stdbool.h>
#include <stdint.h>

#define VU_DBUS_NAME      "com.lce.VoipUtility"
#define VU_DBUS_PATH      "/com/lce/VoipUtility"
#define VU_DBUS_IFACE     "com.lce.VoipUtility.Manager"

/*
 * Run the control daemon until SIGINT/SIGTERM. system_bus selects the system
 * bus; otherwise the user/session bus is used. bus_name is the well-known
 * name to own (NULL = VU_DBUS_NAME), so several daemons can share a bus.
 * Returns VU_OK on clean exit.
 */
vu_error_t vu_daemon_run(const vu_config_t *config, bool system_bus,
                         const char *bus_name, uint16_t sip_port,
                         const char *codecs);

#endif /* VU_DBUS_SERVICE_H */
