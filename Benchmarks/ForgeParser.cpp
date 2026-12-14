// Real BootstrapForge architecture parser with exact generated AST oracle.
#include <BootstrapForge/CLI/ProjectBenchmarkRegions.hpp>
#include <BootstrapForge/Architecture/AST/ArchitectureNode.hpp>
#include <BootstrapForge/Architecture/AST/ProjectNode.hpp>
#include <BootstrapForge/Architecture/Diagnostics/DiagnosticEngine.hpp>
#include <BootstrapForge/Architecture/Grammar/Grammar.hpp>
#include <BootstrapForge/Architecture/Parsing/Parser.hpp>
#include <iostream>
int main(int argc,char** argv)
{
    try
    {
        using namespace BootstrapForge::Architecture;
        using namespace BootstrapForge::Benchmark;
        if(argc!=2)return 2;
        const std::string_view arg=argv[1];if(arg!="100"&&arg!="1000")return 2;
        const auto n=std::stoull(std::string(arg));
        std::string input;std::vector<std::string> names;
        for(unsigned i=0;i<n;++i){names.push_back("Project"+std::to_string(i));input+="project "+names.back()+"\n";}
        const Grammar::Grammar grammar;
        Regions regions;const auto parse=regions.Register("parse"),verify=regions.Register("verify");regions.Seal();
        constexpr unsigned repeats=64;
        for(unsigned i=0;i<repeats;++i)
        {
            Diagnostics::DiagnosticEngine diagnostics;
            std::unique_ptr<AST::ArchitectureNode> ast;
            {auto s=regions.Enter(parse);Parsing::Parser parser(grammar,diagnostics,input);ast=parser.Parse();regions.Event();}
            {auto s=regions.Enter(verify);
             if(!ast||!diagnostics.Diagnostics().Empty()||ast->ChildCount()!=n)return 3;
             for(unsigned k=0;k<n;++k){const auto* p=dynamic_cast<const AST::ProjectNode*>(ast->Child(k));if(!p||p->Name()!=names[k])return 4;}
             regions.Event(n);}
        }
        Result result("verified ordered project AST; declarations="+std::to_string(n)+" repeats=64");
        const auto p=regions.Snapshot(parse),v=regions.Snapshot(verify);
        if(p.visits!=repeats||v.visits!=repeats||v.events!=n*repeats)return 5;
        result.Counter("declarations",n);result.Counter("inputBytes",input.size());
        result.Counter("parsedNodes",v.events);result.Counter("parse.visits",p.visits);
        result.Number("parse.milliseconds",p.inclusiveMilliseconds);result.Number("verify.milliseconds",v.inclusiveMilliseconds);
        std::cout<<result.Serialize()<<'\n';return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
