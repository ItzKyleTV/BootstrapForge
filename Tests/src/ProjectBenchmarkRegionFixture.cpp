// Engine-like deterministic body update and scratch reduction.
// Same workload and independent upstream oracle in both control/profile modes.
#include <BootstrapForge/CLI/ProjectBenchmarkRegions.hpp>
#include <iostream>
#include <vector>
#include <string_view>
#include <cstdlib>
using namespace BootstrapForge::Benchmark;
struct Counted final:std::pmr::memory_resource
{
    std::uint64_t calls=0,bytes=0,frees=0;
    void* do_allocate(std::size_t n,std::size_t a) override
    {
        auto* p=std::pmr::new_delete_resource()->allocate(n,a);++calls;bytes+=n;return p;
    }
    void do_deallocate(void* p,std::size_t n,std::size_t a) override
    {++frees;std::pmr::new_delete_resource()->deallocate(p,n,a);}
    bool do_is_equal(const std::pmr::memory_resource& r)const noexcept override{return &r==this;}
};
int main(int argc,char** argv)
{
    try
    {
        constexpr unsigned bodies=4096,steps=256;
        const std::string_view mode=argc==2?argv[1]:"profile";
        if(mode!="profile"&&mode!="control")return 2;
        const bool enabled=mode=="profile";
        struct Body{std::uint64_t x,v;};
        std::vector<Body> state(bodies);
        for(unsigned i=0;i<bodies;++i)state[i]={i,1+i%7};
        Regions regions;const auto frame=regions.Register("frame"),scratch=regions.Register("scratch");regions.Seal();
        Counted upstream;RegionMemoryResource instrumented(regions,upstream);
        std::pmr::memory_resource* resource=enabled?static_cast<std::pmr::memory_resource*>(&instrumented):&upstream;
        std::uint64_t checksum=0;
        const auto advance=[&]()
        {
            for(auto& b:state)b.x+=b.v;
            if(enabled)regions.Event(bodies);
        };
        const auto reduce=[&]()
        {
            // One explicit successful allocation per scratch visit; no global hooks.
            auto* data=static_cast<std::uint64_t*>(resource->allocate(bodies*sizeof(std::uint64_t),alignof(std::uint64_t)));
            for(unsigned i=0;i<bodies;++i)data[i]=state[i].x;
            for(unsigned i=0;i<bodies;++i)checksum+=data[i];
            resource->deallocate(data,bodies*sizeof(std::uint64_t),alignof(std::uint64_t));
            if(enabled)regions.Event(bodies);
        };
        const auto start=std::chrono::steady_clock::now();
        for(unsigned step=0;step<steps;++step)
        {
            if(enabled){auto a=regions.Enter(frame);advance();{auto b=regions.Enter(scratch);reduce();}}
            else{advance();reduce();}
        }
        const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        std::uint64_t expected=0;
        for(unsigned i=0;i<bodies;++i)
        {
            const auto v=1+i%7;
            if(state[i].x!=i+steps*v||state[i].v!=v)return 3;
            expected+=std::uint64_t(i)*steps+std::uint64_t(v)*steps*(steps+1)/2;
        }
        if(checksum!=expected||upstream.calls!=steps||upstream.frees!=steps||upstream.bytes!=std::uint64_t(steps)*bodies*8)return 4;
        Result result("verified body update and reduction checksum="+std::to_string(checksum));
        result.Counter("upstreamCalls",upstream.calls);result.Counter("upstreamBytes",upstream.bytes);
        result.Number("workloadMilliseconds",elapsed);
        if(enabled)
        {
            const auto a=regions.Snapshot(frame),b=regions.Snapshot(scratch);
            if(a.visits!=steps||b.visits!=steps||a.events!=std::uint64_t(bodies)*steps||b.events!=a.events||
                a.allocationCalls||a.allocationBytes||b.allocationCalls!=upstream.calls||b.allocationBytes!=upstream.bytes)return 5;
            regions.Emit(result,frame);regions.Emit(result,scratch);
        }
        std::cout<<result.Serialize()<<'\n';return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
