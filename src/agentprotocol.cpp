// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentprotocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>

namespace AgentProtocol
{
namespace
{
const QString pasteStart = QStringLiteral("\x1b[200~");
const QString pasteEnd = QStringLiteral("\x1b[201~");

QString normalizedNewlines(QString text)
{
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

} // namespace

QString pasteSafeText(const QString &text)
{
    // Removing a terminator can join its neighbours into a new one, so a plain
    // replace is not enough. Appending character by character and chopping a
    // matching suffix is linear in the worst case (an 8 MiB frame of
    // "ESC[201" + "~" pairs) and reaches the same fixed point: no complete
    // terminator is left, so a client can never close the paste early.
    static const QString terminator = QStringLiteral("\x1b[201~");
    QString result;
    result.reserve(text.size());
    for (const QChar character : text) {
        result.append(character);
        if (result.size() >= terminator.size() && result.endsWith(terminator)) {
            result.chop(terminator.size());
        }
    }
    return result;
}

namespace
{

bool validText(const QString &text)
{
    for (const auto &character : text) {
        const ushort code = character.unicode();
        if (code == '\n' || code == '\r') {
            continue;
        }
        if (character.category() == QChar::Other_Control) {
            return false;
        }
        if ((code >= 0x202a && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069)) {
            return false;
        }
    }
    return true;
}

bool knownKey(const QString &name)
{
    static const QStringList keys{
        QStringLiteral("enter"), QStringLiteral("tab"), QStringLiteral("escape"), QStringLiteral("backspace"),
        QStringLiteral("up"), QStringLiteral("down"), QStringLiteral("left"), QStringLiteral("right"),
        QStringLiteral("home"), QStringLiteral("end"), QStringLiteral("pageup"), QStringLiteral("pagedown"),
        QStringLiteral("ctrl-c"), QStringLiteral("ctrl-d"), QStringLiteral("ctrl-z"),
    };
    return keys.contains(name);
}
}

void FrameDecoder::append(const QByteArray &data)
{
    _buffer.append(data);
}

QList<FrameEvent> FrameDecoder::takeEvents()
{
    QList<FrameEvent> events;
    while (true) {
        const qint64 newline = _buffer.indexOf('\n');
        if (_discardUntilNewline) {
            if (newline < 0) {
                _buffer.clear();
                break;
            }
            _buffer.remove(0, newline + 1);
            _discardUntilNewline = false;
            continue;
        }
        if (newline < 0) {
            if (_buffer.size() > MaxFrameSize) {
                events.append({FrameKind::BadRequest, {}});
                _buffer.clear();
                _discardUntilNewline = true;
            }
            break;
        }
        if (newline > MaxFrameSize) {
            events.append({FrameKind::BadRequest, {}});
            _buffer.remove(0, newline + 1);
            continue;
        }

        events.append({FrameKind::Frame, _buffer.left(newline)});
        _buffer.remove(0, newline + 1);
    }
    return events;
}

void FrameDecoder::reset()
{
    _buffer.clear();
    _discardUntilNewline = false;
}

InputResult parseInput(const QByteArray &frame)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(frame, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return {.message = {}, .error = InputError::BadRequest};
    }

    const auto object = document.object();
    const auto typeValue = object.value(QStringLiteral("type"));
    if (!typeValue.isString()) {
        return {.message = {}, .error = InputError::BadRequest};
    }

    const QString type = typeValue.toString();
    if (type == QLatin1String("text")) {
        const auto textValue = object.value(QStringLiteral("text"));
        if (!textValue.isString()) {
            return {.message = {}, .error = InputError::BadRequest};
        }
        // Strip once here: the message carries the paste-safe text that
        // prepareText delivers, and validation ignores the stripped terminators
        // while every other control character still makes the payload invalid.
        const QString text = pasteSafeText(textValue.toString());
        if (!validText(text)) {
            return {.message = {}, .error = InputError::BadRequest};
        }
        const auto submitValue = object.value(QStringLiteral("submit"));
        if (!submitValue.isUndefined() && !submitValue.isBool()) {
            return {.message = {}, .error = InputError::BadRequest};
        }
        return {.message = {.type = InputType::Text,
                            .value = text,
                            .id = object.value(QStringLiteral("id")),
                            .submit = submitValue.toBool()},
                .error = InputError::None};
    }
    if (type == QLatin1String("key")) {
        const QString key = object.value(QStringLiteral("key")).toString();
        if (!knownKey(key)) {
            return {.message = {}, .error = InputError::UnknownKey};
        }
        return {.message = {.type = InputType::Key, .value = key, .id = object.value(QStringLiteral("id"))},
                .error = InputError::None};
    }
    if (type == QLatin1String("snapshot")) {
        int history = 0;
        const auto requested = object.value(QStringLiteral("history"));
        if (!requested.isUndefined()) {
            const qint64 count = requested.toInteger(-1);
            if (count < 1 || count > MaxHistoryLines) {
                return {.message = {}, .error = InputError::BadRequest};
            }
            history = int(count);
        }
        return {.message = {.type = InputType::Snapshot, .value = {}, .id = object.value(QStringLiteral("id")), .history = history},
                .error = InputError::None};
    }
    if (type == QLatin1String("lines")) {
        const auto enabled = object.value(QStringLiteral("enabled"));
        if (!enabled.isBool()) {
            return {.message = {}, .error = InputError::BadRequest};
        }
        return {.message = {.type = InputType::Lines, .value = {}, .id = {}, .enabled = enabled.toBool()}, .error = InputError::None};
    }
    return {.message = {}, .error = InputError::Ignored};
}

PreparedText prepareText(const QString &text, bool bracketedPasteEnabled, bool submit)
{
    const QString value = normalizedNewlines(text);
    PreparedText prepared;
    if (value.isEmpty()) {
        prepared = {.delivery = TextDelivery::Direct, .value = value};
    } else if (bracketedPasteEnabled) {
        // Deliver every non-empty text frame as one bracketed paste, not only
        // multiline ones: a markerless burst of characters is classified as a
        // paste by TUIs (Codex paste-burst), which then swallows a following
        // Enter as a newline inside the paste instead of submitting.
        prepared = {.delivery = TextDelivery::BracketedPaste, .value = pasteStart + value + pasteEnd};
    } else if (value.contains(QLatin1Char('\n'))) {
        prepared = {.delivery = TextDelivery::Rejected, .value = {}};
    } else {
        prepared = {.delivery = TextDelivery::Direct, .value = value};
    }
    // One prepared unit: the CR rides after the paste terminator (or the
    // direct text) inside the same sendText call, so no second frame and no
    // client sleep can land in between. A rejected text stays empty.
    if (submit && prepared.delivery != TextDelivery::Rejected) {
        prepared.value += QLatin1Char('\r');
    }
    return prepared;
}

QString animalTitleFormat(const QString &existingFormat, const QString &animalName)
{
    if (animalName.isEmpty() || existingFormat == animalName
        || existingFormat.startsWith(animalName + QStringLiteral(" — "))) {
        return existingFormat;
    }
    if (existingFormat.isEmpty()) {
        return animalName;
    }
    return animalName + QStringLiteral(" — ") + existingFormat;
}

QString matchingAnimalPrefix(const QString &format, const QStringList &animals)
{
    for (const QString &animal : animals) {
        if (format == animal || format.startsWith(animal + QStringLiteral(" — "))) {
            return animal;
        }
    }
    return {};
}

QJsonObject snapshotObject(const SnapshotData &snapshot)
{
    QJsonArray lines;
    for (const auto &line : snapshot.lines) {
        lines.append(line);
    }

    QJsonObject object{{QStringLiteral("type"), QStringLiteral("snapshot")},
                       {QStringLiteral("columns"), snapshot.columns},
                       {QStringLiteral("rows"), snapshot.rows},
                       {QStringLiteral("lines"), lines}};
    if (snapshot.cursor) {
        object.insert(QStringLiteral("cursor"),
                      QJsonObject{{QStringLiteral("row"), snapshot.cursor->row},
                                  {QStringLiteral("column"), snapshot.cursor->column}});
    } else {
        object.insert(QStringLiteral("cursor"), QJsonValue::Null);
    }
    return object;
}

QJsonObject snapshotObject(const SnapshotData &snapshot, quint64 seq, quint64 epoch)
{
    auto object = snapshotObject(snapshot);
    object.insert(QStringLiteral("seq"), QJsonValue::fromVariant(seq));
    object.insert(QStringLiteral("epoch"), QJsonValue::fromVariant(epoch));
    return object;
}

QJsonObject updateObject(const UpdateData &update)
{
    auto object = snapshotObject(update.state.snapshot, update.seq, update.state.epoch);
    object.insert(QStringLiteral("type"), QStringLiteral("update"));
    object.insert(QStringLiteral("buffer"),
                  update.state.buffer == Buffer::Primary ? QStringLiteral("primary") : QStringLiteral("alternate"));
    return object;
}

QJsonObject commandObject(const QString &source, const QString &event, quint64 commandId, const QString &status, const std::optional<int> &exitCode)
{
    return {{QStringLiteral("type"), QStringLiteral("command")},
            {QStringLiteral("source"), source},
            {QStringLiteral("event"), event},
            {QStringLiteral("commandId"), QJsonValue::fromVariant(commandId)},
            {QStringLiteral("status"), status},
            {QStringLiteral("exitCode"), exitCode ? QJsonValue(*exitCode) : QJsonValue(QJsonValue::Null)}};
}

QJsonObject linesObject(quint64 epoch, const QList<LineData> &lines)
{
    QJsonArray array;
    for (const auto &line : lines) {
        array.append(QJsonObject{{QStringLiteral("index"), QJsonValue::fromVariant(line.index)},
                                 {QStringLiteral("text"), line.text},
                                 {QStringLiteral("wrapped"), line.wrapped}});
    }
    return {{QStringLiteral("type"), QStringLiteral("lines")},
            {QStringLiteral("epoch"), QJsonValue::fromVariant(epoch)},
            {QStringLiteral("lines"), array}};
}

QJsonObject historyObject(quint64 dropped, quint64 next, const QList<LineData> &lines)
{
    QJsonArray array;
    for (const auto &line : lines) {
        array.append(QJsonObject{{QStringLiteral("index"), QJsonValue::fromVariant(line.index)},
                                 {QStringLiteral("text"), line.text},
                                 {QStringLiteral("wrapped"), line.wrapped}});
    }
    return {{QStringLiteral("dropped"), QJsonValue::fromVariant(dropped)},
            {QStringLiteral("next"), QJsonValue::fromVariant(next)},
            {QStringLiteral("lines"), array}};
}

QJsonObject gapObject(quint64 epoch, const QString &reason, quint64 next)
{
    return {{QStringLiteral("type"), QStringLiteral("gap")},
            {QStringLiteral("epoch"), QJsonValue::fromVariant(epoch)},
            {QStringLiteral("reason"), reason},
            {QStringLiteral("next"), QJsonValue::fromVariant(next)}};
}

QByteArray encodeFrame(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray byeFrame()
{
    return encodeFrame({{QStringLiteral("type"), QStringLiteral("bye")}});
}

QByteArray okFrame(const QJsonValue &id)
{
    return encodeFrame({{QStringLiteral("type"), QStringLiteral("ok")},
                        {QStringLiteral("id"), id}});
}

QByteArray errorFrame(const QByteArray &code)
{
    return encodeFrame({{QStringLiteral("type"), QStringLiteral("error")},
                        {QStringLiteral("code"), QString::fromLatin1(code)}});
}
}
