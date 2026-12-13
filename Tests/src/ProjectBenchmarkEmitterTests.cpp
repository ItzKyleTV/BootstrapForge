#include <BootstrapForge/CLI/ProjectBenchmarkResult.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <limits>
#include <stdexcept>
using BootstrapForge::Benchmark::Result;
using Json=nlohmann::json;
void Check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
template<class F>void Reject(F f)
{
    try{f();}catch(const std::invalid_argument&){return;}catch(const std::length_error&){return;}
    throw std::runtime_error("expected emitter refusal");
}
int main()
{
    try
    {
        const std::string oracle="quote \" slash \\ UTF-8 \xc3\xa9 \xf0\x9f\x8c\x8d";
        Result r(oracle);r.Number("phase.ms",0.12345678901234567);
        r.Counter("bytes",UINT64_MAX);r.Counter("zero",0);r.Number("negativeZero",-0.0);
        const auto raw=r.Serialize();const auto doc=Json::parse(raw);
        Check(doc.at("format")=="project-benchmark-result-v1"&&doc.at("correctness")==oracle,"round trip");
        const auto& m=doc.at("metrics");
        Check(m.at("bytes").is_number_unsigned()&&m.at("bytes").get<std::uint64_t>()==UINT64_MAX,"exact counter");
        Check(m.at("zero")==0&&m.at("negativeZero")==0,"zero");
        Check(m.at("phase.ms").get<double>()==0.12345678901234567,"number round trip");
        Check(raw==r.Serialize(),"deterministic output");
        Reject([&]{r.Counter("bytes",1);});Reject([&]{r.Counter("bad name",1);});
        Reject([&]{r.Counter("negative",-1);});
        Reject([&]{r.Number("bad",-1);});Reject([&]{r.Number("bad",1e16);});
        Reject([&]{r.Number("bad",std::numeric_limits<double>::infinity());});
        Reject([&]{r.Number("bad",std::numeric_limits<double>::quiet_NaN());});
        Reject([]{Result a("");});Reject([]{Result a("a\nb");});Reject([]{Result a(std::string("x\0y",3));});
        Reject([]{Result a("\xc0\xaf");});Reject([]{Result a("\xed\xa0\x80");});
        Reject([]{Result a("\xf4\x90\x80\x80");});Reject([]{Result a("\xe2\x82");});
        Reject([]{Result a(std::string(4097,'x'));});Reject([]{Result a("empty");(void)a.Serialize();});
        Result bound(std::string(4096,'"'));
        for(int i=0;i<16;++i)bound.Counter("metric"+std::to_string(i),UINT64_MAX);
        Check(Json::parse(bound.Serialize()).at("metrics").size()==16,"maximum schema");
        Reject([&]{bound.Counter("too_many",1);});
        std::cout<<"ProjectBenchmarkEmitterTests passed\n";return 0;
    }
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
