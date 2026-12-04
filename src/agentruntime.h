// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

namespace AgentRuntime
{
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
}
