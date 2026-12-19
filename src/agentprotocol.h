// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace AgentProtocol
{
inline constexpr qint64 MaxFrameSize = 8 * 1024 * 1024;
inline constexpr int MaxHistoryLines = 2000;

enum class FrameKind {
    Frame,
    BadRequest,
};

struct FrameEvent {
    FrameKind kind;
    QByteArray bytes;
};

class FrameDecoder
{
public:
    void append(const QByteArray &data);
    QList<FrameEvent> takeEvents();
    void reset();

private:
    QByteArray _buffer;
    bool _discardUntilNewline = false;
};

enum class InputType {
    Text,
    Key,
    Snapshot,
    Lines,
};

struct InputMessage {
    InputType type = InputType::Snapshot;
    QString value;
    QJsonValue id;
    bool enabled = false;
    int history = 0;
    bool submit = false;
};

enum class InputError {
    None,
    BadRequest,
    UnknownKey,
    Ignored,
};

struct InputResult {
    InputMessage message;
    InputError error = InputError::None;
};

enum class TextDelivery {
    Direct,
    BracketedPaste,
    Rejected,
};

struct PreparedText {
    TextDelivery delivery = TextDelivery::Direct;
    QString value;
};

struct Cursor {
    int row;
    int column;

    bool operator==(const Cursor &) const = default;
};

struct SnapshotData {
    int columns = 0;
    int rows = 0;
    QStringList lines;
    std::optional<Cursor> cursor;

    bool operator==(const SnapshotData &) const = default;
};

enum class Buffer {
    Primary,
    Alternate,
};

struct UpdateState {
    quint64 epoch = 0;
    Buffer buffer = Buffer::Primary;
    SnapshotData snapshot;

    bool operator==(const UpdateState &) const = default;
};

struct UpdateData {
    quint64 seq = 0;
    UpdateState state;
};

struct LineData {
    quint64 index = 0;
    QString text;
    bool wrapped = false;
};

InputResult parseInput(const QByteArray &frame);
/// Removes every ESC[201~ from the text, including ones formed by removals.
QString pasteSafeText(const QString &text);
/// Wraps text for delivery; the text must already be paste-safe. With
/// `submit`, a CR follows the delivered text in the same unit, so the text
/// and Enter reach the terminal back to back with no client round-trip in
/// between; a rejected delivery stays empty and never presses Enter.
PreparedText prepareText(const QString &text, bool bracketedPasteEnabled, bool submit = false);
/// Tab title format with the animal name prepended to the existing format:
/// "fox — %d : %n". An empty format yields the bare animal name; a format
/// already prefixed with this animal is returned unchanged.
QString animalTitleFormat(const QString &existingFormat, const QString &animalName);
/// The animal from `animals` that already prefixes `format` (as the whole
/// format or followed by " — "), or an empty string when none matches.
QString matchingAnimalPrefix(const QString &format, const QStringList &animals);
QJsonObject snapshotObject(const SnapshotData &snapshot);
QJsonObject snapshotObject(const SnapshotData &snapshot, quint64 seq, quint64 epoch);
QJsonObject updateObject(const UpdateData &update);
QJsonObject commandObject(const QString &source, const QString &event, quint64 commandId, const QString &status, const std::optional<int> &exitCode);
QJsonObject linesObject(quint64 epoch, const QList<LineData> &lines);
QJsonObject historyObject(quint64 dropped, quint64 next, const QList<LineData> &lines);
QJsonObject gapObject(quint64 epoch, const QString &reason, quint64 next);
QByteArray encodeFrame(const QJsonObject &object);
QByteArray byeFrame();
QByteArray okFrame(const QJsonValue &id);
QByteArray errorFrame(const QByteArray &code);
}
