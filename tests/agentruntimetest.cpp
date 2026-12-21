// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentdetect.h"
#include "agentruntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

class AgentRuntimeTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void sessionDirectoryName();
    void sessionDirectoryBase();
    void instanceIdentity();
    void slugify();
    void reservedSessionName();
    void preferredSessionName();
    void normalizeLabel();
    void labelsFromEnvironment();
    void uniqueSessionName();
    void animalNames();
    void supportedAgents();
    void detectAgentProcesses();
    void relatedProcessSelection();
    void readProcessTable();
    void procStatHelpers();
    void ensureRoot();
    void cleanupStaleEntries();

private:
    static void writeMeta(const QString &directory, const QJsonObject &metadata);
};

void AgentRuntimeTest::writeMeta(const QString &directory, const QJsonObject &metadata)
{
    QDir().mkpath(directory);
    QFile file(directory + QStringLiteral("/meta.json"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QJsonDocument(metadata).toJson(QJsonDocument::Compact));
}

void AgentRuntimeTest::sessionDirectoryName()
{
    QCOMPARE(AgentRuntime::sessionDirectoryName(QStringLiteral("my-project"), QStringLiteral("a1b2c3d4")),
             QStringLiteral("my-project-a1b2c3d4"));
    QCOMPARE(AgentRuntime::sessionDirectoryName(QStringLiteral("session"), QStringLiteral("00000000")),
             QStringLiteral("session-00000000"));

    const QString hash = AgentRuntime::createDirectoryHash();
    QCOMPARE(hash.size(), 8);
    QVERIFY(QRegularExpression(QStringLiteral("^[0-9a-f]{8}$")).match(hash).hasMatch());
    QVERIFY(AgentRuntime::createDirectoryHash() != hash);
}

void AgentRuntimeTest::sessionDirectoryBase()
{
    const QString root = QStringLiteral("/run/user/1000/konsole-agent");
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("my-project"), root), QStringLiteral("my-project"));
    // A leading dot would make the directory hidden from discovery.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral(".dotfiles"), root), QStringLiteral("dotfiles"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral(".-hidden"), root), QStringLiteral("hidden"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("..."), root), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("---"), root), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(40, QLatin1Char('a')), root).size(), 32);
    // Reserved identities never become a directory base.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("1234-1"), root), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("7"), root), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("6f1d2c3b-4a5e-6f70-8192-a3b4c5d6e7f8"), root),
             QStringLiteral("session"));
    // A long slug whose capped prefix alone looks like an identity is refused too.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(32, QLatin1Char('1')) + QStringLiteral("a"), root),
             QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(15, QLatin1Char('1')) + QLatin1Char('-')
                                                 + QString(16, QLatin1Char('2')) + QStringLiteral("a"), root),
             QStringLiteral("session"));
    // A directory-shaped base stays a directory base; only human names reserve it.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("work-a1b2c3d4"), root),
             QStringLiteral("work-a1b2c3d4"));

    // The base must leave room for runtimeRoot + "/" + base + "-" + hash + "/out".
    const QString root74 = QStringLiteral("/") + QString(73, QLatin1Char('r'));
    const QString capped = AgentRuntime::sessionDirectoryBase(QStringLiteral("abcdefghijklmnopqrstuvwxyz"), root74);
    QCOMPARE(capped, QStringLiteral("abcdefghijklmnopqrs"));
    QCOMPARE(root74.size() + 1 + capped.size() + 1 + 8 + 4, 107);

    const QString root92 = QStringLiteral("/") + QString(91, QLatin1Char('r'));
    const QString oneChar = AgentRuntime::sessionDirectoryBase(QStringLiteral("my-project"), root92);
    QCOMPARE(oneChar, QStringLiteral("m"));
    QCOMPARE(root92.size() + 1 + oneChar.size() + 1 + 8 + 4, 107);

    const QString root93 = QStringLiteral("/") + QString(92, QLatin1Char('r'));
    QVERIFY(AgentRuntime::sessionDirectoryBase(QStringLiteral("my-project"), root93).isEmpty());
}

void AgentRuntimeTest::instanceIdentity()
{
    QJsonObject metadata;
    metadata.insert(QStringLiteral("instanceId"), QStringLiteral("abc"));
    QCOMPARE(AgentRuntime::instanceIdentity(metadata), QStringLiteral("abc"));

    metadata.remove(QStringLiteral("instanceId"));
    metadata.insert(QStringLiteral("konsolePid"), 42);
    QCOMPARE(AgentRuntime::instanceIdentity(metadata), QStringLiteral("legacy-pid:42"));

    QVERIFY(!AgentRuntime::createInstanceId().isEmpty());
    QVERIFY(AgentRuntime::createInstanceId() != AgentRuntime::createInstanceId());
    QVERIFY(!AgentRuntime::currentStartedAt().isEmpty());
}

void AgentRuntimeTest::slugify()
{
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("My Project")), QStringLiteral("my-project"));
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("  a//b  ")), QStringLiteral("a-b"));
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("keep.me_ok")), QStringLiteral("keep.me_ok"));
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("проект")), QString());
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("---")), QString());
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("abcdef"), 4), QStringLiteral("abcd"));
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("abc---def"), 5), QStringLiteral("abc-d"));
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("abcd---ef"), 5), QStringLiteral("abcd"));
    // "." and ".." are directory entries, never session names.
    QCOMPARE(AgentRuntime::slugify(QStringLiteral(".")), QString());
    QCOMPARE(AgentRuntime::slugify(QStringLiteral("..")), QString());
}

void AgentRuntimeTest::reservedSessionName()
{
    // Directory names, session ids and instance ids share the lookup space.
    QVERIFY(AgentRuntime::isReservedSessionName(QStringLiteral("1234-1")));
    QVERIFY(AgentRuntime::isReservedSessionName(QStringLiteral("7")));
    QVERIFY(AgentRuntime::isReservedSessionName(QStringLiteral("6f1d2c3b-4a5e-6f70-8192-a3b4c5d6e7f8")));
    QVERIFY(AgentRuntime::isReservedSessionName(QStringLiteral("my-project-a1b2c3d4")));
    QVERIFY(AgentRuntime::isReservedSessionName(QStringLiteral("work-deadbeef")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project-2")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("1234-1-2")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project-a1b2c3d45")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project-A1B2C3D4")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("work-a1b2c3d4-session")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("session")));
}

void AgentRuntimeTest::preferredSessionName()
{
    QCOMPARE(AgentRuntime::preferredSessionName(QStringLiteral("/home/u/projects/my-app"), QStringLiteral("t")),
             QStringLiteral("my-app"));
    QCOMPARE(AgentRuntime::preferredSessionName(QString(), QStringLiteral("Konsole Window")),
             QStringLiteral("konsole-window"));
    QCOMPARE(AgentRuntime::preferredSessionName(QStringLiteral("/home/u/проект"), QStringLiteral("проект")),
             QStringLiteral("session"));
}

void AgentRuntimeTest::normalizeLabel()
{
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("  benchmark  ")), QStringLiteral("benchmark"));
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("qwen4-fast-sm75/deepseek")), QStringLiteral("qwen4-fast-sm75/deepseek"));
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("проект")), QStringLiteral("проект"));
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("   ")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\nb")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\tb")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\u202eb")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\u200eb")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\u2028b")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QStringLiteral("a\u061cb")), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QString(129, QLatin1Char('x'))), QString());
    QCOMPARE(AgentRuntime::normalizeLabel(QString(128, QLatin1Char('x'))), QString(128, QLatin1Char('x')));
    const QString emoji = QString::fromUtf8("\xf0\x9f\x98\x80");
    QCOMPARE(AgentRuntime::normalizeLabel(emoji.repeated(64)), emoji.repeated(64));
    QCOMPARE(AgentRuntime::normalizeLabel(emoji.repeated(65)), QString());
}

void AgentRuntimeTest::labelsFromEnvironment()
{
    const QHash<QString, QString> fallback{
        {QStringLiteral("KONSOLE_AGENT_PROJECT"), QStringLiteral("fallback-project")},
        {QStringLiteral("KONSOLE_AGENT_AGENT"), QStringLiteral("fallback-agent")},
    };
    const QJsonObject fromSession = AgentRuntime::labelsFromEnvironment(
        {QStringLiteral("PATH=/usr/bin"),
         QStringLiteral("KONSOLE_AGENT_PROJECT= ai-server "),
         QStringLiteral("KONSOLE_AGENT_ROLE=deepseek"),
         QStringLiteral("KONSOLE_AGENT_AGENT=")},
        fallback);
    QCOMPARE(fromSession.value(QStringLiteral("project")).toString(), QStringLiteral("ai-server"));
    QCOMPARE(fromSession.value(QStringLiteral("role")).toString(), QStringLiteral("deepseek"));
    // A key present in the session environment overrides the fallback, even empty.
    QVERIFY(!fromSession.contains(QStringLiteral("agent")));

    const QJsonObject fromFallback = AgentRuntime::labelsFromEnvironment({}, fallback);
    QCOMPARE(fromFallback.value(QStringLiteral("project")).toString(), QStringLiteral("fallback-project"));
    QVERIFY(!fromFallback.contains(QStringLiteral("role")));
    QCOMPARE(fromFallback.value(QStringLiteral("agent")).toString(), QStringLiteral("fallback-agent"));

    // Invalid explicit labels are omitted, never guessed from other data.
    const QJsonObject invalid = AgentRuntime::labelsFromEnvironment(
        {QStringLiteral("KONSOLE_AGENT_PROJECT=bad\nlabel"), QStringLiteral("KONSOLE_AGENT_ROLE=  ")}, fallback);
    QVERIFY(!invalid.contains(QStringLiteral("project")));
    QVERIFY(!invalid.contains(QStringLiteral("role")));
    QCOMPARE(invalid.value(QStringLiteral("agent")).toString(), QStringLiteral("fallback-agent"));
}

void AgentRuntimeTest::uniqueSessionName()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString root = temporary.path();

    QJsonObject live;
    live.insert(QStringLiteral("konsolePid"), ::getppid());
    live.insert(QStringLiteral("name"), QStringLiteral("project"));
    writeMeta(root + QStringLiteral("/100-1"), live);

    QJsonObject second;
    second.insert(QStringLiteral("konsolePid"), ::getppid());
    second.insert(QStringLiteral("name"), QStringLiteral("project-2"));
    writeMeta(root + QStringLiteral("/100-2"), second);

    QJsonObject hashed;
    hashed.insert(QStringLiteral("konsolePid"), ::getppid());
    hashed.insert(QStringLiteral("name"), QStringLiteral("work"));
    writeMeta(root + QStringLiteral("/work-a1b2c3d4"), hashed);

    QJsonObject plain;
    plain.insert(QStringLiteral("konsolePid"), ::getppid());
    plain.insert(QStringLiteral("name"), QStringLiteral("plain"));
    writeMeta(root + QStringLiteral("/plain-dir"), plain);

    QJsonObject dead;
    dead.insert(QStringLiteral("konsolePid"), 2147483647);
    dead.insert(QStringLiteral("name"), QStringLiteral("project-3"));
    writeMeta(root + QStringLiteral("/999-1"), dead);

    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("project"), QStringLiteral("100-3")),
             QStringLiteral("project-3"));
    // The own directory does not count against itself.
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("project"), QStringLiteral("100-1")),
             QStringLiteral("project"));
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("other"), QStringLiteral("100-3")),
             QStringLiteral("other"));
    // A reserved base is never returned as-is, even when it is free.
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("1234-1"), QStringLiteral("100-3")),
             QStringLiteral("1234-1-session"));
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("7"), QStringLiteral("100-3")),
             QStringLiteral("7-session"));
    // A directory-shaped human name never becomes a directory alias.
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("work-a1b2c3d4"), QStringLiteral("100-3")),
             QStringLiteral("work-a1b2c3d4-session"));
    // A legacy non-reserved directory name still occupies its path.
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("plain-dir"), QStringLiteral("100-3")),
             QStringLiteral("plain-dir-2"));
}

void AgentRuntimeTest::animalNames()
{
    const QStringList animals = AgentRuntime::animalNames();
    QVERIFY(!animals.isEmpty());
    QCOMPARE(QSet<QString>(animals.begin(), animals.end()).size(), animals.size());
    for (const QString &animal : animals) {
        QCOMPARE(AgentRuntime::slugify(animal), animal);
        QVERIFY(animal.size() >= 3);
    }

    QCOMPARE(AgentRuntime::nextAnimalName({}), animals.first());
    QCOMPARE(AgentRuntime::nextAnimalName({animals.at(0)}), animals.at(1));
    QCOMPARE(AgentRuntime::nextAnimalName(QSet<QString>(animals.begin(), animals.end())),
             animals.first() + QStringLiteral("-2"));
    QSet<QString> exhausted(animals.begin(), animals.end());
    exhausted.insert(animals.first() + QStringLiteral("-2"));
    QCOMPARE(AgentRuntime::nextAnimalName(exhausted), animals.at(1) + QStringLiteral("-2"));
}

void AgentRuntimeTest::supportedAgents()
{
    const auto &agents = AgentRuntime::supportedAgents();
    QCOMPARE(agents.size(), 7);
    QSet<QString> slugs;
    QSet<QString> icons;
    for (const auto &agent : agents) {
        QVERIFY(!agent.slug.isEmpty());
        QVERIFY(!agent.displayName.isEmpty());
        QVERIFY(agent.iconName.startsWith(QStringLiteral("kpls-agent-")));
        QVERIFY(agent.iconName != QStringLiteral("utilities-terminal"));
        QCOMPARE(AgentRuntime::agentIconName(agent.slug), agent.iconName);
        QCOMPARE(AgentRuntime::agentDisplayName(agent.slug), agent.displayName);
        slugs.insert(agent.slug);
        icons.insert(agent.iconName);
    }
    QCOMPARE(slugs.size(), agents.size());
    QCOMPARE(icons.size(), agents.size());
    QCOMPARE(AgentRuntime::agentIconName(QStringLiteral("unknown")), QString());
}

void AgentRuntimeTest::detectAgentProcesses()
{
    auto process = [](const QString &name, const QString &executable, const QStringList &arguments) {
        AgentRuntime::ProcessEntry entry;
        entry.pid = 42;
        entry.name = name;
        entry.executable = executable;
        entry.arguments = arguments;
        return entry;
    };

    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("claude"), QStringLiteral("/home/u/.local/bin/claude"),
                                                   {QStringLiteral("claude")})}),
             QStringLiteral("claude"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("2.1.332"),
                                                   QStringLiteral("/home/u/.local/share/claude/versions/2.1.332"),
                                                   {QStringLiteral("/home/u/.local/bin/claude")})}),
             QStringLiteral("claude"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"),
                                                    QStringLiteral("/usr/lib/node_modules/@openai/codex/bin/codex.js")})}),
             QStringLiteral("codex"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("codex-x86_64-unknown-linux-musl"),
                                                   QStringLiteral("/home/u/.npm/@openai/codex-linux-x64/vendor/codex"),
                                                   {QStringLiteral("codex")})}),
             QStringLiteral("codex"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("opencode"), QStringLiteral("/usr/bin/opencode"),
                                                   {QStringLiteral("opencode")})}),
             QStringLiteral("opencode"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"),
                                                    QStringLiteral("/home/u/.npm/@google/gemini-cli/bundle/gemini.js")})}),
             QStringLiteral("gemini"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("kimi"), QStringLiteral("/home/u/.kimi-code/bin/kimi"),
                                                   {QStringLiteral("/home/u/.kimi-code/bin/kimi")})}),
             QStringLiteral("kimi"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("python"), QStringLiteral("/home/u/.local/pipx/venvs/kimi-cli/bin/python"),
                                                   {QStringLiteral("/home/u/.local/pipx/venvs/kimi-cli/bin/python"),
                                                    QStringLiteral("/home/u/.local/bin/kimi-cli")})}),
             QStringLiteral("kimi"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("grok-1.0.112-li"),
                                                   QStringLiteral("/home/u/.grok/downloads/grok-1.0.112-linux-x86_64"),
                                                   {QStringLiteral("grok")})}),
             QStringLiteral("grok"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("hermes"), QStringLiteral("/home/u/.local/bin/hermes"),
                                                   {QStringLiteral("hermes")})}),
             QStringLiteral("hermes"));

    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"), QStringLiteral("/home/u/app/server.js")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("vim"), QStringLiteral("/usr/bin/vim"),
                                                   {QStringLiteral("vim"),
                                                    QStringLiteral("/home/u/projects/claude/notes.md")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash"),
                                                    QStringLiteral("/home/u/projects/claude/run.sh")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("grok-bot"), QStringLiteral("/opt/Grok Bot/grok-bot"),
                                                   {QStringLiteral("grok-bot")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash"),
                                                    QStringLiteral("/home/u/repos/gemini-cli/run.sh")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash"),
                                                    QStringLiteral("/home/u/.opencode/run.sh")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash"),
                                                    QStringLiteral("/home/u/hermes-agent/run.sh")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"), QStringLiteral("--require"),
                                                    QStringLiteral("/home/u/hook.js"),
                                                    QStringLiteral("/home/u/node_modules/@openai/codex/bin/codex.js")})}),
             QStringLiteral("codex"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"), QStringLiteral("--require"),
                                                    QStringLiteral("/home/u/hook.js"),
                                                    QStringLiteral("/home/u/app/server.js")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("python3"),
                                                   QStringLiteral("/home/u/.local/pipx/venvs/kimi-cli/bin/python3"),
                                                   {QStringLiteral("python3"), QStringLiteral("-m"),
                                                    QStringLiteral("kimi_cli")})}),
             QStringLiteral("kimi"));
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"), QStringLiteral("-e"),
                                                    QStringLiteral("setTimeout(()=>{},60000)"),
                                                    QStringLiteral("codex")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"),
                                                    QStringLiteral("--eval=setTimeout(()=>{},60000)"),
                                                    QStringLiteral("codex")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("bash"), QStringLiteral("/usr/bin/bash"),
                                                   {QStringLiteral("bash"), QStringLiteral("-c"),
                                                    QStringLiteral("echo"), QStringLiteral("codex")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("python3"),
                                                   QStringLiteral("/home/u/.local/pipx/venvs/kimi-cli/bin/python3"),
                                                   {QStringLiteral("python3"), QStringLiteral("-m"),
                                                    QStringLiteral("pip"), QStringLiteral("list")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("python3"),
                                                   QStringLiteral("/home/u/projects/hermes-agent/.venv/bin/python3"),
                                                   {QStringLiteral("python3"), QStringLiteral("-c"),
                                                    QStringLiteral("import time; time.sleep(60)")})}),
             QString());
    QCOMPARE(AgentRuntime::detectAgent({process(QStringLiteral("node"), QStringLiteral("/usr/bin/node"),
                                                   {QStringLiteral("node"),
                                                    QStringLiteral("/home/u/node_modules/@anthropic-ai/claude-code/cli.js")})}),
             QStringLiteral("claude"));
}

void AgentRuntimeTest::relatedProcessSelection()
{
    auto process = [](qint64 pid, qint64 parentPid, qint64 group, const QString &name) {
        AgentRuntime::ProcessEntry entry;
        entry.pid = pid;
        entry.parentPid = parentPid;
        entry.processGroup = group;
        entry.name = name;
        entry.arguments = {name};
        return entry;
    };
    const QList<AgentRuntime::ProcessEntry> table{
        process(100, 1, 100, QStringLiteral("zsh")),
        process(200, 100, 200, QStringLiteral("node")),
        process(201, 200, 200, QStringLiteral("codex")),
        process(300, 1, 300, QStringLiteral("vim")),
        process(400, 100, 400, QStringLiteral("claude")),
        process(500, 100, 500, QStringLiteral("opencode")),
        process(501, 500, 500, QStringLiteral("codex")),
        process(600, 100, 600, QStringLiteral("node")),
        process(601, 600, 600, QStringLiteral("codex")),
    };
    const auto related = AgentRuntime::relatedProcesses(table, 200);
    QSet<qint64> pids;
    for (const auto &entry : related) {
        pids.insert(entry.pid);
    }
    QCOMPARE(pids, (QSet<qint64>{200, 201}));
    QVERIFY(AgentRuntime::relatedProcesses(table, 0).isEmpty());
    QCOMPARE(AgentRuntime::detectAgent(related), QStringLiteral("codex"));

    // A background job in the shell's tab is in its own process group and must
    // not leak an agent icon while the shell prompt is in the foreground.
    const auto shellForeground = AgentRuntime::relatedProcesses(table, 100);
    QCOMPARE(shellForeground.size(), 1);
    QCOMPARE(shellForeground.constFirst().pid, 100);
    QCOMPARE(AgentRuntime::detectAgent(shellForeground), QString());

    // The foreground job leader wins over a child that looks like another agent.
    QCOMPARE(AgentRuntime::detectAgent(AgentRuntime::relatedProcesses(table, 500)), QStringLiteral("opencode"));
    // An unknown wrapper leader does not hide the agent child in its job.
    QCOMPARE(AgentRuntime::detectAgent(AgentRuntime::relatedProcesses(table, 600)), QStringLiteral("codex"));
}

void AgentRuntimeTest::readProcessTable()
{
    const auto table = AgentRuntime::readProcessTable();
    QVERIFY(!table.isEmpty());
    bool found = false;
    for (const auto &entry : table) {
        if (entry.pid == QCoreApplication::applicationPid()) {
            found = true;
            QVERIFY(!entry.arguments.isEmpty());
            break;
        }
    }
    QVERIFY(found);

    const auto foreground = AgentRuntime::readForegroundProcesses({QCoreApplication::applicationPid()});
    QVERIFY(!foreground.isEmpty());
    bool foundCurrent = false;
    for (const auto &entry : foreground) {
        if (entry.pid == QCoreApplication::applicationPid()) {
            foundCurrent = true;
            QVERIFY(!entry.arguments.isEmpty());
        }
    }
    QVERIFY(foundCurrent);
    QVERIFY(AgentRuntime::readForegroundProcesses({}).isEmpty());
    QVERIFY(AgentRuntime::readForegroundProcesses({-1, 0}).isEmpty());
}

void AgentRuntimeTest::procStatHelpers()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString root = temporary.path();
    QVERIFY(QDir().mkpath(root + QStringLiteral("/123")));
    QFile stat(root + QStringLiteral("/123/stat"));
    QVERIFY(stat.open(QIODevice::WriteOnly));
    stat.write("123 (fake proc) S 10 20 30 0 42 0 0 0 0\n");
    stat.close();
    QFile comm(root + QStringLiteral("/123/comm"));
    QVERIFY(comm.open(QIODevice::WriteOnly));
    comm.write("fake proc\n");
    comm.close();

    QCOMPARE(AgentRuntime::processGroupOf(123, root), 20);
    QCOMPARE(AgentRuntime::foregroundProcessGroupOf(123, root), 42);
    QCOMPARE(AgentRuntime::processNameOf(123, root), QStringLiteral("fake proc"));
    QCOMPARE(AgentRuntime::processGroupOf(999, root), 0);
    QCOMPARE(AgentRuntime::foregroundProcessGroupOf(999, root), -1);
    QVERIFY(AgentRuntime::processNameOf(999, root).isEmpty());

    auto fakeProcess = [&](qint64 pid, qint64 group, const QString &name, const QList<qint64> &children) {
        const QString base = root + QLatin1Char('/') + QString::number(pid);
        QVERIFY(QDir().mkpath(base + QStringLiteral("/task/") + QString::number(pid)));
        QFile statFile(base + QStringLiteral("/stat"));
        QVERIFY(statFile.open(QIODevice::WriteOnly));
        statFile.write(QStringLiteral("%1 (%2) S 1 %3 %3 0 %3 0 0 0 0\n")
                           .arg(pid)
                           .arg(name)
                           .arg(group)
                           .toUtf8());
        statFile.close();
        QFile commFile(base + QStringLiteral("/comm"));
        QVERIFY(commFile.open(QIODevice::WriteOnly));
        commFile.write(name.toUtf8() + '\n');
        commFile.close();
        QFile cmdlineFile(base + QStringLiteral("/cmdline"));
        QVERIFY(cmdlineFile.open(QIODevice::WriteOnly));
        cmdlineFile.write(name.toUtf8() + '\0');
        cmdlineFile.close();
        QStringList childText;
        for (const qint64 child : children) {
            childText.append(QString::number(child));
        }
        QFile childrenFile(base + QStringLiteral("/task/%1/children").arg(pid));
        QVERIFY(childrenFile.open(QIODevice::WriteOnly));
        childrenFile.write(childText.join(QLatin1Char(' ')).toUtf8());
        childrenFile.close();
    };
    fakeProcess(100, 100, QStringLiteral("bash"), {200, 300});
    fakeProcess(200, 200, QStringLiteral("claude"), {201});
    fakeProcess(201, 200, QStringLiteral("claude"), {});
    fakeProcess(300, 100, QStringLiteral("codex"), {301});
    fakeProcess(301, 100, QStringLiteral("node"), {});

    const auto members = AgentRuntime::readGroupMembers(100, 100, root);
    QSet<qint64> pids;
    for (const auto &entry : members) {
        pids.insert(entry.pid);
    }
    QCOMPARE(pids, (QSet<qint64>{100, 300, 301}));
    QCOMPARE(AgentRuntime::detectAgent(members), QStringLiteral("codex"));
    QVERIFY(AgentRuntime::readGroupMembers(0, 100, root).isEmpty());
}

void AgentRuntimeTest::ensureRoot()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QByteArray previous = qgetenv("XDG_RUNTIME_DIR");
    qputenv("XDG_RUNTIME_DIR", temporary.path().toUtf8());

    QString path;
    QString error;
    QVERIFY2(AgentRuntime::ensureRoot(&path, &error), qPrintable(error));
    QCOMPARE(path, temporary.path() + QStringLiteral("/konsole-agent"));
    QVERIFY(QFileInfo(path).isDir());
    QCOMPARE(QFileInfo(path).permissions() & (QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser),
             QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser);

    if (previous.isEmpty()) {
        qunsetenv("XDG_RUNTIME_DIR");
    } else {
        qputenv("XDG_RUNTIME_DIR", previous);
    }
}

void AgentRuntimeTest::cleanupStaleEntries()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString root = temporary.path();

    QJsonObject dead;
    dead.insert(QStringLiteral("konsolePid"), 2147483647);
    writeMeta(root + QStringLiteral("/999999-1"), dead);

    QJsonObject current;
    current.insert(QStringLiteral("konsolePid"), QCoreApplication::applicationPid());
    writeMeta(root + QStringLiteral("/888888-1"), current);

    QJsonObject live;
    live.insert(QStringLiteral("konsolePid"), ::getppid());
    writeMeta(root + QStringLiteral("/777777-1"), live);

    QDir().mkpath(root + QStringLiteral("/666666-1"));

    QDir().mkpath(root + QStringLiteral("/555555-1"));
    QFile invalid(root + QStringLiteral("/555555-1/meta.json"));
    QVERIFY(invalid.open(QIODevice::WriteOnly));
    invalid.write("{not json");
    invalid.close();

    AgentRuntime::cleanupStaleEntries(root);

    QVERIFY(!QDir(root + QStringLiteral("/999999-1")).exists());
    QVERIFY(!QDir(root + QStringLiteral("/888888-1")).exists());
    QVERIFY(QDir(root + QStringLiteral("/777777-1")).exists());
    QVERIFY(!QDir(root + QStringLiteral("/666666-1")).exists());
    QVERIFY(!QDir(root + QStringLiteral("/555555-1")).exists());
}

QTEST_GUILESS_MAIN(AgentRuntimeTest)

#include "agentruntimetest.moc"
