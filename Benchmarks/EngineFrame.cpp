// Real EndlessEngine frame-publication workload. No production modifications.
#include <BootstrapForge/CLI/ProjectBenchmarkRegions.hpp>
#define main ExistingOrientationMain
#include "CoordinateFrameOrientationTests.cpp"
#undef main
int main(int argc,char** argv)
{
    try
    {
        Require(argc==2,"body count");
        const std::string_view arg=argv[1];
        Require(arg=="100"||arg=="1000","qualified body count");
        const auto n=std::stoull(std::string(arg));
        auto world=MakeWorld();
        auto config=world.Configuration();
        const Core::Version v2{2,0,0};
        config.Version=ScientificData::DataField<Core::Version>::Known(v2);
        auto budgets=*config.Budgets.Value();
        budgets.MaximumEntityCount=ScientificData::DataField<std::uint64_t>::Known(n+100);
        config.Budgets=ScientificData::DataField<WorldApi::ComputationalBudgets>::Known(budgets);
        Require(world.UpdateConfiguration(v2,config).has_value(),"budget");
        const auto root=world.Descriptor().Identifier,child=MakeId(2);
        Require(world.RegisterCoordinateFrame(ChildFrame(child,root,{3,0,0})).has_value(),"frame");
        for(std::size_t i=0;i<n;++i)Take(world.RegisterBody("benchmark body",Bounds(-1,-1,-1,1,1,1),MatterState()));
        const auto catalog=Take(WorldApi::WorldFieldCatalog::CreateDefault());
        const auto turn=QuarterTurn({0,0,1});
        BootstrapForge::Benchmark::Regions regions;
        const auto commit=regions.Register("commit"),verify=regions.Register("verify");regions.Seal();
        constexpr unsigned steps=32;unsigned shared=0;
        for(unsigned i=0;i<steps;++i)
        {
            const auto source=world.CreateSnapshot();
            const auto update=OrientationUpdate(world,catalog,WorldApi::WorldFieldIdentifier::CoordinateFrameOrientation,
                child,i%2==0?turn:Spatial::UnitQuaternion::Identity());
            Diagnostics::DiagnosticBag diagnostics;
            {
                auto scope=regions.Enter(commit);
                const auto result=world.CommitWorldFieldUpdates(source.Revision(),std::span(&update,1),catalog,{},{},diagnostics);
                Require(result.has_value(),"frame commit");regions.Event();
            }
            {
                auto scope=regions.Enter(verify);
                const auto current=world.CreateSnapshot();
                shared+=current.BodyView().SharesBacking(source.BodyView());
                Require(current.Revision()==source.Revision()+1&&current.BodyView().size()==n&&
                    current.CoordinateFrames().Find(child)->OrientationInParent.NearlyEquals(i%2==0?turn:Spatial::UnitQuaternion::Identity())&&
                    source.CoordinateFrames().Find(child)->OrientationInParent.NearlyEquals(i%2==0?Spatial::UnitQuaternion::Identity():turn),
                    "frame publication/history");
                regions.Event();
            }
        }
        // Only explicitly observed timing/events are reported. No allocator hook
        // is installed in Engine; zero allocation would be misleading.
        BootstrapForge::Benchmark::Result result("verified frame history; bodies="+std::to_string(n)+" steps=32");
        for(const auto [id,name]:std::array<std::pair<std::size_t,const char*>,2>{{{commit,"commit"},{verify,"verify"}}})
        {
            const auto t=regions.Snapshot(id);
            Require(t.visits==steps&&t.events==steps,"region coverage");
            result.Counter(std::string(name)+".visits",t.visits);
            result.Number(std::string(name)+".milliseconds",t.inclusiveMilliseconds);
        }
        result.Counter("bodies",n);result.Counter("sharedPublications",shared);
        std::cout<<result.Serialize()<<'\n';return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
