cmake_minimum_required(VERSION 3.28)
# CTest supplies the actual executable, exposing its dependency to the
# build planner. Retain CLIENT_DIR for older explicit manual invocations.
if(DEFINED CLIENT_EXECUTABLE)
    get_filename_component(client_name "${CLIENT_EXECUTABLE}" NAME)
    if(NOT IS_ABSOLUTE "${CLIENT_EXECUTABLE}" OR
       NOT client_name STREQUAL "BootstrapForge.Client.exe" OR
       NOT EXISTS "${CLIENT_EXECUTABLE}" OR IS_DIRECTORY "${CLIENT_EXECUTABLE}")
        message(FATAL_ERROR "Invalid client executable")
    endif()
    get_filename_component(client_dir "${CLIENT_EXECUTABLE}" DIRECTORY)
    if(DEFINED CLIENT_DIR AND NOT CLIENT_DIR STREQUAL client_dir)
        message(FATAL_ERROR "Conflicting client directory")
    endif()
    set(CLIENT_DIR "${client_dir}")
endif()
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef suffix)
set(PACKAGE_ROOT "${TEST_ROOT}-${suffix} with spaces")
set(INCLUDE_DEVELOPER_RUNTIME OFF)
include("${CMAKE_CURRENT_LIST_DIR}/StageClientDistribution.cmake")
if(EXISTS "${PACKAGE_ROOT}/bin/${CONFIGURATION}/BootstrapForge.Runtime.exe" OR
   EXISTS "${PACKAGE_ROOT}/client-package/${CONFIGURATION}/BootstrapForge.Runtime.exe")
    message(FATAL_ERROR "Developer runtime leaked into the default distribution")
endif()
set(default_package_root "${PACKAGE_ROOT}")
string(RANDOM LENGTH 8 ALPHABET 0123456789abcdef runtime_suffix)
set(PACKAGE_ROOT "${TEST_ROOT}-${runtime_suffix}-developer-runtime")
set(INCLUDE_DEVELOPER_RUNTIME ON)
include("${CMAKE_CURRENT_LIST_DIR}/StageClientDistribution.cmake")
if(NOT EXISTS "${PACKAGE_ROOT}/bin/${CONFIGURATION}/BootstrapForge.Runtime.exe" OR
   EXISTS "${PACKAGE_ROOT}/client-package/${CONFIGURATION}/BootstrapForge.Runtime.exe")
    message(FATAL_ERROR "Explicit developer runtime must be staged only in bin/<configuration>")
endif()
set(PACKAGE_ROOT "${default_package_root}")
function(smoke expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        --unset=QT_PLUGIN_PATH --unset=QT_QPA_PLATFORM_PLUGIN_PATH --unset=QT_QPA_PLATFORM
        --unset=QML2_IMPORT_PATH --unset=QML_IMPORT_PATH
        "PATH=$ENV{SystemRoot}/System32"
        "${PACKAGE_ROOT}/BootstrapForge.exe" --startup-smoke
        WORKING_DIRECTORY "${TEST_ROOT}-cwd"
        RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 30)
    if(NOT code STREQUAL "${expected}")
        message(FATAL_ERROR "Launcher expected ${expected} got ${code}: ${out} ${err}")
    endif()
endfunction()
file(MAKE_DIRECTORY "${TEST_ROOT}-cwd")
smoke(0)
# Negative case in a separate fixture; never alter the qualified package.
set(positive "${PACKAGE_ROOT}")
set(PACKAGE_ROOT "${TEST_ROOT}-${suffix}-missing")
file(MAKE_DIRECTORY "${PACKAGE_ROOT}")
file(COPY_FILE "${LAUNCHER}" "${PACKAGE_ROOT}/BootstrapForge.exe")
smoke(2)
set(PACKAGE_ROOT "${positive}")
file(STRINGS "${PACKAGE_ROOT}/SHA256SUMS.txt" lines)
foreach(line IN LISTS lines)
    if(NOT line MATCHES "^([0-9a-f]+)  (.+)$")
        message(FATAL_ERROR "Malformed manifest")
    endif()
    set(expected "${CMAKE_MATCH_1}")
    set(rel "${CMAKE_MATCH_2}")
    file(SHA256 "${PACKAGE_ROOT}/${rel}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Package changed")
    endif()
endforeach()
message(STATUS "Launcher startup and missing-client refusal passed")
