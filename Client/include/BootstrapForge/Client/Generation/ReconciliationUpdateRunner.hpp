#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Client::Generation
{
    struct ReconciliationUpdateExecutionReport final
    {
        int ExitCode = 70;
        std::string Json;
        std::string Diagnostics;
    };

    class ReconciliationUpdateRunner final
    {
    public:
        using ApprovalHandler = std::function<bool(std::string_view)>;

        // Runs the strict CLI update preflight and Store operation in-process.
        // Each synchronous approval request is delegated to the supplied
        // frontend callback. The callback must deny if it cannot present the
        // complete bounded prompt.
        [[nodiscard]]
        static ReconciliationUpdateExecutionReport Run(
            const std::vector<std::string>& arguments,
            const ApprovalHandler& approve);
    };
}
