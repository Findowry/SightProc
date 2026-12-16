#include "core/DesktopEntryIndex.h"
#include "core/Lang.h"
#include "core/SystemdController.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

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
};

QTEST_MAIN(TestSystemdDesktop)
#include "tst_systemd_desktop.moc"
