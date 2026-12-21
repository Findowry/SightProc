#include "core/NvmlBridge.h"

#include "core/FormatUtils.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace sysmon {

namespace {

constexpr unsigned int kNvmlTempGpu = 0;
constexpr unsigned int kNvmlClockGraphics = 0;
constexpr unsigned int kNvmlClockMem = 2;
constexpr std::uint64_t kProcUtilCacheTtlMs = 2000ULL;
constexpr unsigned int kNotFoundResetThreshold = 2U;
constexpr std::chrono::milliseconds kMinInitBackoff{std::chrono::seconds{10}};
constexpr std::chrono::milliseconds kMaxInitBackoff{std::chrono::seconds{30}};

std::uint64_t steadyNowMs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

template <typename Fn>
bool loadSymbol(void* handle, const char* name, Fn& outFn) {
    void* sym = dlsym(handle, name);
    if (!sym) {
        outFn = nullptr;
        return false;
    }
    std::memcpy(&outFn, &sym, sizeof(outFn));
    return true;
}

template <typename Fn>
bool loadVersionedSymbol(void* handle,
                           const char* primaryName,
                           const char* fallbackName,
                           Fn& outFn) {
    if (loadSymbol(handle, primaryName, outFn)) {
        return true;
    }
    return fallbackName && loadSymbol(handle, fallbackName, outFn);
}

template <typename ProcStruct, typename QueryFn>
void collectRunningProcMemory(void* dev,
                              QueryFn fn,
                              std::unordered_map<std::uint32_t, std::uint64_t>& outMem) {
    if (!fn || !dev) {
        return;
    }
    unsigned int count = 64;
    std::vector<ProcStruct> procs(count);
    int ret = fn(dev, &count, procs.data());
    if (ret == NvmlBridge::kNvmlErrorInsufficientSize && count > 0 && count <= 4096) {
        const unsigned int allocCount = std::min<unsigned int>(count + 16U, 4096U);
        procs.resize(allocCount);
        count = allocCount;
        ret = fn(dev, &count, procs.data());
    }
    if (ret == NvmlBridge::kNvmlSuccess) {
        for (unsigned int i = 0; i < count && i < procs.size(); ++i) {
            const std::uint32_t pid = static_cast<std::uint32_t>(procs[i].pid);
            const std::uint64_t rawMem = static_cast<std::uint64_t>(procs[i].usedGpuMemory);
            const std::uint64_t bytes = (rawMem == ~0ULL) ? 0ULL : rawMem;
            auto it = outMem.find(pid);
            if (it == outMem.end()) {
                outMem.emplace(pid, bytes);
            } else {
                it->second = std::max(it->second, bytes);
            }
        }
    }
}

std::vector<std::string> listAwakeNvidiaPciSlots(bool probeSleepingGpus,
                                                 std::size_t& outTotalNvidiaCards) {
    outTotalNvidiaCards = 0;
    std::vector<std::string> awakeSlots;
    std::error_code ec;
    const std::filesystem::path drmRoot("/sys/class/drm");
    if (!std::filesystem::exists(drmRoot, ec)) {
        return awakeSlots;
    }
    std::error_code iterEc;
    std::filesystem::directory_iterator it(drmRoot, iterEc);
    const std::filesystem::directory_iterator end;
    for (; !iterEc && it != end; it.increment(iterEc)) {
        const auto& entry = *it;
        const std::string name = entry.path().filename().string();
        if (!name.starts_with("card") || name.find('-') != std::string::npos) {
            continue;
        }
        std::error_code entryEc;
        const std::filesystem::path drvLink =
            std::filesystem::read_symlink(entry.path() / "device/driver", entryEc);
        if (entryEc || drvLink.filename().string() != "nvidia") {
            continue;
        }
        ++outTotalNvidiaCards;
        if (!probeSleepingGpus) {
            const auto ps = sysfs::readFirstLine(entry.path() / "device/power_state");
            if (ps && *ps == "D3cold") {
                continue;
            }
        }
        std::string slot;
        {
            std::ifstream uevent(entry.path() / "device/uevent");
            std::string line;
            while (std::getline(uevent, line)) {
                if (line.starts_with("PCI_SLOT_NAME=")) {
                    slot = sysfs::trim(line.substr(14));
                    break;
                }
            }
        }
        if (slot.empty()) {
            entryEc.clear();
            const std::filesystem::path devLink =
                std::filesystem::read_symlink(entry.path() / "device", entryEc);
            if (!entryEc && !devLink.empty()) {
                slot = devLink.filename().string();
            }
        }
        if (!slot.empty()) {
            awakeSlots.push_back(std::move(slot));
        }
    }
    return awakeSlots;
}

} // namespace

NvmlBridge::~NvmlBridge() {
    shutdown();
}

bool NvmlBridge::ensureInitialized() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return ensureInitializedLocked();
}

bool NvmlBridge::ensureInitializedLocked() {
    if (m_initialized) {
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < m_nextInitRetry) {
        return false;
    }

    auto scheduleRetry = [&]() {
        const auto delay = m_initBackoff;
        const auto nextBackoff = std::min(delay * 2, kMaxInitBackoff);
        shutdownLocked();
        m_nextInitRetry = now + delay;
        m_initBackoff = nextBackoff;
    };

    m_handle = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!m_handle) {
        m_handle = dlopen("libnvidia-ml.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (!m_handle) {
        scheduleRetry();
        return false;
    }

    const bool hasInit = loadVersionedSymbol(m_handle, "nvmlInit_v2", "nvmlInit", m_init);
    loadSymbol(m_handle, "nvmlShutdown", m_shutdown);
    loadVersionedSymbol(m_handle, "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount", m_getCount);
    loadVersionedSymbol(m_handle,
                        "nvmlDeviceGetHandleByIndex_v2",
                        "nvmlDeviceGetHandleByIndex",
                        m_getHandleByIndex);
    loadVersionedSymbol(m_handle,
                        "nvmlDeviceGetHandleByPciBusId_v2",
                        "nvmlDeviceGetHandleByPciBusId",
                        m_getHandleByPciBusId);
    loadSymbol(m_handle, "nvmlDeviceGetName", m_getName);
    loadSymbol(m_handle, "nvmlDeviceGetUtilizationRates", m_getUtilizationRates);
    loadSymbol(m_handle, "nvmlDeviceGetEncoderUtilization", m_getEncoderUtilization);
    loadSymbol(m_handle, "nvmlDeviceGetDecoderUtilization", m_getDecoderUtilization);
    loadSymbol(m_handle, "nvmlDeviceGetMemoryInfo_v2", m_getMemoryInfoV2);
    loadSymbol(m_handle, "nvmlDeviceGetMemoryInfo", m_getMemoryInfoV1);
    loadSymbol(m_handle, "nvmlDeviceGetTemperature", m_getTemperature);
    loadSymbol(m_handle, "nvmlDeviceGetClockInfo", m_getClockInfo);
    loadSymbol(m_handle, "nvmlDeviceGetPowerUsage", m_getPowerUsage);
    loadSymbol(m_handle, "nvmlDeviceGetFanSpeed_v2", m_getFanSpeedV2);
    loadSymbol(m_handle, "nvmlDeviceGetFanSpeed", m_getFanSpeedV1);

    if (!loadVersionedSymbol(m_handle,
                             "nvmlDeviceGetComputeRunningProcesses_v3",
                             "nvmlDeviceGetComputeRunningProcesses_v2",
                             m_getComputeProcsV2)) {
        loadSymbol(m_handle, "nvmlDeviceGetComputeRunningProcesses", m_getComputeProcsV1);
    }
    if (!loadVersionedSymbol(m_handle,
                             "nvmlDeviceGetGraphicsRunningProcesses_v3",
                             "nvmlDeviceGetGraphicsRunningProcesses_v2",
                             m_getGraphicsProcsV2)) {
        loadSymbol(m_handle, "nvmlDeviceGetGraphicsRunningProcesses", m_getGraphicsProcsV1);
    }
    loadSymbol(m_handle, "nvmlDeviceGetProcessUtilization", m_getProcessUtilization);

    if (!hasInit || m_init() != kNvmlSuccess) {
        scheduleRetry();
        return false;
    }

    m_initialized = true;
    m_nextInitRetry = {};
    m_initBackoff = kMinInitBackoff;
    return true;
}

bool NvmlBridge::queryDeviceByPciBusId(const QString& pciSlot, NvmlDeviceStats& out) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!ensureInitializedLocked()) {
        return false;
    }

    NvmlDevice dev = nullptr;
    if (m_getHandleByPciBusId && !pciSlot.isEmpty()) {
        const QByteArray slotBytes = pciSlot.toLatin1();
        if (m_getHandleByPciBusId(slotBytes.constData(), &dev) != kNvmlSuccess) {
            dev = nullptr;
        }
    }

    if (!dev && m_getCount && m_getHandleByIndex) {
        unsigned int count = 0;
        if (m_getCount(&count) == kNvmlSuccess && count == 1) {
            if (m_getHandleByIndex(0, &dev) != kNvmlSuccess) {
                dev = nullptr;
            }
        }
    }

    if (!dev) {
        return false;
    }

    if (m_getName) {
        char nameBuf[96] = {};
        if (m_getName(dev, nameBuf, sizeof(nameBuf)) == kNvmlSuccess) {
            nameBuf[sizeof(nameBuf) - 1] = '\0';
            out.name = QString::fromUtf8(nameBuf);
        }
    }

    if (m_getUtilizationRates) {
        NvmlUtilization util{};
        if (m_getUtilizationRates(dev, &util) == kNvmlSuccess) {
            out.gpuUtilPercent = static_cast<double>(util.gpu);
            out.memUtilPercent = static_cast<double>(util.memory);
        }
    }

    if (m_getEncoderUtilization) {
        unsigned int encUtil = 0;
        unsigned int samplingUs = 0;
        if (m_getEncoderUtilization(dev, &encUtil, &samplingUs) == kNvmlSuccess &&
            encUtil <= 100U) {
            out.gpuUtilPercent = std::max(out.gpuUtilPercent, static_cast<double>(encUtil));
        }
    }

    if (m_getDecoderUtilization) {
        unsigned int decUtil = 0;
        unsigned int samplingUs = 0;
        if (m_getDecoderUtilization(dev, &decUtil, &samplingUs) == kNvmlSuccess &&
            decUtil <= 100U) {
            out.gpuUtilPercent = std::max(out.gpuUtilPercent, static_cast<double>(decUtil));
        }
    }

    bool gotMemory = false;
    if (m_getMemoryInfoV2) {
        NvmlMemoryV2 memV2{};
        memV2.version = kNvmlMemoryV2Version;
        if (m_getMemoryInfoV2(dev, &memV2) == kNvmlSuccess) {
            out.vramUsedBytes = static_cast<std::uint64_t>(memV2.used);
            out.vramTotalBytes = static_cast<std::uint64_t>(memV2.total);
            gotMemory = true;
        }
    }
    if (!gotMemory && m_getMemoryInfoV1) {
        NvmlMemoryV1 memV1{};
        if (m_getMemoryInfoV1(dev, &memV1) == kNvmlSuccess) {
            out.vramUsedBytes = static_cast<std::uint64_t>(memV1.used);
            out.vramTotalBytes = static_cast<std::uint64_t>(memV1.total);
        }
    }

    if (m_getTemperature) {
        unsigned int temp = 0;
        if (m_getTemperature(dev, kNvmlTempGpu, &temp) == kNvmlSuccess) {
            out.tempC = static_cast<double>(temp);
        }
    }

    if (m_getClockInfo) {
        unsigned int clk = 0;
        if (m_getClockInfo(dev, kNvmlClockGraphics, &clk) == kNvmlSuccess) {
            out.coreClockMHz = static_cast<double>(clk);
        }
        if (m_getClockInfo(dev, kNvmlClockMem, &clk) == kNvmlSuccess) {
            out.memClockMHz = static_cast<double>(clk);
        }
    }

    if (m_getPowerUsage) {
        unsigned int mw = 0;
        if (m_getPowerUsage(dev, &mw) == kNvmlSuccess) {
            out.powerWatts = static_cast<double>(mw) / 1000.0;
        }
    }

    bool gotFan = false;
    if (m_getFanSpeedV2) {
        unsigned int fanPct = 0;
        if (m_getFanSpeedV2(dev, 0U, &fanPct) == kNvmlSuccess) {
            out.fanPercent = static_cast<double>(fanPct);
            gotFan = true;
        }
    }
    if (!gotFan && m_getFanSpeedV1) {
        unsigned int fanPct = 0;
        if (m_getFanSpeedV1(dev, &fanPct) == kNvmlSuccess) {
            out.fanPercent = static_cast<double>(fanPct);
        }
    }

    std::unordered_map<std::uint32_t, std::uint64_t> procMem;
    if (m_getComputeProcsV2) {
        collectRunningProcMemory<NvmlProcessInfoV2>(dev, m_getComputeProcsV2, procMem);
    } else if (m_getComputeProcsV1) {
        collectRunningProcMemory<NvmlProcessInfoV1>(dev, m_getComputeProcsV1, procMem);
    }

    if (m_getGraphicsProcsV2) {
        collectRunningProcMemory<NvmlProcessInfoV2>(dev, m_getGraphicsProcsV2, procMem);
    } else if (m_getGraphicsProcsV1) {
        collectRunningProcMemory<NvmlProcessInfoV1>(dev, m_getGraphicsProcsV1, procMem);
    }

    out.activeProcessCount = static_cast<int>(procMem.size());
    return true;
}

double NvmlBridge::extractSampleUtilPercent(
    const NvmlProcessUtilizationSample& sample) noexcept {
    bool hasValid = false;
    unsigned int best = 0U;
    for (const unsigned int v : {sample.smUtil, sample.encUtil, sample.decUtil}) {
        if (v <= 100U) {
            best = hasValid ? std::max(best, v) : v;
            hasValid = true;
        }
    }
    return hasValid ? static_cast<double>(best) : -1.0;
}

void NvmlBridge::applyProcessUtilizationResult(
    const std::string& slotKey,
    int nvmlRet,
    const NvmlProcessUtilizationSample* samples,
    std::size_t sampleCount,
    const std::unordered_map<std::uint32_t, std::uint64_t>& activeProcMem,
    std::uint64_t nowMs,
    std::unordered_map<std::uint32_t, NvmlProcessMetrics>& out) {
    std::lock_guard<std::mutex> lock(m_mutex);
    applyProcessUtilizationResultLocked(
        slotKey, nvmlRet, samples, sampleCount, activeProcMem, nowMs, out);
}

void NvmlBridge::applyProcessUtilizationResultLocked(
    const std::string& slotKey,
    int nvmlRet,
    const NvmlProcessUtilizationSample* samples,
    std::size_t sampleCount,
    const std::unordered_map<std::uint32_t, std::uint64_t>& activeProcMem,
    std::uint64_t nowMs,
    std::unordered_map<std::uint32_t, NvmlProcessMetrics>& out) {
    auto& slotCache = m_recentProcUtil[slotKey];
    for (auto it = slotCache.begin(); it != slotCache.end();) {
        if (nowMs < it->second.timestampMs || (nowMs - it->second.timestampMs) > kProcUtilCacheTtlMs) {
            it = slotCache.erase(it);
        } else {
            ++it;
        }
    }

    struct LatestPidSample {
        unsigned long long timeStamp{0};
        double utilPercent{0.0};
    };

    auto applyCachedForActive =
        [&](const std::unordered_map<std::uint32_t, LatestPidSample>* freshPids) {
            for (const auto& [pid, _] : activeProcMem) {
                if (freshPids && freshPids->find(pid) != freshPids->end()) {
                    continue;
                }
                if (const auto cit = slotCache.find(pid); cit != slotCache.end()) {
                    auto& entry = out[pid];
                    entry.pid = pid;
                    entry.smUtilPercent = std::max(entry.smUtilPercent, cit->second.utilPercent);
                }
            }
        };

    if (nvmlRet == kNvmlSuccess && samples) {
        m_consecutiveNotFound[slotKey] = 0U;
        const unsigned long long queryLastTs = m_lastUtilTsUs[slotKey];
        const unsigned long long prevConfirmedTs = m_lastConfirmedTsUs[slotKey];

        unsigned long long maxSampleTs = 0ULL;
        for (std::size_t i = 0; i < sampleCount; ++i) {
            if (samples[i].timeStamp > maxSampleTs) {
                maxSampleTs = samples[i].timeStamp;
            }
        }

        const bool driverClockReset =
            (queryLastTs == 0ULL && prevConfirmedTs > 0ULL &&
             maxSampleTs > 0ULL && maxSampleTs < prevConfirmedTs);
        const bool filterStale =
            (queryLastTs == 0ULL && prevConfirmedTs > 0ULL && !driverClockReset);

        std::unordered_map<std::uint32_t, LatestPidSample> freshByPid;
        for (std::size_t i = 0; i < sampleCount; ++i) {
            const auto& s = samples[i];
            if (filterStale && s.timeStamp <= prevConfirmedTs) {
                continue;
            }
            if (s.pid == 0) {
                continue;
            }
            const double util = extractSampleUtilPercent(s);
            if (util < 0.0) {
                continue;
            }
            const auto pid = static_cast<std::uint32_t>(s.pid);
            const auto it = freshByPid.find(pid);
            if (it == freshByPid.end() || s.timeStamp > it->second.timeStamp) {
                freshByPid[pid] = LatestPidSample{s.timeStamp, util};
            } else if (s.timeStamp == it->second.timeStamp) {
                it->second.utilPercent = std::max(it->second.utilPercent, util);
            }
        }
        for (const auto& [pid, latest] : freshByPid) {
            auto& entry = out[pid];
            entry.pid = pid;
            entry.smUtilPercent = std::max(entry.smUtilPercent, latest.utilPercent);
            slotCache[pid] = CachedProcUtil{latest.utilPercent, nowMs};
        }
        const unsigned long long nextTs = driverClockReset
            ? maxSampleTs
            : std::max({queryLastTs, prevConfirmedTs, maxSampleTs});
        m_lastConfirmedTsUs[slotKey] = nextTs;
        m_lastUtilTsUs[slotKey] = nextTs;
        applyCachedForActive(&freshByPid);
        return;
    }

    if (nvmlRet == kNvmlErrorNotFound) {
        applyCachedForActive(nullptr);
        if (!activeProcMem.empty()) {
            auto& streak = m_consecutiveNotFound[slotKey];
            ++streak;
            if (streak >= kNotFoundResetThreshold) {
                m_lastUtilTsUs[slotKey] = 0ULL;
                streak = 0U;
            }
        }
    }
}

void NvmlBridge::notifyAwakeSlots(const std::vector<std::string>& awakeSlots) {
    std::lock_guard<std::mutex> lock(m_mutex);
    notifyAwakeSlotsLocked(awakeSlots);
}

void NvmlBridge::notifyAwakeSlotsLocked(const std::vector<std::string>& awakeSlots) {
    if (awakeSlots.empty()) {
        m_lastUtilTsUs.clear();
        m_lastConfirmedTsUs.clear();
        m_consecutiveNotFound.clear();
        m_recentProcUtil.clear();
        return;
    }
    auto pruneSleeping = [&](std::unordered_map<std::string, unsigned long long>& tsMap) {
        for (auto it = tsMap.begin(); it != tsMap.end();) {
            if (it->first.starts_with("idx:")) {
                ++it;
                continue;
            }
            const bool isAwake =
                std::find(awakeSlots.begin(), awakeSlots.end(), it->first) != awakeSlots.end();
            if (!isAwake) {
                m_consecutiveNotFound.erase(it->first);
                m_recentProcUtil.erase(it->first);
                it = tsMap.erase(it);
            } else {
                ++it;
            }
        }
    };
    pruneSleeping(m_lastUtilTsUs);
    pruneSleeping(m_lastConfirmedTsUs);
}

unsigned long long NvmlBridge::lastUtilTimestampForSlot(const std::string& slotKey) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_lastUtilTsUs.find(slotKey);
    return (it != m_lastUtilTsUs.end()) ? it->second : 0ULL;
}

std::unordered_map<std::uint32_t, NvmlProcessMetrics>
NvmlBridge::queryAllProcessMetrics(bool probeSleepingGpus) {
    std::unordered_map<std::uint32_t, NvmlProcessMetrics> out;
    std::size_t totalNvidiaCards = 0;
    const std::vector<std::string> awakeSlots =
        listAwakeNvidiaPciSlots(probeSleepingGpus, totalNvidiaCards);
    if (awakeSlots.empty()) {
        notifyAwakeSlots(awakeSlots);
        return out;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    notifyAwakeSlotsLocked(awakeSlots);
    if (!ensureInitializedLocked()) {
        return out;
    }

    const std::uint64_t nowMs = steadyNowMs();

    auto queryDeviceMetrics = [&](NvmlDevice dev, const std::string& tsKey) {
        std::unordered_map<std::uint32_t, std::uint64_t> procMem;
        if (m_getComputeProcsV2) {
            collectRunningProcMemory<NvmlProcessInfoV2>(dev, m_getComputeProcsV2, procMem);
        } else if (m_getComputeProcsV1) {
            collectRunningProcMemory<NvmlProcessInfoV1>(dev, m_getComputeProcsV1, procMem);
        }
        if (m_getGraphicsProcsV2) {
            collectRunningProcMemory<NvmlProcessInfoV2>(dev, m_getGraphicsProcsV2, procMem);
        } else if (m_getGraphicsProcsV1) {
            collectRunningProcMemory<NvmlProcessInfoV1>(dev, m_getGraphicsProcsV1, procMem);
        }

        for (const auto& [pid, bytes] : procMem) {
            auto& entry = out[pid];
            entry.pid = pid;
            entry.vramBytes += bytes;
        }

        if (m_getProcessUtilization) {
            unsigned int sampleCount = 64;
            std::vector<NvmlProcessUtilizationSample> samples(sampleCount);
            const unsigned long long lastTs = m_lastUtilTsUs[tsKey];
            int ret = m_getProcessUtilization(dev, samples.data(), &sampleCount, lastTs);
            if (ret == kNvmlErrorInsufficientSize && sampleCount > 0 && sampleCount <= 4096) {
                const unsigned int allocCount = std::min<unsigned int>(sampleCount + 16U, 4096U);
                samples.resize(allocCount);
                sampleCount = allocCount;
                ret = m_getProcessUtilization(dev, samples.data(), &sampleCount, lastTs);
            }
            const std::size_t validCount = std::min<std::size_t>(sampleCount, samples.size());
            applyProcessUtilizationResultLocked(
                tsKey, ret, samples.data(), validCount, procMem, nowMs, out);
        }
    };

    if (m_getHandleByPciBusId) {
        // Çoklu NVIDIA sistemlerde yalnızca uyanık (veya yoklama açık) kartları PCI slotuyla sorgula;
        // D3cold uyuyan başka bir NVIDIA kartını kesinlikle uyandırma.
        for (const std::string& slot : awakeSlots) {
            NvmlDevice dev = nullptr;
            if (m_getHandleByPciBusId(slot.c_str(), &dev) == kNvmlSuccess && dev) {
                queryDeviceMetrics(dev, slot);
            }
        }
        return out;
    }

    // Yalnızca PCI bus ID sembolü yoksa ve uykuda NVIDIA kartı bulunmuyorsa indeksle sorgula
    if ((probeSleepingGpus || awakeSlots.size() == totalNvidiaCards) &&
        m_getCount && m_getHandleByIndex) {
        unsigned int count = 0;
        if (m_getCount(&count) == kNvmlSuccess && count > 0) {
            for (unsigned int devIdx = 0; devIdx < count; ++devIdx) {
                NvmlDevice dev = nullptr;
                if (m_getHandleByIndex(devIdx, &dev) == kNvmlSuccess && dev) {
                    queryDeviceMetrics(dev, "idx:" + std::to_string(devIdx));
                }
            }
        }
    }

    return out;
}

void NvmlBridge::shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    shutdownLocked();
}

void NvmlBridge::shutdownLocked() {
    if (m_initialized && m_shutdown) {
        m_shutdown();
    }
    m_initialized = false;
    m_nextInitRetry = {};
    m_initBackoff = kMinInitBackoff;
    m_init = nullptr;
    m_shutdown = nullptr;
    m_getCount = nullptr;
    m_getHandleByIndex = nullptr;
    m_getHandleByPciBusId = nullptr;
    m_getName = nullptr;
    m_getUtilizationRates = nullptr;
    m_getEncoderUtilization = nullptr;
    m_getDecoderUtilization = nullptr;
    m_getMemoryInfoV2 = nullptr;
    m_getMemoryInfoV1 = nullptr;
    m_getTemperature = nullptr;
    m_getClockInfo = nullptr;
    m_getPowerUsage = nullptr;
    m_getFanSpeedV2 = nullptr;
    m_getFanSpeedV1 = nullptr;
    m_getComputeProcsV2 = nullptr;
    m_getGraphicsProcsV2 = nullptr;
    m_getComputeProcsV1 = nullptr;
    m_getGraphicsProcsV1 = nullptr;
    m_getProcessUtilization = nullptr;
    m_lastUtilTsUs.clear();
    m_lastConfirmedTsUs.clear();
    m_consecutiveNotFound.clear();
    m_recentProcUtil.clear();
    if (m_handle) {
        dlclose(m_handle);
        m_handle = nullptr;
    }
}

} // namespace sysmon
