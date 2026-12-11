#include "deblistmodel.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

class PackageConflictTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void replacements_data();
    void replacements();

private:
    bool writeFile(const QString &path, const QByteArray &contents);
    bool run(const QString &program, const QStringList &arguments, const QByteArray &input = {});
    bool dpkg(const QStringList &arguments, const QByteArray &input = {});
    QString makePackage(const QString &name, const QString &fields, const QString &version = QStringLiteral("1.0"));

    QTemporaryDir m_workspace {QDir::currentPath() + "/package-conflicts-XXXXXX"};
    QString m_root;
    QByteArray m_output;
    std::unique_ptr<DebListModel> m_model;
};

bool PackageConflictTest::writeFile(const QString &path, const QByteArray &contents)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

bool PackageConflictTest::run(const QString &program, const QStringList &arguments, const QByteArray &input)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(10000)) {
        m_output = process.errorString().toUtf8();
        return false;
    }
    process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished();
        m_output = process.readAll();
        return false;
    }
    m_output = process.readAll();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

bool PackageConflictTest::dpkg(const QStringList &arguments, const QByteArray &input)
{
    // These data-only packages and the entire dpkg database live under the
    // temporary root. No host package database or privileged service is used.
    QStringList options {"--root=" + m_root, "--admindir=" + m_root + "/var/lib/dpkg",
                         "--log=" + m_root + "/dpkg.log", "--force-not-root", "--no-triggers"};
    options.append(arguments);
    return run(QStringLiteral("dpkg"), options, input);
}

QString PackageConflictTest::makePackage(const QString &name, const QString &fields, const QString &version)
{
    const QString directory = m_workspace.path() + "/packages/" + name;
    const QByteArray control = QString("Package: %1\nVersion: %2\nArchitecture: all\n"
                                       "Maintainer: GXDE Test <test@example.invalid>\n"
                                       "Description: isolated replacement fixture\n%3")
            .arg(name, version, fields).toUtf8();
    if (!writeFile(directory + "/DEBIAN/control", control)
            || !writeFile(directory + "/usr/share/gxde-installer-test/" + name, name.toUtf8()))
        return {};
    const QString archive = directory + ".deb";
    if (!run(QStringLiteral("dpkg-deb"), {"--build", "--root-owner-group", directory, archive}))
        return {};
    return archive;
}

void PackageConflictTest::initTestCase()
{
    QVERIFY(m_workspace.isValid());
    m_root = m_workspace.path() + "/root";
    const QString config = m_workspace.path() + "/apt.conf";
    const QByteArray settings = QString(
                "Dir \"%1\";\nDir::State \"%1/var/lib/apt\";\n"
                "Dir::State::status \"%1/var/lib/dpkg/status\";\n"
                "Dir::Cache \"%1/var/cache/apt\";\n"
                "Dir::Cache::pkgcache \"\";\nDir::Cache::srcpkgcache \"\";\n"
                "Dir::Etc \"%1/etc/apt\";\nDir::Log \"%1/var/log/apt\";\n"
                "APT::Architecture \"amd64\";\nAPT::Architectures {\"amd64\";};\n"
                "APT::Install-Recommends \"false\";\nAcquire::Languages \"none\";\n")
            .arg(m_root).toUtf8();
    QVERIFY(writeFile(config, settings));
    qputenv("APT_CONFIG", config.toUtf8());
    qputenv("DPKG_ROOT", m_root.toUtf8());
    qputenv("DPKG_ADMINDIR", (m_root + "/var/lib/dpkg").toUtf8());
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", ("unix:path=" + m_workspace.path() + "/no-system-bus").toUtf8());
}

void PackageConflictTest::init()
{
    QVERIFY(QDir(m_root).removeRecursively());
    QVERIFY(QDir(m_workspace.path() + "/packages").removeRecursively());
    for (const auto &directory : {"var/lib/dpkg/info", "var/lib/dpkg/updates", "var/lib/apt/lists/partial",
                                 "var/cache/apt/archives/partial", "etc/apt/apt.conf.d", "etc/apt/sources.list.d"})
        QVERIFY(QDir().mkpath(m_root + '/' + directory));
    QVERIFY(writeFile(m_root + "/var/lib/dpkg/status", {}));
    QVERIFY(writeFile(m_root + "/etc/apt/sources.list", {}));
    if (!m_model)
        m_model = std::make_unique<DebListModel>();
    else
        m_model->reset();
    // Complete asynchronous initialization before changing the fixture's dpkg database.
    m_model->packagesManager()->backend();
}

void PackageConflictTest::replacements_data()
{
    QTest::addColumn<QString>("installedFields");
    QTest::addColumn<QString>("incomingFields");
    QTest::addColumn<int>("expectedStatus");
    QTest::addColumn<QString>("extraName");
    QTest::addColumn<QString>("extraFields");
    QTest::addColumn<bool>("held");
    const auto add = [](const char *name, const QString &installed, const QString &incoming,
                        int expected, const QString &extraName = {}, const QString &extraFields = {}, bool held = false) {
        QTest::newRow(name) << installed << incoming << expected << extraName << extraFields << held;
    };
    const int replace = DebListModel::DependsAvailable;
    const int reject = DebListModel::DependsBreak;
    const int ready = DebListModel::DependsOk;
    add("forward-conflicts-replaces", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", replace);
    add("forward-breaks-replaces", {}, "Breaks: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", replace);
    add("reverse-conflicts-incoming-replaces", "Conflicts: wps-office\n", "Replaces: dummyapp-wps-office\n", replace);
    add("reverse-breaks-incoming-replaces", "Breaks: wps-office\n", "Replaces: dummyapp-wps-office\n", replace);
    add("reverse-conflicts-replaces", "Conflicts: wps-office\nReplaces: wps-office\n", {}, replace);
    add("reverse-breaks-replaces", "Breaks: wps-office\nReplaces: wps-office\n", {}, replace);
    add("bidirectional", "Conflicts: wps-office\nBreaks: wps-office\nReplaces: wps-office\n",
        "Conflicts: dummyapp-wps-office\nBreaks: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", replace);
    add("gxde-dummy-provider", "Provides: wps-office\nConflicts: wps-office\n", {}, replace);
    add("virtual-conflict", "Provides: office-suite\n", "Conflicts: office-suite\nReplaces: dummyapp-wps-office\n", replace);
    add("reverse-virtual-conflict", "Conflicts: office-suite\n", "Provides: office-suite\nReplaces: dummyapp-wps-office\n", replace);
    add("versioned-virtual-conflict", "Provides: office-suite (= 2.0)\n",
        "Conflicts: office-suite (>= 2.0)\nReplaces: dummyapp-wps-office\n", replace);
    add("unversioned-provider-not-versioned-conflict", "Provides: office-suite\n",
        "Conflicts: office-suite (>= 2.0)\nReplaces: dummyapp-wps-office\n", ready);
    add("versioned-replaces-match", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office (<< 2.0)\n", replace);
    add("versioned-replaces-mismatch", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office (<< 1.0)\n", reject);
    add("reverse-versioned-match", "Breaks: wps-office (>= 12.0)\nReplaces: wps-office (<< 13.0)\n", {}, replace);
    add("reverse-versioned-replaces-mismatch", "Conflicts: wps-office\nReplaces: wps-office (<< 12.0)\n", {}, reject);
    add("conflict-version-mismatch", {}, "Conflicts: dummyapp-wps-office (>= 2.0)\nReplaces: dummyapp-wps-office\n", ready);
    add("reverse-conflict-version-mismatch", "Conflicts: wps-office (<< 12.0)\n", {}, ready);
    add("replaces-only", {}, "Replaces: dummyapp-wps-office\n", ready);
    add("reverse-replaces-only", "Replaces: wps-office\n", {}, ready);
    add("genuine-forward-conflict", {}, "Conflicts: dummyapp-wps-office\n", reject);
    add("genuine-reverse-conflict", "Conflicts: wps-office\n", {}, reject);
    add("genuine-breaks", {}, "Breaks: dummyapp-wps-office\n", reject);
    add("virtual-whole-package-replacement", "Provides: office-suite\n",
        "Conflicts: office-suite\nReplaces: office-suite\n", replace);
    add("reverse-virtual-whole-package-replacement", "Conflicts: office-suite\nReplaces: office-suite\n",
        "Provides: office-suite\n", replace);
    add("bidirectional-virtual-replacement", "Provides: office-suite\nConflicts: office-suite\nReplaces: office-suite\n",
        "Provides: office-suite\nConflicts: office-suite\nReplaces: office-suite\n", replace);
    add("versioned-virtual-replaces-match", "Provides: office-suite (= 2.0)\n",
        "Conflicts: office-suite\nReplaces: office-suite (>= 2.0)\n", replace);
    add("versioned-virtual-replaces-mismatch", "Provides: office-suite (= 2.0)\n",
        "Conflicts: office-suite\nReplaces: office-suite (>= 3.0)\n", reject);
    add("unversioned-provider-not-versioned-replaces", "Provides: office-suite\n",
        "Conflicts: office-suite\nReplaces: office-suite (>= 2.0)\n", reject);
    add("virtual-replaces-only", "Provides: office-suite\n", "Replaces: office-suite\n", ready);
    add("reverse-virtual-replaces-only", "Replaces: office-suite\n", "Provides: office-suite\n", ready);
    add("all-virtual-providers-checked", "Provides: office-suite\n",
        "Conflicts: office-suite\nReplaces: dummyapp-wps-office\n", reject, "other-provider", "Provides: office-suite\n");
    add("essential-protected", "Essential: yes\n", "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", reject);
    add("protected-package", "Protected: yes\n", "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", reject);
    add("held-package", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n", reject, {}, {}, true);
    add("no-cascading-removals", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\n",
        reject, "consumer", "Depends: dummyapp-wps-office\n");
    add("incoming-needs-removed-package", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\nDepends: dummyapp-wps-office\n", reject);
    add("incoming-predepends-removed-package", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\nPre-Depends: dummyapp-wps-office\n", reject);
    add("dependency-alternative-survives", {}, "Conflicts: dummyapp-wps-office\nReplaces: dummyapp-wps-office\nDepends: dummyapp-wps-office | helper\n",
        replace, "helper", {});
}

void PackageConflictTest::replacements()
{
    QFETCH(QString, installedFields);
    QFETCH(QString, incomingFields);
    QFETCH(int, expectedStatus);
    QFETCH(QString, extraName);
    QFETCH(QString, extraFields);
    QFETCH(bool, held);
    const QString installed = makePackage("dummyapp-wps-office", installedFields);
    QVERIFY2(!installed.isEmpty(), m_output.constData());
    QVERIFY2(dpkg({"--install", installed}), m_output.constData());
    if (!extraName.isEmpty()) {
        const QString extra = makePackage(extraName, extraFields);
        QVERIFY2(!extra.isEmpty(), m_output.constData());
        QVERIFY2(dpkg({"--install", extra}), m_output.constData());
    }
    if (held)
        QVERIFY2(dpkg({"--set-selections"}, "dummyapp-wps-office hold\n"), m_output.constData());
    const QString incoming = makePackage("wps-office", incomingFields, "12.1.0.17885");
    QVERIFY2(!incoming.isEmpty(), m_output.constData());

    auto *manager = m_model->packagesManager();
    manager->reset();
    auto archive = std::make_shared<QApt::DebFile>(incoming);
    QVERIFY(archive->isValid());
    m_model->appendPackage(archive);
    QCOMPARE(m_model->data(m_model->first(), DebListModel::PackageDependsStatusRole).toInt(), expectedStatus);
    // Merely inspecting a package must not leave the backend marked for changes.
    QVERIFY(!manager->backend()->areChangesMarked());

    if (expectedStatus == DebListModel::DependsBreak) {
        QVERIFY(m_model->data(m_model->first(), DebListModel::PackageFailReasonRole).toString()
                .startsWith("Broken Dependencies: "));
        QVERIFY(manager->backend()->package("dummyapp-wps-office")->isInstalled());
        return;
    }

    if (expectedStatus == DebListModel::DependsAvailable) {
        const auto plan = manager->preparePackageChanges(0);
        QVERIFY2(plan.is_ok(), qPrintable(plan.unwrap()));
        QStringList removals;
        for (auto *package : manager->backend()->availablePackages()) {
            if (package->state() & QApt::Package::ToRemove)
                removals.append(package->name());
        }
        QCOMPARE(removals, QStringList {"dummyapp-wps-office"});
        QVERIFY(!manager->backend()->isBroken());
        // Execute the same removal-before-install ordering as the two QApt
        // transactions, using real dpkg confined to the data-only test root.
        QVERIFY2(dpkg({"--remove", "dummyapp-wps-office"}), m_output.constData());
    }
    QVERIFY2(dpkg({"--install", incoming}), m_output.constData());
    manager->resetPackageDependsStatus(0);
    QCOMPARE(manager->packageDependsStatus(0).status, DebListModel::DependsOk);
    QVERIFY(manager->backend()->package("wps-office")->isInstalled());
    auto *dummy = manager->backend()->package("dummyapp-wps-office");
    QCOMPARE(dummy && dummy->isInstalled(), expectedStatus == DebListModel::DependsOk);
}

QTEST_GUILESS_MAIN(PackageConflictTest)
#include "packageconflicttest.moc"
