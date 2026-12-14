#pragma once

#include <BootstrapForge/Architecture/Parsing/SourceSpan.hpp>

#include <filesystem>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace BootstrapForge::Application::Generation
{
    enum class GenerationEntryKind
    {
        Directory,
        File,
        RemoveFile,
        EditFile
    };

    enum class GenerationEditKind
    {
        Replace,
        InsertBefore,
        InsertAfter,
        RemoveText
    };

    struct GenerationEditOperation
    {
        GenerationEditKind Kind = GenerationEditKind::Replace;
        std::string Search;
        std::string Content;
        Architecture::Parsing::SourceSpan Span;
    };

    struct GenerationPlanEntry
    {
        GenerationEntryKind Kind = GenerationEntryKind::Directory;
        std::filesystem::path RelativePath;
        std::optional<std::string> Content;
        Architecture::Parsing::SourceSpan Span;
        std::vector<GenerationEditOperation> Edits;
        std::optional<std::string> ExpectedSourceFingerprint;
    };

    class GenerationPlan final
    {
    public:

        GenerationPlan() = default;

        explicit GenerationPlan(
            std::vector<GenerationPlanEntry> entries)
            :
            m_entries(std::move(entries))
        {
        }

        [[nodiscard]]
        const std::vector<GenerationPlanEntry>& Entries() const noexcept
        {
            return m_entries;
        }

        void AddEntry(GenerationPlanEntry entry)
        {
            m_entries.emplace_back(std::move(entry));
        }

        [[nodiscard]]
        bool RemoveEntry(std::size_t index)
        {
            if (index >= m_entries.size())
            {
                return false;
            }

            m_entries.erase(m_entries.begin() +
                static_cast<std::ptrdiff_t>(index));
            return true;
        }

    private:

        std::vector<GenerationPlanEntry> m_entries;
    };
}
