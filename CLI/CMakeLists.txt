cmake_minimum_required(VERSION 3.28)

project(BootstrapForge.CLI LANGUAGES CXX)

find_package(Threads REQUIRED)

add_library(BootstrapForge.CLI.Core STATIC
    src/CliApplication.cpp
    src/WorkspaceInspection.cpp
    src/CppSymbolCandidates.cpp
    src/BuildSelection.cpp
    src/InspectionSession.cpp
    src/InspectionSessionV2.cpp
    src/InspectionClient.cpp
    src/OperationAdvice.cpp
    src/CompactInspectionResponse.cpp
    src/DelegatedEditReview.cpp
    src/DelegatedEditAuthority.cpp
    src/AgentHostAdmission.cpp
    src/AgentPersistentLedger.cpp
    src/AgentRequestCodec.cpp
    src/AgentLocalPipe.cpp
    src/AgentStorageQualification.cpp
    src/AgentProtectedHost.cpp
    src/AgentProtectedHostConfiguration.cpp
    src/AgentProtectedHostLaunch.cpp
)

target_include_directories(BootstrapForge.CLI.Core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(BootstrapForge.CLI.Core
    PUBLIC
        BootstrapForge.Architecture
        BootstrapForge.Application
        BootstrapForge.Infrastructure
        nlohmann_json::nlohmann_json
    PRIVATE
        Threads::Threads
)

if(WIN32)
    target_link_libraries(BootstrapForge.CLI.Core PRIVATE Advapi32)
endif()

target_compile_features(BootstrapForge.CLI.Core PUBLIC cxx_std_23)
target_compile_definitions(BootstrapForge.CLI.Core
    PUBLIC BOOTSTRAPFORGE_CLI_VERSION="${BootstrapForge_VERSION}")

if(MSVC)
    target_compile_options(BootstrapForge.CLI.Core PRIVATE /W4 /permissive- /EHsc)
else()
    target_compile_options(BootstrapForge.CLI.Core PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(BootstrapForge.CLI.Core PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    FOLDER "BootstrapForge/CLI"
)

add_executable(BootstrapForgeCLI
    src/main.cpp
)

target_link_libraries(BootstrapForgeCLI PRIVATE BootstrapForge.CLI.Core)
target_compile_features(BootstrapForgeCLI PRIVATE cxx_std_23)

if(MSVC)
    target_compile_options(BootstrapForgeCLI PRIVATE /W4 /permissive- /EHsc)
else()
    target_compile_options(BootstrapForgeCLI PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(BootstrapForgeCLI PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    FOLDER "BootstrapForge/CLI"
)

# AGX-02b: standalone bounded read-only agent adapter.
if(WIN32)
    add_executable(BootstrapForgeInspectionAdapter src/InspectionAdapterMain.cpp)
    target_link_libraries(BootstrapForgeInspectionAdapter PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeInspectionAdapter PRIVATE cxx_std_23)
    add_dependencies(BootstrapForgeInspectionAdapter BootstrapForgeCLI)
    if(MSVC)
        target_compile_options(BootstrapForgeInspectionAdapter PRIVATE /W4 /permissive- /EHsc)
        # A Debug incremental relink retained an obsolete InspectionClient
        # implementation after the core library was rebuilt. Keep this small
        # transport adapter's link deterministic; preserve debug information.
        target_link_options(BootstrapForgeInspectionAdapter PRIVATE /INCREMENTAL:NO)
    endif()
    set_target_properties(BootstrapForgeInspectionAdapter PROPERTIES
        CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/CLI")
endif()

# AGX-03a: bounded persistent knowledge reader, no mutation authority.
if(WIN32)
    add_executable(BootstrapForgeKnowledge src/ProjectKnowledgeMain.cpp)
    target_link_libraries(BootstrapForgeKnowledge PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeKnowledge PRIVATE cxx_std_23)
    if(MSVC)
        target_compile_options(BootstrapForgeKnowledge PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# AGX-04a.2: explicitly scoped read-only source relationship evidence.
if(WIN32)
    add_executable(BootstrapForgeRelationships src/SourceRelationshipsMain.cpp)
    target_link_libraries(BootstrapForgeRelationships PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeRelationships PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeRelationships PROPERTIES
        CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeRelationships PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# AGX-05/06: bounded advisory coordination and verification planning.
if(WIN32)
    add_executable(BootstrapForgeCoordination src/AgentCoordinationMain.cpp)
    target_link_libraries(BootstrapForgeCoordination PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeCoordination PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeCoordination PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeCoordination PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# AGX-07/08: bounded diagnostics and evidence-aware recovery, read-only.
if(WIN32)
    add_executable(BootstrapForgeRecovery src/AgentRecoveryMain.cpp)
    target_link_libraries(BootstrapForgeRecovery PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeRecovery PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeRecovery PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeRecovery PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# AGX-09: explicit workload-matched, read-only performance advice.
if(WIN32)
    add_executable(BootstrapForgePerformance src/AgentPerformanceMain.cpp)
    target_link_libraries(BootstrapForgePerformance PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgePerformance PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgePerformance PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgePerformance PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# Non-mutating legacy target-open staging-access observation.
if(WIN32)
    add_executable(BootstrapForgePreflight src/EditStagingPreflightMain.cpp)
    target_link_libraries(BootstrapForgePreflight PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgePreflight PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgePreflight PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgePreflight PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# Offline client request packaging; no transport or approval.
if(WIN32)
    add_executable(BootstrapForgeRequestPackage src/AgentRequestPackageMain.cpp)
    target_link_libraries(BootstrapForgeRequestPackage PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeRequestPackage PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeRequestPackage PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeRequestPackage PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# Standalone observation only. No protected host service activation.
if(WIN32)
    add_executable(BootstrapForgeHostPreflight src/ProtectedHostPreflightMain.cpp)
    target_link_libraries(BootstrapForgeHostPreflight PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeHostPreflight PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeHostPreflight PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeHostPreflight PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# PB-01: explicit local trusted project benchmark runner, separate from workflow advice.
if(WIN32)
    add_executable(BootstrapForgeProjectBenchmark src/ProjectBenchmarkMain.cpp)
    target_link_libraries(BootstrapForgeProjectBenchmark PRIVATE BootstrapForge.CLI.Core Psapi Pdh)
    target_compile_features(BootstrapForgeProjectBenchmark PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeProjectBenchmark PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeProjectBenchmark PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()

# ABA-01a: read-only compiler dependency observation and planner bridge.
if(WIN32)
    # Bind persisted lexical rows to the exact scanner source/header and index implementation.
    set(_bf_index_inputs
        "${CMAKE_CURRENT_SOURCE_DIR}/src/CppSymbolCandidates.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/CppSymbolCandidates.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/PersistentSourceIndex.hpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_bf_index_inputs})
    set(_bf_index_hashes "")
    foreach(_bf_input IN LISTS _bf_index_inputs)
        file(SHA256 "${_bf_input}" _bf_hash)
        string(APPEND _bf_index_hashes "${_bf_hash}")
    endforeach()
    string(SHA256 _bf_index_identity "${_bf_index_hashes}")
    add_executable(BootstrapForgeDependencyGraph src/CompilerDependencyMain.cpp)
    target_compile_definitions(BootstrapForgeDependencyGraph PRIVATE BF_PERSISTENT_SCANNER_ID="${_bf_index_identity}")
    # Same scanner identity for the native session-side persistent row bridge.
    set_source_files_properties(src/WorkspaceInspection.cpp PROPERTIES COMPILE_DEFINITIONS "BF_PERSISTENT_SCANNER_ID=\"${_bf_index_identity}\"")
    target_link_libraries(BootstrapForgeDependencyGraph PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForgeDependencyGraph PRIVATE cxx_std_23)
    set_target_properties(BootstrapForgeDependencyGraph PROPERTIES CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/CLI")
    if(MSVC)
        target_compile_options(BootstrapForgeDependencyGraph PRIVATE /W4 /permissive- /EHsc)
    endif()
endif()