#include <BootstrapForge/Client/Generation/ReconciliationUpdateRunner.hpp>

#include <BootstrapForge/CLI/CliApplication.hpp>

#include <algorithm>
#include <ios>
#include <limits>
#include <sstream>
#include <streambuf>
#include <utility>

namespace
{
    constexpr std::size_t MaximumApprovalPromptBytes = 1024u * 1024u;

    class ApprovalPromptStreamBuffer final : public std::streambuf
    {
    public:
        [[nodiscard]]
        std::string TakePendingPrompt(
            bool& overflowed)
        {
            std::string prompt = std::move(m_pending);
            m_pending.clear();
            overflowed = m_overflow;
            m_overflow = false;
            return prompt;
        }

    protected:
        std::streamsize xsputn(
            const char* data,
            std::streamsize count) override
        {
            if (data == nullptr || count <= 0)
            {
                return 0;
            }

            const auto requested = static_cast<std::size_t>(count);
            const std::size_t available = MaximumApprovalPromptBytes -
                std::min(MaximumApprovalPromptBytes, m_pending.size());
            const std::size_t accepted = std::min(requested, available);
            m_pending.append(data, accepted);
            if (accepted != requested)
            {
                m_overflow = true;
            }
            return static_cast<std::streamsize>(accepted);
        }

        int_type overflow(
            int_type value = traits_type::eof()) override
        {
            if (traits_type::eq_int_type(value, traits_type::eof()))
            {
                return traits_type::not_eof(value);
            }
            if (m_pending.size() >= MaximumApprovalPromptBytes)
            {
                m_overflow = true;
                return traits_type::eof();
            }
            m_pending.push_back(traits_type::to_char_type(value));
            return value;
        }

        int sync() override
        {
            return m_overflow ? -1 : 0;
        }

    private:
        std::string m_pending;
        bool m_overflow = false;
    };

    class ApprovalInputStreamBuffer final : public std::streambuf
    {
    public:
        ApprovalInputStreamBuffer(
            ApprovalPromptStreamBuffer& promptBuffer,
            const BootstrapForge::Client::Generation::ReconciliationUpdateRunner::ApprovalHandler& approve)
            : m_promptBuffer(promptBuffer),
              m_approve(approve)
        {
            setg(m_answer, m_answer, m_answer);
        }

    protected:
        int_type underflow() override
        {
            if (gptr() != nullptr && gptr() < egptr())
            {
                return traits_type::to_int_type(*gptr());
            }

            bool promptOverflowed = false;
            const std::string prompt = m_promptBuffer.TakePendingPrompt(
                promptOverflowed);
            bool approved = false;
            if (!promptOverflowed && m_approve && !prompt.empty())
            {
                try
                {
                    approved = m_approve(prompt);
                }
                catch (...)
                {
                    approved = false;
                }
            }

            m_answer[0] = approved ? 'y' : 'n';
            m_answer[1] = '\n';
            setg(m_answer, m_answer, m_answer + 2);
            return traits_type::to_int_type(*gptr());
        }

    private:
        ApprovalPromptStreamBuffer& m_promptBuffer;
        const BootstrapForge::Client::Generation::ReconciliationUpdateRunner::ApprovalHandler& m_approve;
        char m_answer[2]{};
    };
}

namespace BootstrapForge::Client::Generation
{
    ReconciliationUpdateExecutionReport ReconciliationUpdateRunner::Run(
        const std::vector<std::string>& arguments,
        const ApprovalHandler& approve)
    {
        ReconciliationUpdateExecutionReport report;
        ApprovalPromptStreamBuffer promptBuffer;
        ApprovalInputStreamBuffer inputBuffer(promptBuffer, approve);
        std::istream input(&inputBuffer);
        std::ostream error(&promptBuffer);
        std::ostringstream output;

        try
        {
            // This is interactive because the frontend presents each bounded
            // CLI approval prompt to the user and supplies only that answer.
            const auto result = BootstrapForge::CLI::CliApplication{}.Run(
                arguments, input, output, error, true);
            report.ExitCode = static_cast<int>(result.Code);
            report.Json = std::move(output).str();
        }
        catch (...)
        {
            report.ExitCode = static_cast<int>(
                BootstrapForge::CLI::CliExitCode::InternalFailure);
            report.Json = std::move(output).str();
        }

        bool diagnosticsOverflowed = false;
        report.Diagnostics = promptBuffer.TakePendingPrompt(diagnosticsOverflowed);
        if (diagnosticsOverflowed)
        {
            report.Diagnostics +=
                "\n[CLI diagnostics exceeded the 1 MiB display limit.]";
        }

        return report;
    }
}
