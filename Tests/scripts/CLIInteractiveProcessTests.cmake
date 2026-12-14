if(NOT DEFINED CLI_EXECUTABLE OR NOT DEFINED PROCESS_TEST_EXECUTABLE OR
    NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "CLI_EXECUTABLE, PROCESS_TEST_EXECUTABLE, and TEST_ROOT are required")
endif()

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef test_id)
set(root "${TEST_ROOT}-${test_id}")
set(workspace "${root}/workspace")
set(manifest "${root}/manifest.json")
set(journal_directory "${workspace}/.bootstrapforge/journals")
file(MAKE_DIRECTORY "${journal_directory}")
file(WRITE "${workspace}/a.txt" "old A")
file(WRITE "${workspace}/B.txt" "old B")
file(WRITE "${manifest}"
    [=[{"version":1,"resources":[{"id":"a","path":"/a.txt","kind":"file","content":"new A"},{"id":"b","path":"/B.txt","kind":"file","content":"new B"}],"relationships":[]}]=])

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${workspace}" --manifest-file "${manifest}"
        --review-updates --json
    RESULT_VARIABLE preview_exit
    OUTPUT_VARIABLE preview_output
    ERROR_VARIABLE preview_error
)
if(NOT preview_exit EQUAL 0)
    message(FATAL_ERROR "Interactive process fixture review failed: ${preview_error}\n${preview_output}")
endif()
string(JSON preview_status ERROR_VARIABLE preview_json_error GET "${preview_output}" status)
string(JSON update_status ERROR_VARIABLE update_json_error GET
    "${preview_output}" reconciliationPreview updateBatchReview status)
string(JSON update_count ERROR_VARIABLE update_count_error LENGTH
    "${preview_output}" reconciliationPreview updateBatchReview orderedTargets)
string(JSON raw_hash ERROR_VARIABLE raw_error GET
    "${preview_output}" reconciliationPreview updateBatchReview rawManifestBlake3)
string(JSON c2_hash ERROR_VARIABLE c2_error GET
    "${preview_output}" reconciliationPreview updateBatchReview c2SemanticFingerprint)
string(JSON d1_hash ERROR_VARIABLE d1_error GET
    "${preview_output}" reconciliationPreview updateBatchReview d1BatchBlake3)
if(preview_json_error OR update_json_error OR update_count_error OR
    raw_error OR c2_error OR d1_error OR
    NOT preview_status STREQUAL "success" OR
    NOT update_status STREQUAL "ready" OR NOT update_count EQUAL 2)
    message(FATAL_ERROR "Interactive fixture did not produce two ready update targets: ${preview_output}")
endif()

set(success_stdout "${root}/success.stdout.json")
set(success_stderr "${root}/success.stderr.txt")
execute_process(
    COMMAND "${PROCESS_TEST_EXECUTABLE}" success
        "${CLI_EXECUTABLE}" "${workspace}" "${manifest}" interactive.bfjournal
        "${raw_hash}" "${c2_hash}" "${d1_hash}" "${success_stdout}" "${success_stderr}"
    RESULT_VARIABLE interactive_process_exit
    OUTPUT_VARIABLE interactive_process_output
    ERROR_VARIABLE interactive_process_error
)
if(NOT interactive_process_exit STREQUAL "0")
    message(FATAL_ERROR "Interactive console update process failed: ${interactive_process_output}\n${interactive_process_error}")
endif()
file(READ "${success_stdout}" success_report)
string(JSON success_status ERROR_VARIABLE success_json_error GET "${success_report}" status)
string(JSON success_changed ERROR_VARIABLE success_changed_error GET
    "${success_report}" workspaceChanged)
if(success_json_error OR success_changed_error OR
    NOT success_status STREQUAL "success" OR NOT success_changed)
    message(FATAL_ERROR "Console-approved update did not report successful mutation: ${success_report}")
endif()
file(READ "${workspace}/a.txt" updated_a)
file(READ "${workspace}/B.txt" updated_b)
file(GLOB retained_journals LIST_DIRECTORIES FALSE "${journal_directory}/*.bfjournal")
list(LENGTH retained_journals retained_journal_count)
if(NOT updated_a STREQUAL "new A" OR NOT updated_b STREQUAL "new B" OR
    NOT retained_journal_count EQUAL 1)
    message(FATAL_ERROR "Console-approved update did not retain the two exact updates and one journal")
endif()

set(redirected_workspace "${root}/must-not-be-opened")
set(redirected_manifest "${root}/must-not-be-read.json")
set(redirected_stdout "${root}/redirected.stdout.json")
set(redirected_stderr "${root}/redirected.stderr.txt")
execute_process(
    COMMAND "${PROCESS_TEST_EXECUTABLE}" redirected-stderr
        "${CLI_EXECUTABLE}" "${redirected_workspace}" "${redirected_manifest}"
        unused.bfjournal "${raw_hash}" "${c2_hash}" "${d1_hash}"
        "${redirected_stdout}" "${redirected_stderr}"
    RESULT_VARIABLE redirected_process_exit
    OUTPUT_VARIABLE redirected_process_output
    ERROR_VARIABLE redirected_process_error
)
if(NOT redirected_process_exit STREQUAL "0")
    message(FATAL_ERROR "Console-stdin/redirected-stderr process case failed: ${redirected_process_output}\n${redirected_process_error}")
endif()
file(READ "${redirected_stdout}" redirected_report)
file(READ "${redirected_stderr}" redirected_error)
string(JSON redirected_status ERROR_VARIABLE redirected_json_error GET
    "${redirected_report}" status)
string(JSON preflight_status ERROR_VARIABLE preflight_status_error GET
    "${redirected_report}" updatePreflight status)
string(JSON preflight_reason ERROR_VARIABLE preflight_reason_error GET
    "${redirected_report}" updatePreflight reason)
string(JSON manifest_reads ERROR_VARIABLE manifest_reads_error GET
    "${redirected_report}" updatePreflight manifestFileObservations)
string(JSON workspace_scans ERROR_VARIABLE workspace_scans_error GET
    "${redirected_report}" updatePreflight workspaceFullScans)
string(FIND "${redirected_error}" "reconcile-update requires an interactive terminal" redirected_message_position)
if(redirected_json_error OR preflight_status_error OR preflight_reason_error OR
    manifest_reads_error OR workspace_scans_error OR
    NOT redirected_status STREQUAL "approval_required" OR
    NOT preflight_status STREQUAL "approval_required" OR
    NOT preflight_reason STREQUAL "interactive_terminal_required" OR
    NOT manifest_reads EQUAL 0 OR NOT workspace_scans EQUAL 0 OR
    redirected_message_position LESS 0 OR
    EXISTS "${redirected_workspace}" OR EXISTS "${redirected_manifest}")
    message(FATAL_ERROR "Console stdin with redirected stderr must be refused before path IO: ${redirected_error}\n${redirected_report}")
endif()

file(REMOVE_RECURSE "${root}")
