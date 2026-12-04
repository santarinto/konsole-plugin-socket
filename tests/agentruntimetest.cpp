// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentruntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

class AgentRuntimeTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void sessionDirectoryName();
    void instanceIdentity();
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
    QCOMPARE(AgentRuntime::sessionDirectoryName(1234, 7), QStringLiteral("1234-7"));
    QCOMPARE(AgentRuntime::sessionDirectoryName(1, 1), QStringLiteral("1-1"));
    QVERIFY(AgentRuntime::sessionDirectoryName(1234, 7) != AgentRuntime::sessionDirectoryName(1235, 7));
    QVERIFY(AgentRuntime::sessionDirectoryName(1234, 7) != AgentRuntime::sessionDirectoryName(1234, 8));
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
