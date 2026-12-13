#include <BootstrapForge/Architecture/Parsing/GenerateCommandParser.hpp>

#include <BootstrapForge/Architecture/Grammar/TokenKind.hpp>

#include <memory>
#include <cctype>
#include <string>
#include <utility>

namespace BootstrapForge::Architecture::Parsing
{
    using Grammar::TokenKind;

    GenerateCommandParser::ParseFailure::ParseFailure(
        SourceSpan span,
        std::string message,
        std::string code)
        :
        std::runtime_error(std::move(message)),
        m_span(span),
        m_code(std::move(code))
    {
    }

    const SourceSpan&
        GenerateCommandParser::ParseFailure::Span() const noexcept
    {
        return m_span;
    }

    const std::string&
        GenerateCommandParser::ParseFailure::Code() const noexcept
    {
        return m_code;
    }

    GenerateCommandParser::GenerateCommandParser(
        const Grammar::Grammar& grammar,
        Diagnostics::DiagnosticEngine& diagnostics,
        std::string_view source)
        :
        m_grammar(grammar),
        m_diagnostics(diagnostics),
        m_tokens(grammar, source),
        m_source(source)
    {
    }

    std::unique_ptr<AST::GenerateNode>
        GenerateCommandParser::Parse()
    {
        try
        {
            auto result = ParseGenerate();

            if (!m_tokens.IsAtEnd())
            {
                throw ParseFailure(
                    CurrentSpan(),
                    "Unexpected input after the generate command.");
            }

            return result;
        }
        catch (const ParseFailure& failure)
        {
            m_diagnostics.Error(
                failure.Span(),
                failure.what(),
                failure.Code());

            return nullptr;
        }
    }

    std::unique_ptr<AST::GenerateNode>
        GenerateCommandParser::ParseGenerate()
    {
        const SourceLocation begin =
            m_tokens.Current().Span().Begin();

        if (!m_tokens.Consume(TokenKind::KeywordGenerate))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected 'generate' as the command entry point.");
        }

        if (!m_tokens.Consume(TokenKind::LeftBrace))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '{' after 'generate'.");
        }

        auto generate = std::make_unique<AST::GenerateNode>(
            SourceSpan(begin, begin));

        while (!m_tokens.IsAtEnd() &&
            !m_tokens.Match(TokenKind::RightBrace))
        {
            const std::size_t before = m_tokens.Position();
            if (m_tokens.Match(TokenKind::KeywordFile))
            {
                generate->AddChild(ParseFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordEdit))
            {
                generate->AddChild(ParseEditFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordAdd))
            {
                generate->AddChild(ParseAddFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordRemove))
            {
                generate->AddChild(ParseRemoveFile());
            }
            else
            {
                auto container = ParseContainer(ParentKind::Generate);
                if (container)
                {
                    generate->AddChild(std::move(container));
                }
            }

            if (m_tokens.Position() == before)
            {
                throw ParseFailure(
                    CurrentSpan(),
                    "Parser made no progress inside generate.");
            }
        }

        const SourceLocation end =
            m_tokens.Current().Span().End();

        if (!m_tokens.Consume(TokenKind::RightBrace))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '}' to close the generate command.");
        }

        generate->SetEndLocation(end);
        return generate;
    }

    std::unique_ptr<AST::GenerationContainerNode>
        GenerateCommandParser::ParseContainer(ParentKind parent)
    {
        const TokenKind startKind = m_tokens.Current().Kind();

        const bool allowed =
            (parent == ParentKind::Generate &&
                (startKind == TokenKind::KeywordBranch ||
                    startKind == TokenKind::KeywordFolder)) ||
            ((parent == ParentKind::Branch ||
                parent == ParentKind::Subbranch) &&
                (startKind == TokenKind::KeywordSubbranch ||
                    startKind == TokenKind::KeywordFolder ||
                    startKind == TokenKind::KeywordFile ||
                    startKind == TokenKind::KeywordEdit)) ||
            (parent == ParentKind::Folder &&
                (startKind == TokenKind::KeywordFolder ||
                    startKind == TokenKind::KeywordFile ||
                    startKind == TokenKind::KeywordEdit));

        if (!allowed)
        {
            const bool unsupported =
                startKind == TokenKind::KeywordModify ||
                startKind == TokenKind::KeywordRename ||
                startKind == TokenKind::KeywordMove ||
                startKind == TokenKind::KeywordCopy;
            throw ParseFailure(
                CurrentSpan(),
                unsupported
                    ? "This operation is not supported by generate commands."
                    : "This declaration is not allowed at this level of the generate tree.",
                unsupported
                    ? "UNSUPPORTED_OPERATION"
                    : "INVALID_DECLARATION_NESTING");
        }

        const SourceLocation begin =
            m_tokens.Current().Span().Begin();
        const bool isBranch = startKind == TokenKind::KeywordBranch;
        const bool isSubbranch = startKind == TokenKind::KeywordSubbranch;
        m_tokens.Advance();

        if (!m_tokens.Consume(TokenKind::LeftParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '(' after the container keyword.");
        }

        std::string name = ParseName();

        if (!m_tokens.Consume(TokenKind::RightParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected ')' after the container name.");
        }

        if (!m_tokens.Consume(TokenKind::LeftBrace))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '{' after the container name.");
        }

        const ParentKind childParent =
            isBranch
            ? ParentKind::Branch
            : (isSubbranch
                ? ParentKind::Subbranch
                : ParentKind::Folder);

        std::unique_ptr<AST::GenerationContainerNode> container;

        if (isBranch)
        {
            container = std::make_unique<AST::BranchNode>(
                std::move(name), SourceSpan(begin, begin));
        }
        else if (isSubbranch)
        {
            container = std::make_unique<AST::SubbranchNode>(
                std::move(name), SourceSpan(begin, begin));
        }
        else
        {
            container = std::make_unique<AST::FolderNode>(
                std::move(name), SourceSpan(begin, begin));
        }

        while (!m_tokens.IsAtEnd() &&
            !m_tokens.Match(TokenKind::RightBrace))
        {
            const std::size_t before = m_tokens.Position();
            if (m_tokens.Match(TokenKind::KeywordFile))
            {
                container->AddChild(ParseFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordEdit))
            {
                container->AddChild(ParseEditFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordAdd))
            {
                container->AddChild(ParseAddFile());
            }
            else if (m_tokens.Match(TokenKind::KeywordRemove))
            {
                container->AddChild(ParseRemoveFile());
            }
            else
            {
                auto child = ParseContainer(childParent);
                container->AddChild(std::move(child));
            }

            if (m_tokens.Position() == before)
            {
                throw ParseFailure(
                    CurrentSpan(),
                    "Parser made no progress inside a container.");
            }
        }

        const SourceLocation end =
            m_tokens.Current().Span().End();

        if (!m_tokens.Consume(TokenKind::RightBrace))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '}' to close the container.");
        }

        container->SetEndLocation(end);
        return container;
    }

    std::unique_ptr<AST::FileNode>
        GenerateCommandParser::ParseFile()
    {
        const SourceLocation begin =
            m_tokens.Current().Span().Begin();
        m_tokens.Advance();

        if (!m_tokens.Consume(TokenKind::LeftParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '(' after 'file'.");
        }

        std::string name = ParseName();

        if (!m_tokens.Consume(TokenKind::RightParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected ')' after the file name.");
        }

        std::optional<std::string> content;
        SourceLocation end = m_tokens.Current().Span().Begin();

        if (m_tokens.Consume(TokenKind::Equals))
        {
            if (!m_tokens.Match(TokenKind::RawStringLiteral))
            {
                throw ParseFailure(
                    CurrentSpan(),
                    "Expected a triple-quoted multiline value after '='.");
            }

            const Token& value = m_tokens.Current();
            const std::string& lexeme = value.Lexeme();
            if (lexeme.size() < 6 ||
                lexeme.compare(0, 3, "\"\"\"") != 0 ||
                lexeme.compare(lexeme.size() - 3, 3, "\"\"\"") != 0)
            {
                throw ParseFailure(
                    value.Span(),
                    "Unterminated triple-quoted file content.");
            }

            content = lexeme.substr(3, lexeme.size() - 6);
            end = value.Span().End();
            m_tokens.Advance();
        }

        return std::make_unique<AST::FileNode>(
            std::move(name),
            std::move(content),
            SourceSpan(begin, end));
    }

    std::unique_ptr<AST::FileNode>
        GenerateCommandParser::ParseAddFile()
    {
        m_tokens.Advance();

        if (!m_tokens.Match(TokenKind::KeywordFile))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected 'file' after 'add'.");
        }

        return ParseFile();
    }

    std::unique_ptr<AST::RemoveFileNode>
        GenerateCommandParser::ParseRemoveFile()
    {
        const SourceLocation begin = CurrentSpan().Begin();
        m_tokens.Advance();

        if (!m_tokens.Consume(TokenKind::KeywordFile))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected 'file' after 'remove'.");
        }

        if (!m_tokens.Consume(TokenKind::LeftParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected '(' after 'remove file'.");
        }

        std::string name = ParseName();
        if (!m_tokens.Match(TokenKind::RightParenthesis))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected ')' after the file name to remove.");
        }

        const SourceLocation end = m_tokens.Current().Span().End();
        m_tokens.Advance();
        return std::make_unique<AST::RemoveFileNode>(
            std::move(name), SourceSpan(begin, end));
    }

    std::unique_ptr<AST::EditFileNode>
        GenerateCommandParser::ParseEditFile()
    {
        const SourceLocation begin = CurrentSpan().Begin();
        m_tokens.Advance();
        if (!m_tokens.Consume(TokenKind::KeywordFile))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected 'file' after 'edit'.", "INVALID_EDIT_DECLARATION");
        }
        if (!m_tokens.Consume(TokenKind::LeftParenthesis))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected '(' after 'edit file'.", "INVALID_EDIT_DECLARATION");
        }
        std::string name = ParseName();
        if (!m_tokens.Consume(TokenKind::RightParenthesis))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected ')' after the edited file name.",
                "INVALID_EDIT_DECLARATION");
        }
        std::optional<std::string> expectedSourceFingerprint;
        if (m_tokens.Consume(TokenKind::KeywordExpect))
        {
            if (!m_tokens.Match(TokenKind::Identifier) ||
                m_tokens.Current().Lexeme() != "blake3")
            {
                throw ParseFailure(CurrentSpan(),
                    "Expected 'blake3' after 'expect'.",
                    "INVALID_EXPECTED_SOURCE_FINGERPRINT");
            }
            m_tokens.Advance();
            if (!m_tokens.Consume(TokenKind::Equals) ||
                !m_tokens.Match(TokenKind::StringLiteral))
            {
                throw ParseFailure(CurrentSpan(),
                    "Expected a quoted 64-digit hexadecimal BLAKE3 fingerprint after 'expect blake3 ='.",
                    "INVALID_EXPECTED_SOURCE_FINGERPRINT");
            }

            const Token token = m_tokens.Current();
            const std::string& lexeme = token.Lexeme();
            bool validFingerprint = lexeme.size() == 66 &&
                lexeme.front() == '"' && lexeme.back() == '"';
            std::string fingerprint;
            if (validFingerprint)
            {
                fingerprint = lexeme.substr(1, 64);
                for (char& digit : fingerprint)
                {
                    const bool hexadecimal =
                        (digit >= '0' && digit <= '9') ||
                        (digit >= 'a' && digit <= 'f') ||
                        (digit >= 'A' && digit <= 'F');
                    if (!hexadecimal)
                    {
                        validFingerprint = false;
                        break;
                    }
                    if (digit >= 'A' && digit <= 'F')
                    {
                        digit = static_cast<char>(digit - 'A' + 'a');
                    }
                }
            }
            if (!validFingerprint)
            {
                throw ParseFailure(token.Span(),
                    "Expected exactly 64 hexadecimal digits for the BLAKE3 fingerprint.",
                    "INVALID_EXPECTED_SOURCE_FINGERPRINT");
            }
            expectedSourceFingerprint = std::move(fingerprint);
            m_tokens.Advance();
        }
        if (!m_tokens.Consume(TokenKind::LeftBrace))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected '{' after the edited file name.",
                "INVALID_EDIT_DECLARATION");
        }

        std::vector<AST::EditDeclaration> edits;
        SourceLocation end = m_tokens.Current().Span().Begin();
        while (!m_tokens.IsAtEnd() && !m_tokens.Match(TokenKind::RightBrace))
        {
            const SourceLocation declarationBegin = CurrentSpan().Begin();
            AST::EditDeclaration edit;
            if (m_tokens.Consume(TokenKind::KeywordReplace))
            {
                edit.Kind = AST::EditOperationKind::Replace;
                if (!m_tokens.Consume(TokenKind::Equals))
                {
                    throw ParseFailure(CurrentSpan(), "Expected '=' after 'replace'.",
                        "INVALID_EDIT_DECLARATION");
                }
                edit.Search = ParseRawStringLiteral(end);
                if (!m_tokens.Consume(TokenKind::KeywordWith) ||
                    !m_tokens.Consume(TokenKind::Equals))
                {
                    throw ParseFailure(CurrentSpan(),
                        "Expected 'with = triple-quoted content' after the replacement fragment.",
                        "INVALID_EDIT_DECLARATION");
                }
                edit.Content = ParseRawStringLiteral(end);
            }
            else if (m_tokens.Consume(TokenKind::KeywordInsert))
            {
                if (m_tokens.Consume(TokenKind::KeywordBefore))
                {
                    edit.Kind = AST::EditOperationKind::InsertBefore;
                }
                else if (m_tokens.Consume(TokenKind::KeywordAfter))
                {
                    edit.Kind = AST::EditOperationKind::InsertAfter;
                }
                else
                {
                    throw ParseFailure(CurrentSpan(),
                        "Expected 'before' or 'after' after 'insert'.",
                        "INVALID_EDIT_DECLARATION");
                }
                if (!m_tokens.Consume(TokenKind::Equals))
                {
                    throw ParseFailure(CurrentSpan(),
                        "Expected '=' after the insert position.",
                        "INVALID_EDIT_DECLARATION");
                }
                edit.Search = ParseRawStringLiteral(end);
                if (!m_tokens.Consume(TokenKind::KeywordContent) ||
                    !m_tokens.Consume(TokenKind::Equals))
                {
                    throw ParseFailure(CurrentSpan(),
                        "Expected 'content = triple-quoted content' after the insertion anchor.",
                        "INVALID_EDIT_DECLARATION");
                }
                edit.Content = ParseRawStringLiteral(end);
            }
            else if (m_tokens.Consume(TokenKind::KeywordRemove))
            {
                edit.Kind = AST::EditOperationKind::RemoveText;
                if (!m_tokens.Consume(TokenKind::KeywordText) ||
                    !m_tokens.Consume(TokenKind::Equals))
                {
                    throw ParseFailure(CurrentSpan(),
                        "Expected 'text = triple-quoted content' after 'remove'.",
                        "INVALID_EDIT_DECLARATION");
                }
                edit.Search = ParseRawStringLiteral(end);
            }
            else
            {
                throw ParseFailure(CurrentSpan(),
                    "Expected replace, insert before, insert after, or remove text inside edit file.",
                    "INVALID_EDIT_DECLARATION");
            }
            edit.Span = SourceSpan(declarationBegin, end);
            edits.emplace_back(std::move(edit));
        }

        if (edits.empty())
        {
            throw ParseFailure(CurrentSpan(),
                "An edit file block must contain at least one editing declaration.",
                "INVALID_EDIT_DECLARATION");
        }
        if (!m_tokens.Consume(TokenKind::RightBrace))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected '}' to close the edit file block.",
                "INVALID_EDIT_DECLARATION");
        }
        end = m_tokens.Current().Span().Begin();
        return std::make_unique<AST::EditFileNode>(
            std::move(name), std::move(edits), SourceSpan(begin, end),
            std::move(expectedSourceFingerprint));
    }

    std::string GenerateCommandParser::ParseRawStringLiteral(
        SourceLocation& end)
    {
        if (!m_tokens.Match(TokenKind::RawStringLiteral))
        {
            throw ParseFailure(CurrentSpan(),
                "Expected a triple-quoted multiline value.",
                "INVALID_EDIT_DECLARATION");
        }
        const Token& value = m_tokens.Current();
        const std::string& lexeme = value.Lexeme();
        if (lexeme.size() < 6 ||
            lexeme[0] != '"' || lexeme[1] != '"' || lexeme[2] != '"' ||
            lexeme[lexeme.size() - 3] != '"' ||
            lexeme[lexeme.size() - 2] != '"' ||
            lexeme[lexeme.size() - 1] != '"')
        {
            throw ParseFailure(value.Span(),
                "Unterminated triple-quoted edit content.",
                "INVALID_EDIT_DECLARATION");
        }
        end = value.Span().End();
        m_tokens.Advance();
        return lexeme.substr(3, lexeme.size() - 6);
    }

    std::string GenerateCommandParser::ParseName()
    {
        const auto hasMarkdownEscapedUnderscore = [this]
        {
            return m_tokens.Match(TokenKind::BackSlash) &&
                m_tokens.Peek(1).Kind() == TokenKind::Identifier &&
                m_tokens.Peek(1).Lexeme().starts_with('_');
        };

        if (hasMarkdownEscapedUnderscore())
        {
            throw ParseFailure(
                CurrentSpan(),
                "Write underscores literally; backslash escapes are not part "
                "of generate syntax (for example, use 'PULL_REQUEST_TEMPLATE').");
        }

        if (m_tokens.Match(TokenKind::StringLiteral))
        {
            const Token token = m_tokens.Current();
            m_tokens.Advance();

            if (token.Lexeme().size() < 2 ||
                token.Lexeme().front() != '"' ||
                token.Lexeme().back() != '"')
            {
                throw ParseFailure(
                    token.Span(),
                    "Unterminated quoted name.");
            }

            return token.Lexeme().substr(
                1, token.Lexeme().size() - 2);
        }

        if (!IsNameToken(m_tokens.Current().Kind()))
        {
            throw ParseFailure(
                CurrentSpan(),
                "Expected a non-empty unquoted or quoted name.");
        }

        std::size_t begin =
            m_tokens.Current().Span().Begin().Offset;
        std::size_t end = begin;
        while (IsNameToken(m_tokens.Current().Kind()))
        {
            end = m_tokens.Current().Span().End().Offset;
            m_tokens.Advance();
        }

        if (hasMarkdownEscapedUnderscore())
        {
            throw ParseFailure(
                CurrentSpan(),
                "Write underscores literally; backslash escapes are not part "
                "of generate syntax (for example, use 'PULL_REQUEST_TEMPLATE').");
        }

        while (begin < end &&
            std::isspace(static_cast<unsigned char>(m_source[begin])) != 0)
        {
            ++begin;
        }
        while (end > begin &&
            std::isspace(static_cast<unsigned char>(m_source[end - 1])) != 0)
        {
            --end;
        }

        return std::string(m_source.substr(begin, end - begin));
    }

    bool GenerateCommandParser::IsNameToken(
        TokenKind kind) const noexcept
    {
        switch (kind)
        {
        case TokenKind::Identifier:
        case TokenKind::IntegerLiteral:
        case TokenKind::BooleanLiteral:
        case TokenKind::KeywordArchitecture:
        case TokenKind::KeywordGenerate:
        case TokenKind::KeywordProject:
        case TokenKind::KeywordModule:
        case TokenKind::KeywordDirectory:
        case TokenKind::KeywordFile:
        case TokenKind::KeywordBranch:
        case TokenKind::KeywordSubbranch:
        case TokenKind::KeywordFolder:
        case TokenKind::KeywordRelationship:
        case TokenKind::KeywordBuild:
        case TokenKind::KeywordGenerator:
        case TokenKind::KeywordCreate:
        case TokenKind::KeywordAdd:
        case TokenKind::KeywordModify:
        case TokenKind::KeywordRemove:
        case TokenKind::KeywordRename:
        case TokenKind::KeywordMove:
        case TokenKind::KeywordCopy:
        case TokenKind::KeywordInclude:
        case TokenKind::KeywordEdit:
        case TokenKind::KeywordExpect:
        case TokenKind::KeywordReplace:
        case TokenKind::KeywordWith:
        case TokenKind::KeywordInsert:
        case TokenKind::KeywordBefore:
        case TokenKind::KeywordAfter:
        case TokenKind::KeywordContent:
        case TokenKind::KeywordText:
        case TokenKind::Dot:
        case TokenKind::Minus:
            return true;
        default:
            return false;
        }
    }

    SourceSpan GenerateCommandParser::CurrentSpan() const noexcept
    {
        return m_tokens.Current().Span();
    }

} // namespace BootstrapForge::Architecture::Parsing
