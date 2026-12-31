cmake_minimum_required(VERSION 3.20)
project(PrivateStorageMaster LANGUAGES CXX C)

# Private Storage Master: an ASI plugin for Crimson Desert that opens Private
# Storage, the housing chests and the other camp and town storage from anywhere. Rebuilt from scratch for
# 2.02.00; Private Storage Anywhere (Stevi2195) and the 2.00 community build
# (jkiip) are references under upstream/, not sources.

if(NOT WIN32)
    message(FATAL_ERROR "Private Storage Master targets Windows only.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)  # clangd reads build/compile_commands.json
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>") # static CRT, no redist needed

include(FetchContent)
set(FETCHCONTENT_QUIET FALSE)

# MinHook is here only for its HDE64 length decoder, which farhook uses to
# measure the bytes it steals. No MinHook hook is ever created.
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG        master
)
FetchContent_MakeAvailable(minhook)

add_library(PrivateStorageMaster SHARED
    src/dllmain.cpp
    src/core/mod.cpp
    src/core/log.cpp
    src/core/paths.cpp
    src/core/settings.cpp
    src/game/mem.cpp
    src/game/farhook.cpp
    src/game/addresses.cpp
    src/storage/storage.cpp
    src/storage/pad.cpp
    src/storage/capacity.cpp
    src/storage/stacks.cpp
    src/storage/inventory.cpp
    src/storage/deposit.cpp
    src/api/api.cpp
    src/core/diag.cpp
    src/integrations/cmm/cmm_integration.cpp
    src/resources.rc
)

# INI Master reads its metadata out of the INIMETA resource above
# (resources.rc); rebuild when the metadata file changes.
set_source_files_properties(src/resources.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/data/PrivateStorageMaster.inimeta")

target_include_directories(PrivateStorageMaster PRIVATE src include ${minhook_SOURCE_DIR}/src/hde)
target_link_libraries(PrivateStorageMaster PRIVATE minhook)
target_compile_definitions(PrivateStorageMaster PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(PrivateStorageMaster PRIVATE /utf-8 /W3 /EHsc)

# Ctrl+F11 with DebugLog=1 deposits half of the next bag stack, to test the
# auto-store path without Master Looter. Test builds only: players set
# DebugLog=1 to send a log, and a release must not move items on a key they
# never bound. Configure with -DPSM_DEPOSIT_TEST_KEY=ON to get it.
option(PSM_DEPOSIT_TEST_KEY "Ctrl+F11 deposit test key" OFF)
if(PSM_DEPOSIT_TEST_KEY)
    target_compile_definitions(PrivateStorageMaster PRIVATE PSM_DEPOSIT_TEST_KEY)
endif()

# Crimson Mod Menu integration: an alternative settings front-end that writes
# through to the same PrivateStorageMaster.ini. Runtime detection of
# CrimsonModMenu.asi determines whether it activates; when the host is absent the
# plugin behaves as a plain standalone mod.
# SDK headers (crimson_mod_menu_api.h, crimson_mod_menu.hpp) live in the sibling
# Crimson Mod Menu checkout; see licenses/CrimsonModMenu-LICENSE.txt.
target_include_directories(PrivateStorageMaster PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/cmm")

# Diagnostic build: every LOG line on whatever the ini says, plus the
# core/diag.cpp probes (environment and module dump, foreground and focus
# changes, every press of a bound or F key with the reason it was or was not
# acted on, a heartbeat of the poller and frame tick, hook and window
# procedure integrity, PsmPauseInput callers, a poller stall watchdog and
# faults inside the plugin). Made for chasing "the keys do nothing" reports
# that a normal log cannot explain. Never on in a release: the log grows by a
# few lines a second while a key is held, and the version reads -diag<N>.
option(PSM_DIAG "Diagnostic build with extended logging" OFF)
set(PSM_DIAG_TAG "-diag1" CACHE STRING "Version suffix of a diagnostic build")
# A plain test build's suffix, such as -test1: the plugin as it ships, but its
# log and PsmStatus say it is a test build (version.h, PSM_VERSION_FULL).
set(PSM_BUILD_TAG "" CACHE STRING "Version suffix of a test build, such as -test1; empty for a release")
if(PSM_DIAG)
    target_compile_definitions(PrivateStorageMaster PRIVATE PSM_DIAG "PSM_BUILD_TAG=\"${PSM_DIAG_TAG}\"")
elseif(PSM_BUILD_TAG)
    target_compile_definitions(PrivateStorageMaster PRIVATE "PSM_BUILD_TAG=\"${PSM_BUILD_TAG}\"")
endif()
# GetFileVersionInfo (the game exe's version in diag.cpp). Linked in every
# build so the two builds differ only in what the preprocessor keeps.
target_link_libraries(PrivateStorageMaster PRIVATE version psapi)

set_target_properties(PrivateStorageMaster PROPERTIES PREFIX "" SUFFIX ".asi" OUTPUT_NAME "PrivateStorageMaster")

if(MSVC)
    target_compile_options(PrivateStorageMaster PRIVATE /guard:cf)
    target_link_options(PrivateStorageMaster PRIVATE /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /guard:cf)
endif()

add_custom_command(TARGET PrivateStorageMaster POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/dist"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:PrivateStorageMaster>" "${CMAKE_SOURCE_DIR}/dist/"
    COMMENT "Staging dist/"
    VERBATIM
)
