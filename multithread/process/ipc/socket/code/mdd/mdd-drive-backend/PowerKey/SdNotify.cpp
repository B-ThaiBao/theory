#include "SdNotify.h"

#include <sys/socket.h>
#include <sys/un.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>

#include "UniqueFd.h"

namespace mdd::powerkey {

bool SdNotify(const std::string &state, const char *socketPath) {
    if (!socketPath || !*socketPath)
        return false;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::size_t length = std::strlen(socketPath);
    if (length >= sizeof(address.sun_path))
        return false;
    std::memcpy(address.sun_path, socketPath, length);
    if (address.sun_path[0] == '@')
        address.sun_path[0] = '\0';
    UniqueFd fd(::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!fd.Valid())
        return false;
    return ::sendto(fd.Get(), state.data(), state.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&address),
                   static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + length)) ==
            static_cast<ssize_t>(state.size());
}

bool SdNotify(const std::string &state) {
    return SdNotify(state, std::getenv("NOTIFY_SOCKET"));
}

} // namespace mdd::powerkey
