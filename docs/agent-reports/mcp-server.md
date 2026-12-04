# MCP-сервер для Konsole Agent Sockets

Дата: 2026-12-04. Задача: KPLS-22. База: `main` после `c30830b`.

Коммиты:

- `332460b Add an MCP server for Konsole Agent Sockets` — сервер, тесты,
  Xvfb-сценарий, документация, CHANGELOG.
- `1fd2227 Drop the explicit KPlugin id` — метаданные плагина.
- `f054629 Add the MCP server report` — этот отчёт.
- `e1ecdfc Address the MCP server review` — исправления по ревью субагента.

## Что сделано

В репозитории появился каталог `mcp/`:

- `pyproject.toml` + `uv.lock` — проект `konsole-agent-mcp`, Python 3.11+,
  зависимость `mcp>=2.3,<3` (официальный SDK), dev-группа с `pytest`.
- `src/konsole_agent_mcp/protocol.py` — клиент протокола сокетов: обнаружение
  сессий по `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json`, проверка владельца и
  отсутствия symlink-выхода за пределы runtime-корня, чтение `out`, запись в
  `in`, лимиты ответа, обработка `busy`/`bad-request`/`unknown-key`.
- `src/konsole_agent_mcp/server.py` — stdio MCP-сервер с инструментами
  `list_sessions`, `read_screen`, `send_text`, `send_key`, `run_command`,
  `wait_for`, `tail_lines`.
- `tests/` — юнит-тесты на протокол с фейковым сокет-сервером и тест MCP stdio
  через официальный клиент SDK.
- `qa/mcp-xvfb.sh` + `mcp/tests/integration_xvfb.py` — интеграционный сценарий
  на живой Konsole в Xvfb; сценарий добавлен в `qa/run-xvfb.sh`.

Поведение инструментов:

- `list_sessions` помечает stale-каталоги (нет `meta.json`, битый JSON, мёртвый
  `konsolePid`, отсутствующий сокет, `out` не отдаёт snapshot) и возвращает
  id/title/cwd/columns/rows/живость.
- `send_text` режет многострочный текст построчно и вставляет Enter между
  строками; управляющие символы отвергаются до отправки.
- `send_key` принимает только известные имена; `ctrl-c`/`ctrl-d`/`ctrl-z` уходят
  только при явном вызове.
- `run_command` включает поток lines, отправляет команду, ждёт command
  `finished`, кадр `silence` или 2.5 с локальной тишины; возвращает новый вывод,
  `completion` (`event`/`silence`/`timeout`), `status`, `exitCode`, `commandId`,
  длительность, `silence_source`/`may_still_run` для тишины и признаки
  обрезки/`gap`.
- `wait_for` ждёт regex на экране либо тишину `quiet_s`.
- `tail_lines` ненадолго включает lines и возвращает последние `n` строк, с
  запасным вариантом из видимого snapshot.

Дополнительно из `KPlugin` в `src/konsole_agentsockets.in.json` убрано поле
`Id`: теперь id следует имени файла метаданных, и kf.coreaddons не предупреждает
о несовпадении. Загрузка проверена в Xvfb-сценарии по логу Konsole.

## Как подключить

Подробные примеры для `.mcp.json`, opencode и ZCode есть в README (англ.) и
readme_ru.md. Коротко:

```sh
uv sync --project mcp
uv run --project mcp konsole-agent-mcp
```

Сервер запускается клиентом по stdio; в конфигурации нужен абсолютный путь к
`mcp/`, потому что клиент стартует процесс из своего рабочего каталога. `uv`
должен быть в `PATH`.

## Тесты

Юнит-тесты MCP:

```text
$ uv run --project mcp pytest -q
.....................                                                    [100%]
21 passed
```

C++-тесты плагина после правки метаданных:

```text
$ ctest --test-dir build --output-on-failure
1/6 appstreamtest ... Passed
2/6 agentprotocol ... Passed
3/6 agentupdate ... Passed
4/6 agentsocketwriter ... Passed
5/6 agentcommand ... Passed
6/6 agentlinetracker ... Passed
100% tests passed out of 6
```

Xvfb-интеграция (1 прогон):

```text
$ QA_BUILD_DIR="$PWD/build" QA_RUNS=1 qa/mcp-xvfb.sh
PASS run=1/1 seconds=12
SUMMARY mcp-xvfb: 1/1 passed, 0 failed
```

Лог интеграции: `MCP XVFB OK: discovery, screen, command, wait, tail, keys and
MCP stdio on a live session`. В `konsole.log` этого прогона нет предупреждений
KPlugin/coreaddons о `Id`.

Плагин собран `cmake --build build` против Konsole 26.08.3.

## Правки после ревью субагента

Ревью не нашло блокирующих проблем безопасности. Исправлено:

- `run_command` больше не принимает чужие command-кадры: `silence` с id 0
  игнорируется, `finished`/`silence` принимаются только для id, который
  стартовал после отправки (или больше всех дренированных). Локальная тишина
  поднята до 2.5 с и помечается `silence_source: local` + `may_still_run`.
- Вывод `run_command` при обрезке сохраняет хвост (последние строки), а не
  начало.
- Ошибки `in` после отправки команды теперь поднимаются.
- `tail_lines` не удаляет повторяющиеся строки: дедуплицируется только стык
  snapshot/streamed.
- `wait_for(silence)` отсчитывает тишину после первого кадра; `quiet_s <= 0` и
  некорректный regex дают `bad-request`.
- `list_sessions` проверяет владельца runtime-корня; поиск по id проверяет
  владельца и тип каталога до чтения `meta.json`.
- CRLF нормализуется, текст валидируется до разрешения сессии, размер кадра
  проверяется и после разбиения по переводу строки.
- Тесты: ошибки в потоках-фидерах больше не проглатываются, добавлены stale
  silence и повторяющиеся строки; интеграция использует свежий маркер для
  `wait_for`, проверяет wire-путь `unknown-key` и ждёт запуска `sleep` перед
  `ctrl-c`; лог MCP печатается и при падении.
- Добавлен CI-job `mcp-tests` (Python, `uv sync --locked`, `pytest`).
- Новый id плагина `konsole_agentsockets` задокументирован в CHANGELOG и обоих
  README.

Осталось известным ограничением: поток lines сессионный, поэтому
`run_command`/`tail_lines` временно включают его для всех читателей сессии и
выключают после себя.

## Ограничения

- Надёжность OSC 133 зависит от shell integration в сессии. Без неё
  `run_command` определяет завершение по локальной тишине (2.5 с без кадров,
  дольше двухсекундного таймера самого плагина) и помечает такой результат
  `silence_source: local`; если команда уже стартовала, но не завершилась,
  выставляется `may_still_run: true`. Долгая команда без вывода всё равно может
  быть сочтена завершённой раньше времени, а точный `exitCode` недоступен:
  Konsole отдаёт плагину только error-бит.
- Поток lines сессионный: пока MCP-сервер включает его на время
  `run_command`/`tail_lines`, его видят и другие читатели `out`.
- Snapshot содержит только видимую область, не scrollback; `tail_lines`
  ограничен текущим экраном и коротким окном потока.
- Ответы ограничены 200 000 символов и 2 000 строк с явной пометкой обрезки.
- Модель безопасности та же, что у сокетов: только same-uid, без
  аутентификации; это не граница привилегий.
- MCP-сервер не создаёт сессии и вкладки и не меняет настройки Konsole.
