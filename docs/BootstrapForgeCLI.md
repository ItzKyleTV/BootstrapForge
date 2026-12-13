# BootstrapForge CLI

`BootstrapForgeCLI` accepts the desktop client's `generate { ... }` command
language. It reuses the Architecture parser and diagnostics, Application
generation planner, and guarded Infrastructure filesystem executor. It contains
no AI model and does not execute shell commands.

## Usage

```text
BootstrapForgeCLI --help
BootstrapForgeCLI --version
BootstrapForgeCLI validate --workspace <directory> --command-file <file|-> [--json]
BootstrapForgeCLI preview  --workspace <directory> --command-file <file|-> [--json]
BootstrapForgeCLI apply    --workspace <directory> --command-file <file|-> [--json] [--expect-plan-blake3 <64-hex>]
BootstrapForgeCLI dry-run  --workspace <directory> --command-file <file|-> --json [--summary-only | --agent-handoff]
BootstrapForgeCLI tree --workspace <directory> [--path RELATIVE] [--max-depth N] [--max-entries N] [--exclude GLOB] --json
BootstrapForgeCLI list --workspace <directory> [--path RELATIVE] [--max-entries N] [--exclude GLOB] --json
BootstrapForgeCLI stat --workspace <directory> --path RELATIVE [--hash] --json
BootstrapForgeCLI read --workspace <directory> --path RELATIVE --start-line N --end-line N [--hash] --json
BootstrapForgeCLI search --workspace <directory> [--path RELATIVE] --query TEXT [--include GLOB] [--exclude GLOB] [--context-lines N] [--max-results N] [--ignore-case] --json
```

Command files and standard input (`--command-file -`) must contain UTF-8. The
command file is read as data, not executed as a shell command. `validate` parses
the command and builds a plan without reading or changing destination files.
`preview` reads the workspace and reports directory reuse, file creation,
replacement, removal, conflicts, and file contents. Neither operation modifies
files.

`apply` requires an interactive overall approval, then separate approval for
each existing file replacement or removal. A skipped or denied action is
reported. With noninteractive input, `apply` returns exit code 5 and changes
nothing. Standard-input command text is supported for validation and preview;
apply from standard input is not enabled in this release.

An apply may include `--expect-plan-blake3 <64-hex>` to bind execution to a
reviewed `dry-run --json` plan identity. The value must be exactly 64
hexadecimal characters; uppercase A–F is accepted and normalized. Apply makes
a fresh shared preview and computes the same canonical format-3 fingerprint
before asking for approval. A mismatch fails closed with
`PLAN_FINGERPRINT_MISMATCH` and includes `expectedFingerprint` and
`observedFingerprint` in the diagnostic. A blocked preview retains its existing
diagnostics and cannot proceed. If an identity cannot be computed, apply is
also blocked. Omitting the option preserves the existing apply flow. A match
does not approve the plan: the overall and per-operation approval prompts and
the executor's execution-time stale checks still apply.

`dry-run` combines the existing parser, planner, and read-only executor preview.
It returns a deterministic plan fingerprint and operation-level destination
metadata without writing workspace files. A valid plan is marked
`readyForApproval`; this is a readiness indicator, not approval or permission to
execute. Applying still requires the normal overall approval and, for existing
file replacements or removals, a separate approval for each operation.
`--summary-only` is available only with `dry-run --json`; it omits full content
payloads while returning availability, byte size, and BLAKE3 content hashes.

## JSON output

Add `--json` to a command to select schema version 1. The read-only
`tree`, `list`, `stat`, `read`, and `search` commands require JSON output.
Standard output contains exactly one UTF-8 JSON document followed by a newline.
Human-readable progress, diagnostics, and approval prompts go to standard
error. Without `--json`, the existing human-readable output remains in effect.
The flag changes serialization only; it does not change approvals or filesystem
permissions. Invalid invocations produce JSON when the option can be identified
unambiguously.

Every JSON result contains:

| Field | Meaning |
| --- | --- |
| `schemaVersion` | Integer schema version, currently `1`. |
| `application` | `BootstrapForge`. |
| `applicationVersion` | Version supplied by the CMake project version. |
| `operation` | `validate`, `preview`, `apply`, `dry-run`, `tree`, `list`, `stat`, `read`, `search`, `help`, `version`, or `unknown`. |
| `status` | Stable result category listed below. |
| `exitCode` | The same integer returned by the process. |
| `workspaceChanged` | True only when this invocation completed a filesystem mutation. |
| `approvalRequired` | Whether this result requires user approval before proceeding. Apply always requires overall approval; a preview sets this for replacements/removals; inspection commands always set it to false. |
| `summary` | Counts for planned, completed, skipped, failed, and not-executed operations. |
| `operations` | Deterministically ordered, one-based operation records. |
| `diagnostics` | Structured diagnostics; empty when there are none. |
| `message` | Optional human-readable result message. |
| `plan` | Present for `dry-run`; contains deterministic identity and approval readiness metadata. |

The summary `planned` count is the number of plan entries. `completed`,
`skipped`, and `failed` count actual execution outcomes; previewed or merely
approved operations are never counted as completed. `notExecuted` is the
planned count minus completed, skipped, and failed. A blocked preview remains
unexecuted and does not count as a failed filesystem execution.

Result statuses are:

| Status | Exit code | Meaning |
| --- | ---: | --- |
| `success` | 0 | Validation, preview, or apply completed successfully. |
| `invalid_arguments` | 2 | Invalid CLI operation or option. |
| `parsing_failure` | 3 | Command syntax or UTF-8 input failure. |
| `plan_validation_failure` | 4 | Unsafe or conflicting planned destinations. |
| `approval_required` | 5 | Interactive approval is required; no mutation occurred. |
| `approval_denied` | 6 | Overall or per-file approval was declined. |
| `filesystem_failure` | 7 | Workspace/preflight/execution failed without partial completion. |
| `partial_completion` | 8 | Execution stopped after completed or skipped operations. |
| `internal_failure` | 70 | Unexpected internal exception. |

Operation types are `create_directory`, `reuse_directory`, `create_file`,
`replace_file`, `edit_file`, `remove_file`, and `conflict`. Operation status is one of
`planned`, `blocked`, `completed`, `skipped`, `failed`, or `not_executed`.
Each record includes a deterministic `id`, workspace-relative slash-separated
`path`, `type`, `status`, `approvalRequired`, and `approvalDecision`. The
approval decision is `not_applicable`, `not_requested`, `approved`, `skipped`,
or `denied`. Validation uses `null` for approval requirements that depend on
the destination's current filesystem state.

Conflict records include a `conflict` object with a stable `code` and a detail
`message`. Preview records include `existingContent` and `proposedContent`
objects. Their `availability` is one of:

- `missing`: there is no existing file at the planned destination.
- `available`: content was read or is proposed. `value` is present even when
  it is the empty string. `encoding` is `utf-8` for valid UTF-8 or `base64` for
  arbitrary file bytes.
- `unavailable`: the existing content could not safely be read or inspected.
- `not_applicable`: the operation has no file content, such as a directory or
  removal proposal.

Validation and apply results omit complete file contents. Preview serializes
quotes, backslashes, tabs, Unicode, and CRLF/LF line endings without changing
their bytes when the content is valid UTF-8. Binary existing files use base64.

## Diagnostic codes

Agents should branch on codes rather than English messages. The CLI emits these
stable categories:

| Code | Meaning |
| --- | --- |
| `INVALID_ARGUMENTS` | CLI arguments are invalid. |
| `COMMAND_INPUT_READ_FAILURE` | Command file or standard input could not be read. |
| `INVALID_UTF8_INPUT` | Command input is not valid UTF-8. |
| `COMMAND_SYNTAX_ERROR` | Command syntax is malformed. |
| `INVALID_DECLARATION_NESTING` | A declaration is not allowed at that tree level. |
| `UNSUPPORTED_OPERATION` | The command uses an unsupported operation. |
| `INVALID_FILENAME` | A path segment is not a valid filename. |
| `PATH_TRAVERSAL` | A name attempts to escape its destination directory. |
| `DUPLICATE_DESTINATION` | Planned paths collide case-insensitively. |
| `FILE_DIRECTORY_CONFLICT` | A planned or existing file blocks a directory path, or vice versa. |
| `WORKSPACE_UNAVAILABLE` | The workspace root cannot be opened or resolved. |
| `UNSAFE_DESTINATION_PATH` | A destination is not a safe workspace-relative path. |
| `SYMLINK_OR_REPARSE_POINT` | A symbolic link or reparse point would be traversed or changed. |
| `DESTINATION_TYPE_CONFLICT` | An existing destination has the wrong filesystem type. |
| `MISSING_REMOVAL_TARGET` | A requested removal target does not exist. |
| `DESTINATION_CHANGED_AFTER_PREVIEW` | An approved destination changed before execution. |
| `APPROVAL_REQUIRED` | Interactive overall approval is required. |
| `APPROVAL_DENIED` | An approval request was declined. |
| `FILESYSTEM_ACCESS_FAILURE` | The filesystem could not be inspected. |
| `FILESYSTEM_READ_FAILURE` | Existing content could not be read. |
| `FILESYSTEM_CREATE_FAILURE` | A directory could not be created. |
| `FILESYSTEM_WRITE_FAILURE` | A file could not be created or replaced. |
| `FILESYSTEM_DELETE_FAILURE` | A file could not be removed. |
| `FILESYSTEM_EXECUTION_FAILURE` | A filesystem operation failed without a more specific category. |
| `OPERATION_SKIPPED` | An operation was skipped by the user. |
| `INTERNAL_ERROR` | An unexpected exception occurred. |

Parser diagnostics include `line` and `column` when source locations are
available. Diagnostics may include a workspace-relative `path` and
`operationId` when tied to an operation.

## Safety and partial execution

JSON mode never approves an operation. Noninteractive apply returns status
`approval_required`, exit code 5, and reports every planned operation as
`not_executed`. Interactive prompts are written only to standard error. The
executor rechecks approved content, prevents path traversal and case-insensitive
destination collisions, and refuses symbolic links and Windows reparse points.

Filesystem execution is not a multi-file transaction. If an operation fails
after earlier changes, the result reports completed, skipped, failed, and
unexecuted operations and sets `workspaceChanged` based on actual mutations. It
does not claim to roll back earlier work.

## Example

```powershell
BootstrapForgeCLI.exe preview `
  --workspace "C:\Project" `
  --command-file "changes.bf" `
  --json
```

The JSON result can be parsed directly from stdout; no text extraction or
human-message interpretation is required.

## Dry-run plan metadata

The schema remains version 1. A dry-run adds a `plan` object:

| Field | Meaning |
| --- | --- |
| `formatVersion` | Canonical fingerprint input format version (`3`). |
| `fingerprintAlgorithm` | `blake3`. |
| `fingerprint` | Lowercase 64-character BLAKE3 identity, or `null` when the workspace could not be safely resolved. |
| `valid` | False when destination preflight found a blocking conflict. |
| `readyForApproval` | True only when the plan passed validation and destination preflight. It does not imply user approval. |
| `overallApprovalRequired` | True for a plan that may be applied. |
| `operationApprovalRequired` | True when at least one existing file replacement or removal needs separate approval. |
| `blockingConflicts` | Count of destination operations blocked by preflight. |
| `summaryOnly` | True when `--summary-only` omitted payloads. |

Dry-run operations preserve the normal operation fields and add
`destinationState` and `approvalScope` (`overall_only` or `operation`). The
destination state is one of `not_applicable`, `missing`, `empty_file`,
`nonempty_file`, `existing_directory`, `unreadable`, `invalid_entry`, or
`prohibited_entry`. A content object in dry-run also has `sizeBytes` and `blake3`
when content is available. Empty content is available with size zero and the
BLAKE3 hash of the empty byte sequence. In summary-only mode an available
payload has `payloadOmitted: true` and no `value`; missing and unavailable
content remain distinct.

## Plan fingerprint contract

The canonical encoding is a binary sequence with a domain tag, a little-endian
64-bit format version, length-prefixed UTF-8 workspace identity, operation
count, and each ordered operation's type, normalized relative destination,
destination-state category, proposed file bytes when applicable, and existing
file byte length plus BLAKE3 hash when available. Strings and byte blobs are
length-prefixed, so adjacent fields cannot be ambiguously concatenated. The
workspace identity is the canonical absolute workspace path; on Windows its
case is folded using the invariant locale and separators are normalized. The
fingerprint excludes timestamps, random values, diagnostic wording, unrelated
workspace files, and JSON serialization mode. Changing proposed bytes, a
relevant destination state, existing destination bytes, workspace identity, an
edit source precondition, or ordered operations changes the fingerprint. The
optional precondition is encoded in format version `3`.

The fingerprint identifies a particular observed plan; it is not an approval
token and does not reserve or lock the workspace. The executor's normal
pre-apply revalidation remains required because files can change after a dry-run.
Unreadable, invalid, and prohibited destinations are represented by stable
state categories and block readiness; a workspace that cannot be resolved has
no fingerprint.

For an automation-friendly summary:

```powershell
BootstrapForgeCLI.exe dry-run `
  --workspace "C:\Project" `
  --command-file "changes.bf" `
  --json --summary-only
```

## BF-003 verification snapshot

On the VS 2022 x64 Debug CLI, a read-only plan for a proposed 98,304-byte file
serialized to 99,314 bytes in full JSON and 1,024 bytes with `--summary-only`.
That is a 98.97% output-size reduction, and both modes returned the same plan
fingerprint. The compact record retained the 98,304-byte proposed size and its
BLAKE3 hash. These are measured fixture results, not a throughput guarantee.

The regression coverage exercises repeatability, proposed-byte changes,
workspace identity, missing versus empty and nonempty targets, existing content
hashes, relevant directory changes, unrelated files, UTF-8 and CRLF byte
preservation, full/compact fingerprint equality, approval levels, blocked type
conflicts, reparse-point refusal, read-only behavior, and subprocess JSON
parsing. No solver or execution algorithm was added in BF-003; application
continues to use the existing guarded executor and its pre-apply revalidation.

Known limits: the fingerprint describes a filesystem observation and cannot
prevent later changes; it is not an approval token or lock. Unreadable targets
are blocked and categorized, but their bytes cannot contribute a content hash.
The workspace root must already exist and be resolvable for a fingerprint to be
issued.

## BF-004 targeted source edits

`edit file(...)` targets one existing UTF-8 source or text file. Its body must
contain at least one editing declaration. Triple-quoted values preserve every
byte between their delimiters, including indentation, blank lines, and the
line endings present in the command file. The example assumes the target
already contains the shown
`#include <cmath>` and `unusedValue` anchors; the inserted
`#include <numbers>` anchor is used by the following edit.

An edit may optionally require the target's exact raw-byte BLAKE3 fingerprint
before matching any fragments:

```text
edit file(Gravity.cpp) expect blake3 = "0000000000000000000000000000000000000000000000000000000000000000" {
  replace = """old fragment""" with = """new fragment"""
}
```

Replace the example value with the raw-byte `blake3` value from `stat --hash`.
The parser requires exactly 64 hexadecimal digits. A mismatch blocks the
preview before anchor matching or approval and reports
`SOURCE_FINGERPRINT_MISMATCH` with `expectedFingerprint` and
`observedFingerprint` fields. It creates no candidate content and leaves the
file unchanged. The precondition is part of the canonical plan identity; the
JSON result schema remains version 1. Omitting it preserves the existing edit
syntax and behavior.

```text
generate {
  branch(Engine) {
    subbranch(src) {
      folder(Physics) {
        edit file(Gravity.cpp) {
          replace = """
constexpr double G = 6.67e-11;
""" with = """
constexpr double G = 6.67430e-11;
"""
          insert before = """#include <cmath>""" content = """#include <numbers>
"""
          insert after = """#include <numbers>
""" content = """
#include <array>"""
          remove text = """int unusedValue = 0;"""
        }
      }
    }
  }
}
```

The four declaration forms are `replace = <triple-quoted fragment> with =
<triple-quoted content>`, `insert before = <fragment> content = <content>`,
`insert after = <fragment> content = <content>`, and `remove text = <fragment>`.
Insert and remove anchors are exact fragments; replacement searches for its
old fragment. Search strings must be nonempty and must occur exactly once in
the current candidate. Zero matches and multiple matches are rejected; the
matcher counts overlapping occurrences and never chooses a first or fuzzy
match. Matching is byte-exact. A multiline LF fragment does not match CRLF
content, and vice versa; BootstrapForge does not normalize line endings.

Declarations in one block run sequentially in source order against an
in-memory candidate, so later declarations see earlier results. If any
declaration fails, the candidate for that file is discarded and is not marked
ready for approval. Put all edits for a destination in one `edit file` block;
separate operations targeting the same path are rejected with
`CONFLICTING_DESTINATION_OPERATIONS`.

Targets must exist and be readable. UTF-8 files with or without a UTF-8 BOM,
including LF and CRLF files, are supported. The BOM and all bytes outside the
matched ranges are preserved. Invalid UTF-8, UTF-16/UTF-32, and binary control
bytes are rejected rather than decoded or rewritten. No formatting, trimming,
indentation adjustment, newline conversion, or whole-file cleanup occurs.

Review edits with `preview` or `dry-run --json` before applying. The preview
operation type is `edit_file`; its `edit` object reports declaration count,
operation kinds, per-declaration match count and byte offsets, validation
status, original/proposed byte sizes, BLAKE3 fingerprints, and approval
requirements. Full preview includes both original and final proposed content.
`dry-run --json --summary-only` omits those payloads but retains the edit
metadata and hashes and produces the same plan fingerprint. Apply requires the
normal overall interactive approval and a separate approval for the existing
file edit. The executor checks workspace containment and prohibited
filesystem entries, then revalidates the original raw bytes before writing.
If the destination changes after preview, `STALE_ORIGINAL_CONTENT` rejects
that candidate; it is never silently recomputed against newer contents.

Edit diagnostics use stable codes: `EDIT_TARGET_MISSING`,
`EDIT_TARGET_UNREADABLE`, `UNSUPPORTED_FILE_ENCODING`,
`BINARY_FILE_NOT_SUPPORTED`, `EMPTY_SEARCH_FRAGMENT`,
`NO_MATCHING_FRAGMENT`, `AMBIGUOUS_MATCHING_FRAGMENT`,
`INVALID_EDIT_DECLARATION`, `CONFLICTING_DESTINATION_OPERATIONS`, and
`STALE_ORIGINAL_CONTENT`. Preview diagnostics include the destination path and
operation ID when known; source line and column and edit declaration ID are
included when available. Match failures expose `matchCount` and
`matchedByteOffsets`, so callers do not need to parse diagnostic prose.

BF-004 increments the canonical plan format to version 2 while retaining JSON
schema version 1. The fingerprint now includes ordered logical edit
declarations, the observed original bytes, and the final proposed bytes. Full
and compact dry-run output therefore have identical plan identity.

### BF-004 measured efficiency

The VS 2022 x64 Debug CLI test generated a 512,000-byte synthetic C++ file and
changed `return 1` to `return 2`. The full replacement command was 512,037
bytes; the targeted command was 84 bytes (99.9836% smaller). Full replacement
JSON was 1,043,078 bytes and targeted full JSON was 1,043,568 bytes because it
reports both current and proposed content. Targeted compact JSON was 1,583
bytes (99.8482% smaller than the full replacement preview). Average parser and
planner construction time over three runs was 37.3241 ms for full replacement
and 0.0878667 ms for the targeted command. The applied targeted output matched
the full replacement bytes exactly. These fixture measurements are not a
throughput guarantee and do not measure token use or reasoning time.

## BF-005 bounded workspace inspection

BF-005 adds five read-only operations. They do not use the generation command
parser or executor and never request approval:

```powershell
BootstrapForgeCLI.exe tree --workspace "C:\Project" --max-depth 4 --json
BootstrapForgeCLI.exe list --workspace "C:\Project" --path "Engine/src" --json
BootstrapForgeCLI.exe stat --workspace "C:\Project" --path "Engine/src/Physics/Gravity.cpp" --hash --json
BootstrapForgeCLI.exe read --workspace "C:\Project" --path "Engine/src/Physics/Gravity.cpp" --start-line 120 --end-line 180 --json
BootstrapForgeCLI.exe search --workspace "C:\Project" --path "Engine/src" --query "evaluateBlockedIrradiance" --include "*.cpp" --include "*.hpp" --context-lines 3 --max-results 30 --json
```

Paths are UTF-8 workspace-relative paths with `/` separators. Absolute paths,
drive prefixes, `..`, and backslashes are rejected. `tree` and `list` report
workspace-relative entries in sorted order, including type, size when
available, hidden status, symbolic-link/reparse status, and unreadable status.
`tree` includes a `depth` per entry. Neither recursive operation enters
symbolic links, junctions, or other Windows reparse points. A link can be
reported as an entry; `stat` can describe it, while `read` and `search` reject a
link as the requested file/path. This also applies when a final link aliases a
reserved recovery artifact: `stat` describes the link object without hashing its
target, and inspection does not traverse the link. `.git` directories are always
excluded from enumeration and recursive search. For accidental-exposure prevention,
inspection also excludes the conventional `.bootstrapforge/journals/` subtree,
any path component ending in `.bfjournal`, and exact owned stage names of the
form `.bf-journal-stage-<decimal-pid>-<decimal-counter>.tmp`. These protected
names are matched using ASCII case folding on every platform; on Windows, an
already verified opened handle's canonical path is checked too. `tree`, `list`,
and `search` report these defaults in `filters.defaultExclusions`. Explicit
safe-relative `list`, `stat`, `read`, or `search` requests for a protected path
fail with exit code 7 and `RECOVERY_ARTIFACT_PROTECTED`, without returning
contents, hashes, or search hits. Include/exclude patterns cannot override this
policy. Other `.bootstrapforge` metadata remains inspectable. No other build or
dependency directory is excluded by default. `--exclude` may be repeated; its
ASCII-case-insensitive `*` and `?` globs are matched against both the
workspace-relative path and basename. `--include` may be repeated by `search`
and is matched against the basename.

These defaults reduce accidental exposure through BootstrapForge inspection;
they are not an ACL or adversarial security boundary. They do not protect
ordinary operating-system reads or Git operations, and do not guarantee
detection of hard-link aliases, arbitrary renamed journals, or journals stored
under custom directories or extensions. Existing recovery commands continue
to accept their established custom locations and names. Store custom journal
locations with trusted OS ACLs and exclude them from broad source inspection.
The repository ignore patterns only reduce new accidental tracking; they do
not remove files already tracked by Git. No same-handle journal magic scan is
performed for nonstandard names.

`stat` returns `file.path`, `type`, `sizeBytes`, `hidden`, `symlink`,
`reparsePoint`, `modifiedTimeUtc`, `encoding`, `hasBOM`, `blake3`, and
`hashStatus`. Modification time is informational. Without `--hash`, only a
small prefix is examined for a BOM and the full encoding is reported as
`not_inspected`; timestamps are never treated as content fingerprints. With
`--hash`, BLAKE3 is computed over raw bytes, and size/encoding/hash limits are
reported explicitly. `hashStatus` distinguishes `not_requested`, `available`,
`limit_exceeded`, `consistency_unverified`, and `changed_during_inspection`.
Unavailable or inconsistent bytes never receive a BLAKE3 value.

`read` requires both one-based inclusive `--start-line` and `--end-line`.
`range.content` preserves source bytes, including original LF, CRLF, or CR line
terminators, and is never trimmed or newline-normalized. Byte offsets are
zero-based offsets in the original file and include any BOM bytes. A UTF-8 BOM
is omitted from line content but shifts the first line's starting offset by
three. An empty file has one empty logical line. A final line without a newline
has no terminator in its returned bytes. `rangeClamped` is true when EOF occurs
before the requested end line; `hasMoreBefore` and `hasMoreAfter` describe bytes
outside the returned range. The file's `lineEndings` describes the bytes
actually scanned and `lineEndingScope` distinguishes a scanned prefix from
the whole file. An optional `--hash` adds a bounded raw-byte pass and checks it
against the observed range. If a
range contains `"""`, `editingDelimiterLimitation` explains that the current
BF-004 command syntax cannot represent the delimiter as an exact edit anchor.
UTF-16/UTF-32 are rejected by `read`; invalid UTF-8 and binary control bytes
are reported as unsupported rather than silently modified.

`search` performs literal, line-local UTF-8 byte matching, not semantic source
analysis. It does not interpret C++ declarations, regular expressions, or
fuzzy matches. Each result includes path, one-based line and byte column,
zero-based file byte offset, actual matched source, context bytes, encoding,
line-ending classification, and truncation flags. `--ignore-case` folds ASCII
letters only; non-ASCII UTF-8 bytes compare exactly. A query cannot span a line
ending. Unsupported UTF-16/UTF-32 and binary/non-UTF-8 files are skipped with a
diagnostic and mark the search incomplete. A match in a capped partial final
line is marked `lineTruncated`; its context is also marked truncated and is not
an exact whole-line anchor.

### Resource bounds

All limits can be lowered or raised within the hard maxima below. `--max-depth`
is valid for `tree` and `search`; `--max-entries` for `tree`, `list`, and
`search`; `--max-files`, `--max-file-bytes`, `--max-results`,
`--context-lines`, and `--max-return-bytes` for `search`; `--max-file-bytes`
and `--max-return-bytes` for `read`; `--max-hash-bytes` for `stat` and `read`;
and `--max-total-bytes` / `--max-output-bytes` for every inspection operation.
`--max-output-bytes` has a 4 KiB minimum; file and cumulative byte limits have
a 4-byte minimum to inspect UTF-8/UTF-16/UTF-32 BOMs.

| Bound | Default | Hard maximum |
| --- | ---: | ---: |
| Directory depth | 4 | 64 |
| Entries inspected | 2,000 | 5,000 |
| Files searched | 500 | 2,000 |
| Bytes read per file | 4 MiB | 16 MiB |
| Cumulative bytes read | 32 MiB | 64 MiB |
| Bytes per optional hash | 16 MiB | 64 MiB |
| Search results | 100 | 1,000 |
| Search line records per file | 250,000 | 250,000 (internal cap) |
| Context lines | 0 | 100 |
| Returned source/context bytes | 64 KiB | 256 KiB |
| Serialized JSON output | 1 MiB | 4 MiB |

The returned-source limit is cumulative across all returned search match text
and context, or across the one requested read range. JSON output trimming uses
the complete schema-v1 envelope, including diagnostics and inspection metrics.
It removes trailing results in bounded batches and marks the response
incomplete with `max_output_bytes`.

Results include an `inspection` object with measured `directoriesVisited`,
`entriesInspected`, `entriesReturned`, `filesVisited`, `filesRead`, `bytesRead`,
`bytesScanned`, `bytesReturned`, match counts, filtered entries, `truncated`,
`complete`, and stable `truncationReasons`. `bytesRead` counts bytes actually
read from files (including read-ahead, consistency rechecks, and a separate
hash pass);
`bytesScanned` counts bytes processed for range or search work;
`bytesReturned` counts source/context payload bytes, not JSON escaping. A limit
sets `complete` false, preserves results that fit, and reports the reason. When
a directory's entry count cannot be safely sorted within the bound, its partial
child list is withheld rather than presented as a complete deterministic list.
On overflow, `entriesInspected` includes at most one sentinel entry beyond the
configured limit, then recursive traversal stops. The path bytes retained for
sorting entries across the inspection are also capped by `--max-output-bytes`.
Search stops indexing an individual file after 250,000 line records and adds
`max_lines`; it may continue to later files within the remaining byte and file
budgets.
Output-size trimming removes trailing result records and sets
`max_output_bytes`; source fragments carry their own truncation flags.
A failed inspection reports `complete: false` with `inspection_failed` in
its truncation reasons. For a truncated read range, the actual line bounds
and end byte offset describe the retained UTF-8 bytes rather than additional
source scanned to locate a boundary. If truncation leaves no source bytes,
the actual line bounds are null. `rangeClamped` continues to describe EOF
clamping, not the output byte cap.

On Windows, inspection opens every requested path component with
`FILE_FLAG_OPEN_REPARSE_POINT`, verifies handle identity and final-path
containment, and enumerates directories through the verified directory handle.
The component opens use Win32 path names rather than parent-relative NT opens;
ancestor handles stay open without delete sharing to prevent ordinary rename
substitution between those opens. Windows read, search, and hash passes use
the verified native file handle directly, resetting its cursor between passes
rather than reopening the pathname. Windows stat obtains hidden attributes
and modification time from verified handle metadata. Read handles deny
write and delete sharing; directory enumeration holds a read-only share lock
for the enumeration and its returned entries. This prevents ordinary file
replacement or in-place writes during a read. If another process already has
an incompatible writer or deleter open, inspection reports a structured
filesystem failure or an incomplete result rather than claiming a stable
observation. `modifiedTimeUtc` remains informational; identity, size, handle
sharing, and raw-byte BLAKE3 are used for consistency decisions.

On non-Windows platforms, inspection uses component-level symlink checks,
canonical-path containment checks, device/inode/size/change-state rechecks, and
byte-for-byte verification passes for the inspected stat prefix and complete
read, search, and hash results.
Portable filesystem APIs do not provide the same handle-relative directory
enumeration and mandatory share-mode locks as the Windows path. A hostile
process that swaps a path and restores it between those checks, or a filesystem
that does not preserve identity/change metadata, can still evade the fallback
checks. Such a residual observation cannot be treated as an adversarially
locked snapshot. Network filesystems and privileged or kernel-level changes
also remain outside the guarantees of ordinary file handles. Detected identity,
size, or byte disagreements emit
`FILESYSTEM_CHANGED_DURING_INSPECTION` and mark the inspection incomplete.
The held handles stabilize individual opened entries and directory passes; they
do not provide a transactional snapshot of the entire workspace, so separate
directories may reflect different observation times.
When the byte budget cannot fund a consistency recheck, `--hash` returns
`hashStatus: consistency_unverified` without a hash. A raw hash is returned only
when its bytes can be tied to the same file observation as the requested range.
No language-level meaning is inferred from text matches.

### BF-005 measured efficiency and verification

The CLI test executable measured a synthetic 512,000-byte C++ file. A full
range request was safely capped at 262,144 returned bytes; it scanned 262,164
bytes and emitted 266,429 JSON bytes in 17.22 ms. `stat --hash` read all
512,000 file bytes and emitted 866 JSON bytes in 11.27 ms. Reading 60 lines
around the target returned 4,800 source bytes, scanned 259,204 bytes, and
emitted 5,860 JSON bytes in 1.89 ms. Literal search scanned all 512,000 bytes,
emitted 1,217 JSON bytes, and returned one match in 9.01 ms. The combined
search result, targeted read, 228-byte BF-004 edit command, and compact dry-run
result totaled 8,888 bytes. These are one local Debug fixture run, not a
throughput guarantee. Line-number reads still scan sequentially from the start
of the file; the hard return bound means the full-range read is explicitly
truncated rather than silently presented as complete.

Regression tests cover deterministic tree/list output, `.git` exclusion,
depth/entry/output caps, raw-byte hashes, UTF-8 BOM and mixed LF/CRLF offsets,
empty files, unsupported UTF-16, literal and ASCII-insensitive search,
inclusion filters, traversal rejection, symlink non-descent, and explicit
incomplete results at byte limits. An end-to-end test searches and reads the
exact line, builds a BF-004 edit command, validates and dry-runs it, then
approves it and checks that unrelated LF and CRLF bytes remain unchanged.
Subprocess tests parse JSON from all five inspection operations.

## BF-007A read-only edit-batch preparation

The shared Infrastructure API
`GenerationExecutor::PrepareEditBatch(plan, preview, maxRetainedSnapshotBytes)`
prepares an ordered batch of existing regular-file targeted edits from a plan
and the caller's already obtained preview. It does not inspect the filesystem
again, write files, request approval, or create temporary files or journals.
It rejects invalid or blocked previews, count/order/path/action mismatches,
unsupported plan operations, unavailable source/proposed bytes, inconsistent
source preconditions, unsafe or duplicate normalized destinations, and batches
that exceed the retained-snapshot byte limit.

The byte limit is checked with overflow-safe arithmetic before copying any
content. It accounts for the owned original and proposed raw-byte snapshots
retained by the result; it does not bound I/O or memory already used to produce
the preview. Each prepared file carries both exact byte strings and their raw
BLAKE3 fingerprints. UTF-8 BOM and LF/CRLF bytes are preserved. Preparation
replays the supplied edit declarations on the original snapshot and rejects
proposed bytes that cannot be reproduced exactly (`EditContentMismatch`).
The same configured byte limit bounds the logical size of each intermediate
replay candidate, independently of the aggregate retained-snapshot limit.
This is not a bound on total process memory or on earlier preview work.
A failed preparation returns a structured error and no partial file snapshots.

Preparation is only an observation of the supplied preview, not approval,
permission, a freshness lock, or a multi-file transaction guarantee. The
workspace may change immediately afterward.

## BF-007B guarded coordinated edit-batch execution

`GenerationExecutor::ExecuteEditBatch(plan, preview, workspaceRoot,
maxRetainedSnapshotBytes, authorizeBatch, authorizeEdit)` is a shared
Infrastructure API; it adds no CLI or GUI mode. It internally repeats edit
batch preparation and declaration replay, so it does not trust caller-mutated
readiness flags or fingerprints. It preflights every source in the requested
workspace, then asks for explicit batch authorization with the canonical
workspace and snapshots, followed by explicit approval for each file through
the existing collision callback. All approvals must be affirmative before any
write. It revalidates all sources after approval and uses the existing guarded
single-file replacement path, which rereads each source immediately before its
replacement. The batch-specific path resolves existing ancestors and targets
without creating missing directories or files.

The report preserves ordered per-file `Completed`, `Failed`, or `NotExecuted`
status, diagnostic detail, and mutation flags, including those returned by a
failed step. Execution stops at the first failure; an earlier completed file
remains changed and the report marks partial completion. If a staging file
cannot be removed after failure, the batch stops with
`STAGING_CLEANUP_FAILURE` and conservatively marks a possible persistent
workspace mutation; the diagnostic includes the staging path. Successful
temporary-file cleanup is not counted as a persistent mutation. This is
coordinated execution, not an atomic multi-file transaction. A TOCTOU interval
remains between the final source read and the replacement; crashes and rollback
are not handled. Durable recovery is BF-008. BF-007A and BF-007B are accepted
and independently verified.

Verification context: BF-005H has been accepted. BF-006B and BF-007A have been
independently verified with the VS 2022 Debug build, all 6 CTest entries,
direct generation tests, all 17 CLI test groups, and the reported diff and
whitespace checks. BF-007B passed the full Debug build, all six CTest suites
(3.29 seconds), and direct generation and CLI tests after hardening. Regressions
cover nested existing targets, parent disappearance during approval, and
successful staging cleanup following a blocked Windows replacement. A
post-preflight ancestor race and staging cleanup failure were not deterministically
reproduced; the remaining path-based race and crash limitations still apply.

## BF-008A in-memory recovery journal record and codec

`RecoveryJournalCodec::PrepareRecord(plan, preview, workspaceIdentity, limits)`
re-runs `GenerationExecutor::PrepareEditBatch` and creates an immutable,
ordered record for existing-file targeted edits. It rejects unsupported
operations, invalid or duplicate destinations, blocked/mismatched previews,
and batches outside the configured snapshot, entry, or encoded-byte limits.
Preparation does not change the workspace. It is not evidence that a user
approved the edits, that the snapshot is still fresh, or that the record is
authorized for recovery.

`RecoveryJournalCodec::Encode(record, limits)` and `Decode(bytes, limits)` use
format version 1. The deterministic binary layout is: 8-byte magic, little
endian u32 version, little endian u32 UTF-8 workspace-identity byte length and
identity bytes, little endian u32 entry count, then each entry's little endian
u32 UTF-8 slash-separated relative-path length and path bytes, little endian
u64 original/proposed byte lengths, 32-byte raw BLAKE3 hashes for original and
proposed contents, followed by the exact original and proposed bytes. A final
32-byte BLAKE3 digest covers every preceding encoded byte. Decode requires
exact consumption and validates version, lengths, limits, portable path
safety, ASCII case-insensitive duplicate and overlapping paths, per-content
hashes, and record integrity before returning an immutable record. Journal
relative paths are restricted to printable ASCII, at most 4096 bytes total and
255 bytes per component, without leading/trailing spaces, trailing dots,
reserved Windows device names, or prohibited characters. Non-ASCII filenames
remain deferred even though source bytes and workspace context retain UTF-8
support. Codec path checks alone cannot establish physical identity or detect
hard links, short-name aliases, or reparse traversal; BF-008B's Windows store
adds physical checks for publication.

BF-008A passed independent VS 2022 Debug compilation and all seven CTest suites
after path hardening. Owner acceptance is recorded. Its codec remains an
in-memory operation and writes neither journals nor target files.

## BF-008B Windows persistent journal store

`RecoveryJournalStore::Publish(plan, preview, workspaceRoot,
trustedJournalDirectory, journalFileName, authorizePublication, limits)` derives
a versioned workspace identity from an opened directory's volume serial, file
ID, and normalized final path. It supplies that identity to
`RecoveryJournalCodec::PrepareRecord`; callers cannot choose the identity for
this publication API. The selected journal directory must already exist, be a
strict descendant of the workspace on the same volume, and pass component by
component no-follow directory checks. UNC, mapped-network, removable, and
non-Windows paths, reparse/junction components, and unverifiable identities
fail closed.

Before and after the publication-authorization callback, the store opens every
existing target without following reparse points, verifies normalized physical
containment, confirms its original bytes match the record, and rejects duplicate
physical file IDs or ambiguous hard-link/short-name aliases. The callback
authorizes journal publication only; it does not authorize source edits. The
preview API carries no workspace provenance, so matching target bytes and
physical checks cannot prove that the supplied preview was originally created
from this workspace. The store binds the record to the selected workspace at
publication time; consumers must retain that limitation. The designated
directory's ACL is not audited and must be trusted by the caller.

Publication exclusively creates a bounded staging file relative to the
verified journal-directory handle, writes and flushes its contents, and renames
it relative to that handle without replacement using native
`NtSetInformationFile(FileRenameInformation)`. It does not fall back to
pathname-based rename. Staging uses normal file attributes so published
records do not retain hidden or temporary-file attributes. After staging is flushed, it
rechecks every target's original bytes and physical identity before rename. It
verifies the published handle's physical identity and exact bytes before
returning success. A change can still race after the final target check; later
execution must revalidate sources. Existing journals are never overwritten.
Failure results distinguish denied/failed
publication, possible residual staging artifacts, and uncertain publication
after rename. Staging cleanup is attempted only through the owned, identity
checked handle and is reported as uncertain if absence cannot be verified.
`RecoveryJournalStore::Read` performs a bounded, no-follow read and checks the
decoded workspace identity. Neither API edits source files or runs recovery.

Only staged file contents are flushed. Directory-entry durability across
power loss is not guaranteed; there is no crash-recovery, rollback, or
execution integration in this milestone. The record's BLAKE3 digest remains unkeyed
integrity checking, not authentication or approval evidence. BF-008B is
implemented, independently verified after correcting the missing helper
declaration, native handle-relative rename, staging attributes, and an
inconsistent hard-link test assertion. The full VS 2022 Debug build, all eight
CTest suites (3.44 seconds), and direct store tests passed. The short-name
alias integration case skipped because the test filesystem did not supply an
alternate name. Owner acceptance is recorded.

## BF-008C read-only recovery state inspection

`RecoveryJournalStore::Inspect(workspaceRoot, trustedJournalDirectory,
journalFileName, limits)` loads the named journal through the store's bounded
`Read` path, then derives and rechecks workspace and journal-directory identity
before and after observations. Callers cannot supply an arbitrary record or
workspace identity to this operation. Non-Windows builds report unsupported.

Each entry is classified as `Original`, `Proposed`, `Unchanged`, `Missing`,
`Diverged`, or `Unverifiable`. Missing leaf and missing ancestor are distinct
and are reported only after handle-relative no-follow traversal confirms the
absence twice. Reparse points, type conflicts, permissions/read failures,
aliases, duplicate physical destinations, and identity/path changes are
unverifiable and block a complete result. When an observed size matches
neither saved snapshot length, it is definitely diverged without allocating
or reading the file. Same-length content mismatch is separately reported.
Per-file, aggregate-read, and entry-count limits return an incomplete result;
inspection does not allocate from a target's untrusted size before checking the
configured limits.

The API opens existing targets through verified handles, reads bounded raw
bytes, rechecks identity/path/metadata, rejects physical aliases and
duplicate destinations, then re-reads the journal and verifies its workspace
identity and record fingerprint before returning. Observation is non-atomic:
same-content external replacement is indistinguishable from no replacement,
and a change can race between checks. Version 1 stores no target file IDs and
its BLAKE3 record fingerprint is unkeyed, so neither identifies who changed a
file nor proves approval or transaction completion. These states are evidence
for later explicit guarded decisions only; none makes rollback automatically
eligible. BF-008C has no write, rollback, execution, CLI, or GUI behavior.
Rogue independently corrected Windows metadata/size calls, a shared helper
signature, a test string conversion and missing fixture journal-directory
creation. The full VS 2022 Debug build, all nine CTest suites (3.32 seconds),
and direct inspection tests passed. Journal re-read compares the record
contents; it does not pin the original journal file ID across the scan.
BF-008C is accepted. Guarded rollback and live execution integration remain
separate milestones.

## BF-008D guarded journal rollback API

`RecoveryJournalStore::Rollback(workspaceRoot, trustedJournalDirectory,
journalFileName, authorizeBatch, approveEntry, limits)` is a Windows-only
Infrastructure API. It loads and decodes the journal itself through the
verified designated directory, pins the journal file handle against ordinary
write/delete opens for the duration of the operation, and binds both approval
callbacks to the derived workspace identity, physical journal identity, record
fingerprint, and ordered proposed-to-original candidates. The journal directory
must already exist within the workspace. The record digest is unkeyed: a valid
record is not evidence that BootstrapForge performed the edits or that a user
previously approved them.

Before prompting, the API must verify every destination as an existing regular
file and compare exact raw bytes with the journal snapshots. Only `Proposed`
entries are eligible to restore; `Original` and `Unchanged` are no-write
entries. Missing, diverged, aliased, reparse, unreadable, over-limit, or
otherwise unverifiable entries block the entire batch before approval. Both
the batch callback and every per-file callback must affirm. The API retains
no-delete-sharing handles on verified path components where Windows sharing
permits and restrictive target handles through approval. These reduce ordinary
namespace races but are not a kernel-level lock. It rechecks the complete set after approval and before
the first write, then rechecks each target and the pinned journal before each
replacement. Missing files and parents are never recreated.

For each approved target, exact original bytes (including BOM and line endings)
are written to a unique file created relative to the verified target parent,
flushed, and checked before a handle-relative native replacement. The resulting
file identity and bytes are verified. The API stops after the first failure and
reports no-op/restored/failed/not-executed entries, confirmed target changes,
partial completion, uncertain outcomes, and possible staging residue. It never
deletes or edits the journal.

The native Windows replacement primitive cannot atomically compare the current
destination file ID with the ID observed during preflight. The target handle is
closed immediately before rename so Windows can replace the file; a narrow
race remains in that interval. This does not claim a conditional replace,
atomic multi-file rollback, or rollback attribution to BootstrapForge. It
restores file bytes only; ACLs, timestamps, alternate streams, and other file
metadata are not restored. There is no power-loss durability guarantee. The
API is not integrated into edit execution and has no CLI/GUI or automatic
recovery path. Non-Windows builds fail closed. BF-008D is independently
verified after Rogue corrected the post-rename verification sharing flags,
ensured failed revalidation cannot permit rename without a diagnostic, and
added pre-approval rejection of oversized original restoration snapshots.
The full VS 2022 Debug build, all ten CTest suites (4.53 seconds), nine direct
rollback test groups, and git diff --check passed. The new restore-limit
regression passed. BF-008D is accepted. Journal-backed live edit execution is
the separate BF-008E milestone.

## BF-008E opt-in journal-backed edit execution

`RecoveryJournalStore::ExecuteEditBatchWithJournal(...)` is an opt-in Windows
Infrastructure API. It does not change the legacy executor, CLI, or GUI.
It revalidates the plan and preview, derives a physical workspace identity,
requires separate journal-publication authorization, batch execution approval,
and approval for every changed file. All approvals are collected before the
journal is published. Missing callbacks fail closed. Identical original and
proposed snapshots are no-op entries and are never written; a batch consisting
only of no-ops completes without publishing a journal only after live workspace,
target identity, raw-byte, path, and resource-limit verification.

For a changing batch, the API validates and holds existing target files before
publication. The publisher writes and flushes the bounded journal and verifies
its exact bytes and physical identity. The execution API then pins the journal
against ordinary writes/deletes and checks its physical identity, fingerprint,
exact encoded bytes, workspace, entry order, and snapshots against the same
reviewed plan/preview. The optional journal-ready observer runs at a deterministic
checkpoint after those checks while every target still matches its original
bytes; it is a progress/inspection hook, not an approval. A failed observer
retains the verified journal and performs no target write.

Only after that checkpoint does execution stage a changed target's proposed
raw bytes in its verified parent, flush and check them, revalidate the journal
and source immediately before replacement, then verify installed identity and
exact bytes. It stops on the first failure. Results distinguish journal
publication, verification and possible residue from per-file no-op/completed/
failed/not-executed status, confirmed changes, possible mutations, target-stage
residue and partial completion. Once published, the journal is preserved on
every outcome. Use `Inspect` to classify current targets before considering
explicit `Rollback`; rollback is never automatic.

The journal digest is unkeyed and v1 stores no historical target IDs, so it is
not authorship or approval evidence. Windows has no conditional
file-ID compare-and-replace in the primitive used here; a narrow race remains
after the target handle closes for replacement. This provides no atomic
multi-file transaction or guaranteed directory-entry durability across power
loss. Byte and entry limits fail closed. Non-Windows builds report unsupported.
There is no CLI/GUI integration or live transaction recovery. BF-008D is
accepted and verified; BF-008E is independently verified after Rogue corrected
post-replacement sharing, fail-closed revalidation, stale no-op handling, and
early preparation bounds. Full VS 2022 Debug build, all eleven CTest suites
(4.33 seconds), six direct execution groups, and git diff --check passed.
BF-008 overall is accepted within its documented Windows scope. Public CLI
recovery inspection, journal-backed apply, and guarded rollback are separate
BF-009 milestones. Journals retain exact source snapshots and must be treated
as sensitive workspace data.

## BF-009A read-only CLI recovery inspection

Use the explicit read-only command:

```text
BootstrapForgeCLI journal-inspect --workspace <absolute-directory> --journal-dir <existing-absolute-directory> --journal-file <safe-name> [--max-entries N] [--max-file-bytes N] [--max-total-bytes N] --json
```

`--workspace`, `--journal-dir`, `--journal-file`, and `--json` are required.
Both directory arguments must be absolute; the Windows recovery store verifies
the existing workspace and journal directory using handle-based checks on a
local fixed drive.
The journal name is one safe printable ASCII filename, not a path. Duplicate,
missing, unsupported, or conflicting options are rejected with exit code 2.
No journal is created, changed, or removed, and this command never requests
approval or performs rollback.

The command emits one UTF-8 schema-v1 JSON object followed by a newline on
stdout. It uses `RecoveryJournalStore::Inspect`, not a second journal parser.
The `recoveryInspection` object has stable `status` values (`complete`,
`incomplete`, `blocked`, `unsupported`), completeness and omission counts,
target bytes-read counters, a bounded diagnostic code, and ordered entries with
workspace-relative path, one of `original`, `proposed`, `unchanged`, `missing`,
`diverged`, or `unverifiable`, a stable reason code, and `observedBytes` when
available. Snapshot contents, absolute workspace paths, workspace identities,
and native physical IDs are omitted. Diagnostics are also written to stderr.
Reason codes are `none`, `missing_leaf`, `missing_ancestor`,
`definite_size_mismatch`, `content_mismatch`, `per_file_byte_limit`,
`aggregate_byte_limit`, `reparse_point`, `directory_conflict`,
`permission_denied`, `read_failure`, `path_alias`, `physical_alias`,
`duplicate_physical_destination`, `identity_changed`, and `journal_changed`.
An observed `proposed` state says only that current bytes equal the journal's
proposed snapshot; it is not proof of authorship or authorization to roll back.
A complete observation may include missing or diverged files.

Exit and status mapping:

| Observation | JSON `status` | Exit |
| --- | --- | ---: |
| Complete observation, including missing/diverged states | `success` | 0 |
| Bounded/incomplete observation or output truncation | `partial_completion` | 8 |
| Blocked verification or unsupported platform | `filesystem_failure` | 7 |
| Invalid/missing/duplicate/irrelevant arguments | `invalid_arguments` | 2 |

Inspection limits default to 2,000 entries, 4 MiB per target, and 32 MiB total
target reads. `--max-entries` accepts 1–4,096, `--max-file-bytes` accepts
4–16,777,216, and `--max-total-bytes` accepts 4–67,108,864. The journal codec
also retains fixed entry, snapshot, and encoded-size bounds. Serialized output
is capped at 1 MiB including JSON escaping and the newline; when needed, the
command returns an ordered prefix, reports all omitted entries, and marks
otherwise complete observations incomplete. Blocked or unsupported observations
retain their failure status even when truncated. `entriesOmittedByStore` and
`entriesOmittedByOutput` remain separate; `entriesOmitted` is their total.
Returned and omitted diagnostic counts are included independently.

Recovery journals contain exact original and proposed file snapshots and must
be treated as sensitive data. Users are responsible for protecting the trusted
journal directory with appropriate ACLs. General workspace inspection still
excludes `.git` by default but does not silently exclude `.bootstrapforge`;
exclude `.bootstrapforge/journals` explicitly when using broad tree/list/search
inspection. BF-009A is accepted and independently verified following JSON
array compatibility, truncation status, and journal directory access fixes.
Publication no longer requests blanket FILE_DELETE_CHILD access; owned staging
cleanup still requires the verified file handle's DELETE permission.
The full VS 2022 Debug build, all eleven CTest suites (4.31 seconds), including
real CLI subprocess tests, and git diff --check passed. Output-size truncation
at the actual 1 MiB boundary was reviewed but not separately exercised.
BF-009B journal-backed CLI apply is accepted. BF-009C adds the separate explicit
rollback command described below.

## BF-009B opt-in journal-backed apply

The ordinary `apply` path remains unchanged when journal options are omitted.
To opt in to the coordinated recovery-journal flow, supply both options:

```text
BootstrapForgeCLI apply --workspace <absolute-directory> --command-file <file> --journal-dir <existing-absolute-directory> --journal-file <safe-name> [--expect-plan-blake3 <64-hex>] --json
```

The journal directory must already exist. The journal filename must be one safe
printable-ASCII component. Partial, duplicate, unsupported, or irrelevant
journal options are rejected with exit 2. This mode accepts only conflict-free
plans consisting of existing targeted file edits. Creation, replacement from a
whole-file declaration, removal, and directory operations are rejected before
approval. `--expect-plan-blake3` keeps the normal fresh-preview comparison and
must match before any prompt or publication. Command text from standard input
is not accepted for apply. Noninteractive callers receive exit 5; there is no
automatic approval option.

For a changed edit batch, the CLI requests approvals in this order: overall
batch, each changed file, then publication of the recovery journal. Per-file
prompts show up to 8 KiB of original and proposed bytes plus their raw BLAKE3
fingerprints; JSON stdout never includes snapshot content. A declined approval,
stale preflight/source, journal collision, or publication failure stops before
target writes. The shared executor prepares and revalidates the exact edit
snapshots, publishes and verifies the journal, then applies the same ordered
snapshots. A later target failure may leave earlier approved files changed; the
result reports confirmed and possible mutations separately. An all-no-op batch
requires the interactive batch confirmation but does not create a journal or
write target files.

The schema-v1 JSON adds `recoveryJournal`, which separates publication state,
verification, uncertainty, and possible residual artifacts from target
outcomes. Its fingerprint identifies the unkeyed journal record; it is not
authentication or authorship evidence. The locator is workspace-relative only
when it can be represented safely; otherwise JSON returns the requested safe
filename and directs the caller to reuse the invocation's `--journal-dir`.
Ordered `operations` report `completed`, `no_op`, `failed`, or `not_executed`,
with confirmed `changed`, `mutationPossible`, and residual-artifact flags.
`workspaceChanged` reports only confirmed target changes. On output above 1 MiB
the ordered operation prefix is retained, omission counts are explicit, and the
execution status and summary are preserved. `targetResultsReturned`,
`targetResultsOmittedByOutput`, `diagnosticsReturned`, and `diagnosticsOmitted`
make the retained prefix and omitted details explicit.

Exit mapping uses the existing CLI codes: 0 for verified completion, 2 for
invalid arguments, 4 for unsupported/invalid plans or fingerprint mismatch, 5
when interactive approval is unavailable, 6 for a declined approval, 7 for a
failure before confirmed target changes, and 8 for partial or uncertain
outcomes. A published journal is retained after every later failure; the CLI
does not roll it back or delete it. Use `journal-inspect` before choosing any
manual recovery action.

Recovery journals contain the exact original and proposed raw file snapshots.
Store them only in a directory whose ACLs the user trusts, and exclude the
journal directory from broad source-inspection commands. The current journal
format is unkeyed and does not prove who authored or applied changes. Windows
does not provide the conditional file-ID replacement needed to eliminate the
small race after final target validation; multi-file execution is not atomic,
and directory-entry durability across power loss is not guaranteed. The flow is
Windows-only and fails closed elsewhere. BF-009B is independently verified
after Rogue corrected the approval-time external-writer regression test,
diagnostic omission accounting, and a compiler warning. The full VS 2022
Debug build, all eleven CTest suites (5.30 seconds), direct CLI tests,
subprocess tests, and git diff --check passed. The fixed 1 MiB output
boundary was not separately exercised. Owner acceptance is recorded.

## BF-009C explicit guarded CLI rollback

Rollback is a separate opt-in operation. It loads, pins, and validates the
persisted record through `RecoveryJournalStore::Rollback`; it does not parse a
caller-supplied record or trust an earlier inspection result.

```text
BootstrapForgeCLI journal-rollback --workspace <absolute-directory> --journal-dir <existing-absolute-directory> --journal-file <safe-name> [--expect-journal-blake3 <64-hex>] --json
```

All directory and filename arguments are required and follow the same safe
path rules as `journal-inspect`. The journal directory must already exist.
Optional `--expect-journal-blake3` accepts exactly 64 hexadecimal characters,
normalizes uppercase input, and is compared with the fingerprint of the
verified pinned record inside batch authorization, before any prompt or write.
A mismatch returns exit 4 and includes expected and observed fingerprints.
If the store cannot produce a verified pinned fingerprint, the operation is
blocked with exit 7 before approval.
`journal-inspect` exposes the unkeyed fingerprint only after the complete
observation has revalidated the same record and directory identities.

The command requires a real interactive terminal. It first prints the pinned
journal fingerprint and every ordered proposed-to-original candidate, showing
the current proposed BLAKE3/byte length and the original restore BLAKE3/byte
length. A separate batch confirmation binds approval to that displayed list,
then each actual restore candidate is displayed again and requires its own
affirmative approval. No target is written until every required approval has
been received. Already-original or identical-snapshot entries are no-ops and
are never written; an all-no-op journal still requires batch confirmation.
Missing, diverged, unverifiable, unsafe, aliased, stale, or over-limit targets
block the whole batch before approval. Approval refusal, callback failure,
noninteractive input, wrong-workspace journals, and fingerprint mismatches
perform no target mutation. The journal is never removed or rewritten.

Schema-v1 JSON adds `recoveryRollback` with the verified fingerprint when
available, safe requested filename and directory hint, ordered relative paths,
observed states, reason codes, `no_op`/`restored`/`failed`/`not_executed`
statuses, confirmed and possible mutations, residual-artifact flags, partial
and uncertain state, and exact output omission counts. It contains no raw
snapshots, absolute sensitive paths, or native physical IDs. JSON stdout is
capped at 1 MiB including the newline; an ordered prefix is returned if entry
details need truncation, while the actual outcome and exact omitted count remain
present. `workspaceChanged` reports confirmed target restorations; explicit
`journalWritePerformed`/`journalDeletePerformed` fields remain false so journal
metadata is not counted as a source-file mutation. Prompts and bounded
diagnostics go to stderr. `entriesReturned`, `entriesOmittedByOutput`,
`diagnosticsReturned`, and `diagnosticsOmitted` report the exact serialized
prefix and output omission counts.

| Outcome | Exit |
| --- | ---: |
| Completed restoration or approved no-op | 0 |
| Invalid, missing, duplicate, conflicting, or unsafe arguments | 2 |
| Reviewed fingerprint mismatch on a verified pinned record | 4 |
| Interactive approval unavailable | 5 |
| Batch or per-file approval declined/failed | 6 |
| Blocked, unsupported, or failed before changes | 7 |
| Partial or uncertain restoration | 8 |

The journal digest is unkeyed, the record has no cryptographic authorization,
and v1 stores no historical target file IDs. It does not prove who changed a
target or authorize rollback on its own. Protect the journal directory with
trusted ACLs because it contains exact source snapshots. Windows does not
provide the conditional file-ID replacement used here; a narrow race remains
after final target validation and handle close. Rollback is not an atomic
multi-file transaction, and directory-entry durability across power loss is
not guaranteed. Failed replacements may leave a verified/possible staging
artifact; the command reports residue and partial mutations without silently
cleaning or retrying. Non-Windows platforms fail closed.

BF-009B is accepted and independently verified. BF-009C is independently
verified after Rogue corrected CLI result initialization, the test result
reference, and the serialized rollback output size check. The full VS 2022
Debug build and all eleven CTest suites (4.90 seconds) passed, including CLI
subprocess tests. The actual 1 MiB truncation boundary was not separately
exercised. BF-009C and BF-009 overall are accepted within their documented
Windows scope. BF-010 addresses protocol bounds, approval display safety, and
journal confidentiality in separate, narrowly scoped stages.

## BF-010A bounded recovery JSON output

The `journal-inspect`, journal-backed `apply`, and `journal-rollback` JSON
responses are limited to 1 MiB of UTF-8 output, including the final newline.
The serializer accounts for JSON escaping and multibyte UTF-8 bytes. It keeps
an ordered prefix of each detail array and reports returned and output-omitted
counts separately; inspection also distinguishes entries omitted by its store
from entries omitted by the output budget. Diagnostics have their own returned
and omitted counts. Truncating inspection details downgrades only an otherwise
complete observation to `incomplete`/exit 8; blocked and unsupported inspection
remain exit 7. Apply and rollback preserve their actual status, exit, summary,
confirmed and possible mutations, journal publication state, fingerprint, and
recovery metadata when details are omitted. A metadata-only fallback and final
serialized-byte check are in place for the unlikely case that details cannot
be removed without affecting the limit.

The shared helper computes the empty-array document size and encodes each array
item once during sizing, then selects prefixes in one linear pass. The final
bounded document is serialized once for emission. It preflights oversized
values before encoding them, avoiding a large temporary string for a single
unbounded detail. On Windows it reserves one byte for the CRT's usual
LF-to-CRLF conversion on stdout; the emitted byte stream remains at or below
1 MiB.

Synthetic fixtures through this production helper cover exact cap-1, cap, and
cap+1 boundaries for all three response types; UTF-8, escaped characters,
ordered prefixes, a ten-to-nine count-width change, exact omission counts,
diagnostics-only pressure, upstream inspection omissions, complete/incomplete/
blocked/unsupported inspection states, successful/partial/uncertain apply and
rollback outcomes, and empty no-op results. CLI subprocess assertions cover
small one-document responses with a single newline for inspection, apply, and
rollback. BF-010A is independently verified after Rogue corrected the escaped
fixture literal, empty apply array initialization, and the nine-entry boundary
fixture's allowance for additional truncation metadata. Full VS 2022 Debug
build, eleven CTest suites (6.17 seconds), direct CLI boundary tests and small
subprocess tests passed. Exact-limit cases use the shared production helper
with synthetic metadata callbacks, not full-size real CLI subprocess results.
BF-010A is owner-accepted. BF-010B approval rendering and BF-010C journal
confidentiality are tracked separately.

## BF-010B human approval rendering

Human-readable preview, apply, collision/replacement/removal approval, and
journal apply/rollback candidate output treats source bytes, paths, names, and
diagnostic text as data. Safe readable Unicode remains readable. C0/C1
controls, terminal controls, bidi and other selected invisible format scalars,
noncharacters, and malformed UTF-8 bytes are rendered as visible ASCII tokens
such as `\u{001B}` and `\xFF`. Literal backslashes are doubled so source text
cannot be mistaken for one of the renderer's escape tokens. Source bytes and
their BLAKE3 fingerprints are never normalized or changed by display.

Multiline source is enclosed by trusted `--- BEGIN ... ---` and `--- END ... ---`
markers, and each source line is prefixed with `| `. This makes a source line
that resembles an approval prompt visibly part of the displayed data. Content
previews show the exact source byte total, shown count, omitted count, and raw
fingerprint when the approval flow already reports one. Content previews are
bounded to 8 KiB of source bytes per block; command diagnostic excerpts are
bounded to 2 KiB. Other fields are bounded by their caller and report omitted
source-byte counts. Truncation never splits a valid UTF-8 scalar or an escape
token.

This rendering policy does not alter interactive prompts, accepted input
choices, approval requirements, raw plan identity, journal contents, or JSON
content values. JSON stdout remains exact-content/schema compatible; when JSON
mode has human prompts or diagnostics, those remain on stderr and use safe
rendering. Display safety is not an authorization mechanism. Unicode lookalikes,
visual confusables, terminal-specific behavior, and social engineering cannot
be fully eliminated by escaping controls.

BF-010B is implemented and independently verified after Rogue corrected
two compilation defects and test fixtures. Full VS 2022 Debug build,
eleven CTest suites (7.42 seconds), CLI subprocess tests, and git diff --check
passed. Targeted edits still reject binary controls and malformed UTF-8;
renderer and legacy replacement tests exercise those cases separately.
Unicode destination-name conversion outside the active Windows code page
remains an existing limitation; the CLI path-rendering test uses a Unicode
workspace path instead. The change adds a shared safe terminal renderer,
routes approval and diagnostic fields through it, and adds production-renderer
plus CLI interactive-seam coverage for ANSI CSI/OSC and clipboard-style payloads,
control/invisible Unicode, malformed bytes, prompt-like source lines,
UTF-8/escape truncation boundaries, JSON fidelity, explicit refusal, and
journal-backed apply/rollback raw-byte behavior. Owner acceptance is recorded.

## BF-010C recovery artifact inspection defaults

Generic workspace inspection omits `.bootstrapforge/journals/`, components
ending in `.bfjournal`, and exact store-owned `.bf-journal-stage-<pid>-<counter>.tmp`
names by default for tree/list/search; direct safe-relative list/stat/read/search
requests to those names fail closed with `RECOVERY_ARTIFACT_PROTECTED` (exit 7).
Matching uses ASCII case folding, and Windows additionally checks canonical
paths already obtained from verified handles. These rules cannot be overridden
by include/exclude patterns and leave unrelated `.bootstrapforge` metadata
visible. Narrow `.gitignore` patterns prevent new accidental tracking of
conventional artifacts without changing existing tracked files.

This is accidental-exposure prevention only. It is not an ACL or adversarial
security boundary: OS reads and Git remain unaffected; hard-link aliases,
arbitrary renamed/custom-extension journals, and custom locations are not
guaranteed to be found. Existing recovery commands retain custom-path
compatibility; users should protect custom locations with OS ACLs and explicit
inspection excludes. No journal magic scan is done for nonstandard names.

Focused tests cover traversal exclusions, nested/direct requests, case
variants, include override attempts, exact stage names and near misses,
ordinary nearby `.bootstrapforge` metadata, no returned snapshots/hashes/hits,
and unchanged recovery command coverage. BF-010C is independently verified:
full VS 2022 Debug build, eleven CTest suites (7.08 seconds), CLI subprocess
tests, and git diff --check passed. Additional final-symlink alias coverage
was subsequently verified by Rogue: full Debug build, eleven CTest suites
(6.47 seconds), direct CLI tests and git diff --check passed. Owner directed
resumption of development after BF-010; acceptance is recorded on that basis.
The documented accidental-exposure limitations remain unchanged.

## BF-011E7C read-only creation recovery inspection

`creation-recovery-inspect --workspace <absolute-directory> --operation-id
<uint64-decimal> --json` is a separate, JSON-only command for the versioned
creation-recovery evidence. It calls the Infrastructure `InspectCreationRecovery`
API and derives the conventional journal and stage artifact names from the
workspace and operation ID. It accepts no journal filename or directory
override. The ID is canonical ASCII decimal: `0` is valid, nonzero values may
not have leading zeroes, and signs, whitespace, trailing text, duplicates, and
overflow are rejected before filesystem inspection. JSON represents the ID as
a decimal string so JavaScript clients preserve the full uint64 value.

The only optional controls lower existing byte limits:

- `--max-aggregate-record-read-bytes N`, from 1 through the 256 MiB default.
- `--max-aggregate-object-read-bytes N`, from 1 through the 192 MiB default.

Other inspector defaults remain in force and are returned in the JSON: 48 MiB
per object; 16,384 directory entries; 64 MiB parsed directory-record work;
4,096 directory queries; 256 MiB directory buffer capacity; 1,024 retained
handles; 2 MiB retained metadata; 4 KiB diagnostics; 1 GiB codec-input work;
64 KiB stream-query capacity; and the creation codec defaults of 64 MiB per
record, 48 MiB desired bytes, 128 MiB per pair, 1 MiB codec metadata, 4,096
path bytes, 255 component bytes, and 256 parents. CLI options cannot raise any
of these limits.

The result has top-level schema version 1 and nested
`inspectionSchemaVersion` 1. Its nested status is one of `complete`,
`incomplete`, `blocked`, or
`unsupported_platform`; `complete` means the bounded observation completed and
does not mean the conclusion is favorable. The conclusion and reason strings
are stable projections of the Infrastructure enums. Four evidence rows cover
the P1 intent record, P2 stage-bound record, destination, and reserved stage
leaf.
Absent or unobserved byte counts and hashes are JSON `null`; a measured zero is
the number `0`. Record payload-integrity BLAKE3 and full-encoded BLAKE3 are
separate fields. Object hashes describe observed default-stream bytes. Relative
locators and current physical IDs are included only when returned by the
inspector; the workspace identity is represented only by its BLAKE3 digest,
or `null` when root verification did not establish one.
The command does not emit absolute paths, raw record payloads, desired file
bytes, or native diagnostic detail.

Metrics put actual observations and conservative reservations in separate
objects. Read-byte counters include bytes consumed by successful and partial
reads. Directory buffer capacity provided to Win32 is distinct from parsed
record-span bytes because that API does not report the number of returned
bytes. Reserved handles, codec input, and metadata are bounds, not observed
resource consumption. Stream metadata reports parsed bytes and reserved query
capacity; no actual stream-query call counter is exposed by the current store
API.

Exit codes follow the existing CLI convention: 0 for a complete observation,
even when it reports conflict or ambiguity; 8 for incomplete; 7 for blocked or
unsupported; and 2 for invalid arguments. The JSON always states that no
authority or historical ownership was established. The operation never
resumes, installs, rolls back, deletes, or cleans up artifacts and does not
recommend a destructive action. Historical creation recovery remains
manual-only. The v1 `journal-inspect` and `journal-rollback` commands keep their
separate formats and behavior.

All other workspace, journal, generation, and search options are rejected for
this command before the inspector is called. Conversely, `--operation-id` and
the two creation read caps are accepted only by this command.

## BF-011E8A read-only desired-manifest reconciliation preview

`reconcile-preview --workspace <absolute-directory> --manifest-file
<absolute-file> --json` is a JSON-only observation command. All four arguments
are required. Its exact allowlist rejects generic search/tree, generation,
journal, recovery, and output-control options before opening either path. The
manifest is read through the bounded C1 validator; a ready result is scanned
with the established physical-snapshot policy, converted to a C2 preview, and
revalidated by C3 with a fresh bounded scan. The manifest is not silently
excluded from the workspace: when it is inside the workspace, it can appear as
an unmanaged extra. The command does not accept stdin, approval callbacks,
plans, or mutation options.

An optional `--select-create <exact-canonical-relative-file-path>` asks the
same invocation to prepare one pure E2 intent, but only after C1, C2, and C3
are ready and match. The path must use the exact safe ASCII relative spelling;
it is not normalized. The selection must identify one desired regular-file
`CreateCandidate` whose parent directories were observed in C2. Updates,
directories, extras, conflicts, missing parents, case-only mismatches, and
unready evidence fail closed. The JSON adds `selectedCreationIntent` only when
the option was supplied, with the selected logical ID/path, desired byte size
and BLAKE3, E2 identity, exact raw-manifest and C2 semantic identities, applied
policies/limits, deferred-scope counts, and bounded observed parent identities.
The required preimage is `absent`, while `snapshotObservation` reports the
typed E2 observation only after intent preparation succeeds. Before E2 runs,
or when it fails, that field is `null`; a failed selection does not establish
that the destination was unobserved. A successful E2 create intent reports
`not_observed_in_snapshot`. `nativeAbsenceVerified` always remains false.
Desired content bytes, absolute paths, and approval tokens are not returned.
The E2 identity is not an operation ID or reusable authority. If C3 matched
but E2 selection failed, the message identifies the selected-intent failure;
a C3 mismatch retains its live-verification failure. Output omission makes
both the general handoff and selected-intent reviewability false.
BF-011E8B1 and its narrow H correction remain pending independent Rogue
review; this command remains read-only and grants no execution authority.

The schema separates manifest validation, initial physical scan, reviewed C2
preview, and C3 live revalidation. It reports raw-manifest BLAKE3, C2 semantic
fingerprint/version, a BLAKE3 digest of the workspace root identity, applied
policy versions and limits, ordered relative evidence, action counts, and
bounded diagnostics. Desired logical IDs remain separate from physical
identity summaries. File content is represented only by size and raw BLAKE3;
no payload bytes, absolute paths, or native diagnostic text are returned.
`workspaceRootIdentityBlake3` is a stable locator digest, not authentication.

The response is capped at 1 MiB and maps at most 4,096 rows and 1 MiB of text
per evidence array. Every array reports source, returned, and omitted counts.
If any evidence is omitted, the output is marked truncated, the handoff is
nonreviewable, and otherwise-successful/changed/incomplete evidence returns
exit 8 rather than presenting truncated rows as complete. Blocked, unsupported,
or unverifiable evidence keeps exit 7 even when its JSON is truncated. Fixed
C1, physical scan, and C2 policies remain in force; this command exposes no
limit overrides.

Exit 0 means C3 matched the reviewed C2 scope and exact raw manifest during
the bounded observation interval and the report was complete. Exit 8 means
changed/incomplete evidence or omitted output; exit 7 means blocked,
unsupported, or unverifiable evidence; exit 2 means invalid arguments. These
statuses do not establish approval, authentication, native destination
availability, or freshness after return. C1 performs the one bounded
manifest-file validation observation; `validatedFileObservationCount` is 1
only when that read produced ready evidence, and `inputBytesRead` records the
actual byte count. C2 and C3 reuse the same owned validated result; C3 does not
reopen `--manifest-file`. The handoff therefore binds that manifest
observation and the two workspace scan intervals, not the external manifest
path after validation. A future guarded operation must independently reread
the manifest and rebuild its own evidence. No Runtime, executor, native
absence proof, or mutation is involved. E8B2 must reopen the manifest, rebuild
C2 and E2, compare typed expected identities, require a complete eligible
preview, then obtain all six interactive approvals before using the public
guarded Store operation. It must not route through Runtime.

`output.serializedBytes` is the exact physical stdout size, including the
platform newline. Source counts describe pre-CLI-mapping evidence: retained
engine rows plus engine omissions for C1, initial-scan, C2, and C3 diagnostics
and C3 path/exclusion evidence, and the C2 preview vectors for entries/exclusions. Omitted counts
also include CLI row/text and final serialized-output omissions. The separately
reported C3 upstream-diagnostics omission is not added to the live diagnostic
array count, but still prevents a reviewable handoff. When a stage did not run,
its source count is `null` and returned/omitted counts are zero.

Isolated process tests cover stable repeated identities, formatting-only raw
provenance changes, changed workspace contents/unmanaged extras, updates,
manifest-inside-workspace behavior, invalid manifest and missing root, bounded
truncation, path/content disclosure, exact argument allowlisting, duplicate
and cross-command options, and no mutation. BF-011E8A remains pending Rogue
independent review; no owner acceptance is claimed. Full serial build and
suite results are recorded in the reconciliation assessment and roadmap.

The H2 correction keeps source totals independent from pre-mapping CLI
omissions and prevents final JSON bounding from restoring an initially
nonreviewable handoff. Native blocked, unsupported, or unverifiable states
retain exit 7 even when upstream diagnostics were omitted; those omissions
still mark output truncated and suppress handoff. An isolated 4,300-entry
fixture checks exact source totals through engine, mapping, and output caps.
Pure policy tests cover upstream-only omission, native blocked/unsupported/
unverifiable exit-7 precedence, changed/incomplete exit 8, exact match, and
monotonic handoff refusal. Full serial build and test results are recorded in
the reconciliation assessment.
BF-011E8A-H2 remains pending independent Rogue review.

## BF-011E8B2 strictly interactive selected-file creation

`reconcile-create --workspace <absolute-directory> --manifest-file
<absolute-file> --select-create <exact-canonical-relative-file-path>
--operation-id <canonical-uint64-decimal>
--expect-manifest-blake3 <64-hex>
--expect-reconciliation-blake3 <64-hex>
--expect-creation-intent-blake3 <64-hex> --json` is the opt-in single-file
creation command. Every option is required. Operation IDs accept canonical
decimal values from zero through `18446744073709551615`; signs, whitespace,
leading zeroes (except `0`), overflow, duplicate options, unknown flags, and
flags belonging to other commands are rejected before filesystem access.
Expected hashes must be nonzero BLAKE3 values. The command accepts no
noninteractive approval flag, stdin manifest, journal override, limit override,
resume, rollback, or cleanup option.

The command requires an interactive terminal and refuses before opening the
manifest or workspace otherwise, even if stdin contains `yes`. It freshly
validates the external manifest once, rebuilds C1/C2/C3/E2 evidence with the
established defaults, and compares all three typed expected identities plus
the exact selection. The full selected preview must also remain complete and
eligible for review. This is one manifest-file observation and two workspace
scan intervals; it does not claim a second manifest read. No approval occurs
when validation, preview projection, identity matching, or selection fails.
The protected `.bootstrapforge/journals` location must already exist; the
command never creates it.

Six separate synchronous approvals are requested in order: batch scope,
selected file, protocol, exact intent-record publication, exact stage-bound
record publication after the stage identity exists, and destination install.
Each displays bounded phase-specific evidence on stderr: selected path and
logical ID, desired size/hash, raw/C2/E2 fingerprints, root identity digest,
deferred scope, policy/resource reservations, relative artifact locators, and
the actual record/stage identity and hashes when available. It does not print
absolute native paths or file/record payload bytes. Only a single `y`/`yes`
line accepts a gate; `n`/`no`, EOF, malformed input, or an overlong response
denies it, without retries. Later denial retains any records or stage already
created. There is no automatic rollback or artifact cleanup.

The bounded JSON response separates confirmed workspace changes from
possible/uncertain outcomes, historical record/stage/install facts from final
verification, former stage-name observation from stage residue, and reserved
resource caps from measured counters. `workspaceChanged` can be true for
retained recovery artifacts even when the destination was not installed.
Successful completion requires the Store's final verification and release of
native handles. The response contains no content bytes, absolute paths, native
handles, reusable approval, or historical ownership claim. It is capped at
1 MiB. Exit 0 means fully verified completion; exit 2 means invalid arguments;
exit 5 means an interactive terminal is required; exit 6 means approval was
denied before effects; exit 7 means a pre-effect failure or block; exit 8
means partial or uncertain effects, including denial after effects. These
codes do not establish authorship or historical recovery authority.

This command uses the public guarded Infrastructure Store operation directly,
not the legacy Runtime. It supports one selected regular-file creation only;
it does not create parent directories or modify existing targets. E8B2 and
the narrow phase/report corrections are pending independent Rogue review.
Isolated CLI fixtures exercise successful binary/NUL content, all six approval
and EOF boundaries, expected-identity mismatches, workspace drift, missing
journal directories, deterministic-name collision, noninteractive refusal,
parser isolation, retained records, and read-only recovery inspection. No
real project target was executed. The latest serial VS2022 x64 Debug build
passed; CTest passed 23/23 (38.10s), and all 22 direct test executables exited
0 individually. The CLI subprocess suite passed the creation allowlist and
piped-input checks. DOS 8.3/long-path,
case-sensitive-directory, deterministic access-denied, forced-allocation,
maximum-payload, and non-Windows cases remain untested; the nonfatal Qt
`VCINSTALLDIR` and existing `u8path` deprecation warnings remain. The earlier
intermittent raw-NUL manifest failure was not reproduced and remains
unexplained. E8B2 awaits independent Rogue review.

Approval output must finish writing and flushing before the CLI reads a yes/no
line. If prompt display fails, the input remains unread and the phase is treated
as a bridge failure rather than a user's denial. After the Store returns, output
projection uses one fixed-buffer fallback that preserves the native facts or
marks them unknown when no result was returned. It never appends another JSON
document after a possibly partial stream write. The normal report and fallback
each make one write followed by one flush; either failure returns exit 8 without
retrying or appending another JSON document. This establishes stream
write/flush success, not durable delivery. A transport failure cannot guarantee
valid JSON if the stream accepted only a prefix. Summary `completed` is reserved for a verified Store completion
with all six callbacks and exact returned operation, provenance, and selection
identity; an attempted but incomplete operation is `failed`, with
`notExecuted` zero. The six approval views must keep the P1 record and deferred
scope stable, and keep the stage/P2 identity, hashes, encoded size, and codec
limits stable across the final two phases. These report and prompt corrections
remain pending independent Rogue review.

The final H2 correction explicitly flushes the one normal or fallback report
write. A write or flush failure returns exit 8 without retrying; this confirms
stream write/flush success, not durable delivery. Sync-failure tests verify the
native completion count and retained file/journal pair survive, while pre-effect
failures are described without claiming effects. CTest passed 23/23 and all 22
direct test executables exited 0; exact verification and platform limits are
recorded in the reconciliation assessment. E8B2-H2 remains pending independent
Rogue review.


### BF-011F2a — read-only D3 existing-file update batch review (pending independent Rogue review)

`reconcile-preview --review-updates --json` adds an opt-in review of **all** existing regular-file `UpdateCandidate` rows through the public D2A `LiveExistingFileReplacementPreparer`. It is mutually exclusive with `--select-create`; duplicate and cross-command uses are rejected by the command allowlist. The path reuses the already validated, owned C1 manifest input and the normal C2/C3 preview, then D2A performs its own fresh scan and prepares the exact D1 batch plus the existing v1 journal record in memory. The report therefore records one manifest-file observation and three workspace full-scan intervals: initial C2, C3 revalidation, and D2A update binding. It does not describe D2A as part of C3 or claim a two-scan flow.

A Ready result reports the canonical D1 target order, exact relative paths/logical IDs, observed physical IDs, before/after default-stream lengths and raw BLAKE3 values, D1 batch identity, v1 payload-integrity and full-encoded digests, encoded size, applied policies/limits and actually available metrics. It does not expose file bytes, absolute native paths, the journal workspace identity string, approval, operation ID, publication, or reusable execution authority. ACLs, timestamps, attributes, alternate streams, ownership, and other metadata are not represented or preserved by the v1 byte record. Creates remain deferred and unmanaged extras remain informational; no journal directory or metadata is initialized. A D2A `NotRequired` result is a verified read-only no-op with no D1 batch or journal identity, not an executable handoff.

`reviewable` requires a successful typed D2A result with nonempty raw/C2/D1 identities, exact ordered-target correspondence, complete native review evidence, and a complete bounded CLI projection. Any upstream or CLI omission, output truncation, changed/blocked/incomplete evidence, or failed typed identity check prevents handoff. The output includes observation counts and distinguishes the C1/C2 scan, C3 scan, and D2A scan. These are interval observations; the manifest is read once into owned validated evidence, not reopened for a second observation, and the report makes no freshness claim after return.

The process and unit fixtures cover one and multiple updates, embedded-NUL bytes, deferred creates and extras, stable D1/record identities, raw-manifest formatting changes with unchanged C2 semantics, changed target scope, create-only no-op, typed expected-identity mismatch/missing/moved cases, bounded truncation, strict flag isolation, exact output byte count, and unchanged workspace files with no metadata-directory creation. No update is executed. F2a is pending independent Rogue review; F2b interactive execution is a separate gate and must use the public guarded Store operation with explicit approvals. No Runtime/backend, GUI, CLI mutation, historical recovery, or real project target execution is involved.

Earlier BF-011F2a verification: serial VS2022 x64 Debug build exit 0; CTest 25/25 (38.32s); all 24 direct `BootstrapForge.*Tests.exe` programs exited 0 individually. The raw-NUL file-adapter case failed once in that prior run and passed on focused/full reruns; its cause remained unresolved.

The H correction makes D2A scan/preview metrics unavailable until those calls return, and candidate/target counts unavailable until their corresponding work is reached. The exact requested D2A limits are retained on the typed result, including failure results. `deferredScope` is the original reviewed C2 partition; `freshD2aScope` is a separate per-row count of the fresh D2A preview. Its unchanged/conflict fields are observed-row counts, with `classificationComplete` distinguishing a full pass from an early stop. The report preserves reviewed and observed fingerprints separately. `manifestValidatedEvidenceObservations` counts available validated C1 evidence; `manifestFileReadAttemptCount` is null because the validator does not expose a read-attempt counter, while `manifestInputBytesRead` is the validator's actual byte metric.

The earlier raw-NUL failure remains unexplained. After adding bounded diagnostic codes/details to that existing test failure message, 20 consecutive direct runs passed. Final serial verification after the report/identity corrections: build exit 0, CTest 25/25 (38.14s), and all 24 direct test executables exited 0. No production validator retry or speculative validator change was made. F2a remains pending independent Rogue review; no update was executed.

The H2 correction uses the same internal ASCII-folded, exact-spelling tie-break comparator as D1 preparation and the v1 codec. The typed matcher still requires strictly canonical order, rejects folded duplicate paths, and matches every target path exactly to its corresponding v1 record entry; no identity encoding changed. Root-level and nested mixed-case process fixtures verify the order `a.txt`, `B.txt`, `nested/a.txt`, `nested/B.txt`, a reviewable result, exact stdout byte accounting, and unchanged workspace contents. The typed expected-identity fixture confirms the same D1/record order. Final H2 verification: serial Debug build 0, targeted CLI process test 1/1, CTest 25/25 (38.79s), and all 24 direct test executables 0. F2a remains pending independent Rogue review; no update was executed.

Verification note: the first final CTest rerun had one intermittent failure in the existing `DesiredManifestValidationTests` raw-NUL file-adapter case (`Incomplete`, full expected byte count read, expected `InvalidJson` diagnostic absent). The focused executable then passed, and a complete CTest rerun passed 25/25 (38.32s); all 24 direct test executables also passed individually. The intermittent cause remains unresolved; no validator changes were made for this CLI task.

### BF-011F2b — strictly interactive D3 update execution (pending independent Rogue review)

`reconcile-update --workspace <absolute-directory> --manifest-file <absolute-file> --journal-file <safe-leaf.bfjournal> --expect-manifest-blake3 <64-hex> --expect-reconciliation-blake3 <64-hex> --expect-update-batch-blake3 <64-hex> --json` executes the complete reviewed D1 batch of existing regular-file `UpdateCandidate` rows through the public `RecoveryJournalStore::ExecuteExistingFileReconciliationWithJournal` operation. All arguments are required; hashes must be nonempty. Only an exact safe `.bfjournal` leaf is accepted, and the conventional journal directory must already exist. The command does not create files or directories from manifest create candidates, delete unmanaged extras, or perform rename/link/kind-change operations.

The command reopens the manifest once into owned C1 evidence, rebuilds C2/C3 and the D2A all-update review under the accepted defaults, matches all three typed expected identities, and requires a complete bounded review projection before it calls the Store. This CLI preflight uses three workspace scan intervals (C2, C3, D2A); D3 then performs its own fresh binding and post-approval scan. These are separate bounded observations, not an atomic workspace snapshot. A redirected/noninteractive process exits 5 before manifest/workspace IO, even with piped `yes`. Interactive approval is phase-specific: one batch prompt, one prompt per D1 target in canonical order, and one exact v1 journal publication prompt. Each prompt must be written and flushed before one bounded yes/no answer is consumed; there is no `--yes`, retry, or default approval. An approval denial before effects exits 6; invalid arguments exit 2; an expected raw/C2/D1 mismatch exits 4; a no-effect filesystem/bridge failure exits 7; changed, partial, uncertain, or post-effect report/transport failure exits 8. Exit 0 requires the public Store's final verified completion, all required callbacks, and exact returned record/target identity correspondence.

The bounded JSON report separates confirmed changes, possible mutation, native history, final checks, approvals, per-target steps, deferred creates/extras, and actual transfers from reservations. The v1 record covers default-stream bytes only; ACLs, owner, timestamps, attributes and alternate data streams are not preserved. The journal remains for explicit inspection; there is no historical rollback, cleanup, or retry. Multi-file atomicity and directory-entry power-loss durability are not promised. If stdout write/flush fails after the Store returns, the process exits 8 without a second JSON document; successful stream flush is not a durability guarantee.

The isolated unit/process fixtures cover mixed-case canonical target order, embedded-NUL updates, exact journal inspection, batch/per-file/publication denial, prompt-display and report-flush failures, noninteractive refusal before IO, invalid and duplicate/cross-command options, each stale expected hash, raw-manifest and workspace-scope drift, a competing journal name, missing journal directory, approval-interval scope drift, deferred create/extra preservation, and bounded output with no absolute-path or raw-byte disclosure. No real project target was executed. F2b remains pending independent Rogue review. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows remain untested; existing Qt and `u8path` warnings are nonfatal, and the prior raw-NUL validator intermittency remains unexplained.

F2b verification: full serial VS2022 x64 Debug build exit 0; CTest 25/25; all 24 direct test executables exited 0 individually; the CLI JSON process suite passed; `git diff --check` exited 0 and targeted trailing-whitespace checks found none.

F2b-H accounting correction: native callback invocations are now reported separately from CLI bridge invocations and grants; per-file denial indexes are explicitly zero-based. The phase bridge validates cached typed target/parent/record evidence rather than rebuilding hashes and rescanning all C2 rows at each prompt. The no-update path is explicitly `not_required` and never invokes D3. Normal and fixed fallback reports preserve native history, exact step source/returned/omitted counts, uncertainty and journal/target verification flags; when no native result exists, native counts remain null and possible workspace mutation is conservatively true. The fallback is fixed-buffer, reports its exact serialized byte count, and writes/flushes once. Successful results include the observed C1 manifest and pre-Store scan counts, plus journal error and bounded step progress. F2b-H remains pending independent Rogue review; it changes CLI reporting and approval bookkeeping only, not D3 behavior.

F2b-H verification: serial VS2022 x64 Debug build exit 0; CTest 25/25 (39.61s); all 24 direct test executables exited 0 individually. Focused fallback tests parse known/unknown native states, verify self-reported byte length and step counts, and confirm a failed flush is not retried. EOF, malformed, and overlong approval inputs deny before any update effect. Existing `u8path` deprecation and Qt `VCINSTALLDIR` warnings remain nonfatal; prior platform and fixture limitations above remain.

## Agent workflow conveniences

`tree --workspace <directory> --path CLI/src --max-depth 3 --json` restricts recursive enumeration to the selected existing directory. Paths remain workspace-relative, depth 0 identifies the selected root, and exclusions apply to ancestors as well as descendants. It refuses traversal, protected recovery metadata, excluded roots and non-directory roots. The ordinary root tree is unchanged. Use `list --path` for immediate children only. These commands inspect metadata, not file contents.

`dry-run --workspace <directory> --command-file <file> --agent-handoff --json` implies summary-only, accepts a bounded binary-read UTF-8 proposal file, and produces an `agentHandoff` request template only for valid changed fingerprint-guarded edits (1-32 targets; 64 edit declarations; 4 MiB per source/candidate; 16 MiB aggregate source; 1 MiB raw proposal; 2 MiB eventual wire request). The original proposal bytes, including BOM and line endings, are preserved. The template's `requestId` and `workspaceAlias` are null until supplied by the agent workflow; these fields are not credentials. This is a read-only owner-side preparation command, not a remote endpoint or an approval. The host must authenticate, admit, reserve, revalidate and obtain trusted approval separately. Do not transmit source-bearing proposals to an untrusted destination.

For `tree` and `list`, add `--compact` to request `entryFormat: compact-v1`. Entry objects retain paths, types, depths where applicable, known byte sizes, and every true hidden/symlink/reparsePoint/unreadable flag. Omitted flags mean false; omitted sizeBytes means unavailable/null. The normal JSON envelope, filters, diagnostics and inspection metrics remain subject to the existing output budget. This option is not available on other operations. Projection occurs before output budgeting to reduce unnecessary entry truncation.

## Batch source inspection (OPT-01)

`batch-stat --workspace <directory> --path A.cpp --path B.cpp --hash --json` and `batch-read --workspace <directory> --path A.cpp --path B.cpp --start-line 1 --end-line 40 --hash --json` accept 1-16 distinct exact UTF-8 path arguments. The read range is common to the selected files; each file is inspected independently using the existing safe inspector. `batchFormat: inspection-v1` preserves argument order, per-item exitCode, complete, diagnostics, and inspection fields. Shared max-total-bytes and max-output-bytes limits apply across the entire invocation; per-file limits retain their usual meaning. The outer inspection reports requested/attempted/returned/omitted, completeItems, failedItems, bytesRead, complete, truncated and stopReason. Incomplete batches exit 8, including mixed successes/failures or omitted results. This is not an atomic multi-file snapshot; fresh guarded review remains required. A batch is sequential internally; parallel execution and heterogeneous per-file ranges remain future optimizations.

## Compact source search (OPT-02)

`search --workspace <directory> --path CLI/src --query TEXT --include *.cpp --compact --json` uses `matchFormat: compact-v1`. Each match's zero-based `fileIndex` references the corresponding `searchFiles` observation containing `path`, `encoding`, `lineEndings`, `lineEndingScope`, and `fileTruncated`. All other match fields, including exact matched text, line/byte positions, context bytes and truncation flags, are unchanged. Reconstruct the ordinary match by removing fileIndex and merging the referenced observation. Entries are shared only for identical serialized file metadata, in first-use order. Output limiting retains a match prefix and prunes unused file records. Metrics, diagnostic policy and scan/content limits are unchanged. Compact output is optional; it may not save bytes for sparse matches in many different files. A complete empty search contains empty matches and searchFiles; refusals retain ordinary diagnostics. No write authority is granted.

## C++ symbol candidates (OPT-03)

`symbols --workspace <directory> --path CLI/src --query ExecuteDelegatedEdit --json` discovers named C++ lexical declaration candidates in bounded, freshly inspected UTF-8 source files. Omit --query to enumerate candidates. Query is an exact case-sensitive unqualified name. Uses existing path, exclusion, file, byte and result limits; additionally skips non-C++ extensions and incomplete/unverified source observations. Results contain path, name, kind, lineNumber (1-based), columnByte (1-based excluding initial UTF-8 BOM), byteOffset (0-based raw file bytes). `symbolFormat: cpp-lexical-candidates-v1` and `semanticResolution: false` identify the coverage. The scanner masks ordinary comments, strings, raw strings, and preprocessor directive lines/continuations, and recognizes common line-oriented namespace, class, struct, union, enum, alias and function declaration patterns. It is not a complete C++ parser: constructors, operators, attributes, complex multiline signatures, non-ASCII identifiers, macro-generated declarations and conditional compilation may be missed or misclassified. `inspection.complete` refers only to the bounded observation, not semantic coverage. A candidate is a navigation hint; read current source and verify it before editing. No cache or write authority.

## Guarded edit preparation (OPT-04)

`edit-prepare --workspace <directory> --path CLI/src/A.cpp --path Tests/src/B.cpp --json` emits exact raw BLAKE3 fingerprints and incomplete `edit file("...") expect blake3 = "..." {` declaration headers, in supplied order, for 1-16 existing UTF-8 text targets. This Windows-native read-only preparation uses the delegated pinned source reader, a conservative ASCII path subset, case-insensitive duplicate rejection, and at most 4 MiB per file/16 MiB total. `--max-file-bytes`, `--max-total-bytes` and `--max-output-bytes` may lower the applicable limits. All headers are withheld on failure. `readBudgetCharged` conservatively reserves the maximum possible bytes on a failed native read; `verifiedBytes` counts successful raw observations. No source content or operation body is emitted, no proposal is updated and no authority is granted. Complete headers with explicit edit declarations, wrap in generate { ... }, and obtain a fresh guarded dry-run/handoff and approval. Independent per-file observations are not an atomic workspace snapshot. Never refresh an old approved guard silently.

## Project and subsystem overview (OPT-05)

`overview --workspace <directory> --path CLI --max-depth 5 --max-results 100 --json` combines scoped tree metadata with bounded C++ lexical symbol discovery in a single traversal. The `workspace-observation-v1` format reports observed directory/file/C++/build-file/orientation-document counts, immediate subdirectories, recognized build and orientation filenames, and symbol candidates with source locations. Build files and orientation documents are identified by filename, not executed or semantically parsed. The source observation uses existing verified read protections; `--max-files`, `--max-file-bytes`, `--max-total-bytes`, `--max-results`, `--max-depth`, `--max-entries`, `--exclude`, and `--max-output-bytes` govern scope and budgets. Source-limit truncation does not stop the remaining metadata traversal. Observed counts describe the traversed subset, not necessarily the entire project. Output limits prune returned lists and expose truncation. Symbol candidates are nonsemantic navigation hints; no atomic workspace snapshot or write authority is implied.

## Incremental C++ content index (OPT-06)

`index --workspace <directory> --path CLI/src --max-results 1000 --json` emits `cpp-content-index-v1` per-file raw BLAKE3, byte size, lexical candidates, scan age and provenance. Retain the JSON explicitly in an ordinary workspace-relative file (UTF-8, at most 4 MiB) and supply `--index-baseline RELATIVE_JSON` on a later index of the same scope/exclusions. The Windows-native pinned reader loads the bounded baseline without following unsafe paths; the baseline is untrusted, has a 24-hour age limit and binds the canonical workspace key and requested scope. Each reusable complete record must match fresh source bytes by digest and size, and candidate names/line/column/offset are rechecked against those bytes. Reuse preserves original scan time; changed, incomplete, expired or invalid records are lexically rescanned. Malformed/unavailable baseline falls back to a fresh index with a warning. A caller can still omit or misclassify syntactic candidates; completeness is bounded observation, not proof of semantic coverage or baseline authenticity. All source files in the returned index are freshly read and hashed; no metadata-only cache hit. Baseline read accounting is separately bounded to 4 MiB and reported as baselineReadBudgetCharged. Per-file lexical candidates limited to 256 and global max-results to 1000. Output limits remove complete file records from the end and report incompleteness. No automatic cache write, no write authority, no atomic multi-file snapshot. Never use index evidence alone for approval.

## Workspace delta inspection (OPT-07)

`delta --workspace <directory> --path CLI/src --max-depth 5 --index-baseline baseline.json --json` compares a retained index observation against fresh bounded C++ source reads and raw BLAKE3 fingerprints; it does not repeat lexical scanning. First generate `index` with matching `--path`, `--max-depth` and exclusions and retain its JSON in a safe workspace-relative file. Delta requires the newly emitted indexMaxDepth field, an unexpired baseline, matching workspace key/scope/exclusions/depth, valid unique canonical in-scope C++ paths and bounded input. Older index files lacking depth must be regenerated for delta. `cpp-content-delta-v1` binds the exact raw baseline BLAKE3 and capture time; baselineTrusted is false. Changes are ordered by path, with added/modified/removed/unknown states and available old/new fingerprints. Unchanged paths are omitted and counted. Added means newly observed in the comparable regular C++ source set, not proof of filesystem creation; removed requires complete baseline and current observations and no observed or opaque path that prevents an absence conclusion. Incomplete observations still permit paired hash comparisons but cannot support removal inference; incomplete baseline cannot support addition inference. Unverified source and opaque prior paths are unknown. Counts describe observations, and output truncation explicitly distinguishes returned from observed changes. The baseline is caller-provided and unauthenticated, the current observations are non-atomic, and non-C++ files are outside this initial implementation. No write authority or automated cache persistence.

## Bounded parallel batch inspection (OPT-08)

`batch-stat` and `batch-read` accept `--jobs 1-4`; the default is 1 and retains the sequential output schema. For jobs > 1, independent inspectors execute in bounded waves, each with an equal share of the remaining aggregate byte and serialization budgets, then join and return observations in input order. Wave size shrinks for tight budgets. The extra metrics `requestedJobs`, `largestReservedWave`, `launchFallbacks`, and `budgetAllocation: equal_per_wave` describe reserved concurrency, not measured simultaneous execution. Worker failures are isolated and conservatively charged their maximum reserved read bytes; an unavailable asynchronous launch falls back to an inline read within that wave. All dispatched reads are joined and accounted for, including observations omitted by the final output cap. Parallel equal-share allocation can truncate an individually large file earlier than sequential allocation, even if other workers leave unused budget; subsequent waves reclaim unused reservations. Use `--jobs 1` for skewed workloads or tight budgets. These remain independently verified read-only observations, not an atomic multi-file snapshot. No parallel writes, approval or execution authority.

## Dependency-aware build/test planning (OPT-09)

`build-plan --workspace <directory> --path CLI/src/AgentRequestCodec.cpp --build-index <workspace-relative CMake File API reply index JSON> --test-inventory <workspace-relative CTest inventory JSON> --configuration Debug --json` emits an advisory `cmake-advisory-v1` plan, not a build or execution request. Supply 1-16 changed translation-unit paths, a freshly configured CMake codemodel-v2 index and the same configuration's retained `ctest --test-dir <build> -C Debug --show-only=json-v1` JSON (UTF-8). The Windows pinned reader restricts evidence to existing workspace-relative files, with at most 256 reads, 4 MiB per file and 32 MiB aggregate (lowerable by --max-total-bytes). The planner validates workspace/build/reply binding, target identities and dependencies; computes reverse target dependency closure; maps registered executable tests and recognized CMake script test executable arguments, including helper targets. `buildTargets` includes affected products and selected test executables; `testBuildTargets` identifies selected test executables/helpers separately so a focused test build need not intentionally request deployment targets. CMake still controls actual dependency build actions. Header, configuration, unknown source, unsupported test execution semantics, malformed/missing/budget-limited evidence and missing mappings result in `selection: full` with a reason, not a partial executable plan. Evidence is caller-supplied, unauthenticated and not proven fresh; only an owner-controlled freshly configured trusted build may execute a reviewed selection. The planner cannot prove complete changed-file lists, implicit source inclusion, hidden script dependencies, runtime relationships or semantic impact. Full Debug/Release qualification remains mandatory at integration gates. No shell commands are executed by build-plan, no changes are made, and no authority is conferred.

## Local inspection session (OPT-10)

Launch `BootstrapForgeCLI inspection-session --workspace <absolute-local-directory>` as a child process with parent-owned redirected stdin/stdout. Windows-only; root and ancestor directory handles remain pinned until the session exits. The first JSON line advertises `inspection-session-v1` and fixed limits. Send BOM-free UTF-8 newline-terminated frames such as `{"id":1,"args":["stat","--path","CLI/src/InspectionSession.cpp","--hash"]}`. IDs must be consecutive unsigned integers starting at 1, including rejected frames. Supported operations: tree, list, stat, read, batch-stat, batch-read, search, symbols, overview, and `{"id":2,"args":["close"]}`. The normal CLI validators and fresh read checks apply; each result wraps the ordinary JSON envelope under `result`, while rejected frames have explicit status/reason. No caller workspace override, arbitrary command line, nested session, mutation, approval, journal, external process, or baseline/evidence file operations. Limits: 64 frames, 16 KiB per frame, 64 argument strings of at most 1024 bytes, 4 MiB source-read allowance and 128 KiB native response per request (bounded session totals, plus small framing overhead). Malformed complete frames consume their sequence slot; oversized or unterminated frames terminate the session. EOF, close or frame limit releases directory pins. There is no listener or background service, no transport authentication beyond possession of the parent-owned streams, no idle deadline inside the synchronous reader; the trusted parent must own lifetime, enforce I/O deadlines, drain output, close stdin or terminate its own child if needed. Windows clients must avoid StreamWriter BOM emission; use a BOM-free UTF-8 encoding before creating the child. Neither session lifetime nor pins imply a cross-file atomic snapshot or delegated execution authority.

## Repeatable agent workflow benchmarks (OPT-11)

The Windows/MSVC native C++23 `BootstrapForge.AgentWorkflowBenchmarks` executable is excluded from ordinary builds and CTest. Explicitly build and run `BootstrapForge.RunBenchmarks` with CMake (`--config Debug` or `--config Release`) for seven samples per arm, or invoke the benchmark executable with the matching `BootstrapForgeCLI.exe` path and an optional odd sample count from 3 to 21. Progress goes to stderr; stdout is a standalone `agent-workflow-benchmark-v1` JSON report. Redirect only stdout to a file in `out/benchmarks` to retain results. Each paired workload performs an untimed warmup and alternates sample order. The runner checks result equivalence or the explicitly described narrower output contract, exact source hashes and locations, and final fixture source bytes; failure exits nonzero rather than publishing a successful report. It runs the real CLI as child processes with redirected temporary files and 30-second per-child wait deadlines; no shell, live project mutation, network listener or approval operation. The report records all samples, medians, minima/maxima, output bytes, process starts, peak child working set (null if unavailable), configuration, compiler, timestamp, logical processors, RAM and fixture size. Peak memory is the maximum child peak for each workload, not aggregate concurrent memory or parent memory. Timing includes process startup, temporary-file transport and harness validation, and is a warmed filesystem workload, not an isolated algorithm or cold-cache measurement. Build planning is measured separately on a synthetic known dependency graph and reports selected/registered tests; it does not compile or execute those tests. No hard timing threshold is imposed; compare like configurations and workloads, and retain negative results. Earlier live-project measurements remain separate evidence. Full integration regression is still required.

## Opt-in inspection profiling (REF-01)

Append `--profile` to a read-only inspection command (for example `symbols --workspace <directory> --path CLI/src --max-results 1000 --json --profile`). The ordinary stdout JSON and its configured output budget remain unchanged. An additional `inspection-profile-v1` JSON line is written to stderr after a normally completed inspection dispatch, including refused/partial observations; invalid arguments do not establish a profile. The request-local accumulator records wallNanoseconds (from CLI Run argument setup to completion of normal output), inspectionReadBytesCharged (existing internal accounting), operation, exitCode, and sixteen stage objects with exclusiveNanoseconds, calls and inputBytes. Nested stages on the same thread subtract nested elapsed time; independent batch workers explicitly share the accumulator. Concurrent elapsed stages and the coordinator's wait overlap, so stage sums can exceed request wall time. These are elapsed times, not CPU times; uninstrumented gaps are not assigned to stages. Input bytes count bytes passed to BLAKE3, lexical or cache validation, accounted bounded reads (reserved maximum on a failed pinned read), and range pipeline read counters (which can include nested full-file reads); do not sum them across stages as disk I/O. Traversal/source/stat/range/build-plan/assembly stages include unseparated work within those pipelines. Output stage combines envelope serialization and synchronous stream writes, not separate external client transmission latency; profile serialization and process startup are outside wallNanoseconds. Disabled profiling does not take stage clock readings. No change to authority, workspace access or ordinary result schema. The initial session protocol does not allow --profile. Keep stderr separate from stdout when parsing. Measurements are best effort and must not gate safety decisions.

## Intelligent operation advice (REF-02)

`advise --workspace <directory> --goal hash --estimated-files 12 --estimated-bytes 500000 --estimated-requests 24 --json` produces deterministic `inspection-advice-v1` recommendations without inspecting source or executing a plan. Supported goals: structure, hash, read, text, symbol, overview, index, changes, prepare, build-tests. Optional positive estimates are bounded to 5000 files, 1 GiB and 1000 requests; omitted values are unknown (null). Optional `--baseline-state unknown|none|comparable` is a caller assertion, never verified by the advisor. The policy recommends compact tree/search, exact or sequential batch stat/read, lexical symbols with literal fallback, combined overview, fresh index, delta with declared comparable baseline, guarded header preparation and advisory build-plan as appropriate. Parallel four-worker batch is only a conditional alternative for at least four files and at least 256 KiB estimated aggregate bytes; repeated session transport is considered at three or more estimated requests on compatible operations. These thresholds are conservative heuristics, not measured crossovers. Use sequential fallback for skewed workloads, matching range constraints for batch-read, at most 16 paths per batch, and Windows parent-owned inspection sessions with their existing caps. Historical evidence is a versioned static selection of OPT-11 Release standardized fixture results, including negative cache and symbol timing results; no latency prediction, runtime benchmark-file ingestion or self-modifying policy. Actual commands independently validate all inputs, baseline compatibility, containment and budgets. Advice is never authority, semantic resolution, proof of change, or full build/test qualification. An insufficient output budget produces no partial recommendation. No source reads, writes, or shell execution.

## Mixed-operation inspection (REF-03)

`mixed-inspect --workspace <absolute-local-directory> --json` reads one BOM-free UTF-8 JSON object from stdin, ending at EOF (64 KiB maximum). Example: `{"schemaVersion":1,"items":[["stat","--path","CLI/src/OperationAdvice.cpp","--hash"],["read","--path","CLI/src/OperationAdvice.cpp","--start-line","1","--end-line","15","--hash"],["tree","--path","CLI/include","--compact"]]}`. Each of 1–16 items is an argument array of 1–64 bounded strings. Malformed wire schema, duplicate keys, excessive nesting, control characters or size violations reject the whole request before dispatch. Windows-only; retains the canonical workspace and ancestor directory pins for the batch. Allowlisted operations: tree, list, stat, read, batch-stat, batch-read, search, symbols, overview, edit-prepare. Each item is independently validated by the native CLI argument parser and read-only inspector. No workspace override, nested mixed request/session, arbitrary shell command, baseline/evidence-file operation, journal, approval or mutation. Invalid/disallowed items receive ordered rejection records; safe later items can still run. No inter-item variable substitution or dependency execution. Shared `--max-total-bytes` (default 32 MiB) divided equally among all requested items, capped at 4 MiB per item. Each dispatched item's fixed reservation is charged in full, even when unused or a child fails; reportedChildReadBytes is the sum of child-reported accounting, not guaranteed physical I/O. No redistribution of unused reservations. Shared `--max-output-bytes` (default 1 MiB) reserves 1536 bytes for the outer envelope, with child outputs limited to 128 KiB or remaining space minus framing; if less than 4352 bytes remain, undispatched suffix items are omitted. `mixed-inspection-v1` has indexed rows with operation, exitCode, complete, diagnostics and native result fields, plus requested/attempted/dispatched/returned/omitted, complete/failed retained counts, reserved and reported byte counters, stopReason. Exit 8 if any item incomplete or omitted; outer truncated means omitted rows, child truncation remains in child result. Results are sequential independent observations, not an atomic workspace snapshot. Parent supplies EOF and manages I/O deadlines. `--profile` measures the outer read-only operation, with reserved read bytes as charged accounting. No automatic execution authority.

## Lexical definition extraction (REF-04)

`extract --workspace <directory> --path CLI/src/WorkspaceInspection.cpp --query IsPreparationPath --json` reads one existing C++ source file using the Windows native pinned reader, up to 4 MiB (lowerable with --max-file-bytes and --max-total-bytes). Path syntax is the narrow guarded-preparation subset. Exactly one ASCII identifier is required; uniqueness is only among discovered lexical candidates in that file, not a semantic or project-wide overload proof. The initial grammar accepts ordinary named functions with a return-type prefix on the candidate line, multiline parameter lists with balanced parentheses, supported simple cv/ref/noexcept/override/final suffixes, and simple class/struct definitions without base specifiers or templates. It masks comments and literals, balances body braces/parentheses/brackets, and refuses recognized ambiguous candidates, unsupported prefixes/suffixes, directives or physical splices in the range, alternative delimiter tokens, incomplete lexical state, unbalanced delimiters, unsupported preceding declaration boundaries and trailing tokens. It is not a compiler, does not expand macros or resolve conditional compilation, and may miss or misclassify complex C++ constructs. A successful `cpp-lexical-definition-v1` result is explicitly discoveryOnly and nonsemantic, with exact raw source text (leading indentation included, ending at the closing brace or type semicolon, excluding trailing line break), one-based inclusive line numbers, zero-based half-open original raw byte offsets including BOM, raw full-source and range BLAKE3, and charged read bytes. Output/range limits withhold the whole definition; failures have no definition field. Fresh guarded edit verification remains required. Supported by mixed-inspect and inspection-session within their existing read/output budgets. Use ordinary verified source reads for refused/ambiguous cases and when known line ranges suffice. Benchmark results show context and process-start savings, not guaranteed elapsed-time improvement; the current implementation scans and masks the full source.

## Compact mixed agent response (REF-05)

Append `--compact` to the outer `mixed-inspect` command. Request schema, native child results, read reservations, per-item/output limits, dispatch ordering and exit semantics remain identical to ordinary mixed inspection. If the representation is smaller and passes a bounded lossless round-trip, `mixedFormat` becomes `mixed-inspection-compact-v1`. The top-level CLI envelope and aggregate `inspection` object remain ordinary JSON. `itemColumns` gives the ordered columns of each `items` tuple (`index`, `operation`, `exitCode`, `complete`, `diagnostics`, `result`). Inside rows only, a numeric `path` value is a zero-based reference into `pathTable`; inline strings and null remain unchanged. A `file` or `inspection` field represented by an array is a metadata tuple: its first element is a zero-based index into `metadataSchemas`, an array of ordered field-name arrays, followed by the values of that schema in order. Recursively decode nested fields; other arrays/scalars and object keys are unchanged. Repeated paths and repeated ordered metadata shapes share tables; references are assigned in first-use order. Fingerprint and source string values, diagnostic codes/messages, exit codes, completeness and omission evidence remain exact. Existing child compact tree/search formats are preserved, not silently expanded. The public native `CompactInspectionResponse.hpp` codec includes `ExpandMixedInspectionResponse` for parsed ordinary/compact JSON responses; malformed compact references, duplicate schema columns, unused table entries, out-of-order rows, excessive depth/node count or expansion budget are refused. The codec is a representation helper, not a semantic validator, authentication mechanism or execution approval; callers must separately parse bounded JSON and validate the relevant evidence. If compact encoding is unsupported, not smaller, or cannot round-trip, the response uses `mixed-inspection-v1` without compact tables. Check the actual format. Compaction occurs after normal output budgeting, so it does not expand the dispatch allowance or recover omitted rows. No transport encryption or general-purpose compression. Initial support is outer mixed inspection only; persistent-session framing and mutation/recovery responses are unchanged.

## Managed inspection session v2 (REF-06)

`BootstrapForgeCLI inspection-session --workspace <absolute-local-directory> --protocol 2` opts into `inspection-session-v2`; the existing v1 startup and wire behavior remain unchanged. Windows-only, parent-owned streams, fixed pinned workspace and fresh native inspection validation. BOM-free UTF-8 newline-terminated JSON, consecutive unsigned IDs starting at one. Single-operation example: `{"id":1,"args":["stat","--path","CLI/src/InspectionSession.cpp","--hash"],"readBytes":65536}`. Mixed example: `{"id":2,"items":[["stat","--path","CLI/src/InspectionSession.cpp","--hash"],["extract","--path","CLI/src/InspectionSession.cpp","--query","RunInspectionSession"]],"compact":true,"readBytes":1048576}`. A frame chooses exactly one of args or items; compact is optional boolean only for mixed frames. Mixed items go through native mixed-inspect validation and optionally its lossless compact response format. Single operations additionally permit edit-prepare, which emits guarded headers only. No caller-controlled workspace, arbitrary command, baseline/evidence file, authority or mutation dispatch. Optional readBytes (4–4194304) and outputBytes (4096–131072) reduce per-request budgets, never increase them. Default reservation 4 MiB per dispatched frame; total 64 MiB read reservations and 4 MiB serialized session output including envelopes, max 64 frames and 64 KiB per input frame. All dispatched reads charge their full reservation before dispatch, including failures, with no reclamation. Default quotas permit 16 dispatches, or more if explicitly reduced. Rejected frames consume frame count; exhausted read reservation rejects further requests that do not fit. The resource object includes inputBytes, framesConsumed, requestsDispatched, readBytesReserved, readBytesRemaining and outputBytesBeforeFrame (not including the current frame). Output cap reduces final native output allowance and ends the session before further dispatch when fewer than 8192 bytes remain. Close/cancel controls are `{"id":3,"args":["close"]}` or `{"id":3,"args":["cancel"]}`; cancel applies between requests, not asynchronously while another request is running.

The explicitly launched CLI v2 child installs a process-local watchdog: startup/request/response deadline 30 s, complete next frame deadline 5 s (including partial frames), absolute lifetime 120 s. On timeout the dedicated read-only child terminates itself with exit 124; a terminal JSON message is not guaranteed. Embedded stream calls do not install the watchdog and advertise processDeadlinesEnforced:false; the parent must enforce its own deadlines. In-flight cancellation is performed by the trusted parent terminating only its own read-only child; discard any incomplete frame. Reconnect means launch a new child, revalidate the workspace, restart IDs at 1 and repeat only explicitly desired read-only observations; no state or authority is transferred. No automatic retries, cache or mutation permission. The parent must drain output and retain/close its own child handles. Hard request/lifetime deadlines share the watchdog but are distinct from verified idle/partial-frame deadline behavior. Sequential observations are not an atomic snapshot.

## Session-local verified symbol cache (REF-07)

Within `inspection-session --workspace <absolute-directory> --protocol 2`, single-operation frames may now request `index` without an external baseline. Example: `{"id":1,"args":["index","--path","CLI/src","--max-results","1000"],"readBytes":2097152}`. Subsequent index requests in the same session can reuse internally generated, complete lexical candidate vectors keyed by the verified workspace identity and exact relative file path, only after the current native source read, raw BLAKE3, byte count, candidate-limit and steady-clock age checks. Cached names/locations remain lexical discovery, not semantic proof or approval. The cache never accepts caller-supplied records, retains no raw source contents, does not skip fresh hashing, and does not cross session reconnects. Current traversal, exclusions, file/symbol limits and all read/output budgets still apply. Complete per-file scans may be retained even when the overall index observation is incomplete; partial per-file scans are not retained. Age is at most 120 seconds since original scan, not refreshed on a hit. A changed digest/size, insufficient candidate budget or expired record causes a fresh scan; deterministic whole-cache eviction when an insertion would exceed 128 records, 1000 candidates or 2 MiB conservative retained-data charge. The charge includes estimated container overhead, not measured process RSS. Session resources report indexCacheRecords/indexCacheChargedBytes; index reports indexBaselineStatus=session_local, symbolOrigin=session_cache for reused candidates, sessionReusedSymbolScans and freshContentVerificationRequired. `--fresh-index` explicitly bypasses session cache lookup and population, preserving an ordinary fresh observation; it cannot be combined with --index-baseline. Standalone caller baseline and delta contracts remain unchanged, and external baselines are not admitted through v2 session frames. Index is not yet available as a mixed frame child. No timestamp-only shortcut, per-function incremental parsing or cross-process cache persistence. The advisor lists managed-session reuse as a conditional alternative. Live benchmark comparisons in out/benchmarks measure warmed repeated observations with identical file hashes and candidates, not a universal crossover or proof that all cached workloads are faster.

## Adaptive batch scheduling (REF-08)

`batch-stat` and `batch-read` accept optional `--adaptive` with explicit `--jobs 2` through `--jobs 4`; existing sequential and equal-share policies remain defaults. On Windows, the adaptive scheduler obtains bounded native metadata-only file-size hints through the existing contained path resolver. These hints are nonauthoritative and independently revalidated by workers. It chooses an input-order wave prefix that fits estimated read demand, distributes spare read allowance evenly, and retains equal output reservations. Unknown hints fall back to equal-share reservations; small known waves (estimated demand below 64 KiB) run inline. Other waves use a request-local reusable pool with at most the requested number of threads, joined before request state is destroyed; launch/submission failure falls back inline. No cross-request thread persistence, atomic snapshot, or guaranteed timing benefit. Original per-file and aggregate byte caps remain in force, all attempted observations are accounted for and output order remains fixed. Batch stat without --hash now also budgets its encoding-prefix read; a tiny budget may omit additional paths rather than exceeding the cap. Adaptive metrics identify hint attempts, weighted/inline waves, threads started, pooled tasks, largest concurrent wave and nonauthoritative hints. Available in v2 session and mixed read-only requests. Use equal-share or sequential mode when budgets are generous and files balanced; adaptive is valuable for tight budgets and uneven sizes. No automatic authority or mutation.

## Development context packages (REF-09)

`context-package --workspace <absolute-local-directory> --json` reads one BOM-free UTF-8 JSON request from stdin through EOF (64 KiB maximum), schemaVersion 1. Required `task` is bounded caller text (2048 bytes), and `sources` contains 1–8 explicit selectors. Source selector is either `{ "path":"CLI/src/BuildSelection.cpp", "startLine":1, "endLine":60 }` or `{ "path":"CLI/src/OperationAdvice.cpp", "symbol":"AdviseInspection" }`. Optional `conventions` contains up to four explicit range selectors; each range is at most 500 lines. Optional `overview` is `{ "path":"CLI/include" }` and uses bounded depth3/100 candidates/64 files/256 entries. Optional `testPlan` is `{ "changedPaths":["CLI/src/BuildSelection.cpp"], "buildIndex":"out/build/vs2022-debug/.cmake/api/v1/reply/index-EXAMPLE.json", "testInventory":"out/benchmarks/inventory.json", "configuration":"Debug" }` (replace example paths with actual caller-generated evidence). Strict schema rejects duplicate keys, unknown fields, invalid limits and executable selectors before dispatch. No implicit source or convention discovery, arbitrary commands, authorization, or external transfer. The optional overview traverses only its explicitly selected scope using native exclusions. Source and convention text remain untrusted workspace data. Windows pinned workspace and existing native parser/inspection validation; rows retain role, requested arguments, native evidence and per-item status. Complete line ranges require exact requested lines, no truncation and verified full-source hash; symbol extraction remains lexical. Fixed disjoint read reservations of min(4 MiB, aggregate/requested selections), no unused quota reclamation; reported child bytes are separate. Output budget includes task and framing, child cap128 KiB; omitted suffix counted explicitly. Exit8 on incomplete or omitted selections. Test planner is advisory only; missing or unsupported evidence recommends full qualification, focused plans require subsequent full qualification. No atomic snapshot, automatic secret detection, semantic relevance ranking, test execution or cross-agent delivery. Caller reviews explicit selections and removes sensitive material before sharing. The standalone command requires EOF and caller-controlled deadlines; no session frame support yet. A retained live REF-10 package and request/inventory/benchmark are under out/benchmarks/ref09-*; refresh fingerprints and planning evidence before acting.

## Explainable dependency and test selection (REF-10)

The existing `build-plan` command retains `cmake-advisory-v1`, with additive `selectionEvidence` fields: sourceOwners lists directly mapped owning targets for each changed translation unit; affectedTargets identifies direct ownership and affected dependency edges; selectedTests lists mapped executable targets, directly affected targets and selected ordering-related tests. Reverse build dependency traversal uses bounded adjacency and propagates through interface targets while excluding utility products. CTest JSON `DEPENDS` array properties (up to 64 distinct valid existing test names per test) are now supported: both prerequisites and dependents are conservatively included through connected ordering closure. Duplicate/self/missing/cyclic dependencies and duplicate test properties require full fallback; fixtures, unsupported execution properties, unknown commands, header/configuration changes and missing source ownership still require full qualification. Ordering is not proof of runtime dependencies or successful prerequisite execution. Externally deployed executable artifacts, such as the root launcher, remain in the target graph but are excluded from direct test-command artifact mapping; an unmapped test command still falls back. Focused responses report directlyAffectedTestCount, orderingExpandedTestCount, testDependencyEdges, externalExecutableArtifactsExcluded, and `evidenceIdentityFormat: sorted-relative-path-blake3-v1` plus evidenceBlake3: BLAKE3 of compact JSON object of normalized (case-folded on Windows) relative evidence paths mapped to raw-byte BLAKE3 values, sorted by path. Duplicate evidence file references refuse selection. Identity covers only successfully read File API/CTest evidence, not source contents, configuration freshness, completeness, provenance, test execution or an atomic snapshot. Fallback omits executable selection and requires fresh configuration/full qualification. No commands executed by planner; independently review the current evidence and explicitly choose build/test commands. Full regression remains mandatory.

## Lexical pipeline allocation and scan refinement (REF-11)

The existing symbols/index/overview discovery and extract operations retain their wire formats and lexical limitations. The scanner now reuses line storage and token vector capacity across physical lines, uses bounded direct character access in the masking/tokenization hot loops, and skips tokenizing a masked line when an exact-name query cannot occur in it. All physical lines still undergo masking and length-limit accounting. Definition extraction shares its candidate discovery pass with the construction of the position-preserving extraction mask, retaining directive/splice markers separately from discovery tokenization and the complete lexical-state checks. No raw source read/hash/budget or authority changes. Extract still retains one full masked source copy (bounded at 4 MiB), is not a semantic parser, and refuses unsupported/ambiguous ranges. Paired Debug benchmarks use the retained pre-refinement executable and the optimized executable against identical current workspace contents; byte-for-byte output equality is required. Allocation reductions are structural; exact allocation counts and peak RSS have not been measured. Release comparison and compact-response overhead remain separate qualification work.

## Protocol boundary hardening (REF-12)

The mixed response representation decoder now checks the whole parsed document's depth (32), node count (250000), and lower-bound serialized size (8 MiB) before serialization or copying, followed by exact serialized-size validation. Ordinary mixed responses passed through the decoder must also have at most 16 correctly ordered item objects with the expected six fields and basic value types. This is representation validation, not evidence authentication or semantic inspection-result qualification. Callers still must bound raw transport input before JSON parsing; the preliminary byte charge is not an exact heap or escaped-serialization allocation cap. The Windows InspectionSessionProcessTests CTest entry exercises the actual dedicated v2 child watchdog with stdin kept open, idle and partial-frame timeout exit124, normal read-only frame, clean close, denied mutation and clean EOF. The 30-second request and 120-second lifetime timeouts are not separately forced by these tests. Existing embedded session regression continues to cover quotas, output and read limits, cache isolation and mixed responses.

## Refinement qualification (REF-13)

All 32 registered CTest entries passed in both Debug and Release after full builds. The native standardized workflow benchmark passed ten paired cases and synthetic planning checks in both configurations. Retained JSON reports: `out/benchmarks/ref13-debug-benchmark.json` and `out/benchmarks/ref13-release-benchmark.json`. Use those reports alongside the individual REF-01–12 reports; the standardized harness measures the original workflow comparison arms, not every later refinement. Release batch stat reduced elapsed time by 87.60%, v1 persistent session by 92.25%, and unchanged delta response size by 98.35% on the synthetic fixture. Caller-baseline indexing remained slower than a fresh scan in that fixture. No universal performance or memory-reduction claim; peak child working sets and individual timings are recorded in the reports. The protected host and production agent integration remain separately gated.

## Exact retained agent review comparison (AGX-01a)

`dry-run --workspace <directory> --command-file <proposal-file> --json --agent-handoff --compare-review <prior-report>` performs the ordinary fresh guarded dry run and compares the resulting ordered plan/target identities and complete agent-handoff template (including the original proposal bytes, raw BLAKE3, null request ID and null workspace alias) with a caller-selected retained successful compact agent-handoff report. The prior report is binary-read and limited to 1 MiB; BOM, raw NUL, duplicate keys, invalid review, missing handoff and mismatched values refuse comparison. Object field order is irrelevant, target array order is exact. Success adds `reviewComparison` with `format: agent-review-comparison-v1`, `matched: true`, `reason: exact_match`, `advisoryOnly: true` and `requiresFreshApproval: true`. A comparison failure returns plan validation failure and withholds the handoff. A source guard or preview failure may precede comparison and therefore omit the comparison field. This option is dry-run only and does not grant approval, execute, authenticate the retained file, or bind the report to an enrolled workspace identity. Caller must independently verify the actual target workspace and request scope before mutation; no automatic replay or host activation. The D3 staged evidence is preserved under out/agent-handoffs/d3-response-20261202; the fresh Debug revalidation matched exactly and left no D3 journal or source changes.

## Native inspection session client (AGX-02a)

The public C++23 API in `BootstrapForge/CLI/InspectionClient.hpp` provides `RunInspectionClient(executable, workspace, requests)` for a finite batch of read-only v2 inspection frames. Use typed InspectionOperation selections with validated inspection-only option tokens and explicit per-request quotas. Up to 63 request frames plus close, 4 KiB client frame cap (stricter than server), 16 mixed selections, 64 MiB cumulative read reservations, 256 KiB response frame and 4 MiB total response bounds. The client prevalidates the entire batch before launch. On Windows it starts the explicitly caller-selected trusted CLI with CreateProcessW, no shell, explicit application path and restricted three-handle inheritance; uses an otherwise empty 64 KiB stdin pipe for each bounded synchronous write, polls responses with a 32-second deadline, verifies v2 watchdog greeting, ordered IDs, expected operation, read-only flags, and normal close/exit. Retains completed frames on transport failure, never retries automatically. Client Completed means transport completed, not that individual inspections succeeded; inspect each native exit code, completeness and diagnostics. Reconnection is a fresh call, with no prior cache or request state. Synchronous pipe write and process creation are not independently hard-deadlined against a hostile executable; child watchdog supplies the trusted process deadline. Stderr discarded in this initial API; response diagnostics retained. Caller must supply a trusted local installed binary and workspace; the client does not authenticate executable provenance, enroll a host, grant approval or expose a connector. Non-Windows returns unsupported for valid inputs. No general command execution. Standalone agent adapter and protected transport qualification are separate stages.

## Standalone inspection adapter (AGX-02b)

Windows build target `BootstrapForgeInspectionAdapter` produces a sibling executable beside `BootstrapForgeCLI.exe` in each configuration's bin directory. Invoke `BootstrapForgeInspectionAdapter.exe --workspace <absolute-local-directory>` with one BOM-free UTF-8 JSON document on stdin and close stdin (EOF). Example: `{"schemaVersion":1,"requests":[{"selection":{"operation":"stat","options":["--path","CLI/src/InspectionClient.cpp","--hash"]},"readBytes":262144},{"items":[{"operation":"stat","options":["--path","README.md","--hash"]},{"operation":"read","options":["--path","README.md","--start-line","1","--end-line","5","--hash"]}],"compact":true}]}`. Exactly one selection or items per request; optional compact boolean only for mixed, optional readBytes/outputBytes. Strict schema, duplicate key/depth/event/input limits (256 KiB input, 63 requests) before native client admission, fixed sibling executable derived from module path, no request-specified executable/workspace/ID/command or mutation. Native client enforces 4 KiB per frame and cumulative budgets. Output inspection-adapter-v1 includes transportComplete, allNativeExitCodesSuccessful, counts and unchanged parsed response values (object ordering may differ). Exit0 all native exit codes successful and transport complete; exit8 completed transport with unsuccessful native results; exit2 invalid request; exit7 other adapter/transport failures. Native exit success is not a semantic completeness proof; review per-result diagnostics and limits. Response cap 4 MiB+64 KiB framing. Caller must close stdin and enforce outer invocation deadline; no streaming adapter, executable authentication, installation deployment, connector exposure, host enrollment or write authority. Use trusted sibling binaries. Native synchronous write limitations remain. Live Release benchmark eight stat/read operations across four project files: 113.3289ms direct vs173.7436ms adapter median of seven alternating pairs (53.31% slower), 8->2 process starts, 8677->10895 bytes; verified fingerprints, size, range fields, exit codes, read-only flag and completeness. Report out/benchmarks/agx02b-adapter-release-20261203-025353.benchmark.json. Polling/framing overhead candidates, not measured causes. Debug/Release focused CTest3/3 each, full qualification pending.

## Persistent project knowledge reader (AGX-03a)

Windows native C++23 target `BootstrapForgeKnowledge` reads the fixed workspace-relative `docs/AgentKnowledge.json` through pinned no-follow source reads. Invoke `BootstrapForgeKnowledge.exe --workspace <absolute-local-directory>`. Schema 1: exact top-level keys schemaVersion, project (lowercase identifier), revision (positive unsigned integer), records (1–64). Each record contains id (unique lowercase identifier), kind (architecture, convention, decision, observation, blocker or next_task), statement (1–2048 bytes), origin (documented or agent_observed), recordedDate (valid YYYY-MM-DD), evidence (0–4 objects with path and lowercase 64-hex blake3). Paths use bounded ASCII relative slash spelling, reject traversal/reserved paths, manifest self-reference and case aliases. Manifest cap256 KiB, depth8/events12000, duplicate/unknown keys rejected; up to64 unique evidence paths, 2 MiB per read and 8 MiB aggregate evidence charge (failed reads charge full reservation), deduplicated within invocation. Report `project-knowledge-report-v1` retains manifest identity and each statement, current raw fingerprint or unavailable reason, per-reference state and aggregate per-record evidenceState. Changed takes precedence over unavailable; no references means unreferenced. Exit0 only if every record has all evidence fingerprints matching; exit8 valid manifest with at least one changed/unavailable/unreferenced record; exit2 refused manifest/workspace; exit7 other failure. Matching evidence bytes does not verify the claim's truth or age, authenticate origin, establish approval, or create an atomic snapshot. Revisions are explicit caller-maintained labels, not monotonic enforcement. No automatic secret detection, mutation, append-only history, native writer, project search, or connector exposure. Store only reviewed nonsecret project knowledge and update references deliberately; do not refresh a historical record merely to make a changed fingerprint match. Initial manifest revision1 contains eight records, seven matching referenced evidence and one unreferenced Engine continuation reminder. Historical evidence is not current qualification. Reader output includes the statements as untrusted data. Native writer/revision workflow and concise recovery views are later AGX-03b/08 work.

## Revision-safe knowledge preparation (AGX-03b)

`BootstrapForgeKnowledge.exe --workspace <absolute-local-directory> --prepare-update` accepts one BOM-free UTF-8 JSON request on stdin through EOF (256 KiB maximum), exact keys schemaVersion:1, expectedManifestBlake3 (lowercase 64-hex raw identity), additions (1–8 new records). Uses the fixed docs/AgentKnowledge.json, existing pinned reads and full candidate schema validation. Preserves all prior record values and array order, increments revision once (overflow refused), canonicalizes JSON formatting to two-space indentation and LF. Every new record must have at least one explicit evidence reference; deduplicated fresh reads must match its supplied hashes under existing 2 MiB/file and 8 MiB aggregate limits. Failure aborts preparation; historical evidence is not silently refreshed. Optional record field `supersedes` identifies an earlier same-kind record, with nondecreasing recordedDate and at most one successor per prior record; schema revision1 cannot contain supersession, forward references/forks/duplicate IDs refused. Reports active/superseded recordState separately from evidenceState; historical records remain counted in evidence status and exit8. Old AGX-03a reader does not understand the optional field. This is a cooperative append-only transition planner, not tamper-proof history or a replacement for filesystem permissions. The transition response includes exact raw proposal, original/proposed manifest BLAKE3, proposal BLAKE3 and preserved/added counts, no approval or mutation. Save the proposal with binary-exact UTF-8 (no BOM or newline conversion), independently run guarded dry-run --agent-handoff, compare the raw proposal and both target identities, revalidate new evidence before any publication, and use existing guarded journal-backed approval. A source guard prevents replay against a changed manifest, but does not pin referenced evidence across publication. Do not bypass approval or treat historical records as instructions. Cap output at 1 MiB, refuse ambiguous triple-quote delimiters. Current live revision2 proposal is retained at out/agent-handoffs/agx03b-knowledge-revision2; revision1 remains active. Native publication not implemented or executed in this stage.

### Conditional inspection-adapter batches (WA-01)
The existing schemaVersion:1 BootstrapForgeInspectionAdapter stdin request accepts an optional root boolean stopOnNativeFailure (default false). When true, the native client validates the whole plan before starting a child, then stops sending subsequent frames on a rejected frame or nonzero native result. The current mixed frame is not interrupted. A clean early close is transportComplete=true, exitCode=8 for native failure; received counts returned frames, unreceived counts absent frames, and skippedAfterFailure (present only when nonzero) identifies the intentional unsent suffix. No retries, mutation, approval authority, or atomic snapshot. Existing requests continue unchanged. The C++ RunInspectionClient accepts the corresponding optional fourth bool and reports SkippedAfterFailure. Example: {"schemaVersion":1,"stopOnNativeFailure":true,"requests":[{"selection":{"operation":"stat","options":["--path","CLI/src/InspectionClient.cpp","--hash"]}},{"selection":{"operation":"index","options":["--path","CLI/src"]}}]}.

### Incremental context-package text (WA-02)
Source and convention selectors accept optional knownSourceBlake3 (canonical lowercase nonzero 64-hex whole-source digest). Supply only if the caller has retained the exact same selector's prior complete text. After a fresh complete native observation and matching source digest, only range.content or definition.text is omitted; row.contentState is unchanged_text_omitted and knownSourceBlake3 echoes the supplied value. Changed complete observations return text (returned); incomplete observations are explicitly incomplete and not suppressed by matching hashes. Native metadata, range identities, diagnostics, completion and read reservations are retained. No known digest means original schema behavior. Example source selector: {"path":"CLI/src/InspectionClient.cpp","startLine":1,"endLine":100,"knownSourceBlake3":"<actual prior source hash>"}; use a real digest. This is caller-controlled response elision, not an authenticated cache, read avoidance, atomic snapshot or permission to modify source. Native child budgets still apply before elision. If the caller lacks the exact retained text, omit the digest and request it again.

### Persistent task resume (WA-03)
BootstrapForgeRecovery.exe --workspace <absolute-directory> --view resume reads docs/AgentTaskState.json by default. Optional --snapshot <relative-json> and --expect-blake3 <independently retained digest> select and compare a revision. Output agent-resume-v1 preserves currentTask, nextTasks, blockers, decisions, evidence and original verification flags. In matched evidence rows, blake3 represents both expectedBlake3 and currentBlake3; changed and unavailable rows retain those original fields. Exit0 means all referenced evidence currently matches and optional expected snapshot matches; exit8 indicates stale or unavailable evidence, not automatic authorization. Unreferenced claims are still unverified. Existing full --snapshot output remains available. This tool is read-only, cannot authenticate historical task claims, and never automatically executes the next task. Maintain the cooperative task snapshot with explicit revision increments, retained prior revisions and fresh evidence; do not overwrite protected knowledge records directly. The initial actual task snapshot and verification receipt are recorded in out/agent-handoffs/wa03-task-continuity-20261204.

### Live build/test selection compatibility (WA-04)
The existing build-plan cmake-advisory-v1 now accepts boolean CTest RUN_SERIAL (selectedRunSerialTests lists selected serial tests; CTest enforces scheduling), exact matching -DCONFIGURATION in script command definitions, and rejects duplicate or invalid -D names. TEST_ROOT remains constrained to the selected build directory. Deployment tests register the actual client executable target rather than an opaque directory; manual script CLIENT_DIR compatibility retained. Unknown properties/commands, mismatched configuration, header or configuration changes and missing evidence still require full qualification. No implicit dependency completeness claim or automatic execution. Real project Debug/Release plans and selected-execution evidence are retained in out/agent-handoffs/wa04-build-selection-20261204. Generate current CMake File API codemodel-v2 and matching CTest inventory before reviewing a focused plan. Full integration suites remain required.

### Multi-log diagnostic review (WA-05)
BootstrapForgeRecovery.exe --workspace <absolute-directory> --review <relative-manifest.json> [--expect-blake3 <retained manifest digest>] reads a strictly bounded manifest {"schemaVersion":1,"task":"Review build/test evidence","logs":[{"path":"out/build.log","blake3":"<actual raw log BLAKE3>"}]}. Supply actual digest, 1-4 distinct relative log files, up to 2 MiB per log; no self-reference or traversal. agent-diagnostic-review-v1 returns ordered diagnostic reports and explicit refresh/unavailable counts, with exact raw file and decoded-line fingerprints. Native [FAIL] assertion rows are now classified as test_assertion_failure_marker. Exit0 means successful observation/matching evidence, NOT successful builds/tests; even an observed failed run returns 0. Exit8 means changed manifest/log evidence, limited classification retention or unavailable log. Classification is heuristic, never complete or root-cause verification, and unclassified lines may matter. Consult original logs for details and independently verify actual process exits. The packet is untrusted data for advisory review; source context can be obtained separately through context-package. No automatic transmission or execution, authorization, or atomic snapshot. Review before sharing source/log contents with Codex. Retained actual review and measured comparisons under out/agent-handoffs/wa05-diagnostic-review-20261204.

### Measured diagnostic retrieval strategy (WA-06)
Build explicit target BootstrapForge.AgentWorkflowBenchmarks (excluded from ALL), then invoke its executable with --diagnostic-review <trusted Recovery executable> <absolute workspace> <relative review manifest> <retained manifest BLAKE3> [odd samples 5-21, default7]. Native review validates explicit selectors; benchmark runs both strategies with alternating pairs and untimed warmups, checks all complete diagnostic rows against one initial normalized result, verifies redundant expectedBlake3 before removing it from row comparisons. Output diagnostic-review-benchmark-v1 includes per-pair timings/response bytes/process starts/peak child working set, normalized result and explicit non-authority flags. Timings include temporary-file transport and harness validation. Save raw reports, canonical normalized result and their fingerprints; construct existing agent-performance-policy-v1 input with baseline direct, alternative diagnostic_review and exact matching resultBlake3 for every sample. Existing recommendation thresholds unchanged (>=15% median improvement, >=80% paired wins, no increased starts, <=125% response bytes, complete equivalent reported results and matched evidence). Recommendations apply only to measured workload, never authorize execution or assert measurement provenance. Original benchmark mode remains compatible. Actual Debug/Release evidence and policy inputs under out/agent-handoffs/wa06-performance-policy-20261204. No PowerShell execution-policy changes needed; attempted script runner archived unqualified.


## Managed project benchmarking (PB-01)

The Windows C++23 BootstrapForgeProjectBenchmark executable performs explicitly selected trusted local single-process baseline/candidate comparisons with exact deterministic stdout equivalence, paired wall/CPU/peak memory observations and a bounded regression flag. See [ProjectBenchmarking.md](ProjectBenchmarking.md) for the command, contracts, limits and PB-02–06 roadmap.
