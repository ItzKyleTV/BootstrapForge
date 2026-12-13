#pragma once

#include <BootstrapForge/CLI/CliApplication.hpp>
#include <filesystem>

namespace BootstrapForge::CLI::Details
{
    // Parent-owned streams only. No network endpoint or mutation authority.
    [[nodiscard]] CliResult RunInspectionSession(
        const std::filesystem::path& workspace,
        std::istream& input, std::ostream& output);
    [[nodiscard]] CliResult RunInspectionSessionV2(
        const std::filesystem::path& workspace,
        std::istream& input, std::ostream& output);
}
