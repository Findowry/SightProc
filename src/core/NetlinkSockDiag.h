#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace sysmon {

struct SocketRates {
    double rxBytesPerSec{0.0};
    double txBytesPerSec{0.0};
};

/**
 * @brief Kök yetkisi gerektirmeden NETLINK_SOCK_DIAG (AF_INET / AF_INET6 TCP)
 *        üzerinden soket inode bazlı anlık ağ trafiği hızlarını hesaplar.
 */
class NetlinkSockDiag {
public:
    struct InodeCounters {
        std::uint64_t rxBytes{0};
        std::uint64_t txBytes{0};
    };

    enum class ParseStatus {
        Continue = 0,
        Done,
        Error
    };

    NetlinkSockDiag() = default;
    ~NetlinkSockDiag();

    NetlinkSockDiag(const NetlinkSockDiag&) = delete;
    NetlinkSockDiag& operator=(const NetlinkSockDiag&) = delete;

    [[nodiscard]] std::unordered_map<std::uint64_t, SocketRates>
    collectTcpInodeRates(double elapsedSec);

    [[nodiscard]] static ParseStatus parseNetlinkBuffer(
        const std::uint8_t* data,
        std::size_t totalBytes,
        std::uint32_t expectedSeq,
        std::unordered_map<std::uint64_t, InodeCounters>& outCounters);

private:
    bool ensureSocketOpen();
    void resetSocket();
    void queryFamily(std::uint8_t family,
                     std::unordered_map<std::uint64_t, InodeCounters>& outCounters);

    int m_sockFd{-1};
    std::uint32_t m_seq{1};
    std::unordered_map<std::uint64_t, InodeCounters> m_prevCounters;
};

} // namespace sysmon
