#include "core/NvmlBridge.h"

#include <QTest>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

using namespace sysmon;

class TestNvmlBridge : public QObject {
    Q_OBJECT

private slots:
    void nvdecNvencAndUnavailableSmUtil() {
        constexpr unsigned int kNotAvail = ~0U;

        // Pure NVDEC workload where NVML reports smUtil = NVML_VALUE_NOT_AVAILABLE (~0U)
        NvmlBridge::NvmlProcessUtilizationSample decSample{};
        decSample.pid = 1234;
        decSample.timeStamp = 100000ULL;
        decSample.smUtil = kNotAvail;
        decSample.memUtil = kNotAvail;
        decSample.encUtil = 0U;
        decSample.decUtil = 42U;
        QCOMPARE(NvmlBridge::extractSampleUtilPercent(decSample), 42.0);

        // Combined SM + NVENC workload -> must take max(15, 68) = 68.0%
        NvmlBridge::NvmlProcessUtilizationSample encSample{};
        encSample.pid = 5678;
        encSample.timeStamp = 100500ULL;
        encSample.smUtil = 15U;
        encSample.memUtil = 10U;
        encSample.encUtil = 68U;
        encSample.decUtil = kNotAvail;
        QCOMPARE(NvmlBridge::extractSampleUtilPercent(encSample), 68.0);

        // Completely unavailable sample must be ignored
        NvmlBridge::NvmlProcessUtilizationSample invalidSample{};
        invalidSample.pid = 9999;
        invalidSample.timeStamp = 101000ULL;
        invalidSample.smUtil = kNotAvail;
        invalidSample.memUtil = kNotAvail;
        invalidSample.encUtil = kNotAvail;
        invalidSample.decUtil = kNotAvail;
        QVERIFY(NvmlBridge::extractSampleUtilPercent(invalidSample) < 0.0);

        NvmlBridge bridge;
        const std::vector<NvmlBridge::NvmlProcessUtilizationSample> samples = {
            decSample, encSample, invalidSample
        };
        const std::unordered_map<std::uint32_t, std::uint64_t> activeMem = {
            {1234U, 128ULL * 1048576ULL},
            {5678U, 256ULL * 1048576ULL},
            {9999U, 64ULL * 1048576ULL},
        };
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out;
        bridge.applyProcessUtilizationResult(
            "0000:01:00.0", NvmlBridge::kNvmlSuccess, samples.data(), samples.size(), activeMem, 1000ULL, out);

        QCOMPARE(out[1234U].smUtilPercent, 42.0);
        QCOMPARE(out[5678U].smUtilPercent, 68.0);
        QVERIFY(out.find(9999U) == out.end());
    }

    void notFoundShortTtlCachePreservesAndExpires() {
        NvmlBridge bridge;
        const std::string slot = "0000:01:00.0";
        const std::unordered_map<std::uint32_t, std::uint64_t> activeMem = {
            {4242U, 512ULL * 1048576ULL},
        };

        // Poll 1 at t=1000 ms: valid 55% sample
        NvmlBridge::NvmlProcessUtilizationSample sample{};
        sample.pid = 4242U;
        sample.timeStamp = 500000ULL;
        sample.smUtil = 55U;
        sample.encUtil = 0U;
        sample.decUtil = 0U;

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out1;
        out1[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlSuccess, &sample, 1, activeMem, 1000ULL, out1);
        QCOMPARE(out1[4242U].smUtilPercent, 55.0);

        // Poll 2 at t=1800 ms (800 ms later, inside 2 s TTL): NVML_ERROR_NOT_FOUND (6)
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out2;
        out2[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 1800ULL, out2);
        QCOMPARE(out2[4242U].smUtilPercent, 55.0);

        // Poll 3 at t=4000 ms (3000 ms later, past TTL): cached value must expire -> 0.0%
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out3;
        out3[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 4000ULL, out3);
        QCOMPARE(out3[4242U].smUtilPercent, 0.0);
    }

    void d3coldAndConsecutiveNotFoundResetTimestamp() {
        NvmlBridge bridge;
        const std::string slotA = "0000:01:00.0";
        const std::string slotB = "0000:02:00.0";
        const std::unordered_map<std::uint32_t, std::uint64_t> activeMem = {
            {777U, 128ULL * 1048576ULL},
        };

        NvmlBridge::NvmlProcessUtilizationSample sampleA{};
        sampleA.pid = 777U;
        sampleA.timeStamp = 900000ULL;
        sampleA.smUtil = 30U;

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out;
        bridge.applyProcessUtilizationResult(
            slotA, NvmlBridge::kNvmlSuccess, &sampleA, 1, activeMem, 1000ULL, out);
        QCOMPARE(bridge.lastUtilTimestampForSlot(slotA), 900000ULL);

        // Case A: slotA enters D3cold (disappears from awakeSlots while slotB stays awake)
        bridge.notifyAwakeSlots({slotB});
        QCOMPARE(bridge.lastUtilTimestampForSlot(slotA), 0ULL);

        // Case B: active processes exist on slotB, consecutive NVML_ERROR_NOT_FOUND resets timestamp
        NvmlBridge::NvmlProcessUtilizationSample sampleB{};
        sampleB.pid = 777U;
        sampleB.timeStamp = 800000ULL;
        sampleB.smUtil = 25U;
        bridge.applyProcessUtilizationResult(
            slotB, NvmlBridge::kNvmlSuccess, &sampleB, 1, activeMem, 2000ULL, out);
        QCOMPARE(bridge.lastUtilTimestampForSlot(slotB), 800000ULL);

        bridge.applyProcessUtilizationResult(
            slotB, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 2500ULL, out);
        bridge.applyProcessUtilizationResult(
            slotB, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 3000ULL, out);
        QCOMPARE(bridge.lastUtilTimestampForSlot(slotB), 0ULL);
    }
};

QTEST_APPLESS_MAIN(TestNvmlBridge)
#include "tst_nvml_bridge.moc"
