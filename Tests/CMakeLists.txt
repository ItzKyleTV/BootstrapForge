add_executable(
    BootstrapForge.ReconciliationIntegrationTests
    src/ReconciliationIntegrationTests.cpp
)

target_link_libraries(
    BootstrapForge.ReconciliationIntegrationTests
    PRIVATE
        BootstrapForge.Engine
        BootstrapForge.Application
        BootstrapForge.Infrastructure
        BootstrapForge.Domain
        BootstrapForge.Contracts
)

target_compile_features(
    BootstrapForge.ReconciliationIntegrationTests
    PRIVATE
        cxx_std_23
)

if(MSVC)

    target_compile_options(
        BootstrapForge.ReconciliationIntegrationTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )

else()

    target_compile_options(
        BootstrapForge.ReconciliationIntegrationTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

endif()

set_target_properties(
    BootstrapForge.ReconciliationIntegrationTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ReconciliationIntegrationTests
    COMMAND BootstrapForge.ReconciliationIntegrationTests
)

add_executable(
    BootstrapForge.DesiredManifestValidationTests
    src/DesiredManifestValidationTests.cpp
)

target_include_directories(
    BootstrapForge.DesiredManifestValidationTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.DesiredManifestValidationTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.DesiredManifestValidationTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.DesiredManifestValidationTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.DesiredManifestValidationTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.DesiredManifestValidationTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.DesiredManifestValidationTests
    COMMAND BootstrapForge.DesiredManifestValidationTests
)

add_executable(
    BootstrapForge.PhysicalFilesystemSnapshotTests
    src/PhysicalFilesystemSnapshotTests.cpp
)

target_include_directories(
    BootstrapForge.PhysicalFilesystemSnapshotTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.PhysicalFilesystemSnapshotTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.PhysicalFilesystemSnapshotTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.PhysicalFilesystemSnapshotTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.PhysicalFilesystemSnapshotTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.PhysicalFilesystemSnapshotTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.PhysicalFilesystemSnapshotTests
    COMMAND BootstrapForge.PhysicalFilesystemSnapshotTests
)

add_executable(
    BootstrapForge.ReconciliationPreviewTests
    src/ReconciliationPreviewTests.cpp
)

target_include_directories(
    BootstrapForge.ReconciliationPreviewTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.ReconciliationPreviewTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.ReconciliationPreviewTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.ReconciliationPreviewTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.ReconciliationPreviewTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.ReconciliationPreviewTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ReconciliationPreviewTests
    COMMAND BootstrapForge.ReconciliationPreviewTests
)

add_executable(
    BootstrapForge.LiveReconciliationPreviewTests
    src/LiveReconciliationPreviewTests.cpp
)

target_include_directories(
    BootstrapForge.LiveReconciliationPreviewTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.LiveReconciliationPreviewTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.LiveReconciliationPreviewTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.LiveReconciliationPreviewTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.LiveReconciliationPreviewTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.LiveReconciliationPreviewTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.LiveReconciliationPreviewTests
    COMMAND BootstrapForge.LiveReconciliationPreviewTests
)

add_executable(
    BootstrapForge.ArchitectureParserTests
    src/ArchitectureParserTests.cpp
)

target_link_libraries(
    BootstrapForge.ArchitectureParserTests
    PRIVATE
        BootstrapForge.Architecture
)

target_compile_features(
    BootstrapForge.ArchitectureParserTests
    PRIVATE
        cxx_std_23
)

if(MSVC)

    target_compile_options(
        BootstrapForge.ArchitectureParserTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )

else()

    target_compile_options(
        BootstrapForge.ArchitectureParserTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

endif()

set_target_properties(
    BootstrapForge.ArchitectureParserTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ArchitectureParserTests
    COMMAND BootstrapForge.ArchitectureParserTests
)

add_executable(
    BootstrapForge.GenerationTests
    src/GenerationTests.cpp
)

target_include_directories(
    BootstrapForge.GenerationTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.GenerationTests
    PRIVATE
        BootstrapForge.Architecture
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.GenerationTests
    PRIVATE
        cxx_std_23
)

if(MSVC)

    target_compile_options(
        BootstrapForge.GenerationTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )

else()

    target_compile_options(
        BootstrapForge.GenerationTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )

endif()

set_target_properties(
    BootstrapForge.GenerationTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.GenerationTests
    COMMAND BootstrapForge.GenerationTests
)

add_executable(
    BootstrapForge.CodePackageTests
    src/CodePackageTests.cpp
)

target_include_directories(
    BootstrapForge.CodePackageTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.CodePackageTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.CodePackageTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.CodePackageTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.CodePackageTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.CodePackageTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.CodePackageTests
    COMMAND BootstrapForge.CodePackageTests
)

add_executable(
    BootstrapForge.RecoveryJournalTests
    src/RecoveryJournalTests.cpp
)

target_include_directories(
    BootstrapForge.RecoveryJournalTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.RecoveryJournalTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.RecoveryJournalTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.RecoveryJournalTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.RecoveryJournalTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.RecoveryJournalTests
    COMMAND BootstrapForge.RecoveryJournalTests
)

add_executable(
    BootstrapForge.CreationRecoveryCodecTests
    src/CreationRecoveryCodecTests.cpp
)

target_link_libraries(
    BootstrapForge.CreationRecoveryCodecTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.CreationRecoveryCodecTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.CreationRecoveryCodecTests
        PRIVATE
            /W4
            /utf-8
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.CreationRecoveryCodecTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.CreationRecoveryCodecTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.CreationRecoveryCodecTests
    COMMAND BootstrapForge.CreationRecoveryCodecTests
)

add_executable(
    BootstrapForge.CreationRecoveryInspectionTests
    src/CreationRecoveryInspectionTests.cpp
)

target_include_directories(
    BootstrapForge.CreationRecoveryInspectionTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.CreationRecoveryInspectionTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.CreationRecoveryInspectionTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.CreationRecoveryInspectionTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.CreationRecoveryInspectionTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.CreationRecoveryInspectionTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.CreationRecoveryInspectionTests
    COMMAND BootstrapForge.CreationRecoveryInspectionTests
)

add_executable(
    BootstrapForge.RecoveryJournalStoreTests
    src/RecoveryJournalStoreTests.cpp
)

target_include_directories(
    BootstrapForge.RecoveryJournalStoreTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.RecoveryJournalStoreTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalStoreTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.RecoveryJournalStoreTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.RecoveryJournalStoreTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.RecoveryJournalStoreTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.RecoveryJournalStoreTests
    COMMAND BootstrapForge.RecoveryJournalStoreTests
)

add_executable(
    BootstrapForge.RecoveryJournalInspectionTests
    src/RecoveryJournalInspectionTests.cpp
)

target_include_directories(
    BootstrapForge.RecoveryJournalInspectionTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.RecoveryJournalInspectionTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalInspectionTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.RecoveryJournalInspectionTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.RecoveryJournalInspectionTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.RecoveryJournalInspectionTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.RecoveryJournalInspectionTests
    COMMAND BootstrapForge.RecoveryJournalInspectionTests
)

add_executable(
    BootstrapForge.RecoveryJournalRollbackTests
    src/RecoveryJournalRollbackTests.cpp
)

target_include_directories(
    BootstrapForge.RecoveryJournalRollbackTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.RecoveryJournalRollbackTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalRollbackTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.RecoveryJournalRollbackTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.RecoveryJournalRollbackTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.RecoveryJournalRollbackTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.RecoveryJournalRollbackTests
    COMMAND BootstrapForge.RecoveryJournalRollbackTests
)

add_executable(
    BootstrapForge.RecoveryJournalExecutionTests
    src/RecoveryJournalExecutionTests.cpp
)

target_include_directories(
    BootstrapForge.RecoveryJournalExecutionTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.RecoveryJournalExecutionTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalExecutionTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.RecoveryJournalExecutionTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.RecoveryJournalExecutionTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.RecoveryJournalExecutionTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.RecoveryJournalExecutionTests
    COMMAND BootstrapForge.RecoveryJournalExecutionTests
)

add_executable(
    BootstrapForge.ExactByteReplacementPreparationTests
    src/ExactByteReplacementPreparationTests.cpp
)

target_include_directories(
    BootstrapForge.ExactByteReplacementPreparationTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.ExactByteReplacementPreparationTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.ExactByteReplacementPreparationTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.ExactByteReplacementPreparationTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.ExactByteReplacementPreparationTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.ExactByteReplacementPreparationTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ExactByteReplacementPreparationTests
    COMMAND BootstrapForge.ExactByteReplacementPreparationTests
)

add_executable(
    BootstrapForge.LiveExistingFileReplacementTests
    src/LiveExistingFileReplacementTests.cpp
)

target_include_directories(
    BootstrapForge.LiveExistingFileReplacementTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.LiveExistingFileReplacementTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.LiveExistingFileReplacementTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.LiveExistingFileReplacementTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.LiveExistingFileReplacementTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.LiveExistingFileReplacementTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.LiveExistingFileReplacementTests
    COMMAND BootstrapForge.LiveExistingFileReplacementTests
)

add_executable(
    BootstrapForge.JournaledReconciliationExecutionTests
    src/JournaledReconciliationExecutionTests.cpp
)

target_include_directories(
    BootstrapForge.JournaledReconciliationExecutionTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.JournaledReconciliationExecutionTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.JournaledReconciliationExecutionTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.JournaledReconciliationExecutionTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.JournaledReconciliationExecutionTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.JournaledReconciliationExecutionTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.JournaledReconciliationExecutionTests
    COMMAND BootstrapForge.JournaledReconciliationExecutionTests
)

add_executable(
    BootstrapForge.ExactFileCreationIntentPreparationTests
    src/ExactFileCreationIntentPreparationTests.cpp
)

target_include_directories(
    BootstrapForge.ExactFileCreationIntentPreparationTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.ExactFileCreationIntentPreparationTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.ExactFileCreationIntentPreparationTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.ExactFileCreationIntentPreparationTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.ExactFileCreationIntentPreparationTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.ExactFileCreationIntentPreparationTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ExactFileCreationIntentPreparationTests
    COMMAND BootstrapForge.ExactFileCreationIntentPreparationTests
)

add_executable(
    BootstrapForge.ExactDirectoryCreationPlanTests
    src/ExactDirectoryCreationPlanTests.cpp
)

target_link_libraries(
    BootstrapForge.ExactDirectoryCreationPlanTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.ExactDirectoryCreationPlanTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.ExactDirectoryCreationPlanTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.ExactDirectoryCreationPlanTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.ExactDirectoryCreationPlanTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.ExactDirectoryCreationPlanTests
    COMMAND BootstrapForge.ExactDirectoryCreationPlanTests
)

add_executable(
    BootstrapForge.LiveExactFileCreationIntentTests
    src/LiveExactFileCreationIntentTests.cpp
)

target_include_directories(
    BootstrapForge.LiveExactFileCreationIntentTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.LiveExactFileCreationIntentTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.LiveExactFileCreationIntentTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.LiveExactFileCreationIntentTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.LiveExactFileCreationIntentTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.LiveExactFileCreationIntentTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.LiveExactFileCreationIntentTests
    COMMAND BootstrapForge.LiveExactFileCreationIntentTests
)

add_executable(
    BootstrapForge.LiveExactDirectoryCreationBindingTests
    src/LiveExactDirectoryCreationBindingTests.cpp
)

target_include_directories(
    BootstrapForge.LiveExactDirectoryCreationBindingTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.LiveExactDirectoryCreationBindingTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.LiveExactDirectoryCreationBindingTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.LiveExactDirectoryCreationBindingTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.LiveExactDirectoryCreationBindingTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.LiveExactDirectoryCreationBindingTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.LiveExactDirectoryCreationBindingTests
    COMMAND BootstrapForge.LiveExactDirectoryCreationBindingTests
)

add_executable(
    BootstrapForge.GuardedFileCreationContractTests
    src/GuardedFileCreationContractTests.cpp
)

target_include_directories(
    BootstrapForge.GuardedFileCreationContractTests
    PRIVATE
        "${PROJECT_SOURCE_DIR}/Infrastructure/src"
)

target_link_libraries(
    BootstrapForge.GuardedFileCreationContractTests
    PRIVATE
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.GuardedFileCreationContractTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.GuardedFileCreationContractTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.GuardedFileCreationContractTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.GuardedFileCreationContractTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.GuardedFileCreationContractTests
    COMMAND BootstrapForge.GuardedFileCreationContractTests
)

add_executable(
    BootstrapForge.CLITests
    src/CLITests.cpp
    "${PROJECT_SOURCE_DIR}/Client/src/Generation/ReconciliationUpdateRunner.cpp"
)

target_include_directories(
    BootstrapForge.CLITests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/Client/include"
)

target_link_libraries(
    BootstrapForge.CLITests
    PRIVATE
        BootstrapForge.CLI.Core
)

target_compile_features(
    BootstrapForge.CLITests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.CLITests
        PRIVATE
            /W4
            /utf-8
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.CLITests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.CLITests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.CLITests
    COMMAND BootstrapForge.CLITests
)

add_executable(
    BootstrapForge.RecoveryJournalCliFixture
    src/RecoveryJournalCliFixture.cpp
)

target_link_libraries(
    BootstrapForge.RecoveryJournalCliFixture
    PRIVATE
        BootstrapForge.Application
        BootstrapForge.Infrastructure
)

target_compile_features(
    BootstrapForge.RecoveryJournalCliFixture
    PRIVATE
        cxx_std_23
)

set_target_properties(
    BootstrapForge.RecoveryJournalCliFixture
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

function(bootstrapforge_short_fixture_root name output_variable)
    if(WIN32)
        file(TO_CMAKE_PATH "$ENV{TEMP}" fixture_root)
        if(NOT IS_ABSOLUTE "${fixture_root}" OR
            NOT IS_DIRECTORY "${fixture_root}")
            message(FATAL_ERROR "An existing normal TEMP directory is required for short Windows test fixtures")
        endif()
    elseif(DEFINED ENV{TMPDIR} AND IS_DIRECTORY "$ENV{TMPDIR}")
        file(TO_CMAKE_PATH "$ENV{TMPDIR}" fixture_root)
    else()
        set(fixture_root "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    string(RANDOM LENGTH 6 ALPHABET 0123456789abcdef suffix)
    set(${output_variable} "${fixture_root}/bfq5-${name}-${suffix}" PARENT_SCOPE)
endfunction()

if(WIN32)
    add_executable(
        BootstrapForge.CLIInteractiveProcessTests
        src/CLIInteractiveProcessTests.cpp
    )

    target_compile_features(
        BootstrapForge.CLIInteractiveProcessTests
        PRIVATE
            cxx_std_23
    )

    set_target_properties(
        BootstrapForge.CLIInteractiveProcessTests
        PROPERTIES
            CXX_STANDARD 23
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
            FOLDER "BootstrapForge/Tests"
    )

    bootstrapforge_short_fixture_root(cli-interactive cliInteractiveFixtureRoot)
    add_test(
        NAME BootstrapForge.CLIInteractiveUpdateProcessTests
        COMMAND
            "${CMAKE_COMMAND}"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DPROCESS_TEST_EXECUTABLE=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            "-DTEST_ROOT=${cliInteractiveFixtureRoot}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CLIInteractiveProcessTests.cmake"
    )
endif()

bootstrapforge_short_fixture_root(cli-json cliJsonFixtureRoot)
add_test(
    NAME BootstrapForge.CLIJsonProcessTests
    COMMAND
        "${CMAKE_COMMAND}"
        "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
        "-DRECOVERY_FIXTURE_EXECUTABLE=$<TARGET_FILE:BootstrapForge.RecoveryJournalCliFixture>"
        "-DTEST_ROOT=${cliJsonFixtureRoot}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CLIJsonProcessTests.cmake"
)

if(WIN32)
    add_test(
        NAME BootstrapForge.AgentWorkflowSmoke
        COMMAND
            "${CMAKE_COMMAND}"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-workflow-smoke"
            "-DPROCESS_TEST_EXECUTABLE=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentWorkflowSmoke.cmake"
    )
endif()

find_package(Threads REQUIRED)
add_executable(BootstrapForge.DelegatedEditAuthorityTests src/DelegatedEditAuthorityTests.cpp)
target_link_libraries(BootstrapForge.DelegatedEditAuthorityTests PRIVATE BootstrapForge.CLI.Core Threads::Threads)
target_compile_features(BootstrapForge.DelegatedEditAuthorityTests PRIVATE cxx_std_23)
set_target_properties(BootstrapForge.DelegatedEditAuthorityTests PROPERTIES
    CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/Tests")
add_test(NAME BootstrapForge.DelegatedEditAuthorityTests COMMAND BootstrapForge.DelegatedEditAuthorityTests)

if(WIN32)
    add_executable(BootstrapForge.AgentPersistentLedgerTests src/AgentPersistentLedgerTests.cpp)
    target_link_libraries(BootstrapForge.AgentPersistentLedgerTests PRIVATE BootstrapForge.CLI.Core Threads::Threads)
    target_compile_features(BootstrapForge.AgentPersistentLedgerTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.AgentPersistentLedgerTests
        COMMAND "${CMAKE_COMMAND}"
            "-DTEST_EXECUTABLE=$<TARGET_FILE:BootstrapForge.AgentPersistentLedgerTests>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-persistent-ledger"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentPersistentLedgerTests.cmake")
endif()

add_executable(BootstrapForge.AgentRequestCodecTests src/AgentRequestCodecTests.cpp)
target_link_libraries(BootstrapForge.AgentRequestCodecTests PRIVATE BootstrapForge.CLI.Core)
target_compile_features(BootstrapForge.AgentRequestCodecTests PRIVATE cxx_std_23)
add_test(NAME BootstrapForge.AgentRequestCodecTests COMMAND BootstrapForge.AgentRequestCodecTests)

if(WIN32)
    add_executable(BootstrapForge.AgentStorageQualificationTests src/AgentStorageQualificationTests.cpp)
    target_link_libraries(BootstrapForge.AgentStorageQualificationTests PRIVATE BootstrapForge.CLI.Core Advapi32)
    target_compile_features(BootstrapForge.AgentStorageQualificationTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.AgentStorageQualificationTests
        COMMAND "${CMAKE_COMMAND}"
            "-DTEST_EXECUTABLE=$<TARGET_FILE:BootstrapForge.AgentStorageQualificationTests>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-storage-qualification"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentStorageQualificationTests.cmake")
endif()

# OPT-11: explicit benchmark target; never part of ALL or ordinary CTest.
if(WIN32 AND MSVC)
    add_executable(BootstrapForge.AgentWorkflowBenchmarks EXCLUDE_FROM_ALL
        src/AgentWorkflowBenchmarks.cpp)
    target_link_libraries(BootstrapForge.AgentWorkflowBenchmarks PRIVATE nlohmann_json::nlohmann_json Psapi)
    target_compile_features(BootstrapForge.AgentWorkflowBenchmarks PRIVATE cxx_std_23)
    target_compile_definitions(BootstrapForge.AgentWorkflowBenchmarks PRIVATE BF_BENCH_CONFIG="$<CONFIG>")
    target_compile_options(BootstrapForge.AgentWorkflowBenchmarks PRIVATE /W4 /permissive- /EHsc)
    set_target_properties(BootstrapForge.AgentWorkflowBenchmarks PROPERTIES
        CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF FOLDER "BootstrapForge/Tests")
    add_custom_target(BootstrapForge.RunBenchmarks
        COMMAND $<TARGET_FILE:BootstrapForge.AgentWorkflowBenchmarks> $<TARGET_FILE:BootstrapForgeCLI> 7
        DEPENDS BootstrapForge.AgentWorkflowBenchmarks BootstrapForgeCLI
        USES_TERMINAL VERBATIM)
endif()

# REF-12: qualify actual dedicated child watchdog behavior.
if(WIN32)
    add_executable(BootstrapForge.InspectionSessionProcessTests src/InspectionSessionProcessTests.cpp)
    target_link_libraries(BootstrapForge.InspectionSessionProcessTests PRIVATE BootstrapForge.CLI.Core nlohmann_json::nlohmann_json)
    target_compile_features(BootstrapForge.InspectionSessionProcessTests PRIVATE cxx_std_23)
    add_dependencies(BootstrapForge.InspectionSessionProcessTests BootstrapForgeInspectionAdapter)
    add_test(NAME BootstrapForge.InspectionSessionProcessTests
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DPROCESS_TEST_EXECUTABLE=$<TARGET_FILE:BootstrapForge.InspectionSessionProcessTests>"
            "-DADAPTER_EXECUTABLE=$<TARGET_FILE:BootstrapForgeInspectionAdapter>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/inspection-session-process"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/InspectionSessionProcessTests.cmake")
    set_tests_properties(BootstrapForge.InspectionSessionProcessTests PROPERTIES TIMEOUT 65)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.ProjectKnowledgeTests
        COMMAND "${CMAKE_COMMAND}"
            "-DKNOWLEDGE_EXECUTABLE=$<TARGET_FILE:BootstrapForgeKnowledge>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/project-knowledge"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ProjectKnowledgeTests.cmake")
    set_tests_properties(BootstrapForge.ProjectKnowledgeTests PROPERTIES TIMEOUT 60)
endif()

# AGX-04a: lexical include candidates; not build dependency evidence.
add_executable(BootstrapForge.CppIncludeCandidateTests src/CppIncludeCandidateTests.cpp)
target_link_libraries(BootstrapForge.CppIncludeCandidateTests PRIVATE BootstrapForge.CLI.Core)
target_compile_features(BootstrapForge.CppIncludeCandidateTests PRIVATE cxx_std_23)
add_test(NAME BootstrapForge.CppIncludeCandidateTests COMMAND BootstrapForge.CppIncludeCandidateTests)

if(WIN32)
    add_test(NAME BootstrapForge.SourceRelationshipsTests
        COMMAND "${CMAKE_COMMAND}"
            "-DRELATIONSHIPS_EXECUTABLE=$<TARGET_FILE:BootstrapForgeRelationships>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/source-relationships"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/SourceRelationshipsTests.cmake")
    set_tests_properties(BootstrapForge.SourceRelationshipsTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.AgentCoordinationTests
        COMMAND "${CMAKE_COMMAND}"
            "-DCOORDINATION_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCoordination>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-coordination"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentCoordinationTests.cmake")
    set_tests_properties(BootstrapForge.AgentCoordinationTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.AgentRecoveryTests
        COMMAND "${CMAKE_COMMAND}"
            "-DRECOVERY_EXECUTABLE=$<TARGET_FILE:BootstrapForgeRecovery>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-recovery"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentRecoveryTests.cmake")
    set_tests_properties(BootstrapForge.AgentRecoveryTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.AgentPerformanceTests
        COMMAND "${CMAKE_COMMAND}"
            "-DPERFORMANCE_EXECUTABLE=$<TARGET_FILE:BootstrapForgePerformance>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-performance"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentPerformanceTests.cmake")
    set_tests_properties(BootstrapForge.AgentPerformanceTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.EditStagingPreflightTests
        COMMAND "${CMAKE_COMMAND}"
            "-DPREFLIGHT_EXECUTABLE=$<TARGET_FILE:BootstrapForgePreflight>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/edit-staging-preflight"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/EditStagingPreflightTests.cmake")
    set_tests_properties(BootstrapForge.EditStagingPreflightTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.AgentRequestPackageTests
        COMMAND "${CMAKE_COMMAND}"
            "-DPACKAGE_EXECUTABLE=$<TARGET_FILE:BootstrapForgeRequestPackage>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/agent-request-package"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentRequestPackageTests.cmake")
    set_tests_properties(BootstrapForge.AgentRequestPackageTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_executable(BootstrapForge.AgentProtectedHostConfigurationTests src/AgentProtectedHostConfigurationTests.cpp)
    target_link_libraries(BootstrapForge.AgentProtectedHostConfigurationTests PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForge.AgentProtectedHostConfigurationTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.AgentProtectedHostConfigurationTests COMMAND BootstrapForge.AgentProtectedHostConfigurationTests)
    set_tests_properties(BootstrapForge.AgentProtectedHostConfigurationTests PROPERTIES TIMEOUT 30)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.ProtectedHostPreflightTests
        COMMAND "${CMAKE_COMMAND}"
            "-DPREFLIGHT_EXECUTABLE=$<TARGET_FILE:BootstrapForgeHostPreflight>"
            "-DCLI_EXECUTABLE=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/protected-host-preflight"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ProtectedHostPreflightTests.cmake")
    set_tests_properties(BootstrapForge.ProtectedHostPreflightTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.RuntimeDeploymentSmokeTests
        COMMAND "${CMAKE_COMMAND}"
            "-DRUNTIME=$<TARGET_FILE:BootstrapForge.Runtime>"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/runtime-deployment-smoke"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/RuntimeDeploymentSmokeTests.cmake")
    set_tests_properties(BootstrapForge.RuntimeDeploymentSmokeTests PROPERTIES TIMEOUT 60)
endif()

# Native manifest-file readers compare pinned ancestor metadata before and after
# reading. Other fixture creation/removal in shared ancestors (including TEMP)
# may deliberately produce unstable_input. Serialize these manifest-sensitive
# suites within one CTest invocation; retain parallelism for other suites.
# This does not coordinate separate CTest invocations or external processes.
# Do not retry or relax the production validator to conceal these refusals.
if(WIN32)
    set_tests_properties(
        BootstrapForge.DesiredManifestValidationTests
        BootstrapForge.CLITests
        BootstrapForge.CLIInteractiveUpdateProcessTests
        BootstrapForge.CLIJsonProcessTests
        PROPERTIES RUN_SERIAL TRUE
    )
endif()

# Owner-only exact review projection, no authority or transport.
add_executable(BootstrapForge.OwnerReviewEvidenceTests src/OwnerReviewEvidenceTests.cpp)
target_link_libraries(BootstrapForge.OwnerReviewEvidenceTests PRIVATE BootstrapForge.CLI.Core)
target_compile_features(BootstrapForge.OwnerReviewEvidenceTests PRIVATE cxx_std_23)
add_test(NAME BootstrapForge.OwnerReviewEvidenceTests COMMAND BootstrapForge.OwnerReviewEvidenceTests)

# Owner-selected bounded approval mode, no service activation.
add_executable(BootstrapForge.OwnerApprovalPolicyTests src/OwnerApprovalPolicyTests.cpp)
target_link_libraries(BootstrapForge.OwnerApprovalPolicyTests PRIVATE BootstrapForge.CLI.Core)
target_compile_features(BootstrapForge.OwnerApprovalPolicyTests PRIVATE cxx_std_23)
add_test(NAME BootstrapForge.OwnerApprovalPolicyTests COMMAND BootstrapForge.OwnerApprovalPolicyTests)

# Trusted launcher binding and revocable one-attempt review session.
if(WIN32)
    add_executable(BootstrapForge.OwnerPolicyHostLaunchTests src/OwnerPolicyHostLaunchTests.cpp)
    target_link_libraries(BootstrapForge.OwnerPolicyHostLaunchTests PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForge.OwnerPolicyHostLaunchTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.OwnerPolicyHostLaunchTests COMMAND BootstrapForge.OwnerPolicyHostLaunchTests)
endif()

# Non-mutating retained process and pipe identity qualification.
if(WIN32)
    add_executable(BootstrapForge.RetainedProcessObservationTests src/RetainedProcessObservationTests.cpp)
    target_link_libraries(BootstrapForge.RetainedProcessObservationTests PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForge.RetainedProcessObservationTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.RetainedProcessObservationTests COMMAND BootstrapForge.RetainedProcessObservationTests)
endif()

# Separate-process read-only identity fixture; no agent or edit dispatch.
if(WIN32)
    add_executable(BootstrapForge.SeparateProcessIdentityTests src/SeparateProcessIdentityTests.cpp)
    target_link_libraries(BootstrapForge.SeparateProcessIdentityTests PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForge.SeparateProcessIdentityTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.SeparateProcessIdentityTests COMMAND BootstrapForge.SeparateProcessIdentityTests)
    set_tests_properties(BootstrapForge.SeparateProcessIdentityTests PROPERTIES TIMEOUT 30)
endif()

# Explicit restricted handle inheritance to a disposable same-account child.
if(WIN32)
    add_executable(BootstrapForge.RestrictedHandleInheritanceTests src/RestrictedHandleInheritanceTests.cpp)
    target_link_libraries(BootstrapForge.RestrictedHandleInheritanceTests PRIVATE BootstrapForge.CLI.Core)
    target_compile_features(BootstrapForge.RestrictedHandleInheritanceTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.RestrictedHandleInheritanceTests COMMAND BootstrapForge.RestrictedHandleInheritanceTests)
    set_tests_properties(BootstrapForge.RestrictedHandleInheritanceTests PROPERTIES TIMEOUT 15)
endif()

# Read-only retained primary-token account and session qualification.
if(WIN32)
    add_executable(BootstrapForge.RetainedProcessAccountTests src/RetainedProcessAccountTests.cpp)
    target_link_libraries(BootstrapForge.RetainedProcessAccountTests PRIVATE BootstrapForge.CLI.Core Advapi32)
    target_compile_features(BootstrapForge.RetainedProcessAccountTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.RetainedProcessAccountTests COMMAND BootstrapForge.RetainedProcessAccountTests)
    set_tests_properties(BootstrapForge.RetainedProcessAccountTests PROPERTIES TIMEOUT 15)
endif()

# Read-only launch identity and distinct-account observation checks.
if(WIN32)
    add_executable(BootstrapForge.RetainedLaunchIdentityTests src/RetainedLaunchIdentityTests.cpp)
    target_link_libraries(BootstrapForge.RetainedLaunchIdentityTests PRIVATE BootstrapForge.CLI.Core Advapi32)
    target_compile_features(BootstrapForge.RetainedLaunchIdentityTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.RetainedLaunchIdentityTests COMMAND BootstrapForge.RetainedLaunchIdentityTests)
    set_tests_properties(BootstrapForge.RetainedLaunchIdentityTests PROPERTIES TIMEOUT 15)
endif()

# PB-01: controlled local child benchmark fixtures.
if(WIN32)
    add_executable(BootstrapForge.ProjectBenchmarkGpuFixture EXCLUDE_FROM_ALL src/ProjectBenchmarkGpuFixture.cpp)
    target_link_libraries(BootstrapForge.ProjectBenchmarkGpuFixture PRIVATE d3d11 dxgi)
    target_compile_features(BootstrapForge.ProjectBenchmarkGpuFixture PRIVATE cxx_std_23)
    add_executable(BootstrapForge.ProjectBenchmarkFixture src/ProjectBenchmarkFixture.cpp)
    add_executable(BootstrapForge.ProjectBenchmarkAlternate src/ProjectBenchmarkFixture.cpp)
    target_compile_definitions(BootstrapForge.ProjectBenchmarkAlternate PRIVATE BF_BENCH_ALTERNATE)
    foreach(target BootstrapForge.ProjectBenchmarkFixture BootstrapForge.ProjectBenchmarkAlternate)
        target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/CLI/include")
        target_compile_features(${target} PRIVATE cxx_std_23)
    endforeach()
    add_executable(BootstrapForge.ProjectBenchmarkRegionTests src/ProjectBenchmarkRegionTests.cpp)
    target_include_directories(BootstrapForge.ProjectBenchmarkRegionTests PRIVATE "${CMAKE_SOURCE_DIR}/CLI/include")
    target_link_libraries(BootstrapForge.ProjectBenchmarkRegionTests PRIVATE nlohmann_json::nlohmann_json)
    target_compile_features(BootstrapForge.ProjectBenchmarkRegionTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.ProjectBenchmarkRegionTests COMMAND BootstrapForge.ProjectBenchmarkRegionTests)
    add_executable(BootstrapForge.ProjectBenchmarkRegionFixture EXCLUDE_FROM_ALL src/ProjectBenchmarkRegionFixture.cpp)
    target_include_directories(BootstrapForge.ProjectBenchmarkRegionFixture PRIVATE "${CMAKE_SOURCE_DIR}/CLI/include")
    target_compile_features(BootstrapForge.ProjectBenchmarkRegionFixture PRIVATE cxx_std_23)
    add_executable(BootstrapForge.ProjectBenchmarkEmitterTests src/ProjectBenchmarkEmitterTests.cpp)
    target_include_directories(BootstrapForge.ProjectBenchmarkEmitterTests PRIVATE "${CMAKE_SOURCE_DIR}/CLI/include")
    target_link_libraries(BootstrapForge.ProjectBenchmarkEmitterTests PRIVATE nlohmann_json::nlohmann_json)
    target_compile_features(BootstrapForge.ProjectBenchmarkEmitterTests PRIVATE cxx_std_23)
    add_test(NAME BootstrapForge.ProjectBenchmarkEmitterTests COMMAND BootstrapForge.ProjectBenchmarkEmitterTests)
    add_test(NAME BootstrapForge.ProjectBenchmarkTests
        COMMAND "${CMAKE_COMMAND}"
            "-DRUNNER=$<TARGET_FILE:BootstrapForgeProjectBenchmark>"
            "-DBASE=$<TARGET_FILE:BootstrapForge.ProjectBenchmarkFixture>"
            "-DCAND=$<TARGET_FILE:BootstrapForge.ProjectBenchmarkAlternate>"
            "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DCONFIG=$<CONFIG>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ProjectBenchmarkTests.cmake")
    set_tests_properties(BootstrapForge.ProjectBenchmarkTests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.CompilerDependencyTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CompilerDependencyTests.cmake")
    set_tests_properties(BootstrapForge.CompilerDependencyTests PROPERTIES TIMEOUT 30)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.CompilerIncludeProbeTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DCAPTURE=${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CompilerIncludeProbeTests.cmake")
    set_tests_properties(BootstrapForge.CompilerIncludeProbeTests PROPERTIES TIMEOUT 120)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.ManagedCMakeSourcesTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ManagedCMakeSourcesTests.cmake")
    set_tests_properties(BootstrapForge.ManagedCMakeSourcesTests PROPERTIES TIMEOUT 120)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.ManagedCMakeNestedTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ManagedCMakeNestedTests.cmake")
    set_tests_properties(BootstrapForge.ManagedCMakeNestedTests PROPERTIES TIMEOUT 120)
endif()
if(WIN32)
    add_test(NAME BootstrapForge.WorkspaceChangeSnapshotsTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/WorkspaceChangeSnapshotsTests.cmake")
    set_tests_properties(BootstrapForge.WorkspaceChangeSnapshotsTests PROPERTIES TIMEOUT 60)
endif()
if(WIN32)
    add_test(NAME BootstrapForge.WorkspaceChangeCoordinationTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/WorkspaceChangeCoordinationTests.cmake")
    set_tests_properties(BootstrapForge.WorkspaceChangeCoordinationTests PROPERTIES TIMEOUT 60)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.CoordinatedBuildPlanTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DCAPTURE=${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CoordinatedBuildPlanTests.cmake")
    set_tests_properties(BootstrapForge.CoordinatedBuildPlanTests PROPERTIES TIMEOUT 120)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.CoordinatedBuildExecutionTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DCAPTURE=${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CoordinatedBuildExecutionTests.cmake")
    set_tests_properties(BootstrapForge.CoordinatedBuildExecutionTests PROPERTIES TIMEOUT 120)
endif()
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    bootstrapforge_short_fixture_root(mce managedCMakeExecutionFixtureRoot)
    add_test(NAME BootstrapForge.ManagedCMakeExecutionTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${managedCMakeExecutionFixtureRoot}"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ManagedCMakeExecutionTests.cmake")
    set_tests_properties(BootstrapForge.ManagedCMakeExecutionTests PROPERTIES TIMEOUT 120)
endif()
# WA-08b.1: read-only task adapters and separately approved disposable journal.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.AgentTaskEvidenceTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            "-DBENCHMARK=$<TARGET_FILE:BootstrapForgeProjectBenchmark>"
            "-DBASE=$<TARGET_FILE:BootstrapForge.ProjectBenchmarkFixture>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentTaskEvidenceTests.cmake")
    set_tests_properties(BootstrapForge.AgentTaskEvidenceTests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

# WA-09a: actual foreground task, bounded incremental observations and exact terminal receipt.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.AgentTaskObservationTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentTaskObservationTests.ps1"
            -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Benchmark "$<TARGET_FILE:BootstrapForgeProjectBenchmark>"
            -Base "$<TARGET_FILE:BootstrapForge.ProjectBenchmarkFixture>"
            -Alternate "$<TARGET_FILE:BootstrapForge.ProjectBenchmarkAlternate>")
    set_tests_properties(BootstrapForge.AgentTaskObservationTests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

# WA-10a: read-only incremental qualification receipts and exact observation evidence.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.AgentQualificationTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentQualificationTests.ps1"
            -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Benchmark "$<TARGET_FILE:BootstrapForgeProjectBenchmark>"
            -Base "$<TARGET_FILE:BootstrapForge.ProjectBenchmarkFixture>"
            -Alternate "$<TARGET_FILE:BootstrapForge.ProjectBenchmarkAlternate>")
    set_tests_properties(BootstrapForge.AgentQualificationTests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

# WA-13: native revision-safe checkpoint preparation and immutable publication.
if(WIN32)
    add_test(NAME BootstrapForge.AgentRecoveryCheckpointTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentRecoveryCheckpointTests.ps1"
            -Recovery "$<TARGET_FILE:BootstrapForgeRecovery>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>")
    set_tests_properties(BootstrapForge.AgentRecoveryCheckpointTests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME BootstrapForge.AgentHandoffTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentHandoffTests.ps1"
            -Recovery "$<TARGET_FILE:BootstrapForgeRecovery>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>")
    set_tests_properties(BootstrapForge.AgentHandoffTests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

# WA-12a: native multi-file proposal, review, journal apply and rollback.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.AgentEditPreparationTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentEditPreparationTests.ps1"
            -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Process "$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>")
    set_tests_properties(BootstrapForge.AgentEditPreparationTests PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

# WA11: persistent source index, actual native capture and paired comparison.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.PersistentSourceIndexTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/PersistentSourceIndexTests.ps1"
            -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -CMake "${CMAKE_COMMAND}"
            -Capture "${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake")
    set_tests_properties(BootstrapForge.PersistentSourceIndexTests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

# WA-15: independent actual coordinated-build scheduling sample fixture.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.AdaptiveScheduleTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>" "-DWORKSPACE=${CMAKE_CURRENT_BINARY_DIR}"
            "-DCAPTURE=${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake"
            -DSCHEDULE_ONLY=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/CoordinatedBuildExecutionTests.cmake")
    set_tests_properties(BootstrapForge.AdaptiveScheduleTests PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
endif()

# WA-17 integrated equivalence and paired local workflow measurements.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.IntegratedWorkflowTests
        COMMAND "${CMAKE_COMMAND}" "-DGRAPH=$<TARGET_FILE:BootstrapForgeDependencyGraph>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DPROCESS_TEST=$<TARGET_FILE:BootstrapForge.CLIInteractiveProcessTests>"
            "-DBENCHMARK=$<TARGET_FILE:BootstrapForgeProjectBenchmark>"
            "-DBASE=$<TARGET_FILE:BootstrapForge.ProjectBenchmarkFixture>"
            -DWA17_INTEGRATED_ONLY=ON -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/AgentTaskEvidenceTests.cmake")
    set_tests_properties(BootstrapForge.IntegratedWorkflowTests PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
endif()

# WA21a: actual selected build-artifact integrity, including disposable stale/recovery fixtures.
if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.BuildArtifactAuditTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/BuildArtifactAuditTests.ps1"
            -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>" -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -CMake "${CMAKE_COMMAND}" -Capture "${CMAKE_SOURCE_DIR}/cmake/CompilerDependencyCapture.cmake"
            -Evidence "${CMAKE_CURRENT_BINARY_DIR}/artifact-audit-$<CONFIG>")
    set_tests_properties(BootstrapForge.BuildArtifactAuditTests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.ContentKeyInvalidationTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ContentKeyInvalidationTests.ps1"
            -CMake "${CMAKE_COMMAND}" -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Helper "${CMAKE_SOURCE_DIR}/cmake/ContentKeyInvalidation.cmake"
            -Evidence "${CMAKE_CURRENT_BINARY_DIR}/content-key-$<CONFIG>")
    set_tests_properties(BootstrapForge.ContentKeyInvalidationTests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.DebugArtifactIdentityTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/DebugArtifactIdentityTests.ps1"
            -CMake "${CMAKE_COMMAND}" -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>" -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Evidence "${CMAKE_CURRENT_BINARY_DIR}/debug-identity-$<CONFIG>")
    set_tests_properties(BootstrapForge.DebugArtifactIdentityTests PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.TestTelemetryTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/TestTelemetryTests.ps1"
            -CMake "${CMAKE_COMMAND}" -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>" -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Evidence "${CMAKE_CURRENT_BINARY_DIR}/test-telemetry-$<CONFIG>")
    set_tests_properties(BootstrapForge.TestTelemetryTests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    add_test(NAME BootstrapForge.FreshBuildTelemetryTests
        COMMAND powershell.exe -NoProfile -ExecutionPolicy RemoteSigned
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/FreshBuildTelemetryTests.ps1"
            -CMake "${CMAKE_COMMAND}" -Graph "$<TARGET_FILE:BootstrapForgeDependencyGraph>" -Cli "$<TARGET_FILE:BootstrapForgeCLI>"
            -Evidence "${CMAKE_CURRENT_BINARY_DIR}/fresh-build-telemetry-$<CONFIG>")
    set_tests_properties(BootstrapForge.FreshBuildTelemetryTests PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
endif()
