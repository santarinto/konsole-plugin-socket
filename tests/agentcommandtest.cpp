// SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
// SPDX-License-Identifier: GPL-2.0-or-later
#include "agentcommandstate.h"
#include "agentprotocol.h"

#include <QJsonObject>
#include <QtTest>

class AgentCommandTest final : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void osc777Lifecycle();
    void duplicatePreexecIgnored();
    void osc133Lifecycle();
    void osc133ErrorFlag();
    void sourcesDoNotCrossFinish();
    void reverseSourcesDoNotCrossFinish();
    void collapsedTransitions();
    void silenceDoesNotFinish();
    void silenceAfterFinishedHasNoCommand();
    void repeatedFinishIgnored();
    void resetClearsState();
    void commandSerialization();
};

void AgentCommandTest::osc777Lifecycle()
{
    AgentCommandState state;
    const auto started = state.preexec();
    QCOMPARE(started.source, QStringLiteral("osc777"));
    QCOMPARE(started.event, QStringLiteral("started"));
    QVERIFY(started.commandId > 0);
    QVERIFY(!started.exitCode.has_value());
    QVERIFY(state.active());

    const auto finished = state.precmd();
    QCOMPARE(finished.event, QStringLiteral("finished"));
    QCOMPARE(finished.commandId, started.commandId);
    QCOMPARE(finished.status, QStringLiteral("unknown"));
    QVERIFY(!finished.exitCode.has_value());
    QVERIFY(!state.active());
}

void AgentCommandTest::duplicatePreexecIgnored()
{
    AgentCommandState state;
    const auto first = state.preexec();
    QVERIFY(first.valid());
    QVERIFY(!state.preexec().valid());
    QCOMPARE(state.currentCommandId(), first.commandId);
}

void AgentCommandTest::osc133Lifecycle()
{
    AgentCommandState state;
    QVERIFY(!state.replMode(AgentCommandState::Input, false).valid());
    const auto started = state.replMode(AgentCommandState::Output, false);
    QCOMPARE(started.source, QStringLiteral("osc133"));
    QCOMPARE(started.event, QStringLiteral("started"));
    QVERIFY(state.active());

    const auto finished = state.replMode(AgentCommandState::None, false);
    QCOMPARE(finished.event, QStringLiteral("finished"));
    QCOMPARE(finished.commandId, started.commandId);
    QCOMPARE(finished.status, QStringLiteral("unknown"));
    QVERIFY(!finished.exitCode.has_value());
}

void AgentCommandTest::osc133ErrorFlag()
{
    AgentCommandState state;
    state.replMode(AgentCommandState::Output, false);
    const auto finished = state.replMode(AgentCommandState::Prompt, true);
    QCOMPARE(finished.status, QStringLiteral("error"));
    QVERIFY(!finished.exitCode.has_value());
}

void AgentCommandTest::sourcesDoNotCrossFinish()
{
    AgentCommandState state;
    const auto started = state.preexec();
    QCOMPARE(started.source, QStringLiteral("osc777"));
    // OSC 133 не завершает команду, начатую OSC 777, и не начинает вторую.
    QVERIFY(!state.replMode(AgentCommandState::Output, false).valid());
    QVERIFY(!state.replMode(AgentCommandState::None, true).valid());
    QVERIFY(state.active());
    const auto finished = state.precmd();
    QCOMPARE(finished.commandId, started.commandId);
}

void AgentCommandTest::reverseSourcesDoNotCrossFinish()
{
    AgentCommandState state;
    const auto started = state.replMode(AgentCommandState::Output, false);
    QCOMPARE(started.source, QStringLiteral("osc133"));
    QVERIFY(!state.preexec().valid());
    QVERIFY(!state.precmd().valid());
    QVERIFY(state.active());
    const auto finished = state.replMode(AgentCommandState::None, false);
    QCOMPARE(finished.commandId, started.commandId);
}

void AgentCommandTest::silenceAfterFinishedHasNoCommand()
{
    AgentCommandState state;
    state.preexec();
    state.precmd();
    const auto silence = state.silence();
    QCOMPARE(silence.commandId, quint64(0));
    QVERIFY(!state.active());
    QVERIFY(!state.precmd().valid());
}

void AgentCommandTest::repeatedFinishIgnored()
{
    AgentCommandState state;
    state.replMode(AgentCommandState::Output, false);
    QVERIFY(state.replMode(AgentCommandState::None, false).valid());
    QVERIFY(!state.replMode(AgentCommandState::None, false).valid());
}

void AgentCommandTest::resetClearsState()
{
    AgentCommandState state;
    state.preexec();
    state.reset();
    QVERIFY(!state.active());
    QCOMPARE(state.mode(), int(AgentCommandState::None));
    QCOMPARE(state.currentCommandId(), quint64(0));
}

void AgentCommandTest::collapsedTransitions()
{
    AgentCommandState state;
    // Пропущенный B: сразу A -> C всё равно даёт один started.
    const auto started = state.replMode(AgentCommandState::Output, false);
    QVERIFY(started.valid());
    // Свёрнутые D -> A -> B: завершение по выходу из Output.
    const auto finished = state.replMode(AgentCommandState::Input, false);
    QVERIFY(finished.valid());
    QCOMPARE(finished.commandId, started.commandId);
    // Повторный D без активной команды не выдумывает finished.
    QVERIFY(!state.replMode(AgentCommandState::None, false).valid());
}

void AgentCommandTest::silenceDoesNotFinish()
{
    AgentCommandState state;
    const auto started = state.preexec();
    const auto silence = state.silence();
    QCOMPARE(silence.event, QStringLiteral("silence"));
    QCOMPARE(silence.commandId, started.commandId);
    QVERIFY(state.active());
}

void AgentCommandTest::commandSerialization()
{
    const auto withoutCode = AgentProtocol::commandObject(QStringLiteral("osc777"), QStringLiteral("finished"), 7, QStringLiteral("unknown"), std::nullopt);
    QCOMPARE(withoutCode.value(QStringLiteral("type")).toString(), QStringLiteral("command"));
    QCOMPARE(withoutCode.value(QStringLiteral("commandId")).toVariant().toULongLong(), quint64(7));
    QVERIFY(withoutCode.value(QStringLiteral("exitCode")).isNull());

    const auto withCode = AgentProtocol::commandObject(QStringLiteral("osc133"), QStringLiteral("finished"), 8, QStringLiteral("success"), 0);
    QCOMPARE(withCode.value(QStringLiteral("exitCode")).toInt(), 0);
}

QTEST_GUILESS_MAIN(AgentCommandTest)

#include "agentcommandtest.moc"
