// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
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
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("my-project")), QStringLiteral("my-project"));
    // A leading dot would make the directory hidden from discovery.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral(".dotfiles")), QStringLiteral("dotfiles"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral(".-hidden")), QStringLiteral("hidden"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("...")), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("---")), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(40, QLatin1Char('a'))).size(), 32);
    // Reserved identities never become a directory base.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("1234-1")), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("7")), QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QStringLiteral("6f1d2c3b-4a5e-6f70-8192-a3b4c5d6e7f8")),
             QStringLiteral("session"));
    // A long slug whose capped prefix alone looks like an identity is refused too.
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(32, QLatin1Char('1')) + QStringLiteral("a")),
             QStringLiteral("session"));
    QCOMPARE(AgentRuntime::sessionDirectoryBase(QString(15, QLatin1Char('1')) + QLatin1Char('-')
                                                 + QString(16, QLatin1Char('2')) + QStringLiteral("a")),
             QStringLiteral("session"));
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
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("my-project-2")));
    QVERIFY(!AgentRuntime::isReservedSessionName(QStringLiteral("1234-1-2")));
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
    // A human name must not equal another live session's directory name.
    QCOMPARE(AgentRuntime::uniqueSessionName(root, QStringLiteral("work-a1b2c3d4"), QStringLiteral("100-3")),
             QStringLiteral("work-a1b2c3d4-2"));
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
