#pragma once

#include "core/TelemetryTypes.h"

#include <QDialog>
#include <QPair>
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
 *        ortam değişkenlerini ve açık dosya/soketlerini gösteren pencere.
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

private:
    void setupUi();
    void populateOverview();
    void populateStatusTab();
    void populateEnvironTab();
    void populateFdTab();
    void populateLibrariesTab();
    void filterEnvironTable(const QString& text);
    void filterLibrariesTable();

    ProcessInfo m_info;
    QTabWidget* m_tabs{nullptr};
    QFormLayout* m_overviewForm{nullptr};
    QVector<QPair<QLabel*, QLabel*>> m_overviewRows;
    QLabel* m_headerLabel{nullptr};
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
    int m_totalLibraries{0};
    int m_deletedLibraries{0};
    QPushButton* m_refreshBtn{nullptr};
    QPushButton* m_closeBtn{nullptr};
};

} // namespace sysmon
