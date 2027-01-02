cmake_minimum_required(VERSION 3.22)

set(CREATION_ENGINE_VERSION "0.0.1" CACHE STRING "Djehuti Engine product version")
project(CreationEngine VERSION ${CREATION_ENGINE_VERSION} LANGUAGES C CXX)

get_filename_component(CREATION_ENGINE_SUITE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(CREATION_OPENXR_SHARED_DEPS_ROOT "${CREATION_ENGINE_SUITE_DIR}/../openxr-deps/x64-windows"
    CACHE PATH "Prebuilt OpenXR SDK root")
find_path(CREATION_OPENXR_INCLUDE_DIR NAMES openxr/openxr.h
    HINTS "${CREATION_OPENXR_SHARED_DEPS_ROOT}/include")
find_library(CREATION_OPENXR_LOADER_LIBRARY NAMES openxr_loader
    HINTS "${CREATION_OPENXR_SHARED_DEPS_ROOT}/lib")

# OpenXR/VR support is a required capability of Creation Engine, not an
# optional extra -- it must not silently disable itself when the shared SDK
# location isn't found. Fail loudly and say exactly what to fix, rather than
# quietly building a VR-incapable editor that looks fine until someone puts
# a headset on.
if (NOT CREATION_OPENXR_INCLUDE_DIR OR NOT CREATION_OPENXR_LOADER_LIBRARY)
    message(FATAL_ERROR
        "Djehuti Engine requires the OpenXR SDK and did not find it. "
        "Expected it at ${CREATION_OPENXR_SHARED_DEPS_ROOT}. If it has moved, reconfigure with "
        "-DCREATION_OPENXR_SHARED_DEPS_ROOT=<sdk-root> or set "
        "-DCREATION_OPENXR_INCLUDE_DIR=<path>/include "
        "-DCREATION_OPENXR_LOADER_LIBRARY=<path>/lib/openxr_loader.lib.")
endif()
set(CREATION_ENGINE_HAS_OPENXR 1)
message(STATUS "Djehuti Engine: OpenXR runtime support enabled (${CREATION_OPENXR_INCLUDE_DIR})")

# LLVM / vcpkg Build Rule (see AGENTS.md): LLVM must NEVER be managed by
# this app's own vcpkg.json manifest. A real incident happened here --
# `vcpkg install` (run to add an unrelated small dependency) reconciled the
# WHOLE manifest, which included llvm at the time, and both removed the
# already-built LLVM AND started rebuilding it from source before it was
# caught and killed. `llvm` has been deliberately removed from vcpkg.json
# entirely as the actual fix (not just a warning) -- with it gone from the
# manifest, `vcpkg install` on this project can structurally never touch
# LLVM again, no matter why someone runs it.
#
# This means LLVM discovery can no longer rely on vcpkg's own manifest
# machinery at all; the path below used to be found only because an old
# cached LLVM_DIR value happened to still point at it from before llvm was
# removed here -- that was invisible and undocumented. This makes the same
# path explicit, and fails loudly and immediately (not with vcpkg's own
# confusing "could not find LLVMConfig.cmake" error two subdirectories
# deep in third_party/FrustLang) if LLVM isn't actually there, with a
# message that says exactly what NOT to do about it.
set(CREATION_ENGINE_LLVM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg_installed/x64-windows/share/llvm"
    CACHE PATH "LLVM CMake package directory -- manually provisioned, NEVER vcpkg-managed for this app.")
if (NOT EXISTS "${CREATION_ENGINE_LLVM_DIR}/LLVMConfig.cmake")
    message(FATAL_ERROR
        "LLVM is missing at ${CREATION_ENGINE_LLVM_DIR} (LLVMConfig.cmake not "
        "found). This project deliberately does NOT vcpkg-manage LLVM -- see "
        "the LLVM / vcpkg Build Rule above and in AGENTS.md. "
        "DO NOT run 'vcpkg install' to fix this -- it no longer knows about "
        "llvm at all and cannot help. LLVM needs to be restored/rebuilt "
        "through some other deliberate, explicitly-approved process, then "
        "placed back at this exact path (or point -DCREATION_ENGINE_LLVM_DIR= "
        "at wherever it actually lives).")
endif()
set(LLVM_DIR "${CREATION_ENGINE_LLVM_DIR}" CACHE PATH "" FORCE)

# The Bridge watcher uses VfsService's WebSocket client dependency. Both
# libraries can also be supplied as existing standalone package trees.
set(CREATION_ENGINE_IXWEBSOCKET_VCPKG_ROOT
    "${CREATION_ENGINE_SUITE_DIR}/services/VfsService/build/vcpkg_installed/x64-windows"
    CACHE PATH "Prebuilt ixwebsocket package root")
set(CREATION_ENGINE_ZLIB_VCPKG_ROOT "${CREATION_ENGINE_IXWEBSOCKET_VCPKG_ROOT}"
    CACHE PATH "Prebuilt zlib package root")
set(ZLIB_ROOT "${CREATION_ENGINE_ZLIB_VCPKG_ROOT}")
find_library(ZLIB_LIBRARY_RELEASE NAMES z zlib zlibstatic zlib1 zs
    PATHS "${ZLIB_ROOT}/lib" NO_DEFAULT_PATH)
find_library(ZLIB_LIBRARY_DEBUG NAMES zd zlibd zlibstaticd zlib1d zsd
    PATHS "${ZLIB_ROOT}/debug/lib" NO_DEFAULT_PATH)
find_package(ZLIB MODULE REQUIRED)
if (NOT ZLIB_LIBRARY_DEBUG OR NOT ZLIB_LIBRARY_RELEASE)
    message(FATAL_ERROR
        "Djehuti Engine requires the zlib Debug and Release libraries. "
        "Set -DCREATION_ENGINE_ZLIB_VCPKG_ROOT to the prebuilt package root.")
endif()
find_package(ixwebsocket CONFIG REQUIRED
    PATHS "${CREATION_ENGINE_IXWEBSOCKET_VCPKG_ROOT}" NO_DEFAULT_PATH)
set_target_properties(ixwebsocket::ixwebsocket PROPERTIES
    MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
    MAP_IMPORTED_CONFIG_MINSIZEREL Release
)

# Jolt's exported target provides the compile definitions needed for the
# prebuilt library's ABI.
set(Jolt_DIR "${CREATION_ENGINE_SUITE_DIR}/third_party/jolt-vcpkg/vcpkg_installed/x64-windows/share/Jolt"
    CACHE PATH "Directory containing the prebuilt JoltConfig.cmake")
find_package(Jolt CONFIG REQUIRED)

# Navigation meshes and pathfinding (docs/NAVIGATION.md): Recast/Detour, prebuilt with vcpkg in classic mode
# (LOCAL_ENVIRONMENT.md). Never through this app's manifest.
set(CREATION_ENGINE_RECAST_ROOT "D:/vcpkg/packages/recastnavigation_x64-windows"
    CACHE PATH "Prebuilt recastnavigation package root")
find_package(recastnavigation CONFIG REQUIRED PATHS "${CREATION_ENGINE_RECAST_ROOT}" NO_DEFAULT_PATH)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Several Engine smoke targets compile generated JUCE and FRust-adjacent
# sources in parallel even when the outer MSBuild invocation uses /m:1.
# MSVC needs /FS to synchronize their shared debug-symbol database.
if(MSVC)
    add_compile_options(/FS)
endif()

# Debug builds are optimised: unoptimised, the frame and asset paths ran the game at less than half its Release rate. Symbols,
# assertions and the debug runtime (so the ABI of the prebuilt debug libraries) stay. Turn this off to step through engine
# code line by line. Set before any subdirectory so every library the Engine builds gets the same flags.
option(CREATION_ENGINE_OPTIMIZED_DEBUG "Compile Debug builds with optimisation" ON)
if(MSVC AND CREATION_ENGINE_OPTIMIZED_DEBUG)
    foreach(language C CXX)
        string(REPLACE "/Od" "/O2" CMAKE_${language}_FLAGS_DEBUG "${CMAKE_${language}_FLAGS_DEBUG}")
        string(REPLACE "/Ob0" "/Ob2" CMAKE_${language}_FLAGS_DEBUG "${CMAKE_${language}_FLAGS_DEBUG}")
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${language}_FLAGS_DEBUG "${CMAKE_${language}_FLAGS_DEBUG}")
    endforeach()
endif()

if(NOT DEFINED JUCE_DIR)
    message(FATAL_ERROR "Set JUCE_DIR to your JUCE root directory before configuring (same JUCE checkout Creation Station uses).")
endif()

enable_testing()

add_subdirectory("${JUCE_DIR}" juce)
# JUCE's recommended flags turn optimisation off again for Debug; keep the Engine's choice.
if(MSVC AND CREATION_ENGINE_OPTIMIZED_DEBUG)
    get_target_property(juce_config_options juce_recommended_config_flags INTERFACE_COMPILE_OPTIONS)
    string(REPLACE ",/Od" ",/O2" juce_config_options "${juce_config_options}")
    set_property(TARGET juce_recommended_config_flags PROPERTY INTERFACE_COMPILE_OPTIONS "${juce_config_options}")
endif()
# The engine links one external zlib (ZLIB::ZLIB). Every library that carries its own juce_core.obj must therefore NOT include
# JUCE's bundled zlib: otherwise a static library's juce_core.obj is loaded to resolve `deflate` and collides with the program's
# own juce_core.obj at link (LNK2005/LNK1169, seen in the Release build). Applies to every target created below this line.
add_compile_definitions(JUCE_INCLUDE_ZLIB_CODE=0)
# A non-Debug player that still honours the Developer API when the exported profile enables diagnostics (automated multiplayer and
# performance tests that cannot run at Debug speed). Off for shipped templates.
option(CREATION_ENGINE_DEVELOPMENT_RUNTIME "Build the standalone player with the development runtime outside Debug" OFF)
include_directories(SYSTEM "${ZLIB_INCLUDE_DIR}")
# ...and so every program that links JUCE needs that external zlib, tests of the shared libraries included.
link_libraries(debug "${ZLIB_LIBRARY_DEBUG}" optimized "${ZLIB_LIBRARY_RELEASE}")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/entt/CMakeLists.txt")
    add_subdirectory(third_party/entt)
elseif(EXISTS "D:/000 Creation Engine/third_party/entt/CMakeLists.txt")
    add_subdirectory("D:/000 Creation Engine/third_party/entt" EnttExternal)
else()
    message(FATAL_ERROR "Could not find the entt dependency for Creation Engine.")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../shared/JuceDocking/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/JuceDocking"
                     "${CMAKE_CURRENT_BINARY_DIR}/CreationSuiteSharedJuceDocking")
endif()

# --- Shared, framework-agnostic libraries --------------------------------
# NodeSystem is language-neutral graph infrastructure, owned by the suite
# (docs/SHARED_EXTRACTION_PLAN.md) so every app -- Engine, Texture, and
# whatever else needs node-graph-authored content -- shares one substrate
# and one node catalog contract instead of drifting apart. Previously
# Engine kept its own forked copy under this directory; that fork is gone
# (wwestlake/Creation-Suite#115) and its FRust-specific pieces
# (frust_codegen, node_library) were carried over into the shared copy
# rather than left behind.
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/NodeSystem" CreationSuiteSharedNodeSystem)
# MaterialSystem: the node-graph -> GLSL compiler, shared for the same
# reason NodeSystem is -- Creation Texture will produce the same kind of
# materials Engine does (docs/MATERIAL_SYSTEM_PLAN.md).
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/MaterialSystem" CreationSuiteSharedMaterialSystem)
add_library(creation_engine_ufbx STATIC third_party/ufbx/ufbx.c)
target_include_directories(creation_engine_ufbx PUBLIC third_party/ufbx)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../shared/NodeEditorUI/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/NodeEditorUI"
                     "${CMAKE_CURRENT_BINARY_DIR}/CreationSuiteSharedNodeEditorUI")
endif()
find_package(Threads REQUIRED)
add_subdirectory(EngineCore)

include(FetchContent)
cmake_policy(PUSH)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(engine_httplib
    URL https://codeload.github.com/yhirose/cpp-httplib/tar.gz/refs/tags/v0.67.0
    URL_HASH SHA256=be711ddaf7a3655d8f23aa5655709250b24d247aedd4b2629989d18b6164e5be
    SOURCE_SUBDIR engine-header-only
)
FetchContent_Declare(creation_engine_enet
    URL https://codeload.github.com/lsalzman/enet/tar.gz/refs/tags/v1.3.18
    URL_HASH SHA256=28603c895f9ed24a846478180ee72c7376b39b4bb1287b73877e5eae7d96b0dd
    SOURCE_SUBDIR engine-source-only
)
FetchContent_MakeAvailable(creation_engine_enet)
add_subdirectory("${creation_engine_enet_SOURCE_DIR}" "${creation_engine_enet_BINARY_DIR}" EXCLUDE_FROM_ALL)
target_include_directories(enet SYSTEM INTERFACE "${creation_engine_enet_SOURCE_DIR}/include")
if(WIN32)
    target_link_libraries(enet PUBLIC ws2_32 winmm)
endif()
FetchContent_MakeAvailable(engine_httplib)
cmake_policy(POP)
# Steam integration plugin support: Steamworks through a run-time loaded steam_api64.dll, configuration, SteamPipe scripts.
add_library(engine_steam STATIC
    Source/Steam/SteamRuntime.cpp
    Source/Steam/SteamConfig.cpp
    Source/Steam/SteamSecrets.cpp
    Source/Steam/SteamBridgeImpl.cpp
    Source/Steam/SteamProject.cpp
)
target_include_directories(engine_steam PUBLIC Source)
target_include_directories(engine_steam SYSTEM PRIVATE "${JUCE_DIR}/modules")
target_compile_features(engine_steam PUBLIC cxx_std_20)
target_compile_definitions(engine_steam PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0
    $<$<CONFIG:Debug>:DEBUG=1> $<$<CONFIG:Debug>:_DEBUG=1>)
target_link_libraries(engine_steam PUBLIC engine_game_data)
if(WIN32)
    target_link_libraries(engine_steam PUBLIC crypt32)
endif()

add_library(engine_developer_api STATIC
    Source/DeveloperApi/DeveloperApi.cpp
    Source/DeveloperApi/GameDataCommands.cpp
    Source/DeveloperApi/SteamCommands.cpp
    Source/DeveloperApi/SceneCommands.cpp
    Source/DeveloperApi/HttpTransport.cpp
    Source/DeveloperApi/PersistenceCommands.cpp
    Source/DeveloperApi/ProjectFileCommands.cpp
    Source/DeveloperApi/RuntimeCommands.cpp
)
target_include_directories(engine_developer_api PUBLIC Source)
target_include_directories(engine_developer_api SYSTEM PRIVATE "${engine_httplib_SOURCE_DIR}" "${JUCE_DIR}/modules")
target_compile_features(engine_developer_api PUBLIC cxx_std_20)
target_compile_definitions(engine_developer_api PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0
    $<$<CONFIG:Debug>:DEBUG=1> $<$<CONFIG:Debug>:_DEBUG=1>)
target_link_libraries(engine_developer_api
    PUBLIC engine_core engine_game_data engine_steam
    PRIVATE engine_sqlite_persistence engine_rocksdb_persistence juce::juce_cryptography Threads::Threads)
if(WIN32)
    target_link_libraries(engine_developer_api PRIVATE ws2_32)
endif()



# Game-defined persistence (schemas, records, queries, transactions) over the native persistence library.
add_library(engine_game_data STATIC
    Source/GameData/GameDataSchema.cpp
    Source/GameData/GameDataStore.cpp
    Source/GameData/GameDataHost.cpp
    Source/GameData/FrustDataBridge.cpp
)
target_include_directories(engine_game_data PUBLIC Source)
target_include_directories(engine_game_data SYSTEM PRIVATE "${JUCE_DIR}/modules")
target_compile_features(engine_game_data PUBLIC cxx_std_20)
target_compile_definitions(engine_game_data PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0
    $<$<CONFIG:Debug>:DEBUG=1> $<$<CONFIG:Debug>:_DEBUG=1>)
target_link_libraries(engine_game_data
    PUBLIC engine_core
    PRIVATE engine_sqlite_persistence engine_rocksdb_persistence juce::juce_cryptography Threads::Threads)

add_executable(CreationEngineReferenceScanSmoke tests/ReferenceScanSmoke.cpp)
target_include_directories(CreationEngineReferenceScanSmoke PRIVATE Source)
add_test(NAME creation_engine_reference_scan_smoke COMMAND CreationEngineReferenceScanSmoke)

add_executable(CreationEngineExportRulesSmoke tests/ExportRulesSmoke.cpp)
target_include_directories(CreationEngineExportRulesSmoke PRIVATE Source)
add_test(NAME creation_engine_export_rules_smoke COMMAND CreationEngineExportRulesSmoke)

add_executable(CreationEnginePersistenceSmoke tests/PersistenceSmoke.cpp)
target_link_libraries(CreationEnginePersistenceSmoke PRIVATE engine_sqlite_persistence engine_rocksdb_persistence juce::juce_cryptography Threads::Threads)
add_test(NAME creation_engine_persistence_smoke COMMAND CreationEnginePersistenceSmoke)
add_test(NAME creation_engine_sqlite_conformance
    COMMAND CreationEnginePersistenceSmoke --sqlite "${CMAKE_CURRENT_BINARY_DIR}/Testing")

add_executable(CreationEngineSQLiteRecovery tests/SQLitePersistenceRecovery.cpp)
target_link_libraries(CreationEngineSQLiteRecovery PRIVATE engine_sqlite_persistence djehuti_sqlite Threads::Threads)
add_test(NAME creation_engine_sqlite_recovery
    COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:CreationEngineSQLiteRecovery>"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/SQLitePersistenceRecovery.cmake")
set_tests_properties(creation_engine_sqlite_conformance creation_engine_sqlite_recovery PROPERTIES TIMEOUT 90)

add_test(NAME creation_engine_rocksdb_conformance
    COMMAND CreationEnginePersistenceSmoke --rocksdb "${CMAKE_CURRENT_BINARY_DIR}/Testing")

add_executable(CreationEngineRocksDBRecovery tests/RocksDBPersistenceRecovery.cpp)
target_link_libraries(CreationEngineRocksDBRecovery PRIVATE engine_rocksdb_persistence engine_sqlite_persistence Threads::Threads)
add_test(NAME creation_engine_rocksdb_recovery
    COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:CreationEngineRocksDBRecovery>"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/RocksDBPersistenceRecovery.cmake")
set_tests_properties(creation_engine_rocksdb_conformance creation_engine_rocksdb_recovery PROPERTIES TIMEOUT 180)

add_executable(CreationEnginePortablePersistenceQuery tests/PortablePersistenceQuery.cpp)
target_link_libraries(CreationEnginePortablePersistenceQuery PRIVATE
    engine_rocksdb_persistence engine_sqlite_persistence Threads::Threads)
add_test(NAME creation_engine_portable_persistence_query
    COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:CreationEnginePortablePersistenceQuery>"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/PortablePersistenceQuery.cmake")
set_tests_properties(creation_engine_portable_persistence_query PROPERTIES TIMEOUT 180)

add_executable(CreationEnginePersistenceBenchmark tests/PersistenceBenchmark.cpp)
target_link_libraries(CreationEnginePersistenceBenchmark PRIVATE
    engine_rocksdb_persistence engine_sqlite_persistence djehuti_sqlite Threads::Threads)
if(WIN32)
    target_link_libraries(CreationEnginePersistenceBenchmark PRIVATE Psapi)
endif()
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/VFS" CreationSuiteSharedVFS)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/AssetSystem" CreationSuiteSharedAssetSystem)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/CharacterSystem" CreationSuiteSharedCharacterSystem)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/Services" CreationSuiteSharedServices)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/UI" CreationSuiteSharedUI)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/FrustPluginRuntime" CreationSuiteSharedFrustPluginRuntime)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../shared/NodeLibraryLoader" CreationSuiteSharedNodeLibraryLoader)
# Djehuti Texture's Image Lab (image graphs and their FRust pixel routines), linked for runtime texture generation
# (docs/RUNTIME_TEXTURES.md): the Engine evaluates Image Graph assets with Texture's own code, never a copy of it.
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../CreationTexture/ImageLab" CreationTextureImageLab EXCLUDE_FROM_ALL)

# --- Shared, juce_core-only libraries -------------------------------------
# Not framework-agnostic like the two above (needs juce::juce_core for
# juce::ZipFile), but still no GUI/rendering dependency, so a future
# server-side asset loader could link this without pulling in anything
# beyond what CreationEngineServer already links.

# --- Client / editor executable ------------------------------------------
# Per spec section 1, the editor and the runtime are the same binary in
# different modes — not a separate desktop app talking to the game over a
# socket.
juce_add_gui_app(CreationEngineEditor
    PRODUCT_NAME "DjehutiEngine"
    COMPANY_NAME "LagDaemon Software"
    COMPANY_COPYRIGHT "Copyright (c) 2026 William W. Westlake, Jr."
    BUNDLE_ID "com.lagdaemon.creationengine"
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/assets/branding/icon.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/assets/branding/icon.png"
)

# Keep the bundled plugins and assets beside the editor executable.
add_custom_command(TARGET CreationEngineEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:CreationEngineEditor>/plugins"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/EngineLifecycle.frust" "$<TARGET_FILE_DIR:CreationEngineEditor>/plugins/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodes.frust" "$<TARGET_FILE_DIR:CreationEngineEditor>/plugins/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodesLibrary.frust" "$<TARGET_FILE_DIR:CreationEngineEditor>/plugins/"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets/EnginePack" "$<TARGET_FILE_DIR:CreationEngineEditor>/EnginePack"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets/models" "$<TARGET_FILE_DIR:CreationEngineEditor>/EnginePack/models"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets/packages" "$<TARGET_FILE_DIR:CreationEngineEditor>/EnginePack/packages"
)

if(WIN32)
    # Prebuilt import libraries can have their DLLs in the sibling bin directory.
    function(creation_engine_stage_package_dlls target library config)
        get_filename_component(library_dir "${library}" DIRECTORY)
        get_filename_component(library_name "${library}" NAME_WE)
        foreach(dll_name IN ITEMS "${library_name}.dll" ${ARGN})
            set(dll "${library_dir}/../bin/${dll_name}")
            if(EXISTS "${dll}")
                set(copy_command "${CMAKE_COMMAND}" -E copy_if_different
                    "${dll}" "$<TARGET_FILE_DIR:${target}>")
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND "$<${config}:${copy_command}>"
                    COMMAND_EXPAND_LISTS
                    VERBATIM)
            endif()
        endforeach()
    endfunction()
    creation_engine_stage_package_dlls(CreationEngineEditor "${CREATION_OPENXR_LOADER_LIBRARY}" 1 jsoncpp.dll)
    creation_engine_stage_package_dlls(CreationEngineEditor "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineEditor "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
    foreach(persistence_target IN ITEMS CreationEnginePersistenceSmoke CreationEngineRocksDBRecovery
                                         CreationEnginePersistenceBenchmark CreationEnginePortablePersistenceQuery)
        creation_engine_stage_package_dlls(${persistence_target} "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
        creation_engine_stage_package_dlls(${persistence_target} "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
    endforeach()
endif()

juce_generate_juce_header(CreationEngineEditor)

add_library(engine_deployment_common STATIC
    Source/Deployment/ExportProfile.cpp
    Source/Deployment/Package.cpp
    Source/Content/ContentLayers.cpp)
target_include_directories(engine_deployment_common PUBLIC Source)
target_compile_definitions(engine_deployment_common PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0
    $<$<BOOL:${CREATION_ENGINE_DEVELOPMENT_RUNTIME}>:CE_DEVELOPMENT_RUNTIME=1>)
target_link_libraries(engine_deployment_common PRIVATE engine_core creation_suite_asset_system ZLIB::ZLIB juce::juce_core juce::juce_cryptography)

# Named material graphs as project assets (docs/MATERIAL_GRAPH_ASSETS.md). No GL: the editor, the Player and the headless
# Server all read, compile and resolve materials through this one library.
add_library(engine_material_assets STATIC Source/Material/MaterialAssets.cpp Source/Material/GpuTexture.cpp Source/Terrain/TerrainAsset.cpp)
target_include_directories(engine_material_assets PUBLIC Source)
target_compile_definitions(engine_material_assets PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(engine_material_assets PUBLIC creation_suite_material_system creation_suite_asset_system node_system ZLIB::ZLIB juce::juce_core)

# Hosting a local dedicated server as a detached process the client configures, launches, monitors and terminates
# (Source/Hosting/LocalServerHost.h). juce_core only: the Editor, the Player and the Server (status writer) all link it.
add_library(engine_local_server_host STATIC Source/Hosting/LocalServerHost.cpp Source/Hosting/LocalServerProcess.cpp)
target_include_directories(engine_local_server_host PUBLIC Source)
target_compile_definitions(engine_local_server_host PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(engine_local_server_host PUBLIC ZLIB::ZLIB juce::juce_core)

add_executable(CreationEngineLocalServerHostSmoke tests/LocalServerHostSmoke.cpp)
target_link_libraries(CreationEngineLocalServerHostSmoke PRIVATE engine_local_server_host)
add_test(NAME creation_engine_local_server_host COMMAND CreationEngineLocalServerHostSmoke)
set_tests_properties(creation_engine_local_server_host PROPERTIES TIMEOUT 60)

set(creation_engine_game_ui_model
    Source/GameUi/GameUiDefinition.cpp
    Source/GameUi/GameUiLayout.cpp
    Source/GameUi/GameUiRuntime.cpp
)
add_executable(CreationEngineGamePluginsSmoke tests/GamePluginsSmoke.cpp Source/Plugins/GamePlugins.cpp)
target_include_directories(CreationEngineGamePluginsSmoke PRIVATE Source)
target_link_libraries(CreationEngineGamePluginsSmoke PRIVATE juce::juce_core juce::juce_cryptography ZLIB::ZLIB)
add_test(NAME creation_engine_game_plugins COMMAND CreationEngineGamePluginsSmoke)

add_executable(CreationEngineGeometryCodecSmoke tests/GeometryCodecSmoke.cpp Source/Scene/GeneratedGeometry.cpp)
target_include_directories(CreationEngineGeometryCodecSmoke PRIVATE Source EngineCore/include)
target_link_libraries(CreationEngineGeometryCodecSmoke PRIVATE juce::juce_data_structures ZLIB::ZLIB)
add_test(NAME creation_engine_geometry_codec COMMAND CreationEngineGeometryCodecSmoke)

add_executable(CreationEngineEnvironmentSmoke tests/EnvironmentSmoke.cpp Source/Environment/EnvironmentVolumes.cpp)
target_include_directories(CreationEngineEnvironmentSmoke PRIVATE Source)
add_test(NAME creation_engine_environment COMMAND CreationEngineEnvironmentSmoke)

add_executable(CreationEngineInstanceRingSmoke tests/InstanceRingSmoke.cpp)
target_include_directories(CreationEngineInstanceRingSmoke PRIVATE Source)
add_test(NAME creation_engine_instance_ring COMMAND CreationEngineInstanceRingSmoke)

add_executable(CreationEngineRenderDiagnosticsSmoke tests/RenderDiagnosticsSmoke.cpp)
target_include_directories(CreationEngineRenderDiagnosticsSmoke PRIVATE Source)
target_compile_definitions(CreationEngineRenderDiagnosticsSmoke PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0 JUCE_WEB_BROWSER=0)
target_link_libraries(CreationEngineRenderDiagnosticsSmoke PRIVATE juce::juce_core juce::juce_opengl ZLIB::ZLIB)
add_test(NAME creation_engine_render_diagnostics_enabled COMMAND CreationEngineRenderDiagnosticsSmoke enabled)
set_tests_properties(creation_engine_render_diagnostics_enabled PROPERTIES ENVIRONMENT "DJEHUTI_RENDER_DIAG=${CMAKE_CURRENT_BINARY_DIR}/render_diag_test")
add_test(NAME creation_engine_render_diagnostics_disabled COMMAND CreationEngineRenderDiagnosticsSmoke disabled)

add_executable(CreationEngineRuntimeAudioSmoke tests/RuntimeAudioSmoke.cpp Source/Audio/RuntimeMixer.cpp Source/Audio/AcousticGeometry.cpp)
target_include_directories(CreationEngineRuntimeAudioSmoke PRIVATE Source)
target_link_libraries(CreationEngineRuntimeAudioSmoke PRIVATE juce::juce_audio_basics juce::juce_audio_formats ZLIB::ZLIB)
add_test(NAME creation_engine_runtime_audio COMMAND CreationEngineRuntimeAudioSmoke)

add_executable(CreationEngineSequenceSmoke tests/SequenceSmoke.cpp Source/Cinematics/Sequence.cpp)
target_include_directories(CreationEngineSequenceSmoke PRIVATE Source)
target_link_libraries(CreationEngineSequenceSmoke PRIVATE juce::juce_core ZLIB::ZLIB)
add_test(NAME creation_engine_sequence COMMAND CreationEngineSequenceSmoke)

add_executable(CreationEngineGameUiSmoke tests/GameUiSmoke.cpp ${creation_engine_game_ui_model})
target_include_directories(CreationEngineGameUiSmoke PRIVATE Source)
target_link_libraries(CreationEngineGameUiSmoke PRIVATE juce::juce_core ZLIB::ZLIB)
add_test(NAME creation_engine_game_ui_smoke COMMAND CreationEngineGameUiSmoke)
add_executable(CreationEngineContentLayersSmoke tests/ContentLayersSmoke.cpp Source/Gameplay/GameplayProtocol.cpp)
target_include_directories(CreationEngineContentLayersSmoke PRIVATE Source)
target_compile_definitions(CreationEngineContentLayersSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineContentLayersSmoke PRIVATE engine_deployment_common engine_core creation_suite_asset_system
    juce::juce_core juce::juce_cryptography ZLIB::ZLIB)
add_test(NAME creation_engine_content_layers COMMAND CreationEngineContentLayersSmoke)
add_executable(CreationEngineIntegritySmoke tests/IntegritySmoke.cpp Source/Gameplay/Integrity.cpp)
target_include_directories(CreationEngineIntegritySmoke PRIVATE Source)
target_compile_definitions(CreationEngineIntegritySmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineIntegritySmoke PRIVATE juce::juce_core ZLIB::ZLIB)
add_test(NAME creation_engine_integrity COMMAND CreationEngineIntegritySmoke)
add_executable(CreationEngineVrGameplaySmoke tests/VrGameplaySmoke.cpp)
target_link_libraries(CreationEngineVrGameplaySmoke PRIVATE engine_core)
add_test(NAME creation_engine_vr_gameplay_smoke COMMAND CreationEngineVrGameplaySmoke)

target_sources(CreationEngineEditor PRIVATE
    ${creation_engine_game_ui_model}
    Source/GameUi/GameUiDesktop.cpp
    Source/GameUi/GameUiPlaneRenderer.cpp
    Source/GameUi/GameUiSession.cpp
    Source/GameUi/Localization.h
    Source/GameUi/Localization.cpp
    Source/VR/GameplayVr.cpp
    Source/VR/SystemMenu.cpp
    Source/GameUi/GameUiDemo.cpp
    Source/GameUi/GameUiDesigner.cpp
    Source/Main.cpp
    Source/Deployment/Exporter.cpp
    Source/Deployment/ExportCommands.cpp
    Source/Deployment/ExportDialog.cpp
    Source/MainComponent.h
    Source/MainComponent.cpp
    Source/MainComponentSceneAuthoring.cpp
    Source/Project/EngineGameDocument.h
    Source/Project/EngineGameDocument.cpp
    Source/Project/StarterGameTemplates.h
    Source/Views/NewGameDialog.h
    Source/Views/NewGameDialog.cpp
    Source/Views/OpenDocumentDialog.h
    Source/Views/OpenDocumentDialog.cpp
    Source/Views/EditorAvatarPanel.h
    Source/Views/EditorAvatarPanel.cpp
    Source/Assets/EngineAssetPack.h
    Source/Assets/EngineAssetPack.cpp
    Source/Assets/AssetPackStore.h
    Source/Assets/AssetPackStore.cpp
    Source/Assets/ProjectContentAssetStore.h
    Source/Assets/ProjectContentAssetStore.cpp
    Source/Assets/TextureDerivatives.h
    Source/Assets/TextureDerivatives.cpp
    Source/Assets/AssetReport.h
    Source/Assets/AssetReport.cpp
    Source/Frust/PodCatalog.h
    Source/Frust/PodCatalog.cpp
    Source/Frust/PodCompiler.cpp
    Source/Frust/EngineFrustHost.h
    Source/Frust/EngineFrustHost.cpp
    Source/Items/ItemSystem.cpp
    Source/Economy/TokenLedger.cpp
    Source/Items/Equipment.cpp
    Source/Scene/ParticleControl.cpp
    Source/Input/InputBindingTypes.h
    Source/Input/InputBindingDocumentStore.h
    Source/Input/InputBindingDocumentStore.cpp
    Source/Input/InputActionSystem.h
    Source/Input/InputActionSystem.cpp
    Source/Input/XInputControllerBackend.h
    Source/Input/XInputControllerBackend.cpp
    Source/Input/RawMouseInput.h
    Source/Input/RawMouseInput.cpp
    Source/Interaction/EditorInteraction.h
    Source/Interaction/EditorInteraction.cpp
    Source/Interaction/SceneHistory.h
    Source/Interaction/SceneHistory.cpp
    Source/Interaction/GraphHistory.h
    Source/Interaction/GraphHistory.cpp
    Source/Branding.h
    Source/Branding.cpp
    Source/Render/ViewportComponent.h
    Source/Render/ViewportComponent.cpp
    Source/Render/RuntimeTextureGenerator.h
    Source/Render/RuntimeTextureGenerator.cpp
    Source/Render/GL/Buffer.h
    Source/Render/GL/Buffer.cpp
    Source/Render/GL/Retirement.cpp
    Source/Render/GL/InstanceRing.cpp
    Source/Render/GL/VertexArray.h
    Source/Render/GL/VertexArray.cpp
    Source/Render/GL/Texture2D.h
    Source/Render/GL/Texture2D.cpp
    Source/Render/TextureStreamer.h
    Source/Render/TextureStreamer.cpp
    Source/Render/GL/Texture2DArray.cpp
    Source/Render/Scene/Camera.h
    Source/Render/Scene/Camera.cpp
    Source/Render/ShadowRenderer.h
    Source/Render/ShadowRenderer.cpp
    Source/Render/PostProcessor.h
    Source/Render/PostProcessor.cpp
    Source/Render/Particles/ParticleSystem.h
    Source/Render/Particles/ParticleSystem.cpp
    Source/Render/Vegetation.h
    Source/Render/Vegetation.cpp
    Source/Render/Particles/ParticleCollision.h
    Source/Render/Particles/ParticleCollision.cpp
    Source/Render/Decals/DecalRenderer.h
    Source/Render/Decals/DecalRenderer.cpp
    Source/Render/Scene/FreeCamera.h
    Source/Render/Scene/FreeCamera.cpp
    Source/Render/Scene/GridRenderer.h
    Source/Render/Scene/GridRenderer.cpp
    Source/Render/Scene/Vertex.h
    Source/Render/Scene/Mesh.h
    Source/Render/Scene/Mesh.cpp
    Source/Render/Scene/Material.h
    Source/Render/Scene/Material.cpp
    Source/Render/Scene/Animation.h
    Source/Render/Scene/ProceduralMesh.h
    Source/Render/Scene/ProceduralMesh.cpp
    Source/Render/Shaders/ShaderComposer.h
    Source/Render/Shaders/ShaderComposer.cpp
    Source/Render/Import/GltfLoader.h
    Source/Render/Import/GltfLoader.cpp
    Source/Render/Import/FbxLoader.h
    Source/Render/Import/FbxLoader.cpp
    Source/Render/Import/ObjLoader.h
    Source/Render/Import/ObjLoader.cpp
    Source/Import/DjehutiImportWatcher.h
    Source/Import/DjehutiImportWatcher.cpp
    Source/Physics/PhysicsComponents.h
    Source/Physics/PhysicsWorld.h
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
    Source/Render/Scene/Light.h
    Source/Views/LightPanel.h
    Source/Views/LightPanel.cpp
    Source/Views/TransportLookAndFeel.h
    Source/Views/TransportLookAndFeel.cpp
    Source/Views/TransportBar.h
    Source/Views/TransportBar.cpp
    Source/Views/PodEditorPanel.h
    Source/Views/PodEditorPanel.cpp
    Source/Views/PodInfoPanel.h
    Source/Views/PodInfoPanel.cpp
    Source/Views/ObjectDefinitionEditorPanel.h
    Source/Views/ObjectDefinitionEditorPanel.cpp
    Source/Views/TransformFieldEditor.h
    Source/Views/TransformFieldEditor.cpp
    Source/Views/LogPanel.h
    Source/Views/LogPanel.cpp
    Source/Diagnostics/EngineLog.h
    Source/Diagnostics/EngineLog.cpp
    Source/Diagnostics/JuceLoggerBridge.h
    Source/Diagnostics/JuceLoggerBridge.cpp
    Source/Diagnostics/ThreadStackSampler.cpp
    Source/Diagnostics/StartupStatus.h
    Source/Diagnostics/EngineLogVfsWriter.h
    Source/Diagnostics/EngineLogVfsWriter.cpp
    Source/Diagnostics/Profiler.h
    Source/Diagnostics/Profiler.cpp
    Source/Navigation/NavigationMesh.cpp
    Source/Views/ProfilerPanel.h
    Source/Views/ProfilerPanel.cpp
    Source/Views/BehaviorAttachmentPanel.h
    Source/Views/BehaviorAttachmentPanel.cpp
    Source/Views/InputBindingsPanel.h
    Source/Views/InputBindingsPanel.cpp
    Source/Views/DatabasePanel.cpp
    Source/Views/SteamPanel.cpp
    Source/Views/ContentLayersPanel.h
    Source/Views/ContentLayersPanel.cpp
    Source/Steam/EditorSteamService.cpp
    Source/Runtime/GameClientWindow.h
    Source/Runtime/GameClientWindow.cpp
    Source/Runtime/CameraDirector.h
    Source/Runtime/CameraDirector.cpp
    Source/Runtime/LoadingScreen.cpp
    Source/Runtime/PuppetRuntime.h
    Source/Runtime/PossessionService.h
    Source/Runtime/PossessionService.cpp
    Source/Runtime/RuntimeWorldRunner.h
    Source/Runtime/RuntimeWorldRunner.cpp
    Source/Runtime/ScriptPrecompile.cpp
    Source/Runtime/RuntimeDeveloperInspection.cpp
    Source/Character/CharacterDefinition.h
    Source/Character/CharacterDefinition.cpp
    Source/Character/PossessedCharacter.h
    Source/Character/PossessedCharacter.cpp
    Source/Character/HumanoidLocomotionClips.h
    Source/Character/HumanoidLocomotionClips.cpp
    Source/Character/CharacterClips.h
    Source/Character/CharacterClips.cpp
    Source/Character/CharacterSpawn.h
    Source/Character/CharacterSpawn.cpp
    Source/Character/HumanMorphSkeleton.h
    Source/Character/HumanMorphSkeleton.cpp
    Source/Character/MorphCatalogue.h
    Source/Character/MorphCatalogue.cpp
    Source/Character/MorphCatalogueIo.h
    Source/Character/MorphCatalogueIo.cpp
    Source/Character/MorphCatalogueBody.h
    Source/Character/MorphCatalogueBody.cpp
    Source/Character/ClothingFit.h
    Source/Character/ClothingFit.cpp
    Source/Character/ProxyGarment.h
    Source/Character/ProxyGarment.cpp
    Source/Character/BodySockets.h
    Source/Character/BodySockets.cpp
    Source/Character/Garments.h
    Source/Character/Garments.cpp
    Source/Character/EquipmentClient.h
    Source/Character/EquipmentClient.cpp
    Source/Character/InventoryView.cpp
    Source/Character/InventoryView.h
    Source/Animation/AnimationRetarget.h
    Source/Animation/AnimationRetarget.cpp
    Source/Views/PlaceholderPanel.h
    Source/Views/PlaceholderPanel.cpp
    Source/Views/TransformPanel.h
    Source/Views/TransformPanel.cpp
    Source/Views/MaterialsPanel.h
    Source/Views/MaterialsPanel.cpp
    Source/Views/PhysicsPropertiesPanel.h
    Source/Views/PhysicsPropertiesPanel.cpp
    Source/Views/PropertiesPanel.h
    Source/Views/PropertiesPanel.cpp
    Source/Views/MaterialGraphPanel.h
    Source/Views/MaterialGraphPanel.cpp
    Source/Views/TerrainPanel.cpp
    Source/Terrain/TerrainEditor.cpp
    Source/Terrain/TerrainBake.cpp
    Source/Terrain/TerrainDemo.cpp
    Source/Deployment/TerrainDemoGame.cpp
    Source/Terrain/TerrainVerification.cpp
    Source/Views/ImportPanel.h
    Source/Views/ImportPanel.cpp
    Source/Views/ContentBrowserPanel.h
    Source/Views/ContentBrowserPanel.cpp
    Source/Views/SceneBuiltinsPanel.h
    Source/Views/SceneBuiltinsPanel.cpp
    Source/Views/SceneGraphPanel.h
    Source/Views/SceneGraphPanel.cpp
    Source/Scene/Components.h
    Source/Scene/EngineSceneSerializer.h
    Source/Scene/EngineSceneSerializer.cpp
    Source/Scene/SceneAuthoring.h
    Source/Scene/SceneAuthoring.cpp
    Source/Scene/GeneratedGeometry.cpp
    Source/Scene/FieldGeometry.cpp
    Source/Scene/ObjectDefinitions.h
    Source/Scene/SurfaceMaterial.h
    Source/Scene/ObjectDefinitions.cpp
    Source/Scene/ObjectDefinitionNaming.h
    Source/Scene/ObjectDefinitionNaming.cpp
    Source/Scene/AssetCatalog.h
    Source/Scene/AssetCatalog.cpp
    Source/Scene/AssetPlacement.h
    Source/Scene/AssetPlacement.cpp
    Source/Scene/AnimationSampler.h
    Source/Scene/AnimationSampler.cpp
    Source/Animation/AnimationRig.h
    Source/Animation/AnimationRig.cpp
    Source/Animation/ProceduralLocomotion.h
    Source/Animation/ProceduralLocomotion.cpp
    Source/Scene/AnimatorControl.h
    Source/Scene/AnimatorControl.cpp
    Source/Scene/AnimationSlicer.h
    Source/Scene/AnimationSlicer.cpp
    Source/Import/AssetImporter.h
    Source/Import/ImporterRegistry.h
    Source/Import/ImporterRegistry.cpp
    Source/Import/Importers/GltfAssetImporter.h
    Source/Import/Importers/GltfAssetImporter.cpp
    Source/Import/Importers/FbxAssetImporter.h
    Source/Import/Importers/FbxAssetImporter.cpp
    Source/Import/Importers/ObjAssetImporter.h
    Source/Import/Importers/ObjAssetImporter.cpp
    Source/Import/Importers/AudioAssetImporter.h
    Source/Import/Importers/AudioAssetImporter.cpp
    Source/Import/Importers/TextureAssetImporter.h
    Source/Import/Importers/TextureAssetImporter.cpp
    Source/Audio/AudioCatalog.h
    Source/Audio/AudioCatalog.cpp
    Source/Audio/AudioPreviewPlayer.h
    Source/Audio/AudioPreviewPlayer.cpp
    Source/Audio/RuntimeMixer.h
    Source/Audio/RuntimeMixer.cpp
    Source/Audio/AcousticGeometry.h
    Source/Audio/AcousticGeometry.cpp
    Source/Audio/RuntimeAudioOutput.h
    Source/Audio/RuntimeAudioOutput.cpp
    Source/Cinematics/Sequence.h
    Source/Cinematics/Sequence.cpp
    Source/VR/OpenXRProvider.h
    Source/VR/OpenXRProvider.cpp
)

target_include_directories(CreationEngineEditor PRIVATE
    Source
    third_party
    "${CMAKE_CURRENT_SOURCE_DIR}/../../shared/JuceDocking"
)

if (CREATION_ENGINE_HAS_OPENXR)
    target_include_directories(CreationEngineEditor PRIVATE ${CREATION_OPENXR_INCLUDE_DIR})
    target_link_libraries(CreationEngineEditor PRIVATE ${CREATION_OPENXR_LOADER_LIBRARY})
endif()

target_compile_definitions(CreationEngineEditor PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_OPENGL3=1
    # ixwebsocket's own zlib (permessage-deflate) would otherwise collide
    # with JUCE's bundled zlib symbols at link time -- same real conflict
    # services/VfsService's own CMakeLists.txt already documents and works
    # around identically.
    JUCE_INCLUDE_ZLIB_CODE=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:CreationEngineEditor,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:CreationEngineEditor,JUCE_VERSION>"
    CE_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders"
    CE_ASSET_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    CE_HAS_OPENXR=${CREATION_ENGINE_HAS_OPENXR}
)

if (CREATION_ENGINE_HAS_OPENXR)
    add_executable(CreationEngineOpenXRRuntimeSmoke
        tests/OpenXRRuntimeSmoke.cpp
        Source/VR/OpenXRProvider.cpp
    )
    target_include_directories(CreationEngineOpenXRRuntimeSmoke PRIVATE
        Source
        EngineCore/include
        ${CREATION_OPENXR_INCLUDE_DIR}
    )
    target_link_libraries(CreationEngineOpenXRRuntimeSmoke PRIVATE ${CREATION_OPENXR_LOADER_LIBRARY} ZLIB::ZLIB juce::juce_core juce::juce_graphics juce::juce_opengl)
    target_compile_definitions(CreationEngineOpenXRRuntimeSmoke PRIVATE CE_HAS_OPENXR=1)
    if (WIN32)
        creation_engine_stage_package_dlls(CreationEngineOpenXRRuntimeSmoke
            "${CREATION_OPENXR_LOADER_LIBRARY}" 1 jsoncpp.dll)
    endif()
    add_test(NAME creation_engine_openxr_runtime_smoke COMMAND CreationEngineOpenXRRuntimeSmoke)
    set_tests_properties(creation_engine_openxr_runtime_smoke PROPERTIES SKIP_RETURN_CODE 77)
    set_tests_properties(creation_engine_openxr_runtime_smoke PROPERTIES TIMEOUT 60)
endif()

target_link_libraries(CreationEngineEditor PRIVATE
    engine_local_server_host
    engine_developer_api
    engine_deployment_common
    engine_material_assets
    juce::juce_cryptography
    Jolt::Jolt
    engine_core
    node_system
    creation_suite_material_system
    creation_suite_asset_system
    creation_suite_services
    creation_suite_ui
    creation_suite_ui_assets
    creation_suite_frust_plugin_runtime
    node_library_loader
    creation_texture_image_lab
    creation_engine_ufbx
    CreationDock
    creation_suite_node_editor_ui
    ixwebsocket::ixwebsocket
    ZLIB::ZLIB
    juce::juce_gui_extra
    juce::juce_opengl
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    # juce_recommended_lto_flags deliberately omitted: the static libraries (asset system, material assets...) each carry their own
    # juce_core.obj and are not LTCG, so an LTCG exe fails the Release link with LNK2005/LNK1169 (seen in the cloud Release build).
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

# A test that runs the Engine's script host: a JUCE console app (the host reaches JUCE headers through the character code) with
# every source the host calls into.
function(creation_engine_script_host_test target main)
    juce_add_console_app(${target} PRODUCT_NAME "${target}")
    juce_generate_juce_header(${target})
    target_sources(${target} PRIVATE
        ${main}
        Source/Animation/AnimationRig.cpp
        Source/Animation/ProceduralLocomotion.cpp
        Source/Scene/AnimationSampler.cpp
        Source/Character/MorphCatalogue.cpp
        Source/Character/MorphCatalogueBody.cpp
        Source/Character/MorphCatalogueIo.cpp
        Source/Character/ProxyGarment.cpp
        Source/Render/GL/Buffer.cpp
        Source/Render/GL/VertexArray.cpp
        Source/Render/Scene/Mesh.cpp
        Source/Character/ClothingFit.cpp
        Source/Render/GL/InstanceRing.cpp
        Source/Render/GL/Retirement.cpp
        Source/Frust/EngineFrustHost.cpp
        Source/Items/ItemSystem.cpp
        Source/Economy/TokenLedger.cpp
        Source/Items/Equipment.cpp
        Source/Diagnostics/Profiler.cpp
        Source/Navigation/NavigationMesh.cpp
        Source/Scene/ParticleControl.cpp
        Source/Input/InputActionSystem.cpp
        Source/Input/InputBindingDocumentStore.cpp
        Source/Assets/AssetPackStore.cpp
        Source/Physics/PhysicsWorld.cpp
        Source/Water/Water.cpp
        Source/Scene/AnimatorControl.cpp
    )
    target_include_directories(${target} PRIVATE Source)
    target_link_libraries(${target} PRIVATE
        Jolt::Jolt
        ZLIB::ZLIB
        engine_core
        node_system
        creation_suite_asset_system
        creation_suite_frust_plugin_runtime
        node_library_loader
        juce::juce_core
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_opengl
    )
    if (WIN32)
        creation_engine_stage_package_dlls(${target} "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
        creation_engine_stage_package_dlls(${target} "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
    endif()
endfunction()

creation_engine_script_host_test(CreationEngineFrustPluginSmoke tests/EngineFrustPluginSmoke.cpp)

if(MSVC)
    target_compile_options(CreationEngineEditor PRIVATE /MP1 /FS)
    # Make the desired incremental Debug-link behavior explicit. The editor is
    # large; normal iteration must never force a clean link for a one-file
    # source change.
    target_link_options(CreationEngineEditor PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL>")
endif()
target_compile_definitions(CreationEngineFrustPluginSmoke PRIVATE
    CE_ENGINE_LIFECYCLE_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/EngineLifecycle.frust"
)
add_test(NAME creation_engine_frust_plugin_smoke COMMAND CreationEngineFrustPluginSmoke)

creation_engine_script_host_test(CreationEngineSteamEntitlementSmoke tests/SteamEntitlementSmoke.cpp)

add_test(NAME creation_engine_steam_entitlement_smoke COMMAND CreationEngineSteamEntitlementSmoke "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/steam_entitlement_plugin.frust")

add_executable(CreationEngineMultiPluginRuntimeSmoke
    tests/MultiPluginRuntimeSmoke.cpp
)
target_link_libraries(CreationEngineMultiPluginRuntimeSmoke PRIVATE
    creation_suite_frust_plugin_runtime
)
target_compile_definitions(CreationEngineMultiPluginRuntimeSmoke PRIVATE
    CE_RUNTIME_ALPHA_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/RuntimeAlpha.frust"
    CE_RUNTIME_BETA_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/RuntimeBeta.frust"
)
add_test(NAME creation_engine_multi_plugin_runtime_smoke COMMAND CreationEngineMultiPluginRuntimeSmoke)

# A JUCE console app, so it has the generated JuceHeader.h that the engine sources it compiles include.
creation_engine_script_host_test(CreationEngineObjectBehaviorSmoke tests/EngineObjectBehaviorSmoke.cpp)
target_compile_definitions(CreationEngineObjectBehaviorSmoke PRIVATE
    CE_ENGINE_OBJECT_BEHAVIOR_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/SetCurrentObjectX.frust"
)
add_test(NAME creation_engine_object_behavior_smoke COMMAND CreationEngineObjectBehaviorSmoke)

add_executable(CreationEngineInputActionSystemSmoke
    tests/InputActionSystemSmoke.cpp
    Source/Input/InputActionSystem.cpp
    Source/Input/InputBindingDocumentStore.cpp
    Source/Assets/AssetPackStore.cpp
)
target_include_directories(CreationEngineInputActionSystemSmoke PRIVATE Source)
target_link_libraries(CreationEngineInputActionSystemSmoke PRIVATE
    engine_core
    node_system
    creation_suite_asset_system
    creation_suite_services
    juce::juce_core
    juce::juce_gui_basics
)
add_test(NAME creation_engine_input_action_system_smoke COMMAND CreationEngineInputActionSystemSmoke)

add_executable(CreationEngineObjectDefinitionSmoke
    tests/ObjectDefinitionSmoke.cpp
    Source/Scene/ObjectDefinitions.cpp
)
target_include_directories(CreationEngineObjectDefinitionSmoke PRIVATE Source)
target_link_libraries(CreationEngineObjectDefinitionSmoke PRIVATE
    engine_core
    Jolt::Jolt
    ZLIB::ZLIB
    creation_suite_asset_system
    juce::juce_core
    juce::juce_graphics
    juce::juce_opengl
)
add_test(NAME creation_engine_object_definition_smoke COMMAND CreationEngineObjectDefinitionSmoke)

add_executable(CreationEngineAnimationRigSmoke
    tests/AnimationRigSmoke.cpp
    Source/Animation/AnimationRig.cpp
    Source/Scene/AnimationSampler.cpp
    Source/Animation/ProceduralLocomotion.cpp
)
target_include_directories(CreationEngineAnimationRigSmoke PRIVATE Source)
target_link_libraries(CreationEngineAnimationRigSmoke PRIVATE
    engine_core
    creation_suite_asset_system
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_graphics
    juce::juce_opengl
)
add_test(NAME creation_engine_animation_rig_smoke COMMAND CreationEngineAnimationRigSmoke)

add_executable(CreationEngineHumanMorphSkeletonSmoke
    tests/HumanMorphSkeletonSmoke.cpp
    Source/Character/HumanMorphSkeleton.cpp
    Source/Animation/AnimationRig.cpp
    Source/Scene/AnimationSampler.cpp
    Source/Animation/ProceduralLocomotion.cpp
)
target_include_directories(CreationEngineHumanMorphSkeletonSmoke PRIVATE Source)
target_link_libraries(CreationEngineHumanMorphSkeletonSmoke PRIVATE
    engine_core
    creation_suite_asset_system
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_graphics
    juce::juce_opengl
)
add_test(NAME creation_engine_human_morph_skeleton_smoke COMMAND CreationEngineHumanMorphSkeletonSmoke)

add_executable(CreationEngineTrackingProtocolSmoke
    tests/TrackingProtocolSmoke.cpp
    Source/Gameplay/VrProtocol.cpp
    Source/Gameplay/GameplayProtocol.cpp
)
target_include_directories(CreationEngineTrackingProtocolSmoke PRIVATE Source)
target_link_libraries(CreationEngineTrackingProtocolSmoke PRIVATE
    engine_core
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_cryptography
)
add_test(NAME creation_engine_tracking_protocol_smoke COMMAND CreationEngineTrackingProtocolSmoke)

add_executable(CreationEngineMorphCatalogueSmoke
    tests/MorphCatalogueSmoke.cpp
    Source/Character/MorphCatalogue.cpp
    Source/Character/MorphCatalogueIo.cpp
    Source/Character/ProxyGarment.cpp
    Source/Character/ClothingFit.cpp
)
target_include_directories(CreationEngineMorphCatalogueSmoke PRIVATE Source)
target_compile_definitions(CreationEngineMorphCatalogueSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineMorphCatalogueSmoke PRIVATE ZLIB::ZLIB juce::juce_core juce::juce_recommended_config_flags)
add_test(NAME creation_engine_morph_catalogue_smoke COMMAND CreationEngineMorphCatalogueSmoke)
add_executable(CreationEngineBodyArmsSmoke
    tests/BodyArmsSmoke.cpp
    Source/Animation/AnimationRig.cpp
    Source/Scene/AnimationSampler.cpp
    Source/Animation/ProceduralLocomotion.cpp
)
target_include_directories(CreationEngineBodyArmsSmoke PRIVATE Source)
target_link_libraries(CreationEngineBodyArmsSmoke PRIVATE
    engine_core
    creation_suite_asset_system
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_graphics
    juce::juce_opengl
)
add_test(NAME creation_engine_body_arms_smoke COMMAND CreationEngineBodyArmsSmoke)

add_executable(CreationEngineItemSystemSmoke
    tests/ItemSystemSmoke.cpp
    Source/Items/ItemSystem.cpp
    Source/Economy/TokenLedger.cpp
    Source/Items/Equipment.cpp
)
target_include_directories(CreationEngineItemSystemSmoke PRIVATE Source)
target_compile_definitions(CreationEngineItemSystemSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineItemSystemSmoke PRIVATE ZLIB::ZLIB juce::juce_core juce::juce_recommended_config_flags)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineItemSystemSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineItemSystemSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_item_system_smoke COMMAND CreationEngineItemSystemSmoke)

add_executable(CreationEngineVegetationSmoke
    tests/VegetationSmoke.cpp
    Source/Gameplay/VegetationWorld.cpp
    Source/Render/Vegetation.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEngineVegetationSmoke PRIVATE Source)
target_compile_definitions(CreationEngineVegetationSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineVegetationSmoke PRIVATE Jolt::Jolt engine_core ZLIB::ZLIB juce::juce_core juce::juce_recommended_config_flags)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineVegetationSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineVegetationSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_vegetation_smoke COMMAND CreationEngineVegetationSmoke)
add_executable(CreationEngineTokenLedgerSmoke
    tests/TokenLedgerSmoke.cpp
    Source/Economy/TokenLedger.cpp
)
target_include_directories(CreationEngineTokenLedgerSmoke PRIVATE Source)
target_compile_definitions(CreationEngineTokenLedgerSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineTokenLedgerSmoke PRIVATE ZLIB::ZLIB juce::juce_core juce::juce_recommended_config_flags)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineTokenLedgerSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineTokenLedgerSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_token_ledger_smoke COMMAND CreationEngineTokenLedgerSmoke)

add_executable(CreationEngineEquipmentSmoke
    tests/EquipmentSmoke.cpp
    Source/Items/ItemSystem.cpp
    Source/Economy/TokenLedger.cpp
    Source/Items/Equipment.cpp
    Source/Character/Garments.cpp
)
target_include_directories(CreationEngineEquipmentSmoke PRIVATE Source)
target_compile_definitions(CreationEngineEquipmentSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineEquipmentSmoke PRIVATE ZLIB::ZLIB juce::juce_core juce::juce_recommended_config_flags)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineEquipmentSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineEquipmentSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_equipment_smoke COMMAND CreationEngineEquipmentSmoke)

add_executable(CreationEngineFrustGraphSmoke
    tests/FrustGraphSmoke.cpp
)
target_link_libraries(CreationEngineFrustGraphSmoke PRIVATE
    node_system
)
add_test(NAME creation_engine_frust_graph_smoke COMMAND CreationEngineFrustGraphSmoke)

add_executable(CreationEngineNodeLibraryLoaderSmoke
    tests/EngineNodeLibraryLoaderSmoke.cpp
)
target_include_directories(CreationEngineNodeLibraryLoaderSmoke PRIVATE Source)
target_link_libraries(CreationEngineNodeLibraryLoaderSmoke PRIVATE
    node_system
    creation_suite_frust_plugin_runtime
    node_library_loader
    juce::juce_core
)
add_test(NAME creation_engine_node_library_loader_smoke COMMAND CreationEngineNodeLibraryLoaderSmoke)

add_executable(CreationEngineFrustCodegenSmoke
    tests/FrustCodegenSmoke.cpp
)
target_link_libraries(CreationEngineFrustCodegenSmoke PRIVATE node_system)
target_link_libraries(CreationEngineFrustCodegenSmoke PRIVATE creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineFrustCodegenSmoke PRIVATE
    CE_CORE_NODE_LIBRARY="${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodesLibrary.frust"
)
add_test(NAME creation_engine_frust_codegen_smoke COMMAND CreationEngineFrustCodegenSmoke)

# Phase 5 of the Jolt vendoring plan -- proves RegisterCorePhysicsNodes'
# Domain::Core physics nodes actually compile through frust_codegen and run,
# not just that the registration code compiles.
add_executable(CreationEnginePhysicsNodeCodegenSmoke
    tests/PhysicsNodeCodegenSmoke.cpp
)
target_link_libraries(CreationEnginePhysicsNodeCodegenSmoke PRIVATE node_system)
target_link_libraries(CreationEnginePhysicsNodeCodegenSmoke PRIVATE creation_suite_frust_plugin_runtime)
add_test(NAME creation_engine_physics_node_codegen_smoke COMMAND CreationEnginePhysicsNodeCodegenSmoke)

add_executable(CreationEngineFrustGenericNodeReflectionSmoke
    tests/FrustGenericNodeReflectionSmoke.cpp
)
target_link_libraries(CreationEngineFrustGenericNodeReflectionSmoke PRIVATE creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineFrustGenericNodeReflectionSmoke PRIVATE
    CE_GENERIC_NODE_REFLECTION_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/GenericNodeReflection.frust"
)
add_test(NAME creation_engine_frust_generic_node_reflection_smoke COMMAND CreationEngineFrustGenericNodeReflectionSmoke)

add_executable(CreationEngineGenericNodeCodegenSmoke
    tests/GenericNodeCodegenSmoke.cpp
)
target_link_libraries(CreationEngineGenericNodeCodegenSmoke PRIVATE node_system)
target_link_libraries(CreationEngineGenericNodeCodegenSmoke PRIVATE creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineGenericNodeCodegenSmoke PRIVATE
    CE_CORE_NODE_LIBRARY="${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodesLibrary.frust"
)
add_test(NAME creation_engine_generic_node_codegen_smoke COMMAND CreationEngineGenericNodeCodegenSmoke)

add_executable(CreationEngineF64FfiCheckSmoke
    tests/F64FfiCheckSmoke.cpp
)
target_link_libraries(CreationEngineF64FfiCheckSmoke PRIVATE creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineF64FfiCheckSmoke PRIVATE
    CE_F64_FFI_CHECK_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/F64FfiCheck.frust"
)
add_test(NAME creation_engine_f64_ffi_check_smoke COMMAND CreationEngineF64FfiCheckSmoke)

add_executable(CreationEngineHostBuffersSmoke tests/HostBuffersSmoke.cpp)
target_link_libraries(CreationEngineHostBuffersSmoke PRIVATE creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineHostBuffersSmoke PRIVATE
    CE_HOST_BUFFERS_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/HostBuffers.frust"
)
add_test(NAME creation_engine_host_buffers_smoke COMMAND CreationEngineHostBuffersSmoke)

add_executable(CreationEngineCollectionOwnershipSmoke tests/CollectionOwnershipSmoke.cpp)
target_link_libraries(CreationEngineCollectionOwnershipSmoke PRIVATE creation_suite_frust_plugin_runtime ZLIB::ZLIB)
target_compile_definitions(CreationEngineCollectionOwnershipSmoke PRIVATE
    CE_COLLECTION_OWNERSHIP_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/CollectionOwnership.frust"
    CE_COLLECTION_OWNERSHIP_NEGATIVE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/ownership"
)
add_test(NAME creation_engine_collection_ownership_smoke COMMAND CreationEngineCollectionOwnershipSmoke)

add_executable(CreationEngineJobSchedulerSmoke tests/JobSchedulerSmoke.cpp)
target_link_libraries(CreationEngineJobSchedulerSmoke PRIVATE engine_core)
add_test(NAME creation_engine_job_scheduler_smoke COMMAND CreationEngineJobSchedulerSmoke)

add_executable(CreationEngineLargeWorldSmoke tests/LargeWorldSmoke.cpp)
target_link_libraries(CreationEngineLargeWorldSmoke PRIVATE engine_core)
add_test(NAME creation_engine_large_world_smoke COMMAND CreationEngineLargeWorldSmoke)

add_executable(CreationEngineDeterministicMathSmoke tests/DeterministicMathSmoke.cpp)
target_link_libraries(CreationEngineDeterministicMathSmoke PRIVATE engine_core creation_suite_frust_plugin_runtime)
target_compile_definitions(CreationEngineDeterministicMathSmoke PRIVATE
    CE_DETERMINISTIC_MATH_PLUGIN="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/DeterministicMath.frust")
add_test(NAME creation_engine_deterministic_math_smoke COMMAND CreationEngineDeterministicMathSmoke)

add_executable(CreationEngineWorldDefAndJitSmoke
    tests/WorldDefAndJitSmoke.cpp
    Source/Gameplay/GameplayProtocol.cpp
)
target_include_directories(CreationEngineWorldDefAndJitSmoke PRIVATE Source)
target_link_libraries(CreationEngineWorldDefAndJitSmoke PRIVATE
    engine_core
    creation_suite_frust_plugin_runtime
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_cryptography
)
add_test(NAME creation_engine_worlddef_and_jit_smoke COMMAND CreationEngineWorldDefAndJitSmoke)

juce_add_console_app(CreationEngineVolumetricIntegrationSmoke
    PRODUCT_NAME "CreationEngineVolumetricIntegrationSmoke"
)
target_sources(CreationEngineVolumetricIntegrationSmoke PRIVATE
    tests/VolumetricIntegrationSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
    Source/Water/WaterScene.cpp
    Source/Environment/EnvironmentVolumes.cpp
    Source/Scene/GeneratedGeometry.cpp
    Source/Scene/FieldGeometry.cpp
    Source/Scene/EngineSceneSerializer.cpp
    Source/Plugins/GamePlugins.cpp
)
juce_generate_juce_header(CreationEngineVolumetricIntegrationSmoke)
target_compile_definitions(CreationEngineVolumetricIntegrationSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_include_directories(CreationEngineVolumetricIntegrationSmoke PRIVATE Source)
target_link_libraries(CreationEngineVolumetricIntegrationSmoke PRIVATE
    engine_core
    engine_material_assets
    creation_suite_frust_plugin_runtime
    Jolt::Jolt
    ZLIB::ZLIB
    juce::juce_core
    juce::juce_data_structures
    juce::juce_graphics
    juce::juce_cryptography
)
add_test(NAME creation_engine_volumetric_integration_smoke COMMAND CreationEngineVolumetricIntegrationSmoke)

add_executable(CreationEngineScalarFieldMesherSmoke tests/ScalarFieldMesherSmoke.cpp)
target_link_libraries(CreationEngineScalarFieldMesherSmoke PRIVATE engine_core)
add_test(NAME creation_engine_scalar_field_mesher_smoke COMMAND CreationEngineScalarFieldMesherSmoke)

add_executable(CreationEngineTerrainLodSmoke tests/TerrainLodSmoke.cpp)
target_link_libraries(CreationEngineTerrainLodSmoke PRIVATE engine_core)
add_test(NAME creation_engine_terrain_lod_smoke COMMAND CreationEngineTerrainLodSmoke)

add_executable(CreationEngineMaterialAssetsSmoke tests/MaterialAssetsSmoke.cpp)
target_compile_definitions(CreationEngineMaterialAssetsSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineMaterialAssetsSmoke PRIVATE engine_material_assets)
add_test(NAME creation_engine_material_assets_smoke COMMAND CreationEngineMaterialAssetsSmoke)

add_executable(CreationEngineGpuTextureSmoke tests/GpuTextureSmoke.cpp)
target_compile_definitions(CreationEngineGpuTextureSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineGpuTextureSmoke PRIVATE engine_material_assets)
add_test(NAME creation_engine_gpu_texture_smoke COMMAND CreationEngineGpuTextureSmoke)

add_executable(CreationEngineInstancingSmoke tests/InstancingSmoke.cpp)
target_link_libraries(CreationEngineInstancingSmoke PRIVATE engine_core)
add_test(NAME creation_engine_instancing_smoke COMMAND CreationEngineInstancingSmoke)

add_executable(CreationEngineTerrainVolumeSmoke tests/TerrainVolumeSmoke.cpp)
target_link_libraries(CreationEngineTerrainVolumeSmoke PRIVATE engine_core)
add_test(NAME creation_engine_terrain_volume_smoke COMMAND CreationEngineTerrainVolumeSmoke)

# Phase 1 of the Jolt vendoring plan -- prove Jolt links and runs at all,
# isolated from any engine wrapper code. See Jolt_DIR
# above.
add_executable(CreationEnginePhysicsZoneIsolationSpike tests/PhysicsZoneIsolationSpike.cpp)
target_link_libraries(CreationEnginePhysicsZoneIsolationSpike PRIVATE Jolt::Jolt)
add_test(NAME creation_engine_physics_zone_isolation COMMAND CreationEnginePhysicsZoneIsolationSpike)

add_executable(CreationEnginePhysicsJoltLinkSmoke
    tests/PhysicsJoltLinkSmoke.cpp
)
target_link_libraries(CreationEnginePhysicsJoltLinkSmoke PRIVATE Jolt::Jolt)
add_test(NAME creation_engine_physics_jolt_link_smoke COMMAND CreationEnginePhysicsJoltLinkSmoke)

# Phase 5 of the Jolt vendoring plan -- the real end-to-end proof: a
# dynamic sphere configured purely via RigidBodyComponent/ColliderComponent
# (the same components a Schematic config node sets) falls, collides with
# a static ground body, fires a collision event, and settles at the
# expected height.
add_executable(CreationEnginePhysicsWorldSmoke
    tests/PhysicsWorldSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEnginePhysicsWorldSmoke PRIVATE Source)
target_link_libraries(CreationEnginePhysicsWorldSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_physics_world_smoke COMMAND CreationEnginePhysicsWorldSmoke)

# Order 005, Phase 1 -- overlap queries, containment, attachment and joints.
add_executable(CreationEnginePhysicsInteractionSmoke
    tests/PhysicsInteractionSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEnginePhysicsInteractionSmoke PRIVATE Source)
target_link_libraries(CreationEnginePhysicsInteractionSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_physics_interaction_smoke COMMAND CreationEnginePhysicsInteractionSmoke)

# Possessable Designer Character plan, Phase 5 -- proves CharacterVirtual
# sensor-vs-solid collider behavior (button pass-through with a contact
# event, vs. a normal wall actually blocking movement).
add_executable(CreationEngineCharacterControllerSmoke
    tests/CharacterControllerSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEngineCharacterControllerSmoke PRIVATE Source)
target_link_libraries(CreationEngineCharacterControllerSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_character_controller_smoke COMMAND CreationEngineCharacterControllerSmoke)

add_executable(CreationEngineZonePhysicsSmoke
    tests/ZonePhysicsSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEngineZonePhysicsSmoke PRIVATE Source)
target_link_libraries(CreationEngineZonePhysicsSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_zone_physics_smoke COMMAND CreationEngineZonePhysicsSmoke)

add_executable(CreationEngineZoneManagerSmoke
    tests/ZoneManagerSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEngineZoneManagerSmoke PRIVATE Source)
target_link_libraries(CreationEngineZoneManagerSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_zone_manager_smoke COMMAND CreationEngineZoneManagerSmoke)

add_executable(CreationEngineTerrainCollisionSmoke
    tests/TerrainCollisionSmoke.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
)
target_include_directories(CreationEngineTerrainCollisionSmoke PRIVATE Source)
target_link_libraries(CreationEngineTerrainCollisionSmoke PRIVATE Jolt::Jolt engine_core)
add_test(NAME creation_engine_terrain_collision_smoke COMMAND CreationEngineTerrainCollisionSmoke)

# Renders the material graph's layer nodes (per-vertex blend, triplanar) through the real host shaders and reads the
# pixels back. Needs a window and an OpenGL context, so it is not part of the default test run.
juce_add_console_app(CreationEngineLayeredMaterialRenderSmoke PRODUCT_NAME "LayeredMaterialRenderSmoke")
juce_generate_juce_header(CreationEngineLayeredMaterialRenderSmoke)
target_sources(CreationEngineLayeredMaterialRenderSmoke PRIVATE
    tests/LayeredMaterialRenderSmoke.cpp
    Source/Render/Shaders/ShaderComposer.cpp
    Source/Render/GL/Buffer.cpp
    Source/Render/GL/Retirement.cpp
    Source/Render/GL/InstanceRing.cpp
    Source/Render/GL/VertexArray.cpp
    Source/Render/GL/Texture2D.cpp
    Source/Render/GL/Texture2DArray.cpp
    Source/Render/Scene/Mesh.cpp
    Source/Render/Scene/Material.cpp
)
target_include_directories(CreationEngineLayeredMaterialRenderSmoke PRIVATE Source third_party)
target_compile_definitions(CreationEngineLayeredMaterialRenderSmoke PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0 JUCE_MODAL_LOOPS_PERMITTED=1
    CE_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders"
    CE_SMOKE_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(CreationEngineLayeredMaterialRenderSmoke PRIVATE
    engine_material_assets creation_suite_material_system creation_suite_asset_system ZLIB::ZLIB
    juce::juce_gui_basics juce::juce_opengl
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
creation_engine_stage_package_dlls(CreationEngineLayeredMaterialRenderSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
creation_engine_stage_package_dlls(CreationEngineLayeredMaterialRenderSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")

juce_add_console_app(CreationEngineMaterialUniformEditSmoke PRODUCT_NAME "MaterialUniformEditSmoke")
juce_generate_juce_header(CreationEngineMaterialUniformEditSmoke)
target_sources(CreationEngineMaterialUniformEditSmoke PRIVATE
    tests/MaterialUniformEditSmoke.cpp
    Source/Render/Shaders/ShaderComposer.cpp
    Source/Render/GL/Buffer.cpp
    Source/Render/GL/Retirement.cpp
    Source/Render/GL/InstanceRing.cpp
    Source/Render/GL/VertexArray.cpp
    Source/Render/GL/Texture2D.cpp
    Source/Render/GL/Texture2DArray.cpp
    Source/Render/Scene/Mesh.cpp
    Source/Render/Scene/Material.cpp
)
target_include_directories(CreationEngineMaterialUniformEditSmoke PRIVATE Source third_party)
target_compile_definitions(CreationEngineMaterialUniformEditSmoke PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0 JUCE_MODAL_LOOPS_PERMITTED=1
    CE_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders"
    CE_SMOKE_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(CreationEngineMaterialUniformEditSmoke PRIVATE
    engine_material_assets creation_suite_material_system creation_suite_asset_system ZLIB::ZLIB
    juce::juce_gui_basics juce::juce_opengl
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
creation_engine_stage_package_dlls(CreationEngineMaterialUniformEditSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
creation_engine_stage_package_dlls(CreationEngineMaterialUniformEditSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")

# Dumps the exact GLSL generated for material graphs (no GL context needed); see docs/RENDER_DIAGNOSTICS.md.
juce_add_console_app(CreationEngineMaterialGlslDump PRODUCT_NAME "MaterialGlslDump")
juce_generate_juce_header(CreationEngineMaterialGlslDump)
target_sources(CreationEngineMaterialGlslDump PRIVATE tests/MaterialGlslDump.cpp Source/Render/Shaders/ShaderComposer.cpp)
target_include_directories(CreationEngineMaterialGlslDump PRIVATE Source third_party)
target_compile_definitions(CreationEngineMaterialGlslDump PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0
    CE_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders")
target_link_libraries(CreationEngineMaterialGlslDump PRIVATE
    creation_suite_material_system creation_suite_asset_system ZLIB::ZLIB
    juce::juce_gui_basics juce::juce_opengl
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
creation_engine_stage_package_dlls(CreationEngineMaterialGlslDump "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
creation_engine_stage_package_dlls(CreationEngineMaterialGlslDump "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")

# Draws repeated objects one by one and as one instanced draw through the real material host shader and compares the pixels,
# then times both. Needs a window and an OpenGL context, so it is not part of the default test run.
juce_add_console_app(CreationEngineInstancedRenderSmoke PRODUCT_NAME "InstancedRenderSmoke")
juce_generate_juce_header(CreationEngineInstancedRenderSmoke)
target_sources(CreationEngineInstancedRenderSmoke PRIVATE
    tests/InstancedRenderSmoke.cpp
    Source/Render/Shaders/ShaderComposer.cpp
    Source/Render/GL/Buffer.cpp
    Source/Render/GL/Retirement.cpp
    Source/Render/GL/InstanceRing.cpp
    Source/Render/GL/VertexArray.cpp
    Source/Render/GL/Texture2D.cpp
    Source/Render/GL/Texture2DArray.cpp
    Source/Render/Scene/Mesh.cpp
    Source/Render/Scene/Material.cpp
)
target_include_directories(CreationEngineInstancedRenderSmoke PRIVATE Source third_party)
target_compile_definitions(CreationEngineInstancedRenderSmoke PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0 JUCE_MODAL_LOOPS_PERMITTED=1
    CE_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders")
target_link_libraries(CreationEngineInstancedRenderSmoke PRIVATE
    engine_material_assets creation_suite_material_system creation_suite_asset_system ZLIB::ZLIB
    juce::juce_gui_basics juce::juce_opengl
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
creation_engine_stage_package_dlls(CreationEngineInstancedRenderSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
creation_engine_stage_package_dlls(CreationEngineInstancedRenderSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")

# Deterministic, renderer-independent foundation for grounded procedural
# locomotion. Jolt integration consumes these results in the runtime layer.
add_executable(CreationEngineProceduralLocomotionSmoke
    tests/ProceduralLocomotionSmoke.cpp
    Source/Animation/ProceduralLocomotion.cpp
)
target_include_directories(CreationEngineProceduralLocomotionSmoke PRIVATE Source)
add_test(NAME creation_engine_procedural_locomotion_smoke COMMAND CreationEngineProceduralLocomotionSmoke)

# Manual diagnostic CLI, not a ctest -- pass a real .fbx path as argv[1] to
# see exactly what FbxLoader extracted from it (mesh/material/skeleton/
# animation counts) without going through the editor's Import Hub UI.
# A real juce_add_console_app (like CreationEngineServer below), not a plain
# add_executable, because FbxLoader.h/EngineLog.h use <JuceHeader.h> --
# unlike InputActionSystem.h and friends, they were never written for the
# lean direct-module-header smoke targets.
juce_add_console_app(CreationEngineFbxImportInspect
    PRODUCT_NAME "DjehutiFBXImportInspect"
    COMPANY_NAME "LagDaemon Software"
)
juce_generate_juce_header(CreationEngineFbxImportInspect)
target_sources(CreationEngineFbxImportInspect PRIVATE
    tests/FbxImportInspect.cpp
    Source/Render/Import/FbxLoader.cpp
    Source/Diagnostics/EngineLog.cpp
)
target_include_directories(CreationEngineFbxImportInspect PRIVATE Source)
target_link_libraries(CreationEngineFbxImportInspect PRIVATE
    creation_engine_ufbx
    creation_suite_asset_system
    juce::juce_core
    juce::juce_events
    juce::juce_graphics
    juce::juce_opengl
)

set(creation_engine_gameplay_sources
    Source/Gameplay/VrProtocol.cpp
    Source/Gameplay/VrAuthority.cpp
    Source/Gameplay/EquipmentAuthority.cpp
    Source/Gameplay/GameplayProtocol.cpp
    Source/Gameplay/GameplayTransport.cpp
    Source/Gameplay/ServerAccess.cpp
    Source/Gameplay/LanDiscovery.cpp
    Source/Gameplay/LobbyClient.cpp
    Source/Gameplay/MultiplayerClient.cpp
    Source/Gameplay/GameplayStore.cpp
    Source/Runtime/GameDataRuntime.cpp
    Source/Gameplay/WorldSession.cpp
    Source/Gameplay/VegetationWorld.cpp
    Source/Gameplay/VegetationBindings.cpp
    Source/Items/ItemSystem.cpp
    Source/Economy/TokenLedger.cpp
    Source/Items/Equipment.cpp
    Source/Gameplay/Integrity.cpp
    Source/Water/WaterScene.cpp
    Source/Environment/EnvironmentVolumes.cpp
    Source/Environment/EnvironmentScene.cpp
    Source/Character/CharacterMotion.h
    Source/Character/CharacterMotion.cpp
    Source/Plugins/GamePlugins.cpp
    Source/Plugins/ClientPresentation.cpp
    Source/Audio/RuntimeMixer.cpp
    Source/Audio/AcousticGeometry.cpp
    Source/Cinematics/Sequence.cpp
    Source/Gameplay/SpatialWorld.cpp
    Source/Gameplay/SpatialBindings.cpp
    Source/Gameplay/TerrainBindings.cpp
    Source/Gameplay/TransientEvents.cpp
    Source/Gameplay/SpatialReplication.cpp
    Source/Gameplay/SpatialClientSync.cpp
    Source/Gameplay/Replication.cpp
    Source/Gameplay/GameplayClient.cpp
)
target_sources(CreationEngineEditor PRIVATE ${creation_engine_gameplay_sources} Source/Gameplay/RemoteGameWindow.cpp)
target_link_libraries(CreationEngineEditor PRIVATE enet)

# --- Dedicated server executable ------------------------------------------
# Headless build: no rendering or client-only assets. Only juce_core and
# juce_events provide cross-platform utilities for the server shell.
juce_add_console_app(CreationEngineServer
    PRODUCT_NAME "DjehutiEngineServer"
    COMPANY_NAME "LagDaemon Software"
    COMPANY_COPYRIGHT "Copyright (c) 2026 William W. Westlake, Jr."
    BUNDLE_ID "com.lagdaemon.creationengine.server"
)

# Keep the bundled plugins beside the server executable.
add_custom_command(TARGET CreationEngineServer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:CreationEngineServer>/plugins"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/EngineLifecycle.frust" "$<TARGET_FILE_DIR:CreationEngineServer>/plugins/EngineLifecycle.frust"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodes.frust" "$<TARGET_FILE_DIR:CreationEngineServer>/plugins/CoreNodes.frust"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodesLibrary.frust" "$<TARGET_FILE_DIR:CreationEngineServer>/plugins/CoreNodesLibrary.frust"
)

juce_generate_juce_header(CreationEngineServer)

target_sources(CreationEngineServer PRIVATE
    Source/Render/Vegetation.cpp
    Server/Source/Main.cpp
    Source/Character/MorphCatalogue.cpp
    Source/Character/MorphCatalogueIo.cpp
    Source/Character/MorphCatalogueBody.cpp
    Source/Character/ProxyGarment.cpp
    Source/Character/ClothingFit.cpp
    Source/Render/Scene/Mesh.cpp
    Source/Render/GL/Buffer.cpp
    Source/Render/GL/VertexArray.cpp
    Source/Render/GL/Retirement.cpp
    Source/Render/GL/InstanceRing.cpp
    Source/Character/ServerCharacters.cpp
    Server/Source/GameplayProcess.cpp
    Source/Gameplay/ServerCoordinator.cpp
    Source/Gameplay/ServerAdministration.cpp
    ${creation_engine_gameplay_sources}
    Source/Project/EngineGameDocument.h
    Source/Project/EngineGameDocument.cpp
    Source/Assets/EngineAssetPack.h
    Source/Assets/EngineAssetPack.cpp
    Source/Assets/AssetPackStore.h
    Source/Assets/AssetPackStore.cpp
    Source/Scene/EngineSceneSerializer.h
    Source/Scene/EngineSceneSerializer.cpp
    Source/Scene/ObjectDefinitions.cpp
    Source/Scene/GeneratedGeometry.cpp
    Source/Scene/FieldGeometry.cpp
    Source/Frust/EngineFrustHost.cpp
    Source/Items/ItemSystem.cpp
    Source/Economy/TokenLedger.cpp
    Source/Items/Equipment.cpp
    Source/Diagnostics/Profiler.cpp
    Source/Navigation/NavigationMesh.cpp
    Source/Scene/ParticleControl.cpp
    Source/Frust/PodCatalog.cpp
    Source/Frust/PodCompiler.cpp
    Source/Runtime/RuntimeWorldRunner.cpp
    Source/Runtime/ScriptPrecompile.cpp
    Source/GameUi/Localization.cpp
    Source/Runtime/RuntimeDeveloperInspection.cpp
    Source/Input/InputActionSystem.cpp
    Source/Input/InputBindingDocumentStore.cpp
    Source/Physics/PhysicsWorld.cpp
    Source/Water/Water.cpp
    Source/Scene/AnimatorControl.cpp
    Source/Animation/AnimationRig.cpp
    Source/Animation/ProceduralLocomotion.cpp
    Source/Scene/AnimationSampler.cpp
)
target_include_directories(CreationEngineServer PRIVATE Source)

target_include_directories(CreationEngineServer PRIVATE Source)

target_compile_definitions(CreationEngineServer PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_INCLUDE_ZLIB_CODE=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:CreationEngineServer,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:CreationEngineServer,JUCE_VERSION>"
)

target_link_libraries(CreationEngineServer PRIVATE
    engine_local_server_host
    engine_sqlite_persistence
    engine_rocksdb_persistence
    enet
    engine_developer_api
    engine_deployment_common
    engine_material_assets
    ZLIB::ZLIB
    juce::juce_cryptography
    juce::juce_audio_basics
    juce::juce_audio_formats
    Jolt::Jolt
    engine_core
    node_system
    creation_suite_asset_system
    creation_suite_frust_plugin_runtime
    node_library_loader
    juce::juce_core
    juce::juce_events
    juce::juce_graphics
    juce::juce_opengl
    # no juce_recommended_lto_flags: see the Editor target (LTCG exe + non-LTCG static libs duplicate juce_core.obj at link)
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineServer "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineServer "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()


if(WIN32)
    juce_add_gui_app(CreationEnginePlayer
        PRODUCT_NAME "DjehutiGamePlayer"
        COMPANY_NAME "LagDaemon Software"
        COMPANY_COPYRIGHT "Copyright (c) 2026 William W. Westlake, Jr."
        BUNDLE_ID "com.lagdaemon.djehuti.gameplayer")
    set_target_properties(CreationEnginePlayer PROPERTIES OUTPUT_NAME DjehutiGamePlayer)
    juce_generate_juce_header(CreationEnginePlayer)
    get_target_property(player_sources CreationEngineEditor SOURCES)
    list(FILTER player_sources INCLUDE REGEX "^Source/(Assets|Audio|Animation|Character|Cinematics|Economy|Environment|Frust|GameUi|Gameplay|Input|Interaction|Items|Physics|Plugins|Render|Runtime|Scene|VR|Water)/")
    list(REMOVE_ITEM player_sources
        Source/GameUi/GameUiDesigner.cpp
        Source/Audio/AudioCatalog.cpp
        Source/Runtime/PossessionService.cpp
        Source/Character/CharacterDefinition.cpp
        Source/Character/PossessedCharacter.cpp)
    # The Editor and the Player compile the same engine sources with the same settings; only these few depend on the Player
    # build (CE_STANDALONE_RUNTIME) or on Editor-only directories. Everything else is compiled ONCE, into an object library
    # both link, instead of once per program (this was the bulk of every rebuild). It is a static library so JUCE's module
    # sources (attached only to executables) are not pulled into it; it takes the modules' include paths and definitions only.
    set(shared_runtime_sources ${player_sources})
    set(per_program_sources
        Source/Render/ViewportComponent.cpp Source/Gameplay/RemoteGameWindow.cpp
        Source/Runtime/GameClientWindow.cpp Source/VR/OpenXRProvider.cpp)
    list(REMOVE_ITEM shared_runtime_sources ${per_program_sources})
    set(player_only_sources ${player_sources})
    list(REMOVE_ITEM player_only_sources ${shared_runtime_sources})
    target_sources(CreationEnginePlayer PRIVATE Source/Deployment/PlayerMain.cpp Source/Project/EngineGameDocument.cpp
        Source/Diagnostics/EngineLog.cpp Source/Diagnostics/Profiler.cpp Source/Navigation/NavigationMesh.cpp ${player_only_sources})
    target_include_directories(CreationEnginePlayer PRIVATE Source third_party)
    target_compile_definitions(CreationEnginePlayer PRIVATE
        CE_STANDALONE_RUNTIME=1 CE_HAS_OPENXR=${CREATION_ENGINE_HAS_OPENXR}
        $<$<BOOL:${CREATION_ENGINE_DEVELOPMENT_RUNTIME}>:CE_DEVELOPMENT_RUNTIME=1>
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0
        JUCE_APPLICATION_NAME_STRING="DjehutiGamePlayer"
        JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:CreationEnginePlayer,JUCE_VERSION>")
    target_link_libraries(CreationEnginePlayer PRIVATE
        engine_local_server_host engine_deployment_common engine_material_assets engine_developer_api engine_core Jolt::Jolt enet
        engine_sqlite_persistence engine_rocksdb_persistence
        node_system node_library_loader creation_suite_material_system creation_suite_asset_system
        creation_suite_frust_plugin_runtime creation_engine_ufbx creation_texture_image_lab ZLIB::ZLIB
        juce::juce_gui_extra juce::juce_opengl juce::juce_cryptography juce::juce_audio_basics
        juce::juce_audio_devices juce::juce_audio_formats
        juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
    add_custom_command(TARGET CreationEnginePlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:CreationEnginePlayer>/plugins"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/EngineLifecycle.frust"
            "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodes.frust"
            "${CMAKE_CURRENT_SOURCE_DIR}/BuiltInPlugins/CoreNodesLibrary.frust"
            "$<TARGET_FILE_DIR:CreationEnginePlayer>/plugins"
        VERBATIM)
    creation_engine_stage_package_dlls(CreationEnginePlayer "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEnginePlayer "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
    # --- shared object library (see above) ---
    add_library(creation_engine_shared_objects STATIC ${shared_runtime_sources})
    set(juce_usage_modules juce_core juce_events juce_data_structures juce_graphics juce_gui_basics juce_gui_extra
        juce_opengl juce_cryptography juce_audio_basics juce_audio_devices juce_audio_formats)
    target_include_directories(creation_engine_shared_objects PRIVATE Source third_party
        "${CMAKE_CURRENT_BINARY_DIR}/CreationEnginePlayer_artefacts/JuceLibraryCode")
    # The library includes the Player's generated JuceHeader.h. List it as a source here too so a clean build generates it
    # before compiling (juce_generate_juce_header attached the generating command to the Player target only).
    target_sources(creation_engine_shared_objects PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/CreationEnginePlayer_artefacts/JuceLibraryCode/JuceHeader.h")
    foreach(juce_module IN LISTS juce_usage_modules)
        target_include_directories(creation_engine_shared_objects SYSTEM PRIVATE "$<TARGET_PROPERTY:juce::${juce_module},INTERFACE_INCLUDE_DIRECTORIES>")
        target_compile_definitions(creation_engine_shared_objects PRIVATE "$<TARGET_PROPERTY:juce::${juce_module},INTERFACE_COMPILE_DEFINITIONS>")
    endforeach()
    target_compile_definitions(creation_engine_shared_objects PRIVATE
        JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_STANDALONE_APPLICATION=1
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_OPENGL3=1 JUCE_INCLUDE_ZLIB_CODE=0
        JUCE_APPLICATION_NAME_STRING="DjehutiEngine" JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:CreationEnginePlayer,JUCE_VERSION>"
        CE_HAS_OPENXR=${CREATION_ENGINE_HAS_OPENXR})
    target_compile_options(creation_engine_shared_objects PRIVATE
        "$<TARGET_PROPERTY:juce::juce_recommended_config_flags,INTERFACE_COMPILE_OPTIONS>"
        "$<TARGET_PROPERTY:juce::juce_recommended_warning_flags,INTERFACE_COMPILE_OPTIONS>")
    target_link_libraries(creation_engine_shared_objects PRIVATE
        engine_deployment_common engine_material_assets engine_developer_api engine_core Jolt::Jolt enet
        node_system node_library_loader creation_suite_material_system creation_suite_asset_system
        creation_suite_frust_plugin_runtime creation_engine_ufbx creation_texture_image_lab ZLIB::ZLIB)
    if(CREATION_ENGINE_HAS_OPENXR)
        target_include_directories(creation_engine_shared_objects PRIVATE ${CREATION_OPENXR_INCLUDE_DIR})
    endif()
    if(MSVC)
        target_compile_options(creation_engine_shared_objects PRIVATE /MP1 /FS)
    endif()
    # The Editor takes the shared objects instead of compiling those sources itself.
    get_target_property(editor_sources CreationEngineEditor SOURCES)
    list(REMOVE_ITEM editor_sources ${shared_runtime_sources})
    set_property(TARGET CreationEngineEditor PROPERTY SOURCES ${editor_sources})
    # Ordinary static linking: the engine has no self-registering translation units, so only the objects a program uses are pulled.
    foreach(shared_consumer IN ITEMS CreationEngineEditor CreationEnginePlayer)
        target_link_libraries(${shared_consumer} PRIVATE creation_engine_shared_objects)
    endforeach()
    set(player_native "")
    if(CREATION_ENGINE_HAS_OPENXR)
        target_include_directories(CreationEnginePlayer PRIVATE ${CREATION_OPENXR_INCLUDE_DIR})
        target_link_libraries(CreationEnginePlayer PRIVATE ${CREATION_OPENXR_LOADER_LIBRARY})
        creation_engine_stage_package_dlls(CreationEnginePlayer "${CREATION_OPENXR_LOADER_LIBRARY}" 1 jsoncpp.dll)
        set(player_native "openxr_loader.dll;jsoncpp.dll")
    endif()
    if(MSVC)
        target_compile_options(CreationEnginePlayer PRIVATE /MP1 /FS)
    endif()
    foreach(mode IN ITEMS DEBUG RELEASE)
        get_filename_component(zlib_base "${ZLIB_LIBRARY_${mode}}" NAME_WE)
        get_filename_component(zlib_parent "${ZLIB_LIBRARY_${mode}}" DIRECTORY)
        if(EXISTS "${zlib_parent}/../bin/${zlib_base}.dll")
            set(zlib_native_${mode} "${zlib_base}.dll")
        endif()
    endforeach()
    set(zlib_native "$<IF:$<CONFIG:Debug>,${zlib_native_DEBUG},${zlib_native_RELEASE}>")
    set(template_root "${CMAKE_CURRENT_BINARY_DIR}/runtime-templates")
    set(template_notices "${CMAKE_CURRENT_BINARY_DIR}/runtime-template-licenses.txt")
    file(GENERATE OUTPUT "${template_notices}" CONTENT
"JUCE|${JUCE_DIR}/LICENSE.md
LLVM|${CREATION_ENGINE_LLVM_DIR}/copyright
FRust|${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/FrustLang/LICENSE
Jolt|${Jolt_DIR}/../joltphysics/copyright
EnTT|${CMAKE_CURRENT_SOURCE_DIR}/third_party/entt/LICENSE
ufbx|${CMAKE_CURRENT_SOURCE_DIR}/third_party/ufbx/LICENSE
ENet|${creation_engine_enet_SOURCE_DIR}/LICENSE
RocksDB|${CMAKE_CURRENT_BINARY_DIR}/_deps/djehuti_rocksdb_source-src/LICENSE.Apache
httplib|${CMAKE_CURRENT_BINARY_DIR}/_deps/engine_httplib-src/LICENSE
zlib|${CREATION_ENGINE_ZLIB_VCPKG_ROOT}/share/zlib/copyright
OpenXR|${CREATION_OPENXR_SHARED_DEPS_ROOT}/share/openxr-loader/copyright
JsonCpp|${CREATION_OPENXR_SHARED_DEPS_ROOT}/share/jsoncpp/copyright
")
    add_custom_target(CreationEngineDistributionTemplates
        COMMAND ${CMAKE_COMMAND} "-DEXECUTABLE=$<TARGET_FILE:CreationEnginePlayer>"
            "-DDESTINATION=${template_root}/$<CONFIG>/client" -DROLE=client "-DCONFIGURATION=$<CONFIG>"
            "-DNATIVE_DEPENDENCIES=${zlib_native};${player_native}" "-DSHADER_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/Source/Render/Shaders"
            "-DNOTICES=${CMAKE_CURRENT_SOURCE_DIR}/docs/THIRD-PARTY-NOTICES.txt" "-DLICENSE_INDEX=${template_notices}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/Stage-GameRuntime.cmake"
        COMMAND ${CMAKE_COMMAND} "-DEXECUTABLE=$<TARGET_FILE:CreationEngineServer>"
            "-DDESTINATION=${template_root}/$<CONFIG>/server" -DROLE=server "-DCONFIGURATION=$<CONFIG>"
            "-DNATIVE_DEPENDENCIES=${zlib_native}" "-DNOTICES=${CMAKE_CURRENT_SOURCE_DIR}/docs/THIRD-PARTY-NOTICES.txt" "-DLICENSE_INDEX=${template_notices}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/Stage-GameRuntime.cmake"
        DEPENDS CreationEnginePlayer CreationEngineServer
        VERBATIM)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:CreationEngineEditor>/export-templates.json"
        CONTENT "{\"Debug\":\"${template_root}/Debug\",\"Release\":\"${template_root}/Release\"}\n")
endif()

add_executable(CreationEngineSpatialAddressSmoke tests/SpatialAddressSmoke.cpp)
target_link_libraries(CreationEngineSpatialAddressSmoke PRIVATE engine_core)
add_test(NAME creation_engine_spatial_address_smoke COMMAND CreationEngineSpatialAddressSmoke)

add_test(NAME creation_engine_headless_ticks_smoke COMMAND CreationEngineServer --ticks 8)
set_tests_properties(creation_engine_headless_ticks_smoke PROPERTIES PASS_REGULAR_EXPRESSION "completed 8 ticks" TIMEOUT 60)

add_executable(CreationEngineGameDataSmoke tests/GameDataSmoke.cpp)
target_compile_definitions(CreationEngineGameDataSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineGameDataSmoke PRIVATE engine_game_data engine_sqlite_persistence engine_rocksdb_persistence
    ZLIB::ZLIB juce::juce_cryptography juce::juce_recommended_config_flags Threads::Threads)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineGameDataSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineGameDataSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_game_data_smoke COMMAND CreationEngineGameDataSmoke "${CMAKE_CURRENT_BINARY_DIR}/game-data-smoke")
set_tests_properties(creation_engine_game_data_smoke PROPERTIES TIMEOUT 120)

add_executable(CreationEngineSteamSmoke tests/SteamSmoke.cpp Source/Plugins/GamePlugins.cpp)
target_compile_definitions(CreationEngineSteamSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineSteamSmoke PRIVATE engine_steam engine_sqlite_persistence engine_rocksdb_persistence
    ZLIB::ZLIB juce::juce_cryptography juce::juce_recommended_config_flags Threads::Threads)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineSteamSmoke "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineSteamSmoke "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_steam_smoke COMMAND CreationEngineSteamSmoke "${CMAKE_CURRENT_BINARY_DIR}/steam-smoke")
set_tests_properties(creation_engine_steam_smoke PROPERTIES TIMEOUT 60)

add_executable(CreationEngineDeveloperApiConformance tests/DeveloperApiConformance.cpp)
target_compile_definitions(CreationEngineDeveloperApiConformance PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_link_libraries(CreationEngineDeveloperApiConformance PRIVATE
    engine_developer_api ZLIB::ZLIB juce::juce_cryptography juce::juce_recommended_config_flags)
if(WIN32)
    creation_engine_stage_package_dlls(CreationEngineDeveloperApiConformance "${ZLIB_LIBRARY_DEBUG}" "$<CONFIG:Debug>")
    creation_engine_stage_package_dlls(CreationEngineDeveloperApiConformance "${ZLIB_LIBRARY_RELEASE}" "$<NOT:$<CONFIG:Debug>>")
endif()
add_test(NAME creation_engine_developer_api_conformance
    COMMAND CreationEngineDeveloperApiConformance "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
set_tests_properties(creation_engine_developer_api_conformance PROPERTIES TIMEOUT 60)

find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME creation_engine_developer_api_http
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/DeveloperApiIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_developer_api_http PROPERTIES TIMEOUT 120)
    add_test(NAME creation_engine_runtime_parity_headless
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/RuntimeParityIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_runtime_parity_headless PROPERTIES TIMEOUT 90)

    add_test(NAME creation_engine_authoritative_gameplay
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/GameplayIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_authoritative_gameplay PROPERTIES TIMEOUT 450 RUN_SERIAL TRUE)

    add_test(NAME creation_engine_navigation_streaming
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/NavStreamIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_navigation_streaming PROPERTIES TIMEOUT 450 RUN_SERIAL TRUE)
    add_test(NAME creation_engine_navigation_crowd
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/NavCrowdIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_navigation_crowd PROPERTIES TIMEOUT 450 RUN_SERIAL TRUE)

    add_test(NAME creation_engine_spatial_streaming
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/SpatialIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_spatial_streaming PROPERTIES TIMEOUT 450 RUN_SERIAL TRUE)

    add_test(NAME creation_engine_runtime_objects
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ObjectIntegration.py"
            --server "$<TARGET_FILE:CreationEngineServer>" --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
    set_tests_properties(creation_engine_runtime_objects PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)

    if(WIN32 OR DEFINED ENV{DISPLAY})
        add_test(NAME creation_engine_runtime_parity_desktop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/RuntimeParityIntegration.py"
                --server "$<TARGET_FILE:CreationEngineServer>" --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_runtime_parity_desktop PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
        add_test(NAME creation_engine_gameplay_desktop_clients
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/GameplayIntegration.py"
                --server "$<TARGET_FILE:CreationEngineServer>" --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_gameplay_desktop_clients PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        add_test(NAME creation_engine_game_ui_desktop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/GameUiIntegration.py"
                --server "$<TARGET_FILE:CreationEngineServer>" --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_game_ui_desktop PROPERTIES TIMEOUT 160 RUN_SERIAL TRUE)
        add_test(NAME creation_engine_vr_gameplay_desktop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/VrGameplayIntegration.py"
                --server "$<TARGET_FILE:CreationEngineServer>" --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_vr_gameplay_desktop PROPERTIES TIMEOUT 260 RUN_SERIAL TRUE)
        if(WIN32)
            add_test(NAME creation_engine_standalone_distribution
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/StandaloneDistribution.py"
                    --editor "$<TARGET_FILE:CreationEngineEditor>" --templates "${template_root}/$<CONFIG>"
                    --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
            set_tests_properties(creation_engine_standalone_distribution PROPERTIES TIMEOUT 480 RUN_SERIAL TRUE)
        endif()
        add_test(NAME creation_engine_terrain_editor_desktop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/TerrainEditorVerification.py"
                --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_terrain_editor_desktop PROPERTIES TIMEOUT 420 RUN_SERIAL TRUE)
        if(WIN32)
            add_test(NAME creation_engine_terrain_demo
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/TerrainDemo.py"
                    --editor "$<TARGET_FILE:CreationEngineEditor>" --templates "${template_root}/$<CONFIG>"
                    --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
            set_tests_properties(creation_engine_terrain_demo PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE)
        endif()
        add_test(NAME creation_engine_material_assets_project
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/MaterialAssetsProject.py"
                --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_material_assets_project PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
        add_test(NAME creation_engine_streamed_geometry_desktop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/SpatialIntegration.py"
                --server "$<TARGET_FILE:CreationEngineServer>" --editor "$<TARGET_FILE:CreationEngineEditor>"
                --work "${CMAKE_CURRENT_BINARY_DIR}/developer-api-tests")
        set_tests_properties(creation_engine_streamed_geometry_desktop PROPERTIES TIMEOUT 130 RUN_SERIAL TRUE)
    endif()
endif()

install(TARGETS CreationEngineEditor
    RUNTIME DESTINATION .
    RESOURCE DESTINATION .
)
install(FILES README.md LICENSE DESTINATION .)
install(FILES "${engine_httplib_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME cpp-httplib.txt)

install(FILES "${creation_engine_enet_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME enet.txt)

set(CPACK_PACKAGE_NAME "DjehutiEngine")
set(CPACK_PACKAGE_VENDOR "LagDaemon Software")
set(CPACK_PACKAGE_CONTACT "William W. Westlake, Jr. <wwestlake@lagdaemon.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "DjehutiEngine")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "creation-engine-${CPACK_PACKAGE_VERSION}-win64")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "DjehutiEngine")
set(CPACK_GENERATOR "ZIP;WIX")
set(CPACK_WIX_PROGRAM_MENU_FOLDER "DjehutiEngine")
set(CPACK_PACKAGE_EXECUTABLES "DjehutiEngine" "Djehuti Engine")
set(CPACK_CREATE_DESKTOP_LINKS "DjehutiEngine")

include(CPack)

# Auto-generated output name overrides
set_target_properties(CreationEngineInputActionSystemSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineInputActionSystemSmoke")
set_target_properties(CreationEngineFrustPluginSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineFrustPluginSmoke")
set_target_properties(CreationEngineFrustCodegenSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineFrustCodegenSmoke")
set_target_properties(CreationEngineEditor PROPERTIES OUTPUT_NAME "DjehutiEngineEditor")
set_target_properties(CreationEngineGenericNodeCodegenSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineGenericNodeCodegenSmoke")
set_target_properties(CreationEngineObjectBehaviorSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineObjectBehaviorSmoke")
set_target_properties(CreationEngineMultiPluginRuntimeSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineMultiPluginRuntimeSmoke")
set_target_properties(CreationEngineOpenXRRuntimeSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineOpenXRRuntimeSmoke")
set_target_properties(CreationEnginePhysicsJoltLinkSmoke PROPERTIES OUTPUT_NAME "DjehutiEnginePhysicsJoltLinkSmoke")
set_target_properties(CreationEnginePhysicsWorldSmoke PROPERTIES OUTPUT_NAME "DjehutiEnginePhysicsWorldSmoke")
set_target_properties(CreationEngineProceduralLocomotionSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineProceduralLocomotionSmoke")
set_target_properties(CreationEngineFrustGraphSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineFrustGraphSmoke")
set_target_properties(CreationEngineFrustGenericNodeReflectionSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineFrustGenericNodeReflectionSmoke")
set_target_properties(CreationEnginePhysicsNodeCodegenSmoke PROPERTIES OUTPUT_NAME "DjehutiEnginePhysicsNodeCodegenSmoke")
set_target_properties(CreationEngineCharacterControllerSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineCharacterControllerSmoke")
set_target_properties(CreationEngineNodeLibraryLoaderSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineNodeLibraryLoaderSmoke")
set_target_properties(creation_engine_ufbx PROPERTIES OUTPUT_NAME "djehuti_engine_ufbx")
set_target_properties(CreationEngineF64FfiCheckSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineF64FfiCheckSmoke")
set_target_properties(CreationEngineObjectDefinitionSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineObjectDefinitionSmoke")
set_target_properties(CreationEngineAnimationRigSmoke PROPERTIES OUTPUT_NAME "DjehutiEngineAnimationRigSmoke")

# The VFS service is a suite service: every build of these programs brings it up to date and stages it beside the program.
include("${CREATION_ENGINE_SUITE_DIR}/shared/CMake/CreationSuiteBuildSettings.cmake")
foreach(engine_program CreationEngineEditor CreationEngineServer CreationEnginePlayer)
    if(TARGET ${engine_program})
        creation_suite_use_vfs_service(${engine_program})
    endif()
endforeach()

# The asset and services smoke tests start a storage service of their own (IsolatedSuiteRoot), so it must be beside them.
foreach(suite_test creation_suite_asset_system_smoke creation_suite_services_smoke)
    if(TARGET ${suite_test} AND TARGET CreationSuiteVfsService)
        add_custom_target(${suite_test}_storage_service
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:CreationSuiteVfsService>" "$<TARGET_FILE_DIR:${suite_test}>"
            COMMAND cmd /c "if exist \"$<TARGET_FILE_DIR:CreationSuiteVfsService>\\z.dll\" copy /Y \"$<TARGET_FILE_DIR:CreationSuiteVfsService>\\z.dll\" \"$<TARGET_FILE_DIR:${suite_test}>\\\" >nul"
            COMMAND cmd /c "if exist \"$<TARGET_FILE_DIR:CreationSuiteVfsService>\\zd.dll\" copy /Y \"$<TARGET_FILE_DIR:CreationSuiteVfsService>\\zd.dll\" \"$<TARGET_FILE_DIR:${suite_test}>\\\" >nul"
            VERBATIM)
        add_dependencies(${suite_test}_storage_service CreationSuiteVfsService)
        add_dependencies(${suite_test} ${suite_test}_storage_service)
    endif()
endforeach()

# The storage tests must start from a plain command line (the large-file one is only ever run by hand), so zlib goes beside them.
# They are declared in the Suite's directory, where a post-build step cannot be added from here.
foreach(suite_test creation_suite_vfs_smoke creation_suite_vfs_largefile_smoke)
    if(WIN32 AND TARGET ${suite_test})
        add_custom_target(${suite_test}_zlib
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${suite_test}>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ZLIB_ROOT}/$<IF:$<CONFIG:Debug>,debug/bin/zd.dll,bin/z.dll>" "$<TARGET_FILE_DIR:${suite_test}>"
            VERBATIM)
        add_dependencies(${suite_test} ${suite_test}_zlib)
    endif()
endforeach()

# --- Precompiled headers and Debug link speed (engine programs only) ------------------------------------------------------------
# Source/EnginePch.h holds only stable headers (standard library + JUCE module headers). The pch files live in the build tree and
# persist between normal incremental builds; they are rebuilt only if that header or a target's compile settings change.
# JUCE's own module .cpp files must NOT see the precompiled header (they set up per-module include flags first), so they skip it.
set(engine_pch_targets creation_engine_shared_objects CreationEngineEditor CreationEngineServer CreationEnginePlayer)
set(juce_module_sources "")
foreach(juce_module IN ITEMS juce_core juce_events juce_data_structures juce_graphics juce_gui_basics juce_gui_extra juce_opengl
                              juce_cryptography juce_audio_basics juce_audio_devices juce_audio_formats)
    if(TARGET juce::${juce_module})
        get_target_property(module_sources juce::${juce_module} INTERFACE_JUCE_MODULE_SOURCES)
        if(module_sources)
            list(APPEND juce_module_sources ${module_sources})
        endif()
    endif()
endforeach()
foreach(engine_pch_target IN LISTS engine_pch_targets)
    if(TARGET ${engine_pch_target})
        target_precompile_headers(${engine_pch_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Source/EnginePch.h")
        if(juce_module_sources)
            set_source_files_properties(${juce_module_sources} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
        endif()
        if(MSVC AND NOT engine_pch_target STREQUAL "creation_engine_shared_objects")
            # Faster Debug links: do not merge full type information into the PDB at link time (still incremental).
            target_link_options(${engine_pch_target} PRIVATE "$<$<CONFIG:Debug>:/DEBUG:FASTLINK>")
        endif()
    endif()
endforeach()

# Every program that compiles Source/Navigation/NavigationMesh.cpp links Recast and Detour.
foreach(navigation_target CreationEngineEditor CreationEngineServer CreationEnginePlayer CreationEngineFrustPluginSmoke
        CreationEngineSteamEntitlementSmoke CreationEngineObjectBehaviorSmoke)
    if(TARGET ${navigation_target})
        target_link_libraries(${navigation_target} PRIVATE RecastNavigation::Recast RecastNavigation::Detour RecastNavigation::DetourCrowd)
    endif()
endforeach()

# Loading screen: aspect-ratio fitting, image decoding by content, and a rendered capture (tests/LoadingScreenSmoke.cpp).
juce_add_console_app(CreationEngineLoadingScreenSmoke PRODUCT_NAME "CreationEngineLoadingScreenSmoke")
target_sources(CreationEngineLoadingScreenSmoke PRIVATE tests/LoadingScreenSmoke.cpp Source/Runtime/LoadingScreen.cpp)
juce_generate_juce_header(CreationEngineLoadingScreenSmoke)
target_compile_definitions(CreationEngineLoadingScreenSmoke PRIVATE JUCE_USE_CURL=0 JUCE_INCLUDE_ZLIB_CODE=0)
target_include_directories(CreationEngineLoadingScreenSmoke PRIVATE Source)
target_link_libraries(CreationEngineLoadingScreenSmoke PRIVATE
    ZLIB::ZLIB juce::juce_core juce::juce_data_structures juce::juce_events juce::juce_graphics juce::juce_gui_basics
    juce::juce_recommended_config_flags)

# Debug programs compile FRust with the Release server (cmake/ScriptCompiler.cmake): Debug LLVM is tens of times slower.
add_custom_target(DjehutiScriptCompiler
    COMMAND ${CMAKE_COMMAND} "-DCONFIG=$<CONFIG>" "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ScriptCompiler.cmake"
    USES_TERMINAL VERBATIM)
foreach(script_host CreationEngineEditor CreationEnginePlayer CreationEngineServer CreationEngineDistributionTemplates)
    if(TARGET ${script_host})
        add_dependencies(${script_host} DjehutiScriptCompiler)
    endif()
endforeach()
