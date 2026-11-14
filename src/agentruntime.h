#pragma once

#include <QString>

namespace AgentRuntime
{
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
}
