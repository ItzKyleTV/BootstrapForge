#include <BootstrapForge/Application/Generation/GenerationPlanner.hpp>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace BootstrapForge::Application::Generation
{
    namespace
    {
        std::string FoldCase(std::string value)
        {
            std::transform(
                value.begin(),
                value.end(),
                value.begin(),
                [](unsigned char character)
                {
                    return static_cast<char>(std::tolower(character));
                });
            return value;
        }

        std::filesystem::path PathFromUtf8(std::string_view value)
        {
            const auto* begin = reinterpret_cast<const char8_t*>(value.data());
            return std::filesystem::path(std::u8string(begin, value.size()));
        }

        bool IsReservedWindowsName(const std::string& name)
        {
            std::string stem = name.substr(0, name.find('.'));
            stem = FoldCase(std::move(stem));

            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul")
            {
                return true;
            }

            return stem.size() == 4 &&
                (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem[3] >= '1' && stem[3] <= '9';
        }

        bool IsSafeSegment(const std::string& name)
        {
            if (name.empty() || name == "." || name == ".." ||
                name.back() == '.' || name.back() == ' ' ||
                IsReservedWindowsName(name))
            {
                return false;
            }

            for (const unsigned char character : name)
            {
                if (character < 32 || character == '<' || character == '>' ||
                    character == ':' || character == '"' || character == '/' ||
                    character == '\\' || character == '|' || character == '?' ||
                    character == '*')
                {
                    return false;
                }
            }

            const std::filesystem::path segment = PathFromUtf8(name);
            return !segment.is_absolute() &&
                !segment.has_root_name() &&
                !segment.has_root_directory() &&
                segment.filename() == segment;
        }

        // A guarded edit can name a canonical existing-file path directly
        // without emitting directory creation operations. This narrow form
        // is root-relative and deliberately not available for create/remove.
        bool IsSafeGuardedEditPath(std::string_view name)
        {
            if (name.size() > 1024 || name.find('/') == std::string_view::npos)
                return false;
            while (!name.empty())
            {
                const auto slash = name.find('/');
                const auto segment = name.substr(0, slash);
                if (segment.empty() || segment.size() > 255 || segment.front() == ' ' ||
                    !std::all_of(segment.begin(), segment.end(), [](unsigned char c) {
                        return c >= 0x20 && c <= 0x7e;
                    }) || !IsSafeSegment(std::string(segment)))
                    return false;
                const auto folded = FoldCase(std::string(segment));
                const auto stem = folded.substr(0, folded.find('.'));
                if (folded == ".git" || folded == ".bootstrapforge" ||
                    folded.ends_with(".bfjournal") || folded.starts_with(".bf-journal-") ||
                    stem == "com0" || stem == "lpt0" || stem == "conin$" || stem == "conout$")
                    return false;
                if (slash == std::string_view::npos) return true;
                name.remove_prefix(slash + 1);
            }
            return false;
        }

        std::vector<GenerationEditOperation> BuildEditOperations(
            const Architecture::AST::EditFileNode& editFile)
        {
            std::vector<GenerationEditOperation> operations;
            operations.reserve(editFile.Edits().size());
            for (const auto& declaration : editFile.Edits())
            {
                GenerationEditKind kind = GenerationEditKind::Replace;
                switch (declaration.Kind)
                {
                case Architecture::AST::EditOperationKind::Replace:
                    kind = GenerationEditKind::Replace;
                    break;
                case Architecture::AST::EditOperationKind::InsertBefore:
                    kind = GenerationEditKind::InsertBefore;
                    break;
                case Architecture::AST::EditOperationKind::InsertAfter:
                    kind = GenerationEditKind::InsertAfter;
                    break;
                case Architecture::AST::EditOperationKind::RemoveText:
                    kind = GenerationEditKind::RemoveText;
                    break;
                }
                operations.push_back({
                    kind, declaration.Search, declaration.Content, declaration.Span});
            }
            return operations;
        }

        bool IsPathTraversalName(const std::string& name)
        {
            if (name == "." || name == "..")
            {
                return true;
            }
            if (name.find('/') != std::string::npos ||
                name.find('\\') != std::string::npos)
            {
                return true;
            }
            const std::filesystem::path path = PathFromUtf8(name);
            return path.is_absolute() || path.has_root_name() ||
                path.has_root_directory();
        }

        bool AddFileEntry(
            const std::string& name,
            std::optional<std::string> content,
            const Architecture::Parsing::SourceSpan& span,
            GenerationEntryKind kind,
            const std::filesystem::path& parent,
            std::vector<GenerationPlanEntry>& entries,
            std::map<std::string, GenerationEntryKind>& destinations,
            Architecture::Diagnostics::DiagnosticEngine& diagnostics,
            std::vector<GenerationEditOperation> edits = {},
            std::optional<std::string> expectedSourceFingerprint = std::nullopt)
        {
            const bool guardedRootPath = kind == GenerationEntryKind::EditFile &&
                parent.empty() && expectedSourceFingerprint.has_value() &&
                IsSafeGuardedEditPath(name);
            if (!IsSafeSegment(name) && !guardedRootPath)
            {
                diagnostics.Error(
                    span,
                    kind == GenerationEntryKind::RemoveFile
                        ? "Invalid or unsafe file removal name: '" + name + "'."
                        : "Invalid or unsafe generated file name: '" + name + "'.",
                    IsPathTraversalName(name)
                        ? "PATH_TRAVERSAL"
                        : "INVALID_FILENAME");
                return false;
            }

            const std::filesystem::path filePath =
                parent / PathFromUtf8(name);
            const std::string key = FoldCase(filePath.generic_string());
            const auto existing = destinations.find(key);
            if (existing != destinations.end())
            {
                diagnostics.Error(
                    span,
                    "Duplicate case-insensitive generation destination: '" +
                        filePath.generic_string() + "'.",
                    existing->second == GenerationEntryKind::EditFile ||
                        kind == GenerationEntryKind::EditFile
                        ? "CONFLICTING_DESTINATION_OPERATIONS"
                        : (existing->second == GenerationEntryKind::Directory ||
                            kind == GenerationEntryKind::Directory
                            ? "FILE_DIRECTORY_CONFLICT"
                            : "DUPLICATE_DESTINATION"),
                    filePath.generic_string());
                return false;
            }
            destinations.emplace(key, kind);

            entries.push_back(GenerationPlanEntry{
                kind,
                filePath,
                std::move(content),
                span,
                std::move(edits),
                std::move(expectedSourceFingerprint)});
            return true;
        }

        bool AddContainer(
            const Architecture::AST::GenerationContainerNode& container,
            const std::filesystem::path& parent,
            std::vector<GenerationPlanEntry>& entries,
            std::map<std::string, GenerationEntryKind>& destinations,
            Architecture::Diagnostics::DiagnosticEngine& diagnostics)
        {
            const std::string& name = container.Name();
            if (!IsSafeSegment(name))
            {
                diagnostics.Error(
                    container.Span(),
                    "Invalid or unsafe generation container name: '" + name + "'.",
                    IsPathTraversalName(name)
                        ? "PATH_TRAVERSAL"
                        : "INVALID_FILENAME");
                return false;
            }

            const std::filesystem::path relative = parent / PathFromUtf8(name);
            std::string key = relative.generic_string();
            std::transform(key.begin(), key.end(), key.begin(),
                [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
            const auto found = destinations.find(key);
            if (found != destinations.end())
            {
                diagnostics.Error(
                    container.Span(),
                    "Duplicate case-insensitive generation destination: '" +
                        relative.generic_string() + "'.",
                    found->second == GenerationEntryKind::Directory
                        ? "DUPLICATE_DESTINATION"
                        : "FILE_DIRECTORY_CONFLICT",
                    relative.generic_string());
                return false;
            }
            destinations.emplace(key, GenerationEntryKind::Directory);

            entries.push_back(GenerationPlanEntry{
                GenerationEntryKind::Directory,
                relative,
                std::nullopt,
                container.Span()});

            for (const auto& child : container.Children())
            {
                if (const auto* nested =
                    dynamic_cast<const Architecture::AST::GenerationContainerNode*>(child.get()))
                {
                    if (!AddContainer(
                        *nested, relative, entries, destinations, diagnostics))
                    {
                        return false;
                    }
                    continue;
                }

                const auto* file =
                    dynamic_cast<const Architecture::AST::FileNode*>(child.get());
                const auto* removeFile =
                    dynamic_cast<const Architecture::AST::RemoveFileNode*>(child.get());
                const auto* editFile =
                    dynamic_cast<const Architecture::AST::EditFileNode*>(child.get());
                if (file == nullptr && removeFile == nullptr && editFile == nullptr)
                {
                    diagnostics.Error(
                        child->Span(),
                        "Unsupported node in generation command.",
                        "UNSUPPORTED_OPERATION");
                    return false;
                }

                const bool removing = removeFile != nullptr;
                const bool editing = editFile != nullptr;
                const std::string& fileName = removing
                    ? removeFile->Name()
                    : (editing ? editFile->Name() : file->Name());
                const auto& span = removing
                    ? removeFile->Span()
                    : (editing ? editFile->Span() : file->Span());
                const auto content = removing || editing
                    ? std::optional<std::string>{}
                    : std::optional<std::string>{
                        file->Content().value_or(std::string{})};

                if (!AddFileEntry(
                    fileName,
                    content,
                    span,
                    removing
                        ? GenerationEntryKind::RemoveFile
                        : (editing
                            ? GenerationEntryKind::EditFile
                            : GenerationEntryKind::File),
                    relative,
                    entries,
                    destinations,
                    diagnostics,
                    editing ? BuildEditOperations(*editFile)
                        : std::vector<GenerationEditOperation>{},
                    editing ? editFile->ExpectedSourceFingerprint()
                        : std::optional<std::string>{}))
                {
                    return false;
                }
            }

            return true;
        }
    }

    std::optional<GenerationPlan> GenerationPlanner::Build(
        const Architecture::AST::GenerateNode& command,
        Architecture::Diagnostics::DiagnosticEngine& diagnostics) const
    {
        std::vector<GenerationPlanEntry> entries;
        std::map<std::string, GenerationEntryKind> destinations;

        for (const auto& child : command.Children())
        {
            if (const auto* file =
                dynamic_cast<const Architecture::AST::FileNode*>(child.get()))
            {
                if (!AddFileEntry(
                    file->Name(),
                    file->Content().value_or(std::string{}),
                    file->Span(),
                    GenerationEntryKind::File,
                    {},
                    entries,
                    destinations,
                    diagnostics))
                {
                    return std::nullopt;
                }
                continue;
            }

            if (const auto* removeFile =
                dynamic_cast<const Architecture::AST::RemoveFileNode*>(child.get()))
            {
                if (!AddFileEntry(
                    removeFile->Name(),
                    std::nullopt,
                    removeFile->Span(),
                    GenerationEntryKind::RemoveFile,
                    {},
                    entries,
                    destinations,
                    diagnostics))
                {
                    return std::nullopt;
                }
                continue;
            }

            if (const auto* editFile =
                dynamic_cast<const Architecture::AST::EditFileNode*>(child.get()))
            {
                if (!AddFileEntry(
                    editFile->Name(), std::nullopt, editFile->Span(),
                    GenerationEntryKind::EditFile, {}, entries, destinations,
                    diagnostics, BuildEditOperations(*editFile),
                    editFile->ExpectedSourceFingerprint()))
                {
                    return std::nullopt;
                }
                continue;
            }

            const auto* branch =
                dynamic_cast<const Architecture::AST::BranchNode*>(child.get());
            const auto* folder =
                dynamic_cast<const Architecture::AST::FolderNode*>(child.get());
            const auto* container = branch != nullptr
                ? static_cast<const Architecture::AST::GenerationContainerNode*>(branch)
                : static_cast<const Architecture::AST::GenerationContainerNode*>(folder);
            if (container == nullptr)
            {
                diagnostics.Error(
                    child->Span(),
                    "Only branch, folder, or file declarations are allowed at the root of generate.",
                    "INVALID_DECLARATION_NESTING");
                return std::nullopt;
            }

            if (!AddContainer(
                *container, {}, entries, destinations, diagnostics))
            {
                return std::nullopt;
            }
        }

        for (const auto& entry : entries)
        {
            const std::string key = FoldCase(
                entry.RelativePath.generic_string());
            for (std::size_t separator = key.find('/');
                separator != std::string::npos;
                separator = key.find('/', separator + 1))
            {
                const auto parent = destinations.find(key.substr(0, separator));
                if (parent != destinations.end() &&
                    parent->second != GenerationEntryKind::Directory)
                {
                    diagnostics.Error(entry.Span,
                        "A planned file destination blocks parent path '" +
                            key.substr(0, separator) + "'.",
                        "FILE_DIRECTORY_CONFLICT");
                    return std::nullopt;
                }
            }

            if (entry.Kind == GenerationEntryKind::Directory)
            {
                continue;
            }

            const std::string childPrefix = key + "/";
            const auto child = destinations.lower_bound(childPrefix);
            if (child != destinations.end() &&
                child->first.starts_with(childPrefix))
            {
                diagnostics.Error(entry.Span,
                    "A planned file destination cannot contain another planned path: '" +
                        key + "'.",
                    "FILE_DIRECTORY_CONFLICT");
                return std::nullopt;
            }
        }

        std::sort(
            entries.begin(),
            entries.end(),
            [](const GenerationPlanEntry& left, const GenerationPlanEntry& right)
            {
                const auto leftDepth =
                    std::distance(left.RelativePath.begin(), left.RelativePath.end());
                const auto rightDepth =
                    std::distance(right.RelativePath.begin(), right.RelativePath.end());
                if (leftDepth != rightDepth)
                {
                    return leftDepth < rightDepth;
                }

                std::string leftKey = left.RelativePath.generic_string();
                std::string rightKey = right.RelativePath.generic_string();
                std::transform(leftKey.begin(), leftKey.end(), leftKey.begin(),
                    [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
                std::transform(rightKey.begin(), rightKey.end(), rightKey.begin(),
                    [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
                if (leftKey != rightKey)
                {
                    return leftKey < rightKey;
                }

                return left.Kind < right.Kind;
            });

        return GenerationPlan(std::move(entries));
    }
}
