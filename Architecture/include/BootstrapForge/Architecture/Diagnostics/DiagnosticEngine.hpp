#pragma once

#include <BootstrapForge/Architecture/Diagnostics/Diagnostic.hpp>
#include <BootstrapForge/Architecture/Diagnostics/DiagnosticBag.hpp>

#include <BootstrapForge/Architecture/Parsing/SourceSpan.hpp>

#include <optional>
#include <string>
#include <utility>

namespace BootstrapForge::Architecture::Diagnostics
{
    class DiagnosticEngine final
    {
    public:

        DiagnosticEngine() = default;

        void Note(
            Parsing::SourceSpan span,
            std::string message,
            std::string code = "UNSPECIFIED");

        void Warning(
            Parsing::SourceSpan span,
            std::string message,
            std::string code = "UNSPECIFIED");

        void Error(
            Parsing::SourceSpan span,
            std::string message,
            std::string code = "UNSPECIFIED",
            std::optional<std::string> path = std::nullopt);

        void Fatal(
            Parsing::SourceSpan span,
            std::string message,
            std::string code = "UNSPECIFIED");

        [[nodiscard]]
        const DiagnosticBag& Diagnostics() const noexcept;

        [[nodiscard]]
        DiagnosticBag& Diagnostics() noexcept;

        [[nodiscard]]
        bool HasErrors() const noexcept;

        [[nodiscard]]
        bool HasFatalErrors() const noexcept;

        void Clear() noexcept;

    private:

        void Report(
            DiagnosticSeverity severity,
            Parsing::SourceSpan span,
            std::string message,
            std::string code,
            std::optional<std::string> path = std::nullopt);

        DiagnosticBag m_diagnostics;
    };

} // namespace BootstrapForge::Architecture::Diagnostics
