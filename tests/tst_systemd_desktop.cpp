#include "core/DesktopEntryIndex.h"
#include "core/Lang.h"
#include "core/SystemdController.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

namespace {

class ScopedEnvVar {
public:
    explicit ScopedEnvVar(const char* name)
        : m_name(name)
        , m_wasSet(qEnvironmentVariableIsSet(name))
        , m_oldVal(qgetenv(name)) {}

    ~ScopedEnvVar() {
        if (m_wasSet) {
            qputenv(m_name, m_oldVal);
        } else {
            qunsetenv(m_name);
        }
    }

    void set(const QByteArray& value) { qputenv(m_name, value); }
    void unset() { qunsetenv(m_name); }

private:
    const char* m_name;
    bool m_wasSet{false};
    QByteArray m_oldVal;
};

} // namespace

using namespace sysmon;

class TestSystemdDesktop : public QObject {
    Q_OBJECT

private slots:
    void systemdActionWhitelist() {
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("start")));
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("stop")));
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("restart")));
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("reload")));
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("enable")));
        QVERIFY(SystemdController::isAllowedAction(QStringLiteral("disable")));

        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("mask")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("kill")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("daemon-reload")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("START")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("start --force")));
        QVERIFY(!SystemdController::isAllowedAction(QStringLiteral("--root=/tmp")));

        // Verify performAction rejects non-whitelisted actions cleanly without launching a process
        SystemdController controller;
        QSignalSpy spy(&controller, &SystemdController::actionFinished);
        controller.performAction(ServiceScope::User,
                                 QStringLiteral("example.service"),
                                 QStringLiteral("mask"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), false);
        QVERIFY(!spy.at(0).at(1).toString().isEmpty());
    }

    void systemdParseUnitFiles() {
        const QString sample = QStringLiteral(
            "sshd.service enabled\n"
            "bluetooth.service disabled\n"
            "multi-user.target static\n"
            "brokenline\n"
            "   \n");
        const auto units = SystemdController::parseUnitFilesOutput(sample);
        QCOMPARE(units.size(), 2);
        QCOMPARE(units[0].unitName, QStringLiteral("sshd.service"));
        QCOMPARE(units[0].unitFileState, QStringLiteral("enabled"));
        QCOMPARE(units[1].unitName, QStringLiteral("bluetooth.service"));
        QCOMPARE(units[1].unitFileState, QStringLiteral("disabled"));
    }

    void desktopEntryParsingLocalizationQuotesAndHidden() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(dir.filePath(fileName));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(content);
            f.close();
        };

        writeDesktop(QStringLiteral("sample-editor.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Sample Editor\n"
                     "Name[tr]=Örnek Düzenleyici\n"
                     "Icon=accessories-text-editor\n"
                     "Exec=env QT_QPA_PLATFORM=xcb \"/opt/My Suite/sample-editor-bin\" --open %U\n"
                     "StartupWMClass=SampleEditorWM\n"
                     "\n"
                     "[Desktop Action NewWindow]\n"
                     "Name=Should Not Overwrite Main Name\n");

        writeDesktop(QStringLiteral("single-quoted.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Quoted Tool\n"
                     "Exec='/usr/local/bin/quoted-tool' --flag\n"
                     "Icon=utilities-terminal\n");

        writeDesktop(QStringLiteral("hidden-app.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Hidden App\n"
                     "Exec=/usr/bin/hidden-bin\n"
                     "Hidden=true\n");

        writeDesktop(QStringLiteral("org.example.FlatDemo.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Flat Demo\n"
                     "Exec=flatpak run --branch=stable org.example.FlatDemo %u\n"
                     "Icon=org.example.FlatDemo\n");

        DesktopEntryIndex index;
        index.loadFromDirectories({dir.path()});
        QVERIFY(index.isLoaded());
        // Hidden=true entry must be excluded -> 3 entries
        QCOMPARE(index.entryCount(), 3);
        QVERIFY(index.findByDesktopId(QStringLiteral("hidden-app")) == nullptr);

        // Quoted Exec + env wrapper + localized Name / Name[tr] + [Desktop Action] boundary
        const DesktopAppMeta* editor = index.findByDesktopId(QStringLiteral("sample-editor"));
        QVERIFY(editor != nullptr);
        QCOMPARE(editor->execBinary, QStringLiteral("sample-editor-bin"));
        QCOMPARE(editor->iconName, QStringLiteral("accessories-text-editor"));
        QCOMPARE(editor->startupWmClass, QStringLiteral("SampleEditorWM"));

        setCurrentLanguage(Language::English);
        QCOMPARE(editor->localizedName(), QStringLiteral("Sample Editor"));
        setCurrentLanguage(Language::Turkish);
        QCOMPARE(editor->localizedName(), QStringLiteral("Örnek Düzenleyici"));
        setCurrentLanguage(Language::English);

        QCOMPARE(index.findByProcess(QStringLiteral("sample-editor-bin"),
                                     QStringLiteral("sample-editor-bin"),
                                     QString{}),
                 editor);

        // Single-quoted Exec
        const DesktopAppMeta* quoted = index.findByDesktopId(QStringLiteral("single-quoted"));
        QVERIFY(quoted != nullptr);
        QCOMPARE(quoted->execBinary, QStringLiteral("quoted-tool"));

        // Flatpak Exec
        const DesktopAppMeta* flat = index.findByDesktopId(QStringLiteral("org.example.FlatDemo"));
        QVERIFY(flat != nullptr);
        QCOMPARE(flat->flatpakId, QStringLiteral("org.example.FlatDemo"));
    }

    void execWrapperFlagsAndBoundarySafety() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(dir.filePath(fileName));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        writeDesktop(QStringLiteral("env-flags.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Env Flags\n"
                     "Exec=env -u WAYLAND_DISPLAY --unset=QT_QPA_PLATFORM FOO=bar /usr/bin/env-target %U\n");

        writeDesktop(QStringLiteral("nice-spaced.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Nice Spaced\n"
                     "Exec=nice -n 10 /usr/bin/nice-spaced-bin\n");

        writeDesktop(QStringLiteral("nice-compact.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Nice Compact\n"
                     "Exec=nice -n10 /usr/bin/nice-compact-bin\n");

        writeDesktop(QStringLiteral("chained-wrappers.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Chained\n"
                     "Exec=BAR=1 env -i -u DISPLAY ionice -c 2 -n 7 dbus-launch --exit-with-session /usr/bin/chained-bin\n");

        writeDesktop(QStringLiteral("dangling-env-flag.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Dangling Env\n"
                     "Exec=env -u\n");

        writeDesktop(QStringLiteral("dangling-nice-flag.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Dangling Nice\n"
                     "Exec=nice -n\n");

        DesktopEntryIndex index;
        index.loadFromDirectories({dir.path()});

        const auto* envFlags = index.findByDesktopId(QStringLiteral("env-flags"));
        QVERIFY(envFlags != nullptr);
        QCOMPARE(envFlags->execBinary, QStringLiteral("env-target"));

        const auto* niceSpaced = index.findByDesktopId(QStringLiteral("nice-spaced"));
        QVERIFY(niceSpaced != nullptr);
        QCOMPARE(niceSpaced->execBinary, QStringLiteral("nice-spaced-bin"));

        const auto* niceCompact = index.findByDesktopId(QStringLiteral("nice-compact"));
        QVERIFY(niceCompact != nullptr);
        QCOMPARE(niceCompact->execBinary, QStringLiteral("nice-compact-bin"));

        const auto* chained = index.findByDesktopId(QStringLiteral("chained-wrappers"));
        QVERIFY(chained != nullptr);
        QCOMPARE(chained->execBinary, QStringLiteral("chained-bin"));

        const auto* danglingEnv = index.findByDesktopId(QStringLiteral("dangling-env-flag"));
        QVERIFY(danglingEnv != nullptr);
        QVERIFY(danglingEnv->execBinary.isEmpty());

        const auto* danglingNice = index.findByDesktopId(QStringLiteral("dangling-nice-flag"));
        QVERIFY(danglingNice != nullptr);
        QVERIFY(danglingNice->execBinary.isEmpty());
    }

    void flatpakNoDisplayAndAppPathFalsePositiveGuard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(dir.filePath(fileName));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        writeDesktop(QStringLiteral("org.example.FlatVisible.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Flat Visible\n"
                     "Exec=flatpak run --branch=stable org.example.FlatVisible %u\n");

        writeDesktop(QStringLiteral("org.example.FlatHidden.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Flat Hidden\n"
                     "Exec=flatpak run org.example.FlatHidden\n"
                     "NoDisplay=true\n");

        DesktopEntryIndex index;
        index.loadFromDirectories({dir.path()});

        const auto* vis = index.findByDesktopId(QStringLiteral("org.example.FlatVisible"));
        QVERIFY(vis != nullptr);
        QVERIFY(!vis->noDisplay);

        // Legitimate flatpak run invocations match
        QCOMPARE(index.findByProcess(
                     QStringLiteral("flatpak"),
                     QStringLiteral("flatpak"),
                     QStringLiteral("/usr/bin/flatpak run --branch=stable org.example.FlatVisible --flag")),
                 vis);
        QCOMPARE(index.findByProcess(
                     QStringLiteral("flatpak"),
                     QStringLiteral("flatpak"),
                     QStringLiteral("flatpak run org.example.FlatVisible/x86_64/stable")),
                 vis);

        // Non-flatpak processes containing "/app/" and even the app ID string must NOT match
        QVERIFY(index.findByProcess(
                    QStringLiteral("python3"),
                    QStringLiteral("python3"),
                    QStringLiteral("python3 /home/user/projects/app/tool.py org.example.FlatVisible")) ==
                nullptr);
        QVERIFY(index.findByProcess(
                    QStringLiteral("vim"),
                    QStringLiteral("vim"),
                    QStringLiteral("vim /srv/app/org.example.FlatVisible.txt")) == nullptr);

        // Prefix substring or non-run subcommand must NOT match
        QVERIFY(index.findByProcess(
                    QStringLiteral("flatpak"),
                    QStringLiteral("flatpak"),
                    QStringLiteral("flatpak run org.example.FlatVisibleHelper")) == nullptr);
        QVERIFY(index.findByProcess(
                    QStringLiteral("flatpak"),
                    QStringLiteral("flatpak"),
                    QStringLiteral("flatpak update org.example.FlatVisible")) == nullptr);

        // NoDisplay=true Flatpak must stay marked noDisplay for Stage 1 rejection,
        // and must NEVER be returned by findByProcess
        const auto* hid = index.findByDesktopId(QStringLiteral("org.example.FlatHidden"));
        QVERIFY(hid != nullptr);
        QVERIFY(hid->noDisplay);
        QVERIFY(index.findByProcess(
                    QStringLiteral("flatpak"),
                    QStringLiteral("flatpak"),
                    QStringLiteral("/usr/bin/flatpak run org.example.FlatHidden")) == nullptr);
    }

    void terminalAndDesktopShowInFiltering() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeDesktop = [&](const QString& fileName, const QByteArray& content) {
            QFile f(dir.filePath(fileName));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        writeDesktop(QStringLiteral("htop.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Htop\n"
                     "Exec=/usr/bin/htop\n"
                     "Terminal=true\n");

        writeDesktop(QStringLiteral("kde-only.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=KDE Only\n"
                     "Exec=/usr/bin/kde-only-bin\n"
                     "OnlyShowIn=KDE;LXQt;\n");

        writeDesktop(QStringLiteral("gnome-ok.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=GNOME Ok\n"
                     "Exec=/usr/bin/gnome-ok-bin\n"
                     "OnlyShowIn=gnome;KDE;\n");

        writeDesktop(QStringLiteral("not-gnome.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Not GNOME\n"
                     "Exec=/usr/bin/not-gnome-bin\n"
                     "NotShowIn=GNOME;XFCE;\n");

        writeDesktop(QStringLiteral("not-kde.desktop"),
                     "[Desktop Entry]\n"
                     "Type=Application\n"
                     "Name=Not KDE\n"
                     "Exec=/usr/bin/not-kde-bin\n"
                     "NotShowIn=KDE;\n");

        ScopedEnvVar desktopEnv("XDG_CURRENT_DESKTOP");

        // 1. Active desktop = "ubuntu:GNOME"
        desktopEnv.set("ubuntu:GNOME");
        {
            DesktopEntryIndex index;
            index.loadFromDirectories({dir.path()});

            // Terminal=true -> marked noDisplay in desktopId index, excluded from findByProcess
            const auto* htop = index.findByDesktopId(QStringLiteral("htop"));
            QVERIFY(htop != nullptr);
            QVERIFY(htop->terminal);
            QVERIFY(htop->noDisplay);
            QVERIFY(index.findByProcess(QStringLiteral("htop"), QStringLiteral("htop"), {}) == nullptr);

            // OnlyShowIn=KDE;LXQt; -> excluded on ubuntu:GNOME
            const auto* kdeOnly = index.findByDesktopId(QStringLiteral("kde-only"));
            QVERIFY(kdeOnly != nullptr);
            QVERIFY(kdeOnly->noDisplay);
            QVERIFY(index.findByProcess(QStringLiteral("kde-only-bin"), QStringLiteral("kde-only-bin"), {}) ==
                    nullptr);

            // OnlyShowIn=gnome;KDE; -> case-insensitive match on ubuntu:GNOME
            const auto* gnomeOk = index.findByDesktopId(QStringLiteral("gnome-ok"));
            QVERIFY(gnomeOk != nullptr);
            QVERIFY(!gnomeOk->noDisplay);
            QCOMPARE(index.findByProcess(QStringLiteral("gnome-ok-bin"), QStringLiteral("gnome-ok-bin"), {}),
                     gnomeOk);

            // NotShowIn=GNOME;XFCE; -> excluded on ubuntu:GNOME
            const auto* notGnome = index.findByDesktopId(QStringLiteral("not-gnome"));
            QVERIFY(notGnome != nullptr);
            QVERIFY(notGnome->noDisplay);
            QVERIFY(index.findByProcess(QStringLiteral("not-gnome-bin"), QStringLiteral("not-gnome-bin"), {}) ==
                    nullptr);

            // NotShowIn=KDE; -> allowed on ubuntu:GNOME
            const auto* notKde = index.findByDesktopId(QStringLiteral("not-kde"));
            QVERIFY(notKde != nullptr);
            QVERIFY(!notKde->noDisplay);
            QCOMPARE(index.findByProcess(QStringLiteral("not-kde-bin"), QStringLiteral("not-kde-bin"), {}),
                     notKde);
        }

        // 2. Empty XDG_CURRENT_DESKTOP -> skip desktop restrictions safely, still exclude Terminal=true
        desktopEnv.unset();
        {
            DesktopEntryIndex index;
            index.loadFromDirectories({dir.path()});

            const auto* htop = index.findByDesktopId(QStringLiteral("htop"));
            QVERIFY(htop != nullptr);
            QVERIFY(htop->noDisplay);

            const auto* kdeOnly = index.findByDesktopId(QStringLiteral("kde-only"));
            QVERIFY(kdeOnly != nullptr);
            QVERIFY(!kdeOnly->noDisplay);
            QCOMPARE(index.findByProcess(QStringLiteral("kde-only-bin"), QStringLiteral("kde-only-bin"), {}),
                     kdeOnly);

            const auto* notGnome = index.findByDesktopId(QStringLiteral("not-gnome"));
            QVERIFY(notGnome != nullptr);
            QVERIFY(!notGnome->noDisplay);
            QCOMPARE(index.findByProcess(QStringLiteral("not-gnome-bin"), QStringLiteral("not-gnome-bin"), {}),
                     notGnome);
        }
    }

    void xdgDirsSymlinkLoopAndUserMasking() {
        QTemporaryDir root;
        QVERIFY(root.isValid());

        const QString userData = root.filePath(QStringLiteral("user_data"));
        const QString userApps = userData + QStringLiteral("/applications");
        const QString sysData = root.filePath(QStringLiteral("sys_data"));
        const QString sysApps = sysData + QStringLiteral("/applications");
        const QString sysSub = sysApps + QStringLiteral("/sub");
        QVERIFY(QDir().mkpath(userApps));
        QVERIFY(QDir().mkpath(sysSub));

        // Symlink alias to sys_data and a symlink loop inside sys_data/applications/sub/loop -> ..
        const QString aliasData = root.filePath(QStringLiteral("alias_sys_data"));
        QCOMPARE(::symlink(sysData.toUtf8().constData(), aliasData.toUtf8().constData()), 0);
        const QString loopLink = sysSub + QStringLiteral("/loop");
        QCOMPARE(::symlink("..", loopLink.toUtf8().constData()), 0);

        auto writeFile = [](const QString& path, const QByteArray& content) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(f.write(content), content.size());
            f.close();
        };

        // System entries
        writeFile(sysApps + QStringLiteral("/masked-hidden.desktop"),
                  "[Desktop Entry]\n"
                  "Type=Application\n"
                  "Name=System App Masked By Hidden\n"
                  "Exec=/usr/bin/masked-hidden-bin\n");

        writeFile(sysApps + QStringLiteral("/masked-nodisp.desktop"),
                  "[Desktop Entry]\n"
                  "Type=Application\n"
                  "Name=System App Masked By NoDisplay\n"
                  "Exec=/usr/bin/masked-nodisp-bin\n");

        writeFile(sysSub + QStringLiteral("/nested-app.desktop"),
                  "[Desktop Entry]\n"
                  "Type=Application\n"
                  "Name=Nested App\n"
                  "Exec=/usr/bin/nested-app-bin\n");

        // User-layer overrides: Hidden=true (without Type=Application) and NoDisplay=true
        writeFile(userApps + QStringLiteral("/masked-hidden.desktop"),
                  "[Desktop Entry]\n"
                  "Hidden=true\n");

        writeFile(userApps + QStringLiteral("/masked-nodisp.desktop"),
                  "[Desktop Entry]\n"
                  "Type=Application\n"
                  "Name=User Hidden NoDisplay\n"
                  "Exec=/usr/bin/masked-nodisp-bin\n"
                  "NoDisplay=true\n");

        ScopedEnvVar envHome("XDG_DATA_HOME");
        ScopedEnvVar envDirs("XDG_DATA_DIRS");

        // Duplicate + symlink alias + nonexistent + empty segments in XDG_DATA_DIRS
        const QString missingData = root.filePath(QStringLiteral("does_not_exist"));
        envHome.set(userData.toUtf8());
        envDirs.set((sysData + QLatin1Char(':') + aliasData + QLatin1Char(':') + sysData +
                     QStringLiteral("::") + missingData)
                        .toUtf8());

        const QStringList resolved = DesktopEntryIndex::resolveApplicationDirectories();
        const QString canonUserApps = QFileInfo(userApps).canonicalFilePath();
        const QString canonSysApps = QFileInfo(sysApps).canonicalFilePath();
        QVERIFY(!resolved.isEmpty());
        QCOMPARE(resolved.first(), canonUserApps);
        QCOMPARE(resolved.count(canonSysApps), 1);

        // Empty XDG_DATA_DIRS falls back cleanly without crashing
        envDirs.set("");
        (void)DesktopEntryIndex::resolveApplicationDirectories();

        // Load userApps first, then sysApps (with symlink loop and duplicate alias)
        DesktopEntryIndex index;
        index.loadFromDirectories({userApps, sysApps, aliasData + QStringLiteral("/applications")});
        QVERIFY(index.isLoaded());

        // User Hidden=true masked the system desktop entry completely
        QVERIFY(index.findByDesktopId(QStringLiteral("masked-hidden")) == nullptr);
        QVERIFY(index.findByProcess(
                    QStringLiteral("masked-hidden-bin"), QStringLiteral("masked-hidden-bin"), {}) ==
                nullptr);

        // User NoDisplay=true masked the system desktop entry as noDisplay=true
        const auto* maskedNoDisp = index.findByDesktopId(QStringLiteral("masked-nodisp"));
        QVERIFY(maskedNoDisp != nullptr);
        QVERIFY(maskedNoDisp->noDisplay);
        QVERIFY(index.findByProcess(
                    QStringLiteral("masked-nodisp-bin"), QStringLiteral("masked-nodisp-bin"), {}) ==
                nullptr);

        // Nested system entry was scanned cleanly without looping infinitely
        const auto* nested = index.findByDesktopId(QStringLiteral("sub-nested-app"));
        QVERIFY(nested != nullptr);
        QCOMPARE(nested->execBinary, QStringLiteral("nested-app-bin"));
        QCOMPARE(index.findByProcess(
                     QStringLiteral("nested-app-bin"), QStringLiteral("nested-app-bin"), {}),
                 nested);
    }
};

QTEST_MAIN(TestSystemdDesktop)
#include "tst_systemd_desktop.moc"
