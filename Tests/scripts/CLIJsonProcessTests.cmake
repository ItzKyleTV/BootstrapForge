if(NOT DEFINED CLI_EXECUTABLE OR NOT DEFINED TEST_ROOT OR
    NOT DEFINED RECOVERY_FIXTURE_EXECUTABLE)
    message(FATAL_ERROR "CLI_EXECUTABLE, RECOVERY_FIXTURE_EXECUTABLE, and TEST_ROOT are required")
endif()

function(assert_single_bounded_recovery_json variable_name label)
    set(json_output "${${variable_name}}")
    string(LENGTH "${json_output}" output_length)
    if(output_length GREATER 1048576)
        message(FATAL_ERROR "${label} JSON subprocess output exceeded 1 MiB")
    endif()
    string(FIND "${json_output}" "\n" newline_position)
    if(newline_position LESS 0)
        message(FATAL_ERROR "${label} JSON subprocess output omitted the final newline")
    endif()
    math(EXPR after_newline "${newline_position} + 1")
    string(SUBSTRING "${json_output}" ${after_newline} -1 trailing_output)
    if(NOT trailing_output STREQUAL "")
        message(FATAL_ERROR "${label} JSON subprocess output contained more than one document")
    endif()
endfunction()

function(assert_reconcile_array_counts json_text object_name source_name returned_name omitted_name label)
    string(JSON source_type ERROR_VARIABLE source_type_error TYPE
        "${json_text}" reconciliationPreview "${object_name}" "${source_name}")
    string(JSON returned_count ERROR_VARIABLE returned_error GET
        "${json_text}" reconciliationPreview "${object_name}" "${returned_name}")
    string(JSON omitted_count ERROR_VARIABLE omitted_error GET
        "${json_text}" reconciliationPreview "${object_name}" "${omitted_name}")
    if(source_type_error OR returned_error OR omitted_error)
        message(FATAL_ERROR "${label} array count fields are missing or invalid")
    endif()
    if(source_type STREQUAL "NULL")
        if(NOT returned_count EQUAL 0 OR NOT omitted_count EQUAL 0)
            message(FATAL_ERROR "${label} unavailable source must not claim returned or omitted evidence")
        endif()
        return()
    endif()
    string(JSON source_count ERROR_VARIABLE source_error GET
        "${json_text}" reconciliationPreview "${object_name}" "${source_name}")
    if(source_error)
        message(FATAL_ERROR "${label} source count is invalid")
    endif()
    math(EXPR accounted_count "${returned_count} + ${omitted_count}")
    if(NOT source_count EQUAL accounted_count)
        message(FATAL_ERROR "${label} counts disagree: source=${source_count}, returned=${returned_count}, omitted=${omitted_count}")
    endif()
endfunction()

function(creation_workspace_fingerprint root output_variable)
    file(GLOB_RECURSE paths LIST_DIRECTORIES TRUE RELATIVE "${root}"
        "${root}/*" "${root}/.*")
    list(REMOVE_DUPLICATES paths)
    list(SORT paths)
    set(snapshot "")
    foreach(relative_path IN LISTS paths)
        set(full_path "${root}/${relative_path}")
        if(IS_DIRECTORY "${full_path}")
            string(APPEND snapshot "D:${relative_path}\n")
        else()
            file(SHA256 "${full_path}" digest)
            string(APPEND snapshot "F:${relative_path}:${digest}\n")
        endif()
    endforeach()
    set(${output_variable} "${snapshot}" PARENT_SCOPE)
endfunction()

function(assert_creation_inspection scenario operation_id expected_status expected_conclusion)
    set(fixture_workspace "${workspace}/creation-${scenario}-${operation_id}")
    file(MAKE_DIRECTORY "${fixture_workspace}")
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" creation
            "${fixture_workspace}" "${operation_id}" "${scenario}"
        RESULT_VARIABLE fixture_result
        OUTPUT_VARIABLE fixture_stdout
        ERROR_VARIABLE fixture_stderr
    )
    if(NOT fixture_result EQUAL 0)
        message(FATAL_ERROR "Creation fixture ${scenario} failed (${fixture_result}): ${fixture_stderr}")
    endif()
    creation_workspace_fingerprint("${fixture_workspace}" before_inspection)
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${fixture_workspace}" --operation-id "${operation_id}" --json
        RESULT_VARIABLE inspect_result
        OUTPUT_VARIABLE inspect_output
        ERROR_VARIABLE inspect_error
    )
    assert_single_bounded_recovery_json(inspect_output "creation-recovery-inspect ${scenario}")
    string(JSON result_schema ERROR_VARIABLE parse_error GET "${inspect_output}" schemaVersion)
    string(JSON result_operation GET "${inspect_output}" operation)
    string(JSON result_exit GET "${inspect_output}" exitCode)
    string(JSON result_status GET "${inspect_output}" creationRecoveryInspection status)
    string(JSON result_conclusion GET "${inspect_output}" creationRecoveryInspection conclusion)
    string(JSON result_operation_id GET "${inspect_output}" creationRecoveryInspection operationId)
    string(JSON result_pair_validated GET "${inspect_output}" creationRecoveryInspection pairValidated)
    string(JSON result_final_verified GET "${inspect_output}" creationRecoveryInspection finalVerificationPassed)
    string(JSON evidence_count LENGTH "${inspect_output}" creationRecoveryInspection evidence)
    string(JSON evidence_role_0 GET "${inspect_output}" creationRecoveryInspection evidence 0 role)
    string(JSON evidence_role_3 GET "${inspect_output}" creationRecoveryInspection evidence 3 role)
    string(JSON authority GET "${inspect_output}" creationRecoveryInspection authority established)
    string(JSON resolution GET "${inspect_output}" creationRecoveryInspection authority resolution)
    string(JSON workspace_identity GET
        "${inspect_output}" creationRecoveryInspection workspaceIdentityBlake3)
    set(expected_exit 7)
    if("${expected_status}" STREQUAL "complete")
        set(expected_exit 0)
    elseif("${expected_status}" STREQUAL "incomplete")
        set(expected_exit 8)
    endif()
    if(parse_error OR NOT result_schema EQUAL 1 OR
        NOT "${result_operation}" STREQUAL "creation-recovery-inspect" OR
        NOT "${result_status}" STREQUAL "${expected_status}" OR
        NOT "${result_conclusion}" STREQUAL "${expected_conclusion}" OR
        NOT "${result_operation_id}" STREQUAL "${operation_id}" OR
        NOT evidence_count EQUAL 4 OR
        NOT "${evidence_role_0}" STREQUAL "p1_intent_record" OR
        NOT "${evidence_role_3}" STREQUAL "stage_leaf" OR authority OR
        NOT "${resolution}" STREQUAL "manual_only" OR
        NOT "${result_exit}" STREQUAL "${expected_exit}" OR
        NOT "${inspect_result}" STREQUAL "${expected_exit}")
        message(FATAL_ERROR "Unexpected ${scenario} inspection result ${inspect_result}: ${inspect_error}\n${inspect_output}")
    endif()
    if("${expected_status}" STREQUAL "complete" AND NOT result_final_verified)
        message(FATAL_ERROR "Complete ${scenario} inspection must report final verification")
    endif()
    if(("${scenario}" STREQUAL "paired-stage" OR
            "${scenario}" STREQUAL "paired-destination" OR
            "${scenario}" STREQUAL "conflict") AND NOT result_pair_validated)
        message(FATAL_ERROR "Paired ${scenario} evidence must report pair validation separately")
    endif()
    if("${scenario}" STREQUAL "intent-only")
        string(JSON payload_hash GET "${inspect_output}"
            creationRecoveryInspection evidence 0 payloadIntegrityBlake3)
        string(JSON full_hash GET "${inspect_output}"
            creationRecoveryInspection evidence 0 fullEncodedBlake3)
        string(LENGTH "${payload_hash}" payload_hash_length)
        string(LENGTH "${full_hash}" full_hash_length)
        string(LENGTH "${workspace_identity}" workspace_identity_length)
        if(NOT payload_hash_length EQUAL 64 OR NOT full_hash_length EQUAL 64 OR
            NOT workspace_identity_length EQUAL 64 OR
            payload_hash STREQUAL full_hash)
            message(FATAL_ERROR "Creation JSON must preserve distinct record/workspace digest fields")
        endif()
    endif()
    string(FIND "${inspect_output}" "${fixture_workspace}" leaked_workspace)
    string(FIND "${inspect_output}" "CREATION_FIXTURE_SECRET" leaked_content)
    if(NOT leaked_workspace EQUAL -1 OR NOT leaked_content EQUAL -1)
        message(FATAL_ERROR "Creation inspection leaked an absolute path or desired content")
    endif()
    creation_workspace_fingerprint("${fixture_workspace}" after_inspection)
    if(NOT before_inspection STREQUAL after_inspection)
        message(FATAL_ERROR "Creation recovery inspection mutated fixture ${scenario}")
    endif()
endfunction()

function(assert_creation_argument_rejected label)
    set(arguments creation-recovery-inspect --workspace
        "${invalid_creation_workspace}" --operation-id 1 ${ARGN} --json)
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${arguments}
        RESULT_VARIABLE result_code
        OUTPUT_VARIABLE result_output
        ERROR_VARIABLE result_error
    )
    assert_single_bounded_recovery_json(result_output "creation invalid option ${label}")
    string(JSON schema ERROR_VARIABLE schema_error GET "${result_output}" schemaVersion)
    string(JSON status GET "${result_output}" status)
    string(JSON inspection ERROR_VARIABLE inspection_error GET
        "${result_output}" creationRecoveryInspection)
    string(FIND "${result_output}" "${invalid_creation_workspace}" path_leak)
    string(FIND "${result_output}" "CREATION_FIXTURE_SECRET" content_leak)
    if(NOT result_code EQUAL 2 OR schema_error OR NOT schema EQUAL 1 OR
        NOT status STREQUAL "invalid_arguments" OR NOT inspection_error OR
        NOT path_leak EQUAL -1 OR NOT content_leak EQUAL -1 OR
        EXISTS "${invalid_creation_workspace}")
        message(FATAL_ERROR "Creation option ${label} must reject before inspection or workspace IO")
    endif()
endfunction()

string(RANDOM LENGTH 10 ALPHABET 0123456789abcdef test_id)
set(workspace "${TEST_ROOT}-${test_id}")
file(MAKE_DIRECTORY "${workspace}")
file(WRITE "${workspace}/command.bf"
    "generate { branch(Demo) { file(Hello.hpp) } }\n")
file(MAKE_DIRECTORY "${workspace}/src")
file(WRITE "${workspace}/src/main.cpp"
    "int main() {\n    return 0;\n}\n")

execute_process(
    COMMAND "${CLI_EXECUTABLE}" validate
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json
    RESULT_VARIABLE validate_exit
    OUTPUT_VARIABLE validate_output
    ERROR_VARIABLE validate_error
)
if(NOT validate_exit EQUAL 0)
    message(FATAL_ERROR "CLI validate exited ${validate_exit}: ${validate_error}")
endif()
string(JSON schema_version ERROR_VARIABLE json_error GET "${validate_output}" schemaVersion)
if(json_error OR NOT schema_version EQUAL 1)
    message(FATAL_ERROR "CLI stdout was not one parseable schema-v1 JSON result: ${json_error}; ${validate_output}")
endif()
string(JSON validate_exit_field GET "${validate_output}" exitCode)
string(JSON validate_status GET "${validate_output}" status)
string(JSON validate_operation GET "${validate_output}" operation)
if(NOT validate_exit_field EQUAL validate_exit OR
    NOT validate_status STREQUAL "success" OR
    NOT validate_operation STREQUAL "validate")
    message(FATAL_ERROR "CLI validation JSON fields do not match process result")
endif()
string(FIND "${validate_output}" "Validation successful" human_text_position)
if(NOT human_text_position EQUAL -1)
    message(FATAL_ERROR "Human output contaminated JSON stdout")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" preview
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json
    RESULT_VARIABLE preview_exit
    OUTPUT_VARIABLE preview_output
    ERROR_VARIABLE preview_error
)
if(NOT preview_exit EQUAL 0)
    message(FATAL_ERROR "CLI preview exited ${preview_exit}: ${preview_error}")
endif()
string(JSON preview_operation GET "${preview_output}" operation)
string(JSON preview_count LENGTH "${preview_output}" operations)
if(NOT preview_operation STREQUAL "preview" OR NOT preview_count EQUAL 2)
    message(FATAL_ERROR "CLI preview result did not contain expected JSON operation data")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" dry-run
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json
    RESULT_VARIABLE dry_run_exit
    OUTPUT_VARIABLE dry_run_output
    ERROR_VARIABLE dry_run_error
)
if(NOT dry_run_exit EQUAL 0)
    message(FATAL_ERROR "CLI dry-run exited ${dry_run_exit}: ${dry_run_error}")
endif()
string(JSON dry_run_operation GET "${dry_run_output}" operation)
string(JSON dry_run_fingerprint GET "${dry_run_output}" plan fingerprint)
string(LENGTH "${dry_run_fingerprint}" dry_run_fingerprint_length)
string(JSON dry_run_valid GET "${dry_run_output}" plan valid)
if(NOT dry_run_operation STREQUAL "dry-run" OR
    NOT dry_run_fingerprint_length EQUAL 64 OR NOT dry_run_valid)
    message(FATAL_ERROR "CLI dry-run did not return a valid fingerprinted plan")
endif()
if(EXISTS "${workspace}/Demo")
    message(FATAL_ERROR "CLI dry-run unexpectedly changed the workspace")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" dry-run
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json --summary-only
    RESULT_VARIABLE compact_exit
    OUTPUT_VARIABLE compact_output
    ERROR_VARIABLE compact_error
)
if(NOT compact_exit EQUAL 0)
    message(FATAL_ERROR "CLI compact dry-run exited ${compact_exit}: ${compact_error}")
endif()
string(JSON compact_fingerprint GET "${compact_output}" plan fingerprint)
string(JSON compact_summary_only GET "${compact_output}" plan summaryOnly)
if(NOT compact_fingerprint STREQUAL dry_run_fingerprint OR
    NOT compact_summary_only)
    message(FATAL_ERROR "Compact dry-run changed plan identity or omitted its mode marker")
endif()
string(JSON compact_operation_type GET "${compact_output}" operations 1 type)
if(NOT compact_operation_type STREQUAL "create_file")
    message(FATAL_ERROR "Compact dry-run omitted operation-level summary data")
endif()
string(FIND "${compact_output}" "proposedContent" compact_content_position)
if(compact_content_position EQUAL -1)
    message(FATAL_ERROR "Compact dry-run omitted proposed-content metadata")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" dry-run
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json --summary-only
    RESULT_VARIABLE compact_exit
    OUTPUT_VARIABLE compact_output
    ERROR_VARIABLE compact_error
)
if(NOT compact_exit EQUAL 0)
    message(FATAL_ERROR "CLI compact dry-run exited ${compact_exit}: ${compact_error}")
endif()
string(JSON compact_fingerprint GET "${compact_output}" plan fingerprint)
string(JSON compact_summary_only GET "${compact_output}" plan summaryOnly)
if(NOT compact_fingerprint STREQUAL dry_run_fingerprint OR
    NOT compact_summary_only)
    message(FATAL_ERROR "Compact dry-run changed identity or omitted its mode marker")
endif()
string(FIND "${compact_output}" "Hello.hpp" compact_path_position)
if(compact_path_position EQUAL -1)
    message(FATAL_ERROR "Compact dry-run omitted operation summaries")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" apply
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
        --json
    RESULT_VARIABLE apply_exit
    OUTPUT_VARIABLE apply_output
    ERROR_VARIABLE apply_error
)
if(NOT apply_exit EQUAL 5)
    message(FATAL_ERROR "Noninteractive CLI apply should exit 5, got ${apply_exit}: ${apply_error}")
endif()
string(JSON apply_exit_field GET "${apply_output}" exitCode)
string(JSON apply_status GET "${apply_output}" status)
string(JSON apply_changed GET "${apply_output}" workspaceChanged)
if(NOT apply_exit_field EQUAL apply_exit OR
    NOT apply_status STREQUAL "approval_required" OR apply_changed)
    message(FATAL_ERROR "Noninteractive apply JSON did not accurately report approval required")
endif()
if(EXISTS "${workspace}/Demo")
    message(FATAL_ERROR "Noninteractive apply unexpectedly changed the workspace")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" validate
        --workspace "${workspace}"
        --command-file "${workspace}/command.bf"
    RESULT_VARIABLE human_exit
    OUTPUT_VARIABLE human_output
    ERROR_VARIABLE human_error
)
if(NOT human_exit EQUAL 0 OR
    NOT human_output MATCHES "Validation successful")
    message(FATAL_ERROR "Human-readable CLI output changed unexpectedly: ${human_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" tree
        --workspace "${workspace}"
        --max-depth 4
        --json
    RESULT_VARIABLE tree_exit
    OUTPUT_VARIABLE tree_output
    ERROR_VARIABLE tree_error
)
if(NOT tree_exit EQUAL 0)
    message(FATAL_ERROR "CLI tree exited ${tree_exit}: ${tree_error}")
endif()
string(JSON tree_operation GET "${tree_output}" operation)
string(JSON tree_entry_count LENGTH "${tree_output}" entries)
if(NOT tree_operation STREQUAL "tree" OR tree_entry_count LESS 3)
    message(FATAL_ERROR "CLI tree subprocess omitted expected source entries")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" list
        --workspace "${workspace}"
        --path "src"
        --json
    RESULT_VARIABLE list_exit
    OUTPUT_VARIABLE list_output
    ERROR_VARIABLE list_error
)
if(NOT list_exit EQUAL 0)
    message(FATAL_ERROR "CLI list exited ${list_exit}: ${list_error}")
endif()
string(JSON listed_path GET "${list_output}" entries 0 path)
if(NOT listed_path STREQUAL "src/main.cpp")
    message(FATAL_ERROR "CLI list did not return its workspace-relative source path")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" stat
        --workspace "${workspace}"
        --path "src/main.cpp"
        --hash
        --json
    RESULT_VARIABLE stat_exit
    OUTPUT_VARIABLE stat_output
    ERROR_VARIABLE stat_error
)
if(NOT stat_exit EQUAL 0)
    message(FATAL_ERROR "CLI stat exited ${stat_exit}: ${stat_error}")
endif()
string(JSON stat_hash_status GET "${stat_output}" file hashStatus)
if(NOT stat_hash_status STREQUAL "available")
    message(FATAL_ERROR "CLI stat did not return its requested content fingerprint")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" read
        --workspace "${workspace}"
        --path "src/main.cpp"
        --start-line 2
        --end-line 2
        --json
    RESULT_VARIABLE read_exit
    OUTPUT_VARIABLE read_output
    ERROR_VARIABLE read_error
)
if(NOT read_exit EQUAL 0)
    message(FATAL_ERROR "CLI read exited ${read_exit}: ${read_error}")
endif()
string(JSON read_line GET "${read_output}" range content)
if(WIN32)
    string(ASCII 13 10 expected_line_ending)
else()
    set(expected_line_ending "\n")
endif()
set(expected_read_line "    return 0;${expected_line_ending}")
if(NOT read_line STREQUAL expected_read_line)
    message(FATAL_ERROR "CLI read did not preserve the requested line bytes")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" search
        --workspace "${workspace}"
        --path "src"
        --query "return 0;"
        --include "*.cpp"
        --json
    RESULT_VARIABLE search_exit
    OUTPUT_VARIABLE search_output
    ERROR_VARIABLE search_error
)
if(NOT search_exit EQUAL 0)
    message(FATAL_ERROR "CLI search exited ${search_exit}: ${search_error}")
endif()
string(JSON search_count LENGTH "${search_output}" matches)
if(NOT search_count EQUAL 1)
    message(FATAL_ERROR "CLI search did not return the expected literal source match")
endif()

set(recovery_workspace "${workspace}/recovery-workspace")
file(MAKE_DIRECTORY "${recovery_workspace}")
if(WIN32)
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" "${recovery_workspace}"
        RESULT_VARIABLE fixture_exit
        OUTPUT_VARIABLE fixture_output
        ERROR_VARIABLE fixture_error
    )
    if(NOT fixture_exit EQUAL 0)
        message(FATAL_ERROR "Recovery fixture setup exited ${fixture_exit}: ${fixture_error}")
    endif()

    set(journal_directory "${recovery_workspace}/.bootstrapforge/journals")
    set(journal_path "${journal_directory}/inspection.bfjournal")
    file(SHA256 "${recovery_workspace}/A.hpp" a_before)
    file(SHA256 "${recovery_workspace}/B.hpp" b_before)
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --json
        RESULT_VARIABLE recovery_exit
        OUTPUT_VARIABLE recovery_output
        ERROR_VARIABLE recovery_error
    )
    if(NOT recovery_exit EQUAL 0)
        message(FATAL_ERROR "journal-inspect exited ${recovery_exit}: ${recovery_error}")
    endif()
    assert_single_bounded_recovery_json(recovery_output "journal-inspect")
    string(JSON recovery_schema GET "${recovery_output}" schemaVersion)
    string(JSON recovery_operation GET "${recovery_output}" operation)
    string(JSON recovery_status GET "${recovery_output}" recoveryInspection status)
    string(JSON recovery_count LENGTH "${recovery_output}" recoveryInspection entries)
    string(JSON recovery_a_state GET "${recovery_output}" recoveryInspection entries 0 state)
    string(JSON recovery_b_state GET "${recovery_output}" recoveryInspection entries 1 state)
    string(JSON recovery_a_bytes GET "${recovery_output}" recoveryInspection entries 0 observedBytes)
    string(JSON recovery_b_bytes GET "${recovery_output}" recoveryInspection entries 1 observedBytes)
    string(JSON recovery_fingerprint GET "${recovery_output}" recoveryInspection fingerprint)
    string(LENGTH "${recovery_fingerprint}" recovery_fingerprint_length)
    if(NOT recovery_schema EQUAL 1 OR NOT recovery_operation STREQUAL "journal-inspect" OR
        NOT recovery_status STREQUAL "complete" OR NOT recovery_count EQUAL 2 OR
        NOT recovery_a_state STREQUAL "proposed" OR NOT recovery_b_state STREQUAL "original" OR
        NOT recovery_a_bytes EQUAL 5 OR NOT recovery_b_bytes EQUAL 4 OR
        NOT recovery_fingerprint_length EQUAL 64 OR
        NOT recovery_fingerprint MATCHES "^[0-9a-fA-F]+$")
        message(FATAL_ERROR "journal-inspect subprocess omitted the ordered mixed recovery states")
    endif()
    string(FIND "${recovery_output}" "${recovery_workspace}" absolute_path_position)
    if(NOT absolute_path_position EQUAL -1)
        message(FATAL_ERROR "journal-inspect exposed an absolute workspace path")
    endif()
    string(FIND "${recovery_output}" "\n" first_newline)
    if(first_newline LESS 0)
        message(FATAL_ERROR "journal-inspect JSON should end with one newline")
    endif()
    math(EXPR output_after_newline "${first_newline} + 1")
    string(SUBSTRING "${recovery_output}" ${output_after_newline} -1 trailing_output)
    if(NOT trailing_output STREQUAL "")
        message(FATAL_ERROR "journal-inspect must write one JSON line and no trailing text")
    endif()
    string(FIND "${recovery_output}" "old" raw_original_position)
    string(FIND "${recovery_output}" "new" raw_proposed_position)
    if(NOT raw_original_position EQUAL -1 OR NOT raw_proposed_position EQUAL -1)
        message(FATAL_ERROR "journal-inspect exposed snapshot content")
    endif()
    file(SHA256 "${recovery_workspace}/A.hpp" a_after)
    file(SHA256 "${recovery_workspace}/B.hpp" b_after)
    if(NOT a_before STREQUAL a_after OR NOT b_before STREQUAL b_after)
        message(FATAL_ERROR "journal-inspect changed workspace files")
    endif()

    file(SHA256 "${journal_path}" journal_before_rollback)
    set(rollback_closed_stdin "${workspace}/rollback-closed-stdin.txt")
    file(WRITE "${rollback_closed_stdin}" "")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-rollback
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --json
        INPUT_FILE "${rollback_closed_stdin}"
        RESULT_VARIABLE rollback_noninteractive_exit
        OUTPUT_VARIABLE rollback_noninteractive_output
        ERROR_VARIABLE rollback_noninteractive_error
    )
    assert_single_bounded_recovery_json(rollback_noninteractive_output "journal-rollback")
    string(JSON rollback_noninteractive_schema GET
        "${rollback_noninteractive_output}" schemaVersion)
    string(JSON rollback_noninteractive_status GET
        "${rollback_noninteractive_output}" status)
    string(JSON rollback_noninteractive_state GET
        "${rollback_noninteractive_output}" recoveryRollback status)
    string(JSON rollback_noninteractive_changed GET
        "${rollback_noninteractive_output}" workspaceChanged)
    file(SHA256 "${recovery_workspace}/A.hpp" a_after_noninteractive_rollback)
    file(SHA256 "${recovery_workspace}/B.hpp" b_after_noninteractive_rollback)
    file(SHA256 "${journal_path}" journal_after_rollback)
    if(NOT rollback_noninteractive_exit EQUAL 5 OR
        NOT rollback_noninteractive_schema EQUAL 1 OR
        NOT rollback_noninteractive_status STREQUAL "approval_required" OR
        NOT rollback_noninteractive_state STREQUAL "approval_required" OR
        rollback_noninteractive_changed OR
        NOT a_before STREQUAL a_after_noninteractive_rollback OR
        NOT b_before STREQUAL b_after_noninteractive_rollback OR
        NOT journal_before_rollback STREQUAL journal_after_rollback OR
        rollback_noninteractive_error STREQUAL "")
        message(FATAL_ERROR "journal-rollback subprocess must refuse redirected approval without changing targets or journal")
    endif()

    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --max-entries 1 --json
        RESULT_VARIABLE capped_exit
        OUTPUT_VARIABLE capped_output
        ERROR_VARIABLE capped_error
    )
    string(JSON capped_status GET "${capped_output}" recoveryInspection status)
    string(JSON capped_omitted GET "${capped_output}" recoveryInspection entriesOmitted)
    if(NOT capped_exit EQUAL 8 OR NOT capped_status STREQUAL "incomplete" OR
        NOT capped_omitted EQUAL 1)
        message(FATAL_ERROR "journal-inspect entry cap did not report an incomplete observation")
    endif()

    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --max-file-bytes 4 --json
        RESULT_VARIABLE file_capped_exit
        OUTPUT_VARIABLE file_capped_output
        ERROR_VARIABLE file_capped_error
    )
    string(JSON file_capped_status GET "${file_capped_output}" recoveryInspection status)
    if(NOT file_capped_exit EQUAL 8 OR NOT file_capped_status STREQUAL "incomplete")
        message(FATAL_ERROR "journal-inspect per-file byte cap did not report an incomplete observation")
    endif()

    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --max-total-bytes 4 --json
        RESULT_VARIABLE total_capped_exit
        OUTPUT_VARIABLE total_capped_output
        ERROR_VARIABLE total_capped_error
    )
    string(JSON total_capped_status GET "${total_capped_output}" recoveryInspection status)
    if(NOT total_capped_exit EQUAL 8 OR NOT total_capped_status STREQUAL "incomplete")
        message(FATAL_ERROR "journal-inspect aggregate byte cap did not report an incomplete observation")
    endif()

    file(REMOVE "${recovery_workspace}/A.hpp")
    file(WRITE "${recovery_workspace}/B.hpp" "diverged\n")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --json
        RESULT_VARIABLE state_exit
        OUTPUT_VARIABLE state_output
        ERROR_VARIABLE state_error
    )
    string(JSON state_status GET "${state_output}" recoveryInspection status)
    string(JSON missing_state GET "${state_output}" recoveryInspection entries 0 state)
    string(JSON diverged_state GET "${state_output}" recoveryInspection entries 1 state)
    if(NOT state_exit EQUAL 0 OR NOT state_status STREQUAL "complete" OR
        NOT missing_state STREQUAL "missing" OR NOT diverged_state STREQUAL "diverged")
        message(FATAL_ERROR "Missing and diverged targets should be complete observations, not execution failures")
    endif()

    set(tampered_directory "${recovery_workspace}/.bootstrapforge/journals")
    file(COPY_FILE "${journal_path}" "${tampered_directory}/tampered.bfjournal")
    file(APPEND "${tampered_directory}/tampered.bfjournal" "x")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "tampered.bfjournal" --json
        RESULT_VARIABLE tampered_exit
        OUTPUT_VARIABLE tampered_output
        ERROR_VARIABLE tampered_error
    )
    string(JSON tampered_status GET "${tampered_output}" recoveryInspection status)
    if(NOT tampered_exit EQUAL 7 OR NOT tampered_status STREQUAL "blocked")
        message(FATAL_ERROR "Tampered journal should fail closed as blocked")
    endif()

    set(other_workspace "${workspace}/wrong-workspace")
    set(other_journal_directory "${other_workspace}/.bootstrapforge/journals")
    file(MAKE_DIRECTORY "${other_journal_directory}")
    file(COPY_FILE "${journal_path}" "${other_journal_directory}/wrong.bfjournal")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${other_workspace}"
            --journal-dir "${other_journal_directory}"
            --journal-file "wrong.bfjournal" --json
        RESULT_VARIABLE wrong_workspace_exit
        OUTPUT_VARIABLE wrong_workspace_output
        ERROR_VARIABLE wrong_workspace_error
    )
    string(JSON wrong_workspace_status GET "${wrong_workspace_output}" recoveryInspection status)
    if(NOT wrong_workspace_exit EQUAL 7 OR NOT wrong_workspace_status STREQUAL "blocked")
        message(FATAL_ERROR "Wrong-workspace journal should fail closed as blocked")
    endif()
else()
    set(journal_directory "${recovery_workspace}/journals")
    file(MAKE_DIRECTORY "${journal_directory}")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "unsupported.bfjournal" --json
        RESULT_VARIABLE unsupported_exit
        OUTPUT_VARIABLE unsupported_output
        ERROR_VARIABLE unsupported_error
    )
    string(JSON unsupported_status GET "${unsupported_output}" recoveryInspection status)
    if(NOT unsupported_exit EQUAL 7 OR NOT unsupported_status STREQUAL "unsupported")
        message(FATAL_ERROR "Non-Windows journal inspection must fail closed as unsupported")
    endif()
endif()

set(journal_apply_workspace "${workspace}/journal-apply-cli")
set(journal_apply_directory "${journal_apply_workspace}/.bootstrapforge/journals")
set(journal_apply_command "${journal_apply_workspace}/apply-command.bf")
set(journal_apply_stdin "${journal_apply_workspace}/closed-stdin.txt")
file(MAKE_DIRECTORY "${journal_apply_directory}")
file(WRITE "${journal_apply_workspace}/target.hpp" "old\n")
file(WRITE "${journal_apply_command}"
    "generate { edit file(target.hpp) { replace = \"\"\"old\"\"\" with = \"\"\"new\"\"\" } }")
file(WRITE "${journal_apply_stdin}" "")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" apply
        --workspace "${journal_apply_workspace}"
        --command-file "${journal_apply_command}"
        --journal-dir "${journal_apply_directory}"
        --json
    INPUT_FILE "${journal_apply_stdin}"
    RESULT_VARIABLE journal_apply_partial_exit
    OUTPUT_VARIABLE journal_apply_partial_output
    ERROR_VARIABLE journal_apply_partial_error
)
string(JSON journal_apply_partial_schema ERROR_VARIABLE journal_apply_partial_json_error
    GET "${journal_apply_partial_output}" schemaVersion)
if(NOT journal_apply_partial_exit EQUAL 2 OR journal_apply_partial_json_error OR
    NOT journal_apply_partial_schema EQUAL 1 OR journal_apply_partial_error STREQUAL "")
    message(FATAL_ERROR "Partial journal-backed apply options should fail with schema-v1 JSON and exit 2")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" apply
        --workspace "${journal_apply_workspace}"
        --command-file "${journal_apply_command}"
        --journal-dir "${journal_apply_directory}"
        --journal-file "noninteractive.bfjournal"
        --json
    INPUT_FILE "${journal_apply_stdin}"
    RESULT_VARIABLE journal_apply_noninteractive_exit
    OUTPUT_VARIABLE journal_apply_noninteractive_output
    ERROR_VARIABLE journal_apply_noninteractive_error
)
assert_single_bounded_recovery_json(journal_apply_noninteractive_output "journal-backed apply")
string(JSON journal_apply_noninteractive_status GET
    "${journal_apply_noninteractive_output}" status)
string(JSON journal_apply_noninteractive_changed GET
    "${journal_apply_noninteractive_output}" workspaceChanged)
file(READ "${journal_apply_workspace}/target.hpp" journal_apply_target_after)
if(NOT journal_apply_noninteractive_exit EQUAL 5 OR
    NOT journal_apply_noninteractive_status STREQUAL "approval_required" OR
    journal_apply_noninteractive_changed OR
    NOT journal_apply_target_after STREQUAL "old\n" OR
    EXISTS "${journal_apply_directory}/noninteractive.bfjournal")
    message(FATAL_ERROR "Subprocess journal-backed apply must refuse noninteractive approval without writing")
endif()

foreach(argument_case IN ITEMS missing duplicate irrelevant conflicting unsafe)
    if(argument_case STREQUAL "missing")
        set(argument_list journal-inspect --workspace "${recovery_workspace}"
            --journal-file "inspection.bfjournal" --json)
    elseif(argument_case STREQUAL "duplicate")
        set(argument_list journal-inspect --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal" --journal-file "again.bfjournal" --json)
    elseif(argument_case STREQUAL "irrelevant")
        set(argument_list journal-inspect --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal" --command-file "unused.bf" --json)
    elseif(argument_case STREQUAL "conflicting")
        set(argument_list journal-inspect --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal"
            --expect-plan-blake3 "0000000000000000000000000000000000000000000000000000000000000000" --json)
    else()
        set(argument_list journal-inspect --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "../inspection.bfjournal" --json)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${argument_list}
        RESULT_VARIABLE argument_exit
        OUTPUT_VARIABLE argument_output
        ERROR_VARIABLE argument_error
    )
    string(JSON argument_schema ERROR_VARIABLE argument_json_error GET "${argument_output}" schemaVersion)
    if(NOT argument_exit EQUAL 2 OR argument_json_error OR NOT argument_schema EQUAL 1 OR
        argument_error STREQUAL "")
        message(FATAL_ERROR "Malformed ${argument_case} arguments should return schema-v1 JSON, stderr diagnostics, and exit 2")
    endif()
endforeach()

foreach(rollback_argument_case IN ITEMS missing duplicate irrelevant conflicting unsafe malformed-fingerprint duplicate-fingerprint)
    if(rollback_argument_case STREQUAL "missing")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}" --json)
    elseif(rollback_argument_case STREQUAL "duplicate")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal" --journal-file "again.bfjournal" --json)
    elseif(rollback_argument_case STREQUAL "irrelevant")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal" --command-file "unused.bf" --json)
    elseif(rollback_argument_case STREQUAL "conflicting")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "inspection.bfjournal" --max-entries 1 --json)
    elseif(rollback_argument_case STREQUAL "unsafe")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}"
            --journal-file "../inspection.bfjournal" --json)
    elseif(rollback_argument_case STREQUAL "malformed-fingerprint")
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}" --journal-file "inspection.bfjournal"
            --expect-journal-blake3 "not-a-hash" --json)
    else()
        set(rollback_argument_list journal-rollback --workspace "${recovery_workspace}"
            --journal-dir "${journal_directory}" --journal-file "inspection.bfjournal"
            --expect-journal-blake3 "0000000000000000000000000000000000000000000000000000000000000000"
            --expect-journal-blake3 "0000000000000000000000000000000000000000000000000000000000000000" --json)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${rollback_argument_list}
        RESULT_VARIABLE rollback_argument_exit
        OUTPUT_VARIABLE rollback_argument_output
        ERROR_VARIABLE rollback_argument_error
    )
    string(JSON rollback_argument_schema ERROR_VARIABLE rollback_argument_json_error
        GET "${rollback_argument_output}" schemaVersion)
    if(NOT rollback_argument_exit EQUAL 2 OR rollback_argument_json_error OR
        NOT rollback_argument_schema EQUAL 1 OR rollback_argument_error STREQUAL "")
        message(FATAL_ERROR "Malformed journal-rollback ${rollback_argument_case} arguments should return schema-v1 JSON, stderr diagnostics, and exit 2")
    endif()
endforeach()

if(WIN32)
    assert_creation_inspection(empty 0 complete no_record_evidence)
    assert_creation_inspection(empty 18446744073709551615 complete no_record_evidence)
    assert_creation_inspection(intent-only 0 complete intent_only_no_objects_observed)
    assert_creation_inspection(intent-only 18446744073709551615 complete intent_only_no_objects_observed)
    assert_creation_inspection(intent-only 51 complete intent_only_no_objects_observed)
    assert_creation_inspection(stage-only 52 complete stage_record_unpaired)
    assert_creation_inspection(paired-stage 53 complete paired_stage_present_destination_absent)
    assert_creation_inspection(paired-destination 54 complete paired_destination_present_stage_absent)
    assert_creation_inspection(conflict 55 complete both_objects_present_conflict)
    assert_creation_inspection(corrupt 56 blocked observation_blocked)
    assert_creation_inspection(mismatch 61 complete object_or_record_mismatch)

    set(creation_cap_workspace "${workspace}/creation-record-cap")
    file(MAKE_DIRECTORY "${creation_cap_workspace}")
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" creation
            "${creation_cap_workspace}" 60 paired-stage
        RESULT_VARIABLE creation_cap_fixture_exit
        OUTPUT_VARIABLE creation_cap_fixture_output
        ERROR_VARIABLE creation_cap_fixture_error
    )
    if(NOT creation_cap_fixture_exit EQUAL 0)
        message(FATAL_ERROR "Creation cap fixture setup failed: ${creation_cap_fixture_error}")
    endif()
    creation_workspace_fingerprint("${creation_cap_workspace}" before_cap_inspection)
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_cap_workspace}" --operation-id 60
            --max-aggregate-record-read-bytes 1 --json
        RESULT_VARIABLE creation_cap_exit
        OUTPUT_VARIABLE creation_cap_output
        ERROR_VARIABLE creation_cap_error
    )
    assert_single_bounded_recovery_json(creation_cap_output "creation record cap")
    string(JSON creation_cap_status GET "${creation_cap_output}" creationRecoveryInspection status)
    string(JSON creation_cap_applied GET "${creation_cap_output}"
        creationRecoveryInspection metrics limits aggregateRecordReadBytes)
    creation_workspace_fingerprint("${creation_cap_workspace}" after_cap_inspection)
    if(NOT creation_cap_exit EQUAL 8 OR
        NOT creation_cap_status STREQUAL "incomplete" OR
        NOT creation_cap_applied EQUAL 1 OR
        NOT before_cap_inspection STREQUAL after_cap_inspection)
        message(FATAL_ERROR "Lower aggregate record cap must be reported without mutation")
    endif()

    set(creation_object_cap_workspace "${workspace}/creation-object-cap")
    file(MAKE_DIRECTORY "${creation_object_cap_workspace}")
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" creation
            "${creation_object_cap_workspace}" 62 paired-stage
        RESULT_VARIABLE creation_object_cap_fixture_exit
        OUTPUT_VARIABLE creation_object_cap_fixture_output
        ERROR_VARIABLE creation_object_cap_fixture_error
    )
    if(NOT creation_object_cap_fixture_exit EQUAL 0)
        message(FATAL_ERROR "Creation object cap fixture setup failed: ${creation_object_cap_fixture_error}")
    endif()
    creation_workspace_fingerprint("${creation_object_cap_workspace}" before_object_cap)
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_object_cap_workspace}" --operation-id 62
            --max-aggregate-object-read-bytes 1 --json
        RESULT_VARIABLE creation_object_cap_exit
        OUTPUT_VARIABLE creation_object_cap_output
        ERROR_VARIABLE creation_object_cap_error
    )
    string(JSON creation_object_cap_status GET
        "${creation_object_cap_output}" creationRecoveryInspection status)
    string(JSON creation_object_cap_applied GET "${creation_object_cap_output}"
        creationRecoveryInspection metrics limits aggregateObjectReadBytes)
    creation_workspace_fingerprint("${creation_object_cap_workspace}" after_object_cap)
    if(NOT creation_object_cap_exit EQUAL 8 OR
        NOT creation_object_cap_status STREQUAL "incomplete" OR
        NOT creation_object_cap_applied EQUAL 1 OR
        NOT before_object_cap STREQUAL after_object_cap)
        message(FATAL_ERROR "Lower aggregate object cap must be reported without mutation")
    endif()

    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_cap_workspace}" --operation-id 60
            --max-aggregate-record-read-bytes 0 --json
        RESULT_VARIABLE creation_bad_cap_exit
        OUTPUT_VARIABLE creation_bad_cap_output
        ERROR_VARIABLE creation_bad_cap_error
    )
    string(JSON creation_bad_cap_status GET "${creation_bad_cap_output}" status)
    if(NOT creation_bad_cap_exit EQUAL 2 OR
        NOT creation_bad_cap_status STREQUAL "invalid_arguments")
        message(FATAL_ERROR "Creation aggregate read cap below one must be rejected")
    endif()

    set(creation_v1_copy_root "${workspace}/creation-v1-cross-format")
    set(creation_v1_copy_dir "${creation_v1_copy_root}/.bootstrapforge/journals")
    file(MAKE_DIRECTORY "${creation_v1_copy_dir}")
    file(COPY_FILE "${journal_path}"
        "${creation_v1_copy_dir}/create-intent-57.bfjournal")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_v1_copy_root}" --operation-id 57 --json
        RESULT_VARIABLE creation_v1_exit
        OUTPUT_VARIABLE creation_v1_output
        ERROR_VARIABLE creation_v1_error
    )
    assert_single_bounded_recovery_json(creation_v1_output "creation codec rejects v1 record")
    string(JSON creation_v1_status GET "${creation_v1_output}" creationRecoveryInspection status)
    if(NOT creation_v1_exit EQUAL 7 OR NOT creation_v1_status STREQUAL "blocked")
        message(FATAL_ERROR "Creation inspector must reject a v1 replacement record")
    endif()

    set(creation_source_workspace "${workspace}/creation-source-workspace")
    file(MAKE_DIRECTORY "${creation_source_workspace}")
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" creation
            "${creation_source_workspace}" 59 intent-only
        RESULT_VARIABLE creation_source_exit
        OUTPUT_VARIABLE creation_source_output
        ERROR_VARIABLE creation_source_error
    )
    if(NOT creation_source_exit EQUAL 0)
        message(FATAL_ERROR "Creation source fixture setup failed: ${creation_source_error}")
    endif()
    set(creation_wrong_root "${workspace}/creation-wrong-root")
    set(creation_wrong_dir "${creation_wrong_root}/.bootstrapforge/journals")
    file(MAKE_DIRECTORY "${creation_wrong_dir}")
    file(COPY_FILE
        "${creation_source_workspace}/.bootstrapforge/journals/create-intent-59.bfjournal"
        "${creation_wrong_dir}/create-intent-59.bfjournal")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_wrong_root}" --operation-id 59 --json
        RESULT_VARIABLE creation_wrong_root_exit
        OUTPUT_VARIABLE creation_wrong_root_output
        ERROR_VARIABLE creation_wrong_root_error
    )
    string(JSON creation_wrong_root_status GET
        "${creation_wrong_root_output}" creationRecoveryInspection status)
    if(NOT creation_wrong_root_exit EQUAL 7 OR
        NOT creation_wrong_root_status STREQUAL "blocked")
        message(FATAL_ERROR "Creation inspector must reject evidence bound to another workspace")
    endif()

    set(creation_record_workspace "${workspace}/creation-record-v1-cross-format")
    file(MAKE_DIRECTORY "${creation_record_workspace}")
    execute_process(
        COMMAND "${RECOVERY_FIXTURE_EXECUTABLE}" creation
            "${creation_record_workspace}" 58 intent-only
        RESULT_VARIABLE creation_record_fixture_exit
        OUTPUT_VARIABLE creation_record_fixture_output
        ERROR_VARIABLE creation_record_fixture_error
    )
    if(NOT creation_record_fixture_exit EQUAL 0)
        message(FATAL_ERROR "Creation format fixture setup failed: ${creation_record_fixture_error}")
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" journal-inspect
            --workspace "${creation_record_workspace}"
            --journal-dir "${creation_record_workspace}/.bootstrapforge/journals"
            --journal-file "create-intent-58.bfjournal" --json
        RESULT_VARIABLE creation_as_v1_exit
        OUTPUT_VARIABLE creation_as_v1_output
        ERROR_VARIABLE creation_as_v1_error
    )
    string(JSON creation_as_v1_status GET "${creation_as_v1_output}" recoveryInspection status)
    if(NOT creation_as_v1_exit EQUAL 7 OR NOT creation_as_v1_status STREQUAL "blocked")
        message(FATAL_ERROR "v1 journal-inspect must reject a creation recovery record")
    endif()
else()
    set(creation_unsupported_workspace "${workspace}/creation-unsupported")
    file(MAKE_DIRECTORY "${creation_unsupported_workspace}/.bootstrapforge/journals")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
            --workspace "${creation_unsupported_workspace}" --operation-id 0 --json
        RESULT_VARIABLE creation_unsupported_exit
        OUTPUT_VARIABLE creation_unsupported_output
        ERROR_VARIABLE creation_unsupported_error
    )
    string(JSON creation_unsupported_status GET
        "${creation_unsupported_output}" creationRecoveryInspection status)
    if(NOT creation_unsupported_exit EQUAL 7 OR
        NOT creation_unsupported_status STREQUAL "unsupported_platform")
        message(FATAL_ERROR "Creation inspection must report the unsupported platform state")
    endif()
endif()

set(missing_creation_workspace "${workspace}/missing-creation-root")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
        --workspace "${missing_creation_workspace}" --operation-id 99 --json
    RESULT_VARIABLE missing_creation_exit
    OUTPUT_VARIABLE missing_creation_output
    ERROR_VARIABLE missing_creation_error
)
assert_single_bounded_recovery_json(missing_creation_output "missing creation workspace")
string(JSON missing_creation_status GET
    "${missing_creation_output}" creationRecoveryInspection status)
string(JSON missing_creation_identity_type TYPE
    "${missing_creation_output}" creationRecoveryInspection workspaceIdentityBlake3)
if(NOT missing_creation_exit EQUAL 7 OR
    NOT missing_creation_status STREQUAL "blocked" OR
    NOT missing_creation_identity_type STREQUAL "NULL" OR
    EXISTS "${missing_creation_workspace}")
    message(FATAL_ERROR "Missing workspace must return a bounded blocked result without creating it")
endif()

set(invalid_creation_workspace "${workspace}/must-not-be-opened-for-invalid-id")
foreach(invalid_creation_case IN ITEMS missing sign plus leading-zero trailing overflow whitespace duplicate duplicate-json duplicate-cap duplicate-workspace unexpected cap-escalation)
    if(invalid_creation_case STREQUAL "missing")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --json)
    elseif(invalid_creation_case STREQUAL "sign")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id -1 --json)
    elseif(invalid_creation_case STREQUAL "plus")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id +1 --json)
    elseif(invalid_creation_case STREQUAL "leading-zero")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 01 --json)
    elseif(invalid_creation_case STREQUAL "trailing")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1x --json)
    elseif(invalid_creation_case STREQUAL "overflow")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 18446744073709551616 --json)
    elseif(invalid_creation_case STREQUAL "whitespace")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id " 1" --json)
    elseif(invalid_creation_case STREQUAL "duplicate")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1 --operation-id 2 --json)
    elseif(invalid_creation_case STREQUAL "duplicate-json")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1 --json --json)
    elseif(invalid_creation_case STREQUAL "duplicate-cap")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1
            --max-aggregate-record-read-bytes 1
            --max-aggregate-record-read-bytes 2 --json)
    elseif(invalid_creation_case STREQUAL "duplicate-workspace")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --workspace "${workspace}/another-root"
            --operation-id 1 --json)
    elseif(invalid_creation_case STREQUAL "cap-escalation")
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1
            --max-aggregate-object-read-bytes 201326593 --json)
    else()
        set(invalid_creation_arguments creation-recovery-inspect
            --workspace "${invalid_creation_workspace}" --operation-id 1 --rollback --json)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${invalid_creation_arguments}
        RESULT_VARIABLE invalid_creation_exit
        OUTPUT_VARIABLE invalid_creation_output
        ERROR_VARIABLE invalid_creation_error
    )
    assert_single_bounded_recovery_json(invalid_creation_output
        "invalid creation argument ${invalid_creation_case}")
    string(JSON invalid_creation_schema ERROR_VARIABLE invalid_creation_json_error
        GET "${invalid_creation_output}" schemaVersion)
    string(JSON invalid_creation_status GET "${invalid_creation_output}" status)
    string(JSON invalid_creation_inspection ERROR_VARIABLE invalid_creation_field_error
        GET "${invalid_creation_output}" creationRecoveryInspection)
    string(FIND "${invalid_creation_output}" "${invalid_creation_workspace}" invalid_path_leak)
    string(FIND "${invalid_creation_output}" "CREATION_FIXTURE_SECRET" invalid_content_leak)
    if(NOT invalid_creation_exit EQUAL 2 OR invalid_creation_json_error OR
        NOT invalid_creation_schema EQUAL 1 OR
        NOT invalid_creation_status STREQUAL "invalid_arguments" OR
        NOT invalid_creation_field_error OR
        NOT invalid_path_leak EQUAL -1 OR NOT invalid_content_leak EQUAL -1 OR
        EXISTS "${invalid_creation_workspace}")
        message(FATAL_ERROR "Invalid creation CLI arguments must fail before workspace IO (${invalid_creation_case})")
    endif()
endforeach()

foreach(creation_extra_case IN ITEMS path query max-files ignore-case include exclude
        max-depth max-entries max-file-bytes max-results context-lines max-return-bytes
        hash max-hash-bytes line-range journal-dir journal-file command-file summary-only
        expected-plan expected-journal max-total-bytes max-output-bytes)
    if(creation_extra_case STREQUAL "path")
        set(extra_args --path src/file)
    elseif(creation_extra_case STREQUAL "query")
        set(extra_args --query sample)
    elseif(creation_extra_case STREQUAL "max-files")
        set(extra_args --max-files 1)
    elseif(creation_extra_case STREQUAL "ignore-case")
        set(extra_args --ignore-case)
    elseif(creation_extra_case STREQUAL "include")
        set(extra_args --include "*")
    elseif(creation_extra_case STREQUAL "exclude")
        set(extra_args --exclude "*")
    elseif(creation_extra_case STREQUAL "max-depth")
        set(extra_args --max-depth 1)
    elseif(creation_extra_case STREQUAL "max-entries")
        set(extra_args --max-entries 1)
    elseif(creation_extra_case STREQUAL "max-file-bytes")
        set(extra_args --max-file-bytes 4)
    elseif(creation_extra_case STREQUAL "max-results")
        set(extra_args --max-results 1)
    elseif(creation_extra_case STREQUAL "context-lines")
        set(extra_args --context-lines 1)
    elseif(creation_extra_case STREQUAL "max-return-bytes")
        set(extra_args --max-return-bytes 16)
    elseif(creation_extra_case STREQUAL "hash")
        set(extra_args --hash)
    elseif(creation_extra_case STREQUAL "max-hash-bytes")
        set(extra_args --max-hash-bytes 1)
    elseif(creation_extra_case STREQUAL "line-range")
        set(extra_args --start-line 1 --end-line 1)
    elseif(creation_extra_case STREQUAL "journal-dir")
        set(extra_args --journal-dir "${workspace}/unused-journal-dir")
    elseif(creation_extra_case STREQUAL "journal-file")
        set(extra_args --journal-file unused.bfjournal)
    elseif(creation_extra_case STREQUAL "command-file")
        set(extra_args --command-file "${workspace}/unused-command.bf")
    elseif(creation_extra_case STREQUAL "summary-only")
        set(extra_args --summary-only)
    elseif(creation_extra_case STREQUAL "expected-plan")
        set(extra_args --expect-plan-blake3
            0000000000000000000000000000000000000000000000000000000000000000)
    elseif(creation_extra_case STREQUAL "expected-journal")
        set(extra_args --expect-journal-blake3
            0000000000000000000000000000000000000000000000000000000000000000)
    elseif(creation_extra_case STREQUAL "max-total-bytes")
        set(extra_args --max-total-bytes 4)
    else()
        set(extra_args --max-output-bytes 4096)
    endif()
    assert_creation_argument_rejected("${creation_extra_case}" ${extra_args})
endforeach()

foreach(other_action IN ITEMS validate preview apply dry-run tree list stat read search
        journal-inspect journal-rollback)
    if(other_action STREQUAL "validate" OR other_action STREQUAL "preview" OR
        other_action STREQUAL "apply" OR other_action STREQUAL "dry-run")
        set(action_base "${other_action}" --workspace "${invalid_creation_workspace}"
            --command-file "${workspace}/unused-command.bf" --json)
    elseif(other_action STREQUAL "journal-inspect" OR
        other_action STREQUAL "journal-rollback")
        set(action_base "${other_action}" --workspace "${invalid_creation_workspace}"
            --journal-dir "${workspace}/unused-journal-dir"
            --journal-file unused.bfjournal --json)
    else()
        set(action_base "${other_action}" --workspace "${invalid_creation_workspace}" --json)
    endif()
    foreach(creation_only_option IN ITEMS operation-id max-aggregate-record-read-bytes
            max-aggregate-object-read-bytes select-create)
        if(creation_only_option STREQUAL "operation-id")
            set(creation_only_args --operation-id 1)
        elseif(creation_only_option STREQUAL "max-aggregate-record-read-bytes")
            set(creation_only_args --max-aggregate-record-read-bytes 1)
        elseif(creation_only_option STREQUAL "max-aggregate-object-read-bytes")
            set(creation_only_args --max-aggregate-object-read-bytes 1)
        else()
            set(creation_only_args --select-create src/file)
        endif()
        execute_process(
            COMMAND "${CLI_EXECUTABLE}" ${action_base} ${creation_only_args}
            RESULT_VARIABLE other_action_exit
            OUTPUT_VARIABLE other_action_output
            ERROR_VARIABLE other_action_error
        )
        assert_single_bounded_recovery_json(other_action_output
            "${other_action} rejects ${creation_only_option}")
        string(JSON other_action_schema ERROR_VARIABLE other_action_schema_error
            GET "${other_action_output}" schemaVersion)
        string(JSON other_action_status GET "${other_action_output}" status)
        string(JSON other_action_inspection ERROR_VARIABLE other_action_field_error
            GET "${other_action_output}" creationRecoveryInspection)
        string(FIND "${other_action_output}" "${invalid_creation_workspace}" other_action_path_leak)
        if(NOT other_action_exit EQUAL 2 OR other_action_schema_error OR
            NOT other_action_schema EQUAL 1 OR
            NOT other_action_status STREQUAL "invalid_arguments" OR
            NOT other_action_field_error OR
            NOT other_action_path_leak EQUAL -1 OR
            EXISTS "${invalid_creation_workspace}")
            message(FATAL_ERROR "${other_action} must reject ${creation_only_option} before workspace IO")
        endif()
    endforeach()
endforeach()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" creation-recovery-inspect
        --workspace "${invalid_creation_workspace}" --operation-id 1
    RESULT_VARIABLE creation_no_json_exit
    OUTPUT_VARIABLE creation_no_json_output
    ERROR_VARIABLE creation_no_json_error
)
if(NOT creation_no_json_exit EQUAL 2 OR EXISTS "${invalid_creation_workspace}")
    message(FATAL_ERROR "Creation recovery inspection must require JSON before workspace IO")
endif()

# Read-only desired-manifest reconciliation preview (C1 -> initial C2 -> fresh C3).
set(reconcile_root "${workspace}/reconcile-preview-root")
set(reconcile_manifest "${workspace}/reconcile-preview-desired.json")
file(MAKE_DIRECTORY "${reconcile_root}/src")
file(WRITE "${reconcile_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"new-file","path":"/src/new.txt","kind":"file","content":"RECONCILE_PREVIEW_SECRET"}],"relationships":[]}]=])
creation_workspace_fingerprint("${reconcile_root}" reconcile_before)
set(reconcile_stdout_file "${workspace}/reconcile-preview-small.stdout.json")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_manifest}" --json
    RESULT_VARIABLE reconcile_exit
    OUTPUT_FILE "${reconcile_stdout_file}"
    ERROR_VARIABLE reconcile_error
)
file(READ "${reconcile_stdout_file}" reconcile_output)
file(SIZE "${reconcile_stdout_file}" reconcile_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_output "reconcile-preview initial")
string(JSON reconcile_schema ERROR_VARIABLE reconcile_parse_error GET "${reconcile_output}" schemaVersion)
string(JSON reconcile_operation GET "${reconcile_output}" operation)
string(JSON reconcile_status GET "${reconcile_output}" reconciliationPreview validatedManifest status)
string(JSON reconcile_scan_status GET "${reconcile_output}" reconciliationPreview initialScan status)
string(JSON reconcile_preview_status GET "${reconcile_output}" reconciliationPreview reviewedPreview status)
string(JSON reconcile_live_status GET "${reconcile_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_reviewable GET "${reconcile_output}" reconciliationPreview output reviewableHandoff)
string(JSON reconcile_authority GET "${reconcile_output}" reconciliationPreview authority established)
string(JSON reconcile_entry_count LENGTH "${reconcile_output}" reconciliationPreview reviewedPreview entries)
string(JSON reconcile_create_action GET "${reconcile_output}" reconciliationPreview reviewedPreview entries 1 action)
string(JSON reconcile_create_observation GET "${reconcile_output}" reconciliationPreview reviewedPreview entries 1 destinationObservation)
string(JSON reconcile_raw_hash GET "${reconcile_output}" reconciliationPreview reviewedPreview rawManifestBlake3)
string(JSON reconcile_manifest_observations GET "${reconcile_output}" reconciliationPreview validatedManifest metrics validatedFileObservationCount)
string(JSON reconcile_semantic_hash GET "${reconcile_output}" reconciliationPreview reviewedPreview semanticFingerprint)
string(JSON reconcile_root_hash GET "${reconcile_output}" reconciliationPreview reviewedPreview workspaceRootIdentityBlake3)
string(JSON reconcile_reported_bytes GET "${reconcile_output}" reconciliationPreview output serializedBytes)
string(FIND "${reconcile_output}" "${reconcile_root}" reconcile_workspace_leak)
string(FIND "${reconcile_output}" "${reconcile_manifest}" reconcile_manifest_leak)
string(FIND "${reconcile_output}" "RECONCILE_PREVIEW_SECRET" reconcile_content_leak)
creation_workspace_fingerprint("${reconcile_root}" reconcile_after)
if(reconcile_parse_error OR NOT reconcile_schema EQUAL 1 OR
    NOT reconcile_operation STREQUAL "reconcile-preview" OR
    NOT reconcile_exit EQUAL 0 OR NOT reconcile_status STREQUAL "ready" OR
    NOT reconcile_scan_status STREQUAL "complete" OR
    NOT reconcile_preview_status STREQUAL "ready" OR
    NOT reconcile_live_status STREQUAL "match" OR NOT reconcile_reviewable OR
    reconcile_authority OR NOT reconcile_entry_count EQUAL 2 OR
    NOT reconcile_create_action STREQUAL "create_candidate" OR
    NOT reconcile_create_observation STREQUAL "not_observed_in_snapshot" OR
    NOT reconcile_manifest_observations EQUAL 1 OR
    reconcile_workspace_leak GREATER_EQUAL 0 OR reconcile_manifest_leak GREATER_EQUAL 0 OR
    reconcile_content_leak GREATER_EQUAL 0 OR
    NOT reconcile_reported_bytes EQUAL reconcile_stdout_bytes OR
    NOT reconcile_before STREQUAL reconcile_after)
    message(FATAL_ERROR "Initial reconcile-preview report was invalid or disclosed data: ${reconcile_error}\n${reconcile_output}")
endif()
string(LENGTH "${reconcile_raw_hash}" reconcile_raw_hash_length)
string(LENGTH "${reconcile_semantic_hash}" reconcile_semantic_hash_length)
string(LENGTH "${reconcile_root_hash}" reconcile_root_hash_length)
if(NOT reconcile_raw_hash_length EQUAL 64 OR
    NOT reconcile_semantic_hash_length EQUAL 64 OR
    NOT reconcile_root_hash_length EQUAL 64)
    message(FATAL_ERROR "Reconcile-preview must provide distinct bounded manifest, semantic, and workspace identity digests")
endif()
assert_reconcile_array_counts("${reconcile_output}" validatedManifest diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "C1 diagnostics")
assert_reconcile_array_counts("${reconcile_output}" initialScan diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "initial scan diagnostics")
assert_reconcile_array_counts("${reconcile_output}" reviewedPreview entriesSourceCount entriesReturned entriesOmitted "C2 entries")
assert_reconcile_array_counts("${reconcile_output}" reviewedPreview exclusionsSourceCount exclusionsReturned exclusionsOmitted "C2 exclusions")
assert_reconcile_array_counts("${reconcile_output}" reviewedPreview diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "C2 diagnostics")
assert_reconcile_array_counts("${reconcile_output}" liveRevalidation pathEvidenceSourceCount pathEvidenceReturned pathEvidenceOmitted "C3 path evidence")
assert_reconcile_array_counts("${reconcile_output}" liveRevalidation exclusionEvidenceSourceCount exclusionEvidenceReturned exclusionEvidenceOmitted "C3 exclusion evidence")
assert_reconcile_array_counts("${reconcile_output}" liveRevalidation diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "C3 diagnostics")

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_manifest}" --json
    RESULT_VARIABLE reconcile_repeat_exit
    OUTPUT_VARIABLE reconcile_repeat_output
    ERROR_VARIABLE reconcile_repeat_error
)
string(JSON reconcile_repeat_raw GET "${reconcile_repeat_output}" reconciliationPreview reviewedPreview rawManifestBlake3)
string(JSON reconcile_repeat_semantic GET "${reconcile_repeat_output}" reconciliationPreview reviewedPreview semanticFingerprint)
string(JSON reconcile_repeat_live GET "${reconcile_repeat_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_repeat_selected ERROR_VARIABLE reconcile_repeat_selected_error
    GET "${reconcile_repeat_output}" reconciliationPreview selectedCreationIntent)
if(NOT reconcile_repeat_exit EQUAL 0 OR
    NOT reconcile_repeat_raw STREQUAL reconcile_raw_hash OR
    NOT reconcile_repeat_semantic STREQUAL reconcile_semantic_hash OR
    NOT reconcile_repeat_live STREQUAL "match" OR
    NOT reconcile_repeat_selected_error)
    message(FATAL_ERROR "Unchanged reconciliation preview identities must be deterministic: ${reconcile_repeat_error}")
endif()

# An explicit selected-create request adds only a pure E2 intent summary. It
# does not prove native absence, expose content bytes, or modify the workspace.
set(reconcile_selected_root "${workspace}/reconcile-selected-root")
set(reconcile_selected_manifest "${workspace}/reconcile-selected.json")
file(MAKE_DIRECTORY "${reconcile_selected_root}/src")
file(WRITE "${reconcile_selected_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"empty-file","path":"/src/empty.txt","kind":"file","content":""},{"id":"other-empty-file","path":"/src/other-empty.txt","kind":"file","content":""},{"id":"binary-file","path":"/src/binary.dat","kind":"file","content":"\u0000A"}],"relationships":[]}]=])
creation_workspace_fingerprint("${reconcile_selected_root}" reconcile_selected_before)
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/empty.txt --json
    RESULT_VARIABLE reconcile_selected_exit
    OUTPUT_FILE "${workspace}/reconcile-selected.stdout.json"
    ERROR_VARIABLE reconcile_selected_error
)
file(READ "${workspace}/reconcile-selected.stdout.json" reconcile_selected_output)
file(SIZE "${workspace}/reconcile-selected.stdout.json" reconcile_selected_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_selected_output "selected create intent")
string(JSON reconcile_selected_output_bytes GET "${reconcile_selected_output}" reconciliationPreview output serializedBytes)
string(JSON reconcile_selected_handoff GET "${reconcile_selected_output}" reconciliationPreview output reviewableHandoff)
string(JSON reconcile_selected_ready GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_selected_attempted GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent preparationAttempted)
string(JSON reconcile_selected_status GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_selected_path GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent selectedRelativePath)
string(JSON reconcile_selected_id GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent desiredLogicalId)
string(JSON reconcile_selected_kind GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent desiredKind)
string(JSON reconcile_selected_preimage GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent preimage requiredState)
string(JSON reconcile_selected_observation GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_selected_native_absence GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
string(JSON reconcile_selected_size GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent desiredSizeBytes)
string(JSON reconcile_selected_desired_hash GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent desiredBlake3)
string(JSON reconcile_selected_intent_hash GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent intentIdentity)
string(JSON reconcile_selected_raw_hash GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent rawManifestBlake3)
string(JSON reconcile_selected_c2_hash GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent c2SemanticFingerprint)
string(JSON reconcile_selected_parent_count GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent parentsSourceCount)
string(JSON reconcile_selected_parent_returned GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent parentsReturned)
string(JSON reconcile_selected_parent_path GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent parents 0 relativePath)
string(JSON reconcile_selected_parent_id GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent parents 0 physicalId)
string(JSON reconcile_selected_parent_kind GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent parents 0 kind)
string(JSON reconcile_selected_deferred_entries GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent deferredScope previewEntries)
string(JSON reconcile_selected_deferred_creates GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent deferredScope otherCreateCandidates)
string(JSON reconcile_selected_deferred_updates GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent deferredScope deferredUpdateCandidates)
string(JSON reconcile_selected_deferred_unchanged GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent deferredScope unchangedEntries)
string(JSON reconcile_selected_desired_policy GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent appliedPolicies desiredManifestPolicyVersion)
string(JSON reconcile_selected_authority GET "${reconcile_selected_output}" reconciliationPreview selectedCreationIntent authority established)
string(FIND "${reconcile_selected_output}" "\\u0000A" reconcile_selected_payload_leak)
string(FIND "${reconcile_selected_output}" "${reconcile_selected_root}" reconcile_selected_root_leak)
string(FIND "${reconcile_selected_output}" "${reconcile_selected_manifest}" reconcile_selected_manifest_leak)
creation_workspace_fingerprint("${reconcile_selected_root}" reconcile_selected_after)
if(NOT reconcile_selected_exit EQUAL 0 OR NOT reconcile_selected_handoff OR
    NOT reconcile_selected_ready OR NOT reconcile_selected_attempted OR
    NOT reconcile_selected_status STREQUAL "ready" OR
    NOT reconcile_selected_path STREQUAL "src/empty.txt" OR
    NOT reconcile_selected_id STREQUAL "empty-file" OR
    NOT reconcile_selected_kind STREQUAL "regular_file" OR
    NOT reconcile_selected_preimage STREQUAL "absent" OR
    NOT reconcile_selected_observation STREQUAL "not_observed_in_snapshot" OR
    reconcile_selected_native_absence OR NOT reconcile_selected_size EQUAL 0 OR
    NOT reconcile_selected_parent_count EQUAL 1 OR
    NOT reconcile_selected_parent_returned EQUAL 1 OR
    NOT reconcile_selected_parent_path STREQUAL "src" OR
    NOT reconcile_selected_parent_kind STREQUAL "directory" OR
    reconcile_selected_parent_id STREQUAL "" OR reconcile_selected_authority OR
    NOT reconcile_selected_deferred_entries EQUAL 4 OR
    NOT reconcile_selected_deferred_creates EQUAL 2 OR
    NOT reconcile_selected_deferred_updates EQUAL 0 OR
    NOT reconcile_selected_deferred_unchanged EQUAL 1 OR
    NOT reconcile_selected_desired_policy STREQUAL "bf-desired-manifest-v1" OR
    reconcile_selected_payload_leak GREATER_EQUAL 0 OR
    reconcile_selected_root_leak GREATER_EQUAL 0 OR
    reconcile_selected_manifest_leak GREATER_EQUAL 0 OR
    NOT reconcile_selected_output_bytes EQUAL reconcile_selected_stdout_bytes OR
    NOT reconcile_selected_before STREQUAL reconcile_selected_after OR
    EXISTS "${reconcile_selected_root}/src/empty.txt")
    message(FATAL_ERROR "Selected E2 output must be bounded, non-authoritative, and read-only: ${reconcile_selected_error}\n${reconcile_selected_output}")
endif()
foreach(selected_hash IN ITEMS reconcile_selected_desired_hash reconcile_selected_intent_hash
        reconcile_selected_raw_hash reconcile_selected_c2_hash)
    string(LENGTH "${${selected_hash}}" selected_hash_length)
    if(NOT selected_hash_length EQUAL 64)
        message(FATAL_ERROR "Selected E2 identity fields must be exact BLAKE3 digests")
    endif()
endforeach()

# D3 update review is an opt-in read-only D2A pass over all existing-file
# UpdateCandidates. It adds a third distinct full workspace scan and only
# exposes exact typed summaries, never payload bytes or a published journal.
set(reconcile_update_root "${workspace}/reconcile-update-review-root")
set(reconcile_update_manifest "${workspace}/reconcile-update-review.json")
file(MAKE_DIRECTORY "${reconcile_update_root}/src")
file(WRITE "${reconcile_update_root}/src/a.bin" "old-a")
file(WRITE "${reconcile_update_root}/src/b.bin" "old-b")
file(WRITE "${reconcile_update_root}/src/extra.bin" "D3_UNMANAGED_SENTINEL")
file(WRITE "${reconcile_update_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"a","path":"/src/a.bin","kind":"file","content":"D3_DESIRED_SECRET_A"},{"id":"b","path":"/src/b.bin","kind":"file","content":"D3_DESIRED_SECRET_B"},{"id":"later","path":"/src/later.bin","kind":"file","content":"defer me"}],"relationships":[]}]=])
creation_workspace_fingerprint("${reconcile_update_root}" reconcile_update_before)
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_update_root}" --manifest-file "${reconcile_update_manifest}"
        --review-updates --json
    RESULT_VARIABLE reconcile_update_exit
    OUTPUT_FILE "${workspace}/reconcile-update-review.stdout.json"
    ERROR_VARIABLE reconcile_update_error
)
file(READ "${workspace}/reconcile-update-review.stdout.json" reconcile_update_output)
file(SIZE "${workspace}/reconcile-update-review.stdout.json" reconcile_update_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_update_output "D3 update batch review")
string(JSON reconcile_update_status GET "${reconcile_update_output}" reconciliationPreview updateBatchReview status)
string(JSON reconcile_update_reviewable GET "${reconcile_update_output}" reconciliationPreview updateBatchReview reviewable)
string(JSON reconcile_update_source_count GET "${reconcile_update_output}" reconciliationPreview updateBatchReview orderedTargetsSourceCount)
string(JSON reconcile_update_returned GET "${reconcile_update_output}" reconciliationPreview updateBatchReview orderedTargetsReturned)
string(JSON reconcile_update_first GET "${reconcile_update_output}" reconciliationPreview updateBatchReview orderedTargets 0 relativePath)
string(JSON reconcile_update_second GET "${reconcile_update_output}" reconciliationPreview updateBatchReview orderedTargets 1 relativePath)
string(JSON reconcile_update_scan_count GET "${reconcile_update_output}" reconciliationPreview observationCounts workspaceFullScans total)
string(JSON reconcile_update_d2a_scan GET "${reconcile_update_output}" reconciliationPreview updateBatchReview metrics d2aFreshScanAttempted)
string(JSON reconcile_update_manifest_evidence GET "${reconcile_update_output}" reconciliationPreview observationCounts manifestValidatedEvidenceObservations)
string(JSON reconcile_update_manifest_bytes GET "${reconcile_update_output}" reconciliationPreview observationCounts manifestInputBytesRead)
string(JSON reconcile_update_create_deferred GET "${reconcile_update_output}" reconciliationPreview updateBatchReview deferredScope deferredCreateCandidates)
string(JSON reconcile_update_extra_info GET "${reconcile_update_output}" reconciliationPreview updateBatchReview deferredScope informationalUnmanagedExtras)
string(JSON reconcile_update_version GET "${reconcile_update_output}" reconciliationPreview updateBatchReview v1JournalVersion)
string(JSON reconcile_update_serialized GET "${reconcile_update_output}" reconciliationPreview output serializedBytes)
string(FIND "${reconcile_update_output}" "${reconcile_update_root}" reconcile_update_root_leak)
string(FIND "${reconcile_update_output}" "${reconcile_update_manifest}" reconcile_update_manifest_leak)
string(FIND "${reconcile_update_output}" "D3_DESIRED_SECRET" reconcile_update_desired_leak)
string(FIND "${reconcile_update_output}" "D3_UNMANAGED_SENTINEL" reconcile_update_extra_leak)
creation_workspace_fingerprint("${reconcile_update_root}" reconcile_update_after)
file(READ "${reconcile_update_root}/src/a.bin" reconcile_update_before_a)
file(READ "${reconcile_update_root}/src/b.bin" reconcile_update_before_b)
if(NOT reconcile_update_exit EQUAL 0 OR NOT reconcile_update_status STREQUAL "ready" OR
    NOT reconcile_update_reviewable OR NOT reconcile_update_source_count EQUAL 2 OR
    NOT reconcile_update_returned EQUAL 2 OR NOT reconcile_update_first STREQUAL "src/a.bin" OR
    NOT reconcile_update_second STREQUAL "src/b.bin" OR
    NOT reconcile_update_scan_count EQUAL 3 OR NOT reconcile_update_d2a_scan OR
    NOT reconcile_update_manifest_evidence EQUAL 1 OR
    NOT reconcile_update_manifest_bytes GREATER 0 OR
    NOT reconcile_update_create_deferred EQUAL 1 OR NOT reconcile_update_extra_info EQUAL 1 OR
    NOT reconcile_update_version EQUAL 1 OR
    NOT reconcile_update_serialized EQUAL reconcile_update_stdout_bytes OR
    reconcile_update_root_leak GREATER_EQUAL 0 OR reconcile_update_manifest_leak GREATER_EQUAL 0 OR
    reconcile_update_desired_leak GREATER_EQUAL 0 OR reconcile_update_extra_leak GREATER_EQUAL 0 OR
    NOT reconcile_update_before_a STREQUAL "old-a" OR NOT reconcile_update_before_b STREQUAL "old-b" OR
    EXISTS "${reconcile_update_root}/src/later.bin" OR
    EXISTS "${reconcile_update_root}/.bootstrapforge")
    message(FATAL_ERROR "D3 update review must be exact, ordered, bounded, non-disclosing, and read-only: ${reconcile_update_error}\n${reconcile_update_output}")
endif()
foreach(reconcile_update_hash_field IN ITEMS d1BatchBlake3 journalPayloadIntegrityBlake3
        journalEncodedBlake3 rawManifestBlake3 c2SemanticFingerprint workspaceRootIdentityBlake3)
    string(JSON reconcile_update_hash GET "${reconcile_update_output}" reconciliationPreview updateBatchReview ${reconcile_update_hash_field})
    string(LENGTH "${reconcile_update_hash}" reconcile_update_hash_length)
    if(NOT reconcile_update_hash_length EQUAL 64)
        message(FATAL_ERROR "D3 review must expose the actual ${reconcile_update_hash_field} value")
    endif()
endforeach()

# D1 ordering folds ASCII case before exact-spelling tie-break. Raw lexical
# ordering would put each uppercase B target ahead of its lowercase a peer.
set(reconcile_mixed_case_root "${workspace}/reconcile-mixed-case-root")
set(reconcile_mixed_case_manifest "${workspace}/reconcile-mixed-case.json")
file(MAKE_DIRECTORY "${reconcile_mixed_case_root}/nested")
file(WRITE "${reconcile_mixed_case_root}/a.txt" "old root lowercase")
file(WRITE "${reconcile_mixed_case_root}/B.txt" "old root uppercase")
file(WRITE "${reconcile_mixed_case_root}/nested/a.txt" "old nested lowercase")
file(WRITE "${reconcile_mixed_case_root}/nested/B.txt" "old nested uppercase")
file(WRITE "${reconcile_mixed_case_manifest}"
    [=[{"version":1,"resources":[{"id":"nested","path":"/nested","kind":"directory"},{"id":"root-upper","path":"/B.txt","kind":"file","content":"new root uppercase"},{"id":"root-lower","path":"/a.txt","kind":"file","content":"new root lowercase"},{"id":"nested-upper","path":"/nested/B.txt","kind":"file","content":"new nested uppercase"},{"id":"nested-lower","path":"/nested/a.txt","kind":"file","content":"new nested lowercase"}],"relationships":[]}]=])
creation_workspace_fingerprint("${reconcile_mixed_case_root}" reconcile_mixed_case_before)
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_mixed_case_root}"
        --manifest-file "${reconcile_mixed_case_manifest}"
        --review-updates --json
    RESULT_VARIABLE reconcile_mixed_case_exit
    OUTPUT_FILE "${workspace}/reconcile-mixed-case.stdout.json"
    ERROR_VARIABLE reconcile_mixed_case_error
)
file(READ "${workspace}/reconcile-mixed-case.stdout.json" reconcile_mixed_case_output)
file(SIZE "${workspace}/reconcile-mixed-case.stdout.json" reconcile_mixed_case_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_mixed_case_output "D3 mixed-case update review")
string(JSON reconcile_mixed_case_status GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview status)
string(JSON reconcile_mixed_case_reviewable GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview reviewable)
string(JSON reconcile_mixed_case_count GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview orderedTargetsSourceCount)
string(JSON reconcile_mixed_case_0 GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview orderedTargets 0 relativePath)
string(JSON reconcile_mixed_case_1 GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview orderedTargets 1 relativePath)
string(JSON reconcile_mixed_case_2 GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview orderedTargets 2 relativePath)
string(JSON reconcile_mixed_case_3 GET "${reconcile_mixed_case_output}" reconciliationPreview updateBatchReview orderedTargets 3 relativePath)
string(JSON reconcile_mixed_case_serialized GET "${reconcile_mixed_case_output}" reconciliationPreview output serializedBytes)
creation_workspace_fingerprint("${reconcile_mixed_case_root}" reconcile_mixed_case_after)
if(NOT reconcile_mixed_case_exit EQUAL 0 OR NOT reconcile_mixed_case_status STREQUAL "ready" OR
    NOT reconcile_mixed_case_reviewable OR NOT reconcile_mixed_case_count EQUAL 4 OR
    NOT reconcile_mixed_case_0 STREQUAL "a.txt" OR NOT reconcile_mixed_case_1 STREQUAL "B.txt" OR
    NOT reconcile_mixed_case_2 STREQUAL "nested/a.txt" OR NOT reconcile_mixed_case_3 STREQUAL "nested/B.txt" OR
    NOT reconcile_mixed_case_serialized EQUAL reconcile_mixed_case_stdout_bytes OR
    NOT reconcile_mixed_case_before STREQUAL reconcile_mixed_case_after OR
    EXISTS "${reconcile_mixed_case_root}/.bootstrapforge")
    message(FATAL_ERROR "D3 mixed-case D1 order must remain reviewable and read-only: ${reconcile_mixed_case_error}\n${reconcile_mixed_case_output}")
endif()

# Root-level creation candidates have no parent chain, but still get their
# observation only from a successful typed E2 intent.
set(reconcile_selected_root_level "${workspace}/reconcile-selected-root-level")
set(reconcile_selected_root_level_manifest "${workspace}/reconcile-selected-root-level.json")
file(MAKE_DIRECTORY "${reconcile_selected_root_level}")
file(WRITE "${reconcile_selected_root_level_manifest}"
    [=[{"version":1,"resources":[{"id":"root-empty","path":"/root-empty.txt","kind":"file","content":""}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root_level}"
        --manifest-file "${reconcile_selected_root_level_manifest}"
        --select-create root-empty.txt --json
    RESULT_VARIABLE reconcile_selected_root_level_exit
    OUTPUT_VARIABLE reconcile_selected_root_level_output
    ERROR_VARIABLE reconcile_selected_root_level_error
)
string(JSON reconcile_selected_root_level_status GET "${reconcile_selected_root_level_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_selected_root_level_observation GET "${reconcile_selected_root_level_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_selected_root_level_native_absence GET "${reconcile_selected_root_level_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
string(JSON reconcile_selected_root_level_parent_count GET "${reconcile_selected_root_level_output}" reconciliationPreview selectedCreationIntent parentsSourceCount)
if(NOT reconcile_selected_root_level_exit EQUAL 0 OR
    NOT reconcile_selected_root_level_status STREQUAL "ready" OR
    NOT reconcile_selected_root_level_observation STREQUAL "not_observed_in_snapshot" OR
    reconcile_selected_root_level_native_absence OR
    NOT reconcile_selected_root_level_parent_count EQUAL 0 OR
    EXISTS "${reconcile_selected_root_level}/root-empty.txt")
    message(FATAL_ERROR "A root-level Ready E2 intent must report its typed observation without creating a target: ${reconcile_selected_root_level_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/empty.txt --json
    RESULT_VARIABLE reconcile_selected_repeat_exit
    OUTPUT_VARIABLE reconcile_selected_repeat_output
    ERROR_VARIABLE reconcile_selected_repeat_error
)
string(JSON reconcile_selected_repeat_intent GET "${reconcile_selected_repeat_output}" reconciliationPreview selectedCreationIntent intentIdentity)
if(NOT reconcile_selected_repeat_exit EQUAL 0 OR
    NOT reconcile_selected_repeat_intent STREQUAL reconcile_selected_intent_hash)
    message(FATAL_ERROR "The selected E2 intent identity must be deterministic: ${reconcile_selected_repeat_error}")
endif()

file(WRITE "${reconcile_selected_manifest}"
    [=[{ "version" : 1, "resources" : [ { "id" : "src", "path" : "/src", "kind" : "directory" }, { "id" : "empty-file", "path" : "/src/empty.txt", "kind" : "file", "content" : "" }, { "id" : "other-empty-file", "path" : "/src/other-empty.txt", "kind" : "file", "content" : "" }, { "id" : "binary-file", "path" : "/src/binary.dat", "kind" : "file", "content" : "\u0000A" } ], "relationships" : [ ] }]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/empty.txt --json
    RESULT_VARIABLE reconcile_selected_format_exit
    OUTPUT_VARIABLE reconcile_selected_format_output
    ERROR_VARIABLE reconcile_selected_format_error
)
string(JSON reconcile_selected_format_intent GET "${reconcile_selected_format_output}" reconciliationPreview selectedCreationIntent intentIdentity)
string(JSON reconcile_selected_format_raw GET "${reconcile_selected_format_output}" reconciliationPreview selectedCreationIntent rawManifestBlake3)
string(JSON reconcile_selected_format_c2 GET "${reconcile_selected_format_output}" reconciliationPreview selectedCreationIntent c2SemanticFingerprint)
if(NOT reconcile_selected_format_exit EQUAL 0 OR
    reconcile_selected_format_intent STREQUAL reconcile_selected_intent_hash OR
    reconcile_selected_format_raw STREQUAL reconcile_selected_raw_hash OR
    NOT reconcile_selected_format_c2 STREQUAL reconcile_selected_c2_hash)
    message(FATAL_ERROR "E2 must bind exact raw manifest bytes while retaining semantic C2 identity across formatting: ${reconcile_selected_format_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/other-empty.txt --json
    RESULT_VARIABLE reconcile_selected_path_exit
    OUTPUT_VARIABLE reconcile_selected_path_output
    ERROR_VARIABLE reconcile_selected_path_error
)
string(JSON reconcile_selected_path_intent GET "${reconcile_selected_path_output}" reconciliationPreview selectedCreationIntent intentIdentity)
string(JSON reconcile_selected_path_desired_hash GET "${reconcile_selected_path_output}" reconciliationPreview selectedCreationIntent desiredBlake3)
if(NOT reconcile_selected_path_exit EQUAL 0 OR
    reconcile_selected_path_intent STREQUAL reconcile_selected_intent_hash OR
    NOT reconcile_selected_path_desired_hash STREQUAL reconcile_selected_desired_hash)
    message(FATAL_ERROR "E2 must bind selected path separately from identical desired bytes: ${reconcile_selected_path_error}")
endif()

set(reconcile_selected_changed_manifest "${workspace}/reconcile-selected-content-change.json")
file(WRITE "${reconcile_selected_changed_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"empty-file","path":"/src/empty.txt","kind":"file","content":"x"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_changed_manifest}"
        --select-create src/empty.txt --json
    RESULT_VARIABLE reconcile_selected_content_exit
    OUTPUT_VARIABLE reconcile_selected_content_output
    ERROR_VARIABLE reconcile_selected_content_error
)
string(JSON reconcile_selected_content_intent GET "${reconcile_selected_content_output}" reconciliationPreview selectedCreationIntent intentIdentity)
string(JSON reconcile_selected_content_size GET "${reconcile_selected_content_output}" reconciliationPreview selectedCreationIntent desiredSizeBytes)
if(NOT reconcile_selected_content_exit EQUAL 0 OR
    reconcile_selected_content_intent STREQUAL reconcile_selected_intent_hash OR
    NOT reconcile_selected_content_size EQUAL 1)
    message(FATAL_ERROR "E2 must bind changed desired bytes at the same selected path: ${reconcile_selected_content_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/binary.dat --json
    RESULT_VARIABLE reconcile_nul_selected_exit
    OUTPUT_VARIABLE reconcile_nul_selected_output
    ERROR_VARIABLE reconcile_nul_selected_error
)
string(JSON reconcile_nul_selected_size GET "${reconcile_nul_selected_output}" reconciliationPreview selectedCreationIntent desiredSizeBytes)
string(JSON reconcile_nul_selected_hash GET "${reconcile_nul_selected_output}" reconciliationPreview selectedCreationIntent desiredBlake3)
string(JSON reconcile_nul_selected_observation GET "${reconcile_nul_selected_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_nul_selected_native_absence GET "${reconcile_nul_selected_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
string(FIND "${reconcile_nul_selected_output}" "\\u0000A" reconcile_nul_payload_leak)
if(NOT reconcile_nul_selected_exit EQUAL 0 OR NOT reconcile_nul_selected_size EQUAL 2 OR
    reconcile_nul_selected_hash STREQUAL reconcile_selected_desired_hash OR
    NOT reconcile_nul_selected_observation STREQUAL "not_observed_in_snapshot" OR
    reconcile_nul_selected_native_absence OR
    reconcile_nul_payload_leak GREATER_EQUAL 0)
    message(FATAL_ERROR "Selected E2 must report exact binary desired size/hash without payload bytes: ${reconcile_nul_selected_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create Src/empty.txt --json
    RESULT_VARIABLE reconcile_case_selected_exit
    OUTPUT_VARIABLE reconcile_case_selected_output
    ERROR_VARIABLE reconcile_case_selected_error
)
string(JSON reconcile_case_selected_status GET "${reconcile_case_selected_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_case_selected_reason GET "${reconcile_case_selected_output}" reconciliationPreview selectedCreationIntent reason)
string(JSON reconcile_case_selected_ready GET "${reconcile_case_selected_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_case_selected_observation_type TYPE "${reconcile_case_selected_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_case_selected_native_absence GET "${reconcile_case_selected_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_case_selected_exit EQUAL 7 OR
    NOT reconcile_case_selected_status STREQUAL "blocked" OR
    NOT reconcile_case_selected_reason STREQUAL "selected_path_case_mismatch" OR
    reconcile_case_selected_ready OR
    NOT reconcile_case_selected_observation_type STREQUAL "NULL" OR
    reconcile_case_selected_native_absence)
    message(FATAL_ERROR "Selection must preserve exact canonical case and block mismatches: ${reconcile_case_selected_error}")
endif()

set(reconcile_selected_update_root "${workspace}/reconcile-selected-update-root")
set(reconcile_selected_update_manifest "${workspace}/reconcile-selected-update.json")
file(MAKE_DIRECTORY "${reconcile_selected_update_root}/src")
file(WRITE "${reconcile_selected_update_root}/src/update.txt" "old")
file(WRITE "${reconcile_selected_update_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"update","path":"/src/update.txt","kind":"file","content":"new"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_update_root}" --manifest-file "${reconcile_selected_update_manifest}"
        --select-create src/update.txt --json
    RESULT_VARIABLE reconcile_selected_update_exit
    OUTPUT_VARIABLE reconcile_selected_update_output
    ERROR_VARIABLE reconcile_selected_update_error
)
string(JSON reconcile_selected_update_status GET "${reconcile_selected_update_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_selected_update_reason GET "${reconcile_selected_update_output}" reconciliationPreview selectedCreationIntent reason)
string(JSON reconcile_selected_update_live GET "${reconcile_selected_update_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_selected_update_message GET "${reconcile_selected_update_output}" message)
string(JSON reconcile_selected_update_observation_type TYPE "${reconcile_selected_update_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_selected_update_native_absence GET "${reconcile_selected_update_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_selected_update_exit EQUAL 7 OR
    NOT reconcile_selected_update_status STREQUAL "blocked" OR
    NOT reconcile_selected_update_reason STREQUAL "selected_preview_entry_not_create_candidate" OR
    NOT reconcile_selected_update_live STREQUAL "match" OR
    NOT reconcile_selected_update_message MATCHES "selected create intent" OR
    NOT reconcile_selected_update_observation_type STREQUAL "NULL" OR
    reconcile_selected_update_native_absence)
    message(FATAL_ERROR "An existing-file update must remain outside the selected-create E2 scope: ${reconcile_selected_update_error}")
endif()

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src --json
    RESULT_VARIABLE reconcile_selected_directory_exit
    OUTPUT_VARIABLE reconcile_selected_directory_output
    ERROR_VARIABLE reconcile_selected_directory_error
)
string(JSON reconcile_selected_directory_status GET "${reconcile_selected_directory_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_selected_directory_reason GET "${reconcile_selected_directory_output}" reconciliationPreview selectedCreationIntent reason)
string(JSON reconcile_selected_directory_observation_type TYPE "${reconcile_selected_directory_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_selected_directory_native_absence GET "${reconcile_selected_directory_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_selected_directory_exit EQUAL 7 OR
    NOT reconcile_selected_directory_status STREQUAL "blocked" OR
    NOT reconcile_selected_directory_reason STREQUAL "selected_resource_not_file" OR
    NOT reconcile_selected_directory_observation_type STREQUAL "NULL" OR
    reconcile_selected_directory_native_absence)
    message(FATAL_ERROR "A selected directory must be rejected as a non-file intent: ${reconcile_selected_directory_error}")
endif()

file(WRITE "${reconcile_selected_root}/src/unmanaged.txt" "unmanaged")
creation_workspace_fingerprint("${reconcile_selected_root}" reconcile_selected_failures_before)
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/unmanaged.txt --json
    RESULT_VARIABLE reconcile_selected_extra_exit
    OUTPUT_VARIABLE reconcile_selected_extra_output
    ERROR_VARIABLE reconcile_selected_extra_error
)
string(JSON reconcile_selected_extra_reason GET "${reconcile_selected_extra_output}" reconciliationPreview selectedCreationIntent reason)
string(JSON reconcile_selected_extra_action GET "${reconcile_selected_extra_output}" reconciliationPreview reviewedPreview actionCounts unmanaged_extra)
string(JSON reconcile_selected_extra_observation_type TYPE "${reconcile_selected_extra_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_selected_extra_native_absence GET "${reconcile_selected_extra_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_selected_extra_exit EQUAL 7 OR
    NOT reconcile_selected_extra_reason STREQUAL "selected_resource_missing" OR
    NOT reconcile_selected_extra_action EQUAL 1 OR
    NOT reconcile_selected_extra_observation_type STREQUAL "NULL" OR
    reconcile_selected_extra_native_absence)
    message(FATAL_ERROR "An unmanaged extra must not become a desired create selection: ${reconcile_selected_extra_error}")
endif()

set(reconcile_missing_parent_manifest "${workspace}/reconcile-missing-parent.json")
file(WRITE "${reconcile_missing_parent_manifest}"
    [=[{"version":1,"resources":[{"id":"missing","path":"/missing","kind":"directory"},{"id":"child","path":"/missing/child.txt","kind":"file","content":"x"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_missing_parent_manifest}"
        --select-create missing/child.txt --json
    RESULT_VARIABLE reconcile_missing_parent_exit
    OUTPUT_VARIABLE reconcile_missing_parent_output
    ERROR_VARIABLE reconcile_missing_parent_error
)
string(JSON reconcile_missing_parent_live GET "${reconcile_missing_parent_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_missing_parent_intent_status GET "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_missing_parent_intent_reason GET "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent reason)
string(JSON reconcile_missing_parent_attempted GET "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent preparationAttempted)
string(JSON reconcile_missing_parent_reviewable GET "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_missing_parent_observation_type TYPE "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_missing_parent_native_absence GET "${reconcile_missing_parent_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
string(JSON reconcile_missing_parent_message GET "${reconcile_missing_parent_output}" message)
if(NOT reconcile_missing_parent_exit EQUAL 7 OR
    NOT reconcile_missing_parent_live STREQUAL "match" OR
    NOT reconcile_missing_parent_intent_status STREQUAL "blocked" OR
    NOT reconcile_missing_parent_intent_reason STREQUAL "parent_not_observed_directory" OR
    NOT reconcile_missing_parent_attempted OR reconcile_missing_parent_reviewable OR
    NOT reconcile_missing_parent_observation_type STREQUAL "NULL" OR
    reconcile_missing_parent_native_absence OR
    NOT reconcile_missing_parent_message MATCHES "selected create intent")
    message(FATAL_ERROR "A selection without observed existing parents must fail closed: ${reconcile_missing_parent_error}")
endif()

foreach(invalid_selected_path IN ITEMS src/ src/../escape "src\\empty.txt")
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" reconcile-preview
            --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
            --select-create "${invalid_selected_path}" --json
        RESULT_VARIABLE invalid_selected_exit
        OUTPUT_VARIABLE invalid_selected_output
        ERROR_VARIABLE invalid_selected_error
    )
    string(JSON invalid_selected_status GET "${invalid_selected_output}" status)
    if(NOT invalid_selected_exit EQUAL 2 OR
        NOT invalid_selected_status STREQUAL "invalid_arguments")
        message(FATAL_ERROR "Unsafe/noncanonical selection must reject in argument parsing: ${invalid_selected_error}")
    endif()
endforeach()
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_selected_root}" --manifest-file "${reconcile_selected_manifest}"
        --select-create src/empty.txt --select-create src/binary.dat --json
    RESULT_VARIABLE duplicate_selected_exit
    OUTPUT_VARIABLE duplicate_selected_output
    ERROR_VARIABLE duplicate_selected_error
)
string(JSON duplicate_selected_status GET "${duplicate_selected_output}" status)
if(NOT duplicate_selected_exit EQUAL 2 OR
    NOT duplicate_selected_status STREQUAL "invalid_arguments")
    message(FATAL_ERROR "Duplicate create selection must reject before scan: ${duplicate_selected_error}")
endif()
creation_workspace_fingerprint("${reconcile_selected_root}" reconcile_selected_failures_after)
if(NOT reconcile_selected_failures_before STREQUAL reconcile_selected_failures_after OR
    EXISTS "${reconcile_selected_root}/src/empty.txt" OR
    EXISTS "${reconcile_selected_root}/src/binary.dat" OR
    EXISTS "${reconcile_selected_root}/src/other-empty.txt")
    message(FATAL_ERROR "Selected-intent successes and refusals must not create or modify workspace targets")
endif()

# JSON formatting changes provenance while preserving semantic preview identity.
file(WRITE "${reconcile_manifest}"
    [=[{ "version" : 1, "resources" : [ { "id" : "src", "path" : "/src", "kind" : "directory" }, { "id" : "new-file", "path" : "/src/new.txt", "kind" : "file", "content" : "RECONCILE_PREVIEW_SECRET" } ], "relationships" : [ ] }]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_manifest}" --json
    RESULT_VARIABLE reconcile_format_exit
    OUTPUT_VARIABLE reconcile_format_output
    ERROR_VARIABLE reconcile_format_error
)
string(JSON reconcile_format_raw GET "${reconcile_format_output}" reconciliationPreview reviewedPreview rawManifestBlake3)
string(JSON reconcile_format_semantic GET "${reconcile_format_output}" reconciliationPreview reviewedPreview semanticFingerprint)
string(JSON reconcile_format_live GET "${reconcile_format_output}" reconciliationPreview liveRevalidation status)
if(NOT reconcile_format_exit EQUAL 0 OR
    reconcile_format_raw STREQUAL reconcile_raw_hash OR
    NOT reconcile_format_semantic STREQUAL reconcile_semantic_hash OR
    NOT reconcile_format_live STREQUAL "match")
    message(FATAL_ERROR "Manifest formatting must change raw provenance without changing semantic identity: ${reconcile_format_error}")
endif()

# A newly present file is included in this invocation's C2 evidence as an
# unmanaged extra; C3 then confirms that same bounded scope during its rescan.
file(WRITE "${reconcile_root}/src/unmanaged.txt" "unmanaged")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_manifest}" --json
    RESULT_VARIABLE reconcile_changed_exit
    OUTPUT_VARIABLE reconcile_changed_output
    ERROR_VARIABLE reconcile_changed_error
)
string(JSON reconcile_changed_live GET "${reconcile_changed_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_changed_scope GET "${reconcile_changed_output}" reconciliationPreview liveRevalidation scopeComparisonMatches)
string(JSON reconcile_changed_semantic GET "${reconcile_changed_output}" reconciliationPreview reviewedPreview semanticFingerprint)
string(JSON reconcile_extra_action GET "${reconcile_changed_output}" reconciliationPreview reviewedPreview entries 2 action)
if(NOT reconcile_changed_exit EQUAL 0 OR
    NOT reconcile_changed_live STREQUAL "match" OR NOT reconcile_changed_scope OR
    reconcile_changed_semantic STREQUAL reconcile_semantic_hash OR
    NOT reconcile_extra_action STREQUAL "unmanaged_extra")
    message(FATAL_ERROR "C3 must report workspace drift and unmanaged extras: ${reconcile_changed_error}\n${reconcile_changed_output}")
endif()

# Existing-file differences remain informational update candidates.
set(reconcile_update_root "${workspace}/reconcile-update-root")
set(reconcile_update_manifest "${workspace}/reconcile-update.json")
file(MAKE_DIRECTORY "${reconcile_update_root}/src")
file(WRITE "${reconcile_update_root}/src/update.txt" "old bytes")
file(WRITE "${reconcile_update_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"update","path":"/src/update.txt","kind":"file","content":"new bytes"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_update_root}" --manifest-file "${reconcile_update_manifest}" --json
    RESULT_VARIABLE reconcile_update_exit
    OUTPUT_VARIABLE reconcile_update_output
    ERROR_VARIABLE reconcile_update_error
)
string(JSON reconcile_update_action GET "${reconcile_update_output}" reconciliationPreview reviewedPreview entries 1 action)
string(JSON reconcile_update_live GET "${reconcile_update_output}" reconciliationPreview liveRevalidation status)
if(NOT reconcile_update_exit EQUAL 0 OR
    NOT reconcile_update_action STREQUAL "update_candidate" OR
    NOT reconcile_update_live STREQUAL "match")
    message(FATAL_ERROR "Existing file changes must be informational update candidates: ${reconcile_update_error}")
endif()

# The input manifest is not implicitly excluded if it resides under the workspace.
set(reconcile_inside_manifest "${reconcile_update_root}/manifest-inside.json")
file(WRITE "${reconcile_inside_manifest}"
    [=[{"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_update_root}" --manifest-file "${reconcile_inside_manifest}" --json
    RESULT_VARIABLE reconcile_inside_exit
    OUTPUT_VARIABLE reconcile_inside_output
    ERROR_VARIABLE reconcile_inside_error
)
string(JSON reconcile_inside_path GET "${reconcile_inside_output}" reconciliationPreview reviewedPreview entries 0 relativePath)
string(JSON reconcile_inside_action GET "${reconcile_inside_output}" reconciliationPreview reviewedPreview entries 0 action)
if(NOT reconcile_inside_exit EQUAL 0 OR
    NOT reconcile_inside_path STREQUAL "manifest-inside.json" OR
    NOT reconcile_inside_action STREQUAL "unmanaged_extra")
    message(FATAL_ERROR "Manifest inside workspace must remain visible as an unmanaged extra: ${reconcile_inside_error}")
endif()

# Validation and scan failures retain distinct stage statuses and never create a missing root.
set(reconcile_invalid_manifest "${workspace}/reconcile-invalid.json")
file(WRITE "${reconcile_invalid_manifest}" "{not-json")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_invalid_manifest}"
        --select-create src/new.txt --json
    RESULT_VARIABLE reconcile_invalid_exit
    OUTPUT_VARIABLE reconcile_invalid_output
    ERROR_VARIABLE reconcile_invalid_error
)
string(JSON reconcile_invalid_validation GET "${reconcile_invalid_output}" reconciliationPreview validatedManifest status)
string(JSON reconcile_invalid_manifest_observations GET "${reconcile_invalid_output}" reconciliationPreview validatedManifest metrics validatedFileObservationCount)
string(JSON reconcile_invalid_scan GET "${reconcile_invalid_output}" reconciliationPreview initialScan status)
string(JSON reconcile_invalid_selected_attempted GET "${reconcile_invalid_output}" reconciliationPreview selectedCreationIntent preparationAttempted)
string(JSON reconcile_invalid_selected_observation_type TYPE "${reconcile_invalid_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_invalid_selected_native_absence GET "${reconcile_invalid_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_invalid_exit EQUAL 7 OR
    NOT reconcile_invalid_validation STREQUAL "blocked" OR
    NOT reconcile_invalid_manifest_observations EQUAL 0 OR
    NOT reconcile_invalid_scan STREQUAL "not_run" OR
    reconcile_invalid_selected_attempted OR
    NOT reconcile_invalid_selected_observation_type STREQUAL "NULL" OR
    reconcile_invalid_selected_native_absence)
    message(FATAL_ERROR "Invalid manifest must block before scan: ${reconcile_invalid_error}")
endif()

foreach(unsupported_manifest_kind IN ITEMS relationship symbolic-link)
    set(unsupported_manifest_file "${workspace}/reconcile-unsupported-${unsupported_manifest_kind}.json")
    if(unsupported_manifest_kind STREQUAL "relationship")
        file(WRITE "${unsupported_manifest_file}"
            [=[{"version":1,"resources":[{"id":"a","path":"/a","kind":"directory"},{"id":"b","path":"/b","kind":"directory"}],"relationships":[{"id":"edge","source":"a","target":"b"}]}]=])
    else()
        file(WRITE "${unsupported_manifest_file}"
            [=[{"version":1,"resources":[{"id":"link","path":"/link","kind":"symbolic-link","target":"target"}],"relationships":[]}]=])
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" reconcile-preview
            --workspace "${reconcile_root}" --manifest-file "${unsupported_manifest_file}"
            --select-create a --json
        RESULT_VARIABLE unsupported_manifest_exit
        OUTPUT_VARIABLE unsupported_manifest_output
        ERROR_VARIABLE unsupported_manifest_error
    )
    string(JSON unsupported_manifest_validation GET "${unsupported_manifest_output}" reconciliationPreview validatedManifest status)
    string(JSON unsupported_manifest_scan GET "${unsupported_manifest_output}" reconciliationPreview initialScan status)
    string(JSON unsupported_manifest_intent_attempted GET "${unsupported_manifest_output}" reconciliationPreview selectedCreationIntent preparationAttempted)
    string(JSON unsupported_manifest_intent_reviewable GET "${unsupported_manifest_output}" reconciliationPreview selectedCreationIntent reviewable)
    string(JSON unsupported_manifest_intent_observation_type TYPE "${unsupported_manifest_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
    string(JSON unsupported_manifest_intent_native_absence GET "${unsupported_manifest_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
    if(NOT unsupported_manifest_exit EQUAL 7 OR
        NOT unsupported_manifest_validation STREQUAL "unsupported" OR
        NOT unsupported_manifest_scan STREQUAL "not_run" OR
        unsupported_manifest_intent_attempted OR unsupported_manifest_intent_reviewable OR
        NOT unsupported_manifest_intent_observation_type STREQUAL "NULL" OR
        unsupported_manifest_intent_native_absence)
        message(FATAL_ERROR "Unsupported ${unsupported_manifest_kind} evidence must remain non-ready: ${unsupported_manifest_error}")
    endif()
endforeach()

# A blocked C2 preview with more diagnostics than it retains stays exit 7
# even though its diagnostic array is explicitly truncated.
set(reconcile_many_conflicts_root "${workspace}/reconcile-many-conflicts-root")
set(reconcile_many_conflicts_manifest "${workspace}/reconcile-many-conflicts.json")
file(MAKE_DIRECTORY "${reconcile_many_conflicts_root}")
set(reconcile_many_conflicts_resources "")
foreach(index RANGE 0 39)
    if(index GREATER 0)
        string(APPEND reconcile_many_conflicts_resources ",")
    endif()
    file(MAKE_DIRECTORY "${reconcile_many_conflicts_root}/conflict-${index}")
    string(APPEND reconcile_many_conflicts_resources
        "{\"id\":\"desired-${index}\",\"path\":\"/conflict-${index}\",\"kind\":\"file\",\"content\":\"x\"}")
endforeach()
file(WRITE "${reconcile_many_conflicts_manifest}"
    "{\"version\":1,\"resources\":[${reconcile_many_conflicts_resources}],\"relationships\":[]}")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_many_conflicts_root}" --manifest-file "${reconcile_many_conflicts_manifest}" --json
    RESULT_VARIABLE reconcile_many_conflicts_exit
    OUTPUT_FILE "${workspace}/reconcile-many-conflicts.stdout.json"
    ERROR_VARIABLE reconcile_many_conflicts_error
)
file(READ "${workspace}/reconcile-many-conflicts.stdout.json" reconcile_many_conflicts_output)
file(SIZE "${workspace}/reconcile-many-conflicts.stdout.json" reconcile_many_conflicts_stdout_bytes)
string(JSON reconcile_many_conflicts_status GET "${reconcile_many_conflicts_output}" status)
string(JSON reconcile_many_conflicts_validation GET "${reconcile_many_conflicts_output}" reconciliationPreview validatedManifest status)
string(JSON reconcile_many_conflicts_scan GET "${reconcile_many_conflicts_output}" reconciliationPreview initialScan status)
string(JSON reconcile_many_conflicts_preview GET "${reconcile_many_conflicts_output}" reconciliationPreview reviewedPreview status)
string(JSON reconcile_many_conflicts_live GET "${reconcile_many_conflicts_output}" reconciliationPreview liveRevalidation status)
string(JSON reconcile_many_conflicts_output_status GET "${reconcile_many_conflicts_output}" reconciliationPreview output status)
string(JSON reconcile_many_conflicts_reported_bytes GET "${reconcile_many_conflicts_output}" reconciliationPreview output serializedBytes)
string(JSON reconcile_many_conflicts_omitted GET "${reconcile_many_conflicts_output}" reconciliationPreview reviewedPreview diagnosticsOmitted)
if(NOT reconcile_many_conflicts_exit EQUAL 7 OR
    NOT reconcile_many_conflicts_status STREQUAL "filesystem_failure" OR
    NOT reconcile_many_conflicts_validation STREQUAL "ready" OR
    NOT reconcile_many_conflicts_scan STREQUAL "complete" OR
    NOT reconcile_many_conflicts_preview STREQUAL "blocked" OR
    NOT reconcile_many_conflicts_live STREQUAL "not_run" OR
    NOT reconcile_many_conflicts_output_status STREQUAL "truncated" OR
    reconcile_many_conflicts_omitted LESS_EQUAL 0 OR
    NOT reconcile_many_conflicts_reported_bytes EQUAL reconcile_many_conflicts_stdout_bytes)
    message(FATAL_ERROR "Blocked and truncated C2 evidence must preserve exit 7 and exact output size: ${reconcile_many_conflicts_error}")
endif()
assert_reconcile_array_counts("${reconcile_many_conflicts_output}" reviewedPreview diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "blocked C2 diagnostics")
assert_reconcile_array_counts("${reconcile_many_conflicts_output}" liveRevalidation pathEvidenceSourceCount pathEvidenceReturned pathEvidenceOmitted "not-run C3 paths")

# Desired/current kind conflicts remain explicit and do not reach C3.
set(reconcile_conflict_manifest "${workspace}/reconcile-conflict.json")
file(WRITE "${reconcile_conflict_manifest}"
    [=[{"version":1,"resources":[{"id":"src-as-file","path":"/src","kind":"file","content":"x"}],"relationships":[]}]=])
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_conflict_manifest}" --json
    RESULT_VARIABLE reconcile_conflict_exit
    OUTPUT_VARIABLE reconcile_conflict_output
    ERROR_VARIABLE reconcile_conflict_error
)
string(JSON reconcile_conflict_validation GET "${reconcile_conflict_output}" reconciliationPreview validatedManifest status)
string(JSON reconcile_conflict_scan GET "${reconcile_conflict_output}" reconciliationPreview initialScan status)
string(JSON reconcile_conflict_preview GET "${reconcile_conflict_output}" reconciliationPreview reviewedPreview status)
string(JSON reconcile_conflict_live GET "${reconcile_conflict_output}" reconciliationPreview liveRevalidation status)
if(NOT reconcile_conflict_exit EQUAL 7 OR
    NOT reconcile_conflict_validation STREQUAL "ready" OR
    NOT reconcile_conflict_scan STREQUAL "complete" OR
    NOT reconcile_conflict_preview STREQUAL "blocked" OR
    NOT reconcile_conflict_live STREQUAL "not_run")
    message(FATAL_ERROR "Desired/current kind conflict must stay blocked before C3: ${reconcile_conflict_error}")
endif()
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_root}" --manifest-file "${reconcile_conflict_manifest}"
        --select-create src --json
    RESULT_VARIABLE reconcile_conflict_selected_exit
    OUTPUT_VARIABLE reconcile_conflict_selected_output
    ERROR_VARIABLE reconcile_conflict_selected_error
)
string(JSON reconcile_conflict_selected_attempted GET "${reconcile_conflict_selected_output}" reconciliationPreview selectedCreationIntent preparationAttempted)
string(JSON reconcile_conflict_selected_status GET "${reconcile_conflict_selected_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_conflict_selected_handoff GET "${reconcile_conflict_selected_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_conflict_selected_observation_type TYPE "${reconcile_conflict_selected_output}" reconciliationPreview selectedCreationIntent preimage snapshotObservation)
string(JSON reconcile_conflict_selected_native_absence GET "${reconcile_conflict_selected_output}" reconciliationPreview selectedCreationIntent preimage nativeAbsenceVerified)
if(NOT reconcile_conflict_selected_exit EQUAL 7 OR reconcile_conflict_selected_attempted OR
    NOT reconcile_conflict_selected_status STREQUAL "not_run" OR
    reconcile_conflict_selected_handoff OR
    NOT reconcile_conflict_selected_observation_type STREQUAL "NULL" OR
    reconcile_conflict_selected_native_absence)
    message(FATAL_ERROR "Blocked C2 evidence must prevent E2 preparation: ${reconcile_conflict_selected_error}")
endif()

set(reconcile_missing_root "${workspace}/reconcile-missing-root")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_missing_root}" --manifest-file "${reconcile_manifest}" --json
    RESULT_VARIABLE reconcile_missing_exit
    OUTPUT_VARIABLE reconcile_missing_output
    ERROR_VARIABLE reconcile_missing_error
)
string(JSON reconcile_missing_validation GET "${reconcile_missing_output}" reconciliationPreview validatedManifest status)
string(JSON reconcile_missing_scan GET "${reconcile_missing_output}" reconciliationPreview initialScan status)
if(NOT reconcile_missing_exit EQUAL 7 OR
    NOT reconcile_missing_validation STREQUAL "ready" OR
    NOT reconcile_missing_scan STREQUAL "blocked" OR EXISTS "${reconcile_missing_root}")
    message(FATAL_ERROR "Missing workspace must be blocked without creating it: ${reconcile_missing_error}")
endif()

# A large but bounded result is emitted as one valid document with exact omissions.
set(reconcile_large_root "${workspace}/reconcile-large-root")
set(reconcile_large_manifest "${workspace}/reconcile-large.json")
file(MAKE_DIRECTORY "${reconcile_large_root}")
set(large_resources "")
set(long_id "")
foreach(index RANGE 1 220)
    string(APPEND long_id "x")
endforeach()
foreach(index RANGE 0 4299)
    if(index GREATER 0)
        string(APPEND large_resources ",")
    endif()
    string(APPEND large_resources "{\"id\":\"resource-${index}-${long_id}\",\"path\":\"/f${index}\",\"kind\":\"file\",\"content\":\"x\"}")
endforeach()
file(WRITE "${reconcile_large_manifest}"
    "{\"version\":1,\"resources\":[${large_resources}],\"relationships\":[]}")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_large_root}" --manifest-file "${reconcile_large_manifest}" --json
    RESULT_VARIABLE reconcile_large_exit
    OUTPUT_FILE "${workspace}/reconcile-preview-truncated.stdout.json"
    ERROR_VARIABLE reconcile_large_error
)
file(READ "${workspace}/reconcile-preview-truncated.stdout.json" reconcile_large_output)
file(SIZE "${workspace}/reconcile-preview-truncated.stdout.json" reconcile_large_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_large_output "reconcile-preview truncated output")
string(JSON reconcile_large_schema ERROR_VARIABLE reconcile_large_parse_error GET "${reconcile_large_output}" schemaVersion)
string(JSON reconcile_large_output_status GET "${reconcile_large_output}" reconciliationPreview output status)
string(JSON reconcile_large_reviewable GET "${reconcile_large_output}" reconciliationPreview output reviewableHandoff)
string(JSON reconcile_large_omitted GET "${reconcile_large_output}" reconciliationPreview output)
string(JSON reconcile_large_entry_omitted GET "${reconcile_large_output}" reconciliationPreview reviewedPreview entriesOmitted)
string(JSON reconcile_large_entry_source GET "${reconcile_large_output}" reconciliationPreview reviewedPreview entriesSourceCount)
string(JSON reconcile_large_reported_bytes GET "${reconcile_large_output}" reconciliationPreview output serializedBytes)
string(JSON reconcile_large_path_engine_omitted GET "${reconcile_large_output}" reconciliationPreview liveRevalidation pathEvidenceEngineOmitted)
string(JSON reconcile_large_path_source GET "${reconcile_large_output}" reconciliationPreview liveRevalidation pathEvidenceSourceCount)
if(reconcile_large_parse_error OR NOT reconcile_large_schema EQUAL 1 OR
    NOT reconcile_large_exit EQUAL 8 OR
    NOT reconcile_large_output_status STREQUAL "truncated" OR
    reconcile_large_reviewable OR reconcile_large_entry_omitted LESS_EQUAL 0 OR
    reconcile_large_path_engine_omitted LESS_EQUAL 0 OR
    NOT reconcile_large_entry_source EQUAL 4300 OR
    NOT reconcile_large_path_source EQUAL 4300 OR
    NOT reconcile_large_reported_bytes EQUAL reconcile_large_stdout_bytes OR
    reconcile_large_stdout_bytes LESS 1000000 OR
    reconcile_large_stdout_bytes GREATER 1048576)
    message(FATAL_ERROR "Large reconciliation output must be valid, bounded, and explicitly incomplete: ${reconcile_large_error}")
endif()
assert_reconcile_array_counts("${reconcile_large_output}" reviewedPreview entriesSourceCount entriesReturned entriesOmitted "truncated C2 entries")
assert_reconcile_array_counts("${reconcile_large_output}" liveRevalidation pathEvidenceSourceCount pathEvidenceReturned pathEvidenceOmitted "engine-truncated C3 path evidence")
assert_reconcile_array_counts("${reconcile_large_output}" liveRevalidation diagnosticsSourceCount diagnosticsReturned diagnosticsOmitted "truncated C3 diagnostics")

execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_large_root}" --manifest-file "${reconcile_large_manifest}"
        --select-create f0 --json
    RESULT_VARIABLE reconcile_large_selected_exit
    OUTPUT_VARIABLE reconcile_large_selected_output
    ERROR_VARIABLE reconcile_large_selected_error
)
string(JSON reconcile_large_selected_intent_status GET "${reconcile_large_selected_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_large_selected_handoff GET "${reconcile_large_selected_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_large_selected_output_handoff GET "${reconcile_large_selected_output}" reconciliationPreview output reviewableHandoff)
string(JSON reconcile_large_selected_parent_source GET "${reconcile_large_selected_output}" reconciliationPreview selectedCreationIntent parentsSourceCount)
if(NOT reconcile_large_selected_exit EQUAL 8 OR
    NOT reconcile_large_selected_intent_status STREQUAL "ready" OR
    reconcile_large_selected_handoff OR reconcile_large_selected_output_handoff OR
    NOT reconcile_large_selected_parent_source EQUAL 0)
    message(FATAL_ERROR "A valid E2 intent cannot become reviewable when mapped C2 evidence is truncated: ${reconcile_large_selected_error}")
endif()

string(REPEAT "a" 220 large_parent_component_a)
string(REPEAT "b" 220 large_parent_component_b)
string(REPEAT "c" 220 large_parent_component_c)
set(large_parent_relative_directory "${large_parent_component_a}/${large_parent_component_b}/${large_parent_component_c}")
file(MAKE_DIRECTORY "${reconcile_large_root}/${large_parent_relative_directory}")
set(large_parent_resources
    "{\"id\":\"parent-a\",\"path\":\"/${large_parent_component_a}\",\"kind\":\"directory\"}")
string(APPEND large_parent_resources
    ",{\"id\":\"parent-b\",\"path\":\"/${large_parent_component_a}/${large_parent_component_b}\",\"kind\":\"directory\"}")
string(APPEND large_parent_resources
    ",{\"id\":\"parent-c\",\"path\":\"/${large_parent_relative_directory}\",\"kind\":\"directory\"}")
foreach(index RANGE 0 4299)
    if(index EQUAL 0)
        set(large_relative_path "/${large_parent_relative_directory}/f0")
    else()
        set(large_relative_path "/f${index}")
    endif()
    string(APPEND large_parent_resources
        ",{\"id\":\"resource-${index}-${long_id}\",\"path\":\"${large_relative_path}\",\"kind\":\"file\",\"content\":\"x\"}")
endforeach()
set(reconcile_large_parent_manifest "${workspace}/reconcile-large-parent.json")
file(WRITE "${reconcile_large_parent_manifest}"
    "{\"version\":1,\"resources\":[${large_parent_resources}],\"relationships\":[]}")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" reconcile-preview
        --workspace "${reconcile_large_root}" --manifest-file "${reconcile_large_parent_manifest}"
        --select-create "${large_parent_relative_directory}/f0" --json
    RESULT_VARIABLE reconcile_large_parent_exit
    OUTPUT_FILE "${workspace}/reconcile-large-parent.stdout.json"
    ERROR_VARIABLE reconcile_large_parent_error
)
file(READ "${workspace}/reconcile-large-parent.stdout.json" reconcile_large_parent_output)
file(SIZE "${workspace}/reconcile-large-parent.stdout.json" reconcile_large_parent_stdout_bytes)
assert_single_bounded_recovery_json(reconcile_large_parent_output "truncated selected parent output")
string(JSON reconcile_large_parent_intent_status GET "${reconcile_large_parent_output}" reconciliationPreview selectedCreationIntent status)
string(JSON reconcile_large_parent_reviewable GET "${reconcile_large_parent_output}" reconciliationPreview selectedCreationIntent reviewable)
string(JSON reconcile_large_parent_source GET "${reconcile_large_parent_output}" reconciliationPreview selectedCreationIntent parentsSourceCount)
string(JSON reconcile_large_parent_returned GET "${reconcile_large_parent_output}" reconciliationPreview selectedCreationIntent parentsReturned)
string(JSON reconcile_large_parent_omitted GET "${reconcile_large_parent_output}" reconciliationPreview selectedCreationIntent parentsOmitted)
string(JSON reconcile_large_parent_bytes GET "${reconcile_large_parent_output}" reconciliationPreview output serializedBytes)
if(NOT reconcile_large_parent_exit EQUAL 8 OR
    NOT reconcile_large_parent_intent_status STREQUAL "ready" OR
    reconcile_large_parent_reviewable OR
    NOT reconcile_large_parent_source EQUAL 3 OR
    reconcile_large_parent_returned GREATER_EQUAL 3 OR
    reconcile_large_parent_omitted LESS 1 OR
    reconcile_large_parent_bytes GREATER 1048576 OR
    NOT reconcile_large_parent_bytes EQUAL reconcile_large_parent_stdout_bytes)
    message(FATAL_ERROR "Output bounding must count omitted E2 parent evidence and refuse reviewability: ${reconcile_large_parent_error}")
endif()
assert_reconcile_array_counts("${reconcile_large_parent_output}" selectedCreationIntent parentsSourceCount parentsReturned parentsOmitted "truncated E2 parents")

# The command has an isolated allowlist and fails before touching a nonexistent root.
set(invalid_reconcile_root "${workspace}/must-not-be-opened-for-invalid-preview")
set(invalid_reconcile_manifest "${workspace}/must-not-be-opened.json")
foreach(invalid_reconcile_case IN ITEMS missing-manifest missing-json duplicate-json duplicate-workspace duplicate-manifest path query include exclude max-depth max-entries max-files max-file-bytes max-total-bytes max-hash-bytes max-results context-lines max-return-bytes hash start-line end-line max-output command-file summary-only operation-id journal-dir journal-file expect-plan expect-journal max-record-read max-object-read duplicate-select-create unsafe-select-create duplicate-review-updates mixed-select-update review-updates-other-command review-updates-reconcile-create)
    if(invalid_reconcile_case STREQUAL "missing-manifest")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --json)
    elseif(invalid_reconcile_case STREQUAL "missing-json")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}")
    elseif(invalid_reconcile_case STREQUAL "duplicate-json")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --json --json)
    elseif(invalid_reconcile_case STREQUAL "duplicate-workspace")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --workspace "${workspace}/other" --manifest-file "${invalid_reconcile_manifest}" --json)
    elseif(invalid_reconcile_case STREQUAL "duplicate-manifest")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --manifest-file "${invalid_reconcile_manifest}" --json)
    elseif(invalid_reconcile_case STREQUAL "path")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --path src --json)
    elseif(invalid_reconcile_case STREQUAL "query")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --query x --json)
    elseif(invalid_reconcile_case STREQUAL "include")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --include "*" --json)
    elseif(invalid_reconcile_case STREQUAL "exclude")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --exclude "*" --json)
    elseif(invalid_reconcile_case STREQUAL "max-depth")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-depth 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-entries")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-entries 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-files")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-files 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-file-bytes")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-file-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-total-bytes")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-total-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-hash-bytes")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-hash-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-results")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-results 1 --json)
    elseif(invalid_reconcile_case STREQUAL "context-lines")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --context-lines 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-return-bytes")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-return-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "hash")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --hash --json)
    elseif(invalid_reconcile_case STREQUAL "start-line")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --start-line 1 --json)
    elseif(invalid_reconcile_case STREQUAL "end-line")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --end-line 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-output")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-output-bytes 4096 --json)
    elseif(invalid_reconcile_case STREQUAL "command-file")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --command-file - --json)
    elseif(invalid_reconcile_case STREQUAL "summary-only")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --summary-only --json)
    elseif(invalid_reconcile_case STREQUAL "operation-id")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --operation-id 0 --json)
    elseif(invalid_reconcile_case STREQUAL "journal-dir")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --journal-dir "${workspace}/journals" --json)
    elseif(invalid_reconcile_case STREQUAL "journal-file")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --journal-file x.bfjournal --json)
    elseif(invalid_reconcile_case STREQUAL "expect-plan")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --expect-plan-blake3 "0000000000000000000000000000000000000000000000000000000000000000" --json)
    elseif(invalid_reconcile_case STREQUAL "expect-journal")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --expect-journal-blake3 "0000000000000000000000000000000000000000000000000000000000000000" --json)
    elseif(invalid_reconcile_case STREQUAL "max-record-read")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-aggregate-record-read-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "max-object-read")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --max-aggregate-object-read-bytes 1 --json)
    elseif(invalid_reconcile_case STREQUAL "duplicate-select-create")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --select-create src/file --select-create src/other --json)
    elseif(invalid_reconcile_case STREQUAL "unsafe-select-create")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --select-create src/../escape --json)
    elseif(invalid_reconcile_case STREQUAL "duplicate-review-updates")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --review-updates --review-updates --json)
    elseif(invalid_reconcile_case STREQUAL "mixed-select-update")
        set(invalid_reconcile_args reconcile-preview --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --select-create src/file --review-updates --json)
    elseif(invalid_reconcile_case STREQUAL "review-updates-other-command")
        set(invalid_reconcile_args validate --workspace "${invalid_reconcile_root}" --review-updates --json)
    elseif(invalid_reconcile_case STREQUAL "review-updates-reconcile-create")
        set(invalid_reconcile_args reconcile-create --workspace "${invalid_reconcile_root}" --manifest-file "${invalid_reconcile_manifest}" --review-updates --json)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${invalid_reconcile_args}
        RESULT_VARIABLE invalid_reconcile_exit
        OUTPUT_VARIABLE invalid_reconcile_output
        ERROR_VARIABLE invalid_reconcile_error
    )
    if(invalid_reconcile_case STREQUAL "missing-json")
        # JSON is mandatory for this command; without it the existing CLI
        # convention emits a fixed, path-free argument error on stderr.
        string(FIND "${invalid_reconcile_error}" "Reconciliation preview arguments were rejected." invalid_reconcile_safe_error)
        string(FIND "${invalid_reconcile_error}" "${invalid_reconcile_root}" invalid_reconcile_error_path_leak)
        if(NOT invalid_reconcile_exit EQUAL 2 OR invalid_reconcile_safe_error LESS 0 OR
            invalid_reconcile_error_path_leak GREATER_EQUAL 0 OR EXISTS "${invalid_reconcile_root}")
            message(FATAL_ERROR "reconcile-preview without --json must reject before IO without disclosing paths")
        endif()
        continue()
    endif()
    assert_single_bounded_recovery_json(invalid_reconcile_output "invalid reconcile-preview ${invalid_reconcile_case}")
    string(JSON invalid_reconcile_schema ERROR_VARIABLE invalid_reconcile_parse_error GET "${invalid_reconcile_output}" schemaVersion)
    string(JSON invalid_reconcile_status GET "${invalid_reconcile_output}" status)
    string(JSON invalid_reconcile_report ERROR_VARIABLE invalid_reconcile_report_error GET "${invalid_reconcile_output}" reconciliationPreview)
    string(FIND "${invalid_reconcile_output}" "${invalid_reconcile_root}" invalid_reconcile_path_leak)
    if(NOT invalid_reconcile_exit EQUAL 2 OR invalid_reconcile_parse_error OR
        NOT invalid_reconcile_schema EQUAL 1 OR
        NOT invalid_reconcile_status STREQUAL "invalid_arguments" OR
        NOT invalid_reconcile_report_error OR invalid_reconcile_path_leak GREATER_EQUAL 0 OR
        EXISTS "${invalid_reconcile_root}")
        message(FATAL_ERROR "Invalid reconcile-preview arguments must reject before IO (${invalid_reconcile_case}): ${invalid_reconcile_error}\n${invalid_reconcile_output}")
    endif()
endforeach()

foreach(other_action IN ITEMS validate preview apply dry-run tree list stat read search journal-inspect journal-rollback creation-recovery-inspect)
    if(other_action STREQUAL "validate" OR other_action STREQUAL "preview" OR other_action STREQUAL "apply" OR other_action STREQUAL "dry-run")
        set(action_base "${other_action}" --workspace "${invalid_reconcile_root}" --command-file "${workspace}/unused-command.bf" --json)
    elseif(other_action STREQUAL "journal-inspect" OR other_action STREQUAL "journal-rollback")
        set(action_base "${other_action}" --workspace "${invalid_reconcile_root}" --journal-dir "${workspace}/unused-journals" --journal-file unused.bfjournal --json)
    elseif(other_action STREQUAL "creation-recovery-inspect")
        set(action_base "${other_action}" --workspace "${invalid_reconcile_root}" --operation-id 0 --json)
    else()
        set(action_base "${other_action}" --workspace "${invalid_reconcile_root}" --json)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${action_base} --manifest-file "${invalid_reconcile_manifest}"
        RESULT_VARIABLE manifest_cross_action_exit
        OUTPUT_VARIABLE manifest_cross_action_output
        ERROR_VARIABLE manifest_cross_action_error
    )
    string(JSON manifest_cross_action_status GET "${manifest_cross_action_output}" status)
    string(FIND "${manifest_cross_action_output}" "${invalid_reconcile_root}" manifest_cross_action_leak)
    if(NOT manifest_cross_action_exit EQUAL 2 OR
        NOT manifest_cross_action_status STREQUAL "invalid_arguments" OR
        manifest_cross_action_leak GREATER_EQUAL 0 OR EXISTS "${invalid_reconcile_root}")
        message(FATAL_ERROR "--manifest-file must be rejected before IO by ${other_action}: ${manifest_cross_action_error}")
    endif()

    foreach(create_only_flag IN ITEMS expected-manifest select-create)
        if(create_only_flag STREQUAL "expected-manifest")
            set(create_only_arguments --expect-manifest-blake3 "${reconcile_create_hash}")
        else()
            set(create_only_arguments --select-create src/new.bin)
        endif()
        execute_process(
            COMMAND "${CLI_EXECUTABLE}" ${action_base} ${create_only_arguments}
            RESULT_VARIABLE create_only_cross_action_exit
            OUTPUT_VARIABLE create_only_cross_action_output
            ERROR_VARIABLE create_only_cross_action_error)
        string(JSON create_only_cross_action_status GET
            "${create_only_cross_action_output}" status)
        string(FIND "${create_only_cross_action_output}" "${invalid_reconcile_root}" create_only_cross_action_leak)
        if(NOT create_only_cross_action_exit EQUAL 2 OR
            NOT create_only_cross_action_status STREQUAL "invalid_arguments" OR
            create_only_cross_action_leak GREATER_EQUAL 0 OR EXISTS "${invalid_reconcile_root}")
            message(FATAL_ERROR "Creation-only identity/selection flag must be rejected before IO by ${other_action}: ${create_only_cross_action_error}\n${create_only_cross_action_output}")
        endif()
    endforeach()
endforeach()

# reconcile-create is deliberately unavailable to redirected/noninteractive
# processes, even if stdin contains affirmative answers. Its argument parser
# remains isolated and must reject malformed or cross-command options before
# touching either absolute path.
set(reconcile_create_root "${workspace}/must-not-be-opened-for-create")
set(reconcile_create_manifest "${workspace}/must-not-be-opened-create.json")
set(reconcile_create_hash "1111111111111111111111111111111111111111111111111111111111111111")
set(reconcile_create_valid_args reconcile-create
    --workspace "${reconcile_create_root}"
    --manifest-file "${reconcile_create_manifest}"
    --select-create src/new.bin
    --operation-id 0
    --expect-manifest-blake3 "${reconcile_create_hash}"
    --expect-reconciliation-blake3 "${reconcile_create_hash}"
    --expect-creation-intent-blake3 "${reconcile_create_hash}"
    --json)
file(WRITE "${workspace}/reconcile-create-affirmative-input.txt" "yes\nyes\nyes\nyes\nyes\nyes\n")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" ${reconcile_create_valid_args}
    INPUT_FILE "${workspace}/reconcile-create-affirmative-input.txt"
    RESULT_VARIABLE reconcile_create_noninteractive_exit
    OUTPUT_VARIABLE reconcile_create_noninteractive_output
    ERROR_VARIABLE reconcile_create_noninteractive_error)
assert_single_bounded_recovery_json(
    reconcile_create_noninteractive_output "noninteractive reconcile-create")
string(JSON reconcile_create_noninteractive_status GET
    "${reconcile_create_noninteractive_output}" status)
string(JSON reconcile_create_noninteractive_preflight GET
    "${reconcile_create_noninteractive_output}" creationPreflight status)
string(JSON reconcile_create_noninteractive_reads GET
    "${reconcile_create_noninteractive_output}" creationPreflight manifestFileObservations)
string(FIND "${reconcile_create_noninteractive_output}" "${reconcile_create_root}" reconcile_create_root_leak)
string(FIND "${reconcile_create_noninteractive_output}" "${reconcile_create_manifest}" reconcile_create_manifest_leak)
if(NOT reconcile_create_noninteractive_exit EQUAL 5 OR
    NOT reconcile_create_noninteractive_status STREQUAL "approval_required" OR
    NOT reconcile_create_noninteractive_preflight STREQUAL "approval_required" OR
    NOT reconcile_create_noninteractive_reads EQUAL 0 OR
    reconcile_create_root_leak GREATER_EQUAL 0 OR
    reconcile_create_manifest_leak GREATER_EQUAL 0 OR
    EXISTS "${reconcile_create_root}" OR EXISTS "${reconcile_create_manifest}")
    message(FATAL_ERROR "reconcile-create must reject piped approval before path IO: ${reconcile_create_noninteractive_error}\n${reconcile_create_noninteractive_output}")
endif()

# The maximum canonical uint64 is syntactically valid; noninteractive refusal
# proves parsing without opening the missing paths or invoking callbacks.
set(reconcile_create_max_id_args ${reconcile_create_valid_args})
list(FIND reconcile_create_max_id_args "--operation-id" reconcile_create_op_index)
math(EXPR reconcile_create_op_value_index "${reconcile_create_op_index} + 1")
list(REMOVE_AT reconcile_create_max_id_args ${reconcile_create_op_value_index})
list(INSERT reconcile_create_max_id_args ${reconcile_create_op_value_index} "18446744073709551615")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" ${reconcile_create_max_id_args}
    RESULT_VARIABLE reconcile_create_max_id_exit
    OUTPUT_VARIABLE reconcile_create_max_id_output
    ERROR_VARIABLE reconcile_create_max_id_error)
string(JSON reconcile_create_max_id_status GET "${reconcile_create_max_id_output}" status)
if(NOT reconcile_create_max_id_exit EQUAL 5 OR
    NOT reconcile_create_max_id_status STREQUAL "approval_required" OR
    EXISTS "${reconcile_create_root}" OR EXISTS "${reconcile_create_manifest}")
    message(FATAL_ERROR "canonical maximum uint64 operation ID should parse before noninteractive refusal: ${reconcile_create_max_id_error}\n${reconcile_create_max_id_output}")
endif()

foreach(invalid_create_case IN ITEMS missing-json duplicate-json duplicate-operation-id
    duplicate-manifest duplicate-selected-path duplicate-expected-hash leading-zero-id
    signed-id overflow-id zero-hash generic-path journal-directory force yes-flag
    output-cap command-file)
    set(invalid_create_args ${reconcile_create_valid_args})
    if(invalid_create_case STREQUAL "missing-json")
        list(REMOVE_ITEM invalid_create_args --json)
    elseif(invalid_create_case STREQUAL "duplicate-json")
        list(APPEND invalid_create_args --json)
    elseif(invalid_create_case STREQUAL "duplicate-operation-id")
        list(APPEND invalid_create_args --operation-id 1)
    elseif(invalid_create_case STREQUAL "duplicate-manifest")
        list(APPEND invalid_create_args --manifest-file "${workspace}/other-manifest.json")
    elseif(invalid_create_case STREQUAL "duplicate-selected-path")
        list(APPEND invalid_create_args --select-create src/other.bin)
    elseif(invalid_create_case STREQUAL "duplicate-expected-hash")
        list(APPEND invalid_create_args --expect-manifest-blake3 "${reconcile_create_hash}")
    elseif(invalid_create_case STREQUAL "leading-zero-id")
        list(FIND invalid_create_args "--operation-id" invalid_create_op_index)
        math(EXPR invalid_create_value_index "${invalid_create_op_index} + 1")
        list(REMOVE_AT invalid_create_args ${invalid_create_value_index})
        list(INSERT invalid_create_args ${invalid_create_value_index} 00)
    elseif(invalid_create_case STREQUAL "signed-id")
        list(FIND invalid_create_args "--operation-id" invalid_create_op_index)
        math(EXPR invalid_create_value_index "${invalid_create_op_index} + 1")
        list(REMOVE_AT invalid_create_args ${invalid_create_value_index})
        list(INSERT invalid_create_args ${invalid_create_value_index} +1)
    elseif(invalid_create_case STREQUAL "overflow-id")
        list(FIND invalid_create_args "--operation-id" invalid_create_op_index)
        math(EXPR invalid_create_value_index "${invalid_create_op_index} + 1")
        list(REMOVE_AT invalid_create_args ${invalid_create_value_index})
        list(INSERT invalid_create_args ${invalid_create_value_index} 18446744073709551616)
    elseif(invalid_create_case STREQUAL "zero-hash")
        list(FIND invalid_create_args "--expect-manifest-blake3" invalid_create_hash_index)
        math(EXPR invalid_create_value_index "${invalid_create_hash_index} + 1")
        list(REMOVE_AT invalid_create_args ${invalid_create_value_index})
        list(INSERT invalid_create_args ${invalid_create_value_index} 0000000000000000000000000000000000000000000000000000000000000000)
    elseif(invalid_create_case STREQUAL "generic-path")
        list(APPEND invalid_create_args --path src)
    elseif(invalid_create_case STREQUAL "journal-directory")
        list(APPEND invalid_create_args --journal-dir "${workspace}/journals")
    elseif(invalid_create_case STREQUAL "force")
        list(APPEND invalid_create_args --force)
    elseif(invalid_create_case STREQUAL "yes-flag")
        list(APPEND invalid_create_args --yes)
    elseif(invalid_create_case STREQUAL "output-cap")
        list(APPEND invalid_create_args --max-output-bytes 4096)
    elseif(invalid_create_case STREQUAL "command-file")
        list(APPEND invalid_create_args --command-file -)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${invalid_create_args}
        RESULT_VARIABLE invalid_create_exit
        OUTPUT_VARIABLE invalid_create_output
        ERROR_VARIABLE invalid_create_error)
    if(invalid_create_case STREQUAL "missing-json")
        string(FIND "${invalid_create_error}" "reconcile-create arguments were rejected before filesystem access" invalid_create_safe_error)
        if(NOT invalid_create_exit EQUAL 2 OR invalid_create_safe_error LESS 0 OR
            EXISTS "${reconcile_create_root}" OR EXISTS "${reconcile_create_manifest}")
            message(FATAL_ERROR "reconcile-create missing --json must reject safely: ${invalid_create_error}")
        endif()
        continue()
    endif()
    assert_single_bounded_recovery_json(invalid_create_output "invalid reconcile-create ${invalid_create_case}")
    string(JSON invalid_create_status GET "${invalid_create_output}" status)
    string(JSON invalid_create_operation GET "${invalid_create_output}" operation)
    string(FIND "${invalid_create_output}" "${reconcile_create_root}" invalid_create_root_leak)
    string(FIND "${invalid_create_output}" "${reconcile_create_manifest}" invalid_create_manifest_leak)
    if(NOT invalid_create_exit EQUAL 2 OR
        NOT invalid_create_status STREQUAL "invalid_arguments" OR
        NOT invalid_create_operation STREQUAL "reconcile-create" OR
        invalid_create_root_leak GREATER_EQUAL 0 OR invalid_create_manifest_leak GREATER_EQUAL 0 OR
        EXISTS "${reconcile_create_root}" OR EXISTS "${reconcile_create_manifest}")
        message(FATAL_ERROR "Invalid reconcile-create arguments touched paths or were accepted (${invalid_create_case}): ${invalid_create_error}\n${invalid_create_output}")
    endif()
endforeach()

# reconcile-update is an explicitly interactive, update-only adapter. A
# redirected process must refuse before reading the manifest or touching the
# workspace, even when stdin contains affirmative answers. Its flag allowlist
# also rejects preview, creation, generic inspection, and automation controls.
set(reconcile_update_root "${workspace}/must-not-be-opened-for-update")
set(reconcile_update_manifest "${workspace}/must-not-open-update.json")
set(reconcile_update_hash "1111111111111111111111111111111111111111111111111111111111111111")
set(reconcile_update_c2_hash "2222222222222222222222222222222222222222222222222222222222222222")
set(reconcile_update_d1_hash "3333333333333333333333333333333333333333333333333333333333333333")
set(reconcile_update_valid_args reconcile-update
    --workspace "${reconcile_update_root}"
    --manifest-file "${reconcile_update_manifest}"
    --journal-file "reviewed.bfjournal"
    --expect-manifest-blake3 "${reconcile_update_hash}"
    --expect-reconciliation-blake3 "${reconcile_update_c2_hash}"
    --expect-update-batch-blake3 "${reconcile_update_d1_hash}"
    --json)
file(WRITE "${workspace}/reconcile-update-affirmative-input.txt" "yes\nyes\nyes\n")
execute_process(
    COMMAND "${CLI_EXECUTABLE}" ${reconcile_update_valid_args}
    INPUT_FILE "${workspace}/reconcile-update-affirmative-input.txt"
    RESULT_VARIABLE reconcile_update_noninteractive_exit
    OUTPUT_VARIABLE reconcile_update_noninteractive_output
    ERROR_VARIABLE reconcile_update_noninteractive_error)
assert_single_bounded_recovery_json(
    reconcile_update_noninteractive_output "noninteractive reconcile-update")
string(JSON reconcile_update_noninteractive_status GET
    "${reconcile_update_noninteractive_output}" status)
string(JSON reconcile_update_preflight_status GET
    "${reconcile_update_noninteractive_output}" updatePreflight status)
string(JSON reconcile_update_manifest_reads GET
    "${reconcile_update_noninteractive_output}" updatePreflight manifestFileObservations)
string(JSON reconcile_update_workspace_scans GET
    "${reconcile_update_noninteractive_output}" updatePreflight workspaceFullScans)
string(FIND "${reconcile_update_noninteractive_output}" "${reconcile_update_root}" reconcile_update_root_leak)
string(FIND "${reconcile_update_noninteractive_output}" "${reconcile_update_manifest}" reconcile_update_manifest_leak)
if(NOT reconcile_update_noninteractive_exit EQUAL 5 OR
    NOT reconcile_update_noninteractive_status STREQUAL "approval_required" OR
    NOT reconcile_update_preflight_status STREQUAL "approval_required" OR
    NOT reconcile_update_manifest_reads EQUAL 0 OR NOT reconcile_update_workspace_scans EQUAL 0 OR
    reconcile_update_root_leak GREATER_EQUAL 0 OR reconcile_update_manifest_leak GREATER_EQUAL 0 OR
    EXISTS "${reconcile_update_root}" OR EXISTS "${reconcile_update_manifest}")
    message(FATAL_ERROR "reconcile-update must refuse piped approval before path IO: ${reconcile_update_noninteractive_error}\n${reconcile_update_noninteractive_output}")
endif()

foreach(invalid_update_option IN ITEMS path query max-files journal-dir force yes
    operation-id select-create review-updates max-output-bytes duplicate-json
    duplicate-journal duplicate-raw duplicate-c2 duplicate-d1)
    set(invalid_update_args ${reconcile_update_valid_args})
    if(invalid_update_option STREQUAL "duplicate-json")
        list(APPEND invalid_update_args --json)
    elseif(invalid_update_option STREQUAL "duplicate-journal")
        list(APPEND invalid_update_args --journal-file second.bfjournal)
    elseif(invalid_update_option STREQUAL "duplicate-raw")
        list(APPEND invalid_update_args --expect-manifest-blake3 "${reconcile_update_hash}")
    elseif(invalid_update_option STREQUAL "duplicate-c2")
        list(APPEND invalid_update_args --expect-reconciliation-blake3 "${reconcile_update_c2_hash}")
    elseif(invalid_update_option STREQUAL "duplicate-d1")
        list(APPEND invalid_update_args --expect-update-batch-blake3 "${reconcile_update_d1_hash}")
    elseif(invalid_update_option STREQUAL "journal-dir")
        list(APPEND invalid_update_args --journal-dir "${workspace}/journals")
    elseif(invalid_update_option STREQUAL "max-files")
        list(APPEND invalid_update_args --max-files 1)
    elseif(invalid_update_option STREQUAL "max-output-bytes")
        list(APPEND invalid_update_args --max-output-bytes 4096)
    elseif(invalid_update_option STREQUAL "operation-id")
        list(APPEND invalid_update_args --operation-id 0)
    elseif(invalid_update_option STREQUAL "select-create")
        list(APPEND invalid_update_args --select-create src/new.bin)
    elseif(invalid_update_option STREQUAL "review-updates")
        list(APPEND invalid_update_args --review-updates)
    else()
        list(APPEND invalid_update_args "--${invalid_update_option}" unexpected)
    endif()
    execute_process(
        COMMAND "${CLI_EXECUTABLE}" ${invalid_update_args}
        RESULT_VARIABLE invalid_update_exit
        OUTPUT_VARIABLE invalid_update_output
        ERROR_VARIABLE invalid_update_error)
    assert_single_bounded_recovery_json(invalid_update_output
        "invalid reconcile-update ${invalid_update_option}")
    string(JSON invalid_update_status GET "${invalid_update_output}" status)
    string(JSON invalid_update_operation GET "${invalid_update_output}" operation)
    string(FIND "${invalid_update_output}" "${reconcile_update_root}" invalid_update_root_leak)
    string(FIND "${invalid_update_output}" "${reconcile_update_manifest}" invalid_update_manifest_leak)
    if(NOT invalid_update_exit EQUAL 2 OR
        NOT invalid_update_status STREQUAL "invalid_arguments" OR
        NOT invalid_update_operation STREQUAL "reconcile-update" OR
        invalid_update_root_leak GREATER_EQUAL 0 OR invalid_update_manifest_leak GREATER_EQUAL 0 OR
        EXISTS "${reconcile_update_root}" OR EXISTS "${reconcile_update_manifest}")
        message(FATAL_ERROR "Invalid reconcile-update arguments were accepted or touched paths (${invalid_update_option}): ${invalid_update_error}\n${invalid_update_output}")
    endif()
endforeach()

file(REMOVE_RECURSE "${workspace}")
