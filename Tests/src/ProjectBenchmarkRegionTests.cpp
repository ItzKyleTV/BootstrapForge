#include <BootstrapForge/CLI/ProjectBenchmarkRegions.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <type_traits>
#include <vector>
using namespace BootstrapForge::Benchmark;
void Check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
template<class E,class F> void Reject(F f){try{f();}catch(const E&){return;}throw std::runtime_error("expected refusal");}
struct Upstream final:std::pmr::memory_resource
{
    unsigned allocations=0,deallocations=0;std::uint64_t bytes=0;bool fail=false;
    void* do_allocate(std::size_t n,std::size_t a) override
    {
        if(fail)throw std::bad_alloc{};
        auto* p=std::pmr::new_delete_resource()->allocate(n,a);++allocations;bytes+=n;return p;
    }
    void do_deallocate(void* p,std::size_t n,std::size_t a) override
    {++deallocations;std::pmr::new_delete_resource()->deallocate(p,n,a);}
    bool do_is_equal(const std::pmr::memory_resource& r)const noexcept override{return &r==this;}
};
int main()
{
    try
    {
        static_assert(!std::is_copy_constructible_v<Regions>);
        static_assert(!std::is_move_constructible_v<Regions::Scope>);
        static_assert(!std::is_copy_constructible_v<RegionMemoryResource>);
        Regions r;const auto outer=r.Register("frame"),inner=r.Register("scratch");
        Reject<std::invalid_argument>([&]{r.Register("frame");});
        Reject<std::invalid_argument>([&]{r.Register("bad name");});
        Reject<std::logic_error>([&]{auto s=r.Enter(outer);});
        r.Seal();Reject<std::logic_error>([&]{r.Register("late");});
        Reject<std::logic_error>([&]{r.Event();});
        Reject<std::logic_error>([&]{r.Allocation(1);});
        Upstream up;RegionMemoryResource resource(r,up);
        {
            auto a=r.Enter(outer);r.Event(5);r.Allocation(7);
            Reject<std::logic_error>([&]{auto s=r.Enter(outer);});
            Reject<std::logic_error>([&]{(void)r.Snapshot(outer);});
            {
                auto b=r.Enter(inner);r.Event(9);
                void* p=resource.allocate(256,64);resource.deallocate(p,256,64);
                up.fail=true;Reject<std::bad_alloc>([&]{(void)resource.allocate(128,64);});up.fail=false;
            }
            r.Event(3);
        }
        const auto a=r.Snapshot(outer),b=r.Snapshot(inner);
        Check(a.visits==1&&a.events==8&&a.allocationCalls==1&&a.allocationBytes==7,"exclusive outer");
        Check(b.visits==1&&b.events==9&&b.allocationCalls==1&&b.allocationBytes==256,"exclusive inner");
        Check(a.inclusiveMilliseconds>=a.exclusiveMilliseconds&&b.inclusiveMilliseconds==b.exclusiveMilliseconds,"timing semantics");
        Check(std::abs(a.inclusiveMilliseconds-a.exclusiveMilliseconds-b.inclusiveMilliseconds)<1e-9,"nested subtraction");
        Check(up.allocations==1&&up.deallocations==1&&up.bytes==256,"upstream exact");
        Reject<std::logic_error>([&]{(void)resource.allocate(32,alignof(int));});
        Check(up.allocations==1&&up.deallocations==1,"reject inactive hook before upstream");
        try{auto s=r.Enter(inner);r.Event(1);throw std::runtime_error("unwind");}catch(const std::runtime_error&){}
        Check(r.Snapshot(inner).visits==2&&r.Snapshot(inner).events==10,"RAII unwind");
        bool wrong=false;std::thread other([&]{try{r.Event(1);}catch(const std::logic_error&){wrong=true;}});other.join();
        Check(wrong,"thread confinement");
        Result result("verified regions");r.Emit(result,outer);r.Emit(result,inner);
        const auto raw=result.Serialize();const auto j=nlohmann::json::parse(raw);
        Check(j.at("metrics").size()==12&&j.at("metrics").at("frame.allocationBytes")==7,"existing emitter");
        Reject<std::invalid_argument>([&]{r.Emit(result,outer);});Check(result.Serialize()==raw,"transactional duplicate emission");
        Result full("bound");for(unsigned i=0;i<12;++i)full.Counter("m"+std::to_string(i),i);
        const auto prior=full.Serialize();Reject<std::length_error>([&]{r.Emit(full,outer);});Check(full.Serialize()==prior,"transactional capacity refusal");
        Regions max;for(unsigned i=0;i<Regions::Capacity;++i)max.Register("r"+std::to_string(i));
        Reject<std::length_error>([&]{max.Register("extra");});max.Seal();
        auto nest=[&](auto&& self,unsigned i)->void{if(i==Regions::Depth)return;auto s=max.Enter(i);self(self,i+1);};
        nest(nest,0);for(unsigned i=0;i<Regions::Capacity;++i)Check(max.Snapshot(i).visits==1,"bounded nesting");
        Regions exact;auto id=exact.Register("exact");exact.Seal();
        {auto s=exact.Enter(id);exact.Allocation(UINT64_MAX);exact.Event(UINT64_MAX);}
        Check(exact.Snapshot(id).allocationBytes==UINT64_MAX&&exact.Snapshot(id).events==UINT64_MAX,"uint64 exact");
        {auto s=exact.Enter(id);Reject<std::overflow_error>([&]{exact.Allocation(1);});}
        Reject<std::logic_error>([&]{(void)exact.Snapshot(id);});
        Regions rollback;auto rid=rollback.Register("rollback");rollback.Seal();
        Upstream rup;RegionMemoryResource rr(rollback,rup);
        {auto s=rollback.Enter(rid);rollback.Allocation(UINT64_MAX);
         Reject<std::overflow_error>([&]{(void)rr.allocate(16,alignof(int));});}
        Check(rup.allocations==1&&rup.deallocations==1,"rollback on counter overflow");
        Reject<std::logic_error>([&]{(void)rollback.Snapshot(rid);});
        Regions events;auto e=events.Register("event");events.Seal();
        {auto s=events.Enter(e);events.Event(UINT64_MAX);Reject<std::overflow_error>([&]{events.Event(1);});}
        Reject<std::logic_error>([&]{(void)events.Snapshot(e);});
        std::cout<<"ProjectBenchmarkRegionTests passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
