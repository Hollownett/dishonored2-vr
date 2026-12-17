// v1740: d3d_compile round trip (miss, then hit) and cold-compile time of each shader kind. Build: cl /std:c++17 /EHsc tests\shader_cache_check.cpp d3dcompiler.lib
#include "../src/shader_cache.hpp"
#include <chrono>
#include <cstdio>
using namespace d2vr;
int main() {
    const std::wstring d=(std::filesystem::temp_directory_path()/L"d2vr-shader-cache-check").wstring();
    std::error_code ec;std::filesystem::remove_all(d,ec);shader_cache::dir()=d;
    const char src[]="float4 PS(float4 p:SV_Position):SV_Target{return p*0.5;}float4 VS(uint i:SV_VertexID):SV_Position{return float4(i,0,0,1);}";
    for(const char* e:{"PS","VS"}) for(int pass=0;pass<2;++pass) {
        ID3DBlob* b=nullptr;const auto t0=std::chrono::steady_clock::now();
        const HRESULT r=shader_cache::d3d_compile(src,sizeof src-1,"check",nullptr,nullptr,e,e[0]=='P'?"ps_5_0":"vs_5_0",0,0,&b,nullptr);
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
        std::printf("%s pass %d hr=%08lx %.2f ms hits=%llu misses=%llu\n",e,pass,r,ms,(unsigned long long)shader_cache::hits(),(unsigned long long)shader_cache::misses());
        if(FAILED(r)||!b) return 1;b->Release();
    }
    if(shader_cache::hits()!=2||shader_cache::misses()!=2) {std::puts("FAIL");return 1;}
    std::puts("PASS");return 0;
}
