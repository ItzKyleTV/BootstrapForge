
cmake_minimum_required(VERSION 3.28)

project(
    BootstrapForge.Client
    VERSION 0.1.0
    DESCRIPTION "BootstrapForge desktop client."
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(
    Qt6 6.11
    REQUIRED
    COMPONENTS Core Gui Widgets
)

qt_standard_project_setup()

if(WIN32)
    get_filename_component(
        BOOTSTRAPFORGE_QT_CMAKE_DIRECTORY
        "${Qt6_DIR}"
        ABSOLUTE
    )

    get_filename_component(
        BOOTSTRAPFORGE_QT_CMAKE_PARENT
        "${BOOTSTRAPFORGE_QT_CMAKE_DIRECTORY}"
        DIRECTORY
    )

    get_filename_component(
        BOOTSTRAPFORGE_QT_LIB_DIRECTORY
        "${BOOTSTRAPFORGE_QT_CMAKE_PARENT}"
        DIRECTORY
    )

    get_filename_component(
        BOOTSTRAPFORGE_QT_PREFIX
        "${BOOTSTRAPFORGE_QT_LIB_DIRECTORY}"
        DIRECTORY
    )

    find_program(
        BOOTSTRAPFORGE_WINDEPLOYQT
        NAMES windeployqt.exe
        HINTS "${BOOTSTRAPFORGE_QT_PREFIX}/bin"
        REQUIRED
    )
endif()

add_executable(
    BootstrapForge.Client
    src/main.cpp
    resources/bootstrapforge.qrc
    resources/BootstrapForgeClient.rc

    src/Build/CMakeProjectController.cpp

    src/Editor/EditorDocument.cpp
    src/Editor/EditorManager.cpp
    src/Editor/CppSyntaxHighlighter.cpp

    src/Generation/GenerateDialog.cpp
    src/Generation/ReconciliationUpdateRunner.cpp

    src/Project/ProjectTree.cpp
    src/UI/MainWindow.cpp

    include/BootstrapForge/Client/Editor/EditorDocument.hpp
    include/BootstrapForge/Client/Editor/EditorManager.hpp
    include/BootstrapForge/Client/Editor/CppSyntaxHighlighter.hpp
    include/BootstrapForge/Client/Build/CMakeProjectController.hpp
    include/BootstrapForge/Client/Build/CTestRunArguments.hpp
    include/BootstrapForge/Client/Generation/GenerateDialog.hpp
    include/BootstrapForge/Client/Generation/ReconciliationUpdateRunner.hpp
    include/BootstrapForge/Client/Project/ProjectTree.hpp
    include/BootstrapForge/Client/UI/MainWindow.hpp
)

target_include_directories(
    BootstrapForge.Client
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources"
)

string(HEX "${Qt6_DIR}" BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX)

target_compile_definitions(
    BootstrapForge.Client
    PRIVATE
        "BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX=\"${BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX}\""
)

add_dependencies(
    BootstrapForge.Client
    BootstrapForgeCLI
)

target_link_libraries(
    BootstrapForge.Client
    PRIVATE
        BootstrapForge.Domain
        BootstrapForge.Contracts
        BootstrapForge.Application
        BootstrapForge.Engine
        BootstrapForge.Infrastructure
        BootstrapForge.Architecture
        BootstrapForge.CLI.Core
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
)

target_compile_features(
    BootstrapForge.Client
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.Client
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.Client
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.Client
    PROPERTIES
        AUTORCC ON
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Client"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(
    BootstrapForge.CTestRunArgumentsTests
    "${CMAKE_SOURCE_DIR}/Tests/src/CTestRunArgumentsTests.cpp"
    src/Build/CMakeProjectController.cpp
    include/BootstrapForge/Client/Build/CMakeProjectController.hpp
)
set(BOOTSTRAPFORGE_TEST_QT6_CMAKE_DIR [=[C:\Qt 6 SDKs\6.11.2\msvc2022_64\lib\cmake\Qt6]=])
string(HEX "${BOOTSTRAPFORGE_TEST_QT6_CMAKE_DIR}" BOOTSTRAPFORGE_TEST_QT6_CMAKE_DIR_UTF8_HEX)
target_compile_definitions(
    BootstrapForge.CTestRunArgumentsTests
    PRIVATE
        "BOOTSTRAPFORGE_QT6_CMAKE_DIR_UTF8_HEX=\"${BOOTSTRAPFORGE_TEST_QT6_CMAKE_DIR_UTF8_HEX}\""
)

target_include_directories(
    BootstrapForge.CTestRunArgumentsTests
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(
    BootstrapForge.CTestRunArgumentsTests
    PRIVATE
        Qt6::Core
)

target_compile_features(
    BootstrapForge.CTestRunArgumentsTests
    PRIVATE
        cxx_std_23
)

if(MSVC)
    target_compile_options(
        BootstrapForge.CTestRunArgumentsTests
        PRIVATE
            /W4
            /permissive-
            /EHsc
    )
else()
    target_compile_options(
        BootstrapForge.CTestRunArgumentsTests
        PRIVATE
            -Wall
            -Wextra
            -Wpedantic
    )
endif()

set_target_properties(
    BootstrapForge.CTestRunArgumentsTests
    PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        FOLDER "BootstrapForge/Tests"
)

add_test(
    NAME BootstrapForge.CTestRunArgumentsTests
    COMMAND BootstrapForge.CTestRunArgumentsTests
)
set_tests_properties(
    BootstrapForge.CTestRunArgumentsTests
    PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_RUNTIME_DLL_DIRS:BootstrapForge.CTestRunArgumentsTests>;LD_LIBRARY_PATH=path_list_prepend:$<TARGET_RUNTIME_DLL_DIRS:BootstrapForge.CTestRunArgumentsTests>"
)

if(WIN32)
    # Keep the current deployable desktop payload in a new directory so
    # legacy client-bin and bin outputs can remain intact without affecting
    # deployment checks or staged distributions.
    set_target_properties(BootstrapForge.Client PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/client-package"
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/client-symbols"
    )

    add_custom_command(
        TARGET BootstrapForge.Client
        POST_BUILD
        COMMAND
            "${BOOTSTRAPFORGE_WINDEPLOYQT}"
            "--$<LOWER_CASE:$<CONFIG>>"
            --no-translations
            # Debug builds need the debug CRT alongside the debug Qt DLLs.
            # Release builds retain the launcher-checked system runtime
            # requirement without bundling the redistributable installer.
            "$<IF:$<CONFIG:Debug>,--compiler-runtime,--no-compiler-runtime>"
            "$<TARGET_FILE:BootstrapForge.Client>"
        COMMENT "Deploying Qt runtime for BootstrapForge.Client"
        VERBATIM
    )

    add_custom_command(
        TARGET BootstrapForge.Client
        POST_BUILD
        COMMAND
            "${CMAKE_COMMAND}"
            -E
            make_directory
            "${CMAKE_SOURCE_DIR}/bin/$<CONFIG>"
        COMMAND
            "${CMAKE_COMMAND}"
            -E
            copy_directory_if_different
            "$<TARGET_FILE_DIR:BootstrapForge.Client>"
            "${CMAKE_SOURCE_DIR}/client-package/$<CONFIG>"
        COMMENT "Copying the deployed BootstrapForge application beside its root launcher"
        VERBATIM
    )

    # Preserve the existing root-bin CLI/runtime convenience paths, but
    # publish only the explicit products after their producers finish.
    # No test executables, benchmarks or PDBs are copied.
    add_custom_target(BootstrapForge.DeployTools ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_SOURCE_DIR}/bin/$<CONFIG>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:BootstrapForgeCLI>"
            "$<TARGET_FILE:BootstrapForge.Runtime>"
            "${CMAKE_SOURCE_DIR}/bin/$<CONFIG>"
        DEPENDS BootstrapForgeCLI BootstrapForge.Runtime
        COMMENT "Publishing completed BootstrapForge CLI and runtime tools"
        VERBATIM
    )
    set_target_properties(BootstrapForge.DeployTools PROPERTIES FOLDER "BootstrapForge/Client")

    add_executable(
        BootstrapForge.Launcher
        WIN32
        src/Launcher.cpp
        resources/BootstrapForgeLauncher.rc
    )

    target_include_directories(
        BootstrapForge.Launcher
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    )

    target_compile_definitions(
        BootstrapForge.Launcher
        PRIVATE
            "BOOTSTRAPFORGE_CONFIGURATION=L\"$<CONFIG>\""
    )

    target_link_libraries(
        BootstrapForge.Launcher
        PRIVATE
            shell32
    )

    target_compile_features(
        BootstrapForge.Launcher
        PRIVATE
            cxx_std_23
    )

    if(MSVC)
        target_compile_options(
            BootstrapForge.Launcher
            PRIVATE
                /W4
                /permissive-
                /EHsc
        )
    else()
        target_compile_options(
            BootstrapForge.Launcher
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
        )
    endif()

    set_target_properties(
        BootstrapForge.Launcher
        PROPERTIES
            CXX_STANDARD 23
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
            FOLDER "BootstrapForge/Client"
            OUTPUT_NAME "BootstrapForge"
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/launcher-bin"
    )

    add_dependencies(
        BootstrapForge.Launcher
        BootstrapForge.Client
    )
    # Preserve the legacy convenience launcher; qualification/package assembly
    # consumes the configuration-specific build product, never this shared copy.
    add_custom_target(BootstrapForge.DeployLauncher ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:BootstrapForge.Launcher>" "${CMAKE_SOURCE_DIR}/BootstrapForge.exe"
        DEPENDS BootstrapForge.Launcher
        VERBATIM)
    set_target_properties(BootstrapForge.DeployLauncher PROPERTIES FOLDER "BootstrapForge/Client")
endif()

# Exercise the real packaged client, not the historical shared root bin.
if(WIN32)
    add_test(NAME BootstrapForge.ClientDeploymentSmokeTests
        COMMAND "${CMAKE_COMMAND}"
            "-DCLIENT_EXECUTABLE=$<TARGET_FILE:BootstrapForge.Client>"
            "-DTEST_ROOT=${CMAKE_BINARY_DIR}/client-deployment-smoke"
            -P "${CMAKE_SOURCE_DIR}/Tests/scripts/ClientDeploymentSmokeTests.cmake")
    set_tests_properties(BootstrapForge.ClientDeploymentSmokeTests PROPERTIES TIMEOUT 60)
endif()

if(WIN32)
    add_test(NAME BootstrapForge.LauncherDeploymentTests
        COMMAND "${CMAKE_COMMAND}"
            "-DCLIENT_EXECUTABLE=$<TARGET_FILE:BootstrapForge.Client>"
            "-DLAUNCHER=$<TARGET_FILE:BootstrapForge.Launcher>"
            "-DCLI=$<TARGET_FILE:BootstrapForgeCLI>"
            "-DRUNTIME=$<TARGET_FILE:BootstrapForge.Runtime>"
            "-DCONFIGURATION=$<CONFIG>"
            "-DTEST_ROOT=${CMAKE_BINARY_DIR}/launcher-deployment"
            -P "${CMAKE_SOURCE_DIR}/Tests/scripts/LauncherDeploymentTests.cmake")
    set_tests_properties(BootstrapForge.LauncherDeploymentTests PROPERTIES TIMEOUT 75)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio 17 2022")
    find_program(BOOTSTRAPFORGE_Q17_POWERSHELL NAMES powershell.exe)
    if(NOT BOOTSTRAPFORGE_Q17_POWERSHELL)
        message(FATAL_ERROR "Build-And-Test helper regression coverage requires Windows PowerShell 5.1 (powershell.exe)")
    endif()

    get_filename_component(BOOTSTRAPFORGE_Q17_QT_ROOT "${Qt6_DIR}" DIRECTORY)
    get_filename_component(BOOTSTRAPFORGE_Q17_QT_ROOT "${BOOTSTRAPFORGE_Q17_QT_ROOT}" DIRECTORY)
    get_filename_component(BOOTSTRAPFORGE_Q17_QT_ROOT "${BOOTSTRAPFORGE_Q17_QT_ROOT}" DIRECTORY)

    add_test(NAME BootstrapForge.BuildAndTestHelperTests
        COMMAND "${BOOTSTRAPFORGE_Q17_POWERSHELL}"
            -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/Tests/scripts/BuildAndTestHelperTests.ps1"
            -Helper "${CMAKE_SOURCE_DIR}/Build-And-Test.ps1"
            -QtRoot "${BOOTSTRAPFORGE_Q17_QT_ROOT}")
    set_tests_properties(BootstrapForge.BuildAndTestHelperTests PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endif()
