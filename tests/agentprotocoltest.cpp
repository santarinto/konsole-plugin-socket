// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentprotocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

using namespace AgentProtocol;

namespace
{
QByteArray paddedSnapshot(int size)
{
    QByteArray frame = QByteArrayLiteral("{\"type\":\"snapshot\"}");
    frame += QByteArray(size - frame.size(), ' ');
    return frame;
}
}

class AgentProtocolTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void fragmentedFrames();
    void multipleFrames();
    void resetDiscardsPartialFrame();
    void frameSizeBoundary();
    void oversizedFrameWithoutNewline();
    void invalidInput_data();
    void invalidInput();
    void validInput();
    void multilineText();
    void pasteSafeText();
    void prepareText_data();
    void prepareText();
    void prepareTextSubmit();
    void animalTitleFormat();
    void unknownInput();
    void snapshotIdTypes();
    void inputAckIds();
    void historyInput();
    void snapshotSerialization();
    void emptySnapshot();
    void linesInput();
    void linesSerialization();
    void byeAndErrorSerialization();
};

void AgentProtocolTest::fragmentedFrames()
{
    const QList<QByteArray> frames{
        QByteArrayLiteral("{\"type\":\"text\",\"text\":\"e\\u0301\"}"),
        QByteArrayLiteral("{\"type\":\"key\",\"key\":\"enter\"}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"id\":7}"),
    };

    FrameDecoder decoder;
    QList<FrameEvent> events;
    for (const auto &frame : frames) {
        const QByteArray line = frame + '\n';
        for (const auto byte : line) {
            decoder.append(QByteArray(1, byte));
            events.append(decoder.takeEvents());
        }
    }

    QCOMPARE(events.size(), 3);
    for (int i = 0; i < events.size(); ++i) {
        QVERIFY(events[i].kind == FrameKind::Frame);
        QCOMPARE(events[i].bytes, frames[i]);
        QVERIFY(parseInput(events[i].bytes).error == InputError::None);
    }
}

void AgentProtocolTest::multipleFrames()
{
    FrameDecoder decoder;
    decoder.append(QByteArrayLiteral("{\"type\":\"snapshot\"}\n{\"type\":\"key\",\"key\":\"tab\"}\n{\"type\":\"text\",\"text\":\"ok\"}\n"));
    const auto events = decoder.takeEvents();
    QCOMPARE(events.size(), 3);
    QVERIFY(parseInput(events[0].bytes).message.type == InputType::Snapshot);
    QVERIFY(parseInput(events[1].bytes).message.type == InputType::Key);
    QVERIFY(parseInput(events[2].bytes).message.type == InputType::Text);
    QVERIFY(decoder.takeEvents().isEmpty());
}

void AgentProtocolTest::resetDiscardsPartialFrame()
{
    FrameDecoder decoder;
    decoder.append(QByteArrayLiteral("{\"type\":\"snapshot\""));
    QVERIFY(decoder.takeEvents().isEmpty());
    decoder.reset();
    decoder.append(QByteArrayLiteral("{\"type\":\"key\",\"key\":\"enter\"}\n"));
    const auto events = decoder.takeEvents();
    QCOMPARE(events.size(), 1);
    QVERIFY(parseInput(events[0].bytes).message.type == InputType::Key);
}

void AgentProtocolTest::frameSizeBoundary()
{
    for (const int size : {int(MaxFrameSize - 1), int(MaxFrameSize)}) {
        FrameDecoder decoder;
        decoder.append(paddedSnapshot(size) + '\n');
        const auto events = decoder.takeEvents();
        QCOMPARE(events.size(), 1);
        QVERIFY(events[0].kind == FrameKind::Frame);
        QCOMPARE(events[0].bytes.size(), size);
        QVERIFY(parseInput(events[0].bytes).error == InputError::None);
    }

    FrameDecoder decoder;
    decoder.append(paddedSnapshot(MaxFrameSize + 1) + '\n');
    decoder.append(QByteArrayLiteral("{\"type\":\"snapshot\"}\n"));
    const auto events = decoder.takeEvents();
    QCOMPARE(events.size(), 2);
    QVERIFY(events[0].kind == FrameKind::BadRequest);
    QVERIFY(events[1].kind == FrameKind::Frame);
    QVERIFY(parseInput(events[1].bytes).message.type == InputType::Snapshot);
}

void AgentProtocolTest::oversizedFrameWithoutNewline()
{
    FrameDecoder decoder;
    decoder.append(QByteArray(MaxFrameSize + 1, ' '));
    auto events = decoder.takeEvents();
    QCOMPARE(events.size(), 1);
    QVERIFY(events[0].kind == FrameKind::BadRequest);

    decoder.append(QByteArrayLiteral("still discarded"));
    QVERIFY(decoder.takeEvents().isEmpty());
    decoder.append(QByteArrayLiteral("\n"));
    QVERIFY(decoder.takeEvents().isEmpty());
    decoder.append(QByteArrayLiteral("{\"type\":\"snapshot\"}\n"));
    events = decoder.takeEvents();
    QCOMPARE(events.size(), 1);
    QVERIFY(events[0].kind == FrameKind::Frame);
}

void AgentProtocolTest::invalidInput_data()
{
    QTest::addColumn<QByteArray>("frame");
    QTest::newRow("invalid-json") << QByteArrayLiteral("{");
    QTest::newRow("array") << QByteArrayLiteral("[]");
    QTest::newRow("scalar") << QByteArrayLiteral("null");
    QTest::newRow("missing-type") << QByteArrayLiteral("{}");
    QTest::newRow("non-string-type") << QByteArrayLiteral("{\"type\":1}");
    QTest::newRow("missing-text") << QByteArrayLiteral("{\"type\":\"text\"}");
    QTest::newRow("non-string-text") << QByteArrayLiteral("{\"type\":\"text\",\"text\":1}");
    QTest::newRow("control-text") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\\tb\"}");
    QTest::newRow("escape-text") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\\u001bb\"}");
    QTest::newRow("bidi-text") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\\u202eb\"}");
    QTest::newRow("non-bool-submit") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\",\"submit\":1}");
    QTest::newRow("string-submit") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\",\"submit\":\"yes\"}");
    QTest::newRow("null-submit") << QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\",\"submit\":null}");
}

void AgentProtocolTest::invalidInput()
{
    QFETCH(QByteArray, frame);
    QVERIFY(parseInput(frame).error == InputError::BadRequest);
}

void AgentProtocolTest::validInput()
{
    const auto text = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"中 e\\u0301\"}"));
    QVERIFY(text.error == InputError::None);
    QVERIFY(text.message.type == InputType::Text);
    QCOMPARE(text.message.value, QString::fromUtf8("中 e\u0301"));
    QVERIFY(!text.message.submit);

    const auto submit = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"hi\",\"submit\":true,\"id\":\"s1\"}"));
    QVERIFY(submit.error == InputError::None);
    QVERIFY(submit.message.submit);
    QCOMPARE(submit.message.id, QJsonValue(QStringLiteral("s1")));

    const auto noSubmit = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"hi\",\"submit\":false}"));
    QVERIFY(noSubmit.error == InputError::None);
    QVERIFY(!noSubmit.message.submit);

    const QStringList keys{
        QStringLiteral("enter"), QStringLiteral("tab"), QStringLiteral("escape"), QStringLiteral("backspace"),
        QStringLiteral("up"), QStringLiteral("down"), QStringLiteral("left"), QStringLiteral("right"),
        QStringLiteral("home"), QStringLiteral("end"), QStringLiteral("pageup"), QStringLiteral("pagedown"),
        QStringLiteral("ctrl-c"), QStringLiteral("ctrl-d"), QStringLiteral("ctrl-z"),
    };
    for (const auto &key : keys) {
        const QJsonObject object{{QStringLiteral("type"), QStringLiteral("key")}, {QStringLiteral("key"), key}};
        const auto result = parseInput(QJsonDocument(object).toJson(QJsonDocument::Compact));
        QVERIFY(result.error == InputError::None);
        QVERIFY(result.message.type == InputType::Key);
        QCOMPARE(result.message.value, key);
    }
}

void AgentProtocolTest::multilineText()
{
    const auto lf = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"one\\ntwo\"}"));
    QVERIFY(lf.error == InputError::None);
    QCOMPARE(lf.message.value, QStringLiteral("one\ntwo"));

    const auto crlf = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"one\\r\\ntwo\"}"));
    QVERIFY(crlf.error == InputError::None);
    QCOMPARE(crlf.message.value, QStringLiteral("one\r\ntwo"));

    // A paste terminator is stripped before delivery, so it is not a control error.
    const auto terminator = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\\u001b[201~b\"}"));
    QVERIFY(terminator.error == InputError::None);

    // But a terminator does not hide another control character.
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"a\\u001b[201~\\tb\"}")).error == InputError::BadRequest);
}

void AgentProtocolTest::pasteSafeText()
{
    using AgentProtocol::pasteSafeText;

    QCOMPARE(pasteSafeText(QStringLiteral("plain text")), QStringLiteral("plain text"));
    QCOMPARE(pasteSafeText(QStringLiteral("a\x1b[201~b")), QStringLiteral("ab"));
    // Removing the inner terminator joins its neighbours into a new one.
    QCOMPARE(pasteSafeText(QStringLiteral("a\x1b[20\x1b[201~1~b")), QStringLiteral("ab"));
    QCOMPARE(pasteSafeText(QStringLiteral("a\x1b[201~\nb")), QStringLiteral("a\nb"));
    QCOMPARE(pasteSafeText(QStringLiteral("\x1b[201~\x1b[201~")), QString());

    // Worst case: N terminators split into their halves. Repeated single
    // removals would rescan the whole string N times; this must stay linear.
    const int count = 200000;
    const QString large = QStringLiteral("\x1b[201").repeated(count) + QStringLiteral("~").repeated(count);
    QElapsedTimer timer;
    timer.start();
    const QString cleaned = pasteSafeText(large);
    const qint64 elapsed = timer.elapsed();
    QVERIFY(cleaned.isEmpty());
    QVERIFY2(elapsed < 5000, qPrintable(QStringLiteral("took %1 ms").arg(elapsed)));
}

void AgentProtocolTest::prepareText_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<bool>("pasteEnabled");
    QTest::addColumn<TextDelivery>("delivery");
    QTest::addColumn<QString>("value");

    QTest::newRow("single-line") << QStringLiteral("hello") << true << TextDelivery::BracketedPaste
                                 << QStringLiteral("\x1b[200~hello\x1b[201~");
    QTest::newRow("single-line-paste-off") << QStringLiteral("hello") << false << TextDelivery::Direct
                                         << QStringLiteral("hello");
    QTest::newRow("empty") << QString() << true << TextDelivery::Direct << QString();
    QTest::newRow("empty-paste-off") << QString() << false << TextDelivery::Direct << QString();
    QTest::newRow("multiline-paste-on") << QStringLiteral("a\nb") << true << TextDelivery::BracketedPaste
                                       << QStringLiteral("\x1b[200~a\nb\x1b[201~");
    QTest::newRow("multiline-paste-off") << QStringLiteral("a\nb") << false << TextDelivery::Rejected << QString();
    QTest::newRow("crlf") << QStringLiteral("a\r\nb") << true << TextDelivery::BracketedPaste
                         << QStringLiteral("\x1b[200~a\nb\x1b[201~");
    QTest::newRow("cr") << QStringLiteral("a\rb") << true << TextDelivery::BracketedPaste
                       << QStringLiteral("\x1b[200~a\nb\x1b[201~");
    QTest::newRow("crlf-paste-off") << QStringLiteral("a\r\nb") << false << TextDelivery::Rejected << QString();
    QTest::newRow("terminator-only") << QStringLiteral("\x1b[201~") << true << TextDelivery::Direct << QString();
    QTest::newRow("embedded-terminator") << QStringLiteral("a\x1b[201~b") << true << TextDelivery::BracketedPaste
                                        << QStringLiteral("\x1b[200~ab\x1b[201~");
    QTest::newRow("nested-terminator") << QStringLiteral("a\x1b[20\x1b[201~1~b") << true << TextDelivery::BracketedPaste
                                      << QStringLiteral("\x1b[200~ab\x1b[201~");
    QTest::newRow("multiline-terminator") << QStringLiteral("a\x1b[201~\nb") << true << TextDelivery::BracketedPaste
                                         << QStringLiteral("\x1b[200~a\nb\x1b[201~");
}

void AgentProtocolTest::prepareText()
{
    QFETCH(QString, text);
    QFETCH(bool, pasteEnabled);
    QFETCH(TextDelivery, delivery);
    QFETCH(QString, value);

    // prepareText receives what parseInput produced: already paste-safe text.
    const auto prepared = AgentProtocol::prepareText(AgentProtocol::pasteSafeText(text), pasteEnabled);
    QVERIFY(prepared.delivery == delivery);
    QCOMPARE(prepared.value, value);
    if (prepared.delivery == TextDelivery::BracketedPaste) {
        QVERIFY(prepared.value.startsWith(QStringLiteral("\x1b[200~")));
        QVERIFY(prepared.value.endsWith(QStringLiteral("\x1b[201~")));
        QCOMPARE(prepared.value.count(QStringLiteral("\x1b[201~")), 1);
    }
}

void AgentProtocolTest::prepareTextSubmit()
{
    // submit appends CR inside the same prepared unit: after the paste
    // terminator for bracketed paste, after the direct text otherwise.
    auto prepared = AgentProtocol::prepareText(QStringLiteral("hello"), true, true);
    QVERIFY(prepared.delivery == TextDelivery::BracketedPaste);
    QCOMPARE(prepared.value, QStringLiteral("\x1b[200~hello\x1b[201~\r"));

    prepared = AgentProtocol::prepareText(QStringLiteral("hello"), false, true);
    QVERIFY(prepared.delivery == TextDelivery::Direct);
    QCOMPARE(prepared.value, QStringLiteral("hello\r"));

    prepared = AgentProtocol::prepareText(QStringLiteral("a\nb"), true, true);
    QVERIFY(prepared.delivery == TextDelivery::BracketedPaste);
    QCOMPARE(prepared.value, QStringLiteral("\x1b[200~a\nb\x1b[201~\r"));

    // A refused text must not press Enter either: nothing is typed at all.
    prepared = AgentProtocol::prepareText(QStringLiteral("a\nb"), false, true);
    QVERIFY(prepared.delivery == TextDelivery::Rejected);
    QVERIFY(prepared.value.isEmpty());

    // CRLF is normalized to LF first, so it hits the same refusal.
    prepared = AgentProtocol::prepareText(QStringLiteral("a\r\nb"), false, true);
    QVERIFY(prepared.delivery == TextDelivery::Rejected);
    QVERIFY(prepared.value.isEmpty());

    // Enter-only is a bare CR in both modes.
    prepared = AgentProtocol::prepareText(QString(), true, true);
    QVERIFY(prepared.delivery == TextDelivery::Direct);
    QCOMPARE(prepared.value, QStringLiteral("\r"));
    prepared = AgentProtocol::prepareText(QString(), false, true);
    QVERIFY(prepared.delivery == TextDelivery::Direct);
    QCOMPARE(prepared.value, QStringLiteral("\r"));

    // Without submit the prepared value is unchanged.
    prepared = AgentProtocol::prepareText(QStringLiteral("hello"), true, false);
    QCOMPARE(prepared.value, QStringLiteral("\x1b[200~hello\x1b[201~"));
    prepared = AgentProtocol::prepareText(QStringLiteral("hello"), false);
    QCOMPARE(prepared.value, QStringLiteral("hello"));
}

void AgentProtocolTest::animalTitleFormat()
{
    using AgentProtocol::animalTitleFormat;
    using AgentProtocol::matchingAnimalPrefix;

    QCOMPARE(animalTitleFormat(QStringLiteral("%d : %n"), QStringLiteral("fox")), QStringLiteral("fox — %d : %n"));
    QCOMPARE(animalTitleFormat(QStringLiteral("(%u) %H"), QStringLiteral("owl")), QStringLiteral("owl — (%u) %H"));
    QCOMPARE(animalTitleFormat(QString(), QStringLiteral("fox")), QStringLiteral("fox"));
    // Already prefixed with the same animal: unchanged (re-enable is idempotent).
    QCOMPARE(animalTitleFormat(QStringLiteral("fox — %d : %n"), QStringLiteral("fox")), QStringLiteral("fox — %d : %n"));
    QCOMPARE(animalTitleFormat(QStringLiteral("fox"), QStringLiteral("fox")), QStringLiteral("fox"));
    QCOMPARE(animalTitleFormat(QStringLiteral("%d : %n"), QString()), QStringLiteral("%d : %n"));
    // Suffixed names (after the base list is exhausted) behave the same.
    QCOMPARE(animalTitleFormat(QStringLiteral("%d : %n"), QStringLiteral("fox-2")), QStringLiteral("fox-2 — %d : %n"));
    QCOMPARE(animalTitleFormat(QStringLiteral("fox-2 — %d : %n"), QStringLiteral("fox-2")), QStringLiteral("fox-2 — %d : %n"));

    const QStringList animals{QStringLiteral("fox"), QStringLiteral("owl")};
    QCOMPARE(matchingAnimalPrefix(QStringLiteral("owl — %d : %n"), animals), QStringLiteral("owl"));
    QCOMPARE(matchingAnimalPrefix(QStringLiteral("fox"), animals), QStringLiteral("fox"));
    QCOMPARE(matchingAnimalPrefix(QStringLiteral("%d : %n"), animals), QString());
    QCOMPARE(matchingAnimalPrefix(QStringLiteral("foxglove — %d"), animals), QString());
}

void AgentProtocolTest::unknownInput()
{
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"unknown\"}")).error == InputError::Ignored);
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"key\",\"key\":\"unknown\"}")).error == InputError::UnknownKey);
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"key\",\"key\":1}")).error == InputError::UnknownKey);
}

void AgentProtocolTest::snapshotIdTypes()
{
    const QList<QJsonValue> ids{
        QJsonValue(),
        QStringLiteral("request"),
        42.0,
        true,
        QJsonValue::Null,
        QJsonObject{{QStringLiteral("nested"), 1}},
        QJsonArray{1, QStringLiteral("two")},
    };
    for (const auto &id : ids) {
        QJsonObject object{{QStringLiteral("type"), QStringLiteral("snapshot")}};
        object.insert(QStringLiteral("id"), id);
        const auto result = parseInput(QJsonDocument(object).toJson(QJsonDocument::Compact));
        QVERIFY(result.error == InputError::None);
        QVERIFY(result.message.type == InputType::Snapshot);
        QVERIFY(result.message.id == id);
    }

    const auto absent = parseInput(QByteArrayLiteral("{\"type\":\"snapshot\"}"));
    QVERIFY(absent.message.id.isUndefined());
}

void AgentProtocolTest::inputAckIds()
{
    const auto text = parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"hello\",\"id\":\"text-1\"}"));
    QVERIFY(text.error == InputError::None);
    QCOMPARE(text.message.id, QJsonValue(QStringLiteral("text-1")));

    const auto key = parseInput(QByteArrayLiteral("{\"type\":\"key\",\"key\":\"enter\",\"id\":42}"));
    QVERIFY(key.error == InputError::None);
    QCOMPARE(key.message.id, QJsonValue(42));

    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"text\",\"text\":\"hello\"}")).message.id.isUndefined());
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"key\",\"key\":\"enter\"}")).message.id.isUndefined());
    QCOMPARE(okFrame(QStringLiteral("text-1")), QByteArrayLiteral("{\"id\":\"text-1\",\"type\":\"ok\"}\n"));
}

void AgentProtocolTest::historyInput()
{
    for (const int count : {1, MaxHistoryLines}) {
        const QJsonObject request{{QStringLiteral("type"), QStringLiteral("snapshot")},
                                  {QStringLiteral("id"), QStringLiteral("history")},
                                  {QStringLiteral("history"), count}};
        const auto result = parseInput(QJsonDocument(request).toJson(QJsonDocument::Compact));
        QVERIFY(result.error == InputError::None);
        QVERIFY(result.message.type == InputType::Snapshot);
        QCOMPARE(result.message.history, count);
        QCOMPARE(result.message.id, QJsonValue(QStringLiteral("history")));
    }

    const auto absent = parseInput(QByteArrayLiteral("{\"type\":\"snapshot\"}"));
    QCOMPARE(absent.message.history, 0);
    const QList<QByteArray> invalid{
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":0}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":-1}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":2001}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":1.5}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":\"10\"}"),
        QByteArrayLiteral("{\"type\":\"snapshot\",\"history\":null}"),
    };
    for (const auto &frame : invalid) {
        QVERIFY(parseInput(frame).error == InputError::BadRequest);
    }
}

void AgentProtocolTest::snapshotSerialization()
{
    const SnapshotData snapshot{
        .columns = 4,
        .rows = 3,
        .lines = {QString(), QStringLiteral("tail  "), QString::fromUtf8("e\u0301")},
        .cursor = Cursor{1, 2},
    };
    const QJsonObject object = snapshotObject(snapshot);
    QVERIFY(object.value(QStringLiteral("type")) == QStringLiteral("snapshot"));
    QCOMPARE(object.value(QStringLiteral("columns")).toInt(), 4);
    QCOMPARE(object.value(QStringLiteral("rows")).toInt(), 3);
    const auto lines = object.value(QStringLiteral("lines")).toArray();
    QCOMPARE(lines.size(), 3);
    QVERIFY(lines[0] == QString());
    QVERIFY(lines[1] == QStringLiteral("tail  "));
    QVERIFY(lines[2] == QString::fromUtf8("e\u0301"));
    QCOMPARE(object.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("row")).toInt(), 1);
    QCOMPARE(object.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("column")).toInt(), 2);

    const QByteArray frame = encodeFrame(object);
    QVERIFY(frame.endsWith('\n'));
    QCOMPARE(frame.count('\n'), 1);
    QVERIFY(QJsonDocument::fromJson(frame).object() == object);
}

void AgentProtocolTest::emptySnapshot()
{
    const QJsonObject object = snapshotObject({});
    QCOMPARE(object.value(QStringLiteral("columns")).toInt(), 0);
    QCOMPARE(object.value(QStringLiteral("rows")).toInt(), 0);
    QVERIFY(object.value(QStringLiteral("lines")).toArray().isEmpty());
    QVERIFY(object.value(QStringLiteral("cursor")).isNull());
}

void AgentProtocolTest::linesInput()
{
    const auto enabled = parseInput(QByteArrayLiteral("{\"type\":\"lines\",\"enabled\":true}"));
    QVERIFY(enabled.error == InputError::None);
    QVERIFY(enabled.message.type == InputType::Lines);
    QVERIFY(enabled.message.enabled);
    const auto disabled = parseInput(QByteArrayLiteral("{\"type\":\"lines\",\"enabled\":false}"));
    QVERIFY(!disabled.message.enabled);
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"lines\"}")).error == InputError::BadRequest);
    QVERIFY(parseInput(QByteArrayLiteral("{\"type\":\"lines\",\"enabled\":1}")).error == InputError::BadRequest);
}

void AgentProtocolTest::linesSerialization()
{
    const QList<LineData> rows{{7, QStringLiteral("abc  "), false}, {8, QStringLiteral("d"), true}};
    const auto lines = linesObject(3, rows);
    QCOMPARE(lines.value(QStringLiteral("type")).toString(), QStringLiteral("lines"));
    QCOMPARE(lines.value(QStringLiteral("epoch")).toVariant().toULongLong(), quint64(3));
    const auto array = lines.value(QStringLiteral("lines")).toArray();
    QCOMPARE(array.size(), 2);
    QCOMPARE(array[0].toObject().value(QStringLiteral("text")).toString(), QStringLiteral("abc  "));
    QVERIFY(array[1].toObject().value(QStringLiteral("wrapped")).toBool());

    const auto history = historyObject(5, 12, rows);
    QCOMPARE(history.value(QStringLiteral("dropped")).toVariant().toULongLong(), quint64(5));
    QCOMPARE(history.value(QStringLiteral("next")).toVariant().toULongLong(), quint64(12));
    QCOMPARE(history.value(QStringLiteral("lines")).toArray(), array);

    const auto gap = gapObject(4, QStringLiteral("resize"), 42);
    QCOMPARE(gap.value(QStringLiteral("type")).toString(), QStringLiteral("gap"));
    QCOMPARE(gap.value(QStringLiteral("reason")).toString(), QStringLiteral("resize"));
    QCOMPARE(gap.value(QStringLiteral("next")).toVariant().toULongLong(), quint64(42));
}

void AgentProtocolTest::byeAndErrorSerialization()
{
    QCOMPARE(byeFrame(), QByteArrayLiteral("{\"type\":\"bye\"}\n"));
    QCOMPARE(errorFrame(QByteArrayLiteral("bad-request")), QByteArrayLiteral("{\"code\":\"bad-request\",\"type\":\"error\"}\n"));
}

QTEST_GUILESS_MAIN(AgentProtocolTest)

#include "agentprotocoltest.moc"
