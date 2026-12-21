// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentruntime.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QUuid>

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

bool processAlive(qint64 pid)
{
    if (pid <= 0) {
        return false;
    }
    errno = 0;
    return ::kill(static_cast<pid_t>(pid), 0) != -1 || errno != ESRCH;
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

    if (!processAlive(konsolePid)) {
        removeEntry(entry);
    }
}

constexpr qsizetype directoryHashLength = 8;
// Linux sockaddr_un.sun_path is 108 bytes including the terminating NUL.
constexpr qsizetype maxUnixSocketPathBytes = 107;
// "/out" is the longer of the two socket suffixes ("/in" is shorter).
constexpr qsizetype socketPathSuffixBytes = 4;

bool isReservedIdentityName(const QString &name)
{
    static const QRegularExpression directoryName(QStringLiteral("^\\d+-\\d+$"));
    static const QRegularExpression number(QStringLiteral("^\\d+$"));
    static const QRegularExpression uuid(
        QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return directoryName.match(name).hasMatch() || number.match(name).hasMatch() || uuid.match(name).hasMatch();
}
}

QString sessionDirectoryName(const QString &base, const QString &hash)
{
    return QStringLiteral("%1-%2").arg(base, hash);
}

QString sessionDirectoryBase(const QString &base, const QString &runtimeRoot)
{
    const qsizetype rootBytes = QFile::encodeName(runtimeRoot).size();
    // runtimeRoot + "/" + base + "-" + hash + "/out"
    const qsizetype overhead = 1 + 1 + directoryHashLength + socketPathSuffixBytes;
    const qsizetype maxBaseBytes = maxUnixSocketPathBytes - rootBytes - overhead;
    if (maxBaseBytes < 1) {
        return {};
    }
    const int maxBaseLength = static_cast<int>(qMin<qsizetype>(32, maxBaseBytes));
    const auto fallback = [maxBaseLength]() {
        return slugify(QStringLiteral("session"), maxBaseLength);
    };

    QString result = slugify(base);
    while (result.startsWith(QLatin1Char('.')) || result.startsWith(QLatin1Char('-'))) {
        result.remove(0, 1);
    }
    if (result.isEmpty() || isReservedIdentityName(result)) {
        return fallback();
    }
    result = slugify(result, maxBaseLength);
    if (result.isEmpty() || isReservedIdentityName(result)) {
        return fallback();
    }
    return result;
}

QString createDirectoryHash()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).left(directoryHashLength).toLower();
}

QString createInstanceId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString currentStartedAt()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString instanceIdentity(const QJsonObject &metadata)
{
    const QString instanceId = metadata.value(QStringLiteral("instanceId")).toString();
    if (!instanceId.isEmpty()) {
        return instanceId;
    }
    // Older plugins wrote no instanceId. The Konsole pid is the best identity
    // they have: a reused directory after a restart belongs to another process.
    const qint64 konsolePid = metadata.value(QStringLiteral("konsolePid")).toInteger(-1);
    return QStringLiteral("legacy-pid:%1").arg(konsolePid);
}

QString slugify(const QString &text, int maxLength)
{
    QString result;
    result.reserve(text.size());
    bool pendingDash = false;
    for (const QChar character : text) {
        const ushort code = character.unicode();
        const bool alpha = (code >= 'a' && code <= 'z') || (code >= 'A' && code <= 'Z');
        const bool digit = code >= '0' && code <= '9';
        if (alpha || digit || code == '.' || code == '_') {
            if (pendingDash && !result.isEmpty()) {
                result.append(QLatin1Char('-'));
            }
            pendingDash = false;
            result.append(character.toLower());
        } else {
            pendingDash = true;
        }
    }
    if (result.size() > maxLength) {
        result.truncate(maxLength);
        while (result.endsWith(QLatin1Char('-'))) {
            result.chop(1);
        }
    }
    // "." and ".." are directory entries, not names.
    if (result == QLatin1String(".") || result == QLatin1String("..")) {
        return {};
    }
    return result;
}

bool isReservedSessionName(const QString &name)
{
    static const QRegularExpression hashedDirectory(
        QStringLiteral("^[a-z0-9_][a-z0-9._-]{0,31}-[0-9a-f]{8}$"));
    return isReservedIdentityName(name) || hashedDirectory.match(name).hasMatch();
}

QString preferredSessionName(const QString &cwd, const QString &title)
{
    QString base = cwd.isEmpty() ? QString() : slugify(QFileInfo(cwd).fileName());
    if (base.isEmpty()) {
        base = slugify(title);
    }
    if (base.isEmpty()) {
        base = QStringLiteral("session");
    }
    return base;
}

QString uniqueSessionName(const QString &rootPath, const QString &base, const QString &ownDirectoryName)
{
    QStringList taken;
    const auto entries = QDir(rootPath).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto &entry : entries) {
        if (entry.fileName() == ownDirectoryName) {
            continue;
        }
        QFile metaFile(entry.absoluteFilePath() + QStringLiteral("/meta.json"));
        if (!metaFile.open(QIODevice::ReadOnly)) {
            continue;
        }
        const auto document = QJsonDocument::fromJson(metaFile.readAll());
        if (!document.isObject()) {
            continue;
        }
        const auto metadata = document.object();
        if (!processAlive(metadata.value(QStringLiteral("konsolePid")).toInteger(-1))) {
            continue;
        }
        // Another live directory name is an identity too: a human name must
        // not resolve to it through the directory-first lookup.
        taken.append(entry.fileName());
        const QString name = metadata.value(QStringLiteral("name")).toString();
        if (!name.isEmpty()) {
            taken.append(name);
        }
    }

    // Keep the name out of the identity namespace. A bare numeric suffix would
    // not help ("7" -> "7-2" is still a directory-name shape), so a reserved
    // base gets a word first: "7" -> "7-session", "1234-1" -> "1234-1-session".
    QString stem = base;
    if (isReservedSessionName(stem)) {
        stem += QStringLiteral("-session");
    }
    QString candidate = stem;
    int suffix = 2;
    while (taken.contains(candidate)) {
        candidate = QStringLiteral("%1-%2").arg(stem).arg(suffix++);
    }
    return candidate;
}

QString normalizeLabel(const QString &value)
{
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 128) {
        return {};
    }
    for (const QChar character : trimmed) {
        const ushort code = character.unicode();
        if (code < 0x20 || (code >= 0x7f && code <= 0x9f) || code == 0x061c || code == 0x200e || code == 0x200f
            || code == 0x2028 || code == 0x2029 || (code >= 0x202a && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069)) {
            return {};
        }
    }
    return trimmed;
}

QJsonObject labelsFromEnvironment(const QStringList &environment, QHash<QString, QString> fallback)
{
    struct LabelSpec {
        const char *key;
        const char *variable;
    };
    static constexpr LabelSpec specs[] = {
        {"project", "KONSOLE_AGENT_PROJECT"},
        {"role", "KONSOLE_AGENT_ROLE"},
        {"agent", "KONSOLE_AGENT_AGENT"},
    };

    QJsonObject labels;
    for (const auto &spec : specs) {
        const QString variable = QString::fromLatin1(spec.variable);
        const QString prefix = variable + QLatin1Char('=');
        bool present = false;
        QString raw;
        for (const QString &entry : environment) {
            if (entry.startsWith(prefix)) {
                raw = entry.mid(prefix.size());
                present = true;
                break;
            }
        }
        if (!present) {
            raw = fallback.value(variable);
        }
        const QString normalized = normalizeLabel(raw);
        if (!normalized.isEmpty()) {
            labels.insert(QString::fromLatin1(spec.key), normalized);
        }
    }
    return labels;
}

bool ensureRoot(QString *path, QString *error)
{
    QString runtimePath = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtimePath.isEmpty()) {
        runtimePath = QStringLiteral("/run/user/%1").arg(QString::number(getuid()));
        const QFileInfo runtimeInfo(runtimePath);
        if (!runtimeInfo.exists() || !runtimeInfo.isDir() || runtimeInfo.ownerId() != getuid()) {
            *error = QStringLiteral("Directory %1 is missing or owned by another user").arg(runtimePath);
            return false;
        }
    } else if (!QDir().mkpath(runtimePath)) {
        *error = QStringLiteral("Failed to create directory %1").arg(runtimePath);
        return false;
    }

    const QString rootPath = runtimePath + QStringLiteral("/konsole-agent");
    if (!QDir(runtimePath).mkpath(rootPath)) {
        *error = QStringLiteral("Failed to create directory %1").arg(rootPath);
        return false;
    }
    const QFileInfo rootInfo(rootPath);
    if (!rootInfo.isDir()) {
        *error = QStringLiteral("%1 is not a directory").arg(rootPath);
        return false;
    }
    if (!QFile::setPermissions(rootPath, QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser)) {
        *error = QStringLiteral("Failed to set permissions 0700 on %1").arg(rootPath);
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

QStringList animalNames()
{
    return QStringList{
        QStringLiteral("fox"),     QStringLiteral("owl"),    QStringLiteral("lynx"),   QStringLiteral("wolf"),
        QStringLiteral("bear"),    QStringLiteral("deer"),   QStringLiteral("hare"),   QStringLiteral("crow"),
        QStringLiteral("raven"),   QStringLiteral("finch"),  QStringLiteral("otter"),  QStringLiteral("badger"),
        QStringLiteral("mole"),    QStringLiteral("vole"),   QStringLiteral("shrew"),  QStringLiteral("stoat"),
        QStringLiteral("weasel"),  QStringLiteral("mink"),   QStringLiteral("lark"),   QStringLiteral("wren"),
        QStringLiteral("robin"),   QStringLiteral("heron"),  QStringLiteral("crane"),  QStringLiteral("ibis"),
        QStringLiteral("kite"),    QStringLiteral("hawk"),   QStringLiteral("falcon"), QStringLiteral("kestrel"),
        QStringLiteral("merlin"),  QStringLiteral("buzzard"), QStringLiteral("harrier"), QStringLiteral("osprey"),
    };
}

QString nextAnimalName(const QSet<QString> &used)
{
    const QStringList animals = animalNames();
    for (const QString &animal : animals) {
        if (!used.contains(animal)) {
            return animal;
        }
    }
    for (int suffix = 2;; ++suffix) {
        for (const QString &animal : animals) {
            const QString candidate = QStringLiteral("%1-%2").arg(animal).arg(suffix);
            if (!used.contains(candidate)) {
                return candidate;
            }
        }
    }
}
}
