#include "models/SimpleListModels.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QStringList>

namespace
{

QString hostsFilePath()
{
#ifdef Q_OS_WIN
    const QString root = qEnvironmentVariable("SystemRoot", QStringLiteral("C:/Windows"));
    return root + QStringLiteral("/System32/drivers/etc/hosts");
#else
    return QStringLiteral("/etc/hosts");
#endif
}

} // namespace

QString hostnameFromHostsText(const QString &host, const QString &hostsText)
{
    const QHostAddress want(host);
    if (want.isNull())
    {
        return {};
    }
    const QStringList lines = hostsText.split(QLatin1Char('\n'));
    for (QString line : lines)
    {
        const int hash = line.indexOf(QLatin1Char('#'));
        if (hash >= 0)
        {
            line.truncate(hash);
        }
        const QStringList parts = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() < 2)
        {
            continue;
        }
        const QHostAddress addr(parts.at(0));
        if (addr.isNull() || addr != want)
        {
            continue;
        }
        for (int i = 1; i < parts.size(); ++i)
        {
            const QString name = parts.at(i);
            if (QHostAddress(name).isNull())
            {
                return name;
            }
        }
    }
    return {};
}

QString hostnameFromHostsFile(const QString &host)
{
    if (QHostAddress(host).isNull())
    {
        return {};
    }
    // Local file only. A DNS reverse lookup shares Qt's one resolver queue
    // and can sit there until the query times out.
    static QString cachedText;
    static QDateTime cachedMtime;
    static qint64 cachedSize = -2;
    const QFileInfo info(hostsFilePath());
    if (!info.exists())
    {
        return {};
    }
    if (cachedSize != info.size() || cachedMtime != info.lastModified())
    {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
        {
            return {};
        }
        cachedText = QString::fromUtf8(file.read(256 * 1024));
        cachedMtime = info.lastModified();
        cachedSize = info.size();
    }
    return hostnameFromHostsText(host, cachedText);
}
