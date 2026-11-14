cmake_minimum_required(VERSION 3.16)
project(konsole-plugin-socket LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

set(KONSOLE_SOURCE_DIR "" CACHE PATH "Path to the Konsole source tree")
if(NOT KONSOLE_SOURCE_DIR)
    message(FATAL_ERROR "Set KONSOLE_SOURCE_DIR to the Konsole source tree")
endif()

find_program(PATCH_EXECUTABLE NAMES patch)
if(NOT PATCH_EXECUTABLE)
    message(FATAL_ERROR "The patch utility is required to patch Konsole")
endif()
set(KONSOLE_CONTEXT_MENU_PATCH "${CMAKE_CURRENT_SOURCE_DIR}/patches/konsole-session-context-menu.patch")
execute_process(
    COMMAND "${PATCH_EXECUTABLE}" -p1 --forward --dry-run
    INPUT_FILE "${KONSOLE_CONTEXT_MENU_PATCH}"
    WORKING_DIRECTORY "${KONSOLE_SOURCE_DIR}"
    RESULT_VARIABLE PATCH_DRY_RUN_RESULT
    OUTPUT_VARIABLE PATCH_DRY_RUN_OUTPUT
    ERROR_VARIABLE PATCH_DRY_RUN_ERROR
)
if(PATCH_DRY_RUN_RESULT EQUAL 0)
    execute_process(
        COMMAND "${PATCH_EXECUTABLE}" -p1 --forward
        INPUT_FILE "${KONSOLE_CONTEXT_MENU_PATCH}"
        WORKING_DIRECTORY "${KONSOLE_SOURCE_DIR}"
        RESULT_VARIABLE PATCH_RESULT
        OUTPUT_VARIABLE PATCH_OUTPUT
        ERROR_VARIABLE PATCH_ERROR
    )
    if(NOT PATCH_RESULT EQUAL 0)
        message(FATAL_ERROR "Could not patch Konsole: ${PATCH_OUTPUT}${PATCH_ERROR}")
    endif()
    message(STATUS "Applied the Konsole session context menu patch")
else()
    execute_process(
        COMMAND "${PATCH_EXECUTABLE}" -p1 --reverse --dry-run
        INPUT_FILE "${KONSOLE_CONTEXT_MENU_PATCH}"
        WORKING_DIRECTORY "${KONSOLE_SOURCE_DIR}"
        RESULT_VARIABLE PATCH_REVERSE_RESULT
        OUTPUT_VARIABLE PATCH_REVERSE_OUTPUT
        ERROR_VARIABLE PATCH_REVERSE_ERROR
    )
    if(PATCH_REVERSE_RESULT EQUAL 0)
        message(STATUS "Konsole session context menu patch is already applied")
    else()
        message(FATAL_ERROR "Konsole is incompatible with the context menu patch: ${PATCH_DRY_RUN_OUTPUT}${PATCH_DRY_RUN_ERROR}${PATCH_REVERSE_OUTPUT}${PATCH_REVERSE_ERROR}")
    endif()
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KONSOLE_CONTEXT_MENU_PATCH}" "${KONSOLE_SOURCE_DIR}/CMakeLists.txt")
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

find_package(ECM 6.0 REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
set(KDE_INSTALL_USE_QT_SYS_PATHS ON)
include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core DBus Network Widgets)
find_package(KF6 6.0 REQUIRED COMPONENTS CoreAddons I18n XmlGui)

configure_file(src/konsole_agentsockets.in.json konsole_agentsockets.json @ONLY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/konsoleapp_export.h"
    "#pragma once\n#define KONSOLEAPP_EXPORT\n#define KONSOLEAPP_NO_EXPORT\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/konsoleprivate_export.h"
    "#pragma once\n#define KONSOLEPRIVATE_EXPORT\n#define KONSOLEPRIVATE_NO_EXPORT\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/config-konsole.h"
    "#pragma once\n#define HAVE_DBUS 1\n#define HAVE_XKBCOMMON 1\n")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/konsole/src")
file(COPY "${KONSOLE_SOURCE_DIR}/src/characters" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/konsole")

kcoreaddons_add_plugin(konsole_agentsocketsplugin
    SOURCES
        src/agentinputhandler.cpp
        src/agentinputhandler.h
        src/agentsessionbridge.cpp
        src/agentsessionbridge.h
        src/agentruntime.cpp
        src/agentruntime.h
        src/agentsocketsplugin.cpp
        src/agentsocketsplugin.h
    INSTALL_NAMESPACE "konsoleplugins"
)
target_include_directories(konsole_agentsocketsplugin PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_CURRENT_BINARY_DIR}/konsole/src"
    "${KONSOLE_SOURCE_DIR}/src"
)
target_link_libraries(konsole_agentsocketsplugin PRIVATE
    Qt6::Core
    Qt6::DBus
    Qt6::Network
    Qt6::Widgets
    KF6::CoreAddons
    KF6::I18n
    KF6::XmlGui
    "${KONSOLEAPP_LIBRARY}"
    "${KONSOLEPRIVATE_LIBRARY}"
)
set_target_properties(konsole_agentsocketsplugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/konsoleplugins"
)

message(STATUS "Konsole source version: ${KONSOLE_VERSION}")
message(STATUS "Plugin metadata version: ${KONSOLE_PLUGIN_VERSION}")
message(STATUS "Konsole app library: ${KONSOLEAPP_LIBRARY}")
message(STATUS "Konsole private library: ${KONSOLEPRIVATE_LIBRARY}")
