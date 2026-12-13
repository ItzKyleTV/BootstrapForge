#pragma once
// Standalone C++23 result emitter for trusted benchmark workloads.
// No BootstrapForge library, JSON dependency, instrumentation or global state.
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace BootstrapForge::Benchmark
{
    class Result final
    {
        using Value=std::variant<std::uint64_t,double>;
        std::string correctness_;
        std::map<std::string,Value,std::less<>> metrics_;

        static bool ValidText(std::string_view s) noexcept
        {
            if(s.empty()||s.size()>4096)return false;
            for(std::size_t i=0;i<s.size();)
            {
                const auto a=static_cast<unsigned char>(s[i++]);
                if(a<0x20||a==0x7f)return false;
                if(a<0x80)continue;
                unsigned tails=0,cp=0,min=0;
                if(a>=0xc2&&a<=0xdf){tails=1;cp=a&0x1f;min=0x80;}
                else if(a>=0xe0&&a<=0xef){tails=2;cp=a&0x0f;min=0x800;}
                else if(a>=0xf0&&a<=0xf4){tails=3;cp=a&0x07;min=0x10000;}
                else return false;
                if(tails>s.size()-i)return false;
                for(unsigned j=0;j<tails;++j)
                {
                    const auto b=static_cast<unsigned char>(s[i++]);
                    if((b&0xc0)!=0x80)return false;
                    cp=(cp<<6)|(b&0x3f);
                }
                if(cp<min||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))return false;
            }
            return true;
        }
        static void Quote(std::string& out,std::string_view s)
        {
            out+='"';
            for(char c:s)
            {
                if(c=='"'||c=='\\')out+='\\';
                out+=c;
            }
            out+='"';
        }
        void Add(std::string_view name,Value value)
        {
            if(name.empty()||name.size()>64||name.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")!=name.npos)
                throw std::invalid_argument("invalid benchmark metric name");
            if(metrics_.contains(name))throw std::invalid_argument("duplicate benchmark metric");
            if(metrics_.size()>=16)throw std::length_error("benchmark metric limit");
            metrics_.emplace(std::string(name),value);
        }
    public:
        explicit Result(std::string_view correctness)
        {
            if(!ValidText(correctness))throw std::invalid_argument("invalid benchmark correctness text");
            correctness_=correctness;
        }
        template<std::integral T> requires (!std::same_as<T,bool> && sizeof(T)<=sizeof(std::uint64_t))
        void Counter(std::string_view name,T value)
        {
            if constexpr(std::signed_integral<T>)
                if(value<0)throw std::invalid_argument("negative benchmark counter");
            Add(name,static_cast<std::uint64_t>(value));
        }
        void Number(std::string_view name,double value)
        {
            if(!std::isfinite(value)||value<0||value>1e15)
                throw std::invalid_argument("benchmark number outside finite nonnegative range");
            Add(name,value==0?0.0:value);
        }
        [[nodiscard]] std::string Serialize() const
        {
            if(metrics_.empty())throw std::invalid_argument("benchmark metrics required");
            std::string out="{\"format\":\"project-benchmark-result-v1\",\"correctness\":";
            Quote(out,correctness_);out+=",\"metrics\":{";
            bool first=true;
            for(const auto& [name,value]:metrics_)
            {
                if(!first)out+=',';
                first=false;Quote(out,name);out+=':';
                char buf[64];
                std::to_chars_result written;
                if(const auto* n=std::get_if<std::uint64_t>(&value))
                    written=std::to_chars(buf,buf+sizeof(buf),*n);
                else
                    written=std::to_chars(buf,buf+sizeof(buf),std::get<double>(value),
                        std::chars_format::general,std::numeric_limits<double>::max_digits10);
                if(written.ec!=std::errc{})throw std::runtime_error("benchmark number serialization");
                out.append(buf,written.ptr);
            }
            out+="}}";
            if(out.size()>64*1024)throw std::length_error("benchmark result byte limit");
            return out;
        }
    };
}
