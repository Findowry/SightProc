#include "core/ProcMapsParser.h"
#include "core/ProcessCollector.h"

#include <QTest>

#include <cstdint>
#include <string>

using namespace sysmon;

class TestProcParsers : public QObject {
    Q_OBJECT

private slots:
    void parseMemValueWithUnitAsanRegression() {
        // Use inputs longer than libstdc++ SSO (15 chars) so temporary std::string
        // allocations live on the heap and ASan would immediately catch UAF.
        const std::string longKib = "   drm-memory-vram-resident:       524288 KiB     \t\n";
        QCOMPARE(ProcessCollector::parseMemValueWithUnit(longKib), 524288ULL * 1024ULL);

        const std::string longMib = "   very-long-label-for-heap-allocation:  256 MiB   ";
        QCOMPARE(ProcessCollector::parseMemValueWithUnit(longMib), 256ULL * 1024ULL * 1024ULL);

        const std::string longGib = "   another-heap-allocated-memory-field: 4 GiB   ";
        QCOMPARE(ProcessCollector::parseMemValueWithUnit(longGib),
                 4ULL * 1024ULL * 1024ULL * 1024ULL);

        QCOMPARE(ProcessCollector::parseMemValueWithUnit("512 kB"), 512ULL * 1024ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit("64 MB"), 64ULL * 1024ULL * 1024ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit("2 GB"),
                 2ULL * 1024ULL * 1024ULL * 1024ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit("  4096 bytes  "), 4096ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit(""), 0ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit("   no-digits-at-all-heap-string   "), 0ULL);
        QCOMPARE(ProcessCollector::parseMemValueWithUnit("999999999999999999999999999999 KiB"), 0ULL);
    }

    void parseProcStatComplexNamesAndKthread() {
        // Process name containing spaces
        {
            const std::string line =
                "1234 (Web Content Worker) S 100 1234 100 0 -1 4194304 "
                "10 0 2 0 150 45 0 0 20 0 8 0 987654 1000 500";
            ProcessCollector::ParsedProcStat out;
            QVERIFY(ProcessCollector::parseProcStatLine(line, out));
            QCOMPARE(out.rawComm, QStringLiteral("Web Content Worker"));
            QCOMPARE(out.stateChar, 'S');
            QCOMPARE(out.ppid, 100);
            QVERIFY(!out.isKernelThread);
            QCOMPARE(out.utime, 150ULL);
            QCOMPARE(out.stime, 45ULL);
            QCOMPARE(out.niceValue, 0);
            QCOMPARE(out.threads, 8);
            QCOMPARE(out.startTimeTicks, 987654ULL);
        }

        // Process name containing nested parentheses "((foo))"
        {
            const std::string line =
                "5678 (((foo)) (bar)) R 42 5678 42 0 -1 4194560 "
                "1 2 3 4 999 111 0 0 10 -10 3 0 55555";
            ProcessCollector::ParsedProcStat out;
            QVERIFY(ProcessCollector::parseProcStatLine(line, out));
            QCOMPARE(out.rawComm, QStringLiteral("((foo)) (bar)"));
            QCOMPARE(out.stateChar, 'R');
            QCOMPARE(out.ppid, 42);
            QVERIFY(!out.isKernelThread);
            QCOMPARE(out.utime, 999ULL);
            QCOMPARE(out.stime, 111ULL);
            QCOMPARE(out.niceValue, -10);
            QCOMPARE(out.threads, 3);
            QCOMPARE(out.startTimeTicks, 55555ULL);
        }

        // Kernel thread with PF_KTHREAD (0x00200000 = 2097152) set in flags
        {
            const std::string line =
                "88 (kworker/u16:2) I 2 0 0 0 -1 69238880 "
                "0 0 0 0 0 12 0 0 0 -20 1 0 1234";
            // 69238880 = 0x04208060 -> bit 0x00200000 is set
            ProcessCollector::ParsedProcStat out;
            QVERIFY(ProcessCollector::parseProcStatLine(line, out));
            QCOMPARE(out.rawComm, QStringLiteral("kworker/u16:2"));
            QCOMPARE(out.ppid, 2);
            QVERIFY(out.isKernelThread);
            QCOMPARE(out.niceValue, -20);
        }

        // Non-kernel process with ppid==2 but PF_KTHREAD cleared must NOT be flagged as kernel thread
        {
            const std::string line =
                "999 (fake-child) S 2 999 999 0 -1 4194304 "
                "0 0 0 0 1 1 0 0 20 0 1 0 777";
            ProcessCollector::ParsedProcStat out;
            QVERIFY(ProcessCollector::parseProcStatLine(line, out));
            QVERIFY(!out.isKernelThread);
        }

        // Malformed inputs
        ProcessCollector::ParsedProcStat bad;
        QVERIFY(!ProcessCollector::parseProcStatLine("", bad));
        QVERIFY(!ProcessCollector::parseProcStatLine("123 no-parens S 1", bad));
        QVERIFY(!ProcessCollector::parseProcStatLine("123 )reversed( S 1", bad));
        QVERIFY(!ProcessCollector::parseProcStatLine("123 (truncated) S 1 2 3", bad));
    }

    void parseTotalCpuTicksNoKvmDoubleCount() {
        // Fields: user(100) nice(20) sys(30) idle(400) iowait(5) irq(6) softirq(7) steal(8)
        //         guest(50000) guest_nice(90000)
        // Expected sum: 100 + 20 + 30 + 400 + 5 + 6 + 7 + 8 = 576 (guest & guest_nice excluded)
        const std::string line = "cpu  100 20 30 400 5 6 7 8 50000 90000";
        QCOMPARE(ProcessCollector::parseTotalCpuTicksLine(line), 576ULL);

        // Minimal 4-field line
        QCOMPARE(ProcessCollector::parseTotalCpuTicksLine("cpu  10 20 30 40"), 100ULL);

        // Non-aggregate lines rejected
        QCOMPARE(ProcessCollector::parseTotalCpuTicksLine("cpu0 10 20 30 40 5 6 7 8"), 0ULL);
        QCOMPARE(ProcessCollector::parseTotalCpuTicksLine("intr 1 2 3 4"), 0ULL);
        QCOMPARE(ProcessCollector::parseTotalCpuTicksLine(""), 0ULL);
    }

    void parseStatmPrivateBytesAndUnderflowGuard() {
        constexpr std::uint64_t kPage = 4096ULL;

        // Normal: rss > shared
        {
            ProcessCollector::ParsedStatm out;
            QVERIFY(ProcessCollector::parseStatmLine("1000 300 120 10 0 50 0", kPage, out));
            QCOMPARE(out.rssBytes, 300ULL * kPage);
            QCOMPARE(out.sharedBytes, 120ULL * kPage);
            QCOMPARE(out.privateBytes, 180ULL * kPage);
        }

        // Equal: rss == shared -> private == 0
        {
            ProcessCollector::ParsedStatm out;
            QVERIFY(ProcessCollector::parseStatmLine("500 200 200 0 0 0 0", kPage, out));
            QCOMPARE(out.privateBytes, 0ULL);
        }

        // Underflow protection: shared > rss -> private == 0 (no unsigned wraparound)
        {
            ProcessCollector::ParsedStatm out;
            QVERIFY(ProcessCollector::parseStatmLine("500 100 250 0 0 0 0", kPage, out));
            QCOMPARE(out.rssBytes, 100ULL * kPage);
            QCOMPARE(out.sharedBytes, 250ULL * kPage);
            QCOMPARE(out.privateBytes, 0ULL);
        }

        // Malformed
        {
            ProcessCollector::ParsedStatm out;
            QVERIFY(!ProcessCollector::parseStatmLine("", kPage, out));
            QVERIFY(!ProcessCollector::parseStatmLine("100 200", kPage, out));
        }
    }

    void drmFdinfoIntelXeCycles() {
        const std::string tick1 =
            "drm-driver:\txe\n"
            "drm-client-id:\t7\n"
            "drm-pdev:\t0000:00:02.0\n"
            "drm-cycles-rcs:\t1000\n"
            "drm-total-cycles-rcs:\t10000\n"
            "drm-resident-vram0:\t64 MiB\n";
        const std::string tick2 =
            "drm-driver:\txe\n"
            "drm-client-id:\t7\n"
            "drm-pdev:\t0000:00:02.0\n"
            "drm-cycles-rcs:\t1400\n"
            "drm-total-cycles-rcs:\t11000\n"
            "drm-resident-vram0:\t64 MiB\n";

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next1;
        const auto s1 = ProcessCollector::parseDrmFdinfo(tick1);
        QVERIFY(s1.hasMetrics);
        const auto r1 = ProcessCollector::evaluateProcessDrmFdinfos({s1}, 1.0, prev, next1);
        QVERIFY(r1.hasGpuMetrics);
        QCOMPARE(r1.gpuMemBytes, 64ULL * 1024ULL * 1024ULL);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> next2;
        const auto s2 = ProcessCollector::parseDrmFdinfo(tick2);
        const auto r2 = ProcessCollector::evaluateProcessDrmFdinfos({s2}, 1.0, next1, next2);
        QVERIFY(r2.hasGpuMetrics);
        // dCycles = 400, dTotalCycles = 1000 -> 40.0%
        QVERIFY(qAbs(r2.gpuPercent - 40.0) < 0.01);
    }

    void drmFdinfoHybridGpuSameClientIdNoCollision() {
        // Two different GPUs (different drm-pdev) sharing drm-client-id: 12
        const std::string igpuTick1 =
            "drm-driver:\ti915\n"
            "drm-client-id:\t12\n"
            "drm-pdev:\t0000:00:02.0\n"
            "drm-engine-render:\t100000000 ns\n";
        const std::string dgpuTick1 =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t12\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-engine-gfx:\t200000000 ns\n"
            "drm-resident-vram:\t128 MiB\n";

        const std::string igpuTick2 =
            "drm-driver:\ti915\n"
            "drm-client-id:\t12\n"
            "drm-pdev:\t0000:00:02.0\n"
            "drm-engine-render:\t200000000 ns\n"; // +100ms -> 10%
        const std::string dgpuTick2 =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t12\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-engine-gfx:\t500000000 ns\n" // +300ms -> 30%
            "drm-resident-vram:\t128 MiB\n";

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next1;
        (void)ProcessCollector::evaluateProcessDrmFdinfos(
            {ProcessCollector::parseDrmFdinfo(igpuTick1),
             ProcessCollector::parseDrmFdinfo(dgpuTick1)},
            1.0, prev, next1);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> next2;
        const auto r2 = ProcessCollector::evaluateProcessDrmFdinfos(
            {ProcessCollector::parseDrmFdinfo(igpuTick2),
             ProcessCollector::parseDrmFdinfo(dgpuTick2)},
            1.0, next1, next2);

        QVERIFY(r2.hasGpuMetrics);
        QCOMPARE(r2.gpuMemBytes, 128ULL * 1024ULL * 1024ULL);
        // Combined 10% + 30% = 40.0% (second GPU must NOT be dropped as duplicate)
        QVERIFY(qAbs(r2.gpuPercent - 40.0) < 0.01);
    }

    void drmFdinfoMultiFdCloseKeepsRemainingDelta() {
        // Tick 1: client 1 has 5s accumulated ns, client 2 has 1s accumulated ns
        const std::string c1Tick1 =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t1\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-engine-gfx:\t5000000000 ns\n";
        const std::string c2Tick1 =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t2\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-engine-gfx:\t1000000000 ns\n";

        // Tick 2: client 1 closes; client 2 advances by +250ms (25%)
        // Summed raw total dropped from 6.0s -> 1.25s, so naive total delta would be 0.0%!
        const std::string c2Tick2 =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t2\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-engine-gfx:\t1250000000 ns\n";

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next1;
        (void)ProcessCollector::evaluateProcessDrmFdinfos(
            {ProcessCollector::parseDrmFdinfo(c1Tick1),
             ProcessCollector::parseDrmFdinfo(c2Tick1)},
            1.0, prev, next1);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> next2;
        const auto r2 = ProcessCollector::evaluateProcessDrmFdinfos(
            {ProcessCollector::parseDrmFdinfo(c2Tick2)},
            1.0, next1, next2);

        QVERIFY(r2.hasGpuMetrics);
        QVERIFY(qAbs(r2.gpuPercent - 25.0) < 0.01);
        // Closed client 1 must be evicted from next2
        QCOMPARE(next2.size(), std::size_t{1});
    }

    void drmFdinfoNvidiaNoFalsePositiveZeroPercent() {
        const std::string nvidiaFdinfo =
            "pos:\t0\n"
            "flags:\t02000002\n"
            "mnt_id:\t24\n"
            "ino:\t12345\n"
            "drm-driver:\tnvidia-drm\n";

        const auto sample = ProcessCollector::parseDrmFdinfo(nvidiaFdinfo);
        QVERIFY(!sample.hasMetrics);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next;
        const auto res = ProcessCollector::evaluateProcessDrmFdinfos({sample}, 1.0, prev, next);
        QVERIFY(!res.hasGpuMetrics);
        QVERIFY(next.empty());
    }

    void drmFdinfoNoDoubleCountResidentAndLegacyMemory() {
        // Linux 6.4+ amdgpu emits both legacy drm-memory-* and drm-resident-* for the same pool
        const std::string amdFdinfo =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t5\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-memory-vram:\t512 MiB\n"
            "drm-resident-vram:\t512 MiB\n";

        const auto sample = ProcessCollector::parseDrmFdinfo(amdFdinfo);
        QVERIFY(sample.hasMetrics);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next;
        const auto res = ProcessCollector::evaluateProcessDrmFdinfos({sample}, 1.0, prev, next);
        QVERIFY(res.hasGpuMetrics);
        QCOMPARE(res.gpuMemBytes, 512ULL * 1024ULL * 1024ULL);
    }

    void drmFdinfoIntelI915System0AndHybridSum() {
        // Intel i915 emits numbered region names like drm-resident-system0 / drm-memory-system0
        const std::string i915Fdinfo =
            "drm-driver:\ti915\n"
            "drm-client-id:\t9\n"
            "drm-pdev:\t0000:00:02.0\n"
            "drm-memory-system0:\t128 MiB\n"
            "drm-resident-system0:\t128 MiB\n";

        const auto igpuSample = ProcessCollector::parseDrmFdinfo(i915Fdinfo);
        QVERIFY(igpuSample.hasMetrics);

        std::unordered_map<std::string, ProcessCollector::DrmClientState> prev;
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next1;
        const auto r1 = ProcessCollector::evaluateProcessDrmFdinfos({igpuSample}, 1.0, prev, next1);
        QVERIFY(r1.hasGpuMetrics);
        QCOMPARE(r1.gpuMemBytes, 128ULL * 1024ULL * 1024ULL);

        // Hybrid process holding both dGPU VRAM (256 MiB) and iGPU system0 (128 MiB) -> 384 MiB
        const std::string dgpuFdinfo =
            "drm-driver:\tamdgpu\n"
            "drm-client-id:\t3\n"
            "drm-pdev:\t0000:01:00.0\n"
            "drm-resident-vram:\t256 MiB\n";
        const auto dgpuSample = ProcessCollector::parseDrmFdinfo(dgpuFdinfo);
        std::unordered_map<std::string, ProcessCollector::DrmClientState> next2;
        const auto r2 = ProcessCollector::evaluateProcessDrmFdinfos(
            {igpuSample, dgpuSample}, 1.0, prev, next2);
        QVERIFY(r2.hasGpuMetrics);
        QCOMPARE(r2.gpuMemBytes, (128ULL + 256ULL) * 1024ULL * 1024ULL);
    }

    void procMapsDeduplicateAndFilterSharedObjects() {
        const std::string maps =
            "555555554000-555555556000 r-xp 00000000 08:02 100  /usr/bin/sightproc\n"
            "555555558000-555555579000 rw-p 00000000 00:00 0    [heap]\n"
            "7f0000100000-7f0000110000 r--p 00000000 08:02 200  /usr/lib/libQt6Widgets.so.6.10.0\n"
            "7f0000110000-7f0000150000 r-xp 00010000 08:02 200  /usr/lib/libQt6Widgets.so.6.10.0\n"
            "7f0000150000-7f0000160000 r--p 00050000 08:02 200  /usr/lib/libQt6Widgets.so.6.10.0\n"
            "7f0000160000-7f0000164000 rw-p 00060000 08:02 200  /usr/lib/libQt6Widgets.so.6.10.0\n"
            "7f0000200000-7f0000208000 rw-p 00000000 00:00 0\n"
            "7ffffffde000-7ffffffff000 rw-p 00000000 00:00 0    [stack]\n";

        const auto libs = parseProcMapsLibraries(maps);
        QCOMPARE(libs.size(), 1);
        QCOMPARE(libs[0].name, QStringLiteral("libQt6Widgets.so.6.10.0"));
        QCOMPARE(libs[0].path, QStringLiteral("/usr/lib/libQt6Widgets.so.6.10.0"));
        QCOMPARE(libs[0].segmentCount, 4);
        // 0x10000 + 0x40000 + 0x10000 + 0x4000 = 0x64000 = 409600 bytes
        QCOMPARE(libs[0].mappedBytes, std::uint64_t{0x64000});
        QVERIFY(!libs[0].isDeleted);
    }

    void procMapsDeletedLibraryDetection() {
        const std::string maps =
            "7f1000000000-7f1000010000 r-xp 00000000 08:02 301  /usr/lib/libfoo.so.1 (deleted)\n"
            "7f1000010000-7f1000012000 rw-p 00010000 08:02 301  /usr/lib/libfoo.so.1 (deleted)\n"
            "7f1000020000-7f1000024000 r-xp 00000000 08:02 302  /usr/lib/libbar.so (deleted)\n"
            "7f1000030000-7f1000032000 r-xp 00000000 08:02 303  /usr/lib/libok.so.2\n";

        const auto libs = parseProcMapsLibraries(maps);
        QCOMPARE(libs.size(), 3);

        bool foundFoo = false;
        bool foundBar = false;
        bool foundOk = false;
        for (const auto& lib : libs) {
            if (lib.path == QStringLiteral("/usr/lib/libfoo.so.1")) {
                foundFoo = true;
                QVERIFY(lib.isDeleted);
                QCOMPARE(lib.name, QStringLiteral("libfoo.so.1"));
                QCOMPARE(lib.segmentCount, 2);
                QCOMPARE(lib.mappedBytes, std::uint64_t{0x12000});
            } else if (lib.path == QStringLiteral("/usr/lib/libbar.so")) {
                foundBar = true;
                QVERIFY(lib.isDeleted);
                QCOMPARE(lib.name, QStringLiteral("libbar.so"));
                QCOMPARE(lib.segmentCount, 1);
                QCOMPARE(lib.mappedBytes, std::uint64_t{0x4000});
            } else if (lib.path == QStringLiteral("/usr/lib/libok.so.2")) {
                foundOk = true;
                QVERIFY(!lib.isDeleted);
            }
        }
        QVERIFY(foundFoo);
        QVERIFY(foundBar);
        QVERIFY(foundOk);
    }

    void procMapsExcludeMemfdAndPseudoDevInode() {
        const std::string maps =
            "7f2000000000-7f2000010000 r-xp 00000000 00:01 1234 /memfd:foo.so (deleted)\n"
            "7f2000020000-7f2000030000 r-xp 00000000 00:00 5678 /usr/lib/libzero-dev.so.1\n"
            "7f2000040000-7f2000050000 r-xp 00000000 08:02 0    /usr/lib/libzero-inode.so.1\n"
            "7f2000060000-7f2000070000 r-xp 00000000 08:02 401  /usr/lib/libreal.so.1\n";

        const auto libs = parseProcMapsLibraries(maps);
        QCOMPARE(libs.size(), 1);
        QCOMPARE(libs[0].name, QStringLiteral("libreal.so.1"));
        QCOMPARE(libs[0].path, QStringLiteral("/usr/lib/libreal.so.1"));
        QVERIFY(!libs[0].isDeleted);
    }

    void procMapsStrictSharedObjectFilter() {
        const std::string maps =
            "7f3000000000-7f3000010000 r--p 00000000 08:02 501 /var/cache/libx.so.cache\n"
            "7f3000010000-7f3000020000 r--p 00000000 08:02 502 /usr/lib/libx.so.bak\n"
            "7f3000020000-7f3000030000 r--p 00000000 08:02 503 /usr/lib/debug/libx.so.debug\n"
            "7f3000030000-7f3000040000 r--p 00000000 08:02 504 /usr/lib/libx.so.1.bak\n"
            "7f3000040000-7f3000050000 r-xp 00000000 08:02 505 /usr/lib/libfoo.so\n"
            "7f3000050000-7f3000060000 r-xp 00000000 08:02 506 /usr/lib/libfoo.so.1.2.3\n";

        const auto libs = parseProcMapsLibraries(maps);
        QCOMPARE(libs.size(), 2);
        QCOMPARE(libs[0].name, QStringLiteral("libfoo.so"));
        QCOMPARE(libs[1].name, QStringLiteral("libfoo.so.1.2.3"));
    }

    void procMapsDeletedDeduplicateByInode() {
        // Same path, two different inodes for deleted .so mappings must stay separate;
        // multiple segments of the same deleted inode still merge.
        const std::string maps =
            "7f4000000000-7f4000010000 r-xp 00000000 08:02 601 /usr/lib/libdup.so.1 (deleted)\n"
            "7f4000010000-7f4000014000 rw-p 00010000 08:02 601 /usr/lib/libdup.so.1 (deleted)\n"
            "7f4000020000-7f4000028000 r-xp 00000000 08:02 602 /usr/lib/libdup.so.1 (deleted)\n";

        const auto libs = parseProcMapsLibraries(maps);
        QCOMPARE(libs.size(), 2);
        QVERIFY(libs[0].isDeleted);
        QVERIFY(libs[1].isDeleted);
        QCOMPARE(libs[0].path, QStringLiteral("/usr/lib/libdup.so.1"));
        QCOMPARE(libs[1].path, QStringLiteral("/usr/lib/libdup.so.1"));
        const bool matchA = (libs[0].segmentCount == 2 && libs[0].mappedBytes == 0x14000ULL &&
                             libs[1].segmentCount == 1 && libs[1].mappedBytes == 0x8000ULL);
        const bool matchB = (libs[1].segmentCount == 2 && libs[1].mappedBytes == 0x14000ULL &&
                             libs[0].segmentCount == 1 && libs[0].mappedBytes == 0x8000ULL);
        QVERIFY(matchA || matchB);
    }

    void procMapsTruncatedDropsPartialLine() {
        const std::string line1 =
            "7f5000000000-7f5000010000 r-xp 00000000 08:02 701 /usr/lib/libgood.so.1\n";
        // Second line will be cut right after "/usr/lib/libcut.so" — which would look
        // like a valid non-deleted .so mapping if the incomplete tail weren't discarded!
        const std::string line2 =
            "7f5000020000-7f5000030000 r-xp 00000000 08:02 702 /usr/lib/libcut.so.1 (deleted)\n";
        const std::string full = line1 + line2;

        // Cut in the middle of line2 right after "libcut.so"
        const std::size_t cutAt = full.find("libcut.so") + std::string("libcut.so").size();
        const ProcMapsResult truncRes = parseProcMapsBuffer(full, cutAt);
        QCOMPARE(truncRes.error, ProcMapsError::None);
        QVERIFY(truncRes.truncated);
        QCOMPARE(truncRes.libraries.size(), 1);
        QCOMPARE(truncRes.libraries[0].name, QStringLiteral("libgood.so.1"));

        // Full buffer within limit must NOT set truncated and must parse both libraries
        const ProcMapsResult fullRes = parseProcMapsBuffer(full, full.size());
        QCOMPARE(fullRes.error, ProcMapsError::None);
        QVERIFY(!fullRes.truncated);
        QCOMPARE(fullRes.libraries.size(), 2);
    }
};

QTEST_APPLESS_MAIN(TestProcParsers)
#include "tst_proc_parsers.moc"
