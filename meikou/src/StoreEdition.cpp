#include "StoreEdition.hpp"

#include <QDir>
#include <QFileInfo>

#ifdef _WIN32
#include <windows.h>
#include <appmodel.h>
#endif

namespace meikou {

#ifdef _WIN32
namespace {

QString PackageFamily()
{
	wchar_t name[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {};
	UINT32 len = PACKAGE_FAMILY_NAME_MAX_LENGTH + 1;
	// 不是用套件安裝的程式會得到 APPMODEL_ERROR_NO_PACKAGE
	if (GetCurrentPackageFamilyName(&len, name) != ERROR_SUCCESS)
		return QString();
	return QString::fromWCharArray(name);
}

const QString &Family()
{
	static const QString family = PackageFamily();
	return family;
}

} // namespace

bool IsStoreEdition()
{
	return !Family().isEmpty();
}

QString ShellPath(const QString &path)
{
	if (!IsStoreEdition())
		return path;
	const QString local = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
	const QString roaming = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"));
	const QString full = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
	const QString cache = local + QStringLiteral("/Packages/") + Family() + QStringLiteral("/LocalCache/");
	auto moved = [&](const QString &base, const QString &name) {
		if (base.isEmpty() || !full.startsWith(base + u'/', Qt::CaseInsensitive))
			return QString();
		const QString real = cache + name + full.mid(base.size());
		return QFileInfo::exists(real) ? real : QString();
	};
	for (const QString &real : {moved(roaming, QStringLiteral("Roaming")), moved(local, QStringLiteral("Local"))})
		if (!real.isEmpty())
			return real;
	return path;
}

#else

bool IsStoreEdition()
{
	return false;
}

QString ShellPath(const QString &path)
{
	return path;
}

#endif

} // namespace meikou
