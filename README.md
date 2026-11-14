# Konsole Agent Sockets

Внешний плагин `IKonsolePlugin` на C++20 и Qt 6. Пункт «Сокеты агента» включает для сессии каталог обнаружения, сокеты `in` и `out` и `meta.json`. Канал `in` принимает кадры `text` и `key`, а при выключении клиенты получают `bye`; кадры `out` пока не реализованы.

## Сборка

Нужны CMake, extra-cmake-modules, утилита `patch`, Qt 6, KF6 CoreAddons, I18n и XmlGui, дерево исходников Konsole той же версии, что установленный Konsole, и его версионные библиотеки.

При настройке плагина CMake применяет `patches/konsole-session-context-menu.patch` к дереву Konsole. Патч только передаёт плагинам сигнал перед показом контекстного меню сессии. Для работы этого API нужно собрать и установить Konsole из пропатченного дерева, а плагин слинковать с его библиотеками.

```sh
cmake -S . -B build -G Ninja \
    -DKONSOLE_SOURCE_DIR=/path/to/konsole \
    -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
```

Если библиотеки находятся не в стандартном каталоге, задайте `KONSOLE_LIBRARY_DIR`. Если ECM не установлен системно, задайте `ECM_DIR=/path/to/share/ECM/cmake`.

Версия плагина по умолчанию берётся из `RELEASE_SERVICE_VERSION` дерева Konsole. Для проверки отказа загрузчика можно переопределить только метаданные через `KONSOLE_PLUGIN_VERSION`.

Результат сборки находится в `build/konsoleplugins/konsole_agentsocketsplugin.so`. Для проверки без установки добавьте `build` в `QT_PLUGIN_PATH`. Установка выполняется в `${KDE_INSTALL_PLUGINDIR}/konsoleplugins`.

## Пересборка после обновления Konsole

`packaging/konsole-plugin-socket-rebuild.hook` предназначен для `/etc/pacman.d/hooks/`. Он запускает `cmake --build /var/lib/konsole-plugin-socket/build --target install` после обновления пакета `konsole`.

Ставьте hook только если сборка заранее настроена именно в `/var/lib/konsole-plugin-socket/build` с установкой в `/usr`, а дерево `KONSOLE_SOURCE_DIR` обновляется вместе с системным пакетом Konsole. Иначе измените путь в `Exec` либо пересобирайте вручную: старое дерево исходников после обновления даст старую `MAJOR.MINOR`, и Konsole молча не загрузит плагин.
