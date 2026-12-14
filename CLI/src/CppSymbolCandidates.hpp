#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::CLI::Details
{
    struct CppSymbolCandidate final
    {
        std::string Name;
        std::string Kind;
        std::size_t Line = 0;
        std::size_t ByteOffset = 0;
        std::size_t ColumnByte = 0;
    };

    struct CppSymbolScan final
    {
        std::vector<CppSymbolCandidate> Candidates;
        bool Limited = false;
    };

    struct CppDefinitionRange final
    {
        std::size_t Begin = 0, End = 0; // half-open offsets, excluding BOM
        std::size_t StartLine = 0, EndLine = 0;
        std::string Kind;
        std::string Reason;
    };

    // Exact lexical definition candidate, not semantic parsing. A nonempty
    // Reason means no range may be used.
    [[nodiscard]] CppDefinitionRange FindCppDefinition(
        std::string_view source, std::string_view exactName);

    // Bounded lexical discovery, not C++ parsing or semantic resolution.
    [[nodiscard]] CppSymbolScan DiscoverCppSymbols(std::string_view source,
        std::size_t maximumResults, std::string_view exactName);
}

namespace BootstrapForge::CLI::Details
{
    // Physical-line include candidates, not preprocessor or compiler evidence.
    struct CppIncludeCandidate final
    {
        std::string Header;
        std::size_t Line = 0;
        bool Quoted = false;
    };

    struct CppIncludeScan final
    {
        std::vector<CppIncludeCandidate> Candidates;
        std::size_t Omitted = 0;
        std::size_t Unsupported = 0;
        bool IncompleteLexicalState = false;
    };

    [[nodiscard]] CppIncludeScan DiscoverCppIncludes(
        std::string_view source, std::size_t maximumResults);
}
