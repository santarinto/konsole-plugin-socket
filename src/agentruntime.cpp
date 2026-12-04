// SPDX-License-Identifier: GPL-3.0-or-later
#include "agentruntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <cerrno>
#include <csignal>
#include <unistd.h>

namespace AgentRuntime
{
namespace
{
bool removeEntry(const QFileInfo &entry)
{
    return QDir(entry.absoluteFilePath()).removeRecursively();
}

void cleanupEntry(const QFileInfo &entry)
{
    QFile metaFile(entry.absoluteFilePath() + QStringLiteral("/meta.json"));
    if (!metaFile.open(QIODevice::ReadOnly)) {
        removeEntry(entry);
        return;
    }

    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(metaFile.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        removeEntry(entry);
        return;
    }

    const qint64 konsolePid = document.object().value(QStringLiteral("konsolePid")).toInteger(-1);
    if (konsolePid <= 0 || konsolePid == QCoreApplication::applicationPid()) {
        removeEntry(entry);
        return;
    }

    errno = 0;
    if (::kill(static_cast<pid_t>(konsolePid), 0) == -1 && errno == ESRCH) {
        removeEntry(entry);
    }
}
}

bool ensureRoot(QString *path, QString *error)
{
    QString runtimePath = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtimePath.isEmpty()) {
        runtimePath = QStringLiteral("/run/user/%1").arg(QString::number(getuid()));
        const QFileInfo runtimeInfo(runtimePath);
        if (!runtimeInfo.exists() || !runtimeInfo.isDir() || runtimeInfo.ownerId() != getuid()) {
            *error = QStringLiteral("Каталог %1 отсутствует или принадлежит другому пользователю").arg(runtimePath);
            return false;
        }
    } else if (!QDir().mkpath(runtimePath)) {
        *error = QStringLiteral("Не удалось создать каталог %1").arg(runtimePath);
        return false;
    }

    const QString rootPath = runtimePath + QStringLiteral("/konsole-agent");
    if (!QDir(runtimePath).mkpath(rootPath)) {
        *error = QStringLiteral("Не удалось создать каталог %1").arg(rootPath);
        return false;
    }
    const QFileInfo rootInfo(rootPath);
    if (!rootInfo.isDir()) {
        *error = QStringLiteral("%1 не является каталогом").arg(rootPath);
        return false;
    }
    if (!QFile::setPermissions(rootPath, QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser)) {
        *error = QStringLiteral("Не удалось установить права 0700 на %1").arg(rootPath);
        return false;
    }

    *path = rootPath;
    return true;
}

void cleanupStaleEntries(const QString &rootPath)
{
    const auto entries = QDir(rootPath).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto &entry : entries) {
        cleanupEntry(entry);
    }
}
}
