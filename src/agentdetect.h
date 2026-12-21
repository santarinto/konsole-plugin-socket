// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace AgentRuntime
{
struct AgentDescriptor {
    QString slug;
    QString displayName;
    QString iconName;
};

/// Supported agent CLIs in matching priority order.
const QList<AgentDescriptor> &supportedAgents();
const AgentDescriptor *agentDescriptor(const QString &slug);
QString agentIconName(const QString &slug);
QString agentDisplayName(const QString &slug);

/// One row of /proc, or a synthetic row in unit tests.
struct ProcessEntry {
    qint64 pid = 0;
    qint64 parentPid = 0;
    qint64 processGroup = 0;
    qint64 foregroundGroup = -1;
    QString name;
    QString executable;
    QStringList arguments;
};

/// Cheap single-process /proc helpers for the 500 ms poll.
qint64 processGroupOf(qint64 pid, const QString &procRoot = QStringLiteral("/proc"));
/// Field 8 (tpgid) of /proc/<pid>/stat: terminal foreground group, even if its leader exited.
qint64 foregroundProcessGroupOf(qint64 pid, const QString &procRoot = QStringLiteral("/proc"));
QString processNameOf(qint64 pid, const QString &procRoot = QStringLiteral("/proc"));

/// Read a process table from procRoot (default /proc) using Linux /proc layout.
QList<ProcessEntry> readProcessTable(const QString &procRoot = QStringLiteral("/proc"));
/// Read details only for processes in the given foreground process groups (or with that pid).
QList<ProcessEntry> readForegroundProcesses(const QList<qint64> &processGroups,
                                            const QString &procRoot = QStringLiteral("/proc"));
/// Root process plus its descendants that remain in processGroup (used when
/// the shell itself is the foreground group, e.g. job control disabled).
QList<ProcessEntry> readGroupMembers(qint64 rootPid, qint64 processGroup,
                                     const QString &procRoot = QStringLiteral("/proc"));
/// Processes in foregroundPid's foreground process group, leader first.
QList<ProcessEntry> relatedProcesses(const QList<ProcessEntry> &processes, qint64 foregroundPid);
/// Identify one of the supported agents among the foreground processes; empty if none.
QString detectAgent(const QList<ProcessEntry> &processes);
}
