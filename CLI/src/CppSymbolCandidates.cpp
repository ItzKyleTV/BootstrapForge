#include "CppSymbolCandidates.hpp"

#include <algorithm>
#include <cstddef>
#include <initializer_list>

namespace BootstrapForge::CLI::Details
{
    namespace
    {
        bool Start(char c) { return (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') || c == '_'; }
        bool Ident(char c) { return Start(c) || (c >= '0' && c <= '9'); }
        bool Space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f'; }

        struct Token { std::string_view Text; std::size_t Offset; };
        bool IsName(const Token& t) { return !t.Text.empty() && Start(t.Text.front()); }
        bool OneOf(std::string_view value, std::initializer_list<std::string_view> names)
        {
            return std::find(names.begin(), names.end(), value) != names.end();
        }

        // Mask comments and literals, preserving byte positions. Preprocessor
        // directives and their continuations, and continued line comments, are skipped.
        struct Masker
        {
            bool Block = false, Continued = false, Malformed = false;
            char Quote = 0;
            std::string RawEnd;
            void Mask(std::string& line)
            {
                // One stable mutable buffer per line. The hot loop need
                // not construct substrings or perform checked iterator
                // operations for every ordinary source character.
                auto* const data = line.data();
                const auto size = line.size();
                const auto blank = [&](std::size_t i, std::size_t n) {
                    std::fill_n(data + i, n, ' ');
                };
                const bool splice = size != 0 && data[size-1] == '\\';
                const auto first = line.find_first_not_of(" \t");
                if (Continued || (!Block && !Quote && RawEnd.empty() &&
                    first != std::string::npos && line[first] == '#'))
                {
                    Continued = splice;
                    blank(0, line.size());
                    return;
                }
                for (std::size_t i = 0; i < line.size();)
                {
                    if (!RawEnd.empty())
                    {
                        const auto end = line.find(RawEnd, i);
                        if (end == std::string::npos) { blank(i, line.size() - i); break; }
                        const auto count = end + RawEnd.size() - i;
                        blank(i, count); i += count; RawEnd.clear(); continue;
                    }
                    if (Block)
                    {
                        const auto end = line.find("*/", i);
                        if (end == std::string::npos) { blank(i, line.size() - i); break; }
                        const auto count = end + 2 - i;
                        blank(i, count); i += count; Block = false; continue;
                    }
                    if (Quote)
                    {
                        const char c = line[i];
                        const auto count = c == '\\' && i + 1 < line.size() ? 2u : 1u;
                        blank(i, count); i += count;
                        if (c == Quote) Quote = 0;
                        continue;
                    }
                    const auto c = data[i];
                    const auto next = i + 1 < size ? data[i+1] : '\0';
                    if (c == '/' && next == '/')
                    {
                        blank(i, line.size() - i); Continued = splice; break;
                    }
                    if (c == '/' && next == '*')
                    {
                        blank(i, 2); i += 2; Block = true; continue;
                    }
                    if (c == 'R' && next == '"')
                    {
                        const auto delimiter = line.find('(', i + 2);
                        if (delimiter != std::string::npos && delimiter - (i + 2) <= 16)
                        {
                            const auto tag = line.substr(i + 2, delimiter - i - 2);
                            if (tag.find_first_of(" ()\\\t\v\f\r\n") != tag.npos)
                                Malformed = true;
                            RawEnd = ")" + tag + "\"";
                            blank(i, delimiter + 1 - i); i = delimiter + 1; continue;
                        }
                        Malformed = true;
                    }
                    // A separator must be within a numeric preprocessing
                    // token, not the opening quote of L'a', u8'a', etc.
                    bool digitSeparator = false;
                    if (c == '\'' && i > 0 && i + 1 < size &&
                        Ident(data[i-1]) && Ident(next))
                    {
                        auto begin = i;
                        while (begin && (Ident(data[begin-1]) || data[begin-1] == '.' ||
                            data[begin-1] == '\'')) --begin;
                        digitSeparator = (data[begin] >= '0' && data[begin] <= '9') ||
                            (data[begin] == '.' && begin+1 < i &&
                                data[begin+1] >= '0' && data[begin+1] <= '9');
                    }
                    if (c == '"' || (c == '\'' && !digitSeparator))
                    {
                        Quote = c; blank(i++, 1); continue;
                    }
                    ++i;
                }
                if (Quote && !splice) { Malformed = true; Quote = 0; }
            }
        };
    }

    static CppSymbolScan ScanSymbols(std::string_view source,
        std::size_t maximumResults, std::string_view exactName,
        std::string* definitionMask, bool* incompleteLexicalState)
    {
        CppSymbolScan result;
        Masker masker;
        std::string line;
        std::vector<Token> tokens;
        tokens.reserve(64);
        std::size_t start = 0, lineNumber = 1;
        if (definitionMask) definitionMask->assign(source);
        while (start < source.size())
        {
            const auto end = source.find_first_of("\r\n", start);
            const auto stop = end == std::string_view::npos ? source.size() : end;
            line.assign(source.substr(start, stop - start));
            // Extraction needs directive/splice markers, but discovery
            // must continue to see the same fully blanked lexical line.
            const auto firstNonSpace = definitionMask ? line.find_first_not_of(" \t") : line.npos;
            const bool directive = definitionMask && !masker.Block && !masker.Quote &&
                masker.RawEnd.empty() && firstNonSpace != line.npos && line[firstNonSpace] == '#';
            const bool splice = definitionMask && !line.empty() && line.back() == '\\';
            masker.Mask(line);
            if (definitionMask)
            {
                auto* out = definitionMask->data() + start;
                std::copy_n(line.data(), line.size(), out);
                if (directive) out[firstNonSpace] = '#';
                if (splice) out[line.size()-1] = '\\';
            }
            if (line.size() > 16384)
            {
                result.Limited = true;
            }
            else if (exactName.empty() || line.find(exactName) != line.npos)
            {
                // Candidate names cannot span masked physical lines. An
                // exact-name query can skip tokenization of other lines,
                // but masking and line-limit checks still run for all.
                tokens.clear();
                const auto* data = line.data();
                const auto size = line.size();
                for (std::size_t i = 0; i < size;)
                {
                    if (Space(data[i])) { ++i; continue; }
                    const auto first = i++;
                    if (Start(data[first]))
                        while (i < size && Ident(data[i])) ++i;
                    else if (data[first] == ':' && i < size && data[i] == ':') ++i;
                    tokens.push_back({std::string_view(data + first, i-first), first});
                }
                const auto emit = [&](const Token& name, std::string_view kind) {
                    if (!exactName.empty() && name.Text != exactName) return true;
                    if (result.Candidates.size() >= maximumResults)
                    {
                        result.Limited = true; return false;
                    }
                    result.Candidates.push_back({std::string(name.Text), std::string(kind),
                        lineNumber, start + name.Offset, name.Offset + 1});
                    return true;
                };
                // A deliberately conservative line-oriented declaration
                // recognizer. No overload resolution or preprocessor expansion.
                if (!tokens.empty())
                {
                    std::size_t first = 0;
                    // Skip a leading template parameter list on this line.
                    if (tokens[0].Text == "template" && tokens.size() > 2 && tokens[1].Text == "<")
                    {
                        std::size_t depth = 1;
                        first = 2;
                        while (first < tokens.size() && depth)
                        {
                            if (tokens[first].Text == "<") ++depth;
                            else if (tokens[first].Text == ">") --depth;
                            ++first;
                        }
                    }
                    if (first < tokens.size())
                    {
                        auto k = first;
                        if (tokens[k].Text == "inline" && k + 1 < tokens.size() &&
                            tokens[k+1].Text == "namespace") ++k;
                        const auto word = tokens[k].Text;
                        if (OneOf(word, {"class", "struct", "union", "enum", "namespace"}))
                        {
                            auto n = k+1;
                            if (word == "enum" && n < tokens.size() &&
                                OneOf(tokens[n].Text, {"class", "struct"})) ++n;
                            if (n < tokens.size() && IsName(tokens[n]) &&
                                (n+1 == tokens.size() || OneOf(tokens[n+1].Text,
                                    {"{", ";", ":", "::", "final", "="})))
                                if (!emit(tokens[n], word)) return result;
                        }
                        else if (word == "using" && k+2 < tokens.size() &&
                            IsName(tokens[k+1]) && tokens[k+2].Text == "=")
                        {
                            if (!emit(tokens[k+1], "alias")) return result;
                        }
                        else if (!OneOf(word, {"if","else","for","while","switch","return",
                            "co_return","throw","catch","static_assert","case","delete","new",
                            "do","goto","break","continue","sizeof","alignof"}))
                        {
                            auto paren = first;
                            while (paren < tokens.size() && tokens[paren].Text != "(" &&
                                tokens[paren].Text != "=" && tokens[paren].Text != ";" &&
                                tokens[paren].Text != "{" && tokens[paren].Text != ".") ++paren;
                            if (paren >= first+2 && paren < tokens.size() &&
                                tokens[paren].Text == "(" && IsName(tokens[paren-1]))
                            {
                                auto qualifier = paren-1;
                                while (qualifier >= first+2 && tokens[qualifier-1].Text == "::" &&
                                    IsName(tokens[qualifier-2])) qualifier -= 2;
                                // Require a plausible return-type prefix. Reject
                                // member calls, assignments, expressions and labels.
                                bool plausible = qualifier > first && IsName(tokens[first]);
                                for (auto j = first; plausible && j < qualifier; ++j)
                                    plausible = IsName(tokens[j]) || OneOf(tokens[j].Text,
                                        {"::","<",">",",","*","&"});
                                if (plausible)
                                {
                                    std::size_t depth = 1, close = paren+1;
                                    while (close < tokens.size() && depth)
                                    {
                                        if (tokens[close].Text == "(") ++depth;
                                        else if (tokens[close].Text == ")") --depth;
                                        ++close;
                                    }
                                    // A signature beginning here may continue on
                                    // later lines. Mark only a candidate, not a definition.
                                    if (depth || close == tokens.size() ||
                                        OneOf(tokens[close].Text, {"{",";","const","volatile",
                                            "noexcept","override","final","&","=","-","requires"}))
                                        if (!emit(tokens[paren-1], "function")) return result;
                                }
                            }
                        }
                    }
                }
            }
            if (end == std::string_view::npos) break;
            start = end + 1;
            if (source[end] == '\r' && start < source.size() && source[start] == '\n') ++start;
            ++lineNumber;
        }
        if (incompleteLexicalState)
            *incompleteLexicalState = masker.Block || !masker.RawEnd.empty() ||
                masker.Quote || masker.Continued || masker.Malformed;
        return result;
    }

    CppSymbolScan DiscoverCppSymbols(std::string_view source,
        std::size_t maximumResults, std::string_view exactName)
    {
        return ScanSymbols(source, maximumResults, exactName, nullptr, nullptr);
    }

    CppDefinitionRange FindCppDefinition(std::string_view source, std::string_view exactName)
    {
        const auto refuse = [](const char* reason) {
            CppDefinitionRange result;
            result.Reason = reason;
            return result;
        };
        if (exactName.empty() || exactName.size() > 256 || !Start(exactName.front()) ||
            !std::all_of(exactName.begin(), exactName.end(), Ident))
            return refuse("invalid_name");
        if (source.size() > 4u * 1024u * 1024u)
            return refuse("source_limit");
        std::string masked;
        bool incompleteLexicalState = false;
        const auto scan = ScanSymbols(source, 2, exactName, &masked, &incompleteLexicalState);
        if (scan.Limited) return refuse("candidate_scan_incomplete");
        if (scan.Candidates.empty()) return refuse("candidate_not_found");
        if (scan.Candidates.size() != 1) return refuse("ambiguous_candidates");
        const auto& candidate = scan.Candidates.front();
        if (!OneOf(candidate.Kind, {"function", "class", "struct"}))
            return refuse("unsupported_kind");

        // Discovery and range analysis share one masked pass. All
        // extraction-only lexical-state checks and markers are retained.
        if (incompleteLexicalState)
            return refuse("incomplete_lexical_state");
        const auto isSpace = [](char c) {
            return Space(c) || c == '\r' || c == '\n';
        };
        const auto skipSpace = [&](std::size_t& i) {
            while (i < masked.size() && isSpace(masked[i])) ++i;
        };
        const auto name = candidate.ByteOffset;
        if (name >= masked.size() || masked.substr(name, exactName.size()) != exactName)
            return refuse("candidate_location_mismatch");
        const auto begin = name - (candidate.ColumnByte - 1);
        std::size_t prefix = begin;
        skipSpace(prefix);
        if (prefix >= name ||
            source.substr(begin, prefix-begin).find_first_not_of(" \t") != source.npos)
            return refuse("unsupported_prefix");
        // Don't silently omit a preceding multiline template, attribute,
        // return type, or continuation. Only accept a clear physical
        // declaration boundary. Comments are already masked.
        if (begin != 0)
        {
            std::size_t previous = begin;
            while (previous && isSpace(masked[previous-1])) --previous;
            if (previous)
            {
                const auto last = masked[previous-1];
                if (!OneOf(std::string_view(&last, 1), {";", "{", "}", ":"}))
                    return refuse("unsupported_preceding_declaration");
            }
        }
        const auto prefixText = std::string_view(masked).substr(prefix, name-prefix);
        if (prefixText.starts_with("template") || prefixText.find_first_of("#\\[]{};=") != prefixText.npos)
            return refuse("unsupported_prefix");
        std::size_t cursor = name + exactName.size();
        skipSpace(cursor);
        if (candidate.Kind == "function")
        {
            if (cursor == masked.size() || masked[cursor] != '(')
                return refuse("unsupported_signature");
            std::size_t depth = 1;
            ++cursor;
            while (cursor < masked.size() && depth)
            {
                const auto c = masked[cursor++];
                if (c == '(') ++depth;
                else if (c == ')') --depth;
                else if (c == '{' || c == '}' || c == ';' || c == '#' || c == '\\')
                    return refuse("unsupported_signature");
                if (depth > 128) return refuse("nesting_limit");
            }
            if (depth) return refuse("incomplete_signature");
            // Narrow suffix grammar: ordinary cv/ref qualifiers and bare
            // noexcept/override/final. Trailing return, requires clauses,
            // initializer lists, function try blocks and declarations refuse.
            skipSpace(cursor);
            while (cursor < masked.size() && masked[cursor] != '{')
            {
                if (masked[cursor] == '&')
                {
                    ++cursor;
                    if (cursor < masked.size() && masked[cursor] == '&') ++cursor;
                }
                else
                {
                    const auto start = cursor;
                    while (cursor < masked.size() && Ident(masked[cursor])) ++cursor;
                    if (start == cursor || !OneOf(std::string_view(masked).substr(start, cursor-start),
                        {"const", "volatile", "noexcept", "override", "final"}))
                        return refuse("unsupported_signature");
                }
                skipSpace(cursor);
            }
        }
        else
        {
            const auto expected = candidate.Kind + " ";
            // Require simple class/struct name, optional final; no base
            // specifiers, attributes, templates or forward declarations.
            if (!prefixText.starts_with(expected) ||
                prefixText.find_first_not_of(" \t", expected.size()) != prefixText.npos)
                return refuse("unsupported_type_prefix");
            if (std::string_view(masked).substr(cursor).starts_with("final") &&
                (cursor + 5 == masked.size() || !Ident(masked[cursor+5])))
            {
                cursor += 5;
                skipSpace(cursor);
            }
        }
        if (cursor == masked.size() || masked[cursor] != '{')
            return refuse("definition_body_required");
        std::string closers(1, '}');
        ++cursor;
        while (cursor < masked.size() && !closers.empty())
        {
            const auto c = masked[cursor++];
            if (c == '{') closers.push_back('}');
            else if (c == '(') closers.push_back(')');
            else if (c == '[') closers.push_back(']');
            else if (c == '}' || c == ')' || c == ']')
            {
                if (c != closers.back()) return refuse("unbalanced_body");
                closers.pop_back();
            }
            else if (c == '#' || c == '\\') return refuse("unsupported_body_directive_or_splice");
            if (closers.size() > 256) return refuse("nesting_limit");
        }
        if (!closers.empty()) return refuse("incomplete_body");
        if (candidate.Kind != "function")
        {
            skipSpace(cursor);
            if (cursor == masked.size() || masked[cursor++] != ';')
                return refuse("unsupported_type_terminator");
        }
        // Reject another declaration/expression on the closing physical line.
        const auto end = cursor;
        while (cursor < masked.size() && masked[cursor] != '\r' && masked[cursor] != '\n')
        {
            if (!Space(masked[cursor])) return refuse("ambiguous_trailing_tokens");
            ++cursor;
        }
        // A directive/splice inside the entire signature also refuses.
        const auto range = std::string_view(masked).substr(begin, end-begin);
        if (range.find_first_of("#\\") != range.npos)
            return refuse("unsupported_body_directive_or_splice");
        for (const auto* digraph : {"<%", "%>", "<:", ":>", "%:"})
            if (range.find(digraph) != range.npos) return refuse("unsupported_alternative_token");
        std::size_t endLine = candidate.Line;
        for (std::size_t i = begin; i < end; ++i)
        {
            if (source[i] == '\r')
            {
                ++endLine;
                if (i + 1 < end && source[i+1] == '\n') ++i;
            }
            else if (source[i] == '\n') ++endLine;
        }
        return {begin, end, candidate.Line, endLine, candidate.Kind, {}};
    }
}

namespace BootstrapForge::CLI::Details
{
    CppIncludeScan DiscoverCppIncludes(std::string_view source,
        std::size_t maximumResults)
    {
        CppIncludeScan result;
        Masker masker;
        bool previousSplice = false;
        std::string line;
        if (source.starts_with("\xef\xbb\xbf")) source.remove_prefix(3);
        for (std::size_t start = 0, number = 1; start < source.size(); ++number)
        {
            const auto end = source.find_first_of("\r\n", start);
            const auto stop = end == source.npos ? source.size() : end;
            const auto raw = source.substr(start, stop-start);
            const bool splice = !raw.empty() && raw.back() == '\\';
            auto rest = raw;
            const auto trim = [](std::string_view& v) {
                const auto first = v.find_first_not_of(" \t\v\f");
                v.remove_prefix(first == v.npos ? v.size() : first);
            };
            trim(rest);
            if (!masker.Block && !masker.Quote && masker.RawEnd.empty() &&
                !masker.Continued && !previousSplice && rest.starts_with('#'))
            {
                rest.remove_prefix(1); trim(rest);
                if (rest.starts_with("include") &&
                    (rest.size() == 7 || !Ident(rest[7])))
                {
                    rest.remove_prefix(7); trim(rest);
                    bool accepted = false;
                    if (!splice && !rest.empty() && (rest.front() == '"' || rest.front() == '<'))
                    {
                        const bool quoted = rest.front() == '"';
                        rest.remove_prefix(1);
                        const auto close = rest.find(quoted ? '"' : '>');
                        if (close != rest.npos && close > 0 && close <= 512)
                        {
                            const auto header = rest.substr(0, close);
                            rest.remove_prefix(close+1); trim(rest);
                            if (header.find_first_of("\\\t\v\f\0", 0, 5) == header.npos &&
                                (rest.empty() || rest.starts_with("//")))
                            {
                                accepted = true;
                                if (result.Candidates.size() < maximumResults)
                                    result.Candidates.push_back({std::string(header), number, quoted});
                                else ++result.Omitted;
                            }
                        }
                    }
                    if (!accepted) ++result.Unsupported;
                }
            }
            // Reuse the existing lexical masking state for comments, raw strings
            // and continued lines. Preprocessor activity is deliberately unknown.
            line.assign(raw);
            masker.Mask(line);
            previousSplice = splice;
            start = stop;
            if (start < source.size() && source[start++] == '\r' &&
                start < source.size() && source[start] == '\n') ++start;
        }
        result.IncompleteLexicalState = masker.Block || masker.Quote ||
            !masker.RawEnd.empty() || masker.Malformed || previousSplice;
        return result;
    }
}
