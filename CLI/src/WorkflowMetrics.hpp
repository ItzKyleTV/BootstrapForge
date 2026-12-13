// WA-16: opt-in accounting of this translation unit's pinned Reader and log
// observations, plus its explicit BLAKE3 calls. Not kernel disk I/O telemetry.
namespace WorkflowMetrics
{
    using Clock=std::chrono::steady_clock;
    using Count=std::uint64_t;
    struct Row{Count calls=0,bytes=0,firstBytes=0,nanos=0;};
    struct Sample
    {
        Row reads,logs,hashes;
        std::map<std::string,Row> paths;
        bool pathLimit=false;
        static void Add(Row& row,Count bytes,Count ns)
        {
            if(row.calls==0)row.firstBytes=bytes;
            ++row.calls;row.bytes+=bytes;row.nanos+=ns;
        }
        void Read(std::string_view path,Count bytes,Count ns,bool log)
        {
            Add(log?logs:reads,bytes,ns);
            auto key=Lower(std::string(path));
            auto it=paths.find(key);
            if(it==paths.end())
            {
                if(paths.size()>=256){pathLimit=true;return;}
                it=paths.emplace(std::move(key),Row{}).first;
            }
            Add(it->second,bytes,ns);
        }
        Json Report()const
        {
            const auto row=[](const Row& r){return Json{{"calls",r.calls},{"bytes",r.bytes},{"nanoseconds",r.nanos}};};
            Count repeated=0,repeatedBytes=0;
            Json detail=Json::array();
            for(const auto& [path,r]:paths)
            {
                repeated+=r.calls-1;repeatedBytes+=r.bytes-r.firstBytes;
                if(r.calls>1)detail.push_back({{"path",path},{"calls",r.calls},{"bytes",r.bytes},{"repeatedBytes",r.bytes-r.firstBytes}});
            }
            return {{"reader",row(reads)},{"observationLog",row(logs)},{"blake3",row(hashes)},
                {"trackedPaths",paths.size()},{"pathTrackingLimited",pathLimit},{"repeatedPathReads",repeated},
                {"repeatedPathBytes",repeatedBytes},{"repeatedPaths",detail}};
        }
    };
    inline thread_local Sample* active=nullptr;
    struct Scope
    {
        Sample* previous=active;
        explicit Scope(Sample& s){active=&s;}
        ~Scope(){active=previous;}
        Scope(const Scope&)=delete;
    };
    Count Ns(Clock::time_point start)
    {return static_cast<Count>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());}
}
