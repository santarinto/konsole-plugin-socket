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
};

struct InputMessage {
    InputType type = InputType::Snapshot;
    QString value;
    QJsonValue id;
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

struct Cursor {
    int row;
    int column;
};

struct SnapshotData {
    int columns = 0;
    int rows = 0;
    QStringList lines;
    std::optional<Cursor> cursor;
};

InputResult parseInput(const QByteArray &frame);
QJsonObject snapshotObject(const SnapshotData &snapshot);
QByteArray encodeFrame(const QJsonObject &object);
QByteArray byeFrame();
QByteArray errorFrame(const QByteArray &code);
}
