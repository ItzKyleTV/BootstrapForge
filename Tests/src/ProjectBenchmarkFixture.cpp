#define NOMINMAX
#include <Windows.h>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <string>
#include <array>
#include <vector>
#include <BootstrapForge/CLI/ProjectBenchmarkResult.hpp>
namespace
{
    HANDLE Spawn(std::wstring_view args)
    {
        std::array<wchar_t,32768> path{};
        const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        if(!n||n>=path.size())return nullptr;
        std::wstring command=L"\""+std::wstring(path.data(),n)+L"\" "+std::wstring(args);
        STARTUPINFOW si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;
        si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION p{};
        if(!CreateProcessW(path.data(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&p))return nullptr;
        CloseHandle(p.hThread);return p.hProcess;
    }
    int Wait(HANDLE p)
    {
        if(!p)return 30;
        DWORD code=31;
        if(WaitForSingleObject(p,INFINITE)==WAIT_OBJECT_0)GetExitCodeProcess(p,&code);
        CloseHandle(p);return static_cast<int>(code);
    }
}
int wmain(int argc,wchar_t** argv)
{
    const auto mode=argc>1?std::wstring_view(argv[1]):L"ok";
    if(mode==L"profile-cycles")return Wait(Spawn(L"profile-cycles-leaf"));
    if(mode==L"profile-sleep")return Wait(Spawn(L"profile-sleep-leaf"));
    if(mode==L"profile-sleep-leaf"){Sleep(250);std::cout<<"verified cycles fixture\n";return 0;}
    if(mode==L"profile-cycles-leaf")
    {
        const auto until=GetTickCount64()+250;
        volatile std::uint64_t value=1;
        do{for(unsigned i=0;i<4096;++i)value=value*1664525u+1013904223u;}while(GetTickCount64()<until);
        std::cout<<"verified cycles fixture\n";return value==0?43:0;
    }
    if(mode==L"profile-io")return Wait(Spawn(L"profile-io-leaf"));
    if(mode==L"profile-io-leaf")
    {
        // This fixture is run only in a dedicated disposable test directory.
        HANDLE in=CreateFileW(L"profile-input.bin",GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(in==INVALID_HANDLE_VALUE)return 40;
        HANDLE out=CreateFileW(L"profile-output.bin",GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(out==INVALID_HANDLE_VALUE){CloseHandle(in);return 41;}
        std::array<char,65536> block{};unsigned total=0;
        for(unsigned i=0;i<16;++i)
        {
            DWORD got=0,written=0;
            if(!ReadFile(in,block.data(),static_cast<DWORD>(block.size()),&got,nullptr)||got!=block.size()||
                !WriteFile(out,block.data(),got,&written,nullptr)||written!=got)
            {CloseHandle(in);CloseHandle(out);return 42;}
            total+=written;
        }
        CloseHandle(in);CloseHandle(out);
        Sleep(100);std::cout<<"verified profile copy "<<total<<"\n";return 0;
    }
    if(mode==L"tree-root-exits")
    {
        auto p=Spawn(L"tree-leaf");if(!p)return 30;CloseHandle(p);return 0;
    }
    if(mode==L"tree-root-waits")return Wait(Spawn(L"tree-middle"));
    if(mode==L"tree-middle")return Wait(Spawn(L"tree-leaf"));
    if(mode==L"tree-leaf")
    {
        // Commit and touch memory, and consume some actual CPU in the leaf.
        std::vector<unsigned char> bytes(8*1024*1024,1);
        const auto start=GetTickCount64();volatile std::uint64_t checksum=0;
        while(GetTickCount64()-start<30)
            for(std::size_t i=0;i<bytes.size();i+=4096)checksum=checksum+bytes[i];
        Sleep(100);std::cout<<"verified tree result\n";return checksum?0:32;
    }
    if(mode==L"tree-root-overflow")
    {
        auto p=Spawn(L"tree-overflow-leaf");if(!p)return 30;CloseHandle(p);return 0;
    }
    if(mode==L"tree-overflow-leaf")
    {
        Sleep(40);for(unsigned i=0;i<300000;++i)std::cout<<"12345678";return 0;
    }
    if(mode==L"tree-root-fail")
    {
        auto p=Spawn(L"tree-failing-leaf");if(!p)return 30;CloseHandle(p);return 0;
    }
    if(mode==L"tree-failing-leaf"){Sleep(80);std::cout<<"verified tree result\n";return 9;}
    if(mode==L"tree-many")
    {
        for(unsigned i=0;i<5;++i){const auto code=Wait(Spawn(L"tree-quiet"));if(code)return code;}
        std::cout<<"verified tree result\n";return 0;
    }
    if(mode==L"tree-quiet"){Sleep(40);return 0;}
    if(mode==L"tree-timeout")
    {
        if(argc!=3)return 33;
        auto p=Spawn(L"tree-timeout-leaf \""+std::wstring(argv[2])+L"\"");
        if(!p)return 30;CloseHandle(p);return 0;
    }
    if(mode==L"tree-timeout-leaf")
    {
        if(argc!=3)return 33;
        {std::ofstream f{std::filesystem::path(argv[2])};f<<GetCurrentProcessId();if(!f)return 34;}
        Sleep(4000);std::cout<<"verified tree result\n";return 0;
    }
    if(mode.starts_with(L"structured"))
    {
        if(argc!=5||std::wstring_view(argv[3])!=L"true"||std::wstring_view(argv[4])!=L"typed arg")return 16;
        const auto size=std::wstring_view(argv[2]);
        if(size!=L"100"&&size!=L"200")return 17;
        if(mode==L"structured-emitter"||mode==L"structured-mark"||mode==L"structured-late-fail"||mode==L"structured-sweep-regression")
        {
            if(mode==L"structured-mark")
            {
                std::ofstream f{"pb02-fixture/sweep-marker.txt",std::ios::app};
                f<<"launched";if(!f)return 20;
            }
            if(mode==L"structured-late-fail"&&size==L"200")return 19;
#ifdef BF_BENCH_ALTERNATE
            if(mode==L"structured-sweep-regression"&&size==L"200")Sleep(100);
#endif
            BootstrapForge::Benchmark::Result result("oracle");
#ifdef BF_BENCH_ALTERNATE
            result.Counter("allocationBytes",size==L"100"?9007199254740993ULL:200ULL);
            result.Number("elapsedMs",0.125);
#else
            result.Counter("allocationBytes",size==L"100"?UINT64_MAX:400ULL);
            result.Number("elapsedMs",0.25);
#endif
            std::cout<<result.Serialize()<<'\n';return 0;
        }
        if(mode==L"structured-duplicate")
        {
            std::cout<<"{\"format\":\"project-benchmark-result-v1\",\"correctness\":\"oracle\",\"correctness\":\"oracle\",\"metrics\":{}}\n";return 0;
        }
        if(mode==L"structured-malformed"){std::cout<<"{";return 0;}
        if(mode==L"structured-mutate")
        {
            std::ofstream f{"pb02-fixture/input.txt",std::ios::app};
            f<<"changed";if(!f)return 18;
        }
        std::cout<<"{\"format\":\"project-benchmark-result-v1\",\"correctness\":\""
                 <<(mode==L"structured-wrong"?"wrong":"oracle")<<"\",\"metrics\":{";
        if(mode==L"structured-missing"){std::cout<<"}}\n";return 0;}
        std::cout<<"\"allocationBytes\":";
        if(mode==L"structured-zero")
        {
#ifdef BF_BENCH_ALTERNATE
            std::cout<<"1";
#else
            std::cout<<"0";
#endif
        }
        else if(mode==L"structured-negative")std::cout<<"-1";
        else if(mode==L"structured-fraction")std::cout<<"1.5";
        else if(mode==L"structured-overflow")std::cout<<"18446744073709551616";
        else
        {
#ifdef BF_BENCH_ALTERNATE
            std::cout<<(size==L"100"?"9007199254740993":"200");
#else
            std::cout<<(size==L"100"?"18446744073709551615":"400");
#endif
        }
        std::cout<<",\"elapsedMs\":";
        if(mode==L"structured-infinite")std::cout<<"1e999";
        else
        {
#ifdef BF_BENCH_ALTERNATE
            std::cout<<"0.125";
#else
            std::cout<<"0.25";
#endif
        }
        if(mode==L"structured-extra")std::cout<<",\"unexpected\":1";
        std::cout<<"}}\n";
        return 0;
    }
    if(mode==L"fail")return 5;
    if(mode==L"timeout"){Sleep(3000);return 0;}
    if(mode==L"timeout-marker")
    {
        if(argc!=3)return 10;
        {std::ofstream file{std::filesystem::path(argv[2])};
         file<<GetCurrentProcessId();if(!file)return 11;}
        Sleep(3000);return 0;
    }
    if(mode==L"gone")
    {
        if(argc!=3)return 10;
        DWORD pid=0;
        {std::ifstream file{std::filesystem::path(argv[2])};if(!(file>>pid)||!pid)return 12;}
        HANDLE process=OpenProcess(SYNCHRONIZE,FALSE,pid);
        if(!process){if(GetLastError()!=ERROR_INVALID_PARAMETER)return 13;}
        else
        {
            const bool gone=WaitForSingleObject(process,0)==WAIT_OBJECT_0;
            CloseHandle(process);if(!gone)return 14;
        }
    }
    if(mode==L"empty")return 0;
    if(mode==L"overflow"){for(unsigned i=0;i<300000;++i)std::cout<<"12345678";return 0;}
    if(mode==L"quote")
    {
        if(argc!=5||std::wstring_view(argv[2])!=L"a b"||
            std::wstring_view(argv[3])!=L"x\"y"||std::wstring_view(argv[4])!=L"tail\\")return 9;
    }
#ifdef BF_BENCH_ALTERNATE
    if(mode==L"mismatch"){std::cout<<"different\n";return 0;}
    if(mode==L"slow")Sleep(100);
#endif
    std::cerr<<"fixture diagnostic\n";
    std::cout<<"verified fixture result\n";
    return 0;
}
