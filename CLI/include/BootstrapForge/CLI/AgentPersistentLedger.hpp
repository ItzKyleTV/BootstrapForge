#pragma once

#include <BootstrapForge/CLI/AgentHostAdmission.hpp>

namespace BootstrapForge::CLI
{
    // Owner-provisioned local directory, outside all editable workspaces,
    // protected by OS permissions. Enrollment is not automatic.
    struct AgentLedgerBinding final
    {
        std::filesystem::path Root;
        std::filesystem::path RecordsDirectory;
        Infrastructure::Generation::PinnedEditDirectories Identity;
        // Mandatory for protected host deployment; legacy fixture callers
        // may retain the default. Strict records use explicit owner-only ACLs.
        bool RequirePrivateRecordAcl = false;
    };

    // Windows local fixed-volume backend. No deletion, overwrite or automatic
    // recovery of reservations. A partial claim permanently blocks reuse.
    // Callbacks capture a copy of the owner binding; no caller-selected path.
    [[nodiscard]] AgentHostLedger MakePersistentAgentLedger(AgentLedgerBinding binding);

    enum class AgentLedgerInspectionState
    {
        Unavailable, Absent, ClaimOnly, Completed, Rejected,
        NeedsInspection, InvalidRecord
    };

    struct AgentLedgerInspection final
    {
        AgentLedgerInspectionState State = AgentLedgerInspectionState::Unavailable;
        std::optional<AgentHostClaim> Claim;
        std::string DiagnosticCode;
        std::string JournalBlake3;
        bool WorkspaceChanged = false;
        bool JournalPublished = false;
        bool JournalVerified = false;
    };

    // Owner-side, point-in-time observation of one request. No repair,
    // reservation, deletion, replay, or workspace access. ClaimOnly may
    // mean an active request or an interrupted operation.
    [[nodiscard]] AgentLedgerInspection InspectPersistentAgentRequest(
        const AgentLedgerBinding& binding, std::string_view requestId);
}
