// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentlinetracker.h"

#include <QtTest>

class AgentLineTrackerTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void contiguousBatches();
    void maxBatch();
    void gapOnHeadDecrease();
    void gapOnHistoryDrop();
    void gapOnInvalidate();
    void resetStartsAtHead();
    void noDuplicateIndices();
    void backlogDrainsAcrossAdvance();
    void pendingGapKeepsFirstReason();
    void boundaryNextEqualsDropped();

private:
    static QList<quint64> drain(AgentLineTracker &tracker, quint64 head, quint64 maxBatch = 256);
};

QList<quint64> AgentLineTrackerTest::drain(AgentLineTracker &tracker, quint64 head, quint64 maxBatch)
{
    QList<quint64> indices;
    while (true) {
        const auto batch = tracker.advance(head, maxBatch);
        if (batch.gap || batch.count == 0) {
            return indices;
        }
        for (quint64 index = batch.first; index < batch.first + batch.count; ++index) {
            indices.append(index);
        }
    }
}

void AgentLineTrackerTest::contiguousBatches()
{
    AgentLineTracker tracker;
    tracker.reset(100, 0);
    QCOMPARE(drain(tracker, 103), (QList<quint64>{100, 101, 102}));
    QCOMPARE(tracker.next(), quint64(103));
    QCOMPARE(drain(tracker, 103), QList<quint64>{});
    QCOMPARE(drain(tracker, 105), (QList<quint64>{103, 104}));
    QCOMPARE(tracker.epoch(), quint64(1));
}

void AgentLineTrackerTest::maxBatch()
{
    AgentLineTracker tracker;
    tracker.reset(0, 0);
    const auto batch = tracker.advance(1000, 10);
    QCOMPARE(batch.count, quint64(10));
    QCOMPARE(batch.first, quint64(0));
    QCOMPARE(tracker.next(), quint64(10));
}

void AgentLineTrackerTest::gapOnHeadDecrease()
{
    AgentLineTracker tracker;
    tracker.reset(50, 0);
    tracker.advance(60, 256);
    const quint64 epoch = tracker.epoch();
    const auto batch = tracker.advance(40, 256);
    QVERIFY(batch.gap);
    QCOMPARE(batch.gapReason, QStringLiteral("non-append"));
    QCOMPARE(batch.epoch, epoch + 1);
    QCOMPARE(tracker.next(), quint64(40));
}

void AgentLineTrackerTest::gapOnHistoryDrop()
{
    AgentLineTracker tracker;
    tracker.reset(10, 0);
    tracker.setDropped(20);
    const auto batch = tracker.advance(30, 256);
    QVERIFY(batch.gap);
    QCOMPARE(batch.gapReason, QStringLiteral("history-drop"));
    QCOMPARE(tracker.next(), quint64(30));
}

void AgentLineTrackerTest::gapOnInvalidate()
{
    AgentLineTracker tracker;
    tracker.reset(5, 0);
    tracker.invalidate(QStringLiteral("resize"));
    const auto batch = tracker.advance(9, 256);
    QVERIFY(batch.gap);
    QCOMPARE(batch.gapReason, QStringLiteral("resize"));
    QCOMPARE(tracker.epoch(), quint64(2));
    QCOMPARE(tracker.next(), quint64(9));
    // Gap выдаётся один раз.
    QCOMPARE(tracker.advance(9, 256).gap, false);
}

void AgentLineTrackerTest::resetStartsAtHead()
{
    AgentLineTracker tracker;
    tracker.reset(500, 100, 7);
    QCOMPARE(tracker.next(), quint64(500));
    QCOMPARE(tracker.epoch(), quint64(7));
    QCOMPARE(drain(tracker, 500), QList<quint64>{});
}

void AgentLineTrackerTest::noDuplicateIndices()
{
    AgentLineTracker tracker;
    tracker.reset(0, 0);
    QList<quint64> all;
    for (quint64 head = 1; head <= 300; head += 7) {
        const auto batch = tracker.advance(head, 4);
        for (quint64 index = batch.first; index < batch.first + batch.count; ++index) {
            all.append(index);
        }
    }
    for (int i = 1; i < all.size(); ++i) {
        QVERIFY(all[i] > all[i - 1]);
    }
}

void AgentLineTrackerTest::backlogDrainsAcrossAdvance()
{
    AgentLineTracker tracker;
    tracker.reset(0, 0);
    QCOMPARE(tracker.advance(100, 10).count, quint64(10));
    QCOMPARE(tracker.advance(100, 10).first, quint64(10));
    QCOMPARE(tracker.advance(100, 10).first, quint64(20));
    QCOMPARE(tracker.next(), quint64(30));
}

void AgentLineTrackerTest::pendingGapKeepsFirstReason()
{
    AgentLineTracker tracker;
    tracker.reset(0, 0);
    tracker.invalidate(QStringLiteral("resize"));
    tracker.invalidate(QStringLiteral("source-change"));
    const auto batch = tracker.advance(5, 10);
    QVERIFY(batch.gap);
    QCOMPARE(batch.gapReason, QStringLiteral("resize"));
}

void AgentLineTrackerTest::boundaryNextEqualsDropped()
{
    AgentLineTracker tracker;
    tracker.reset(10, 0);
    tracker.setDropped(10);
    const auto batch = tracker.advance(12, 10);
    QVERIFY(!batch.gap);
    QCOMPARE(batch.first, quint64(10));
    QCOMPARE(batch.count, quint64(2));
}

QTEST_GUILESS_MAIN(AgentLineTrackerTest)

#include "agentlinetrackertest.moc"
