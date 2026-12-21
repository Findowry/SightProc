#pragma once

#include "core/ProcMapsParser.h"
#include "core/ProcessSignalUtils.h"
#include "core/TelemetryTypes.h"

#include <QDialog>
#include <QPair>
#include <QString>
#include <QVector>

#include <cstdint>

class QCheckBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;

namespace sysmon {

/**
 * @brief Seçili sürecin genel bilgilerini, bellek/status detaylarını,
 *        ortam değişkenlerini, açık dosya/soketlerini ve paylaşımlı kütüphanelerini gösteren pencere.
 */
class ProcessDetailsDialog : public QDialog {
    Q_OBJECT

public:
    explicit ProcessDetailsDialog(const ProcessInfo& info, QWidget* parent = nullptr);

    [[nodiscard]] int pid() const noexcept { return m_info.pid; }
    [[nodiscard]] std::uint64_t startTimeTicks() const noexcept { return m_info.startTimeTicks; }
    void updateLiveInfo(const ProcessInfo& info);

private slots:
    void refreshProcFiles();
    void retranslateUi();

private:
    struct ProcFilesSnapshot {
        proc::VerifyResult verify{proc::VerifyResult::Match};
        int verifyErrno{0};
        QString cwd;
        QString exe;
        QVector<QPair<QString, QString>> statusRows;
        int statusErrno{0};
        QVector<QPair<QString, QString>> envRows;
        int envErrno{0};
        QVector<QPair<QString, QString>> fdRows;
        int fdErrno{0};
    };

    void setupUi();
    void populateOverview();
    void populateLibrariesTab();
    void applyProcFilesResult(std::uint64_t generation, const ProcFilesSnapshot& snap);
    void applyLibrariesResult(std::uint64_t generation,
                              proc::VerifyResult verify,
                              const ProcMapsResult& res);
    void updateProcStatusBanner();
    void updateStatusErrorRow();
    void updateEnvironErrorRow();
    void updateFdErrorRow();
    void updateLibrariesStatusBanner();
    void filterEnvironTable(const QString& text);
    void filterLibrariesTable();

    ProcessInfo m_info;
    QString m_cachedCwd;
    QString m_cachedExe;

    QTabWidget* m_tabs{nullptr};
    QFormLayout* m_overviewForm{nullptr};
    QVector<QPair<QLabel*, QLabel*>> m_overviewRows;
    QLabel* m_headerLabel{nullptr};
    QLabel* m_procStatusLabel{nullptr};
    QTableWidget* m_statusTable{nullptr};
    QLineEdit* m_envSearch{nullptr};
    QTableWidget* m_envTable{nullptr};
    QTableWidget* m_fdTable{nullptr};
    QLineEdit* m_libSearch{nullptr};
    QCheckBox* m_libDeletedOnlyCheck{nullptr};
    QLabel* m_libCountLabel{nullptr};
    QLabel* m_libStatusLabel{nullptr};
    QTableWidget* m_libTable{nullptr};
    int m_librariesTabIndex{-1};
    bool m_librariesLoaded{false};
    bool m_librariesTruncated{false};
    int m_totalLibraries{0};
    int m_deletedLibraries{0};
    QPushButton* m_refreshBtn{nullptr};
    QPushButton* m_closeBtn{nullptr};

    std::uint64_t m_procGeneration{0};
    std::uint64_t m_libGeneration{0};

    proc::VerifyResult m_procVerify{proc::VerifyResult::Match};
    bool m_statusShowingError{false};
    int m_statusErrno{0};
    bool m_envShowingError{false};
    int m_envErrno{0};
    bool m_fdShowingError{false};
    int m_fdErrno{0};

    proc::VerifyResult m_libVerify{proc::VerifyResult::Match};
    ProcMapsError m_libMapsError{ProcMapsError::None};
    int m_libMapsErrno{0};
};

} // namespace sysmon
