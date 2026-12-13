// Explicit hardware-only GPU qualification workload. Never substitutes WARP.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdint>
#include <iostream>
#include <array>
#include <string>
#include <string_view>
using Microsoft::WRL::ComPtr;
int wmain(int argc,wchar_t** argv)
{
    const std::wstring_view mode=argc>1?argv[1]:L"root";
    if(mode==L"child"||mode==L"child-after-root"||mode==L"two-children-after-root")
    {
        std::array<wchar_t,32768> path{};
        const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        if(!n||n>=path.size())return 50;
        std::wstring command=L"\""+std::wstring(path.data(),n)+L"\" leaf";
        STARTUPINFOW si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;
        si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION p{};
        if(!CreateProcessW(path.data(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&p))return 51;
        CloseHandle(p.hThread);
        if(mode==L"two-children-after-root")
        {
            command=L"\""+std::wstring(path.data(),n)+L"\" leaf";
            PROCESS_INFORMATION second{};
            if(!CreateProcessW(path.data(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&second))
            {CloseHandle(p.hProcess);return 54;}
            CloseHandle(second.hThread);Sleep(100);CloseHandle(second.hProcess);CloseHandle(p.hProcess);return 0;
        }
        if(mode==L"child-after-root"){Sleep(100);CloseHandle(p.hProcess);return 0;}
        DWORD code=52;
        if(WaitForSingleObject(p.hProcess,10000)==WAIT_OBJECT_0)GetExitCodeProcess(p.hProcess,&code);
        CloseHandle(p.hProcess);return static_cast<int>(code);
    }
    if(mode!=L"root"&&mode!=L"leaf")return 53;
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> ctx;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&ctx)))return 40;
    ComPtr<IDXGIDevice> dx;ComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC desc{};
    if(FAILED(device.As(&dx))||FAILED(dx->GetAdapter(&adapter))||FAILED(adapter->GetDesc(&desc)))return 41;
    D3D11_TEXTURE2D_DESC td{};td.Width=4096;td.Height=4096;td.MipLevels=1;td.ArraySize=1;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> image;ComPtr<ID3D11RenderTargetView> view;
    if(FAILED(device->CreateTexture2D(&td,nullptr,&image))||FAILED(device->CreateRenderTargetView(image.Get(),nullptr,&view)))return 42;
    td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;td.Width=td.Height=1;
    ComPtr<ID3D11Texture2D> readback;if(FAILED(device->CreateTexture2D(&td,nullptr,&readback)))return 43;
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};ComPtr<ID3D11Query> done;
    if(FAILED(device->CreateQuery(&qd,&done)))return 44;
    // Keep the live context visible for multiple sampling intervals.
    const auto until=GetTickCount64()+2400;
    unsigned batches=0;
    do{
        for(unsigned i=0;i<16;++i){const float color[]={float(i&1),0.f,1.f,1.f};ctx->ClearRenderTargetView(view.Get(),color);}
        ctx->End(done.Get());ctx->Flush();
        const auto deadline=GetTickCount64()+2000;
        HRESULT hr;
        while((hr=ctx->GetData(done.Get(),nullptr,0,0))==S_FALSE){if(GetTickCount64()>deadline)return 45;Sleep(1);}
        if(FAILED(hr))return 46;++batches;
    }while(GetTickCount64()<until);
    D3D11_BOX box{0,0,0,1,1,1};ctx->CopySubresourceRegion(readback.Get(),0,0,0,0,image.Get(),0,&box);
    D3D11_MAPPED_SUBRESOURCE m{};if(FAILED(ctx->Map(readback.Get(),0,D3D11_MAP_READ,0,&m)))return 47;
    const auto pixel=*static_cast<const std::uint32_t*>(m.pData);ctx->Unmap(readback.Get(),0);
    if(pixel!=0xffff00ffu||!batches)return 48;
    // Stable output for paired correctness; adapter metadata is observed separately.
    std::cout<<"verified GPU hardware clear/readback\n";return 0;
}
