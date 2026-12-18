# Konsole Agent Sockets

<p align="center"><img src="docs/logo.png" width="128" alt="Логотип Konsole Agent Sockets"></p>

<p align="center"><a href="https://github.com/santarinto/konsole-plugin-socket/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/santarinto/konsole-plugin-socket/ci.yml?branch=main&label=CI" alt="CI"></a> <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--or--later-blue" alt="License: GPL-2.0-or-later"></a> <a href="https://github.com/santarinto/konsole-plugin-socket/releases"><img src="https://img.shields.io/github/v/release/santarinto/konsole-plugin-socket" alt="Latest release"></a> <a href="https://www.opendesktop.org/p/2383462/"><img src="https://img.shields.io/badge/KDE%20Store-opendesktop-1d99f3" alt="KDE Store"></a> <img src="https://img.shields.io/badge/Qt%206-KF6-green" alt="Qt 6 / KF6"> <img src="https://img.shields.io/badge/Linux-KDE%20Plasma-1d99f3" alt="Linux / KDE Plasma"> <a href="mcp/README.md"><img src="https://img.shields.io/badge/MCP-server-purple" alt="MCP server"></a></p>
<!-- CodeRabbit badge: add it here when the app is enabled for the repository. -->

**Версия 1.1.0.** Это русская версия документа; английская — [README.md](README.md). Сборки лежат в [KDE Store](https://www.opendesktop.org/p/2383462/).

## Что это

Konsole Agent Sockets — внешний плагин: программа читает одну сессию Konsole и печатает в неё. У включённой сессии появляется каталог обнаружения с двумя Unix-сокетами и `meta.json`. Агент работает через эти сокеты, а не через снимок окна.

Плагин написан на C++20 и Qt 6. Он наследует штатный `IKonsolePlugin` и добавляет меню через `SessionController::setContextMenuAdditionalActions`. Он работает с установленным Konsole. Сборка не меняет дерево исходников Konsole.

Пункт **Agent sockets** в контекстном меню сессии создаёт каталог, сокеты `in` и `out` и `meta.json`. **Copy socket path** копирует этот каталог и виден только пока сокеты включены. `in` принимает `text`, `key`, `snapshot` и управляющий кадр `lines`. Каждый новый читатель `out` получает `snapshot`. Выключение сокетов отправляет `bye`.

Предпочитайте MCP-сервер. Если есть только каталог сессии, начните со [шпаргалки](docs/agent-quickstart.md).

## Как это соединено

```mermaid
flowchart LR
  agent[Агент]
  mcp[MCP-сервер]
  sockets[Unix-сокеты in и out]
  session[Сессия Konsole]
  agent <-->|stdio| mcp
  mcp <-->|NDJSON| sockets
  sockets <-->|экран и ввод| session
```

Агент говорит с MCP по stdio. Сервер говорит с сессией на NDJSON. Прямой клиент на `socat` или Python использует те же сокеты и обходится без MCP-сервера.

```mermaid
sequenceDiagram
  participant Agent as Агент
  participant MCP as MCP-сервер
  participant InSock as in
  participant OutSock as out
  Agent->>MCP: list_sessions
  MCP-->>Agent: каталоги обнаружения
  Agent->>MCP: read_screen
  MCP->>OutSock: один кадр
  OutSock-->>MCP: snapshot или update
  MCP-->>Agent: экран
  Agent->>MCP: send_text или send_key
  alt плагин объявляет ok
    MCP->>InSock: NDJSON text или key
    InSock-->>MCP: ok или ошибка
  else плагин не объявляет ok
    MCP->>InSock: text или key без id
    InSock-->>MCP: snapshot, ошибка или тишина
  end
  MCP-->>Agent: результат
```

`read_screen` читает один `snapshot` или `update` из `out` и в `in` не пишет. Если плагин объявляет `ok`, `send_text` и `send_key` пишут в `in` и ждут оттуда `ok` или ошибку. Если плагин не объявляет `ok`, `send_text` подтверждает только текст барьером `in:snapshot`, а запрошенный Enter уходит без подтверждения, с той же проверкой 150 мс. Пустой `send_text` этот барьер не ставит (`if text:`): подтверждения нет совсем, остаётся только проверка 150 мс, и ею же покрыт Enter, если его запросили. `send_key` отправляет клавишу и возвращается после 150 мс тишины, не подтверждая доставку; немедленная ошибка при этом видна. Дальнейшие обновления экрана идут отдельным потоком `out` и не являются ответом инструмента.

## Быстрый старт

Соберите плагин под тот Konsole, который установлен, и запустите Konsole с этим билдом в `QT_PLUGIN_PATH`. Для Konsole 26.08.3:

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
QT_PLUGIN_PATH="$PWD/build" konsole
```

Перед сборкой проверьте, что `HEAD` кэша — `5665f691b34991adf3edb1ef503b8cf36bac834e`. Другая установленная версия Konsole требует свой кэш; см. [Source cache](#source-cache). Дерево Konsole должно остаться нетронутым; проверка — в разделе [Сборка](#сборка). Этот путь ничего не устанавливает и не требует root. Установка в домашний префикс и в систему — в разделе [Установка](#установка).

В новом Konsole откройте контекстное меню сессии и включите **Agent sockets**.

Подключите MCP-клиент. `uv` должен быть в `PATH`. Путь к `mcp/` абсолютный: клиент запускает сервер из своего каталога.

```json
{
  "mcpServers": {
    "konsole": {
      "command": "uv",
      "args": ["run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"]
    }
  }
}
```

Вызовите `list_sessions`, затем `read_screen`, `send_text` или `send_key` для включённой сессии. `create_session` открывает вкладку в том же окне, сокеты уже включены. Остальные инструменты и конфиги opencode и ZCode — в разделе [MCP-сервер](#mcp-сервер).

Каталог: `${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<konsolePid>-<sessionId>`. Любой процесс того же пользователя может прочитать экран и напечатать. Эти сокеты — не песочница. См. [Безопасность](#безопасность).

## Версии и id плагина

Версий две. Версия продукта (`1.1.0`, переменная CMake `AGENT_SOCKETS_PRODUCT_VERSION` и тег релиза) описывает этот проект. Поле `Version` в метаданных плагина — это версия Konsole (`@KONSOLE_PLUGIN_VERSION@`): загрузчик сравнивает первые пять символов со своей release-версией и молча игнорирует несовпадение. Плагин под другой релиз Konsole надо пересобрать, и версия продукта в это поле не записывается.

Id плагина берётся из имени файла метаданных: `konsole_agentsockets`. В прежних сборках был `org.santarinto.konsole.agentsockets`. Конфигурацию со старым id надо обновить.

Ниже справочник: сборка и установка, что передают сокеты, и как устроены проверки.

## Source cache

Нужны CMake, extra-cmake-modules, Qt 6, KF6 CoreAddons, I18n и XmlGui, дерево исходников Konsole той же версии, что установленный Konsole, и его версионные библиотеки.

Для Konsole 26.08.3 source cache создаётся командами:

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
git -C "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3" rev-parse HEAD
```

Зафиксированный commit для v26.08.3: `5665f691b34991adf3edb1ef503b8cf36bac834e` (аннотированный tag-объект `32c8d5201a18` указывает на этот commit). Перед сборкой сверяйте `HEAD` с этим SHA; для другой установленной версии используйте соответствующий тег и отдельный каталог кеша.

## Сборка

```sh
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
git -C "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3" status --short
```

Последняя команда должна ничего не выводить. Если библиотеки находятся не в стандартном каталоге, задайте `KONSOLE_LIBRARY_DIR`.

Версия плагина по умолчанию берётся из `RELEASE_SERVICE_VERSION` дерева Konsole. Для проверки отказа загрузчика можно переопределить только метаданные через `KONSOLE_PLUGIN_VERSION`.

## Запуск без установки

Результат сборки находится в `build/konsoleplugins/konsole_agentsocketsplugin.so`. Konsole ищет плагины в каталоге `konsoleplugins` по путям Qt, включая `QT_PLUGIN_PATH`:

```sh
QT_PLUGIN_PATH="$PWD/build" konsole
```

Установка в `/usr`, `sudo` и сборка модифицированного Konsole не нужны. Runtime-каталоги создаются в `${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/konsole-agent/<konsolePid>-<sessionId>`.

У каждой включённой сессии свой каталог обнаружения, названный по процессу Konsole и id сессии (например `4242-1`). PID делает путь уникальным между процессами Konsole: запомненный клиентом путь не указывает молча на сессию перезапущенного Konsole. В `meta.json` дополнительно есть `sessionId`, `instanceId` (UUID этого включения сокетов), `startedAt` и `windowId` (D-Bus-объект Konsole `/Windows/N`). Поле `id` по-прежнему хранит id сессии Konsole для старых клиентов; новым клиентам для однозначной идентичности нужно `instanceId`. При старте плагина каталоги обнаружения с уже неработающим `konsolePid` удаляются.

В Unix опция Qt `QLocalServer::UserAccessOption` ненадолго создаёт скрытый временный сокет `.XXXXXX/s` и переименовывает его в конечный путь. Плагин вместо этого использует `NoOptions` внутри каталога сессии (`0700`) и явно назначает каждому конечному сокету права `0600`, поэтому такие временные записи обнаружения не создаются. MCP также игнорирует скрытые записи при обнаружении.

**Совместимость.** Кадры сокетов и версия `meta.json` не изменились; новые поля дополняют старые, и старые клиенты их игнорируют. Имя каталога больше не равно чистому id сессии, поэтому клиент, который жёстко подставлял `<id>`, должен искать каталоги (например `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json`) или использовать `list_sessions`. Каталоги старого вида с чистым id сессии по-прежнему обнаруживаются и читаются.

`meta.json` описывает сам протокол: `framing` равен `ndjson`, `docs` содержит абсолютные локальные пути к README и шпаргалке плюс их URL на GitHub, а `in.frames` перечисляет `text`, `key`, `snapshot` и `lines`. В `in.hints` кратко описаны отдельный кадр Enter, вставка одним кадром bracketed paste, opt-in подтверждения и кадры ошибок. `bracketedPaste` обновляется вместе с остальной динамической metadata. Поле `version` остаётся `1`, потому что эти поля и остальные дополнения протокола обратносовместимы.

### Имена сессий

У каждой включённой сессии есть человекочитаемое поле `name` в `meta.json`, чтобы агент различал вкладки, не разбирая `<konsolePid>-<sessionId>`:

- основа — последний компонент рабочего каталога (`my-project`), иначе slug заголовка терминала, иначе `session`;
- если имя уже занято живой сессией, добавляется числовой суффикс (`my-project-2`, `my-project-3`);
- переменная окружения `KONSOLE_AGENT_SESSION_NAME` (через slug) заменяет основу. Она читается из окружения сессии, то есть из профиля Konsole или из окружения, с которым запущен сам Konsole; экспорт внутри шелла вкладки плагину не виден. Значение применяется ко всем вкладкам, которые его унаследовали, а числовой суффикс сохраняет уникальность;
- пункт меню «Rename Agent session…» меняет имя работающей сессии; новое имя сразу пишется в `meta.json`, а при ошибке записи старое имя сохраняется и показывается ошибка.

Имя, которое затеняет идентичность, не используется: имя каталога вида `<pid>-<id>`, чистое число или UUID для автоимени заменяются на `session`, а ручное переименование отклоняется с пояснением. Иначе клиент, который сначала резолвит имя каталога, мог бы попасть не в ту вкладку.

Имя выдаётся при включении сокетов и дальше стабильно: переименование вкладки и смена каталога его не меняют, а перезапуск выдаёт новое имя по текущему каталогу. Между процессами Konsole, стартовавшими одновременно, уникальность — best effort; MCP-сервер при неоднозначном имени отказывает, а не угадывает. Имя возвращает `list_sessions`, и все инструменты MCP принимают его как `session` наравне с именем каталога, путём, id сессии и `instanceId`.

## Установка

Установка в user prefix (рекомендуется, без root):

```sh
cmake -S . -B build -G Ninja \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local" \
    -DKDE_INSTALL_USE_QT_SYS_PATHS=OFF \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
cmake --install build
```

`cmake --install` печатает точные пути. С этими опциями плагин и его метаданные попадают в `$HOME/.local/lib/plugins/konsoleplugins/` (сверяйтесь с выводом: путь зависит от раскладки Qt/ECM). Konsole найдёт их, только если этот каталог плагинов есть в `QT_PLUGIN_PATH`:

- на один запуск: `QT_PLUGIN_PATH="$HOME/.local/lib/plugins" konsole`;
- для всех новых сессий через окружение systemd: `systemctl --user set-environment QT_PLUGIN_PATH="$HOME/.local/lib/plugins"` или файл `~/.config/environment.d/10-konsole-agents.conf` со строкой `QT_PLUGIN_PATH=$HOME/.local/lib/plugins`, затем повторный вход;
- точечно в desktop-файле: `Exec=env QT_PLUGIN_PATH="..." konsole`.

Системная установка идёт в штатный каталог плагинов Konsole и требует root:

```sh
cmake -S . -B build -G Ninja -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
sudo cmake --install build
```

## Примеры клиента

В `examples/` лежат минимальный Python-клиент и socat-хелпер. Оба работают с каталогом обнаружения включённой сессии (например `$XDG_RUNTIME_DIR/konsole-agent/1234-1`).

```sh
python3 examples/python_client.py "$XDG_RUNTIME_DIR/konsole-agent/1234-1" --run "echo hello"
ROOT="$XDG_RUNTIME_DIR/konsole-agent/1234-1" examples/socat.sh "echo hello"
```

Python-клиент читает начальный `snapshot` из `out` и умеет отправить shell-команду в `in` как `text` + `key:enter`. socat-хелпер делает то же через `socat`. Оба проверяются в `qa/examples-xvfb.sh`.

## MCP-сервер

`mcp/` — stdio-сервер [MCP](https://modelcontextprotocol.io), через который ИИ-агент управляет вкладками Konsole с включёнными Agent sockets. Написан на Python (3.11+) и управляется через `uv`; использует официальный SDK `mcp` и не линкуется и не импортирует Konsole — только протокол сокетов, описанный в этом README.

```sh
uv sync --project mcp
uv run --project mcp konsole-agent-mcp
```

Инструменты:

- `list_sessions` — обходит `$XDG_RUNTIME_DIR/konsole-agent/*/meta.json` и возвращает каталог обнаружения, id сессии, `instanceId`, `startedAt`, человекочитаемое `name`, заголовок, cwd, размер терминала, `windowId` и отвечает ли сокет `out`; устаревшие каталоги помечаются с причиной.
- `create_session(session, cwd, command="", profile="")` — создаёт вкладку в окне родительской сессии через D-Bus, включает Agent sockets и ждёт обнаружения. Необязательная команда отправляется через новый сокет `in` после его готовности; `commandSent` не означает завершение. Возвращает `sessionId`, `instanceId`, session/path обнаружения, name и cwd. Требует `qdbus6` и числовой `windowId` в `meta.json` родителя; отсутствующий или битый id отклоняется до D-Bus, а не подменяется на `/Windows/1`. Абсолютный cwd должен уже существовать.
- `read_screen(session)` — читает текущий `snapshot` из `out`. `bracketedPaste` берётся из этого снимка, если плагин его прислал, иначе из `meta.json`. Документация протокола и input-подсказки по-прежнему из `meta.json`; `list_sessions` показывает ту же discovery-metadata.
- `send_text(session, text, enter=false)` — вводит текст через `in` одним кадром, включая многострочный текст. При включённом в терминале bracketed paste весь непустой текст (включая однострочный) вставляется целиком одной bracketed paste; без него однострочный текст печатается напрямую, а многострочный отклоняется `paste-unavailable`; Enter при `enter=true` отправляется отдельным кадром `key` после принятия текста. При поддержке используются подтверждения `ok`/`id`, со старым плагином — совместимый snapshot-barrier.
- `send_key(session, key)` — нажимает одну именованную клавишу через `in`; `ctrl-c`, `ctrl-d` и `ctrl-z` никогда не отправляются неявно.
- `run_command(session, command, timeout_s)` — отправляет команду с Enter и включает поток lines, затем ждёт событие `finished` от shell integration, кадр тишины или период тишины. В результате указано, как определено завершение (`event`, `silence` или `timeout`), и новый вывод.
- `wait_for(session, pattern|silence, timeout_s)` — ждёт регулярное выражение на экране или тишину в течение `quiet_s`.
- `tail_lines(session, n)` — возвращает до 2000 существующих завершённых строк, включая scrollback, через history в `in:snapshot`. Со старым плагином ненадолго включает поток lines для новых строк и использует запасной вариант из видимого snapshot.

`session` — имя каталога обнаружения (например `4242-1`), его полный путь, id сессии из `meta.json`, `instanceId` или человекочитаемое `name`. Если чистый id сессии или имя совпадает у нескольких процессов Konsole, сервер отказывает с `ambiguous-session` и перечисляет каталоги. Если запомненное имя теперь указывает на другой экземпляр (Konsole перезапущен, сокеты включены заново), сервер отвечает `session-changed`, а не управляет молча новой сессией.

Сервер открывает только сессии текущего uid под runtime-корнем и проверяет, что путь не выходит за его пределы. Он создаёт вкладки только при явном вызове `create_session`, всегда в окне родительской сессии и с включёнными Agent sockets. Ответы ограничены (200 000 символов, 2 000 строк) и помечаются при обрезке. Временный `busy` во время обработки плагином закрытия предыдущего соединения повторяется до 500 мс; реальный конкурирующий writer по-прежнему отклоняется.

Подключение клиента (используйте абсолютный путь к `mcp/`: клиенты запускают сервер из своего рабочего каталога):

`.mcp.json`:

```json
{
  "mcpServers": {
    "konsole": {
      "command": "uv",
      "args": ["run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"]
    }
  }
}
```

opencode (`opencode.json`):

```json
{
  "mcp": {
    "konsole": {
      "type": "local",
      "command": ["uv", "run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"],
      "enabled": true
    }
  }
}
```

ZCode (`~/.zcode/cli/config.json`, или `.zcode/config.json` для одного workspace):

```json
{
  "mcp": {
    "servers": {
      "konsole": {
        "type": "stdio",
        "command": "uv",
        "args": ["run", "--project", "/absolute/path/to/konsole-plugin-socket/mcp", "konsole-agent-mcp"]
      }
    }
  }
}
```

`uv` должен быть в `PATH`; `create_session` также требует `qdbus6` в `PATH`. Если `XDG_RUNTIME_DIR` не задан, сервер и плагин используют `/run/user/<uid>`.

## Безопасность

Сокеты опираются на файловые права, а не на аутентификацию. Корень runtime и каталог каждой сессии имеют права `0700`, `in`, `out` и `meta.json` — `0600`, владелец — пользователь, запустивший Konsole. Любой процесс того же пользователя (включая любого запущенного им агента) может подключиться, читать экран и вводить текст в сессию; различить их невозможно, и это не граница привилегий. Не полагайтесь на сокеты как на изоляцию недоверенного кода: запускайте его от другого пользователя или в песочнице. Кадры из терминала (особенно command-события `OSC 777`/`OSC 133`) — недоверенные подсказки программы, работающей в сессии.

## Скриншоты

<p align="center"><img src="docs/screenshots/agent-sockets-menu.png" alt="Контекстное меню сессии с путём Agent sockets и Copy socket path"></p>

При включённых сокетах в контекстном меню сессии виден каталог обнаружения в пункте «Agent sockets» и пункт «Copy socket path».

<p align="center"><img src="docs/screenshots/context-menu-default.png" alt="Контекстное меню сессии без пунктов Agent sockets"></p>

Без сокетов тех же пунктов в меню нет. Исходники лежат в `docs/screenshots/`; `docs/logo-256.png` — уменьшенный вариант логотипа на 256 px для мест, где нужна маленькая иконка.

## Snapshot

Каждый новый читатель `out` сразу получает кадр `snapshot`; при изменении экрана за ним следуют полные кадры `update` с теми же полями экрана и `buffer` (`primary` или `alternate`). Пока экран не меняется, следующих кадров нет. `seq` возрастает на каждом отправленном `update`, `epoch` меняется при смене источника и primary/alternate. Кадры `snapshot` каналов `out` и `in:snapshot` также содержат `seq` и `epoch` текущего состояния bridge. Запрос `{"type":"snapshot","id":"..."}` в `in` копирует необязательный `id` запроса в ответ. Начальный кадр `snapshot` канала `out` содержит живое булево `bracketedPaste`, и `in:snapshot` возвращает то же значение: можно ли сейчас доставить текст одной bracketed paste. Ответ `in:snapshot` также содержит `buffer` (`primary` или `alternate`). В начальном снимке `out` поля `buffer` нет: оно есть у кадров `update` и у `in:snapshot`.

Обновления группируются не чаще 20 раз в секунду без голодания при непрерывном выводе; неизменное состояние не отправляется повторно. Для каждого читателя допускается один активный и один pending-кадр: не начатый pending заменяется новым, частично записанный кадр завершается целиком. Медленный читатель не блокирует UI, ввод и остальных читателей.

Снимок показывает видимую область текущего основного или альтернативного буфера. Источник — последний сфокусированный view сессии, отслеживаемый через `TerminalDisplay::compositeFocusChanged`; он сохраняется, когда фокус переходит другому окну или приложению. Если сфокусированного view ещё не было, используется первый существующий view сессии.

Поля `columns` и `rows` содержат размеры видимой области, `lines` — ровно `rows` строк, включая пустые. Хвостовые пробелы сохраняются, цвета не передаются; длина строки может отличаться от `columns`. `cursor` содержит нулевые координаты `{row,column}` в ячейках терминала, а не в символах строки, либо `null`, если курсор вне видимой области.

Для чтения вывода выше видимого экрана отправьте в `in` кадр `{"type":"snapshot","history":N}`, где `N` — от 1 до 2000. Видимый массив `lines` не меняется, а в поле `history` возвращается `{"dropped":D,"next":H,"lines":[{"index":N,"text":"...","wrapped":bool}]}`. В нём до `N` завершённых строк непосредственно перед абсолютной головой `H`, включая scrollback; текущая незавершённая строка исключена. Индексы и `dropped` имеют тот же смысл, что в потоке lines. Сам поток lines по-прежнему начинается с текущей головы и не воспроизводит старую историю. MCP `tail_lines` использует это поле, если оно доступно, а со старым плагином сохраняет прежний запасной путь.

## Text input

Кадр `in` `{"type":"text","text":"..."}` принимает переводы строк (LF, CR и CRLF; CR и CRLF нормализуются в LF) наряду с обычным текстом. Остальные управляющие символы и bidi-override по-прежнему отклоняются с `bad-request`; их отправляют событиями `key`.

Непустой текст доставляется одной bracketed paste всегда, когда приложение в терминале включило bracketed paste (DECSET 2004, `Emulation::programBracketedPasteMode()`): `ESC[200~`, текст, `ESC[201~`. Это включает однострочный текст, поэтому следующий отдельный кадр Enter не будет ошибочно принят TUI с paste-burst детектом за часть вставки. Иначе многострочный текст отклоняется wire-ошибкой `paste-unavailable`, и ничего не печатается: нарезка по строкам нажала бы Enter между ними и отправила недописанный промт, а сырой текст выполнил бы каждую строку как команду. Однострочный текст без bracketed paste отправляется напрямую. Последовательность `ESC[201~` внутри текста вырезается (повторно, пока не останется ни одной), чтобы клиент не мог выйти из paste досрочно.

Плагин никогда не добавляет Enter: текст вставляется как есть, а отправляет его `{"type":"key","key":"enter"}`.

Успешные кадры `text` и `key` по умолчанию молчат для совместимости. Добавьте выбранный клиентом `id`, чтобы получить после принятия кадра `{"type":"ok","id":...}`. Подтверждение означает доставку ввода в эмуляцию терминала, а не завершение shell-команды. Кадр `text` или `key` без привязанной эмуляции возвращает `not-ready`, а не `ok`. Ошибки приходят в `in` как `{"type":"error","code":"..."}`: `bad-request`, `unknown-key`, `paste-unavailable`, `not-ready` или `busy` для второго писателя. Сопоставляйте `ok`/`error`, затем наблюдайте экран или command-события: TUI может показать вставку как `[Pasted ~N lines]`, а не как буквальный текст.

## Command events

Канал `out` дополнительно публикует кадры `{"type":"command","source":...,"event":...,"commandId":...,"status":...,"exitCode":...}` по shell integration. `source` — `osc777`, `osc133` или `silence`; `event` — `started`, `finished` или `silence`; `commandId` — внутренний quint64, один на команду. `status` принимает `error` или `unknown` (а также `success`, если integration когда-нибудь передаст явный нулевой код), `exitCode` всегда `null`, пока Konsole отдаёт плагину только error-бит строки, а не точный код. Отсутствие error не превращается в `success`: OSC 777 и stock OSC 133 обычно дают `unknown`.

После тишины вывода приходит `silence` с текущим `commandId` (или 0); он не завершает команду. Command-кадры идут через отдельную надёжную FIFO-очередь на клиента и не теряются при coalescing обновлений (при переполнении очереди самые старые события отбрасываются). Плагин не включает пользовательские monitor prompt/silence и не создаёт desktop notifications. Новый читатель `out` получает только `snapshot` и не получает выдуманное текущее состояние команды, поэтому может увидеть `finished` без виденного им `started`. OSC 777/133 приходят от программы в терминале и являются недоверенными подсказками, а не точным состоянием процесса.

## Lines stream

Опциональный поток завершённых строк включается кадром `in`: `{"type":"lines","enabled":true}` (или `false`). Ответ на `in`: `{"type":"lines","enabled":...,"head":N,"epoch":E}`. По умолчанию поток выключен, и поведение `out` не меняется.

При включённом потоке `out` дополнительно публикует кадры `{"type":"lines","epoch":E,"lines":[{"index":N,"text":"...","wrapped":bool}]}`. `index` абсолютный относительно начала сессии: `index = dropped + смещение строки`, где `dropped` накапливается из `Emulation::updateDroppedLines`, поэтому индексы выживших строк не меняются при выбросе history. Текст читается через `Screen::text(..., PlainText)` в логическом порядке (визуальная перестановка bidi выполняется только при отрисовке) с сохранением хвостовых пробелов, `wrapped` берётся из `LineProperty`. Позиция головы — `dropped + getHistLines() + getCursorY()`: текущая незавершённая строка не публикуется.

Потеря или переупорядочивание строк никогда не происходит молча: вместо пропуска приходит `{"type":"gap","epoch":E,"reason":"...","next":N}` и сразу полный `update` с новым `seq`. Причины: `resize`, `screen-change`, `source-change`, `non-append`, `history-drop`, `reset`, `slow-client`. Флаг `lines` сессионный (включает поток для всех текущих и будущих читателей сессии), а `epoch` в `lines`/`gap` принадлежит потоку строк и не совпадает с `epoch` snapshot/update. Новый читатель получает текущий `snapshot` и начинает с текущей головы, без старой history. Alternate screen даёт только полные `update`; возврат на primary сопровождается `gap`. У каждого читателя независимый `next`/`epoch` и ограниченная очередь; медленный клиент получает `gap` и пересинхронизацию, GUI-поток не блокируется.

## Unit tests

Протокольные компоненты и тесты не используют Konsole, ECM или KF. Для них нужны только Qt 6 Core/Test:

```sh
cmake -S . -B build-tests -G Ninja -DBUILD_PLUGIN=OFF -DBUILD_TESTING=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

## QA

`qa/stock-konsole-xvfb.sh` запускает stock Konsole на отдельном Xvfb и проверяет новую вкладку, изоляцию split-сессий, detach, `in:text/key/snapshot`, начальный `out:snapshot` (два читателя, хвостовые пробелы, Unicode, combining-символы, scrollback, alternate screen vim и последний сфокусированный view), `bye` и очистку runtime-каталогов. `qa/repro-drag-close.sh` проверяет закрытие split через GUI-кнопку, cross-window drag вкладки со split-view и последовательное закрытие сессий. `qa/readiness-xvfb.sh` проверяет отсутствие runtime-каталога и сокета `err` до и после enable, ввод через `xdotool`, update при прокрутке с изоляцией второй сессии, wire-ошибки `bad-request`/`unknown-key`, `busy` второго писателя, opt-in подтверждения, состояние paste и scrollback history, конкурентное чтение целого `meta.json` при title/cwd/resize, подметание мёртвого PID после `kill -9` и отказ загрузчика при несовпадении версии плагина. `qa/command-xvfb.sh` проверяет command-кадры: lifecycle OSC 777, fallback OSC 133 без выдуманного exit code, `silence` вместо `finished`, отсутствие выдуманного состояния у нового читателя и неизменность monitor-настроек. `qa/copy-path-xvfb.sh` проверяет пункт меню «Copy socket path»: он доступен при включённых сокетах, вставка `ctrl+shift+v` даёт точный путь без лишних пробелов, после выключения пункт исчезает, а `in`/`out` продолжают работать. `qa/lines-xvfb.sh` проверяет поток lines: упорядоченные строки без дублей, новый читатель без старой history, `gap`+`update` при resize/clear/alternate screen и пересинхронизацию медленного клиента без блокировки GUI. `qa/examples-xvfb.sh` запускает клиентов из `examples/` на живой сессии. `qa/mcp-xvfb.sh` запускает MCP-сервер из `mcp/` на живой сессии: обнаружение, создание вкладки с включёнными сокетами, снимок экрана, `run_command`, `wait_for`, `tail_lines`, явный `ctrl-c`, неизвестную клавишу, MCP stdio и отсутствие предупреждения о KPlugin id.

Нужны Xvfb, xdotool, xwininfo, socat, qdbus6, dbus-run-session, python3, vim, ImageMagick и tesseract с языками `rus` и `eng`. Пункт «Agent sockets» выбирается в контекстном меню по тексту: harness снимает скриншот меню, увеличивает его и находит пункт через OCR, поэтому состав меню не влияет на выбор. `QA_BUILD_DIR` обязателен в plugin-режиме; harness печатает путь, mtime и SHA-256 загруженного плагина и отклоняет `.so`, собранный раньше последнего коммита в `src/`:

```sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/stock-konsole-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/repro-drag-close.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/readiness-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/command-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/copy-path-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/lines-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/examples-xvfb.sh
QA_BUILD_DIR="$PWD/build" QA_RUNS=10 qa/mcp-xvfb.sh
```

`QA_RUNS` по умолчанию равен 3. Каждый прогон получает отдельный Xvfb-дисплей, `dbus-run-session` и временные `HOME`/`XDG_*_HOME`; security-sensitive D-Bus API включается только во временном `konsolerc`. Обнаружение тестового сервиса на пользовательской шине делает прогон красным.

Итоговая сводка содержит число успешных прогонов и пути к логам и скриншотам сбоев. Файлы сбоев сохраняются всегда, `QA_KEEP_TMP=1` сохраняет также файлы успешных прогонов. Каталог отчёта выбирается автоматически в `/tmp` либо задаётся через `QA_ARTIFACT_DIR`. Для контроля без плагина используется `QA_MODE=stock qa/repro-drag-close.sh`.

Окно, созданное отсоединением вкладки, открывается со скрытой строкой меню: `--show-menubar` применяется только к первоначальному окну. В таком окне KHamburgerMenu добавляет в контекстное меню штатный пункт «Menu» после действий плагина, поэтому позиция пункта «Agent sockets» в меню зависит от состояния окна. Сам пункт виден и работает в обоих окнах; QA находит его по тексту, а не по позиции.

## Известные ограничения

Выбор между несколькими view одной `Session` автоматически не проверен: штатный split Konsole создаёт новую `Session`.

Действия, выставленные в `ViewManager` до загрузки плагина, теряются при первом обновлении меню: штатный API не предоставляет getter для существующего списка, а сигнал изменения не повторяет прежнее значение. В stock Konsole источников такого списка нет; ограничение относится к внешним плагинам и KPart-host, которые установили действия раньше AgentSockets.

Пункт «Copy socket path» копирует путь каталога сессии (тот же, что в подписи переключателя), а не отдельных файлов `in`/`out`.

Ранее, на Konsole 26.08.2 с Qt 6.12, наблюдалось падение с SIGSEGV в цепочке `QLayout::activate` → `QToolBarAreaLayoutInfo`, если после cross-window drag открыть контекстное меню перенесённой сессии, а затем закрыть сессии. Исходный сценарий переноса split-view дал 5 падений из 5 прогонов без плагина. Это ограничение upstream Konsole/Qt, а не плагина; на Konsole 26.08.3 `qa/repro-drag-close.sh` проходит.

## Пересборка после обновления Konsole

Обновление Konsole требует пересборки. Плагин компилируется против приватных заголовков Konsole и линкуется с версионированными `libkonsoleprivate.so.<version>`/`libkonsoleapp.so.<version>`; ABI, символы и проверка версии загрузчиком следуют за установленным Konsole. Старый плагин либо отвергается загрузчиком (проверка выше), либо, что хуже, загружается с несовместимой библиотекой и падает. Стабильного внешнего ABI, на который можно опереться, нет.

После обновления Konsole создайте source cache по новому тегу и зафиксируйте его SHA в README:

```sh
KONSOLE_VERSION=$(konsole --version | awk '{print $2}')
KONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-$KONSOLE_VERSION"
git clone --depth 1 --branch "v$KONSOLE_VERSION" \
    https://invent.kde.org/utilities/konsole.git "$KONSOLE_SOURCE_DIR"
git -C "$KONSOLE_SOURCE_DIR" rev-parse HEAD
```

Затем используйте чистый build-dir и новый путь к кешу:

```sh
rm -rf build
cmake -S . -B build -G Ninja -DKONSOLE_SOURCE_DIR="$KONSOLE_SOURCE_DIR"
cmake --build build
```

## Лицензия

Проект распространяется под GNU General Public License v2.0 или более поздней версии (`GPL-2.0-or-later`). Полный текст — в [LICENSE](LICENSE). История релизов — в [CHANGELOG.md](CHANGELOG.md).
