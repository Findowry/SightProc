#include "core/DesktopEntryIndex.h"

#include "core/Lang.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTextStream>
#include <QtGlobal>

namespace sysmon {

namespace {

constexpr int kMaxScanDepth = 8;

QStringList splitExecTokens(const QString& execLine) {
    QStringList tokens;
    QString current;
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;

    for (const QChar ch : execLine) {
        if (escaped) {
            current.append(ch);
            escaped = false;
            continue;
        }
        if (ch == QLatin1Char('\\') && !inSingle) {
            escaped = true;
            continue;
        }
        if (ch == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
            continue;
        }
        if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
            continue;
        }
        if (ch.isSpace() && !inSingle && !inDouble) {
            if (!current.isEmpty()) {
                tokens.push_back(current);
                current.clear();
            }
            continue;
        }
        current.append(ch);
    }
    if (!current.isEmpty()) {
        tokens.push_back(current);
    }
    return tokens;
}

bool isWrapperCommand(const QString& binLower) {
    return binLower == QStringLiteral("env") ||
           binLower == QStringLiteral("prime-run") ||
           binLower == QStringLiteral("gamemoderun") ||
           binLower == QStringLiteral("mangohud") ||
           binLower == QStringLiteral("obs-gamecapture") ||
           binLower == QStringLiteral("nice") ||
           binLower == QStringLiteral("ionice") ||
           binLower == QStringLiteral("dbus-launch");
}

bool isEnvAssignmentToken(const QString& tok) {
    const qsizetype eqPos = tok.indexOf(QLatin1Char('='));
    return eqPos > 0 && !tok.startsWith(QLatin1Char('/')) && !tok.startsWith(QLatin1Char('-'));
}

bool isWrapperValueFlag(const QString& wrapperLower, const QString& flag) {
    if (wrapperLower == QStringLiteral("env")) {
        return flag == QStringLiteral("-u") ||
               flag == QStringLiteral("--unset") ||
               flag == QStringLiteral("-C") ||
               flag == QStringLiteral("--chdir") ||
               flag == QStringLiteral("-S") ||
               flag == QStringLiteral("--split-string") ||
               flag == QStringLiteral("-a") ||
               flag == QStringLiteral("--argv0") ||
               flag == QStringLiteral("--block-signal") ||
               flag == QStringLiteral("--default-signal") ||
               flag == QStringLiteral("--ignore-signal");
    }
    if (wrapperLower == QStringLiteral("nice")) {
        return flag == QStringLiteral("-n") ||
               flag == QStringLiteral("--adjustment");
    }
    if (wrapperLower == QStringLiteral("ionice")) {
        return flag == QStringLiteral("-c") ||
               flag == QStringLiteral("--class") ||
               flag == QStringLiteral("-n") ||
               flag == QStringLiteral("--classdata") ||
               flag == QStringLiteral("-p") ||
               flag == QStringLiteral("--pid") ||
               flag == QStringLiteral("-P") ||
               flag == QStringLiteral("--pgid") ||
               flag == QStringLiteral("-u") ||
               flag == QStringLiteral("--uid");
    }
    if (wrapperLower == QStringLiteral("dbus-launch")) {
        return flag == QStringLiteral("--config-file") ||
               flag == QStringLiteral("--autolaunch");
    }
    return false;
}

void skipWrapperArgs(const QString& wrapperLower, const QStringList& tokens, int& idx) {
    while (idx < tokens.size()) {
        const QString& tok = tokens[idx];
        if (tok == QStringLiteral("--")) {
            ++idx;
            break;
        }
        if (wrapperLower == QStringLiteral("env") && isEnvAssignmentToken(tok)) {
            ++idx;
            continue;
        }
        if (tok.startsWith(QLatin1Char('-'))) {
            const bool takesValue = isWrapperValueFlag(wrapperLower, tok);
            ++idx;
            if (takesValue && idx < tokens.size()) {
                ++idx;
            }
            continue;
        }
        break;
    }
}

bool isFlatpakRunValueFlag(const QString& flag) {
    return flag == QStringLiteral("-p") ||
           flag == QStringLiteral("--branch") ||
           flag == QStringLiteral("--arch") ||
           flag == QStringLiteral("--command") ||
           flag == QStringLiteral("--cwd") ||
           flag == QStringLiteral("--runtime") ||
           flag == QStringLiteral("--runtime-version") ||
           flag == QStringLiteral("--runtime-commit") ||
           flag == QStringLiteral("--commit") ||
           flag == QStringLiteral("--env") ||
           flag == QStringLiteral("--env-fd") ||
           flag == QStringLiteral("--filesystem") ||
           flag == QStringLiteral("--nofilesystem") ||
           flag == QStringLiteral("--talk-name") ||
           flag == QStringLiteral("--no-talk-name") ||
           flag == QStringLiteral("--own-name") ||
           flag == QStringLiteral("--socket") ||
           flag == QStringLiteral("--nosocket") ||
           flag == QStringLiteral("--device") ||
           flag == QStringLiteral("--nodevice") ||
           flag == QStringLiteral("--share") ||
           flag == QStringLiteral("--unshare") ||
           flag == QStringLiteral("--persist") ||
           flag == QStringLiteral("--parent-pid");
}

QString extractFlatpakRunAppId(const QStringList& tokens, int flatpakIdx) {
    bool sawRun = false;
    for (int j = flatpakIdx + 1; j < tokens.size(); ++j) {
        const QString& arg = tokens[j];
        if (!sawRun) {
            if (arg == QStringLiteral("run")) {
                sawRun = true;
                continue;
            }
            if (arg.startsWith(QLatin1Char('-'))) {
                continue;
            }
            return {};
        }
        if (arg == QStringLiteral("--")) {
            if (j + 1 < tokens.size()) {
                const QString& next = tokens[j + 1];
                if (!next.startsWith(QLatin1Char('%'))) {
                    const qsizetype slash = next.indexOf(QLatin1Char('/'));
                    return (slash > 0) ? next.left(slash) : next;
                }
            }
            return {};
        }
        if (arg.startsWith(QLatin1Char('-'))) {
            if (isFlatpakRunValueFlag(arg) && j + 1 < tokens.size()) {
                ++j;
            }
            continue;
        }
        if (arg.startsWith(QLatin1Char('%'))) {
            return {};
        }
        const qsizetype slash = arg.indexOf(QLatin1Char('/'));
        return (slash > 0) ? arg.left(slash) : arg;
    }
    return {};
}

bool isGenericBinary(const QString& binLower) {
    static const QSet<QString> kGeneric = {
        QStringLiteral("sh"),
        QStringLiteral("bash"),
        QStringLiteral("zsh"),
        QStringLiteral("fish"),
        QStringLiteral("dash"),
        QStringLiteral("python"),
        QStringLiteral("python3"),
        QStringLiteral("perl"),
        QStringLiteral("ruby"),
        QStringLiteral("node"),
        QStringLiteral("java"),
        QStringLiteral("javaw"),
        QStringLiteral("env"),
        QStringLiteral("flatpak"),
        QStringLiteral("xdg-open"),
        QStringLiteral("dbus-daemon"),
        QStringLiteral("systemd"),
        QStringLiteral("sudo"),
        QStringLiteral("pkexec"),
        QStringLiteral("su"),
    };
    return kGeneric.contains(binLower);
}

void parseExecLine(const QString& execLine, QString& outExecBin, QString& outFlatpakId) {
    const QStringList tokens = splitExecTokens(execLine);
    int idx = 0;
    while (idx < tokens.size()) {
        const QString& tok = tokens[idx];
        if (isEnvAssignmentToken(tok)) {
            ++idx;
            continue;
        }
        const QString base = QFileInfo(tok).fileName().toLower();
        if (isWrapperCommand(base)) {
            ++idx;
            skipWrapperArgs(base, tokens, idx);
            continue;
        }
        if (base == QStringLiteral("flatpak")) {
            const QString fpId = extractFlatpakRunAppId(tokens, idx);
            if (!fpId.isEmpty()) {
                outFlatpakId = fpId;
                outExecBin = base;
                return;
            }
        }
        outExecBin = QFileInfo(tok).fileName();
        return;
    }
}

QSet<QString> parseCurrentDesktops() {
    QSet<QString> result;
    const QString raw = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    if (raw.trimmed().isEmpty()) {
        return result;
    }
    const QStringList parts = raw.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString norm = part.trimmed().toLower();
        if (!norm.isEmpty()) {
            result.insert(norm);
        }
    }
    return result;
}

QStringList parseDesktopListValue(const QString& value) {
    QStringList out;
    const QStringList parts = value.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString norm = part.trimmed().toLower();
        if (!norm.isEmpty()) {
            out.push_back(norm);
        }
    }
    return out;
}

bool isExcludedByDesktopEnv(const QStringList& onlyShowIn,
                            const QStringList& notShowIn,
                            const QSet<QString>& currentDesktops) {
    if (currentDesktops.isEmpty()) {
        return false;
    }
    if (!onlyShowIn.isEmpty()) {
        bool matched = false;
        for (const QString& d : onlyShowIn) {
            if (currentDesktops.contains(d)) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return true;
        }
    }
    for (const QString& d : notShowIn) {
        if (currentDesktops.contains(d)) {
            return true;
        }
    }
    return false;
}

} // namespace

QStringList DesktopEntryIndex::resolveApplicationDirectories() {
    const QString home = QDir::homePath();
    QString xdgDataHome = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    if (xdgDataHome.isEmpty()) {
        xdgDataHome = home + QStringLiteral("/.local/share");
    }

    QStringList candidates;
    // Kullanıcı katmanı önce taranır (sistem .desktop dosyalarını maskeleyebilsin)
    candidates.push_back(xdgDataHome + QStringLiteral("/applications"));
    candidates.push_back(xdgDataHome + QStringLiteral("/flatpak/exports/share/applications"));
    const QString defaultUserFlatpak =
        home + QStringLiteral("/.local/share/flatpak/exports/share/applications");
    if (defaultUserFlatpak != candidates.last()) {
        candidates.push_back(defaultUserFlatpak);
    }

    QString xdgDataDirs = qEnvironmentVariable("XDG_DATA_DIRS").trimmed();
    if (xdgDataDirs.isEmpty()) {
        xdgDataDirs = QStringLiteral("/usr/local/share:/usr/share");
    }
    const QStringList dataDirParts = xdgDataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString& rawDir : dataDirParts) {
        const QString dir = rawDir.trimmed();
        if (!dir.isEmpty()) {
            candidates.push_back(dir + QStringLiteral("/applications"));
        }
    }

    candidates.push_back(QStringLiteral("/var/lib/flatpak/exports/share/applications"));

    QStringList resolved;
    QSet<QString> seenCanonical;
    for (const QString& candidate : candidates) {
        const QFileInfo fi(candidate);
        if (!fi.exists() || !fi.isDir()) {
            continue;
        }
        const QString canonical = fi.canonicalFilePath();
        if (canonical.isEmpty() || seenCanonical.contains(canonical)) {
            continue;
        }
        seenCanonical.insert(canonical);
        resolved.push_back(canonical);
    }
    return resolved;
}

void DesktopEntryIndex::reload() {
    loadFromDirectories(resolveApplicationDirectories());
}

void DesktopEntryIndex::loadFromDirectories(const QStringList& dirs) {
    m_entries.clear();
    m_byDesktopIdLower.clear();
    m_byFlatpakIdLower.clear();
    m_byExecLower.clear();
    m_byWmClassLower.clear();
    m_anyIconByBinLower.clear();

    QSet<QString> seenRootDirs;
    QSet<QString> seenDesktopIds;
    const QSet<QString> currentDesktops = parseCurrentDesktops();

    for (const QString& dir : dirs) {
        const QFileInfo fi(dir);
        if (!fi.exists() || !fi.isDir()) {
            continue;
        }
        const QString canonicalRoot = fi.canonicalFilePath();
        if (canonicalRoot.isEmpty() || seenRootDirs.contains(canonicalRoot)) {
            continue;
        }
        seenRootDirs.insert(canonicalRoot);
        scanDirectory(canonicalRoot, seenDesktopIds, currentDesktops);
    }
    m_loaded = true;
}

void DesktopEntryIndex::scanDirectory(const QString& canonicalRoot,
                                      QSet<QString>& seenDesktopIds,
                                      const QSet<QString>& currentDesktops) {
    QSet<QString> visitedDirs;
    visitedDirs.insert(canonicalRoot);
    scanDirectoryRecursive(canonicalRoot, QString(), 0, visitedDirs, seenDesktopIds, currentDesktops);
}

void DesktopEntryIndex::scanDirectoryRecursive(const QString& currentDir,
                                               const QString& idPrefix,
                                               int depth,
                                               QSet<QString>& visitedDirs,
                                               QSet<QString>& seenDesktopIds,
                                               const QSet<QString>& currentDesktops) {
    const QDir dir(currentDir);
    const QFileInfoList entries = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
        QDir::Name);

    for (const QFileInfo& entry : entries) {
        if (entry.isDir()) {
            if (depth >= kMaxScanDepth) {
                continue;
            }
            const QString canonicalSub = entry.canonicalFilePath();
            if (canonicalSub.isEmpty() || visitedDirs.contains(canonicalSub)) {
                continue;
            }
            visitedDirs.insert(canonicalSub);
            scanDirectoryRecursive(canonicalSub,
                                   idPrefix + entry.fileName() + QLatin1Char('-'),
                                   depth + 1,
                                   visitedDirs,
                                   seenDesktopIds,
                                   currentDesktops);
            continue;
        }

        if (!entry.isFile()) {
            continue;
        }
        const QString fileName = entry.fileName();
        if (!fileName.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive)) {
            continue;
        }

        QString desktopId = idPrefix + fileName;
        desktopId.chop(8);
        if (desktopId.isEmpty()) {
            continue;
        }

        const QString desktopIdLower = desktopId.toLower();
        if (seenDesktopIds.contains(desktopIdLower)) {
            continue;
        }

        QFile file(entry.filePath());
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }

        QTextStream in(&file);
        bool inDesktopEntry = false;
        QString typeStr;
        QString nameDefault;
        QString nameTr;
        QString iconName;
        QString execLine;
        QString wmClass;
        QStringList onlyShowIn;
        QStringList notShowIn;
        bool hidden = false;
        bool noDisplay = false;
        bool terminal = false;

        while (!in.atEnd()) {
            const QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
                continue;
            }
            if (line.startsWith(QLatin1Char('['))) {
                if (inDesktopEntry) {
                    break;
                }
                inDesktopEntry = (line == QStringLiteral("[Desktop Entry]"));
                continue;
            }
            if (!inDesktopEntry) {
                continue;
            }

            const qsizetype eqPos = line.indexOf(QLatin1Char('='));
            if (eqPos <= 0) {
                continue;
            }
            const QString key = line.left(eqPos).trimmed();
            const QString val = line.mid(eqPos + 1).trimmed();

            if (key == QStringLiteral("Type")) {
                typeStr = val;
            } else if (key == QStringLiteral("Name")) {
                nameDefault = val;
            } else if (key == QStringLiteral("Name[tr]") || key == QStringLiteral("Name[tr_TR]")) {
                if (nameTr.isEmpty() || key == QStringLiteral("Name[tr]")) {
                    nameTr = val;
                }
            } else if (key == QStringLiteral("Icon")) {
                iconName = val;
            } else if (key == QStringLiteral("Exec")) {
                execLine = val;
            } else if (key == QStringLiteral("StartupWMClass")) {
                wmClass = val;
            } else if (key == QStringLiteral("Hidden")) {
                hidden = (val.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
            } else if (key == QStringLiteral("NoDisplay")) {
                noDisplay = (val.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
            } else if (key == QStringLiteral("Terminal")) {
                terminal = (val.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
            } else if (key == QStringLiteral("OnlyShowIn")) {
                onlyShowIn = parseDesktopListValue(val);
            } else if (key == QStringLiteral("NotShowIn")) {
                notShowIn = parseDesktopListValue(val);
            }
        }

        // Kullanıcı katmanındaki Hidden=true kaydı (Type=Application olmasa bile) sistem dosyasını maskeler
        if (hidden) {
            seenDesktopIds.insert(desktopIdLower);
            continue;
        }
        if (typeStr != QStringLiteral("Application")) {
            continue;
        }

        seenDesktopIds.insert(desktopIdLower);

        const bool excludedByDesktop = isExcludedByDesktopEnv(onlyShowIn, notShowIn, currentDesktops);
        const bool effectiveNoDisplay = noDisplay || terminal || excludedByDesktop;

        DesktopAppMeta meta;
        meta.desktopId = desktopId;
        meta.nameDefault = !nameDefault.isEmpty() ? nameDefault : desktopId;
        meta.nameTr = nameTr;
        meta.iconName = iconName;
        meta.startupWmClass = wmClass;
        meta.noDisplay = effectiveNoDisplay;
        meta.terminal = terminal;
        parseExecLine(execLine, meta.execBinary, meta.flatpakId);

        const int idx = static_cast<int>(m_entries.size());
        m_entries.push_back(meta);

        // Aşama 1'de scope:* fallback'ine düşmemesi için gizli/dışlanmış kayıtlar da desktopId
        // indeksinde noDisplay=true olarak tutulur; Exec/WMClass indeksine eklenmez.
        m_byDesktopIdLower.insert(desktopIdLower, idx);
        if (!meta.flatpakId.isEmpty()) {
            m_byFlatpakIdLower.insert(meta.flatpakId.toLower(), idx);
        }
        const QString execLower = meta.execBinary.toLower();
        const QString wmLower = meta.startupWmClass.toLower();
        if (!meta.iconName.isEmpty()) {
            if (!execLower.isEmpty() && !isGenericBinary(execLower)) {
                m_anyIconByBinLower.insert(execLower, meta.iconName);
            }
            if (!wmLower.isEmpty() && !isGenericBinary(wmLower)) {
                m_anyIconByBinLower.insert(wmLower, meta.iconName);
            }
            m_anyIconByBinLower.insert(desktopIdLower, meta.iconName);
        }
        if (!effectiveNoDisplay) {
            if (!execLower.isEmpty() && !isGenericBinary(execLower)) {
                m_byExecLower.insert(execLower, idx);
            }
            if (!wmLower.isEmpty() && !isGenericBinary(wmLower)) {
                m_byWmClassLower.insert(wmLower, idx);
            }
        }
    }
}

const DesktopAppMeta* DesktopEntryIndex::findByDesktopId(const QString& id) const {
    QString key = id.trimmed().toLower();
    if (key.endsWith(QStringLiteral(".desktop"))) {
        key.chop(8);
    }
    if (const auto it = m_byDesktopIdLower.find(key); it != m_byDesktopIdLower.end()) {
        return &m_entries[*it];
    }
    if (const auto it = m_byFlatpakIdLower.find(key); it != m_byFlatpakIdLower.end()) {
        return &m_entries[*it];
    }
    return nullptr;
}

const DesktopAppMeta* DesktopEntryIndex::findByProcess(const QString& comm,
                                                       const QString& exeBasename,
                                                       const QString& cmdline) const {
    const QString exeLower = exeBasename.toLower();
    const QString commLower = comm.toLower();

    if (!exeLower.isEmpty() && !isGenericBinary(exeLower)) {
        if (const auto it = m_byExecLower.find(exeLower); it != m_byExecLower.end()) {
            return &m_entries[*it];
        }
        if (const auto it = m_byWmClassLower.find(exeLower); it != m_byWmClassLower.end()) {
            return &m_entries[*it];
        }
    }

    if (!commLower.isEmpty() && !isGenericBinary(commLower)) {
        if (const auto it = m_byExecLower.find(commLower); it != m_byExecLower.end()) {
            return &m_entries[*it];
        }
        if (const auto it = m_byWmClassLower.find(commLower); it != m_byWmClassLower.end()) {
            return &m_entries[*it];
        }
    }

    if (!cmdline.isEmpty() &&
        (exeLower == QStringLiteral("flatpak") || commLower == QStringLiteral("flatpak"))) {
        const QStringList tokens = splitExecTokens(cmdline);
        for (int i = 0; i < tokens.size(); ++i) {
            const QString base = QFileInfo(tokens[i]).fileName().toLower();
            if (base == QStringLiteral("flatpak")) {
                const QString fpId = extractFlatpakRunAppId(tokens, i);
                if (!fpId.isEmpty()) {
                    if (const auto it = m_byFlatpakIdLower.constFind(fpId.toLower());
                        it != m_byFlatpakIdLower.cend()) {
                        const DesktopAppMeta& meta = m_entries[*it];
                        if (!meta.noDisplay) {
                            return &meta;
                        }
                    }
                }
                break;
            }
        }
    }

    return nullptr;
}

QString DesktopEntryIndex::findIconByProcessName(const QString& comm,
                                                 const QString& exeBasename) const {
    const QString exeLower = exeBasename.toLower();
    if (!exeLower.isEmpty()) {
        if (const auto it = m_anyIconByBinLower.constFind(exeLower);
            it != m_anyIconByBinLower.constEnd()) {
            return *it;
        }
    }
    const QString commLower = comm.toLower();
    if (!commLower.isEmpty()) {
        if (const auto it = m_anyIconByBinLower.constFind(commLower);
            it != m_anyIconByBinLower.constEnd()) {
            return *it;
        }
    }
    return {};
}

QString DesktopAppMeta::localizedName() const {
    if (currentLanguage() == Language::Turkish && !nameTr.isEmpty()) {
        return nameTr;
    }
    if (!nameDefault.isEmpty()) {
        return nameDefault;
    }
    return !nameTr.isEmpty() ? nameTr : desktopId;
}

} // namespace sysmon
