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

    void staleReplayAfterNotFoundRecoveryIgnored() {
        NvmlBridge bridge;
        const std::string slot = "0000:01:00.0";
        const std::unordered_map<std::uint32_t, std::uint64_t> activeMem = {
            {4242U, 512ULL * 1048576ULL},
        };

        // Poll 1 at t=1000 ms: valid 40% sample at T1=500000 us
        NvmlBridge::NvmlProcessUtilizationSample staleSample{};
        staleSample.pid = 4242U;
        staleSample.timeStamp = 500000ULL;
        staleSample.smUtil = 40U;

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out1;
        out1[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlSuccess, &staleSample, 1, activeMem, 1000ULL, out1);
        QCOMPARE(out1[4242U].smUtilPercent, 40.0);

        // Polls 2 & 3: 2x NVML_ERROR_NOT_FOUND past the 2s TTL -> triggers lastTs=0 recovery
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out2;
        out2[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 2000ULL, out2);

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out3;
        out3[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 3500ULL, out3);
        QCOMPARE(out3[4242U].smUtilPercent, 0.0);
        QCOMPARE(bridge.lastUtilTimestampForSlot(slot), 0ULL);

        // Poll 4 at t=4000 ms (recovery with lastTs=0): driver replays old T1 (40%) sample
        // Must be ignored (0.0%) and must NOT renew slotCache TTL.
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out4;
        out4[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlSuccess, &staleSample, 1, activeMem, 4000ULL, out4);
        QCOMPARE(out4[4242U].smUtilPercent, 0.0);

        // Poll 5 at t=4500 ms: NOT_FOUND must still see 0.0% (cache TTL was not renewed)
        std::unordered_map<std::uint32_t, NvmlProcessMetrics> out5;
        out5[4242U] = NvmlProcessMetrics{4242U, 0.0, 512ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 4500ULL, out5);
        QCOMPARE(out5[4242U].smUtilPercent, 0.0);
    }

    void newestZeroSampleOverridesOlderNonZeroSample() {
        NvmlBridge bridge;
        const std::string slot = "0000:01:00.0";
        const std::unordered_map<std::uint32_t, std::uint64_t> activeMem = {
            {5151U, 256ULL * 1048576ULL},
            {6262U, 256ULL * 1048576ULL},
        };

        // Initial T0=100000 us so recovery filter stays below T1 & T2
        NvmlBridge::NvmlProcessUtilizationSample initSample{};
        initSample.pid = 5151U;
        initSample.timeStamp = 100000ULL;
        initSample.smUtil = 40U;

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> outInit;
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlSuccess, &initSample, 1, activeMem, 1000ULL, outInit);
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 2000ULL, outInit);
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlErrorNotFound, nullptr, 0, activeMem, 3500ULL, outInit);
        QCOMPARE(bridge.lastUtilTimestampForSlot(slot), 0ULL);

        // Recovery returns both older T1 (40%) and newer T2 > T1 (0%) for same PID
        // (tested in both chronological and reverse order)
        NvmlBridge::NvmlProcessUtilizationSample olderA{};
        olderA.pid = 5151U;
        olderA.timeStamp = 500000ULL;
        olderA.smUtil = 40U;

        NvmlBridge::NvmlProcessUtilizationSample newerA{};
        newerA.pid = 5151U;
        newerA.timeStamp = 600000ULL;
        newerA.smUtil = 0U;

        NvmlBridge::NvmlProcessUtilizationSample newerB{};
        newerB.pid = 6262U;
        newerB.timeStamp = 600000ULL;
        newerB.smUtil = 0U;

        NvmlBridge::NvmlProcessUtilizationSample olderB{};
        olderB.pid = 6262U;
        olderB.timeStamp = 500000ULL;
        olderB.smUtil = 40U;

        const std::vector<NvmlBridge::NvmlProcessUtilizationSample> batch = {
            olderA, newerA, newerB, olderB
        };

        std::unordered_map<std::uint32_t, NvmlProcessMetrics> outRec;
        outRec[5151U] = NvmlProcessMetrics{5151U, 0.0, 256ULL * 1048576ULL};
        outRec[6262U] = NvmlProcessMetrics{6262U, 0.0, 256ULL * 1048576ULL};
        bridge.applyProcessUtilizationResult(
            slot, NvmlBridge::kNvmlSuccess, batch.data(), batch.size(), activeMem, 4000ULL, outRec);

        // Must report newest timestamp's value (0.0%), NOT std::max (40.0%)
        QCOMPARE(outRec[5151U].smUtilPercent, 0.0);
        QCOMPARE(outRec[6262U].smUtilPercent, 0.0);
    }
};

QTEST_APPLESS_MAIN(TestNvmlBridge)
#include "tst_nvml_bridge.moc"
