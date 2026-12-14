cmake_minimum_required(VERSION 3.28)
foreach(arg CLIENT_DIR LAUNCHER CLI CONFIGURATION PACKAGE_ROOT)
    if(NOT DEFINED ${arg} OR "${${arg}}" STREQUAL "")
        message(FATAL_ERROR "Missing ${arg}")
    endif()
endforeach()
if(NOT CONFIGURATION MATCHES "^(Debug|Release)$" OR NOT IS_ABSOLUTE "${PACKAGE_ROOT}" OR EXISTS "${PACKAGE_ROOT}")
    message(FATAL_ERROR "Require a new absolute package directory and Debug/Release configuration")
endif()
file(GLOB_RECURSE payload LIST_DIRECTORIES false RELATIVE "${CLIENT_DIR}" "${CLIENT_DIR}/*")
list(LENGTH payload count)
if(count LESS 5 OR count GREATER 128)
    message(FATAL_ERROR "Unexpected payload count")
endif()
foreach(rel IN LISTS payload)
    if(NOT rel STREQUAL "BootstrapForge.Client.exe" AND NOT rel MATCHES "\\.dll$")
        message(FATAL_ERROR "Unexpected GUI payload: ${rel}")
    endif()
endforeach()
if(NOT "BootstrapForge.Client.exe" IN_LIST payload)
    message(FATAL_ERROR "Missing client")
endif()
set(client_bin "client-package/${CONFIGURATION}")
set(bin "bin/${CONFIGURATION}")
file(MAKE_DIRECTORY "${PACKAGE_ROOT}/${client_bin}" "${PACKAGE_ROOT}/${bin}")
function(stage source relative)
    if(NOT EXISTS "${source}" OR IS_DIRECTORY "${source}" OR IS_SYMLINK "${source}")
        message(FATAL_ERROR "Invalid deployment source")
    endif()
    set(dest "${PACKAGE_ROOT}/${relative}")
    if(EXISTS "${dest}")
        message(FATAL_ERROR "Duplicate deployment destination")
    endif()
    get_filename_component(parent "${dest}" DIRECTORY)
    file(MAKE_DIRECTORY "${parent}")
    file(SHA256 "${source}" before)
    file(COPY_FILE "${source}" "${dest}")
    file(SHA256 "${dest}" after)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "Copied bytes differ")
    endif()
endfunction()
foreach(rel IN LISTS payload)
    stage("${CLIENT_DIR}/${rel}" "${client_bin}/${rel}")
endforeach()
stage("${LAUNCHER}" "BootstrapForge.exe")
stage("${CLI}" "${bin}/BootstrapForgeCLI.exe")
# The legacy developer Runtime is not a release product. Its normal mode
# discovers a repository and performs physical reconciliation without the
# guarded CLI approval path. Only the isolated test harness runs its smoke mode.
if(INCLUDE_DEVELOPER_RUNTIME)
    if(NOT DEFINED RUNTIME OR "${RUNTIME}" STREQUAL "")
        message(FATAL_ERROR "Explicit developer runtime requested without executable")
    endif()
    stage("${RUNTIME}" "${bin}/BootstrapForge.Runtime.exe")
endif()
file(WRITE "${PACKAGE_ROOT}/${client_bin}/qt.conf" "[Paths]\nPrefix=.\nPlugins=.\n")
file(WRITE "${PACKAGE_ROOT}/README.txt" "Bootstrap Forge local distribution candidate (${CONFIGURATION}).\nRequires appropriate Microsoft Visual C++ x64 runtime and Windows. Debug requires developer runtimes.\nThe legacy developer runtime is excluded by default. If explicitly included, it is for local developer testing only.\nThis is not a signed installer or a redistribution-ready release. Third-party notices/licensing and clean-machine qualification remain required.\n")
file(WRITE "${PACKAGE_ROOT}/RUN-ALL-TESTS.txt" [=[Run All Tests

Prerequisites
- Windows x64 and the Microsoft Visual C++ 2015-2022 x64 Redistributable.
  The redistributable is required by the launcher and is not bundled.
- Open a configured CMake project that has registered CTest tests. Running
  BootstrapForge's own tests requires its source checkout, CMake/CTest,
  Visual Studio 2022 with MSVC v143, and Qt 6.11.2 (msvc2022_64).

Steps
1. Start BootstrapForge.exe.
2. Choose File > Open Project and select the project's source folder.
3. Choose Tests > Run All Tests.
4. Select the maximum parallel test count (1-256; the default is 1).

CTest schedules the registered tests and honors their RUN_SERIAL and
RESOURCE_LOCK properties. A larger count may finish sooner when the machine
has enough CPU and memory.
]=])
file(GLOB_RECURSE files LIST_DIRECTORIES false RELATIVE "${PACKAGE_ROOT}" "${PACKAGE_ROOT}/*")
list(SORT files)
foreach(rel IN LISTS files)
    file(SHA256 "${PACKAGE_ROOT}/${rel}" hash)
    file(APPEND "${PACKAGE_ROOT}/SHA256SUMS.txt" "${hash}  ${rel}\n")
endforeach()
message(STATUS "Staged local candidate: ${PACKAGE_ROOT}")
