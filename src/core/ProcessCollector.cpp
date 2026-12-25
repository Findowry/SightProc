#include "core/ProcessCollector.h"

#include "core/FormatUtils.h"

#include <QByteArray>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QSet>

#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace sysmon {

namespace {

bool isNumericName(const char* name) {
    if (!name || *name == '\0') {
        return false;
    }
    for (const char* p = name; *p != '\0'; ++p) {
        if (std::isdigit(static_cast<unsigned char>(*p)) == 0) {
            return false;
        }
    }
    return true;
}

std::uint64_t readTotalCpuTicks() {
    std::ifstream statFile("/proc/stat");
    std::string line;
    if (!std::getline(statFile, line)) {
        return 0;
    }
    return ProcessCollector::parseTotalCpuTicksLine(line);
}

bool readSmallFile(const char* path, std::string& out) {
    int fd = -1;
    do {
        fd = ::open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return false;
    }
    out.clear();
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        out.append(buf, static_cast<std::size_t>(n));
        if (out.size() >= 65536) {
            break;
        }
    }
    ::close(fd);
    return true;
}

std::uint64_t parseNanosecondsValue(std::string_view sv) {
    const std::string trimmed = sysfs::trim(sv);
    std::uint64_t val = 0;
    std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), val);
    return val;
}

bool parseSocketInode(std::string_view target, std::uint64_t& outInode) {
    if (!target.starts_with("socket:[") || !target.ends_with(']')) {
        return false;
    }
    const std::string_view num = target.substr(8, target.size() - 9);
    const auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), outInode);
    return ec == std::errc{} && ptr == num.data() + num.size();
}

int hexNibble(unsigned char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<int>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + static_cast<int>(c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + static_cast<int>(c - 'A');
    }
    return -1;
}

bool isDigitAscii(QChar qc) noexcept {
    const ushort u = qc.unicode();
    return u <= 0x7Fu && std::isdigit(static_cast<unsigned char>(u)) != 0;
}

bool isHexAscii(QChar qc) noexcept {
    const ushort u = qc.unicode();
    return u <= 0x7Fu && std::isxdigit(static_cast<unsigned char>(u)) != 0;
}

bool isAlnumAscii(QChar qc) noexcept {
    const ushort u = qc.unicode();
    return u <= 0x7Fu && std::isalnum(static_cast<unsigned char>(u)) != 0;
}

bool isKnownDesktopLauncher(const QString& tokenLower) {
    return tokenLower == QStringLiteral("gnome") ||
           tokenLower == QStringLiteral("kde") ||
           tokenLower == QStringLiteral("glib") ||
           tokenLower == QStringLiteral("gtk") ||
           tokenLower == QStringLiteral("xfce") ||
           tokenLower == QStringLiteral("cinnamon") ||
           tokenLower == QStringLiteral("mate") ||
           tokenLower == QStringLiteral("lxqt") ||
           tokenLower == QStringLiteral("lxde") ||
           tokenLower == QStringLiteral("cosmic") ||
           tokenLower == QStringLiteral("sway") ||
           tokenLower == QStringLiteral("hyprland") ||
           tokenLower == QStringLiteral("uwsm") ||
           tokenLower == QStringLiteral("snap");
}

bool isSessionHelperUnit(const QString& unitLower) {
    return unitLower.startsWith(QStringLiteral("plasma-")) ||
           unitLower.startsWith(QStringLiteral("dbus-")) ||
           unitLower.startsWith(QStringLiteral("xdg-")) ||
           unitLower.startsWith(QStringLiteral("at-spi")) ||
           unitLower.startsWith(QStringLiteral("kwin")) ||
           unitLower.startsWith(QStringLiteral("gnome-keyring"));
}

bool isExcludedSlicePath(const QString& cgroupPath) {
    return cgroupPath.contains(QStringLiteral("/background.slice/")) ||
           cgroupPath.contains(QStringLiteral("/session.slice/")) ||
           cgroupPath.endsWith(QStringLiteral("/background.slice")) ||
           cgroupPath.endsWith(QStringLiteral("/session.slice"));
}

QString cleanExeBasename(const QString& exePath) {
    QString clean = exePath;
    if (clean.endsWith(QStringLiteral(" (deleted)"))) {
        clean.chop(10);
    }
    return QFileInfo(clean).fileName();
}

struct ParsedScopeUnit {
    QString rawBeforeLauncher;
    QString rawAppId;
    QString appId;
    bool hadAppPrefix{false};
    bool hadFlatpakPrefix{false};
};

ParsedScopeUnit parseScopeUnit(const QString& rawUnit) {
    ParsedScopeUnit out;
    QString s = rawUnit.trimmed();
    if (s.isEmpty()) {
        return out;
    }

    // 1. Ham kaçışlı metin üzerinden birim sonekini (.scope / @<rand>.service / .slice) ayır
    bool isScope = false;
    if (s.endsWith(QStringLiteral(".scope"))) {
        isScope = true;
        s.chop(6);
    } else if (s.endsWith(QStringLiteral(".service"))) {
        s.chop(8);
        const qsizetype atPos = s.indexOf(QLatin1Char('@'));
        if (atPos > 0) {
            s = s.left(atPos);
        }
    } else if (s.endsWith(QStringLiteral(".slice"))) {
        s.chop(6);
    }

    // 2. Ham kaçışlı metin üzerinden app- ve/veya flatpak- öneklerini ayır
    if (s.startsWith(QStringLiteral("app-"))) {
        out.hadAppPrefix = true;
        s = s.mid(4);
    }
    if (s.startsWith(QStringLiteral("flatpak-"))) {
        out.hadFlatpakPrefix = true;
        s = s.mid(8);
    }

    // 3. .scope için sondaki -<random> (tireli UUID veya tek parçalı PID/hex/random) parçasını ayır
    if (isScope) {
        if (s.size() > 37 && s.at(s.size() - 37) == QLatin1Char('-')) {
            const QString tail36 = s.right(36);
            bool isHyphenUuid = true;
            for (qsizetype i = 0; i < 36; ++i) {
                if (i == 8 || i == 13 || i == 18 || i == 23) {
                    if (tail36.at(i) != QLatin1Char('-')) {
                        isHyphenUuid = false;
                        break;
                    }
                } else if (!isHexAscii(tail36.at(i))) {
                    isHyphenUuid = false;
                    break;
                }
            }
            if (isHyphenUuid) {
                s.chop(37);
            }
        }

        const qsizetype lastDash = s.lastIndexOf(QLatin1Char('-'));
        if (lastDash > 0 && lastDash + 1 < s.size()) {
            const QString left = s.left(lastDash);
            const QString tail = s.mid(lastDash + 1);
            bool allDigits = true;
            bool allHex = true;
            bool allAlnum = true;
            bool hasDigit = false;
            for (const QChar qc : tail) {
                if (!isDigitAscii(qc)) {
                    allDigits = false;
                } else {
                    hasDigit = true;
                }
                if (!isHexAscii(qc)) {
                    allHex = false;
                }
                if (!isAlnumAscii(qc)) {
                    allAlnum = false;
                }
            }
            const bool looksRandom =
                allDigits ||
                (allHex && tail.size() >= 6) ||
                (allAlnum && hasDigit && tail.size() >= 4) ||
                (allAlnum &&
                 (left.contains(QStringLiteral("\\x")) || left.contains(QLatin1Char('.'))));
            if (looksRandom) {
                s = left;
            }
        }
    }

    out.rawBeforeLauncher = s;

    // 4. Opsiyonel <launcher>- önekini yalnızca gerçekten launcher olduğunda kırp;
    //    kaçışsız tireli AppID'lerin (ör. firefox-esr) ilk parçasını yutma.
    QString rawApp = s;
    if (out.hadAppPrefix && !out.hadFlatpakPrefix) {
        const QString preLower = ProcessCollector::unescapeSystemdAppId(s).toLower();
        if (!isSessionHelperUnit(preLower)) {
            const qsizetype firstDash = s.indexOf(QLatin1Char('-'));
            if (firstDash > 0 && firstDash + 1 < s.size()) {
                const QString prefix = s.left(firstDash);
                const QString rest = s.mid(firstDash + 1);
                const bool restHasEscapes = rest.contains(QStringLiteral("\\x"));
                const bool restLooksRdns =
                    !prefix.contains(QLatin1Char('.')) && rest.contains(QLatin1Char('.'));
                if (isKnownDesktopLauncher(prefix.toLower()) || restHasEscapes || restLooksRdns) {
                    rawApp = rest;
                }
            }
        }
    }

    out.rawAppId = rawApp;
    out.appId = ProcessCollector::unescapeSystemdAppId(rawApp);
    return out;
}

} // namespace

std::uint64_t ProcessCollector::parseMemValueWithUnit(std::string_view sv) {
    const std::string trimmed = sysfs::trim(sv);
    std::string_view view(trimmed);
    while (!view.empty() && std::isdigit(static_cast<unsigned char>(view.front())) == 0) {
        view.remove_prefix(1);
    }
    if (view.empty()) {
        return 0;
    }
    std::uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(view.data(), view.data() + view.size(), val);
    if (ec != std::errc{}) {
        return 0;
    }
    const std::string unit = sysfs::trim(std::string_view(ptr, view.data() + view.size() - ptr));
    if (unit == "KiB" || unit == "kB") {
        return val * 1024ULL;
    }
    if (unit == "MiB" || unit == "MB") {
        return val * 1024ULL * 1024ULL;
    }
    if (unit == "GiB" || unit == "GB") {
        return val * 1024ULL * 1024ULL * 1024ULL;
    }
    return val;
}

std::uint64_t ProcessCollector::parseTotalCpuTicksLine(std::string_view line) {
    if (!line.starts_with("cpu ")) {
        return 0;
    }
    std::istringstream iss{std::string(line)};
    std::string tag;
    std::uint64_t user = 0;
    std::uint64_t nice = 0;
    std::uint64_t system = 0;
    std::uint64_t idle = 0;
    std::uint64_t iowait = 0;
    std::uint64_t irq = 0;
    std::uint64_t softirq = 0;
    std::uint64_t steal = 0;
    // Linux /proc/stat: user zaten guest'i, nice zaten guest_nice'ı içerir;
    // yalnızca ilk 8 alan toplanarak KVM/QEMU çift sayımı önlenir.
    if (!(iss >> tag >> user >> nice >> system >> idle)) {
        return 0;
    }
    (void)(iss >> iowait >> irq >> softirq >> steal);
    return user + nice + system + idle + iowait + irq + softirq + steal;
}

bool ProcessCollector::parseProcStatLine(std::string_view statContent, ParsedProcStat& out) {
    const auto openParen = statContent.find('(');
    const auto closeParen = statContent.rfind(')');
    if (openParen == std::string_view::npos || closeParen == std::string_view::npos ||
        closeParen <= openParen) {
        return false;
    }

    out = ParsedProcStat{};
    out.rawComm = QString::fromUtf8(
        statContent.data() + openParen + 1,
        static_cast<qsizetype>(closeParen - openParen - 1));

    std::istringstream iss{std::string(statContent.substr(closeParen + 1))};
    std::uint64_t skipU = 0;
    int pgrp = 0;
    int session = 0;
    int ttyNr = 0;
    int tpgid = 0;
    unsigned int flags = 0;
    std::uint64_t cutime = 0;
    std::uint64_t cstime = 0;
    long priority = 0;
    long niceVal = 0;
    long numThreads = 1;
    std::uint64_t itreal = 0;

    if (!(iss >> out.stateChar >> out.ppid >> pgrp >> session >> ttyNr >> tpgid
              >> flags >> skipU >> skipU >> skipU >> skipU >> out.utime >> out.stime
              >> cutime >> cstime >> priority >> niceVal >> numThreads >> itreal
              >> out.startTimeTicks)) {
        return false;
    }

    constexpr unsigned int kPfKthread = 0x00200000U;
    out.isKernelThread = (flags & kPfKthread) != 0U;
    out.niceValue = static_cast<int>(niceVal);
    out.threads = std::max(1, static_cast<int>(numThreads));
    return true;
}

bool ProcessCollector::parseStatmLine(std::string_view statmContent,
                                      std::uint64_t pageSize,
                                      ParsedStatm& out) {
    std::istringstream iss{std::string(statmContent)};
    std::uint64_t vmPages = 0;
    std::uint64_t rssPages = 0;
    std::uint64_t sharedPages = 0;
    if (!(iss >> vmPages >> rssPages >> sharedPages)) {
        return false;
    }
    out.rssBytes = rssPages * pageSize;
    out.sharedBytes = sharedPages * pageSize;
    out.privateBytes = (out.rssBytes > out.sharedBytes)
        ? (out.rssBytes - out.sharedBytes)
        : 0ULL;
    return true;
}

ProcessCollector::DrmFdinfoSample ProcessCollector::parseDrmFdinfo(std::string_view content) {
    DrmFdinfoSample sample;
    std::string fallbackDriver;
    std::uint64_t residentVram = 0;
    std::uint64_t legacyVram = 0;
    std::uint64_t residentSys = 0;
    std::uint64_t legacySys = 0;

    std::istringstream iss{std::string(content)};
    std::string fdLine;
    while (std::getline(iss, fdLine)) {
        const auto colon = fdLine.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string_view k(fdLine.data(), colon);
        const std::string_view v(fdLine.data() + colon + 1, fdLine.size() - colon - 1);
        if (k == "drm-pdev") {
            sample.pdev = sysfs::trim(v);
        } else if (k == "drm-driver") {
            fallbackDriver = sysfs::trim(v);
        } else if (k == "drm-client-id") {
            const std::string t = sysfs::trim(v);
            const auto [cp, cec] = std::from_chars(t.data(), t.data() + t.size(), sample.clientId);
            sample.hasClientId = (cec == std::errc{});
            (void)cp;
        } else if (k.starts_with("drm-engine-") && v.find("ns") != std::string_view::npos) {
            sample.engineNs += parseNanosecondsValue(v);
            sample.hasMetrics = true;
        } else if (k.starts_with("drm-cycles-")) {
            const std::string eng(k.substr(11));
            if (!eng.empty()) {
                sample.engineCycles[eng] += parseNanosecondsValue(v);
                sample.hasMetrics = true;
            }
        } else if (k.starts_with("drm-total-cycles-")) {
            const std::string eng(k.substr(17));
            if (!eng.empty()) {
                sample.engineTotalCycles[eng] = parseNanosecondsValue(v);
            }
        } else if (k.starts_with("drm-resident-vram") || k.starts_with("drm-resident-local")) {
            residentVram += parseMemValueWithUnit(v);
            sample.hasMetrics = true;
        } else if (k.starts_with("drm-memory-vram") || k.starts_with("drm-memory-local")) {
            legacyVram += parseMemValueWithUnit(v);
            sample.hasMetrics = true;
        } else if (k.starts_with("drm-resident-system") || k.starts_with("drm-resident-gtt")) {
            residentSys += parseMemValueWithUnit(v);
            sample.hasMetrics = true;
        } else if (k.starts_with("drm-memory-system") || k.starts_with("drm-memory-gtt")) {
            legacySys += parseMemValueWithUnit(v);
            sample.hasMetrics = true;
        }
    }
    sample.vramBytes = (residentVram > 0) ? residentVram : legacyVram;
    sample.sysMemBytes = (residentSys > 0) ? residentSys : legacySys;
    if (sample.pdev.empty()) {
        sample.pdev = std::move(fallbackDriver);
    }
    return sample;
}

ProcessCollector::DrmProcessEvalResult ProcessCollector::evaluateProcessDrmFdinfos(
    const std::vector<DrmFdinfoSample>& samples,
    double safeDtSec,
    const std::unordered_map<std::string, DrmClientState>& prevClients,
    std::unordered_map<std::string, DrmClientState>& nextClients) {
    DrmProcessEvalResult res;
    std::unordered_set<std::string> seenKeys;
    std::uint64_t drmVramBytes = 0;
    std::uint64_t drmSysMemBytes = 0;
    double totalGpuPct = 0.0;
    bool sawMetrics = false;
    std::size_t anonIdx = 0;

    for (const auto& s : samples) {
        if (!s.hasMetrics) {
            continue;
        }
        const std::string clientKey = s.hasClientId
            ? (s.pdev + "#" + std::to_string(s.clientId))
            : (s.pdev + "#anon" + std::to_string(anonIdx++));
        if (!seenKeys.insert(clientKey).second) {
            continue;
        }

        sawMetrics = true;
        drmVramBytes += s.vramBytes;
        drmSysMemBytes += s.sysMemBytes;

        DrmClientState curr;
        curr.engineNs = s.engineNs;
        curr.engineCycles = s.engineCycles;
        curr.engineTotalCycles = s.engineTotalCycles;

        if (const auto prevIt = prevClients.find(clientKey); prevIt != prevClients.end()) {
            const DrmClientState& prev = prevIt->second;
            double nsPct = 0.0;
            if (curr.engineNs >= prev.engineNs) {
                const std::uint64_t dNs = curr.engineNs - prev.engineNs;
                nsPct = 100.0 * static_cast<double>(dNs) / (safeDtSec * 1e9);
            }

            double cyclesPct = 0.0;
            for (const auto& [eng, currCycles] : curr.engineCycles) {
                const auto pCycIt = prev.engineCycles.find(eng);
                const auto cTotIt = curr.engineTotalCycles.find(eng);
                const auto pTotIt = prev.engineTotalCycles.find(eng);
                if (pCycIt != prev.engineCycles.end() &&
                    cTotIt != curr.engineTotalCycles.end() &&
                    pTotIt != prev.engineTotalCycles.end() &&
                    currCycles >= pCycIt->second &&
                    cTotIt->second > pTotIt->second) {
                    const std::uint64_t dCycles = currCycles - pCycIt->second;
                    const std::uint64_t dTotal = cTotIt->second - pTotIt->second;
                    cyclesPct += 100.0 * static_cast<double>(dCycles) / static_cast<double>(dTotal);
                }
            }
            totalGpuPct += std::max(nsPct, cyclesPct);
        }

        nextClients.emplace(clientKey, std::move(curr));
    }

    if (sawMetrics) {
        res.hasGpuMetrics = true;
        res.gpuPercent = std::clamp(totalGpuPct, 0.0, 100.0);
        res.gpuMemBytes = drmVramBytes + drmSysMemBytes;
    }
    return res;
}

ProcessCollector::ProcessCollector(NvmlBridge& nvml)
    : m_nvml(nvml) {
    const long ps = ::sysconf(_SC_PAGESIZE);
    if (ps > 0) {
        m_pageSize = static_cast<std::uint64_t>(ps);
    }
    m_currentUid = static_cast<std::uint32_t>(::getuid());
}

void ProcessCollector::initialize() {
    m_desktopIndex.reload();
}

QString ProcessCollector::resolveUsername(std::uint32_t uid) {
    if (const auto it = m_uidCache.find(uid); it != m_uidCache.end()) {
        return it->second;
    }

    struct passwd pwd{};
    struct passwd* result = nullptr;
    std::vector<char> buf(4096);
    if (::getpwuid_r(static_cast<uid_t>(uid), &pwd, buf.data(), buf.size(), &result) == 0 &&
        result != nullptr && result->pw_name != nullptr) {
        QString name = QString::fromUtf8(result->pw_name);
        m_uidCache.emplace(uid, name);
        return name;
    }

    QString fallback = QString::number(uid);
    m_uidCache.emplace(uid, fallback);
    return fallback;
}

ProcessSnapshot ProcessCollector::collect(double elapsedSec, bool probeSleepingGpus) {
    if (!m_desktopIndex.isLoaded()) {
        m_desktopIndex.reload();
    }

    ProcessSnapshot snapshot;
    snapshot.timestampMs = QDateTime::currentMSecsSinceEpoch();
    snapshot.currentUserUid = m_currentUid;

    const double safeDt = std::max(elapsedSec, 0.001);

    const std::uint64_t currSysTotalTicks = readTotalCpuTicks();
    const std::uint64_t deltaSysTicks = (m_hasPrevSysTicks && currSysTotalTicks > m_prevSysTotalTicks)
        ? (currSysTotalTicks - m_prevSysTotalTicks)
        : 0;
    m_prevSysTotalTicks = currSysTotalTicks;
    m_hasPrevSysTicks = true;

    const auto tcpRates = m_sockDiag.collectTcpInodeRates(safeDt);
    const auto nvmlProcs = m_nvml.queryAllProcessMetrics(probeSleepingGpus);

    std::unordered_map<ProcKey, CachedStaticInfo, ProcKeyHash> nextStaticCache;
    std::unordered_map<ProcKey, std::uint64_t, ProcKeyHash> nextCpuTicks;
    std::unordered_map<ProcKey, PrevIo, ProcKeyHash> nextIoBytes;
    std::unordered_map<ProcKey,
                       std::unordered_map<std::string, DrmClientState>,
                       ProcKeyHash>
        nextDrmClients;

    DIR* procDir = ::opendir("/proc");
    if (!procDir) {
        return snapshot;
    }

    std::string statContent;
    std::string fileContent;
    char pathBuf[512];
    char linkBuf[4096];

    while (const dirent* ent = ::readdir(procDir)) {
        if (!isNumericName(ent->d_name)) {
            continue;
        }

        int pid = 0;
        const std::string_view pidSv(ent->d_name);
        const auto [pPtr, pEc] = std::from_chars(pidSv.data(), pidSv.data() + pidSv.size(), pid);
        if (pEc != std::errc{} || pid <= 0) {
            continue;
        }

        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/stat", pid);
        if (!readSmallFile(pathBuf, statContent)) {
            continue;
        }

        ParsedProcStat parsedStat;
        if (!parseProcStatLine(statContent, parsedStat)) {
            continue;
        }

        ProcessInfo proc;
        proc.pid = pid;
        const QString rawComm = parsedStat.rawComm;
        proc.name = rawComm;
        proc.stateChar = parsedStat.stateChar;
        proc.ppid = parsedStat.ppid;
        proc.isKernelThread = parsedStat.isKernelThread;
        proc.niceValue = parsedStat.niceValue;
        proc.threads = parsedStat.threads;
        proc.startTimeTicks = parsedStat.startTimeTicks;

        const std::uint64_t utime = parsedStat.utime;
        const std::uint64_t stime = parsedStat.stime;
        const std::uint64_t starttime = parsedStat.startTimeTicks;

        const ProcKey key{pid, starttime};
        if (const auto sIt = m_staticCache.find(key);
            sIt != m_staticCache.end() && sIt->second.rawComm == rawComm) {
            proc.uid = sIt->second.uid;
            proc.user = sIt->second.user;
            proc.exePath = sIt->second.exePath;
            nextStaticCache.emplace(key, sIt->second);
        } else {
            std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d", pid);
            struct stat procSt{};
            if (::stat(pathBuf, &procSt) != 0) {
                continue;
            }
            proc.uid = static_cast<std::uint32_t>(procSt.st_uid);
            proc.user = resolveUsername(proc.uid);

            std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/exe", pid);
            const ssize_t exeLen = ::readlink(pathBuf, linkBuf, sizeof(linkBuf) - 1);
            if (exeLen > 0) {
                linkBuf[exeLen] = '\0';
                proc.exePath = QString::fromUtf8(linkBuf, static_cast<qsizetype>(exeLen));
            }
            nextStaticCache.emplace(
                key, CachedStaticInfo{proc.uid, proc.user, proc.exePath, rawComm});
        }

        const std::uint64_t procTicks = utime + stime;
        nextCpuTicks.emplace(key, procTicks);

        if (deltaSysTicks > 0) {
            if (const auto it = m_prevCpuTicks.find(key); it != m_prevCpuTicks.end()) {
                const std::uint64_t dProc = (procTicks >= it->second)
                    ? (procTicks - it->second)
                    : 0;
                proc.cpuPercent = std::clamp(
                    100.0 * static_cast<double>(dProc) / static_cast<double>(deltaSysTicks),
                    0.0,
                    100.0);
            }
        }

        // Bellek (RSS, Özel ve Paylaşılan)
        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/statm", pid);
        if (readSmallFile(pathBuf, fileContent)) {
            ParsedStatm statm;
            if (parseStatmLine(fileContent, m_pageSize, statm)) {
                proc.rssBytes = statm.rssBytes;
                proc.sharedBytes = statm.sharedBytes;
                proc.privateBytes = statm.privateBytes;
            }
        }

        // Komut satırı
        std::string rawArgv0;
        std::string rawArgv1;
        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/cmdline", pid);
        if (readSmallFile(pathBuf, fileContent) && !fileContent.empty()) {
            const auto firstNul = fileContent.find('\0');
            if (firstNul == std::string::npos) {
                rawArgv0 = fileContent;
            } else {
                rawArgv0 = fileContent.substr(0, firstNul);
                const std::size_t arg1Start = firstNul + 1;
                if (arg1Start < fileContent.size()) {
                    const auto secondNul = fileContent.find('\0', arg1Start);
                    rawArgv1 = (secondNul == std::string::npos)
                        ? fileContent.substr(arg1Start)
                        : fileContent.substr(arg1Start, secondNul - arg1Start);
                }
            }
            for (char& ch : fileContent) {
                if (ch == '\0') {
                    ch = ' ';
                }
            }
            proc.cmdline = QString::fromUtf8(sysfs::trim(fileContent));
        }
        if (proc.cmdline.isEmpty()) {
            proc.cmdline = QStringLiteral("[%1]").arg(proc.name);
        }

        // Linux çekirdeği /proc/[pid]/stat içindeki comm değerini 15 baytta keser.
        // Kısaltılmış ise exe/cmdline üzerinden gerçek yürütülebilir/betik adını geri yükle.
        if (!proc.isKernelThread && proc.name.size() >= 15) {
            auto baseNameOf = [](QString s) -> QString {
                if (s.endsWith(QStringLiteral(" (deleted)"))) {
                    s.chop(10);
                }
                const qsizetype slash = s.lastIndexOf(QLatin1Char('/'));
                return (slash >= 0) ? s.mid(slash + 1) : s;
            };
            const QString argv1Base = baseNameOf(QString::fromUtf8(rawArgv1).trimmed());
            const QString argv0Base = baseNameOf(QString::fromUtf8(rawArgv0).trimmed());
            const QString exeBase = baseNameOf(proc.exePath);

            if (!argv1Base.isEmpty() && argv1Base.startsWith(proc.name)) {
                proc.name = argv1Base;
            } else if (!argv0Base.isEmpty() && argv0Base.startsWith(proc.name)) {
                proc.name = argv0Base;
            } else if (!exeBase.isEmpty() && exeBase.startsWith(proc.name)) {
                proc.name = exeBase;
            }
        }

        // Disk G/Ç (/proc/[pid]/io)
        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/io", pid);
        if (readSmallFile(pathBuf, fileContent)) {
            proc.ioReadable = true;
            std::uint64_t rBytes = 0;
            std::uint64_t wBytes = 0;
            auto parseIoCounter = [](std::string_view line,
                                     std::string_view prefix,
                                     std::uint64_t& outVal) -> bool {
                if (!line.starts_with(prefix)) {
                    return false;
                }
                std::string_view rest = line.substr(prefix.size());
                while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
                    rest.remove_prefix(1);
                }
                if (rest.empty()) {
                    return false;
                }
                const auto [ptr, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), outVal);
                (void)ptr;
                return ec == std::errc{};
            };
            std::istringstream iss(fileContent);
            std::string ioLine;
            while (std::getline(iss, ioLine)) {
                if (!parseIoCounter(ioLine, "read_bytes:", rBytes)) {
                    (void)parseIoCounter(ioLine, "write_bytes:", wBytes);
                }
            }
            nextIoBytes.emplace(key, PrevIo{rBytes, wBytes});
            if (const auto it = m_prevIoBytes.find(key); it != m_prevIoBytes.end()) {
                const std::uint64_t dr = (rBytes >= it->second.readBytes)
                    ? (rBytes - it->second.readBytes)
                    : 0;
                const std::uint64_t dw = (wBytes >= it->second.writeBytes)
                    ? (wBytes - it->second.writeBytes)
                    : 0;
                proc.diskReadBytesPerSec = static_cast<double>(dr) / safeDt;
                proc.diskWriteBytesPerSec = static_cast<double>(dw) / safeDt;
            }
        }

        // cgroup v2 yolu
        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/cgroup", pid);
        if (readSmallFile(pathBuf, fileContent)) {
            std::istringstream iss(fileContent);
            std::string cgLine;
            while (std::getline(iss, cgLine)) {
                const auto lastColon = cgLine.rfind(':');
                if (lastColon != std::string::npos) {
                    proc.cgroupPath = QString::fromUtf8(sysfs::trim(cgLine.substr(lastColon + 1)));
                    if (cgLine.starts_with("0::")) {
                        break;
                    }
                }
            }
        }

        // Tek geçişli /proc/[pid]/fd taraması:
        // 1) socket:[inode] üzerinden Netlink TCP hızları
        // 2) YALNIZCA hedefi /dev/dri/ ile başlayan tanıtıcılar için fdinfo okunur!
        std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/fd", pid);
        if (DIR* fdDir = ::opendir(pathBuf)) {
            proc.netReadable = true;
            const int dfd = ::dirfd(fdDir);

            std::unordered_set<std::uint64_t> seenSocketInodes;
            std::vector<DrmFdinfoSample> drmSamples;

            while (const dirent* fdEnt = ::readdir(fdDir)) {
                if (fdEnt->d_name[0] == '.') {
                    continue;
                }
                const ssize_t tLen = ::readlinkat(dfd, fdEnt->d_name, linkBuf, sizeof(linkBuf) - 1);
                if (tLen <= 0) {
                    continue;
                }
                linkBuf[tLen] = '\0';
                const std::string_view target(linkBuf, static_cast<std::size_t>(tLen));

                std::uint64_t inode = 0;
                if (parseSocketInode(target, inode)) {
                    if (seenSocketInodes.insert(inode).second) {
                        if (const auto rIt = tcpRates.find(inode); rIt != tcpRates.end()) {
                            ++proc.tcpSocketCount;
                            proc.netRxBytesPerSec += rIt->second.rxBytesPerSec;
                            proc.netTxBytesPerSec += rIt->second.txBytesPerSec;
                        }
                    }
                    continue;
                }

                // Performans kuralı: fdinfo yalnızca /dev/dri/ aygıtları için açılır!
                if (target.starts_with("/dev/dri/")) {
                    std::snprintf(pathBuf, sizeof(pathBuf), "/proc/%d/fdinfo/%s", pid, fdEnt->d_name);
                    if (!readSmallFile(pathBuf, fileContent)) {
                        continue;
                    }
                    DrmFdinfoSample sample = parseDrmFdinfo(fileContent);
                    if (sample.hasMetrics) {
                        drmSamples.push_back(std::move(sample));
                    }
                }
            }
            ::closedir(fdDir);

            if (!drmSamples.empty()) {
                static const std::unordered_map<std::string, DrmClientState> kEmptyPrev;
                const auto prevIt = m_prevDrmClients.find(key);
                const auto& prevProcClients =
                    (prevIt != m_prevDrmClients.end()) ? prevIt->second : kEmptyPrev;
                std::unordered_map<std::string, DrmClientState> nextProcClients;
                const DrmProcessEvalResult drmRes = evaluateProcessDrmFdinfos(
                    drmSamples, safeDt, prevProcClients, nextProcClients);
                if (drmRes.hasGpuMetrics) {
                    proc.hasGpuMetrics = true;
                    proc.gpuPercent = drmRes.gpuPercent;
                    proc.gpuMemBytes = drmRes.gpuMemBytes;
                }
                if (!nextProcClients.empty()) {
                    nextDrmClients.emplace(key, std::move(nextProcClients));
                }
            }
        }

        if (const auto nvIt = nvmlProcs.find(static_cast<std::uint32_t>(pid)); nvIt != nvmlProcs.end()) {
            proc.hasGpuMetrics = true;
            proc.gpuPercent = std::max(proc.gpuPercent, nvIt->second.smUtilPercent);
            proc.gpuMemBytes = std::max(proc.gpuMemBytes, nvIt->second.vramBytes);
        }

        ++snapshot.totalProcessCount;
        snapshot.totalThreadCount += proc.threads;
        snapshot.processes.push_back(std::move(proc));
    }

    ::closedir(procDir);

    m_staticCache = std::move(nextStaticCache);
    m_prevCpuTicks = std::move(nextCpuTicks);
    m_prevIoBytes = std::move(nextIoBytes);
    m_prevDrmClients = std::move(nextDrmClients);

    snapshot.applications = buildApplications(snapshot.processes);

    // Uygulama ikonlarını ilgili alt süreçlere de yansıt; kalan süreçler için ikili/sistem ikonu ata
    QHash<int, QString> pidToIcon;
    for (const ApplicationInfo& app : snapshot.applications) {
        if (!app.iconName.isEmpty() &&
            app.iconName != QStringLiteral("application-x-executable")) {
            for (int pid : app.pids) {
                pidToIcon.insert(pid, app.iconName);
            }
        }
    }

    for (ProcessInfo& proc : snapshot.processes) {
        if (const auto it = pidToIcon.constFind(proc.pid); it != pidToIcon.constEnd()) {
            proc.iconName = *it;
            continue;
        }
        if (proc.isKernelThread) {
            proc.iconName = QStringLiteral("applications-system");
            continue;
        }
        const QString exeBase = cleanExeBasename(proc.exePath);
        QString resolved = m_desktopIndex.findIconByProcessName(proc.name, exeBase);
        if (!resolved.isEmpty()) {
            proc.iconName = resolved;
            continue;
        }
        const QString lower = (!exeBase.isEmpty() ? exeBase : proc.name).toLower();
        if (lower == QStringLiteral("bash") || lower == QStringLiteral("zsh") ||
            lower == QStringLiteral("fish") || lower == QStringLiteral("sh") ||
            lower == QStringLiteral("dash") || lower == QStringLiteral("tmux")) {
            proc.iconName = QStringLiteral("utilities-terminal");
        } else if (lower == QStringLiteral("systemd") || lower.startsWith(QStringLiteral("dbus")) ||
                   lower == QStringLiteral("pipewire") || lower == QStringLiteral("wireplumber")) {
            proc.iconName = QStringLiteral("preferences-system-services");
        } else {
            proc.iconName = lower;
        }
    }

    return snapshot;
}

QString ProcessCollector::unescapeSystemdAppId(const QString& input) {
    const QByteArray utf8 = input.toUtf8();
    QByteArray out;
    out.reserve(utf8.size());

    const qsizetype len = utf8.size();
    for (qsizetype i = 0; i < len; ++i) {
        const char ch = utf8.at(i);
        if (ch == '\0') {
            continue;
        }
        if (ch == '\\' && i + 3 < len && utf8.at(i + 1) == 'x') {
            const int hi = hexNibble(static_cast<unsigned char>(utf8.at(i + 2)));
            const int lo = hexNibble(static_cast<unsigned char>(utf8.at(i + 3)));
            if (hi >= 0 && lo >= 0) {
                const unsigned int byteVal = static_cast<unsigned int>((hi << 4) | lo);
                if (byteVal != 0U) {
                    out.append(static_cast<char>(byteVal));
                }
                i += 3;
                continue;
            }
        }
        out.append(ch);
    }
    return QString::fromUtf8(out);
}

QString ProcessCollector::extractScopeAppId(const QString& rawUnit) {
    return parseScopeUnit(rawUnit).appId;
}

QVector<ApplicationInfo> ProcessCollector::buildApplications(
    const QVector<ProcessInfo>& processes) const {
    return buildApplicationsWithIndex(processes, m_desktopIndex, m_currentUid);
}

QVector<ApplicationInfo> ProcessCollector::buildApplicationsWithIndex(
    const QVector<ProcessInfo>& processes,
    const DesktopEntryIndex& desktopIndex,
    std::uint32_t currentUid) {

    QHash<int, int> pidToIndex;
    pidToIndex.reserve(processes.size());
    for (int i = 0; i < processes.size(); ++i) {
        pidToIndex.insert(processes[i].pid, i);
    }

    struct ResolvedApp {
        QString key;
        QString name;
        QString iconName;
        QString desktopId;
    };

    enum class ScopeResolveStatus {
        Matched,
        Rejected,
        NotMatched
    };

    struct ScopeResolveResult {
        ScopeResolveStatus status{ScopeResolveStatus::NotMatched};
        ResolvedApp app;
        std::optional<ResolvedApp> scopeFallback;
    };

    QHash<int, ResolvedApp> pidAppMap;
    QHash<int, ResolvedApp> scopeFallbackMap;
    QSet<int> rejectedPids;

    auto resolveFromScope = [&](const QString& unitName) -> ScopeResolveResult {
        const ParsedScopeUnit parsed = parseScopeUnit(unitName);
        if (parsed.appId.isEmpty()) {
            return {};
        }

        const QString preLower = unescapeSystemdAppId(parsed.rawBeforeLauncher).toLower();
        const QString appLower = parsed.appId.toLower();
        if (isSessionHelperUnit(preLower) || isSessionHelperUnit(appLower)) {
            return ScopeResolveResult{ScopeResolveStatus::Rejected, {}, std::nullopt};
        }

        auto lookupDesktopId = [&](const QString& candidate) -> std::optional<ScopeResolveResult> {
            if (candidate.isEmpty()) {
                return std::nullopt;
            }
            if (const DesktopAppMeta* meta = desktopIndex.findByDesktopId(candidate)) {
                if (meta->noDisplay) {
                    return ScopeResolveResult{ScopeResolveStatus::Rejected, {}, std::nullopt};
                }
                return ScopeResolveResult{
                    ScopeResolveStatus::Matched,
                    ResolvedApp{
                        QStringLiteral("desktop:%1").arg(meta->desktopId.toLower()),
                        meta->localizedName(),
                        meta->iconName,
                        meta->desktopId,
                    },
                    std::nullopt,
                };
            }
            return std::nullopt;
        };

        if (auto res = lookupDesktopId(parsed.appId)) {
            return *res;
        }
        if (parsed.rawBeforeLauncher != parsed.rawAppId) {
            if (auto res = lookupDesktopId(unescapeSystemdAppId(parsed.rawBeforeLauncher))) {
                return *res;
            }
        }

        // .desktop eşleşmediyse NotMatched dön (Aşama 2 ve 3 çalışsın);
        // gerçek app-/flatpak- kapsamları için son çare scope yedeğini taşı,
        // ancak @autostart.service birimleri için sahte scope:* satırı üretme.
        ScopeResolveResult notMatched;
        notMatched.status = ScopeResolveStatus::NotMatched;
        const bool isAutostartService =
            unitName.trimmed().endsWith(QStringLiteral("@autostart.service"));
        if ((parsed.hadAppPrefix || parsed.hadFlatpakPrefix) && !isAutostartService) {
            notMatched.scopeFallback = ResolvedApp{
                QStringLiteral("scope:%1").arg(appLower),
                parsed.appId,
                QStringLiteral("application-x-executable"),
                {},
            };
        }
        return notMatched;
    };

    // Aşama 1: systemd kullanıcı app.slice kapsamları
    // Aşama 2: .desktop Exec / StartupWMClass eşleşmesi
    for (const ProcessInfo& p : processes) {
        if (p.uid != currentUid || p.isKernelThread) {
            continue;
        }

        const qsizetype appSliceIdx = p.cgroupPath.indexOf(QStringLiteral("/app.slice/"));
        if (appSliceIdx >= 0) {
            QString unitPart = p.cgroupPath.mid(appSliceIdx + 11);
            const qsizetype slashPos = unitPart.indexOf(QLatin1Char('/'));
            if (slashPos > 0) {
                unitPart = unitPart.left(slashPos);
            }
            const ScopeResolveResult scopeRes = resolveFromScope(unitPart);
            if (scopeRes.status == ScopeResolveStatus::Matched) {
                pidAppMap.insert(p.pid, scopeRes.app);
                continue;
            }
            if (scopeRes.status == ScopeResolveStatus::Rejected) {
                rejectedPids.insert(p.pid);
                continue;
            }
            if (scopeRes.scopeFallback.has_value()) {
                scopeFallbackMap.insert(p.pid, *scopeRes.scopeFallback);
            }
        }

        if (isExcludedSlicePath(p.cgroupPath)) {
            continue;
        }

        const QString exeBase = cleanExeBasename(p.exePath);
        if (const DesktopAppMeta* meta = desktopIndex.findByProcess(p.name, exeBase, p.cmdline)) {
            pidAppMap.insert(p.pid,
                             ResolvedApp{
                                 QStringLiteral("desktop:%1").arg(meta->desktopId.toLower()),
                                 meta->localizedName(),
                                 meta->iconName,
                                 meta->desktopId,
                             });
        }
    }

    // Aşama 3: Eşleşmemiş kullanıcı süreçlerini PPID soy ağacındaki masaüstü uygulamasına bağla
    for (const ProcessInfo& p : processes) {
        if (p.uid != currentUid || p.isKernelThread ||
            pidAppMap.contains(p.pid) || rejectedPids.contains(p.pid) ||
            isExcludedSlicePath(p.cgroupPath)) {
            continue;
        }

        int curPpid = p.ppid;
        QSet<int> visited;
        for (int depth = 0; depth < 16 && curPpid > 1; ++depth) {
            if (!visited.contains(curPpid)) {
                visited.insert(curPpid);
            } else {
                break;
            }
            if (const auto appIt = pidAppMap.constFind(curPpid); appIt != pidAppMap.constEnd()) {
                pidAppMap.insert(p.pid, *appIt);
                break;
            }
            const auto pIdxIt = pidToIndex.constFind(curPpid);
            if (pIdxIt == pidToIndex.constEnd()) {
                break;
            }
            curPpid = processes[*pIdxIt].ppid;
        }
    }

    // Aşama 1/2/3'te .desktop eşleşmeyen gerçek app-/flatpak- kapsamlarını koru
    for (auto it = scopeFallbackMap.cbegin(); it != scopeFallbackMap.cend(); ++it) {
        if (!pidAppMap.contains(it.key()) && !rejectedPids.contains(it.key())) {
            pidAppMap.insert(it.key(), it.value());
        }
    }

    QHash<QString, int> appKeyToOutIdx;
    QVector<ApplicationInfo> apps;

    for (const ProcessInfo& p : processes) {
        const auto it = pidAppMap.constFind(p.pid);
        if (it == pidAppMap.constEnd()) {
            continue;
        }

        const ResolvedApp& meta = *it;
        int outIdx = -1;
        if (const auto existingIt = appKeyToOutIdx.constFind(meta.key);
            existingIt != appKeyToOutIdx.constEnd()) {
            outIdx = *existingIt;
        } else {
            ApplicationInfo app;
            app.id = meta.key;
            app.name = meta.name;
            app.iconName = meta.iconName;
            app.desktopId = meta.desktopId;
            outIdx = static_cast<int>(apps.size());
            appKeyToOutIdx.insert(meta.key, outIdx);
            apps.push_back(std::move(app));
        }

        ApplicationInfo& target = apps[outIdx];
        target.pids.push_back(p.pid);
        target.instances.push_back(ProcessInstanceRef{p.pid, p.startTimeTicks});
        target.cpuPercent += p.cpuPercent;
        target.rssBytes += p.rssBytes;
        target.privateBytes += p.privateBytes;
        target.sharedBytes += p.sharedBytes;
        if (p.ioReadable) {
            target.ioReadable = true;
            target.diskReadBytesPerSec += p.diskReadBytesPerSec;
            target.diskWriteBytesPerSec += p.diskWriteBytesPerSec;
        }
        if (p.netReadable) {
            target.netReadable = true;
            target.netRxBytesPerSec += p.netRxBytesPerSec;
            target.netTxBytesPerSec += p.netTxBytesPerSec;
        }
        if (p.hasGpuMetrics) {
            target.hasGpuMetrics = true;
            target.gpuPercent = std::clamp(target.gpuPercent + p.gpuPercent, 0.0, 100.0);
            target.gpuMemBytes += p.gpuMemBytes;
        }
    }

    return apps;
}

} // namespace sysmon
