// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace AgentRuntime
{
/// Discovery directory name: readable session base plus a unique short hash.
QString sessionDirectoryName(const QString &base, const QString &hash);
/// Safe directory base for runtimeRoot: slug capped at 32 chars and to the
/// remaining Unix socket path budget (runtimeRoot/<base>-<hash>/out), no leading
/// dots/dashes, and a base that would shadow an identity becomes "session".
/// Returns an empty string when the runtime path cannot fit even one-char base.
QString sessionDirectoryBase(const QString &base, const QString &runtimeRoot);
/// Random 8-hex-character token for one enabled-socket lifetime's directory.
QString createDirectoryHash();
/// New opaque identifier of one enabled-socket lifetime.
QString createInstanceId();
/// UTC ISO-8601 timestamp of the current moment.
QString currentStartedAt();
/// Identity of a discovery entry: the instance id, or a legacy fallback.
QString instanceIdentity(const QJsonObject &metadata);
/// Lowercase ASCII slug safe for a directory or JSON name; may be empty.
QString slugify(const QString &text, int maxLength = 48);
/// True for names that would collide with a directory name, a session id or an
/// instance id (pure numbers, legacy <pid>-<id>, UUID or <base>-<8-hex-hash>).
bool isReservedSessionName(const QString &name);
/// Auto name base: the cwd's last component, else the title, else "session".
QString preferredSessionName(const QString &cwd, const QString &title);
/// First free name among the live sessions: base, base-2, base-3, ...
QString uniqueSessionName(const QString &rootPath, const QString &base, const QString &ownDirectoryName);
/// Explicit discovery label: trimmed, non-empty, bounded and free of control,
/// bidi-mark, override or line/paragraph separator characters; otherwise returns an empty string.
QString normalizeLabel(const QString &value);
/// Read optional explicit labels (project, role, agent) from KONSOLE_AGENT_PROJECT,
/// KONSOLE_AGENT_ROLE and KONSOLE_AGENT_AGENT in the session environment, falling
/// back to `fallback` only for keys absent from the session environment.
QJsonObject labelsFromEnvironment(const QStringList &environment, QHash<QString, QString> fallback = {});
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
/// English animal names offered for human-readable tab titles, in allocation order.
QStringList animalNames();
/// First name not in `used`: the animals in order, then "<animal>-2", "<animal>-3", ...
QString nextAnimalName(const QSet<QString> &used);
}
