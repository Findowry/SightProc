#pragma once

#include "core/DesktopEntryIndex.h"
#include "core/NetlinkSockDiag.h"
#include "core/NvmlBridge.h"
#include "core/TelemetryTypes.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sysmon {

/**
 * @brief /proc/[pid] taraması, NETLINK_SOCK_DIAG TCP hızları, NVML + DRM fdinfo
 *        GPU metrikleri ve cgroup v2 / .desktop uygulama gruplamasını toplar.
 */
class ProcessCollector {
public:
    struct ParsedProcStat {
        QString rawComm;
        char stateChar{'S'};
        int ppid{0};
        bool isKernelThread{false};
        int niceValue{0};
        int threads{1};
        std::uint64_t utime{0};
        std::uint64_t stime{0};
        std::uint64_t startTimeTicks{0};
    };

    struct ParsedStatm {
        std::uint64_t rssBytes{0};
        std::uint64_t sharedBytes{0};
        std::uint64_t privateBytes{0};
    };

    struct DrmFdinfoSample {
        std::string pdev;
        std::uint64_t clientId{0};
        bool hasClientId{false};
        bool hasMetrics{false};
        std::uint64_t engineNs{0};
        std::unordered_map<std::string, std::uint64_t> engineCycles;
        std::unordered_map<std::string, std::uint64_t> engineTotalCycles;
        std::uint64_t vramBytes{0};
        std::uint64_t sysMemBytes{0};
    };

    struct DrmClientState {
        std::uint64_t engineNs{0};
        std::unordered_map<std::string, std::uint64_t> engineCycles;
        std::unordered_map<std::string, std::uint64_t> engineTotalCycles;
    };

    struct DrmProcessEvalResult {
        bool hasGpuMetrics{false};
        double gpuPercent{0.0};
        std::uint64_t gpuMemBytes{0};
    };

    explicit ProcessCollector(NvmlBridge& nvml);

    void initialize();
    [[nodiscard]] ProcessSnapshot collect(double elapsedSec, bool probeSleepingGpus);
    [[nodiscard]] int desktopEntryCount() const noexcept { return m_desktopIndex.entryCount(); }

    [[nodiscard]] static std::uint64_t parseMemValueWithUnit(std::string_view sv);
    [[nodiscard]] static std::uint64_t parseTotalCpuTicksLine(std::string_view line);
    [[nodiscard]] static bool parseProcStatLine(std::string_view statContent,
                                                ParsedProcStat& out);
    [[nodiscard]] static bool parseStatmLine(std::string_view statmContent,
                                             std::uint64_t pageSize,
                                             ParsedStatm& out);
    [[nodiscard]] static DrmFdinfoSample parseDrmFdinfo(std::string_view content);
    [[nodiscard]] static DrmProcessEvalResult evaluateProcessDrmFdinfos(
        const std::vector<DrmFdinfoSample>& samples,
        double safeDtSec,
        const std::unordered_map<std::string, DrmClientState>& prevClients,
        std::unordered_map<std::string, DrmClientState>& nextClients);
    [[nodiscard]] static QString unescapeSystemdAppId(const QString& input);
    [[nodiscard]] static QString extractScopeAppId(const QString& rawUnit);
    [[nodiscard]] static QVector<ApplicationInfo> buildApplicationsWithIndex(
        const QVector<ProcessInfo>& processes,
        const DesktopEntryIndex& desktopIndex,
        std::uint32_t currentUid);

private:
    struct ProcKey {
        int pid{0};
        std::uint64_t starttime{0};

        bool operator==(const ProcKey& other) const noexcept {
            return pid == other.pid && starttime == other.starttime;
        }
    };

    struct ProcKeyHash {
        std::size_t operator()(const ProcKey& k) const noexcept {
            return (static_cast<std::size_t>(k.pid) * 11400714819323198485ULL) ^
                   static_cast<std::size_t>(k.starttime);
        }
    };

    struct PrevIo {
        std::uint64_t readBytes{0};
        std::uint64_t writeBytes{0};
    };

    struct CachedStaticInfo {
        std::uint32_t uid{0};
        QString user;
        QString exePath;
        QString rawComm;
    };

    [[nodiscard]] QString resolveUsername(std::uint32_t uid);
    [[nodiscard]] QVector<ApplicationInfo> buildApplications(
        const QVector<ProcessInfo>& processes) const;

    NvmlBridge& m_nvml;
    NetlinkSockDiag m_sockDiag;
    DesktopEntryIndex m_desktopIndex;

    std::uint64_t m_pageSize{4096};
    std::uint32_t m_currentUid{0};

    bool m_hasPrevSysTicks{false};
    std::uint64_t m_prevSysTotalTicks{0};

    std::unordered_map<std::uint32_t, QString> m_uidCache;
    std::unordered_map<ProcKey, CachedStaticInfo, ProcKeyHash> m_staticCache;
    std::unordered_map<ProcKey, std::uint64_t, ProcKeyHash> m_prevCpuTicks;
    std::unordered_map<ProcKey, PrevIo, ProcKeyHash> m_prevIoBytes;
    std::unordered_map<ProcKey,
                       std::unordered_map<std::string, DrmClientState>,
                       ProcKeyHash>
        m_prevDrmClients;
};

} // namespace sysmon
