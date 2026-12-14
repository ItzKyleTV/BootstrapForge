cmake_minimum_required(VERSION 3.28)

project(BootstrapForge.Infrastructure LANGUAGES CXX)

add_library(BootstrapForge.Infrastructure STATIC)

target_sources(
    BootstrapForge.Infrastructure
    PRIVATE

        #
        # Cryptography
        #

        src/Cryptography/Hashing/Blake3Hasher.cpp

        #
        # Deserialization
        #

        "src/Execution/JsonManifestDeserializer.cpp"
        src/Validation/DesiredManifestValidator.cpp

        #
        # Filesystem
        #

        src/Filesystem/ManifestFileReader.cpp
        src/Filesystem/PhysicalFilesystemScanner.cpp
        src/Filesystem/PhysicalFilesystemSnapshot.cpp

        #
        # Reconciliation preview
        #

        src/Reconciliation/ReconciliationPreview.cpp
        src/Reconciliation/LiveReconciliationPreview.cpp

        #
        # Loading
        #

        src/Loading/JsonDesiredArchitectureLoader.cpp

        #
        # Execution
        #

        src/Execution/NullExecutionBackend.cpp
        src/Execution/PhysicalExecutionBackend.cpp

        src/Generation/GenerationExecutor.cpp
        src/Generation/ExactByteReplacementPreparation.cpp
        src/Generation/ExactFileCreationIntentPreparation.cpp
        src/Generation/ExactDirectoryCreationPlanPreparation.cpp
        src/Generation/CreationRecoveryCodec.cpp
        src/Generation/RecoveryJournalCodec.cpp
        src/Generation/RecoveryJournalStore.cpp
        src/Generation/CodePackageLoader.cpp
)

target_include_directories(
    BootstrapForge.Infrastructure
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(
    BootstrapForge.Infrastructure
    PUBLIC
        BootstrapForge.Contracts
        BootstrapForge.Application
        blake3
        nlohmann_json::nlohmann_json
)

target_compile_features(
    BootstrapForge.Infrastructure
    PUBLIC
        cxx_std_23
)

if(MSVC)

    target_compile_options(
        BootstrapForge.Infrastructure
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )

else()

    target_compile_options(
        BootstrapForge.Infrastructure
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

endif()

set_target_properties(
    BootstrapForge.Infrastructure
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
)
