// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentprotocol.h"
#include "agentsocketwriter.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
QByteArray updateFrame(quint64 seq, qsizetype payloadSize = 16)
{
    const QByteArray payload = QByteArray(payloadSize, 'x');
    return QByteArrayLiteral("{\"type\":\"update\",\"seq\":") + QByteArray::number(seq)
        + QByteArrayLiteral(",\"payload\":\"") + payload + QByteArrayLiteral("\"}\n");
}

class LocalPair
{
public:
    bool open()
    {
        if (!server.listen(directory.path() + QStringLiteral("/socket"))) {
            return false;
        }
        client.connectToServer(server.fullServerName());
        if (!client.waitForConnected(1000) || !server.waitForNewConnection(1000)) {
            return false;
        }
        writer = new AgentSocketWriter(server.nextPendingConnection(), &server);
        return true;
    }

    QTemporaryDir directory;
    QLocalServer server;
    QLocalSocket client;
    AgentSocketWriter *writer = nullptr;
};
}

class AgentSocketWriterTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void fastClientReceivesAllFrames();
    void nonReadingClientDoesNotBlockFastClientOrGrowBuffers();
    void slowClientReceivesWholeFramesAndLatestState();
    void disconnectMidFrameClearsQueue();
    void byeStopsUpdates();
    void byeSurvivesParentDeletion();
    void reliableFramesSurviveUpdatePressure();
};

void AgentSocketWriterTest::fastClientReceivesAllFrames()
{
    LocalPair pair;
    QVERIFY(pair.open());
    const QList<QByteArray> frames{updateFrame(1), updateFrame(2), updateFrame(3)};
    for (const auto &frame : frames) {
        pair.writer->offer(frame);
        QTRY_VERIFY(pair.client.bytesAvailable() >= frame.size());
        QCOMPARE(pair.client.readAll(), frame);
    }
}

void AgentSocketWriterTest::nonReadingClientDoesNotBlockFastClientOrGrowBuffers()
{
    LocalPair slow;
    LocalPair fast;
    QVERIFY(slow.open());
    QVERIFY(fast.open());

    for (quint64 seq = 1; seq <= 20; ++seq) {
        slow.writer->offer(updateFrame(seq, 256 * 1024));
        QVERIFY(slow.writer->pendingCount() <= 1);
        QVERIFY(slow.writer->bytesToWrite() <= AgentSocketWriter::MaxWriteChunk);
    }

    const QList<QByteArray> fastFrames{updateFrame(101), updateFrame(102), updateFrame(103)};
    for (const auto &frame : fastFrames) {
        fast.writer->offer(frame);
        QTRY_VERIFY(fast.client.bytesAvailable() >= frame.size());
        QCOMPARE(fast.client.readAll(), frame);
        QVERIFY(slow.writer->pendingCount() <= 1);
        QVERIFY(slow.writer->bytesToWrite() <= AgentSocketWriter::MaxWriteChunk);
    }
}

void AgentSocketWriterTest::slowClientReceivesWholeFramesAndLatestState()
{
    LocalPair pair;
    QVERIFY(pair.open());
    const QByteArray first = updateFrame(1, 192 * 1024);
    const QByteArray latest = updateFrame(3);
    pair.writer->offer(first);
    pair.writer->offer(updateFrame(2, 128 * 1024));
    pair.writer->offer(latest);

    QTRY_VERIFY(pair.client.bytesAvailable() >= first.size() + latest.size());
    QCOMPARE(pair.client.readAll(), first + latest);
}

void AgentSocketWriterTest::disconnectMidFrameClearsQueue()
{
    LocalPair pair;
    QVERIFY(pair.open());
    bool cleared = false;
    connect(pair.writer, &AgentSocketWriter::closed, this, [&cleared](AgentSocketWriter *writer) {
        cleared = !writer->hasActive() && !writer->hasPending();
    });
    pair.writer->offer(updateFrame(1, 2 * 1024 * 1024));
    pair.writer->offer(updateFrame(2));
    QVERIFY(pair.writer->hasActive());
    pair.client.disconnectFromServer();
    QTRY_VERIFY(cleared);
}

void AgentSocketWriterTest::byeStopsUpdates()
{
    LocalPair pair;
    QVERIFY(pair.open());
    const QByteArray first = updateFrame(1);
    pair.writer->offer(first);
    QTRY_VERIFY(pair.client.bytesAvailable() >= first.size());
    QCOMPARE(pair.client.readAll(), first);

    const QByteArray bye = AgentProtocol::byeFrame();
    pair.writer->finish(bye);
    pair.writer->offer(updateFrame(2));
    QTRY_VERIFY(pair.client.bytesAvailable() >= bye.size());
    QCOMPARE(pair.client.readAll(), bye);
    QVERIFY(!pair.writer->acceptsUpdates());
    QTRY_VERIFY(pair.client.state() != QLocalSocket::ConnectedState);
}

void AgentSocketWriterTest::byeSurvivesParentDeletion()
{
    LocalPair pair;
    QVERIFY(pair.open());
    auto *owner = new QObject;
    pair.writer->setParent(owner);
    pair.writer->finish(AgentProtocol::byeFrame());
    owner->deleteLater();
    QTRY_VERIFY(pair.client.bytesAvailable() >= AgentProtocol::byeFrame().size());
    QCOMPARE(pair.client.readAll(), AgentProtocol::byeFrame());
}

void AgentSocketWriterTest::reliableFramesSurviveUpdatePressure()
{
    LocalPair pair;
    QVERIFY(pair.open());
    // Большой update занимает сокет, затем идут edge-события.
    pair.writer->offer(updateFrame(1, 32 * 1024));
    const QList<QByteArray> commands{
        QByteArrayLiteral("{\"type\":\"command\",\"event\":\"started\",\"commandId\":1}\n"),
        QByteArrayLiteral("{\"type\":\"command\",\"event\":\"finished\",\"commandId\":1}\n"),
    };
    for (const auto &frame : commands) {
        pair.writer->offerReliable(frame);
    }
    for (quint64 seq = 2; seq <= 10; ++seq) {
        pair.writer->offer(updateFrame(seq));
    }

    QByteArray received;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        received += pair.client.readAll();
        if (received.contains(commands[0]) && received.contains(commands[1])) {
            break;
        }
    }
    const qsizetype first = received.indexOf(commands[0]);
    const qsizetype second = received.indexOf(commands[1]);
    QVERIFY(first >= 0);
    QVERIFY(second > first);
}

QTEST_GUILESS_MAIN(AgentSocketWriterTest)

#include "agentsocketwritertest.moc"
