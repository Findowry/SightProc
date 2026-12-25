#include "core/DesktopEntryIndex.h"
#include "core/ProcMapsParser.h"
#include "core/ProcessCollector.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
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

    void systemdScopeUnescapeUtf8AndMalformed() {
        // Basic ASCII hex escape
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("firefox\\x2dnightly")),
                 QStringLiteral("firefox-nightly"));

        // Multi-byte UTF-8 escape: "örnek-uygulama" (\xc3\xb6 = 'ö') and "ışık" (\xc4\xb1\xc5\x9f\xc4\xb1k)
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(
                     QStringLiteral("\\xc3\\xb6rnek\\x2duygulama")),
                 QString::fromUtf8("örnek-uygulama"));
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(
                     QStringLiteral("\\xc4\\xb1\\xc5\\x9f\\xc4\\xb1k")),
                 QString::fromUtf8("ışık"));

        // Truncated and invalid escape sequences must not crash or read out of bounds
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("")), QStringLiteral(""));
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("foo\\x")),
                 QStringLiteral("foo\\x"));
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("foo\\x2")),
                 QStringLiteral("foo\\x2"));
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("foo\\xZZbar")),
                 QStringLiteral("foo\\xZZbar"));
        QCOMPARE(ProcessCollector::unescapeSystemdAppId(QStringLiteral("foo\\x2Z")),
                 QStringLiteral("foo\\x2Z"));

        // NUL byte (\x00) must never inject an embedded NUL character
        const QString noNul =
            ProcessCollector::unescapeSystemdAppId(QStringLiteral("foo\\x00bar"));
        QCOMPARE(noNul, QStringLiteral("foobar"));
        QVERIFY(!noNul.contains(QChar(0)));
    }

    void systemdScopeExtractEscapedAndUnescapedHyphenated() {
        // Escaped \x2d across .scope, @<random>.service, and .slice
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-firefox\\x2dnightly-98765.scope")),
                 QStringLiteral("firefox-nightly"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-gnome-firefox\\x2desr-12345.scope")),
                 QStringLiteral("firefox-esr"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-KDE-org.kde.dolphin-3a4b5c6d7e8f.scope")),
                 QStringLiteral("org.kde.dolphin"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-org.kde.kate-f47ac10b-58cc-4372-a567-0e02b2c3d479.scope")),
                 QStringLiteral("org.kde.kate"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-flatpak-com.spotify.Client-4242.scope")),
                 QStringLiteral("com.spotify.Client"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("flatpak-org.mozilla.firefox-4242.scope")),
                 QStringLiteral("org.mozilla.firefox"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-brave\\x2dbrowser@12345.service")),
                 QStringLiteral("brave-browser"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-gnome-org.gnome.Nautilus@autostart.service")),
                 QStringLiteral("org.gnome.Nautilus"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-google\\x2dchrome.slice")),
                 QStringLiteral("google-chrome"));

        // UTF-8 escaped AppID in scope
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-\\xc3\\xb6rnek\\x2duygulama-42.scope")),
                 QString::fromUtf8("örnek-uygulama"));

        // Unescaped hyphenated AppIDs must NOT have their leading word swallowed as <launcher>-
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-firefox-esr-12345.scope")),
                 QStringLiteral("firefox-esr"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-firefox-esr.scope")),
                 QStringLiteral("firefox-esr"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-visual-studio-code@12345.service")),
                 QStringLiteral("visual-studio-code"));
        QCOMPARE(ProcessCollector::extractScopeAppId(
                     QStringLiteral("app-my-cool-app.slice")),
                 QStringLiteral("my-cool-app"));
    }

    void buildApplicationsPipelineMatchingRejectionDeletedAndSlices() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(tempDir.path() + QLatin1Char('/') + fileName);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        writeDesktop(QStringLiteral("firefox-nightly.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Firefox Nightly\n"
                     "Icon=firefox-nightly\n"
                     "Exec=/usr/bin/firefox-nightly %u\n");

        writeDesktop(QStringLiteral("firefox-esr.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Firefox ESR\n"
                     "Icon=firefox-esr\n"
                     "Exec=/usr/bin/firefox-esr %u\n");

        writeDesktop(QStringLiteral("kate.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Kate\n"
                     "Icon=kate\n"
                     "Exec=/usr/bin/kate %U\n");

        writeDesktop(QStringLiteral("hidden-helper.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Hidden Helper\n"
                     "Icon=utilities-system-monitor\n"
                     "Exec=/usr/bin/kate\n"
                     "NoDisplay=true\n");

        DesktopEntryIndex index;
        index.loadFromDirectories({tempDir.path()});
        QVERIFY(index.isLoaded());

        constexpr std::uint32_t kUid = 1000;
        auto makeProc = [&](int pid,
                            int ppid,
                            const QString& name,
                            const QString& exePath,
                            const QString& cgroupPath) {
            ProcessInfo p;
            p.pid = pid;
            p.ppid = ppid;
            p.uid = kUid;
            p.name = name;
            p.exePath = exePath;
            p.cgroupPath = cgroupPath;
            p.startTimeTicks = static_cast<std::uint64_t>(pid) * 100ULL;
            return p;
        };

        QVector<ProcessInfo> procs;

        // 1. Escaped \x2d scope -> Stage 1 Matched (firefox-nightly)
        procs.push_back(makeProc(
            100, 1, QStringLiteral("firefox-bin"), QStringLiteral("/opt/ff/firefox-bin"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-gnome-firefox\\x2dnightly-54321.scope")));

        // 2. Unescaped hyphenated scope -> Stage 1 Matched (firefox-esr)
        procs.push_back(makeProc(
            101, 1, QStringLiteral("esr-bin"), QStringLiteral("/opt/ff/esr-bin"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-firefox-esr-99999.scope")));

        // 3. Rejected (NoDisplay=true) must NOT leak to Stage 2 even though exePath is /usr/bin/kate
        //    and must NOT inherit parent app in Stage 3 (ppid = 100)
        procs.push_back(makeProc(
            102, 100, QStringLiteral("kate"), QStringLiteral("/usr/bin/kate"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-hidden\\x2dhelper-12345.scope")));

        // 4. Rejected (isSessionHelperUnit: plasma-krunner) must NOT leak to Stage 2 or Stage 3
        procs.push_back(makeProc(
            103, 100, QStringLiteral("kate"), QStringLiteral("/usr/bin/kate"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "plasma-krunner.service")));

        // 5. NotMatched in Stage 1 (unknown scope under app.slice) MUST fall through to Stage 2
        //    and match kate.desktop even when exePath has trailing " (deleted)"!
        procs.push_back(makeProc(
            104, 1, QStringLiteral("kate-upgraded"), QStringLiteral("/usr/bin/kate (deleted)"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "custom-unregistered.service")));

        // 6. Normal child of PID 104 (in app.slice, unmatched exe) -> Stage 3 inherits Kate
        procs.push_back(makeProc(
            105, 104, QStringLiteral("kio-worker"), QStringLiteral("/usr/libexec/kio-worker"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "custom-unregistered.service")));

        // 7. Child of PID 100 in /session.slice/ -> Stage 3 MUST exclude it
        procs.push_back(makeProc(
            106, 100, QStringLiteral("session-agent"), QStringLiteral("/usr/libexec/session-agent"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/session.slice/"
                           "helper.service")));

        // 8. Child of PID 100 in /background.slice/ -> Stage 3 MUST exclude it
        procs.push_back(makeProc(
            107, 100, QStringLiteral("bg-indexer"), QStringLiteral("/usr/libexec/bg-indexer"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/background.slice/"
                           "indexer.service")));

        const QVector<ApplicationInfo> apps =
            ProcessCollector::buildApplicationsWithIndex(procs, index, kUid);

        auto findAppByDesktopId = [&](const QString& desktopId) -> const ApplicationInfo* {
            for (const ApplicationInfo& app : apps) {
                if (app.desktopId == desktopId) {
                    return &app;
                }
            }
            return nullptr;
        };

        QCOMPARE(apps.size(), 3);

        const ApplicationInfo* ffNightly = findAppByDesktopId(QStringLiteral("firefox-nightly"));
        QVERIFY(ffNightly != nullptr);
        QCOMPARE(ffNightly->pids, QVector<int>({100}));

        const ApplicationInfo* ffEsr = findAppByDesktopId(QStringLiteral("firefox-esr"));
        QVERIFY(ffEsr != nullptr);
        QCOMPARE(ffEsr->pids, QVector<int>({101}));

        const ApplicationInfo* kate = findAppByDesktopId(QStringLiteral("kate"));
        QVERIFY(kate != nullptr);
        QCOMPARE(kate->pids, QVector<int>({104, 105}));

        // Rejected (102, 103) and excluded slices (106, 107) must not appear in ANY application
        for (const ApplicationInfo& app : apps) {
            QVERIFY(!app.pids.contains(102));
            QVERIFY(!app.pids.contains(103));
            QVERIFY(!app.pids.contains(106));
            QVERIFY(!app.pids.contains(107));
        }
    }

    void autostartServiceSuppressesScopeFallbackButAllowsValidMatches() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(tempDir.path() + QLatin1Char('/') + fileName);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        writeDesktop(QStringLiteral("steam.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Steam\n"
                     "Icon=steam\n"
                     "Exec=/usr/bin/steam %U\n");

        writeDesktop(QStringLiteral("easyeffects.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Easy Effects\n"
                     "Icon=com.github.wwmm.easyeffects\n"
                     "Exec=/usr/bin/easyeffects\n");

        DesktopEntryIndex index;
        index.loadFromDirectories({tempDir.path()});

        constexpr std::uint32_t kUid = 1000;
        auto makeProc = [&](int pid,
                            int ppid,
                            const QString& name,
                            const QString& exePath,
                            const QString& cgroupPath) {
            ProcessInfo p;
            p.pid = pid;
            p.ppid = ppid;
            p.uid = kUid;
            p.name = name;
            p.exePath = exePath;
            p.cgroupPath = cgroupPath;
            p.startTimeTicks = static_cast<std::uint64_t>(pid) * 100ULL;
            return p;
        };

        QVector<ProcessInfo> procs;

        // 1. Autostart service with NO matching .desktop or Exec= -> NO scope:* fallback row
        procs.push_back(makeProc(
            200, 1, QStringLiteral("orphan-applet"), QStringLiteral("/usr/bin/orphan-applet"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-orphan\\x2dapplet@autostart.service")));

        // 2. Autostart wrapper with unmatched desktopId, whose shell wrapper has no desktop match,
        //    but launches real /usr/bin/steam -> Steam matches via Stage 2; wrapper must NOT create scope:steam-silent
        procs.push_back(makeProc(
            201, 1, QStringLiteral("sh"), QStringLiteral("/usr/bin/sh"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-steam\\x2dsilent@autostart.service")));
        procs.push_back(makeProc(
            202, 201, QStringLiteral("steam"), QStringLiteral("/usr/bin/steam"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-steam\\x2dsilent@autostart.service")));

        // 3. Autostart service with valid .desktop match -> Stage 1 Matched (Easy Effects)
        procs.push_back(makeProc(
            203, 1, QStringLiteral("easyeffects"), QStringLiteral("/usr/bin/easyeffects"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-easyeffects@autostart.service")));

        // 4. Regular non-autostart app- scope without .desktop -> still keeps scope: fallback
        procs.push_back(makeProc(
            204, 1, QStringLiteral("custombin"), QStringLiteral("/opt/custombin"),
            QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/"
                           "app-standalone\\x2dtool-12345.scope")));

        const QVector<ApplicationInfo> apps =
            ProcessCollector::buildApplicationsWithIndex(procs, index, kUid);

        QCOMPARE(apps.size(), 3);

        bool foundSteam = false;
        bool foundEasyEffects = false;
        bool foundStandaloneScope = false;
        for (const ApplicationInfo& app : apps) {
            QVERIFY(!app.pids.contains(200));
            QVERIFY(!app.pids.contains(201));
            QVERIFY(!app.id.contains(QStringLiteral("orphan-applet")));
            QVERIFY(!app.id.contains(QStringLiteral("steam-silent")));

            if (app.desktopId == QStringLiteral("steam")) {
                foundSteam = true;
                QCOMPARE(app.pids, QVector<int>({202}));
            } else if (app.desktopId == QStringLiteral("easyeffects")) {
                foundEasyEffects = true;
                QCOMPARE(app.pids, QVector<int>({203}));
            } else if (app.id == QStringLiteral("scope:standalone-tool")) {
                foundStandaloneScope = true;
                QCOMPARE(app.pids, QVector<int>({204}));
            }
        }

        QVERIFY(foundSteam);
        QVERIFY(foundEasyEffects);
        QVERIFY(foundStandaloneScope);
    }
};

QTEST_APPLESS_MAIN(TestProcParsers)
#include "tst_proc_parsers.moc"
