#include "packageconflictresolver.h"

#include <QScopeGuard>

namespace {
bool versionMatches(const QString &version, const QApt::DependencyInfo &relation)
{
    if (relation.packageVersion().isEmpty())
        return true;
    // An unversioned Provides cannot satisfy a versioned relationship.
    if (version.isEmpty())
        return false;

    const int comparison = QApt::Package::compareVersion(version, relation.packageVersion());
    switch (relation.relationType()) {
    case QApt::LessOrEqual:    return comparison <= 0;
    case QApt::GreaterOrEqual: return comparison >= 0;
    case QApt::LessThan:       return comparison < 0;
    case QApt::GreaterThan:    return comparison > 0;
    case QApt::Equals:         return comparison == 0;
    case QApt::NotEqual:       return comparison != 0;
    default:                  return true;
    }
}

bool isProtected(const QApt::Package &package)
{
    return (package.state() & (QApt::Package::IsImportant | QApt::Package::Held
                              | QApt::Package::IsManuallyHeld))
            || package.controlField(QStringLiteral("Protected")) == QLatin1String("yes")
            || package.controlField(QStringLiteral("Status")).startsWith(QLatin1String("hold "));
}
}

PackageConflictResolver::PackageConflictResolver(QApt::Backend &backend)
    : m_backend(backend)
{
    for (auto *package : backend.availablePackages()) {
        if (package->isInstalled())
            m_installed.append({package, packageInfo(*package)});
    }
}

PackageConflictResolver::PackageInfo PackageConflictResolver::packageInfo(const QApt::Package &package)
{
    return {package.name(), package.version(), package.architecture(), package.conflicts(),
            package.breaks(), package.replaces(), package.providesListEnhance()};
}

QString PackageConflictResolver::packageKey(const PackageInfo &package) const
{
    // APT stores Architecture: all packages under the native architecture.
    return package.name + ':' + (package.architecture == QLatin1String("all")
                                 ? m_backend.nativeArchitecture() : package.architecture);
}

bool PackageConflictResolver::matches(const QList<QApt::DependencyItem> &relations,
                                     const PackageInfo &target, bool matchProvides) const
{
    for (const auto &group : relations) {
        for (const auto &relation : group) {
            const QString arch = relation.multiArchAnnotation();
            if (!arch.isEmpty() && arch != QLatin1String("any")) {
                const QString requiredArch = arch == QLatin1String("native")
                        ? m_backend.nativeArchitecture() : arch;
                if (target.architecture != QLatin1String("all") && requiredArch != target.architecture)
                    continue;
            }

            if (relation.packageName() == target.name && versionMatches(target.version, relation))
                return true;
            if (matchProvides) {
                const auto provider = target.provides.constFind(relation.packageName());
                if (provider != target.provides.cend() && versionMatches(provider.value(), relation))
                    return true;
            }
        }
    }
    return false;
}

Result<QString> PackageConflictResolver::check(const QApt::DebFile &package, QStringList &removals) const
{
    PackageInfo info {package.packageName(), package.version(), package.architecture(),
                      package.conflicts(), package.breaks(), package.replaces(), {}};
    const auto provides = QApt::DependencyInfo::parseDepends(package.controlField(QStringLiteral("Provides")), QApt::Depends);
    for (const auto &group : provides)
        for (const auto &provider : group)
            info.provides.insert(provider.packageName(), provider.packageVersion());
    return check(info, removals);
}

Result<QString> PackageConflictResolver::check(const QApt::Package &package) const
{
    QStringList removals;
    const auto result = check(packageInfo(package), removals);
    if (!result.is_ok())
        return result;
    // Repository dependencies are installed separately from the local archive.
    // Do not allow their resolver to introduce an unplanned removal.
    if (!removals.isEmpty())
        return Result<QString>::err(removals.first());
    return result;
}

Result<QString> PackageConflictResolver::check(const PackageInfo &package, QStringList &removals) const
{
    removals.clear();
    for (const auto &installed : m_installed) {
        if (installed.package->state() & QApt::Package::ToRemove)
            continue;
        const auto &other = installed.info;
        if (package.name == other.name && packageKey(package) == packageKey(other))
            continue;

        const bool conflicts = matches(package.conflicts, other, true)
                || matches(package.breaks, other, true)
                || matches(other.conflicts, package, true)
                || matches(other.breaks, package, true);
        if (!conflicts)
            continue;

        // With a whole-package conflict, Replaces can name a virtual package
        // (Debian Policy 7.6.2). Replaces alone must not cause removals.
        // Dummy providers are the reverse case: the installed placeholder
        // Provides and Conflicts with the real package being installed,
        // without knowing its future metadata.
        const bool replaces = matches(package.replaces, other, true)
                || matches(other.replaces, package, true)
                || other.provides.contains(package.name);
        if (!replaces || isProtected(*installed.package))
            return Result<QString>::err(other.name);
        removals.append(packageKey(other));
    }
    return Result<QString>::ok(QString());
}

Result<QString> PackageConflictResolver::checkRemovals(const QStringList &removals) const
{
    for (auto *package : m_backend.availablePackages()) {
        if (!(package->state() & (QApt::Package::ToRemove | QApt::Package::ToPurge)))
            continue;
        const QString key = package->name() + ':' + (package->architecture() == QLatin1String("all")
                            ? m_backend.nativeArchitecture() : package->architecture());
        if (!removals.contains(key) || isProtected(*package))
            return Result<QString>::err(package->name());
    }
    if (m_backend.isBroken()) {
        for (auto *package : m_backend.availablePackages()) {
            if (package->wouldBreak())
                return Result<QString>::err(package->name());
        }
    }
    return Result<QString>::ok(QString());
}

Result<QString> PackageConflictResolver::markRemovals(const QStringList &removals) const
{
    if (removals.isEmpty())
        return Result<QString>::ok(QString());

    const auto before = m_backend.currentCacheState();
    bool keep = false;
    const auto restore = qScopeGuard([&] {
        if (!keep)
            m_backend.restoreCacheState(before);
    });
    for (const auto &name : removals) {
        auto *package = m_backend.package(name);
        if (!package || !package->isInstalled() || isProtected(*package))
            return Result<QString>::err(name);
        m_backend.markPackageForRemoval(name);
    }

    for (const auto &name : removals) {
        if (!(m_backend.package(name)->state() & QApt::Package::ToRemove))
            return Result<QString>::err(name);
    }

    const auto result = checkRemovals(removals);
    if (!result.is_ok())
        return result;

    // APT may resolve a removal by changing other packages. The preliminary
    // transaction must be safe on its own, before the local .deb is unpacked.
    const auto changes = m_backend.stateChanges(before, {});
    for (const auto &packages : changes) {
        for (auto *package : packages) {
            if (!(package->state() & QApt::Package::ToRemove))
                return Result<QString>::err(package->name());
        }
    }
    keep = true;
    return Result<QString>::ok(QString());
}
