#pragma once
// Explicit, thread-confined region accounting. No global allocation interception.
#include "ProjectBenchmarkResult.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <memory_resource>
#include <thread>
#include <utility>

namespace BootstrapForge::Benchmark
{
    class Regions final
    {
    public:
        static constexpr std::size_t Capacity=16,Depth=16;
        using Id=std::size_t;
        struct Totals
        {
            std::uint64_t visits=0,allocationCalls=0,allocationBytes=0,events=0;
            double inclusiveMilliseconds=0,exclusiveMilliseconds=0;
        };
    private:
        friend class RegionMemoryResource;
        using Clock=std::chrono::steady_clock;
        struct Definition {std::array<char,33> name{};Totals totals{};};
        struct Frame {Id id{};Clock::time_point start{};Clock::duration children{};};
        std::array<Definition,Capacity> regions_{};
        std::array<Frame,Depth> stack_{};
        std::size_t count_=0,depth_=0;
        bool sealed_=false,failed_=false;
        std::thread::id owner_=std::this_thread::get_id();
        void Owner() const {if(std::this_thread::get_id()!=owner_)throw std::logic_error("region owner thread");}
        void Ready() const {Owner();if(failed_)throw std::logic_error("region accounting invalid");}
        static bool Fits(std::uint64_t a,std::uint64_t b) noexcept{return b<=UINT64_MAX-a;}
        void Active() const {Ready();if(!depth_)throw std::logic_error("region hook outside scope");}
        void Add(std::uint64_t Totals::*field,std::uint64_t amount)
        {
            Ready();
            if(!depth_)throw std::logic_error("region hook outside scope");
            auto& value=regions_[stack_[depth_-1].id].totals.*field;
            if(!Fits(value,amount)){failed_=true;throw std::overflow_error("region counter overflow");}
            value+=amount;
        }
        void Close(std::size_t level) noexcept
        {
            // A guard must be destroyed on its owning thread before Regions.
            // Wrong-thread destruction is a programming error; do not race on state.
            if(std::this_thread::get_id()!=owner_)std::terminate();
            if(depth_!=level){failed_=true;return;}
            const auto end=Clock::now();
            const auto frame=stack_[--depth_];
            const auto elapsed=end-frame.start;
            if(elapsed<frame.children){failed_=true;return;}
            auto& t=regions_[frame.id].totals;
            const auto inclusive=t.inclusiveMilliseconds+std::chrono::duration<double,std::milli>(elapsed).count();
            const auto exclusive=t.exclusiveMilliseconds+std::chrono::duration<double,std::milli>(elapsed-frame.children).count();
            if(!std::isfinite(inclusive)||!std::isfinite(exclusive)||inclusive>1e15||exclusive>1e15||!Fits(t.visits,1))
            {failed_=true;return;}
            if(depth_)
            {
                auto& p=stack_[depth_-1].children;
                if(elapsed>Clock::duration::max()-p){failed_=true;return;}
                p+=elapsed;
            }
            ++t.visits;t.inclusiveMilliseconds=inclusive;t.exclusiveMilliseconds=exclusive;
        }
    public:
        Regions()=default;
        Regions(const Regions&)=delete;Regions& operator=(const Regions&)=delete;
        Regions(Regions&&)=delete;Regions& operator=(Regions&&)=delete;
        ~Regions(){if(depth_)std::terminate();}
        Id Register(std::string_view name)
        {
            Ready();
            if(sealed_)throw std::logic_error("region registry sealed");
            if(name.empty()||name.size()>32||name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=name.npos)
                throw std::invalid_argument("region name");
            for(Id i=0;i<count_;++i)if(name==regions_[i].name.data())throw std::invalid_argument("duplicate region");
            if(count_==Capacity)throw std::length_error("region registry capacity");
            std::copy(name.begin(),name.end(),regions_[count_].name.begin());return count_++;
        }
        void Seal(){Ready();if(!count_)throw std::logic_error("empty region registry");sealed_=true;}
        class Scope final
        {
            Regions& owner_;std::size_t level_;
            friend class Regions;
            Scope(Regions& r,std::size_t level) noexcept:owner_(r),level_(level){}
        public:
            Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;
            Scope(Scope&&)=delete;Scope& operator=(Scope&&)=delete;
            ~Scope(){owner_.Close(level_);}
        };
        [[nodiscard]] Scope Enter(Id id)
        {
            Ready();
            if(!sealed_||id>=count_)throw std::logic_error("region not registered/sealed");
            if(depth_==Depth)throw std::length_error("region nesting depth");
            // Recursive activation of the same ID would double count inclusive time.
            for(std::size_t i=0;i<depth_;++i)if(stack_[i].id==id)throw std::logic_error("recursive region");
            stack_[depth_++]={id,Clock::now(),{}};
            return Scope(*this,depth_);
        }
        // Counters are EXCLUSIVE (innermost region). Allocation bytes represent
        // successful requested bytes, not live bytes, allocator overhead or RSS.
        void Allocation(std::uint64_t bytes)
        {
            Active();
            auto& t=regions_[stack_[depth_-1].id].totals;
            if(!Fits(t.allocationCalls,1)||!Fits(t.allocationBytes,bytes))
            {failed_=true;throw std::overflow_error("region allocation overflow");}
            ++t.allocationCalls;t.allocationBytes+=bytes;
        }
        void Event(std::uint64_t count=1){Add(&Totals::events,count);}
        [[nodiscard]] Totals Snapshot(Id id) const
        {
            Ready();if(!sealed_||depth_||id>=count_)throw std::logic_error("region snapshot requires quiescence");
            return regions_[id].totals;
        }
        // Six scalar metrics; existing Result has a 16-metric cap. Select
        // regions explicitly, do not silently truncate or change the wire format.
        void Emit(Result& result,Id id) const
        {
            const auto t=Snapshot(id);const std::string prefix(regions_[id].name.data());
            Result staged=result;
            staged.Counter(prefix+".visits",t.visits);
            staged.Counter(prefix+".allocationCalls",t.allocationCalls);
            staged.Counter(prefix+".allocationBytes",t.allocationBytes);
            staged.Counter(prefix+".events",t.events);
            staged.Number(prefix+".inclusiveMilliseconds",t.inclusiveMilliseconds);
            staged.Number(prefix+".exclusiveMilliseconds",t.exclusiveMilliseconds);
            result=std::move(staged);
        }
    };
    // Explicit PMR adapter: accounting only successful allocations routed
    // through this instance, deallocation not counted. Resources and Regions
    // must outlive clients; all calls (including deallocation) are thread confined.
    class RegionMemoryResource final:public std::pmr::memory_resource
    {
        Regions& regions_;std::pmr::memory_resource& upstream_;
        void* do_allocate(std::size_t bytes,std::size_t alignment) override
        {
            regions_.Active();
            void* p=upstream_.allocate(bytes,alignment);
            try{regions_.Allocation(bytes);}catch(...){upstream_.deallocate(p,bytes,alignment);throw;}
            return p;
        }
        void do_deallocate(void* p,std::size_t bytes,std::size_t alignment) override{regions_.Owner();upstream_.deallocate(p,bytes,alignment);}
        bool do_is_equal(const std::pmr::memory_resource& r) const noexcept override{return this==&r;}
    public:
        RegionMemoryResource(Regions& regions,std::pmr::memory_resource& upstream):regions_(regions),upstream_(upstream){}
        RegionMemoryResource(const RegionMemoryResource&)=delete;RegionMemoryResource& operator=(const RegionMemoryResource&)=delete;
    };
}
