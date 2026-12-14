#pragma once
#include "WorkspaceInspection.hpp"

namespace BootstrapForge::CLI::Details
{
    // Pure, deterministic advice. Does not inspect source or execute a plan.
    [[nodiscard]] WorkspaceInspectionResult AdviseInspection(
        const WorkspaceInspectionRequest& request);
}
