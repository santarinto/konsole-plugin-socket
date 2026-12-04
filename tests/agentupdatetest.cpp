// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentframequeue.h"
#include "agentprotocol.h"
#include "agentupdatecoalescer.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

using namespace AgentProtocol;

namespace
{
UpdateState state(const QString &text, quint64 epoch = 1, Buffer buffer = Buffer::Primary)
{
    return {
        .epoch = epoch,
        .buffer = buffer,
        .snapshot = {
            .columns = 80,
            .rows = 24,
            .lines = {text},
            .cursor = Cursor{0, 0},
        },
    };
}
}

class AgentUpdateTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void updateSerialization();
    void alternateBufferSerialization();
    void snapshotSequenceSerialization();
    void primedSnapshotSuppressesDuplicate();
    void firstUpdateIsImmediate();
    void duplicateStateIsSuppressed();
    void epochChangeIsNotDeduplicated();
    void latestPendingStateWins();
    void fireBeforeDeadlineWaits();
    void continuousOutputDoesNotStarve();
    void resizeAndBufferChangesAreNotDeduplicated();
    void unsentFrameIsReplaced();
    void partialFrameIsFinishedBeforeLatestPending();
    void pendingQueueHoldsOnlyLatest();
    void chunkedFramesRemainIntact();
    void resetDropsActiveAndPending();
};

void AgentUpdateTest::updateSerialization()
{
    const UpdateData update{.seq = 7, .state = state(QStringLiteral("tail  "), 3)};
    const QJsonObject object = updateObject(update);
    QCOMPARE(object.value(QStringLiteral("type")).toString(), QStringLiteral("update"));
    QCOMPARE(object.value(QStringLiteral("seq")).toInteger(), 7);
    QCOMPARE(object.value(QStringLiteral("epoch")).toInteger(), 3);
    QCOMPARE(object.value(QStringLiteral("buffer")).toString(), QStringLiteral("primary"));
    QCOMPARE(object.value(QStringLiteral("columns")).toInt(), 80);
    QCOMPARE(object.value(QStringLiteral("rows")).toInt(), 24);
    QCOMPARE(object.value(QStringLiteral("lines")).toArray().at(0).toString(), QStringLiteral("tail  "));
    QCOMPARE(object.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("row")).toInt(), 0);

    const QByteArray frame = encodeFrame(object);
    QCOMPARE(frame.count('\n'), 1);
    QVERIFY(frame.endsWith('\n'));
    QCOMPARE(QJsonDocument::fromJson(frame).object(), object);
}

void AgentUpdateTest::alternateBufferSerialization()
{
    const UpdateData update{.seq = 8, .state = state(QStringLiteral("alt"), 4, Buffer::Alternate)};
    const QJsonObject object = updateObject(update);
    QCOMPARE(object.value(QStringLiteral("buffer")).toString(), QStringLiteral("alternate"));
    QCOMPARE(object.value(QStringLiteral("seq")).toInteger(), 8);
    QCOMPARE(object.value(QStringLiteral("epoch")).toInteger(), 4);
}

void AgentUpdateTest::snapshotSequenceSerialization()
{
    const auto object = snapshotObject(state(QStringLiteral("same"), 4).snapshot, 7, 4);
    QCOMPARE(object.value(QStringLiteral("type")).toString(), QStringLiteral("snapshot"));
    QCOMPARE(object.value(QStringLiteral("seq")).toInteger(), 7);
    QCOMPARE(object.value(QStringLiteral("epoch")).toInteger(), 4);
    QCOMPARE(object.value(QStringLiteral("columns")).toInt(), 80);
    QCOMPARE(object.value(QStringLiteral("rows")).toInt(), 24);
    QCOMPARE(object.value(QStringLiteral("lines")).toArray().at(0).toString(), QStringLiteral("same"));
}

void AgentUpdateTest::primedSnapshotSuppressesDuplicate()
{
    AgentUpdateCoalescer coalescer;
    coalescer.prime(state(QStringLiteral("same"), 4));
    QCOMPARE(coalescer.sequence(), quint64(0));
    const auto duplicate = coalescer.schedule(state(QStringLiteral("same"), 4), 10);
    QVERIFY(!duplicate.update.has_value());
    QCOMPARE(coalescer.sequence(), quint64(0));

    const auto changed = coalescer.schedule(state(QStringLiteral("changed"), 4), 20);
    QVERIFY(changed.update.has_value());
    QCOMPARE(changed.update->seq, quint64(1));
}

void AgentUpdateTest::firstUpdateIsImmediate()
{
    AgentUpdateCoalescer coalescer;
    const auto result = coalescer.schedule(state(QStringLiteral("first")), 100);
    QVERIFY(result.update.has_value());
    QCOMPARE(result.update->seq, quint64(1));
    QCOMPARE(result.update->state.snapshot.lines.constFirst(), QStringLiteral("first"));
    QVERIFY(!result.deadline.has_value());
    QVERIFY(!coalescer.deadline().has_value());
}

void AgentUpdateTest::duplicateStateIsSuppressed()
{
    AgentUpdateCoalescer coalescer;
    QVERIFY(coalescer.schedule(state(QStringLiteral("same")), 0).update.has_value());
    const auto duplicate = coalescer.schedule(state(QStringLiteral("same")), 10);
    QVERIFY(!duplicate.update.has_value());
    QVERIFY(!duplicate.deadline.has_value());
    QVERIFY(!coalescer.fire(50).update.has_value());

    const auto changed = coalescer.schedule(state(QStringLiteral("changed")), 60);
    QVERIFY(changed.update.has_value());
    QCOMPARE(changed.update->seq, quint64(2));
}

void AgentUpdateTest::epochChangeIsNotDeduplicated()
{
    AgentUpdateCoalescer coalescer;
    QVERIFY(coalescer.schedule(state(QStringLiteral("same"), 1), 0).update.has_value());
    QVERIFY(!coalescer.schedule(state(QStringLiteral("same"), 2), 10).update.has_value());
    const auto result = coalescer.fire(50);
    QVERIFY(result.update.has_value());
    QCOMPARE(result.update->seq, quint64(2));
    QCOMPARE(result.update->state.epoch, quint64(2));
}

void AgentUpdateTest::latestPendingStateWins()
{
    AgentUpdateCoalescer coalescer;
    QVERIFY(coalescer.schedule(state(QStringLiteral("first")), 0).update.has_value());
    QVERIFY(!coalescer.schedule(state(QStringLiteral("old")), 10).update.has_value());
    QVERIFY(!coalescer.schedule(state(QStringLiteral("latest")), 20).update.has_value());
    const auto result = coalescer.fire(50);
    QVERIFY(result.update.has_value());
    QCOMPARE(result.update->state.snapshot.lines.constFirst(), QStringLiteral("latest"));
    QCOMPARE(result.update->seq, quint64(2));
}

void AgentUpdateTest::fireBeforeDeadlineWaits()
{
    AgentUpdateCoalescer coalescer;
    QVERIFY(coalescer.schedule(state(QStringLiteral("first")), 0).update.has_value());
    QVERIFY(!coalescer.schedule(state(QStringLiteral("next")), 10).update.has_value());
    const auto result = coalescer.fire(49);
    QVERIFY(!result.update.has_value());
    QCOMPARE(result.deadline.value(), 50);
    QVERIFY(coalescer.fire(50).update.has_value());
}

void AgentUpdateTest::continuousOutputDoesNotStarve()
{
    AgentUpdateCoalescer coalescer;
    QList<UpdateData> emitted;
    QList<qint64> times;
    for (qint64 now = 0; now < 1000; now += 10) {
        const auto stateText = QStringLiteral("line %1").arg(now);
        auto result = coalescer.schedule(state(stateText), now);
        if (result.update) {
            emitted.append(*result.update);
            times.append(now);
        }
        result = coalescer.fire(now);
        if (result.update) {
            emitted.append(*result.update);
            times.append(now);
        }
    }
    const auto final = coalescer.fire(1000);
    if (final.update) {
        emitted.append(*final.update);
        times.append(1000);
    }

    QCOMPARE(emitted.size(), 21);
    for (qsizetype i = 0; i < emitted.size(); ++i) {
        QCOMPARE(emitted[i].seq, quint64(i + 1));
        if (i > 0) {
            QCOMPARE(times[i] - times[i - 1], AgentUpdateCoalescer::IntervalMs);
        }
    }
    QCOMPARE(emitted.constLast().state.snapshot.lines.constFirst(), QStringLiteral("line 990"));
}

void AgentUpdateTest::resizeAndBufferChangesAreNotDeduplicated()
{
    AgentUpdateCoalescer coalescer;
    QVERIFY(coalescer.schedule(state(QStringLiteral("same")), 0).update.has_value());
    auto resized = state(QStringLiteral("same"));
    resized.snapshot.columns = 100;
    resized.snapshot.rows = 30;
    QVERIFY(!coalescer.schedule(resized, 10).update.has_value());
    const auto resizeResult = coalescer.fire(50);
    QVERIFY(resizeResult.update.has_value());
    QCOMPARE(resizeResult.update->state.snapshot.columns, 100);
    QCOMPARE(resizeResult.update->state.snapshot.rows, 30);

    auto alternate = resized;
    alternate.buffer = Buffer::Alternate;
    QVERIFY(!coalescer.schedule(alternate, 60).update.has_value());
    const auto bufferResult = coalescer.fire(100);
    QVERIFY(bufferResult.update.has_value());
    QVERIFY(bufferResult.update->state.buffer == Buffer::Alternate);
    QCOMPARE(bufferResult.update->seq, quint64(3));
}

void AgentUpdateTest::unsentFrameIsReplaced()
{
    AgentFrameQueue queue;
    queue.offer(QByteArrayLiteral("old\n"));
    queue.offer(QByteArrayLiteral("latest\n"));
    QVERIFY(!queue.hasPending());
    QCOMPARE(queue.activeChunk(100), QByteArrayLiteral("latest\n"));
}

void AgentUpdateTest::partialFrameIsFinishedBeforeLatestPending()
{
    AgentFrameQueue queue;
    QByteArray received;
    queue.offer(QByteArrayLiteral("first\n"));
    QCOMPARE(queue.activeChunk(2), QByteArrayLiteral("fi"));
    received += QByteArrayLiteral("fi");
    queue.advance(2);
    queue.offer(QByteArrayLiteral("old pending\n"));
    queue.offer(QByteArrayLiteral("latest pending\n"));
    QVERIFY(queue.hasPending());

    while (queue.hasActive()) {
        const auto chunk = queue.activeChunk(2);
        received += chunk;
        queue.advance(chunk.size());
    }
    QCOMPARE(received, QByteArrayLiteral("first\nlatest pending\n"));
    QVERIFY(!queue.hasPending());
}

void AgentUpdateTest::pendingQueueHoldsOnlyLatest()
{
    AgentFrameQueue queue;
    queue.offer(QByteArrayLiteral("active\n"));
    queue.advance(1);
    queue.offer(QByteArrayLiteral("one\n"));
    QCOMPARE(queue.pendingCount(), 1);
    queue.offer(QByteArrayLiteral("two\n"));
    QCOMPARE(queue.pendingCount(), 1);
    queue.offer(QByteArrayLiteral("three\n"));
    QCOMPARE(queue.pendingCount(), 1);
    QCOMPARE(queue.activeBytesRemaining(), 6);
}

void AgentUpdateTest::chunkedFramesRemainIntact()
{
    AgentFrameQueue queue;
    queue.offer(QByteArrayLiteral("{\"type\":\"update\"}\n"));
    QByteArray received;
    while (queue.hasActive()) {
        const auto chunk = queue.activeChunk(1);
        received += chunk;
        queue.advance(chunk.size());
    }
    QCOMPARE(received, QByteArrayLiteral("{\"type\":\"update\"}\n"));
    QCOMPARE(received.count('\n'), 1);
}

void AgentUpdateTest::resetDropsActiveAndPending()
{
    AgentFrameQueue queue;
    queue.offer(QByteArrayLiteral("active\n"));
    queue.advance(1);
    queue.offer(QByteArrayLiteral("pending\n"));
    queue.reset();
    QVERIFY(!queue.hasActive());
    QVERIFY(!queue.hasPending());
    QCOMPARE(queue.activeBytesRemaining(), 0);
}

QTEST_GUILESS_MAIN(AgentUpdateTest)

#include "agentupdatetest.moc"
