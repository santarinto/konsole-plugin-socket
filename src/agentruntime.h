// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace AgentRuntime
{
/// Directory name of one enabled session: unique per Konsole process.
QString sessionDirectoryName(qint64 konsolePid, int sessionId);
/// New opaque identifier of one enabled-socket lifetime.
QString createInstanceId();
/// UTC ISO-8601 timestamp of the current moment.
QString currentStartedAt();
/// Identity of a discovery entry: the instance id, or a legacy fallback.
QString instanceIdentity(const QJsonObject &metadata);
/// Lowercase ASCII slug safe for a directory or JSON name; may be empty.
QString slugify(const QString &text, int maxLength = 48);
/// True for names that would collide with a directory name, a session id or an
/// instance id (pure numbers, <pid>-<id>, UUID).
bool isReservedSessionName(const QString &name);
/// Auto name base: the cwd's last component, else the title, else "session".
QString preferredSessionName(const QString &cwd, const QString &title);
/// First free name among the live sessions: base, base-2, base-3, ...
QString uniqueSessionName(const QString &rootPath, const QString &base, const QString &ownDirectoryName);
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
/// English animal names offered for human-readable tab titles, in allocation order.
QStringList animalNames();
/// First name not in `used`: the animals in order, then "<animal>-2", "<animal>-3", ...
QString nextAnimalName(const QSet<QString> &used);
}
