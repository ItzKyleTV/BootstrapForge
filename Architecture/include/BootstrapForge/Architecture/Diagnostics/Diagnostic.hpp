#pragma once

#include <BootstrapForge/Architecture/Diagnostics/DiagnosticSeverity.hpp>
#include <BootstrapForge/Architecture/Parsing/SourceSpan.hpp>

#include <optional>
#include <optional>
#include <optional>
#include <string>
#include <utility>

namespace BootstrapForge::Architecture::Diagnostics
{
    class Diagnostic final
    {
    public:

        Diagnostic() = default;

        Diagnostic(
            DiagnosticSeverity severity,
            std::string message,
            Parsing::SourceSpan span,
            std::string code = "UNSPECIFIED",
            std::optional<std::string> path = std::nullopt)
            :
            m_severity(severity),
            m_message(std::move(message)),
            m_span(span),
            m_code(std::move(code)),
            m_path(std::move(path))
        {
        }

        [[nodiscard]]
        DiagnosticSeverity Severity() const noexcept
        {
            return m_severity;
        }

        [[nodiscard]]
        const std::string& Message() const noexcept
        {
            return m_message;
        }

        [[nodiscard]]
        const Parsing::SourceSpan& Span() const noexcept
        {
            return m_span;
        }

        [[nodiscard]]
        const std::string& Code() const noexcept
        {
            return m_code;
        }

        [[nodiscard]]
        const std::optional<std::string>& Path() const noexcept
        {
            return m_path;
        }

        [[nodiscard]]
        bool IsNote() const noexcept
        {
            return m_severity ==
                DiagnosticSeverity::Note;
        }

        [[nodiscard]]
        bool IsWarning() const noexcept
        {
            return m_severity ==
                DiagnosticSeverity::Warning;
        }

        [[nodiscard]]
        bool IsError() const noexcept
        {
            return m_severity ==
                DiagnosticSeverity::Error;
        }

        [[nodiscard]]
        bool IsFatal() const noexcept
        {
            return m_severity ==
                DiagnosticSeverity::Fatal;
        }

    private:

        DiagnosticSeverity m_severity =
            DiagnosticSeverity::Note;

        std::string m_message;

        Parsing::SourceSpan m_span;

        std::string m_code = "UNSPECIFIED";

        std::optional<std::string> m_path;
    };

} // namespace BootstrapForge::Architecture::Diagnostics
