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
};

QTEST_APPLESS_MAIN(TestProcParsers)
#include "tst_proc_parsers.moc"
