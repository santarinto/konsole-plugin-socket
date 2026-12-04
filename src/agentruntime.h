// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QJsonObject>
#include <QString>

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
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
}
