#pragma once

#include "WorkspaceInspection.hpp"

namespace BootstrapForge::CLI::Details
{
    // Advisory only: never executes or authorizes a build or test.
    [[nodiscard]] WorkspaceInspectionResult PlanIncrementalBuild(
        const WorkspaceInspectionRequest& request,
        const std::filesystem::path& canonicalWorkspace);
}
