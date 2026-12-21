// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentdetect.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

namespace AgentRuntime
{
namespace
{
QString baseNameLower(const QString &path)
{
    if (path.isEmpty()) {
        return {};
    }
    int end = path.size();
    while (end > 1 && path[end - 1] == QLatin1Char('/')) {
        --end;
    }
    const int slash = path.lastIndexOf(QLatin1Char('/'), end - 1);
    return (slash >= 0 ? path.mid(slash + 1, end - slash - 1) : path.left(end)).toLower();
}

bool isInterpreter(const QString &base)
{
    if (base == QLatin1String("node") || base == QLatin1String("nodejs") || base == QLatin1String("bun")
        || base == QLatin1String("deno") || base == QLatin1String("env") || base == QLatin1String("sh")
        || base == QLatin1String("bash") || base == QLatin1String("dash") || base == QLatin1String("zsh")) {
        return true;
    }
    return base == QLatin1String("python") || base.startsWith(QLatin1String("python3"))
        || base.startsWith(QLatin1String("python2"));
}

QString readProcFile(const QString &path, qsizetype maxBytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray bytes = file.read(maxBytes);
    return QString::fromUtf8(bytes);
}

QStringList splitCmdline(const QByteArray &raw)
{
    QStringList arguments;
    const QList<QByteArray> parts = raw.split('\0');
    for (const QByteArray &part : parts) {
        if (part.isEmpty()) {
            continue;
        }
        arguments.append(QString::fromLocal8Bit(part));
    }
    return arguments;
}

bool parseProcStat(const QString &stat, ProcessEntry *entry)
{
    const int paren = stat.lastIndexOf(QLatin1Char(')'));
    if (paren < 0) {
        return false;
    }
    const QString rest = stat.mid(paren + 1).trimmed();
    const QStringList fields = rest.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    // Fields after comm: state, ppid, pgrp, session, ...
    if (fields.size() < 3) {
        return false;
    }
    bool okParent = false;
    bool okGroup = false;
    const qint64 parentPid = fields.at(1).toLongLong(&okParent);
    const qint64 group = fields.at(2).toLongLong(&okGroup);
    if (!okParent || !okGroup) {
        return false;
    }
    entry->parentPid = parentPid;
    entry->processGroup = group;
    return true;
}

bool matchesAgent(const ProcessEntry &entry, const QString &slug)
{
    const QString comm = baseNameLower(entry.name);
    const QString exeBase = baseNameLower(entry.executable);
    const QString argv0 = entry.arguments.isEmpty() ? QString() : entry.arguments.constFirst();
    const QString argv0Base = baseNameLower(argv0);
    const QString exePath = entry.executable.toLower();
    const QString argv0Path = argv0.toLower();

    QString scriptPath;
    if (isInterpreter(comm) || isInterpreter(exeBase) || isInterpreter(argv0Base)) {
        for (int index = 1; index < entry.arguments.size() && index <= 4; ++index) {
            const QString &argument = entry.arguments.at(index);
            if (argument.isEmpty() || argument.startsWith(QLatin1Char('-'))) {
                continue;
            }
            if (index == 1 && argv0Base == QLatin1String("env") && argument.contains(QLatin1Char('='))) {
                continue;
            }
            scriptPath = argument.toLower();
            break;
        }
    }
    const QString scriptBase = baseNameLower(scriptPath);

    const auto baseIs = [&](const QString &value) {
        return comm == value || exeBase == value || argv0Base == value || scriptBase == value;
    };
    const auto baseStartsWith = [&](const QString &prefix) {
        return comm.startsWith(prefix) || exeBase.startsWith(prefix) || argv0Base.startsWith(prefix)
            || scriptBase.startsWith(prefix);
    };
    const auto pathContains = [&](const QString &needle) {
        return exePath.contains(needle) || argv0Path.contains(needle) || scriptPath.contains(needle);
    };

    if (slug == QLatin1String("claude")) {
        return baseIs(QStringLiteral("claude")) || baseIs(QStringLiteral("claude-code"))
            || pathContains(QStringLiteral("/claude/versions/"));
    }
    if (slug == QLatin1String("codex")) {
        return baseIs(QStringLiteral("codex")) || baseIs(QStringLiteral("codex.js"))
            || baseStartsWith(QStringLiteral("codex-")) || pathContains(QStringLiteral("/@openai/codex"));
    }
    if (slug == QLatin1String("opencode")) {
        return baseIs(QStringLiteral("opencode")) || baseIs(QStringLiteral("opencode.js"))
            || baseStartsWith(QStringLiteral("opencode-")) || pathContains(QStringLiteral("/.opencode/"));
    }
    if (slug == QLatin1String("gemini")) {
        return baseIs(QStringLiteral("gemini")) || baseIs(QStringLiteral("gemini.js"))
            || baseStartsWith(QStringLiteral("gemini-")) || pathContains(QStringLiteral("/@google/gemini-cli"))
            || pathContains(QStringLiteral("/gemini-cli/"));
    }
    if (slug == QLatin1String("kimi")) {
        return baseIs(QStringLiteral("kimi")) || baseStartsWith(QStringLiteral("kimi-"))
            || baseStartsWith(QStringLiteral("kimi_")) || pathContains(QStringLiteral("/kimi-cli/"))
            || pathContains(QStringLiteral("/kimi-code/")) || pathContains(QStringLiteral("/kimi_cli/"))
            || pathContains(QStringLiteral("/.kimi/"));
    }
    if (slug == QLatin1String("grok")) {
        return baseIs(QStringLiteral("grok")) || baseStartsWith(QStringLiteral("grok-"))
            || baseStartsWith(QStringLiteral("grok_")) || pathContains(QStringLiteral("/.grok/"));
    }
    if (slug == QLatin1String("hermes")) {
        return baseIs(QStringLiteral("hermes")) || baseStartsWith(QStringLiteral("hermes-"))
            || baseStartsWith(QStringLiteral("hermes_")) || pathContains(QStringLiteral("/hermes-agent/"))
            || pathContains(QStringLiteral("/hermes_agent/"));
    }
    return false;
}
}

const QList<AgentDescriptor> &supportedAgents()
{
    static const QList<AgentDescriptor> agents{
        {QStringLiteral("claude"), QStringLiteral("Claude Code"), QStringLiteral("kpls-agent-claude")},
        {QStringLiteral("codex"), QStringLiteral("Codex"), QStringLiteral("kpls-agent-codex")},
        {QStringLiteral("opencode"), QStringLiteral("OpenCode"), QStringLiteral("kpls-agent-opencode")},
        {QStringLiteral("gemini"), QStringLiteral("Gemini CLI"), QStringLiteral("kpls-agent-gemini")},
        {QStringLiteral("kimi"), QStringLiteral("Kimi Code"), QStringLiteral("kpls-agent-kimi")},
        {QStringLiteral("grok"), QStringLiteral("Grok CLI"), QStringLiteral("kpls-agent-grok")},
        {QStringLiteral("hermes"), QStringLiteral("Hermes Agent"), QStringLiteral("kpls-agent-hermes")},
    };
    return agents;
}

const AgentDescriptor *agentDescriptor(const QString &slug)
{
    for (const auto &agent : supportedAgents()) {
        if (agent.slug == slug) {
            return &agent;
        }
    }
    return nullptr;
}

QString agentIconName(const QString &slug)
{
    const auto *agent = agentDescriptor(slug);
    return agent ? agent->iconName : QString();
}

QString agentDisplayName(const QString &slug)
{
    const auto *agent = agentDescriptor(slug);
    return agent ? agent->displayName : QString();
}

QList<ProcessEntry> readProcessTable(const QString &procRoot)
{
    QList<ProcessEntry> table;
    const QDir procDir(procRoot);
    const QStringList names = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    table.reserve(names.size());
    for (const QString &name : names) {
        bool numeric = false;
        const qint64 pid = name.toLongLong(&numeric);
        if (!numeric || pid <= 0) {
            continue;
        }
        const QString root = procDir.absoluteFilePath(name);
        const QString stat = readProcFile(root + QStringLiteral("/stat"), 4096);
        if (stat.isEmpty()) {
            continue;
        }
        ProcessEntry entry;
        entry.pid = pid;
        if (!parseProcStat(stat, &entry)) {
            continue;
        }
        entry.name = readProcFile(root + QStringLiteral("/comm"), 256).trimmed();
        entry.executable = QFile::symLinkTarget(root + QStringLiteral("/exe"));
        QFile cmdline(root + QStringLiteral("/cmdline"));
        if (cmdline.open(QIODevice::ReadOnly)) {
            entry.arguments = splitCmdline(cmdline.read(65536));
        }
        table.append(entry);
    }
    return table;
}

QList<ProcessEntry> relatedProcesses(const QList<ProcessEntry> &processes, qint64 foregroundPid)
{
    if (foregroundPid <= 0) {
        return {};
    }
    QSet<qint64> included;
    included.insert(foregroundPid);
    for (const auto &entry : processes) {
        if (entry.processGroup == foregroundPid) {
            included.insert(entry.pid);
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto &entry : processes) {
            if (!included.contains(entry.pid) && included.contains(entry.parentPid)) {
                included.insert(entry.pid);
                changed = true;
            }
        }
    }
    QList<ProcessEntry> related;
    for (const auto &entry : processes) {
        if (included.contains(entry.pid)) {
            related.append(entry);
        }
    }
    return related;
}

QString detectAgent(const QList<ProcessEntry> &processes)
{
    for (const auto &agent : supportedAgents()) {
        for (const auto &entry : processes) {
            if (matchesAgent(entry, agent.slug)) {
                return agent.slug;
            }
        }
    }
    return {};
}
}
