#pragma once

#include <cstddef>
#include <iosfwd>
#include <functional>
#include <string>
#include <vector>

namespace BootstrapForge::CLI
{
    enum class CliExitCode : int
    {
        Success = 0,
        InvalidArguments = 2,
        CommandParsingFailure = 3,
        PlanValidationFailure = 4,
        ApprovalRequired = 5,
        ApprovalDenied = 6,
        FilesystemFailure = 7,
        PartialExecution = 8,
        InternalFailure = 70
    };

    struct CliResult final
    {
        CliExitCode Code = CliExitCode::Success;
        std::size_t PlannedOperations = 0;
        std::size_t CompletedOperations = 0;
        std::size_t SkippedOperations = 0;
        std::size_t FailedOperations = 0;
        std::string Message;

        [[nodiscard]]
        bool Succeeded() const noexcept
        {
            return Code == CliExitCode::Success;
        }
    };

    class CliApplication final
    {
    public:
        [[nodiscard]]
        CliResult Run(
            const std::vector<std::string>& arguments,
            std::istream& input,
            std::ostream& output,
            std::ostream& error,
            bool interactiveInput) const;

        // Additional restrictive evidence gate for an already interactive,
        // journal-backed apply. Does not supply or replace approval.
        [[nodiscard]] CliResult RunWithJournalGuard(
            const std::vector<std::string>& arguments,
            std::istream& input,std::ostream& output,std::ostream& error,
            bool interactiveInput,const std::function<bool()>& journalGuard) const;
    };
}
