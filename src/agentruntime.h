// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QString>

namespace AgentRuntime
{
bool ensureRoot(QString *path, QString *error);
void cleanupStaleEntries(const QString &rootPath);
}
