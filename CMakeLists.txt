# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.16)
project(konsole-plugin-socket LANGUAGES CXX)

# Версия продукта (плагина как самостоятельного проекта), независимая от версии
# Konsole. Метаданные KPlugin.Version по-прежнему берут версию Konsole: плагин
# должен совпадать с установленным Konsole (см. README).
set(AGENT_SOCKETS_PRODUCT_VERSION "1.2.0" CACHE STRING "Agent Sockets product version")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

option(BUILD_PLUGIN "Build the Konsole plugin" ON)
include(CTest)

if(BUILD_PLUGIN)
    find_package(ECM 6.0 REQUIRED NO_MODULE)
    set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
    if(NOT DEFINED KDE_INSTALL_USE_QT_SYS_PATHS)
        set(KDE_INSTALL_USE_QT_SYS_PATHS ON)
    endif()
    include(KDEInstallDirs)
    include(KDECMakeSettings)
    include(KDECompilerSettings NO_POLICY_SCOPE)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

add_library(agentprotocol STATIC
    src/agentprotocol.cpp
    src/agentprotocol.h
    src/agentcommandstate.cpp
    src/agentcommandstate.h
    src/agentlinetracker.cpp
    src/agentlinetracker.h
    src/agentframequeue.cpp
    src/agentframequeue.h
    src/agentupdatecoalescer.cpp
    src/agentupdatecoalescer.h
)
set_target_properties(agentprotocol PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(agentprotocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(agentprotocol PUBLIC Qt6::Core)

add_library(agentruntime STATIC
    src/agentruntime.cpp
    src/agentruntime.h
    src/agentdetect.cpp
    src/agentdetect.h
)
set_target_properties(agentruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(agentruntime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(agentruntime PUBLIC Qt6::Core)

if(BUILD_PLUGIN OR BUILD_TESTING)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Network)
    add_library(agentsocketwriter STATIC
        src/agentsocketwriter.cpp
        src/agentsocketwriter.h
    )
    set_target_properties(agentsocketwriter PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(agentsocketwriter PUBLIC agentprotocol Qt6::Network)
endif()

if(BUILD_TESTING)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    add_executable(agentprotocoltest tests/agentprotocoltest.cpp)
    target_link_libraries(agentprotocoltest PRIVATE agentprotocol Qt6::Test)
    add_test(NAME agentprotocol COMMAND agentprotocoltest)
    add_executable(agentupdatetest tests/agentupdatetest.cpp)
    target_link_libraries(agentupdatetest PRIVATE agentprotocol Qt6::Test)
    add_test(NAME agentupdate COMMAND agentupdatetest)
    add_executable(agentsocketwritertest tests/agentsocketwritertest.cpp)
    target_link_libraries(agentsocketwritertest PRIVATE agentsocketwriter Qt6::Test)
    add_test(NAME agentsocketwriter COMMAND agentsocketwritertest)
    add_executable(agentcommandtest tests/agentcommandtest.cpp)
    target_link_libraries(agentcommandtest PRIVATE agentprotocol Qt6::Test)
    add_test(NAME agentcommand COMMAND agentcommandtest)
    add_executable(agentlinetrackertest tests/agentlinetrackertest.cpp)
    target_link_libraries(agentlinetrackertest PRIVATE agentprotocol Qt6::Test)
    add_test(NAME agentlinetracker COMMAND agentlinetrackertest)
    add_executable(agentruntimetest tests/agentruntimetest.cpp)
    target_link_libraries(agentruntimetest PRIVATE agentruntime Qt6::Test)
    add_test(NAME agentruntime COMMAND agentruntimetest)
endif()

if(NOT BUILD_PLUGIN)
    return()
endif()

set(KONSOLE_SOURCE_DIR "" CACHE PATH "Path to the Konsole source tree")
if(NOT KONSOLE_SOURCE_DIR)
    message(FATAL_ERROR "Set KONSOLE_SOURCE_DIR to the Konsole source tree")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KONSOLE_SOURCE_DIR}/CMakeLists.txt")
file(READ "${KONSOLE_SOURCE_DIR}/CMakeLists.txt" KONSOLE_CMAKE)
string(REGEX MATCH "set\\(RELEASE_SERVICE_VERSION_MAJOR \"([0-9]+)\"\\)" _ "${KONSOLE_CMAKE}")
set(KONSOLE_VERSION_MAJOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "set\\(RELEASE_SERVICE_VERSION_MINOR \"([0-9]+)\"\\)" _ "${KONSOLE_CMAKE}")
set(KONSOLE_VERSION_MINOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "set\\(RELEASE_SERVICE_VERSION_MICRO \"([0-9]+)\"\\)" _ "${KONSOLE_CMAKE}")
set(KONSOLE_VERSION_MICRO "${CMAKE_MATCH_1}")
if(KONSOLE_VERSION_MAJOR STREQUAL "" OR KONSOLE_VERSION_MINOR STREQUAL "" OR KONSOLE_VERSION_MICRO STREQUAL "")
    message(FATAL_ERROR "Could not read RELEASE_SERVICE_VERSION from ${KONSOLE_SOURCE_DIR}/CMakeLists.txt")
endif()
set(KONSOLE_VERSION "${KONSOLE_VERSION_MAJOR}.${KONSOLE_VERSION_MINOR}.${KONSOLE_VERSION_MICRO}")

find_program(KONSOLE_EXECUTABLE NAMES konsole)
if(KONSOLE_EXECUTABLE)
    execute_process(
        COMMAND "${KONSOLE_EXECUTABLE}" --version
        RESULT_VARIABLE KONSOLE_VERSION_RESULT
        OUTPUT_VARIABLE KONSOLE_VERSION_STDOUT
        ERROR_VARIABLE KONSOLE_VERSION_STDERR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    if(NOT KONSOLE_VERSION_RESULT EQUAL 0)
        message(WARNING "Could not run konsole --version; source cache version was not verified")
    else()
        string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" INSTALLED_KONSOLE_VERSION "${KONSOLE_VERSION_STDOUT}\n${KONSOLE_VERSION_STDERR}")
        if(INSTALLED_KONSOLE_VERSION STREQUAL "")
            message(WARNING "Could not parse konsole --version; source cache version was not verified")
        elseif(NOT INSTALLED_KONSOLE_VERSION STREQUAL KONSOLE_VERSION)
            message(FATAL_ERROR "KONSOLE_SOURCE_DIR version ${KONSOLE_VERSION} does not match installed Konsole ${INSTALLED_KONSOLE_VERSION}; update the source cache to tag v${INSTALLED_KONSOLE_VERSION} and use a clean build directory")
        endif()
    endif()
else()
    message(WARNING "konsole was not found in PATH; source cache version was not verified")
endif()

if(NOT DEFINED KONSOLE_PLUGIN_VERSION)
    set(KONSOLE_PLUGIN_VERSION "${KONSOLE_VERSION}")
endif()

set(KONSOLE_LIBRARY_DIR "" CACHE PATH "Directory containing the versioned Konsole libraries")
unset(KONSOLEAPP_LIBRARY CACHE)
find_file(KONSOLEAPP_LIBRARY
    NAMES "libkonsoleapp.so.${KONSOLE_VERSION}"
    HINTS "${KONSOLE_LIBRARY_DIR}"
    PATHS /usr/lib /usr/lib64 /usr/local/lib
)
unset(KONSOLEPRIVATE_LIBRARY CACHE)
find_file(KONSOLEPRIVATE_LIBRARY
    NAMES "libkonsoleprivate.so.${KONSOLE_VERSION}"
    HINTS "${KONSOLE_LIBRARY_DIR}"
    PATHS /usr/lib /usr/lib64 /usr/local/lib
)
if(NOT KONSOLEAPP_LIBRARY OR NOT KONSOLEPRIVATE_LIBRARY)
    message(FATAL_ERROR "Could not find libkonsoleapp.so.${KONSOLE_VERSION} and libkonsoleprivate.so.${KONSOLE_VERSION}; set KONSOLE_LIBRARY_DIR")
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core DBus Network Widgets)
find_package(KF6 6.0 REQUIRED COMPONENTS Config CoreAddons I18n XmlGui)

configure_file(src/konsole_agentsockets.in.json konsole_agentsockets.json @ONLY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/konsoleapp_export.h"
    "#pragma once\n#define KONSOLEAPP_EXPORT\n#define KONSOLEAPP_NO_EXPORT\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/konsoleprivate_export.h"
    "#pragma once\n#define KONSOLEPRIVATE_EXPORT\n#define KONSOLEPRIVATE_NO_EXPORT\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/config-konsole.h"
    "#pragma once\n#define HAVE_DBUS 1\n#define HAVE_XKBCOMMON 1\n")
kcoreaddons_add_plugin(konsole_agentsocketsplugin
    SOURCES
        src/agentinputhandler.cpp
        src/agentinputhandler.h
        src/agentsessionbridge.cpp
        src/agentsessionbridge.h
        src/agentsnapshot.cpp
        src/agentsnapshot.h
        src/agentsocketsplugin.cpp
        src/agentsocketsplugin.h
    INSTALL_NAMESPACE "konsoleplugins"
)
target_compile_definitions(konsole_agentsocketsplugin PRIVATE
    AGENT_SOCKETS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
target_include_directories(konsole_agentsocketsplugin PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${KONSOLE_SOURCE_DIR}/src"
    # ScreenWindow.h includes ../characters/Character.h; this resolves it to src/characters.
    "${KONSOLE_SOURCE_DIR}/src/terminalDisplay"
)
target_link_libraries(konsole_agentsocketsplugin PRIVATE
    agentprotocol
    agentruntime
    agentsocketwriter
    Qt6::Core
    Qt6::DBus
    Qt6::Network
    Qt6::Widgets
    KF6::ConfigCore
    KF6::CoreAddons
    KF6::I18n
    KF6::XmlGui
    "${KONSOLEAPP_LIBRARY}"
    "${KONSOLEPRIVATE_LIBRARY}"
)
set_target_properties(konsole_agentsocketsplugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/konsoleplugins"
)

# KDEInstallDirs вычисляет пути из Qt, поэтому включаем его повторно после
# find_package(Qt6): первый include в начале файла проходит до Qt.
include(KDEInstallDirs)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/konsole_agentsockets.json" DESTINATION "${KDE_INSTALL_PLUGINDIR}/konsoleplugins")
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/readme_ru.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    DESTINATION "${KDE_INSTALL_DATADIR}/doc/konsole-plugin-socket"
)
# The README links to docs/agent-quickstart.md and docs/arch.md. Installing
# those files beside README.md breaks the relative links in the installed tree.
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/agent-quickstart.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/arch.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/session-inventory.md"
    DESTINATION "${KDE_INSTALL_DATADIR}/doc/konsole-plugin-socket/docs"
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/session-inventory.json"
    DESTINATION "${KDE_INSTALL_DATADIR}/doc/konsole-plugin-socket/docs/examples"
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/icons/hicolor"
    DESTINATION "${KDE_INSTALL_DATADIR}/konsole-plugin-socket/icons"
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/NOTICE.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Hermes-MIT.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Lobe-Icons-MIT.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Simple-Icons-CC0-1.0.txt"
    DESTINATION "${KDE_INSTALL_DATADIR}/konsole-plugin-socket/icons"
)
# namcap requires a license file under share/licenses for the MIT identifier.
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/NOTICE.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Hermes-MIT.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Lobe-Icons-MIT.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/LICENSE-Simple-Icons-CC0-1.0.txt"
    DESTINATION "${KDE_INSTALL_DATADIR}/licenses/konsole-plugin-socket"
)

message(STATUS "Agent Sockets product version: ${AGENT_SOCKETS_PRODUCT_VERSION}")

message(STATUS "Konsole source version: ${KONSOLE_VERSION}")
message(STATUS "Plugin metadata version: ${KONSOLE_PLUGIN_VERSION}")
message(STATUS "Konsole app library: ${KONSOLEAPP_LIBRARY}")
message(STATUS "Konsole private library: ${KONSOLEPRIVATE_LIBRARY}")
