#include "core/FormatUtils.h"
#include "core/Lang.h"
#include "core/RingBuffer.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <cstdint>
#include <limits>

using namespace sysmon;

class TestRingBufferFormat : public QObject {
    Q_OBJECT

private slots:
    void ringBufferEmptyAndFallback() {
        RingBuffer<double, 4> rb;
        QCOMPARE(rb.capacity(), std::size_t{4});
        QCOMPARE(rb.size(), std::size_t{0});
        QVERIFY(rb.empty());
        QCOMPARE(rb.latest(-1.0), -1.0);
        QCOMPARE(rb.maxValue(-2.0), -2.0);
    }

    void ringBufferWraparoundAndClear() {
        RingBuffer<int, 3> rb;
        rb.push(10);
        rb.push(30);
        QCOMPARE(rb.size(), std::size_t{2});
        QVERIFY(!rb.empty());
        QCOMPARE(rb[0], 10);
        QCOMPARE(rb[1], 30);
        QCOMPARE(rb.latest(), 30);
        QCOMPARE(rb.maxValue(), 30);

        rb.push(20);
        QCOMPARE(rb.size(), std::size_t{3});
        QCOMPARE(rb[0], 10);
        QCOMPARE(rb[1], 30);
        QCOMPARE(rb[2], 20);
        QCOMPARE(rb.latest(), 20);
        QCOMPARE(rb.maxValue(), 30);

        // Overwrite oldest (10), then (30)
        rb.push(5);
        QCOMPARE(rb.size(), std::size_t{3});
        QCOMPARE(rb[0], 30);
        QCOMPARE(rb[1], 20);
        QCOMPARE(rb[2], 5);
        QCOMPARE(rb.latest(), 5);
        QCOMPARE(rb.maxValue(), 30);

        rb.push(7);
        QCOMPARE(rb.size(), std::size_t{3});
        QCOMPARE(rb[0], 20);
        QCOMPARE(rb[1], 5);
        QCOMPARE(rb[2], 7);
        QCOMPARE(rb.latest(), 7);
        QCOMPARE(rb.maxValue(), 20);

        rb.clear();
        QVERIFY(rb.empty());
        QCOMPARE(rb.size(), std::size_t{0});
        QCOMPARE(rb.latest(99), 99);
        QCOMPARE(rb.maxValue(88), 88);
    }

    void ringBufferCapacityOne() {
        RingBuffer<int, 1> rb;
        rb.push(42);
        QCOMPARE(rb.size(), std::size_t{1});
        QCOMPARE(rb[0], 42);
        QCOMPARE(rb.latest(), 42);
        rb.push(77);
        QCOMPARE(rb.size(), std::size_t{1});
        QCOMPARE(rb[0], 77);
        QCOMPARE(rb.latest(), 77);
        QCOMPARE(rb.maxValue(), 77);
    }

    void formatBytesBoundaries() {
        QCOMPARE(fmt::formatBytes(0ULL), QStringLiteral("0 B"));
        QCOMPARE(fmt::formatBytes(1023ULL), QStringLiteral("1023 B"));
        QCOMPARE(fmt::formatBytes(1024ULL), QStringLiteral("1.00 KiB"));
        QCOMPARE(fmt::formatBytes(1024ULL * 150ULL), QStringLiteral("150.0 KiB"));
        QCOMPARE(fmt::formatBytes(1024ULL * 1024ULL), QStringLiteral("1.00 MiB"));
        QCOMPARE(fmt::formatBytes(1024ULL * 1024ULL * 1024ULL), QStringLiteral("1.00 GiB"));
        QCOMPARE(fmt::formatBytes(1024ULL * 1024ULL * 1024ULL * 1024ULL), QStringLiteral("1.00 TiB"));
        // Stays in TiB without unit index overflow
        const QString huge = fmt::formatBytes(1024ULL * 1024ULL * 1024ULL * 1024ULL * 2048ULL);
        QVERIFY(huge.endsWith(QStringLiteral(" TiB")));
    }

    void formatRateInvalidAndValid() {
        const double nanVal = std::numeric_limits<double>::quiet_NaN();
        const double infVal = std::numeric_limits<double>::infinity();
        QCOMPARE(fmt::formatRate(-5.0), QStringLiteral("0 B/s"));
        QCOMPARE(fmt::formatRate(nanVal), QStringLiteral("0 B/s"));
        QCOMPARE(fmt::formatRate(infVal), QStringLiteral("0 B/s"));
        QCOMPARE(fmt::formatRate(-infVal), QStringLiteral("0 B/s"));
        QCOMPARE(fmt::formatRate(0.0), QStringLiteral("0 B/s"));
        QCOMPARE(fmt::formatRate(512.0), QStringLiteral("512 B/s"));
        QCOMPARE(fmt::formatRate(1024.0), QStringLiteral("1.00 KiB/s"));
        QCOMPARE(fmt::formatRate(1024.0 * 1024.0 * 150.0), QStringLiteral("150.0 MiB/s"));
    }

    void formatOtherMetricsAndInvalidInputs() {
        const double nanVal = std::numeric_limits<double>::quiet_NaN();
        const double infVal = std::numeric_limits<double>::infinity();

        QCOMPARE(fmt::formatFrequencyMHz(0.0), QStringLiteral("—"));
        QCOMPARE(fmt::formatFrequencyMHz(-100.0), QStringLiteral("—"));
        QCOMPARE(fmt::formatFrequencyMHz(nanVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatFrequencyMHz(infVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatFrequencyMHz(850.0), QStringLiteral("850 MHz"));
        QCOMPARE(fmt::formatFrequencyMHz(3450.0), QStringLiteral("3.45 GHz"));

        QCOMPARE(fmt::formatTemp(-50.1), QStringLiteral("—"));
        QCOMPARE(fmt::formatTemp(nanVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatTemp(infVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatTemp(-50.0), QStringLiteral("-50.0 °C"));
        QCOMPARE(fmt::formatTemp(65.4), QStringLiteral("65.4 °C"));

        QCOMPARE(fmt::formatPercent(-0.1), QStringLiteral("—"));
        QCOMPARE(fmt::formatPercent(nanVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatPercent(infVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatPercent(42.56), QStringLiteral("42.6%"));
        QCOMPARE(fmt::formatPercent(42.56, 2), QStringLiteral("42.56%"));

        setCurrentLanguage(Language::English);
        QCOMPARE(fmt::formatUptime(-1.0), QStringLiteral("—"));
        QCOMPARE(fmt::formatUptime(nanVal), QStringLiteral("—"));
        QCOMPARE(fmt::formatUptime(3661.0), QStringLiteral("01:01:01"));
        QCOMPARE(fmt::formatUptime(90061.0), QStringLiteral("1 d 01:01:01"));
        setCurrentLanguage(Language::Turkish);
        QCOMPARE(fmt::formatUptime(90061.0), QStringLiteral("1 gün 01:01:01"));
        setCurrentLanguage(Language::English);
    }

    void sysfsTrimAndReadHelpers() {
        QCOMPARE(sysfs::trim(""), std::string(""));
        QCOMPARE(sysfs::trim("   \t\r\n  "), std::string(""));
        QCOMPARE(sysfs::trim("  hello world \t\n"), std::string("hello world"));
        QCOMPARE(sysfs::trim("no_spaces"), std::string("no_spaces"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeFile = [&](const QString& name, const QByteArray& content, std::filesystem::path& outPath) {
            const QString fullPath = dir.filePath(name);
            QFile f(fullPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(content);
            f.close();
            outPath = std::filesystem::path(fullPath.toStdString());
        };

        std::filesystem::path okU64;
        std::filesystem::path okI64;
        std::filesystem::path badNum;
        std::filesystem::path emptyFile;
        writeFile(QStringLiteral("u64"), "  123456789 \nignored second line\n", okU64);
        writeFile(QStringLiteral("i64"), "\t-42000\r\n", okI64);
        writeFile(QStringLiteral("bad"), "123abc\n", badNum);
        writeFile(QStringLiteral("empty"), "   \n", emptyFile);

        QCOMPARE(sysfs::readFirstLine(okU64).value_or(""), std::string("123456789"));
        QCOMPARE(sysfs::readUint64(okU64).value_or(0ULL), 123456789ULL);
        QCOMPARE(sysfs::readInt64(okI64).value_or(0LL), -42000LL);
        QVERIFY(!sysfs::readUint64(okI64).has_value());
        QVERIFY(!sysfs::readUint64(badNum).has_value());
        QVERIFY(!sysfs::readInt64(badNum).has_value());
        QVERIFY(!sysfs::readUint64(emptyFile).has_value());
        QVERIFY(!sysfs::readFirstLine(dir.filePath(QStringLiteral("missing")).toStdString()).has_value());
    }
};

QTEST_APPLESS_MAIN(TestRingBufferFormat)
#include "tst_ring_buffer_format.moc"
