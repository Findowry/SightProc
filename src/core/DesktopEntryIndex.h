#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace sysmon {

struct DesktopAppMeta {
    QString desktopId;
    QString nameDefault;
    QString nameTr;
    QString iconName;
    QString execBinary;
    QString startupWmClass;
    QString flatpakId;
    bool noDisplay{false};
    bool terminal{false};

    [[nodiscard]] QString localizedName() const;
};

/**
 * @brief Sistem ve kullanıcı .desktop dosyalarını önbelleğe alan salt veri dizini.
 *        İş parçacığı güvenliği için yalnızca iconName (QString) saklar, QIcon üretmez.
 */
class DesktopEntryIndex {
public:
    DesktopEntryIndex() = default;

    [[nodiscard]] static QStringList resolveApplicationDirectories();

    void reload();
    void loadFromDirectories(const QStringList& dirs);
    [[nodiscard]] bool isLoaded() const noexcept { return m_loaded; }

    [[nodiscard]] int entryCount() const noexcept { return static_cast<int>(m_entries.size()); }
    [[nodiscard]] const DesktopAppMeta* findByDesktopId(const QString& id) const;
    [[nodiscard]] const DesktopAppMeta* findByProcess(const QString& comm,
                                                      const QString& exeBasename,
                                                      const QString& cmdline) const;
    [[nodiscard]] QString findIconByProcessName(const QString& comm,
                                                const QString& exeBasename) const;

private:
    void scanDirectory(const QString& canonicalRoot,
                       QSet<QString>& seenDesktopIds,
                       const QSet<QString>& currentDesktops,
                       QHash<QString, int>& bestExecScore);
    void scanDirectoryRecursive(const QString& currentDir,
                                const QString& idPrefix,
                                int depth,
                                QSet<QString>& visitedDirs,
                                QSet<QString>& seenDesktopIds,
                                const QSet<QString>& currentDesktops,
                                QHash<QString, int>& bestExecScore);

    bool m_loaded{false};
    QVector<DesktopAppMeta> m_entries;
    QHash<QString, int> m_byDesktopIdLower;
    QHash<QString, int> m_byFlatpakIdLower;
    QHash<QString, int> m_byExecLower;
    QHash<QString, int> m_byWmClassLower;
    QHash<QString, QString> m_anyIconByBinLower;
};

} // namespace sysmon
