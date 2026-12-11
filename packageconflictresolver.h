#ifndef PACKAGECONFLICTRESOLVER_H
#define PACKAGECONFLICTRESOLVER_H

#include "result.h"

#include <QApt/Backend>
#include <QApt/DebFile>
#include <QMap>

class PackageConflictResolver
{
public:
    explicit PackageConflictResolver(QApt::Backend &backend);

    Result<QString> check(const QApt::DebFile &package, QStringList &removals) const;
    Result<QString> check(const QApt::Package &package) const;
    Result<QString> markRemovals(const QStringList &removals) const;
    Result<QString> checkRemovals(const QStringList &removals) const;

private:
    struct PackageInfo {
        QString name;
        QString version;
        QString architecture;
        QList<QApt::DependencyItem> conflicts;
        QList<QApt::DependencyItem> breaks;
        QList<QApt::DependencyItem> replaces;
        QMap<QString, QString> provides;
    };
    struct InstalledPackage {
        QApt::Package *package;
        PackageInfo info;
    };

    static PackageInfo packageInfo(const QApt::Package &package);
    bool matches(const QList<QApt::DependencyItem> &relations,
                 const PackageInfo &target, bool matchProvides = false) const;
    Result<QString> check(const PackageInfo &package, QStringList &removals) const;
    QString packageKey(const PackageInfo &package) const;

    QApt::Backend &m_backend;
    QList<InstalledPackage> m_installed;
};

#endif
