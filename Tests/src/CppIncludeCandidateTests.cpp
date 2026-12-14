#include "../../CLI/src/CppSymbolCandidates.hpp"
#include <iostream>
#include <string_view>

using BootstrapForge::CLI::Details::DiscoverCppIncludes;

int main()
{
    const auto source = R"fixture(
#include "local.hpp"
# include <BootstrapForge/CLI/Api.hpp> // candidate
// #include "comment.hpp"
/*
#include "block.hpp"
*/
auto value = R"raw(
#include "raw.hpp"
)raw";
#if 0
#include "inactive.hpp"
#endif
#include HEADER_MACRO
#include "continued.hpp" \
 extra
#include_next <next.hpp>
#include "trailing.hpp" /* unsupported */
)fixture";
    const auto all = DiscoverCppIncludes(source, 10);
    if (all.Candidates.size() != 3 || all.Omitted != 0 || all.Unsupported != 3 ||
        all.IncompleteLexicalState || all.Candidates[0].Header != "local.hpp" ||
        all.Candidates[0].Line != 2 || !all.Candidates[0].Quoted ||
        all.Candidates[1].Quoted || all.Candidates[2].Header != "inactive.hpp")
    {
        std::cerr << "candidate classification failed\n"; return 1;
    }
    const auto limited = DiscoverCppIncludes(source, 1);
    if (limited.Candidates.size() != 1 || limited.Omitted != 2 ||
        limited.Unsupported != 3) return 2;
    const auto zero = DiscoverCppIncludes(source, 0);
    if (!zero.Candidates.empty() || zero.Omitted != 3) return 3;
    const auto bom = DiscoverCppIncludes("\xef\xbb\xbf#include <a>\r\n#include \"b\"\r#include <c>", 3);
    if (bom.Candidates.size() != 3 || bom.Candidates[2].Line != 3) return 4;
    if (!DiscoverCppIncludes("/* unterminated", 3).IncompleteLexicalState) return 5;
    if (!DiscoverCppIncludes("#include <a>\\", 3).IncompleteLexicalState) return 6;
    std::cout << "include candidate fixtures passed\n";
}
