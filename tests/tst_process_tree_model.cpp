#include "core/Lang.h"
#include "models/ApplicationTableModel.h"
#include "models/DeviceListModel.h"
#include "models/ProcessFilterProxyModel.h"
#include "models/ProcessTreeModel.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QTest>

using namespace sysmon;

namespace {

ProcessInfo makeProc(int pid,
                     int ppid,
                     const QString& name,
                     std::uint64_t startTicks,
                     std::uint64_t rss,
                     std::uint64_t shared,
                     double cpu = 0.0,
                     std::uint32_t uid = 1000,
                     bool hasGpu = false) {
    ProcessInfo p;
    p.pid = pid;
    p.ppid = ppid;
    p.name = name;
    p.cmdline = name;
    p.user = QStringLiteral("user%1").arg(uid);
    p.uid = uid;
    p.stateChar = 'S';
    p.startTimeTicks = startTicks;
    p.rssBytes = rss;
    p.sharedBytes = shared;
    p.privateBytes = (rss > shared) ? (rss - shared) : 0ULL;
    p.cpuPercent = cpu;
    p.hasGpuMetrics = hasGpu;
    p.gpuPercent = hasGpu ? 25.0 : 0.0;
    return p;
}

ApplicationInfo makeApp(const QString& id,
                        const QString& name,
                        std::uint64_t rss,
                        std::uint64_t shared) {
    ApplicationInfo a;
    a.id = id;
    a.name = name;
    a.pids = {100};
    a.rssBytes = rss;
    a.sharedBytes = shared;
    a.privateBytes = (rss > shared) ? (rss - shared) : 0ULL;
    return a;
}

} // namespace

class TestProcessTreeModel : public QObject {
    Q_OBJECT

private slots:
    void treeIncrementalInsertDeleteReuseReparentAndModeToggle() {
        ProcessTreeModel model;
        QAbstractItemModelTester modelTester(
            &model, QAbstractItemModelTester::FailureReportingMode::Fatal);

        ProcessFilterProxyModel proxy;
        proxy.setSourceProcessModel(&model);
        QAbstractItemModelTester proxyTester(
            &proxy, QAbstractItemModelTester::FailureReportingMode::Fatal);

        // Initial populate (reset expected on empty -> populated)
        QVector<ProcessInfo> snap1 = {
            makeProc(1, 0, QStringLiteral("systemd"), 10, 4096 * 100, 4096 * 20),
            makeProc(10, 1, QStringLiteral("shell"), 20, 4096 * 200, 4096 * 50),
        };
        model.updateProcesses(snap1);
        QCOMPARE(model.rowCount(), 1);
        const QModelIndex idx1 = model.indexForPid(1);
        QVERIFY(idx1.isValid());
        QCOMPARE(model.rowCount(idx1), 1);

        QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removeSpy(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);

        // Multi-level incremental insertion: add child (20) under shell (10) and grandchild (30) under (20), plus sibling (11) under (1)
        QVector<ProcessInfo> snap2 = snap1;
        snap2.push_back(makeProc(11, 1, QStringLiteral("helper"), 25, 4096 * 80, 4096 * 10));
        snap2.push_back(makeProc(20, 10, QStringLiteral("worker"), 30, 4096 * 500, 4096 * 100));
        snap2.push_back(makeProc(30, 20, QStringLiteral("leaf"), 40, 4096 * 300, 4096 * 50));
        model.updateProcesses(snap2);

        QCOMPARE(resetSpy.count(), 0);
        QVERIFY(insertSpy.count() >= 3);
        QCOMPARE(model.rowCount(model.indexForPid(1)), 2);
        QCOMPARE(model.rowCount(model.indexForPid(10)), 1);
        QCOMPARE(model.rowCount(model.indexForPid(20)), 1);
        QVERIFY(model.indexForPid(30).isValid());

        // Subtree removal: kill parent (20) and its grandchild (30), plus sibling (11)
        insertSpy.clear();
        removeSpy.clear();
        resetSpy.clear();
        model.updateProcesses(snap1);
        QCOMPARE(resetSpy.count(), 0);
        QVERIFY(removeSpy.count() >= 2);
        QVERIFY(!model.indexForPid(11).isValid());
        QVERIFY(!model.indexForPid(20).isValid());
        QVERIFY(!model.indexForPid(30).isValid());
        QCOMPARE(model.rowCount(model.indexForPid(10)), 0);

        // PID reuse: PID 10 keeps same PID but gets new startTimeTicks & name
        QVector<ProcessInfo> snapReuse = {
            makeProc(1, 0, QStringLiteral("systemd"), 10, 4096 * 100, 4096 * 20),
            makeProc(10, 1, QStringLiteral("reused-proc"), 9999, 4096 * 600, 4096 * 100),
            makeProc(20, 10, QStringLiteral("child"), 10000, 4096 * 200, 4096 * 50),
        };
        model.updateProcesses(snapReuse);
        const QModelIndex reusedIdx = model.indexForPid(10);
        QVERIFY(reusedIdx.isValid());
        QCOMPARE(model.data(reusedIdx, Qt::DisplayRole).toString(), QStringLiteral("reused-proc"));

        // Reparenting: child (20) moves from parent (10) to parent (1)
        QVector<ProcessInfo> snapReparent = {
            makeProc(1, 0, QStringLiteral("systemd"), 10, 4096 * 100, 4096 * 20),
            makeProc(10, 1, QStringLiteral("reused-proc"), 9999, 4096 * 600, 4096 * 100),
            makeProc(20, 1, QStringLiteral("child"), 10000, 4096 * 200, 4096 * 50),
        };
        model.updateProcesses(snapReparent);
        const QModelIndex childIdx = model.indexForPid(20);
        QVERIFY(childIdx.isValid());
        QCOMPARE(model.parent(childIdx), model.indexForPid(1));
        QCOMPARE(model.rowCount(model.indexForPid(10)), 0);
        QCOMPARE(model.rowCount(model.indexForPid(1)), 2);

        // Flat / Tree mode toggle
        model.setTreeMode(false);
        QVERIFY(!model.treeMode());
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(!model.parent(model.indexForPid(20)).isValid());

        model.setTreeMode(true);
        QVERIFY(model.treeMode());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.parent(model.indexForPid(20)), model.indexForPid(1));
    }

    void privateMemoryColumnSortingAndTooltips() {
        setCurrentLanguage(Language::English);

        // 1. ProcessTreeModel + ProcessFilterProxyModel
        ProcessTreeModel procModel;
        procModel.setTreeMode(false);
        QAbstractItemModelTester procTester(
            &procModel, QAbstractItemModelTester::FailureReportingMode::Fatal);

        ProcessFilterProxyModel proxy;
        proxy.setSourceProcessModel(&procModel);
        proxy.setSortRole(Qt::UserRole);
        QAbstractItemModelTester proxyTester(
            &proxy, QAbstractItemModelTester::FailureReportingMode::Fatal);

        QVector<ProcessInfo> procs = {
            // Private: 10 MiB
            makeProc(101, 1, QStringLiteral("small"), 1, 20ULL * 1048576, 10ULL * 1048576, 1.0, 1000, false),
            // Private: 100 MiB
            makeProc(102, 1, QStringLiteral("large"), 2, 120ULL * 1048576, 20ULL * 1048576, 15.0, 1000, true),
            // Private: 50 MiB
            makeProc(103, 1, QStringLiteral("medium"), 3, 60ULL * 1048576, 10ULL * 1048576, 2.0, 2000, false),
        };
        procModel.updateProcesses(procs);

        proxy.sort(ProcessTreeModel::ColMemoryPrivate, Qt::DescendingOrder);
        QCOMPARE(proxy.rowCount(), 3);
        QCOMPARE(proxy.index(0, ProcessTreeModel::ColPid).data(Qt::UserRole).toInt(), 102);
        QCOMPARE(proxy.index(1, ProcessTreeModel::ColPid).data(Qt::UserRole).toInt(), 103);
        QCOMPARE(proxy.index(2, ProcessTreeModel::ColPid).data(Qt::UserRole).toInt(), 101);
        QCOMPARE(proxy.index(0, ProcessTreeModel::ColMemoryPrivate).data(Qt::UserRole).toULongLong(),
                 100ULL * 1048576);

        // Bilingual headers & tooltips on ProcessTreeModel
        QCOMPARE(procModel.headerData(ProcessTreeModel::ColMemoryPrivate, Qt::Horizontal, Qt::DisplayRole).toString(),
                 QStringLiteral("Private Memory"));
        QVERIFY(procModel.headerData(ProcessTreeModel::ColMemoryPrivate, Qt::Horizontal, Qt::ToolTipRole)
                    .toString()
                    .contains(QStringLiteral("RSS - Shared")));

        setCurrentLanguage(Language::Turkish);
        procModel.retranslate();
        QCOMPARE(procModel.headerData(ProcessTreeModel::ColMemoryPrivate, Qt::Horizontal, Qt::DisplayRole).toString(),
                 QStringLiteral("Özel Bellek"));
        QVERIFY(procModel.headerData(ProcessTreeModel::ColMemoryPrivate, Qt::Horizontal, Qt::ToolTipRole)
                    .toString()
                    .contains(QStringLiteral("RSS - Paylaşılan")));

        // Proxy filters
        proxy.setCurrentUserUid(1000);
        proxy.setQuickFilter(ProcessFilterProxyModel::QuickFilter::CurrentUser);
        QCOMPARE(proxy.rowCount(), 2);
        proxy.setQuickFilter(ProcessFilterProxyModel::QuickFilter::UsingGpu);
        QCOMPARE(proxy.rowCount(), 1);
        proxy.setQuickFilter(ProcessFilterProxyModel::QuickFilter::All);
        proxy.setSearchText(QStringLiteral("med"));
        QCOMPARE(proxy.rowCount(), 1);
        proxy.setSearchText(QString{});
        proxy.setPidFilter(QSet<int>{101, 103});
        QCOMPARE(proxy.rowCount(), 2);
        proxy.clearPidFilter();
        QCOMPARE(proxy.rowCount(), 3);

        // 2. ApplicationTableModel + QSortFilterProxyModel
        setCurrentLanguage(Language::English);
        ApplicationTableModel appModel;
        QAbstractItemModelTester appTester(
            &appModel, QAbstractItemModelTester::FailureReportingMode::Fatal);

        QSortFilterProxyModel appProxy;
        appProxy.setSourceModel(&appModel);
        appProxy.setSortRole(Qt::UserRole);
        QAbstractItemModelTester appProxyTester(
            &appProxy, QAbstractItemModelTester::FailureReportingMode::Fatal);

        QVector<ApplicationInfo> apps = {
            makeApp(QStringLiteral("app-a"), QStringLiteral("Alpha"), 30ULL * 1048576, 20ULL * 1048576),   // 10 MiB priv
            makeApp(QStringLiteral("app-b"), QStringLiteral("Beta"), 200ULL * 1048576, 50ULL * 1048576),   // 150 MiB priv
            makeApp(QStringLiteral("app-c"), QStringLiteral("Gamma"), 90ULL * 1048576, 10ULL * 1048576),   // 80 MiB priv
        };
        appModel.updateApplications(apps);

        appProxy.sort(ApplicationTableModel::ColMemoryPrivate, Qt::DescendingOrder);
        QCOMPARE(appProxy.rowCount(), 3);
        QCOMPARE(appProxy.index(0, ApplicationTableModel::ColName).data(Qt::DisplayRole).toString(),
                 QStringLiteral("Beta"));
        QCOMPARE(appProxy.index(1, ApplicationTableModel::ColName).data(Qt::DisplayRole).toString(),
                 QStringLiteral("Gamma"));
        QCOMPARE(appProxy.index(2, ApplicationTableModel::ColName).data(Qt::DisplayRole).toString(),
                 QStringLiteral("Alpha"));

        // Incremental update & removal
        apps.removeAt(1);
        apps[0].privateBytes = 120ULL * 1048576;
        appModel.updateApplications(apps);
        QCOMPARE(appModel.rowCount(), 2);

        // Bilingual headers & tooltips on ApplicationTableModel
        QCOMPARE(appModel.headerData(ApplicationTableModel::ColMemoryPrivate, Qt::Horizontal, Qt::DisplayRole).toString(),
                 QStringLiteral("Private Memory"));
        QVERIFY(appModel.headerData(ApplicationTableModel::ColMemoryPrivate, Qt::Horizontal, Qt::ToolTipRole)
                    .toString()
                    .contains(QStringLiteral("RSS - Shared")));

        setCurrentLanguage(Language::Turkish);
        appModel.retranslate();
        QCOMPARE(appModel.headerData(ApplicationTableModel::ColMemoryPrivate, Qt::Horizontal, Qt::DisplayRole).toString(),
                 QStringLiteral("Özel Bellek"));
        QVERIFY(appModel.headerData(ApplicationTableModel::ColMemoryPrivate, Qt::Horizontal, Qt::ToolTipRole)
                    .toString()
                    .contains(QStringLiteral("RSS - Paylaşılan")));
        setCurrentLanguage(Language::English);
    }

    void deviceListModelRetranslatePreservesLiveHistory() {
        setCurrentLanguage(Language::English);
        DeviceListModel devModel;
        QAbstractItemModelTester tester(
            &devModel, QAbstractItemModelTester::FailureReportingMode::Fatal);

        SystemTelemetrySnapshot snap;
        snap.cpu.totalUsagePercent = 37.5;
        snap.cpu.avgFreqMHz = 2800.0;
        snap.memory.usedBytes = 8ULL * 1073741824ULL;
        snap.memory.totalBytes = 16ULL * 1073741824ULL;
        snap.memory.usagePercent = 50.0;

        devModel.updateFromSnapshot(snap);
        QCOMPARE(devModel.rowCount(), 2);
        const DeviceEntry* cpuBefore = devModel.entryAt(0);
        QVERIFY(cpuBefore != nullptr);
        QCOMPARE(cpuBefore->title, QStringLiteral("CPU"));
        QCOMPARE(cpuBefore->primaryHistory.size(), std::size_t{1});

        // Retranslate to Turkish must update localized title without pushing a duplicate sample
        setCurrentLanguage(Language::Turkish);
        devModel.retranslate();
        const DeviceEntry* cpuAfter = devModel.entryAt(0);
        QVERIFY(cpuAfter != nullptr);
        QCOMPARE(cpuAfter->title, QStringLiteral("İşlemci (CPU)"));
        QCOMPARE(cpuAfter->primaryHistory.size(), std::size_t{1});
        QCOMPARE(cpuAfter->primaryHistory.latest(), 37.5);
        setCurrentLanguage(Language::English);
    }
};

QTEST_MAIN(TestProcessTreeModel)
#include "tst_process_tree_model.moc"
