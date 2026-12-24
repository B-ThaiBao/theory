#pragma once

#include <string>

namespace mdd::powerkey {

/* The systemd notification protocol (sd_notify(3)): one datagram of "KEY=value" lines to the unix
 * socket named by $NOTIFY_SOCKET ('@' prefix = abstract namespace). Written out here because it is a
 * single sendto, and so the service needs no libsystemd development files. A process systemd did not
 * start has no NOTIFY_SOCKET and the call does nothing. */
bool SdNotify(const std::string &state, const char *socketPath);
bool SdNotify(const std::string &state); // $NOTIFY_SOCKET

} // namespace mdd::powerkey
