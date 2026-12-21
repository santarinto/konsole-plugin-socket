// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentdetect.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <initializer_list>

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

QString interpreterScriptPath(const ProcessEntry &entry, const QString &comm, const QString &exeBase,
                              const QString &argv0Base)
{
    QString interpreter;
    for (const QString &candidate : {comm, exeBase, argv0Base}) {
        if (isInterpreter(candidate)) {
            interpreter = candidate;
            break;
        }
    }
    if (interpreter.isEmpty()) {
        return {};
    }
    const bool python = interpreter == QLatin1String("python") || interpreter.startsWith(QLatin1String("python3"))
        || interpreter.startsWith(QLatin1String("python2"));
    const bool nodeLike = interpreter == QLatin1String("node") || interpreter == QLatin1String("nodejs")
        || interpreter == QLatin1String("bun");
    const bool shell = interpreter == QLatin1String("sh") || interpreter == QLatin1String("bash")
        || interpreter == QLatin1String("dash") || interpreter == QLatin1String("zsh");
    const bool deno = interpreter == QLatin1String("deno");
    static const QSet<QString> valueOptions{
        QStringLiteral("-r"), QStringLiteral("--require"), QStringLiteral("--import"),
        QStringLiteral("--loader"), QStringLiteral("--experimental-loader"), QStringLiteral("--conditions"),
        QStringLiteral("-C"), QStringLiteral("--title"), QStringLiteral("--env-file"),
        QStringLiteral("--env-file-if-exists"), QStringLiteral("--input-type"), QStringLiteral("--inspect-port"),
        QStringLiteral("--debug-port"), QStringLiteral("--max-old-space-size"),
        QStringLiteral("--max-http-header-size"), QStringLiteral("--openssl-config"),
        QStringLiteral("--icu-data-dir"), QStringLiteral("--redirect-warnings"),
        QStringLiteral("--diagnostic-dir"), QStringLiteral("--report-dir"), QStringLiteral("--report-signal"),
        QStringLiteral("--watch-path"), QStringLiteral("-W"), QStringLiteral("-X"),
    };
    for (int index = 1; index < entry.arguments.size() && index <= 32; ++index) {
        const QString &argument = entry.arguments.at(index);
        if (argument.isEmpty()) {
            continue;
        }
        if (argument == QLatin1String("--")) {
            continue;
        }
        if (argument.startsWith(QLatin1Char('-'))) {
            if (python && argument == QLatin1String("-m")) {
                return index + 1 < entry.arguments.size() ? entry.arguments.at(index + 1) : QString();
            }
            if (python && (argument == QLatin1String("-c") || argument.startsWith(QLatin1String("-c")))) {
                return {};
            }
            if (nodeLike
                && (argument == QLatin1String("-e") || argument.startsWith(QLatin1String("-e"))
                    || argument == QLatin1String("--eval") || argument.startsWith(QLatin1String("--eval="))
                    || argument == QLatin1String("-p") || argument == QLatin1String("--print")
                    || argument.startsWith(QLatin1String("--print=")))) {
                return {};
            }
            if (shell
                && (argument == QLatin1String("-c") || argument.startsWith(QLatin1String("-c"))
                    || (!argument.startsWith(QLatin1String("--")) && argument.mid(1).contains(QLatin1Char('c'))))) {
                return {};
            }
            if (argument.contains(QLatin1Char('='))) {
                continue;
            }
            if (valueOptions.contains(argument)) {
                ++index;
            }
            continue;
        }
        if (interpreter == QLatin1String("env") && argument.contains(QLatin1Char('='))) {
            continue;
        }
        if (deno
            && (argument == QLatin1String("run") || argument == QLatin1String("test")
                || argument == QLatin1String("bench") || argument == QLatin1String("task")
                || argument == QLatin1String("eval") || argument == QLatin1String("repl")
                || argument == QLatin1String("compile") || argument == QLatin1String("install"))) {
            continue;
        }
        return argument;
    }
    return {};
}

bool codexPlatformBinary(const QString &base)
{
    return base.startsWith(QLatin1String("codex-"))
        && (base.contains(QLatin1String("x86_64")) || base.contains(QLatin1String("aarch64"))
            || base.contains(QLatin1String("arm64")) || base.contains(QLatin1String("linux"))
            || base.contains(QLatin1String("darwin")) || base.contains(QLatin1String("musl")));
}

bool grokVersionBinary(const QString &base)
{
    return base.startsWith(QLatin1String("grok-")) && base.size() > 5 && base.at(5).isDigit();
}

bool baseIsAny(const QStringList &bases, std::initializer_list<QString> names)
{
    for (const QString &base : bases) {
        for (const QString &name : names) {
            if (base == name) {
                return true;
            }
        }
    }
    return false;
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
    // Fields after comm: state, ppid, pgrp, session, tty_nr, tpgid, ...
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
    if (fields.size() >= 6) {
        bool okForeground = false;
        const qint64 foreground = fields.at(5).toLongLong(&okForeground);
        if (okForeground) {
            entry->foregroundGroup = foreground;
        }
    }
    return true;
}

bool versionLikeBase(const QString &base)
{
    if (base.isEmpty() || !base.at(0).isDigit()) {
        return false;
    }
    for (const QChar character : base) {
        if (!character.isDigit() && character != QLatin1Char('.')) {
            return false;
        }
    }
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
    const bool interpreter = isInterpreter(comm) || isInterpreter(exeBase) || isInterpreter(argv0Base);
    const QString scriptPath = interpreterScriptPath(entry, comm, exeBase, argv0Base).toLower();
    const QString scriptBase = baseNameLower(scriptPath);

    if (interpreter) {
        const QStringList scriptBases{scriptBase};
        if (slug == QLatin1String("claude")) {
            return baseIsAny(scriptBases, {QStringLiteral("claude"), QStringLiteral("claude-code"),
                                           QStringLiteral("claude.js")})
                || scriptPath.contains(QStringLiteral("/@anthropic-ai/claude-code"));
        }
        if (slug == QLatin1String("codex")) {
            return baseIsAny(scriptBases, {QStringLiteral("codex"), QStringLiteral("codex.js"),
                                           QStringLiteral("codex-cli")})
                || scriptPath.contains(QStringLiteral("/@openai/codex"));
        }
        if (slug == QLatin1String("opencode")) {
            return baseIsAny(scriptBases, {QStringLiteral("opencode"), QStringLiteral("opencode.js"),
                                           QStringLiteral("opencode-cli")})
                || scriptPath.contains(QStringLiteral("/@opencode-ai/"));
        }
        if (slug == QLatin1String("gemini")) {
            return baseIsAny(scriptBases, {QStringLiteral("gemini"), QStringLiteral("gemini.js"),
                                           QStringLiteral("gemini-cli")})
                || scriptPath.contains(QStringLiteral("/@google/gemini-cli"));
        }
        if (slug == QLatin1String("kimi")) {
            return baseIsAny(scriptBases, {QStringLiteral("kimi"), QStringLiteral("kimi-cli"),
                                           QStringLiteral("kimi-legacy"), QStringLiteral("kimi-code"),
                                           QStringLiteral("kimi_cli"), QStringLiteral("kimi_code")});
        }
        if (slug == QLatin1String("grok")) {
            return baseIsAny(scriptBases, {QStringLiteral("grok"), QStringLiteral("grok-cli")})
                || grokVersionBinary(scriptBase);
        }
        if (slug == QLatin1String("hermes")) {
            return baseIsAny(scriptBases, {QStringLiteral("hermes"), QStringLiteral("hermes-agent"),
                                           QStringLiteral("hermes_agent"), QStringLiteral("hermes-cli"),
                                           QStringLiteral("hermes_cli")});
        }
        return false;
    }

    const QStringList bases{comm, exeBase, argv0Base};
    if (slug == QLatin1String("claude")) {
        return baseIsAny(bases, {QStringLiteral("claude"), QStringLiteral("claude-code"), QStringLiteral("claude.js")})
            || (exePath.contains(QStringLiteral("/claude/versions/")) && versionLikeBase(exeBase))
            || (argv0Path.contains(QStringLiteral("/claude/versions/")) && versionLikeBase(argv0Base));
    }
    if (slug == QLatin1String("codex")) {
        return baseIsAny(bases, {QStringLiteral("codex"), QStringLiteral("codex.js"), QStringLiteral("codex-cli")})
            || codexPlatformBinary(comm) || codexPlatformBinary(exeBase) || codexPlatformBinary(argv0Base);
    }
    if (slug == QLatin1String("opencode")) {
        return baseIsAny(bases, {QStringLiteral("opencode"), QStringLiteral("opencode.js"),
                                 QStringLiteral("opencode-cli")});
    }
    if (slug == QLatin1String("gemini")) {
        return baseIsAny(bases, {QStringLiteral("gemini"), QStringLiteral("gemini.js"), QStringLiteral("gemini-cli")});
    }
    if (slug == QLatin1String("kimi")) {
        return baseIsAny(bases, {QStringLiteral("kimi"), QStringLiteral("kimi-cli"), QStringLiteral("kimi-legacy"),
                                 QStringLiteral("kimi-code"), QStringLiteral("kimi_cli"), QStringLiteral("kimi_code")});
    }
    if (slug == QLatin1String("grok")) {
        return baseIsAny(bases, {QStringLiteral("grok"), QStringLiteral("grok-cli")}) || grokVersionBinary(comm)
            || grokVersionBinary(exeBase) || grokVersionBinary(argv0Base);
    }
    if (slug == QLatin1String("hermes")) {
        return baseIsAny(bases, {QStringLiteral("hermes"), QStringLiteral("hermes-agent"),
                                 QStringLiteral("hermes_agent"), QStringLiteral("hermes-cli"),
                                 QStringLiteral("hermes_cli")});
    }
    return false;
}
}

qint64 processGroupOf(qint64 pid, const QString &procRoot)
{
    if (pid <= 0) {
        return 0;
    }
    const QString root = QDir(procRoot).absoluteFilePath(QString::number(pid));
    ProcessEntry entry;
    entry.pid = pid;
    if (!parseProcStat(readProcFile(root + QStringLiteral("/stat"), 4096), &entry)) {
        return 0;
    }
    return entry.processGroup;
}

qint64 foregroundProcessGroupOf(qint64 pid, const QString &procRoot)
{
    if (pid <= 0) {
        return -1;
    }
    const QString root = QDir(procRoot).absoluteFilePath(QString::number(pid));
    ProcessEntry entry;
    entry.pid = pid;
    if (!parseProcStat(readProcFile(root + QStringLiteral("/stat"), 4096), &entry)) {
        return -1;
    }
    return entry.foregroundGroup;
}

QString processNameOf(qint64 pid, const QString &procRoot)
{
    if (pid <= 0) {
        return {};
    }
    const QString root = QDir(procRoot).absoluteFilePath(QString::number(pid));
    return readProcFile(root + QStringLiteral("/comm"), 256).trimmed();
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

QList<ProcessEntry> readForegroundProcesses(const QList<qint64> &processGroups, const QString &procRoot)
{
    QSet<qint64> wanted;
    for (const qint64 group : processGroups) {
        if (group > 0) {
            wanted.insert(group);
        }
    }
    if (wanted.isEmpty()) {
        return {};
    }
    QList<ProcessEntry> table;
    const QDir procDir(procRoot);
    const QStringList names = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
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
        if (!wanted.contains(pid) && !wanted.contains(entry.processGroup)) {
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

QList<ProcessEntry> readGroupMembers(qint64 rootPid, qint64 processGroup, const QString &procRoot)
{
    if (rootPid <= 0) {
        return {};
    }
    const QDir procDir(procRoot);
    QList<ProcessEntry> table;
    QList<qint64> queue{rootPid};
    QSet<qint64> visited;
    while (!queue.isEmpty()) {
        const qint64 pid = queue.takeFirst();
        if (pid <= 0 || visited.contains(pid)) {
            continue;
        }
        visited.insert(pid);
        const QString root = procDir.absoluteFilePath(QString::number(pid));
        ProcessEntry entry;
        entry.pid = pid;
        if (!parseProcStat(readProcFile(root + QStringLiteral("/stat"), 4096), &entry)) {
            continue;
        }
        if (pid != rootPid && entry.processGroup != processGroup) {
            continue;
        }
        entry.name = readProcFile(root + QStringLiteral("/comm"), 256).trimmed();
        entry.executable = QFile::symLinkTarget(root + QStringLiteral("/exe"));
        QFile cmdline(root + QStringLiteral("/cmdline"));
        if (cmdline.open(QIODevice::ReadOnly)) {
            entry.arguments = splitCmdline(cmdline.read(65536));
        }
        table.append(entry);

        const QString children = readProcFile(root + QStringLiteral("/task/%1/children").arg(pid), 4096);
        if (!children.isEmpty()) {
            for (const QString &child : children.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                bool ok = false;
                const qint64 childPid = child.toLongLong(&ok);
                if (ok && childPid > 0 && !visited.contains(childPid)) {
                    queue.append(childPid);
                }
            }
        }
    }
    return table;
}

QList<ProcessEntry> relatedProcesses(const QList<ProcessEntry> &processes, qint64 foregroundPid)
{
    if (foregroundPid <= 0) {
        return {};
    }
    QList<ProcessEntry> related;
    for (const auto &entry : processes) {
        if (entry.pid == foregroundPid) {
            related.prepend(entry);
        } else if (entry.processGroup == foregroundPid) {
            related.append(entry);
        }
    }
    return related;
}

QString detectAgent(const QList<ProcessEntry> &processes)
{
    for (const auto &entry : processes) {
        for (const auto &agent : supportedAgents()) {
            if (matchesAgent(entry, agent.slug)) {
                return agent.slug;
            }
        }
    }
    return {};
}
}
