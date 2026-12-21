#include "ui/ProcessDetailsDialog.h"

#include "core/AppSettings.h"
#include "core/FormatUtils.h"
#include "core/Lang.h"
#include "widgets/ThemeUtils.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QCoreApplication>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThreadPool>
#include <QVBoxLayout>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <string>
#include <string_view>

namespace sysmon {

namespace {

QString readProcSymlink(int pid, const char* leaf) {
    char path[128];
    char target[4096];
    std::snprintf(path, sizeof(path), "/proc/%d/%s", pid, leaf);
    const ssize_t len = ::readlink(path, target, sizeof(target) - 1);
    if (len <= 0) {
        return QStringLiteral("—");
    }
    target[len] = '\0';
    return QString::fromUtf8(target, static_cast<qsizetype>(len));
}

bool readProcFileFd(const char* path, std::size_t maxBytes, std::string& out, int& outErrno) {
    out.clear();
    outErrno = 0;

    int fd = -1;
    do {
        fd = ::open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        outErrno = errno;
        return false;
    }

    char buf[4096];
    for (;;) {
        const std::size_t remaining = maxBytes - out.size();
        if (remaining == 0) {
            break;
        }
        const ssize_t n = ::read(fd, buf, std::min(sizeof(buf), remaining));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            outErrno = errno;
            ::close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
}

void parseKeyValueLines(std::string_view content,
                        const std::string_view* wantedKeys,
                        std::size_t wantedCount,
                        const QString& keySuffix,
                        QVector<QPair<QString, QString>>& outRows) {
    std::size_t pos = 0;
    while (pos < content.size()) {
        std::size_t end = content.find('\n', pos);
        if (end == std::string_view::npos) {
            end = content.size();
        }
        const std::string_view line = content.substr(pos, end - pos);
        pos = end + 1;

        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        std::string_view keySv = line.substr(0, colon);
        while (!keySv.empty() && (keySv.front() == ' ' || keySv.front() == '\t')) {
            keySv.remove_prefix(1);
        }
        while (!keySv.empty() && (keySv.back() == ' ' || keySv.back() == '\t' || keySv.back() == '\r')) {
            keySv.remove_suffix(1);
        }
        bool wanted = false;
        for (std::size_t i = 0; i < wantedCount; ++i) {
            if (wantedKeys[i] == keySv) {
                wanted = true;
                break;
            }
        }
        if (!wanted) {
            continue;
        }
        const QString key = QString::fromUtf8(keySv.data(), static_cast<qsizetype>(keySv.size()));
        const std::string_view valSv = line.substr(colon + 1);
        const QString val =
            QString::fromUtf8(valSv.data(), static_cast<qsizetype>(valSv.size())).trimmed();
        outRows.push_back(qMakePair(keySuffix.isEmpty() ? key : (key + keySuffix), val));
    }
}

QString formatVerifyErrorMessage(proc::VerifyResult verify, int pid) {
    if (verify == proc::VerifyResult::NotFound) {
        return trText("Process no longer exists (PID %1 exited).",
                      "Süreç artık mevcut değil (PID %1 sonlandı).")
            .arg(pid);
    }
    if (verify == proc::VerifyResult::Mismatch) {
        return trText("Process exited and PID %1 was reused by another process.",
                      "Süreç sonlandı ve PID %1 başka bir süreç tarafından yeniden kullanıldı.")
            .arg(pid);
    }
    return QString();
}

QString formatErrnoErrorLabel(int err) {
    if (err == ENOENT || err == ESRCH) {
        return trText("Status", "Durum");
    }
    if (err == EACCES || err == EPERM) {
        return trText("Permission", "Yetki");
    }
    return trText("Error", "Hata");
}

QString formatProcErrnoMessage(const QString& procPath, int err) {
    if (err == ENOENT || err == ESRCH) {
        return trText("Process no longer exists (ENOENT): %1 is unavailable.",
                      "Süreç artık mevcut değil (ENOENT): %1 erişilemiyor.")
            .arg(procPath);
    }
    if (err == EACCES || err == EPERM) {
        return trText("Permission denied (EACCES): cannot read %1.",
                      "Yetki reddedildi (EACCES): %1 okunamadı.")
            .arg(procPath);
    }
    return trText("Could not read %1 (errno %2).",
                  "%1 okunamadı (errno %2).")
        .arg(procPath)
        .arg(err);
}

void initReadOnlyTable(QTableWidget* table, const QStringList& headers, int w0, int w1) {
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table->horizontalHeader()->setStretchLastSection(false);
    table->setColumnWidth(0, w0);
    table->setColumnWidth(1, w1);
    applyTranslucentViewPalette(table, AppSettings::instance().tableOpacityPercent());
}

} // namespace

ProcessDetailsDialog::ProcessDetailsDialog(const ProcessInfo& info, QWidget* parent)
    : QDialog(parent)
    , m_info(info) {
    setupUi();
    populateOverview();
    refreshProcFiles();
}

void ProcessDetailsDialog::setupUi() {
    setWindowTitle(QStringLiteral("%1 — %2 (PID %3)")
                       .arg(trText("Process Details", "Süreç Ayrıntıları"), m_info.name)
                       .arg(m_info.pid));
    resize(700, 540);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    m_headerLabel = new QLabel(this);
    QFont hf = m_headerLabel->font();
    hf.setBold(true);
    if (hf.pointSizeF() > 0.0) {
        hf.setPointSizeF(hf.pointSizeF() + 1.5);
    } else if (hf.pixelSize() > 0) {
        hf.setPixelSize(hf.pixelSize() + 2);
    }
    m_headerLabel->setFont(hf);
    m_headerLabel->setText(
        QStringLiteral("%1  (PID %2 · %3)")
            .arg(m_info.name)
            .arg(m_info.pid)
            .arg(m_info.user));
    root->addWidget(m_headerLabel);

    m_procStatusLabel = new QLabel(this);
    m_procStatusLabel->setWordWrap(true);
    QFont sf = m_procStatusLabel->font();
    sf.setBold(true);
    m_procStatusLabel->setFont(sf);
    m_procStatusLabel->setVisible(false);
    root->addWidget(m_procStatusLabel);

    m_tabs = new QTabWidget(this);

    // 1. Genel Bakış
    auto* overviewScroll = new QScrollArea(m_tabs);
    overviewScroll->setWidgetResizable(true);
    overviewScroll->setFrameShape(QFrame::NoFrame);
    auto* overviewWidget = new QWidget(overviewScroll);
    m_overviewForm = new QFormLayout(overviewWidget);
    m_overviewForm->setContentsMargins(8, 8, 8, 8);
    m_overviewForm->setHorizontalSpacing(16);
    m_overviewForm->setVerticalSpacing(7);
    overviewScroll->setWidget(overviewWidget);
    m_tabs->addTab(overviewScroll, trText("Overview", "Genel Bakış"));

    // 2. Bellek ve Durum
    m_statusTable = new QTableWidget(m_tabs);
    initReadOnlyTable(m_statusTable,
                      {trText("Property", "Özellik"), trText("Value", "Değer")},
                      240,
                      380);
    m_tabs->addTab(m_statusTable, trText("Memory & Status", "Bellek ve Durum"));

    // 3. Ortam Değişkenleri
    auto* envPage = new QWidget(m_tabs);
    auto* envLayout = new QVBoxLayout(envPage);
    envLayout->setContentsMargins(6, 6, 6, 6);
    m_envSearch = new QLineEdit(envPage);
    m_envSearch->setPlaceholderText(trText("Filter environment...", "Ortam değişkeni ara..."));
    m_envSearch->setClearButtonEnabled(true);
    m_envTable = new QTableWidget(envPage);
    initReadOnlyTable(m_envTable,
                      {trText("Variable", "Değişken"), trText("Value", "Değer")},
                      210,
                      410);
    envLayout->addWidget(m_envSearch);
    envLayout->addWidget(m_envTable, 1);
    m_tabs->addTab(envPage, trText("Environment", "Ortam"));

    // 4. Açık Dosyalar ve Soketler
    m_fdTable = new QTableWidget(m_tabs);
    initReadOnlyTable(m_fdTable,
                      {trText("FD", "FD"), trText("Target", "Hedef")},
                      80,
                      540);
    m_tabs->addTab(m_fdTable, trText("Open Files & Sockets", "Açık Dosyalar ve Soketler"));

    // 5. Kütüphaneler (.so — lazy load)
    auto* libPage = new QWidget(m_tabs);
    auto* libLayout = new QVBoxLayout(libPage);
    libLayout->setContentsMargins(6, 6, 6, 6);
    libLayout->setSpacing(6);

    auto* libTopBar = new QHBoxLayout();
    m_libSearch = new QLineEdit(libPage);
    m_libSearch->setPlaceholderText(trText("Search libraries...", "Kütüphane ara..."));
    m_libSearch->setClearButtonEnabled(true);
    m_libDeletedOnlyCheck = new QCheckBox(
        trText("Only (deleted)", "Yalnızca (deleted)"), libPage);
    m_libCountLabel = new QLabel(libPage);
    libTopBar->addWidget(m_libSearch, 1);
    libTopBar->addWidget(m_libDeletedOnlyCheck);
    libTopBar->addWidget(m_libCountLabel);
    libLayout->addLayout(libTopBar);

    m_libStatusLabel = new QLabel(libPage);
    m_libStatusLabel->setWordWrap(true);
    m_libStatusLabel->setVisible(false);
    libLayout->addWidget(m_libStatusLabel);

    m_libTable = new QTableWidget(libPage);
    initReadOnlyTable(m_libTable,
                      {trText("Library", "Kütüphane"),
                       trText("Status", "Durum"),
                       trText("Mapped / Segments", "Eşlenen / Segment"),
                       trText("Path", "Tam Yol")},
                      190,
                      88);
    m_libTable->setColumnWidth(2, 130);
    m_libTable->setColumnWidth(3, 360);
    libLayout->addWidget(m_libTable, 1);

    m_librariesTabIndex = m_tabs->addTab(libPage, trText("Libraries", "Kütüphaneler"));

    root->addWidget(m_tabs, 1);

    auto* btnRow = new QHBoxLayout();
    m_refreshBtn = new QPushButton(trText("Refresh", "Yenile"), this);
    m_closeBtn = new QPushButton(trText("Close", "Kapat"), this);
    btnRow->addStretch(1);
    btnRow->addWidget(m_refreshBtn);
    btnRow->addWidget(m_closeBtn);
    root->addLayout(btnRow);

    connect(m_refreshBtn, &QPushButton::clicked, this, &ProcessDetailsDialog::refreshProcFiles);
    connect(m_closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_envSearch, &QLineEdit::textChanged, this, &ProcessDetailsDialog::filterEnvironTable);
    connect(m_libSearch, &QLineEdit::textChanged, this, &ProcessDetailsDialog::filterLibrariesTable);
    connect(m_libDeletedOnlyCheck, &QCheckBox::toggled, this, &ProcessDetailsDialog::filterLibrariesTable);
    connect(&AppSettings::instance(), &AppSettings::languageChanged,
            this, &ProcessDetailsDialog::retranslateUi);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int idx) {
        if (idx == m_librariesTabIndex && !m_librariesLoaded) {
            populateLibrariesTab();
        }
    });
}

void ProcessDetailsDialog::retranslateUi() {
    setWindowTitle(QStringLiteral("%1 — %2 (PID %3)")
                       .arg(trText("Process Details", "Süreç Ayrıntıları"), m_info.name)
                       .arg(m_info.pid));

    if (m_tabs) {
        m_tabs->setTabText(0, trText("Overview", "Genel Bakış"));
        m_tabs->setTabText(1, trText("Memory & Status", "Bellek ve Durum"));
        m_tabs->setTabText(2, trText("Environment", "Ortam"));
        m_tabs->setTabText(3, trText("Open Files & Sockets", "Açık Dosyalar ve Soketler"));
        if (m_librariesTabIndex >= 0) {
            m_tabs->setTabText(m_librariesTabIndex, trText("Libraries", "Kütüphaneler"));
        }
    }

    if (m_statusTable) {
        m_statusTable->setHorizontalHeaderLabels(
            {trText("Property", "Özellik"), trText("Value", "Değer")});
    }
    if (m_envTable) {
        m_envTable->setHorizontalHeaderLabels(
            {trText("Variable", "Değişken"), trText("Value", "Değer")});
    }
    if (m_fdTable) {
        m_fdTable->setHorizontalHeaderLabels(
            {trText("FD", "FD"), trText("Target", "Hedef")});
    }
    if (m_libTable) {
        m_libTable->setHorizontalHeaderLabels(
            {trText("Library", "Kütüphane"),
             trText("Status", "Durum"),
             trText("Mapped / Segments", "Eşlenen / Segment"),
             trText("Path", "Tam Yol")});

        const QString loadedText = trText("Loaded", "Yüklü");
        for (int r = 0; r < m_libTable->rowCount(); ++r) {
            const QTableWidgetItem* nameItem = m_libTable->item(r, 0);
            QTableWidgetItem* statusItem = m_libTable->item(r, 1);
            if (nameItem && statusItem && !nameItem->data(Qt::UserRole).toBool()) {
                statusItem->setText(loadedText);
            }
        }
    }

    if (m_envSearch) {
        m_envSearch->setPlaceholderText(trText("Filter environment...", "Ortam değişkeni ara..."));
    }
    if (m_libSearch) {
        m_libSearch->setPlaceholderText(trText("Search libraries...", "Kütüphane ara..."));
    }
    if (m_libDeletedOnlyCheck) {
        m_libDeletedOnlyCheck->setText(trText("Only (deleted)", "Yalnızca (deleted)"));
    }
    if (m_refreshBtn) {
        m_refreshBtn->setText(trText("Refresh", "Yenile"));
    }
    if (m_closeBtn) {
        m_closeBtn->setText(trText("Close", "Kapat"));
    }

    populateOverview();
    updateProcStatusBanner();
    updateStatusErrorRow();
    updateEnvironErrorRow();
    updateFdErrorRow();
    updateLibrariesStatusBanner();
    filterLibrariesTable();
}

void ProcessDetailsDialog::updateLiveInfo(const ProcessInfo& info) {
    if (info.pid != m_info.pid) {
        return;
    }
    if (m_info.startTimeTicks != 0 && info.startTimeTicks != 0 &&
        info.startTimeTicks != m_info.startTimeTicks) {
        return;
    }
    m_info = info;
    const QString hdrText = QStringLiteral("%1  (PID %2 · %3)")
        .arg(m_info.name)
        .arg(m_info.pid)
        .arg(m_info.user);
    if (m_headerLabel && m_headerLabel->text() != hdrText) {
        m_headerLabel->setText(hdrText);
    }
    populateOverview();
}

void ProcessDetailsDialog::populateOverview() {
    const QString cwd = m_cachedCwd.isEmpty() ? QStringLiteral("—") : m_cachedCwd;
    const QString exe = !m_info.exePath.isEmpty()
        ? m_info.exePath
        : (m_cachedExe.isEmpty() ? QStringLiteral("—") : m_cachedExe);

    const QPair<QString, QString> rows[] = {
        {trText("Process Name", "Süreç Adı"), m_info.name},
        {trText("PID / Parent PID", "PID / Üst PID"),
         QStringLiteral("%1 / %2").arg(m_info.pid).arg(m_info.ppid)},
        {trText("User (UID)", "Kullanıcı (UID)"),
         QStringLiteral("%1 (%2)").arg(m_info.user).arg(m_info.uid)},
        {trText("State", "Durum"), processStateText(m_info.stateChar)},
        {trText("Nice Priority", "Nice Önceliği"), QString::number(m_info.niceValue)},
        {trText("Threads", "İş Parçacığı"), QString::number(m_info.threads)},
        {trText("CPU Usage", "CPU Kullanımı"), fmt::formatPercent(m_info.cpuPercent)},
        {trText("Resident Memory (RSS)", "Fiziksel Bellek (RSS)"), fmt::formatBytes(m_info.rssBytes)},
        {trText("Shared Memory", "Paylaşılan Bellek"), fmt::formatBytes(m_info.sharedBytes)},
        {trText("Disk Read / Write", "Disk Okuma / Yazma"),
         m_info.ioReadable
             ? QStringLiteral("%1 / %2")
                   .arg(fmt::formatRate(m_info.diskReadBytesPerSec),
                        fmt::formatRate(m_info.diskWriteBytesPerSec))
             : QStringLiteral("—")},
        {trText("Network Rx / Tx", "Ağ İndirme / Yükleme"),
         m_info.netReadable
             ? QStringLiteral("%1 / %2 (%3 TCP)")
                   .arg(fmt::formatRate(m_info.netRxBytesPerSec),
                        fmt::formatRate(m_info.netTxBytesPerSec))
                   .arg(m_info.tcpSocketCount)
             : QStringLiteral("—")},
        {trText("GPU Usage / Memory", "GPU Kullanımı / Belleği"),
         m_info.hasGpuMetrics
             ? QStringLiteral("%1 / %2")
                   .arg(fmt::formatPercent(m_info.gpuPercent),
                        fmt::formatBytes(m_info.gpuMemBytes))
             : QStringLiteral("—")},
        {trText("Executable", "Yürütülebilir Dosya"), exe},
        {trText("Working Directory", "Çalışma Dizini"), cwd},
        {trText("Command Line", "Komut Satırı"), m_info.cmdline},
        {trText("Cgroup Path", "Cgroup Yolu"),
         m_info.cgroupPath.isEmpty() ? QStringLiteral("—") : m_info.cgroupPath},
    };

    const int rowCount = static_cast<int>(std::size(rows));
    if (m_overviewRows.isEmpty()) {
        m_overviewRows.reserve(rowCount);
        for (const auto& [k, v] : rows) {
            auto* kLbl = new QLabel(k + QLatin1Char(':'), m_overviewForm->parentWidget());
            auto* vLbl = new QLabel(v, m_overviewForm->parentWidget());
            vLbl->setWordWrap(true);
            vLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            m_overviewForm->addRow(kLbl, vLbl);
            m_overviewRows.push_back(qMakePair(kLbl, vLbl));
        }
        return;
    }

    const int n = std::min(rowCount, static_cast<int>(m_overviewRows.size()));
    for (int i = 0; i < n; ++i) {
        const QString keyText = rows[i].first + QLatin1Char(':');
        if (m_overviewRows[i].first->text() != keyText) {
            m_overviewRows[i].first->setText(keyText);
        }
        if (m_overviewRows[i].second->text() != rows[i].second) {
            m_overviewRows[i].second->setText(rows[i].second);
        }
    }
}

void ProcessDetailsDialog::refreshProcFiles() {
    const int targetPid = m_info.pid;
    const std::uint64_t expectedStart = m_info.startTimeTicks;
    const bool needExe = m_info.exePath.isEmpty();
    const std::uint64_t gen = ++m_procGeneration;
    QPointer<ProcessDetailsDialog> self(this);

    QThreadPool::globalInstance()->start([self, targetPid, expectedStart, needExe, gen]() {
        ProcFilesSnapshot snap;
        snap.verify = proc::verifySameProcessDetailed(targetPid, expectedStart, &snap.verifyErrno);

        if (snap.verify != proc::VerifyResult::NotFound &&
            snap.verify != proc::VerifyResult::Mismatch) {
            snap.cwd = readProcSymlink(targetPid, "cwd");
            if (needExe) {
                snap.exe = readProcSymlink(targetPid, "exe");
            }

            // 1. /proc/[pid]/status & /proc/[pid]/smaps_rollup
            char path[128];
            std::string raw;
            std::snprintf(path, sizeof(path), "/proc/%d/status", targetPid);
            if (readProcFileFd(path, 262144, raw, snap.statusErrno)) {
                static constexpr std::string_view kStatusKeys[] = {
                    "VmSize",
                    "VmRSS",
                    "RssAnon",
                    "RssFile",
                    "RssShmem",
                    "VmSwap",
                    "Threads",
                    "voluntary_ctxt_switches",
                    "nonvoluntary_ctxt_switches",
                    "Seccomp",
                    "CapEff",
                };
                parseKeyValueLines(raw, kStatusKeys, std::size(kStatusKeys), QString(), snap.statusRows);
            }

            int smapsErrno = 0;
            std::snprintf(path, sizeof(path), "/proc/%d/smaps_rollup", targetPid);
            if (readProcFileFd(path, 262144, raw, smapsErrno)) {
                static constexpr std::string_view kSmapsKeys[] = {
                    "Pss",
                    "Private_Dirty",
                    "SwapPss",
                };
                parseKeyValueLines(raw,
                                   kSmapsKeys,
                                   std::size(kSmapsKeys),
                                   QStringLiteral(" (smaps_rollup)"),
                                   snap.statusRows);
            }

            // 2. /proc/[pid]/environ
            std::snprintf(path, sizeof(path), "/proc/%d/environ", targetPid);
            if (readProcFileFd(path, 262144, raw, snap.envErrno)) {
                std::size_t start = 0;
                while (start < raw.size()) {
                    std::size_t end = raw.find('\0', start);
                    if (end == std::string::npos) {
                        end = raw.size();
                    }
                    const std::string_view entry(raw.data() + start, end - start);
                    start = end + 1;
                    if (entry.empty()) {
                        continue;
                    }
                    const auto eq = entry.find('=');
                    const QString k = (eq == std::string_view::npos)
                        ? QString::fromUtf8(entry.data(), static_cast<qsizetype>(entry.size()))
                        : QString::fromUtf8(entry.data(), static_cast<qsizetype>(eq));
                    const QString v = (eq == std::string_view::npos)
                        ? QString()
                        : QString::fromUtf8(entry.data() + eq + 1,
                                            static_cast<qsizetype>(entry.size() - eq - 1));
                    snap.envRows.push_back(qMakePair(k, v));
                }
            }

            // 3. /proc/[pid]/fd
            std::snprintf(path, sizeof(path), "/proc/%d/fd", targetPid);
            DIR* dir = nullptr;
            do {
                dir = ::opendir(path);
            } while (!dir && errno == EINTR);
            if (!dir) {
                snap.fdErrno = errno;
            } else {
                const int dfd = ::dirfd(dir);
                char linkBuf[4096];
                int count = 0;
                while (const dirent* ent = ::readdir(dir)) {
                    if (ent->d_name[0] == '.') {
                        continue;
                    }
                    const ssize_t len = ::readlinkat(dfd, ent->d_name, linkBuf, sizeof(linkBuf) - 1);
                    if (len <= 0) {
                        continue;
                    }
                    linkBuf[len] = '\0';
                    snap.fdRows.push_back(qMakePair(
                        QString::fromLatin1(ent->d_name),
                        QString::fromUtf8(linkBuf, static_cast<qsizetype>(len))));
                    if (++count >= 500) {
                        break;
                    }
                }
                ::closedir(dir);
            }
        }

        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, gen, snap = std::move(snap)]() {
                    if (!self) {
                        return;
                    }
                    self->applyProcFilesResult(gen, snap);
                },
                Qt::QueuedConnection);
        }
    });

    if (m_librariesLoaded || (m_tabs && m_tabs->currentIndex() == m_librariesTabIndex)) {
        populateLibrariesTab();
    }
}

void ProcessDetailsDialog::applyProcFilesResult(std::uint64_t generation,
                                                const ProcFilesSnapshot& snap) {
    if (generation != m_procGeneration) {
        return;
    }

    m_procVerify = snap.verify;
    updateProcStatusBanner();

    if (snap.verify == proc::VerifyResult::NotFound ||
        snap.verify == proc::VerifyResult::Mismatch) {
        m_statusShowingError = true;
        m_statusErrno = 0;
        m_envShowingError = true;
        m_envErrno = 0;
        m_fdShowingError = true;
        m_fdErrno = 0;
        updateStatusErrorRow();
        updateEnvironErrorRow();
        updateFdErrorRow();
        return;
    }

    m_cachedCwd = snap.cwd;
    if (!snap.exe.isEmpty()) {
        m_cachedExe = snap.exe;
    }
    populateOverview();

    // Status table
    if (snap.statusRows.isEmpty() && snap.statusErrno != 0) {
        m_statusShowingError = true;
        m_statusErrno = snap.statusErrno;
        updateStatusErrorRow();
    } else {
        m_statusShowingError = false;
        m_statusErrno = 0;
        m_statusTable->setUpdatesEnabled(false);
        m_statusTable->setRowCount(snap.statusRows.size());
        for (int r = 0; r < snap.statusRows.size(); ++r) {
            m_statusTable->setItem(r, 0, new QTableWidgetItem(snap.statusRows[r].first));
            m_statusTable->setItem(r, 1, new QTableWidgetItem(snap.statusRows[r].second));
        }
        m_statusTable->setUpdatesEnabled(true);
    }

    // Environment table
    if (snap.envErrno != 0) {
        m_envShowingError = true;
        m_envErrno = snap.envErrno;
        updateEnvironErrorRow();
    } else {
        m_envShowingError = false;
        m_envErrno = 0;
        m_envTable->setUpdatesEnabled(false);
        m_envTable->setRowCount(snap.envRows.size());
        for (int r = 0; r < snap.envRows.size(); ++r) {
            m_envTable->setItem(r, 0, new QTableWidgetItem(snap.envRows[r].first));
            m_envTable->setItem(r, 1, new QTableWidgetItem(snap.envRows[r].second));
        }
        m_envTable->setUpdatesEnabled(true);
        filterEnvironTable(m_envSearch->text());
    }

    // Open Files & Sockets table
    if (snap.fdErrno != 0) {
        m_fdShowingError = true;
        m_fdErrno = snap.fdErrno;
        updateFdErrorRow();
    } else {
        m_fdShowingError = false;
        m_fdErrno = 0;
        m_fdTable->setUpdatesEnabled(false);
        m_fdTable->setRowCount(snap.fdRows.size());
        for (int r = 0; r < snap.fdRows.size(); ++r) {
            m_fdTable->setItem(r, 0, new QTableWidgetItem(snap.fdRows[r].first));
            m_fdTable->setItem(r, 1, new QTableWidgetItem(snap.fdRows[r].second));
        }
        m_fdTable->setUpdatesEnabled(true);
    }
}

void ProcessDetailsDialog::updateProcStatusBanner() {
    if (!m_procStatusLabel) {
        return;
    }
    const QString msg = formatVerifyErrorMessage(m_procVerify, m_info.pid);
    if (msg.isEmpty()) {
        m_procStatusLabel->setVisible(false);
        m_procStatusLabel->clear();
    } else {
        m_procStatusLabel->setText(msg);
        m_procStatusLabel->setVisible(true);
    }
}

void ProcessDetailsDialog::updateStatusErrorRow() {
    if (!m_statusShowingError || !m_statusTable) {
        return;
    }
    const QString msg = (m_procVerify == proc::VerifyResult::NotFound ||
                         m_procVerify == proc::VerifyResult::Mismatch)
        ? formatVerifyErrorMessage(m_procVerify, m_info.pid)
        : formatProcErrnoMessage(QStringLiteral("/proc/%1/status").arg(m_info.pid), m_statusErrno);
    const QString lbl = (m_procVerify == proc::VerifyResult::NotFound ||
                         m_procVerify == proc::VerifyResult::Mismatch)
        ? trText("Status", "Durum")
        : formatErrnoErrorLabel(m_statusErrno);

    m_statusTable->setUpdatesEnabled(false);
    m_statusTable->setRowCount(1);
    m_statusTable->setItem(0, 0, new QTableWidgetItem(lbl));
    m_statusTable->setItem(0, 1, new QTableWidgetItem(msg));
    m_statusTable->setUpdatesEnabled(true);
}

void ProcessDetailsDialog::updateEnvironErrorRow() {
    if (!m_envShowingError || !m_envTable) {
        return;
    }
    const QString msg = (m_procVerify == proc::VerifyResult::NotFound ||
                         m_procVerify == proc::VerifyResult::Mismatch)
        ? formatVerifyErrorMessage(m_procVerify, m_info.pid)
        : formatProcErrnoMessage(QStringLiteral("/proc/%1/environ").arg(m_info.pid), m_envErrno);
    const QString lbl = (m_procVerify == proc::VerifyResult::NotFound ||
                         m_procVerify == proc::VerifyResult::Mismatch)
        ? trText("Status", "Durum")
        : formatErrnoErrorLabel(m_envErrno);

    m_envTable->setUpdatesEnabled(false);
    m_envTable->setRowCount(1);
    m_envTable->setRowHidden(0, false);
    m_envTable->setItem(0, 0, new QTableWidgetItem(lbl));
    m_envTable->setItem(0, 1, new QTableWidgetItem(msg));
    m_envTable->setUpdatesEnabled(true);
}

void ProcessDetailsDialog::updateFdErrorRow() {
    if (!m_fdShowingError || !m_fdTable) {
        return;
    }
    const QString msg = (m_procVerify == proc::VerifyResult::NotFound ||
                         m_procVerify == proc::VerifyResult::Mismatch)
        ? formatVerifyErrorMessage(m_procVerify, m_info.pid)
        : formatProcErrnoMessage(QStringLiteral("/proc/%1/fd").arg(m_info.pid), m_fdErrno);

    m_fdTable->setUpdatesEnabled(false);
    m_fdTable->setRowCount(1);
    m_fdTable->setItem(0, 0, new QTableWidgetItem(QStringLiteral("—")));
    m_fdTable->setItem(0, 1, new QTableWidgetItem(msg));
    m_fdTable->setUpdatesEnabled(true);
}

void ProcessDetailsDialog::filterEnvironTable(const QString& text) {
    if (m_envShowingError) {
        return;
    }
    const QString needle = text.trimmed();
    for (int r = 0; r < m_envTable->rowCount(); ++r) {
        const QString k = m_envTable->item(r, 0) ? m_envTable->item(r, 0)->text() : QString();
        const QString v = m_envTable->item(r, 1) ? m_envTable->item(r, 1)->text() : QString();
        const bool match = needle.isEmpty() ||
            k.contains(needle, Qt::CaseInsensitive) ||
            v.contains(needle, Qt::CaseInsensitive);
        m_envTable->setRowHidden(r, !match);
    }
}

void ProcessDetailsDialog::populateLibrariesTab() {
    m_librariesLoaded = true;
    const int targetPid = m_info.pid;
    const std::uint64_t expectedStart = m_info.startTimeTicks;
    const std::uint64_t gen = ++m_libGeneration;
    QPointer<ProcessDetailsDialog> self(this);

    QThreadPool::globalInstance()->start([self, targetPid, expectedStart, gen]() {
        int verifyErrno = 0;
        const proc::VerifyResult verify =
            proc::verifySameProcessDetailed(targetPid, expectedStart, &verifyErrno);
        ProcMapsResult res;
        if (verify != proc::VerifyResult::NotFound &&
            verify != proc::VerifyResult::Mismatch) {
            res = readProcMapsLibraries(targetPid);
        }

        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, gen, verify, res = std::move(res)]() {
                    if (!self) {
                        return;
                    }
                    self->applyLibrariesResult(gen, verify, res);
                },
                Qt::QueuedConnection);
        }
    });
}

void ProcessDetailsDialog::applyLibrariesResult(std::uint64_t generation,
                                                proc::VerifyResult verify,
                                                const ProcMapsResult& res) {
    if (generation != m_libGeneration) {
        return;
    }

    m_libVerify = verify;
    m_libMapsError = res.error;
    m_libMapsErrno = res.errnoCode;
    m_librariesTruncated = res.truncated;
    m_totalLibraries = 0;
    m_deletedLibraries = 0;

    if (verify == proc::VerifyResult::NotFound ||
        verify == proc::VerifyResult::Mismatch) {
        m_procVerify = verify;
        updateProcStatusBanner();
        m_libTable->setRowCount(0);
        m_libTable->setVisible(false);
        m_libCountLabel->setText(QString());
        updateLibrariesStatusBanner();
        return;
    }

    if (res.error != ProcMapsError::None) {
        m_libTable->setRowCount(0);
        m_libTable->setVisible(false);
        m_libCountLabel->setText(QString());
        updateLibrariesStatusBanner();
        return;
    }

    m_totalLibraries = static_cast<int>(res.libraries.size());
    const QString loadedText = trText("Loaded", "Yüklü");

    m_libTable->setUpdatesEnabled(false);
    m_libTable->setRowCount(m_totalLibraries);
    for (int r = 0; r < m_totalLibraries; ++r) {
        const MappedLibraryInfo& lib = res.libraries[r];
        if (lib.isDeleted) {
            ++m_deletedLibraries;
        }

        auto* nameItem = new QTableWidgetItem(lib.name);
        nameItem->setData(Qt::UserRole, lib.isDeleted);

        auto* statusItem = new QTableWidgetItem(
            lib.isDeleted ? QStringLiteral("(deleted)") : loadedText);
        statusItem->setTextAlignment(Qt::AlignCenter);

        auto* sizeItem = new QTableWidgetItem(
            QStringLiteral("%1 (%2)").arg(fmt::formatBytes(lib.mappedBytes)).arg(lib.segmentCount));
        sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        auto* pathItem = new QTableWidgetItem(lib.path);
        pathItem->setToolTip(lib.isDeleted
                                 ? QStringLiteral("%1 (deleted)").arg(lib.path)
                                 : lib.path);

        if (lib.isDeleted) {
            QFont bf = nameItem->font();
            bf.setBold(true);
            nameItem->setFont(bf);
            statusItem->setFont(bf);
            pathItem->setFont(bf);
        }

        m_libTable->setItem(r, 0, nameItem);
        m_libTable->setItem(r, 1, statusItem);
        m_libTable->setItem(r, 2, sizeItem);
        m_libTable->setItem(r, 3, pathItem);
    }
    m_libTable->setVisible(true);
    m_libTable->setUpdatesEnabled(true);

    updateLibrariesStatusBanner();
    filterLibrariesTable();
}

void ProcessDetailsDialog::updateLibrariesStatusBanner() {
    if (!m_libStatusLabel) {
        return;
    }
    if (m_libVerify == proc::VerifyResult::NotFound ||
        m_libVerify == proc::VerifyResult::Mismatch) {
        m_libStatusLabel->setText(formatVerifyErrorMessage(m_libVerify, m_info.pid));
        m_libStatusLabel->setVisible(true);
        return;
    }
    if (m_libMapsError != ProcMapsError::None) {
        QString msg;
        if (m_libMapsError == ProcMapsError::PermissionDenied) {
            msg = trText("Permission denied (EACCES): cannot read /proc/%1/maps for this process.",
                         "Yetki reddedildi (EACCES): bu süreç için /proc/%1/maps okunamadı.")
                      .arg(m_info.pid);
        } else if (m_libMapsError == ProcMapsError::ProcessNotFound) {
            msg = trText("Process no longer exists (ENOENT): /proc/%1/maps is unavailable.",
                         "Süreç artık mevcut değil (ENOENT): /proc/%1/maps erişilemiyor.")
                      .arg(m_info.pid);
        } else {
            msg = trText("Could not read /proc/%1/maps (errno %2).",
                         "/proc/%1/maps okunamadı (errno %2).")
                      .arg(m_info.pid)
                      .arg(m_libMapsErrno);
        }
        m_libStatusLabel->setText(msg);
        m_libStatusLabel->setVisible(true);
        return;
    }
    if (m_librariesTruncated) {
        m_libStatusLabel->setText(
            trText("Note: /proc/%1/maps exceeded the 16 MiB limit and was truncated.",
                   "Not: /proc/%1/maps 16 MiB sınırını aştığı için kısaltıldı.")
                .arg(m_info.pid));
        m_libStatusLabel->setVisible(true);
        return;
    }
    m_libStatusLabel->setVisible(false);
    m_libStatusLabel->clear();
}

void ProcessDetailsDialog::filterLibrariesTable() {
    if (!m_libTable || !m_librariesLoaded || m_libTable->isHidden()) {
        return;
    }
    const QString needle = m_libSearch ? m_libSearch->text().trimmed() : QString();
    const bool deletedOnly = m_libDeletedOnlyCheck && m_libDeletedOnlyCheck->isChecked();

    int shown = 0;
    for (int r = 0; r < m_libTable->rowCount(); ++r) {
        const QTableWidgetItem* nameItem = m_libTable->item(r, 0);
        const QTableWidgetItem* pathItem = m_libTable->item(r, 3);
        const bool isDeleted = nameItem && nameItem->data(Qt::UserRole).toBool();
        const QString name = nameItem ? nameItem->text() : QString();
        const QString path = pathItem ? pathItem->text() : QString();

        const bool matchDeleted = !deletedOnly || isDeleted;
        const bool matchText = needle.isEmpty() ||
            name.contains(needle, Qt::CaseInsensitive) ||
            path.contains(needle, Qt::CaseInsensitive);
        const bool visible = matchDeleted && matchText;
        m_libTable->setRowHidden(r, !visible);
        if (visible) {
            ++shown;
        }
    }

    if (m_libCountLabel) {
        QString countText = (shown == m_totalLibraries)
            ? trText("%1 libraries (%2 deleted)", "%1 kütüphane (%2 silinmiş)")
                  .arg(m_totalLibraries)
                  .arg(m_deletedLibraries)
            : trText("%1 / %2 libraries (%3 deleted)", "%1 / %2 kütüphane (%3 silinmiş)")
                  .arg(shown)
                  .arg(m_totalLibraries)
                  .arg(m_deletedLibraries);
        if (m_librariesTruncated) {
            countText += trText(" (truncated)", " (kesildi)");
        }
        m_libCountLabel->setText(countText);
    }
}

} // namespace sysmon
