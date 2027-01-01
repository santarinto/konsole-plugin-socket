# Konsole Agent Sockets

![Баннер Konsole Agent Sockets](docs/brand/konsole-agent-sockets-banner.png)

<p align="center"><a href="https://github.com/santarinto/konsole-plugin-socket/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/santarinto/konsole-plugin-socket/ci.yml?branch=main&label=CI" alt="CI"></a> <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--2.0--or--later-blue" alt="License: GPL-2.0-or-later"></a> <a href="https://github.com/santarinto/konsole-plugin-socket/releases"><img src="https://img.shields.io/github/v/release/santarinto/konsole-plugin-socket" alt="Latest release"></a> <a href="https://www.opendesktop.org/p/2383462/"><img src="https://img.shields.io/badge/KDE%20Store-opendesktop-1d99f3" alt="KDE Store"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/v/konsole-agent-mcp?label=PyPI" alt="PyPI"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/dm/konsole-agent-mcp?label=PyPI%20downloads" alt="PyPI downloads"></a> <a href="https://pypi.org/project/konsole-agent-mcp/"><img src="https://img.shields.io/pypi/pyversions/konsole-agent-mcp" alt="Python 3.11+"></a> <img src="https://img.shields.io/badge/Qt%206-KF6-green" alt="Qt 6 / KF6"> <img src="https://img.shields.io/badge/Linux-KDE%20Plasma-1d99f3" alt="Linux / KDE Plasma"> <a href="mcp/README.md"><img src="https://img.shields.io/badge/MCP-server-purple" alt="MCP server"></a></p>
<!-- CodeRabbit badge: add it here when the app is enabled for the repository. -->

**Версия 1.2.0.** Внешний плагин Konsole: агент читает экран вкладки и печатает в неё через два локальных Unix-сокета — без скриншотов, OCR и мультиплексора. Это русская версия документа; английская — [README.md](README.md). Сборки лежат в [KDE Store](https://www.opendesktop.org/p/2383462/).

## Зачем / сценарии использования

ИИ-агенты уже живут в терминалах, но сам терминал для них — чёрный ящик: надёжно увидеть, что на экране, различить вкладки и понять, действительно ли команда завершилась, без скриншотов, OCR-трюков или обёртки каждого шелла в tmux нельзя. Konsole Agent Sockets закрывает этот разрыв изнутри Konsole: у включённой вкладки появляются каталог обнаружения с сокетом `in` (печатать в сессию), сокетом `out` (читать точный экран структурированными кадрами) и самописывающимся `meta.json`.

Что это открывает:

- **Управлять TUI, который уже запущен.** Отправить промпт Codex, OpenCode или другому агенту во вкладке и нажать Enter; ответы читаются обратно со снимков экрана. Если у такого TUI включён bracketed paste, текст приходит целиком одной bracketed paste, поэтому следующий Enter отправляет сообщение, а не становится частью вставки. С текущим плагином промпт и Enter уходят одной атомарной операцией — между ними ничего не может попасть.
- **Давать агенту доводить настоящую работу.** `run_command` ждёт фактического завершения (событие `finished` shell integration или тишину), `tail_lines` читает завершённые строки включая scrollback, `wait_for` следит за шаблоном на экране — без опросов скриншотами и гаданий по `sleep`.
- **Работать поперёк вкладок и окон.** `list_sessions` обнаруживает каждую включённую сессию (каталог, id, `instanceId`, человекочитаемое имя, cwd, окно и необязательные явные метки `project`/`role`/`agent` для фильтрации без чтения экрана), а `create_session` открывает вкладку с уже включёнными сокетами. У включённых вкладок в заголовке также есть короткое имя животного (`fox`, `owl`, `lynx`, …), чтобы человек различал их с одного взгляда. На каждой вкладке показывается иконка ИИ-агента, запущенного на переднем плане (Claude Code, Codex, OpenCode, Gemini CLI, Kimi Code, Grok CLI или Hermes Agent); агент определяется по локальному процессу, а не по заголовку или тексту экрана. Фоновые и неактивные вкладки продолжают работать: поток `out` отслеживает последний сфокусированный view сессии.
- **Питать трей или панель.** Read-only контракт `inventory` возвращает metadata-only JSON по каждой включённой сессии: проверенный абсолютный путь, стабильную идентичность, nullable-метку животного, явные метки project/role/agent (неизвестные — `null`) и статус `present`/`stale` с причиной. Он не открывает сокеты и не читает содержимое терминала, не выдумывает model/busy/context и предоставляет `revalidate` перед копированием пути.
- **Автоматизировать без мультиплексора.** Прямые клиенты на `socat` или Python используют те же NDJSON-сокеты. Не нужно создавать, подключать и прибирать сессию tmux/screen, а собственная семантика Konsole для split, detach и закрытия остаётся нетронутой.

Почему плагин Konsole, а не generic-терминальный сокет? Потому что полезные факты живут в эмуляции Konsole, а не в байтовом потоке pty: какой буфер показан (`primary`/`alternate`, смена `epoch`), включила ли программа bracketed paste, где курсор и что последний сфокусированный view напечатал после перехода в другое окно. Плагин наследует штатный `IKonsolePlugin` — он работает с непропатченным Konsole, лишнего демона в сессии нет, а каждая вкладка включается из своего контекстного меню или через пункт **Plugins → Agent sockets** (выключение отправляет `bye` и удаляет каталог обнаружения). Это также завершённая небольшая система целиком — плагин, сокетный протокол, MCP-сервер, unit-тесты и Xvfb-QA по каждому сценарию.

## Быстрый старт

Установите пакет для Arch из [GitHub Releases](https://github.com/santarinto/konsole-plugin-socket/releases) или плагин из [KDE Store](https://www.opendesktop.org/p/2383462/), либо соберите под установленный Konsole, ничего не устанавливая (см. [Arch Linux](docs/arch.md) про PKGBUILD и статус AUR):

```sh
git clone --depth 1 --branch v26.08.3 \
    https://invent.kde.org/utilities/konsole.git \
    "$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR="$HOME/.cache/konsole-plugin-socket/konsole-26.08.3"
cmake --build build
QT_PLUGIN_PATH="$PWD/build" konsole
```

Подробности (включая зафиксированный commit source cache) — в [Сборка, установка и QA](docs/build.md). В новом Konsole включите **Agent sockets** для активной панели через **Plugins → Agent sockets** (есть и в hamburger-меню, хоткей при желании назначается в Configure Keyboard Shortcuts) или из контекстного меню вкладки; галочка показывает состояние активной панели. Пункт **Copy socket path** копирует каталог обнаружения сессии, пока сокеты включены. Если TUI с mouse tracking перехватывает правый клик, откройте меню Konsole через Shift+правый клик, клавишу Context Menu или Shift+F10 для hamburger-меню.

<p align="center"><img src="docs/screenshots/agent-sockets-menu.png" alt="Контекстное меню сессии с путём Agent sockets и Copy socket path"></p>

Без включённых сокетов тех же пунктов в меню нет; оба скриншота и варианты логотипа лежат в [docs/screenshots/](docs/screenshots/README.md).

MCP-сервер опубликован на PyPI как [`konsole-agent-mcp`](https://pypi.org/project/konsole-agent-mcp/). Это отдельный Python-пакет: запустить его одной командой можно через `uvx` или установить через `pip` (нужен Python 3.11+, плагин Konsole ставится отдельно):

```sh
uvx konsole-agent-mcp
# или
pip install konsole-agent-mcp
konsole-agent-mcp
```

Подключите MCP-клиент через `uvx`:

```json
{
  "mcpServers": {
    "konsole": {
      "command": "uvx",
      "args": ["konsole-agent-mcp"]
    }
  }
}
```

Или запускайте из репозитория (`uv` должен быть в `PATH`; путь к `mcp/` — абсолютный):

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

Вызовите `list_sessions`, затем `read_screen`, `send_text` или `send_key` для включённой сессии; `create_session` открывает вкладку с уже включёнными сокетами. Заметки по установке для Arch, Debian/Ubuntu и Fedora и остальные конфиги клиентов — в [MCP-сервере](docs/mcp.md). Если есть только каталог обнаружения, используйте [шпаргалку](docs/agent-quickstart.md).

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

Агент говорит с MCP по stdio; сервер говорит с сессией на NDJSON. Предпочитайте MCP-сервер — он добавляет обнаружение сессий по имени, ожидание завершения и совместимые запасные пути для старых плагинов. Прямые клиенты обходятся без сервера и используют те же сокеты; см. [Сокетный протокол](docs/protocol.md).

## Документация

- [Шпаргалка](docs/agent-quickstart.md) — примеры на socat, Python и MCP по шагам.
- [Сокетный протокол](docs/protocol.md) — обнаружение и `meta.json`, имена сессий, кадры snapshot/update, ввод текста и подтверждения, command-события, поток lines, примеры клиентов и известные ограничения.
- [Контракт инвентаря сессий](docs/session-inventory.md) — read-only metadata-only JSON для внешних потребителей, правила stale/identity и revalidate перед копированием пути.
- [MCP-сервер](docs/mcp.md) — все инструменты, правила разрешения сессий, CLI inventory/revalidate и конфигурация клиентов для MCP, opencode и ZCode.
- [Сборка, установка и QA](docs/build.md) — source cache, сборка, запуск без установки, установка, unit-тесты, сценарии Xvfb-QA и пересборка после обновления Konsole.
- [Arch Linux](docs/arch.md) — релизный пакет, сборка по PKGBUILD и статус AUR.
- [Логотип](docs/brand/konsole-agent-sockets-logo.png) — отдельный логотип проекта (прозрачный PNG).
- [Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md) · [Лицензия](LICENSE)

## Безопасность

Сокеты опираются на файловые права, а не на аутентификацию. Корень runtime и каталог каждой сессии имеют права `0700`, `in`, `out` и `meta.json` — `0600`, владелец — пользователь, запустивший Konsole. Любой процесс того же пользователя (включая любого запущенного им агента) может подключиться, читать экран и вводить текст в сессию; различить их невозможно, и это не граница привилегий. Не полагайтесь на сокеты как на изоляцию недоверенного кода: запускайте его от другого пользователя или в песочнице. Кадры из терминала (особенно command-события `OSC 777`/`OSC 133`) — недоверенные подсказки программы, работающей в сессии.

## Лицензия

Проект распространяется под GNU General Public License v2.0 или более поздней версии (`GPL-2.0-or-later`). Полный текст — в [LICENSE](LICENSE). История релизов — в [CHANGELOG.md](CHANGELOG.md).
