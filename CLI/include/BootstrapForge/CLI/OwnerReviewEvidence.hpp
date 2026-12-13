#pragma once

#include <BootstrapForge/CLI/DelegatedEditExecution.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace BootstrapForge::CLI
{
    // In-process trusted owner presentation only. Never send this material
    // to the requesting peer, and never treat it as a grant or approval.
    // Refuse rather than truncate. Escaping is reversible and ASCII-only,
    // including line breaks, control characters, Unicode and backslashes.
    inline constexpr std::size_t MaximumOwnerReviewContentBytes = 4u * 1024u * 1024u;
    inline constexpr std::size_t MaximumOwnerReviewPathBytes = 4096u;

    namespace OwnerReviewDetail
    {
        inline std::string Bytes(const std::filesystem::path& path)
        {
            const auto value = path.generic_u8string();
            return {reinterpret_cast<const char*>(value.data()), value.size()};
        }
        inline bool DigestSyntax(std::string_view value)
        {
            return value.size() == 64 && value.find_first_not_of('0') != value.npos &&
                value.find_first_not_of("0123456789abcdef") == value.npos;
        }
        inline std::string Digest(std::string_view bytes)
        {
            return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        }
        inline std::string Escape(std::string_view bytes)
        {
            constexpr char hex[] = "0123456789abcdef";
            std::string result;
            for (unsigned char c : bytes)
            {
                if (c >= 32 && c <= 126 && c != '\\')
                    result.push_back(static_cast<char>(c));
                else
                {
                    result += "\\x";
                    result.push_back(hex[c >> 4]);
                    result.push_back(hex[c & 15]);
                }
            }
            return result;
        }
    }

    // The caller supplies borrowed live native evidence. Matching is an
    // observation only: this does not authenticate the caller, prove a
    // review occurred, lock future bytes, or replace native authorization.
    [[nodiscard]] inline std::optional<std::string> BuildOwnerReviewEvidence(
        const std::filesystem::path& workspace,
        const std::filesystem::path& journalDirectory,
        const DelegatedEditScope& scope,
        const Infrastructure::Generation::PinnedEditBatchEvidence& evidence)
    {
        using namespace OwnerReviewDetail;
        using Json = nlohmann::ordered_json;
        try
        {
            if (!workspace.is_absolute() || !journalDirectory.is_absolute() ||
                !DigestSyntax(scope.WorkspaceIdentityBlake3) ||
                !DigestSyntax(scope.JournalDirectoryIdentityBlake3) ||
                !DigestSyntax(scope.ProposalBlake3) || !DigestSyntax(scope.Review.PlanBlake3) ||
                scope.WorkspaceIdentityBlake3 != evidence.WorkspaceIdentityBlake3 ||
                scope.JournalDirectoryIdentityBlake3 != evidence.JournalDirectoryIdentityBlake3 ||
                scope.JournalFileName != evidence.JournalFileName ||
                scope.JournalFileName.empty() || scope.JournalFileName.size() > 255 ||
                evidence.OrderedTargets.empty() ||
                evidence.OrderedTargets.size() > MaximumDelegatedReviewTargets ||
                evidence.OrderedTargets.size() != scope.Review.OrderedTargets.size())
                return {};
            const auto root = Bytes(workspace);
            const auto journal = Bytes(journalDirectory);
            if (root.empty() || journal.empty() || root.size() > MaximumOwnerReviewPathBytes ||
                journal.size() > MaximumOwnerReviewPathBytes)
                return {};

            // Check the whole budget before copying or hashing content.
            std::size_t remaining = MaximumOwnerReviewContentBytes;
            for (const auto& target : evidence.OrderedTargets)
            {
                if (target.OriginalContent.size() > remaining) return {};
                remaining -= target.OriginalContent.size();
                if (target.ProposedContent.size() > remaining) return {};
                remaining -= target.ProposedContent.size();
            }
            Json targets = Json::array();
            for (std::size_t i = 0; i < evidence.OrderedTargets.size(); ++i)
            {
                const auto& observed = evidence.OrderedTargets[i];
                const auto& expected = scope.Review.OrderedTargets[i];
                const auto path = Bytes(observed.RelativePath);
                if (path.empty() || path.size() > MaximumOwnerReviewPathBytes ||
                    observed.RelativePath.is_absolute() || path != expected.Path ||
                    !DigestSyntax(expected.OriginalBlake3) ||
                    !DigestSyntax(expected.ProposedBlake3) ||
                    expected.OriginalBlake3 == expected.ProposedBlake3 ||
                    observed.OriginalBlake3 != expected.OriginalBlake3 ||
                    observed.ProposedBlake3 != expected.ProposedBlake3 ||
                    Digest(observed.OriginalContent) != expected.OriginalBlake3 ||
                    Digest(observed.ProposedContent) != expected.ProposedBlake3)
                    return {};
                targets.push_back({{"pathEscaped", Escape(path)},
                    {"originalBlake3", expected.OriginalBlake3},
                    {"proposedBlake3", expected.ProposedBlake3},
                    {"originalBytes", observed.OriginalContent.size()},
                    {"proposedBytes", observed.ProposedContent.size()},
                    {"originalEscaped", Escape(observed.OriginalContent)},
                    {"proposedEscaped", Escape(observed.ProposedContent)}});
            }
            const Json result{{"format", "owner-review-evidence-v1"},
                {"encoding", "ascii-backslash-x-two-lowercase-hex"},
                {"workspaceEscaped", Escape(root)},
                {"journalDirectoryEscaped", Escape(journal)},
                {"journalFileEscaped", Escape(scope.JournalFileName)},
                {"workspaceIdentityBlake3", scope.WorkspaceIdentityBlake3},
                {"journalDirectoryIdentityBlake3", scope.JournalDirectoryIdentityBlake3},
                {"proposalBlake3", scope.ProposalBlake3},
                {"planBlake3", scope.Review.PlanBlake3},
                {"contentBytes", MaximumOwnerReviewContentBytes - remaining},
                {"targets", std::move(targets)},
                {"approvalAuthority", false}, {"reviewPerformed", false}};
            return result.dump();
        }
        catch (...) { return {}; }
    }
}
