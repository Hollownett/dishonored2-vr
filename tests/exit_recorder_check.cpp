// Lab for src/exit_recorder.hpp: children that end in every way there is. The record names the way, the code, the mask and a frame of the child,
// the process still ends with its own exit code, at once, and a child that faults is not kept alive.
#include <windows.h>
#include <intrin.h>
#include "../src/exit_recorder.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
namespace fs=std::filesystem;
static int failures=0;
static void require(bool ok,const std::string& what) {if(!ok) {std::printf("FAIL %s\n",what.c_str());++failures;}}
static unsigned mask_two() noexcept {return 2;}
static int child(const std::string& how,const fs::path& dir) {
    if(MH_Initialize()!=MH_OK || !d2vr::ExitRecorder::install(dir.c_str(),&mask_two,"vTEST")) return 99;
    if(how=="exitprocess") ExitProcess(7);
    if(how=="exit") std::exit(8);
    if(how=="terminate") TerminateProcess(GetCurrentProcess(),9);
    if(how=="thread") {CloseHandle(CreateThread(nullptr,0,[](void*)->DWORD {ExitProcess(10);},nullptr,0,nullptr));Sleep(5000);return 98;}
    if(how=="other") {   // ending another process is not this one's exit
        STARTUPINFOW si{sizeof si};PROCESS_INFORMATION pi{};wchar_t cmd[]=L"cmd.exe /c ping -n 20 127.0.0.1";
        if(!CreateProcessW(nullptr,cmd,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)) return 97;
        TerminateProcess(pi.hProcess,1);WaitForSingleObject(pi.hProcess,5000);if(d2vr::ExitRecorder::records()) return 96;
        return 11;
    }
    return 95;
}
int main(int argc,char** argv) {
    if(argc>2) return child(argv[1],argv[2]);
    wchar_t self[MAX_PATH];GetModuleFileNameW(nullptr,self,MAX_PATH);
    const fs::path dir=fs::absolute("build/exit-recorder-check");fs::remove_all(dir);fs::create_directories(dir);
    struct Case {const char* how;DWORD code;const char* via;};
    for(const Case c:{Case{"exitprocess",7,"RtlExitUserProcess"},Case{"exit",8,"RtlExitUserProcess"},Case{"terminate",9,"via TerminateProcess"},Case{"thread",10,"RtlExitUserProcess"},Case{"other",11,"RtlExitUserProcess"}}) {
        fs::remove(dir/"exit-record.txt");
        std::wstring cmd=L"\""+std::wstring(self)+L"\" "+std::wstring(c.how,c.how+std::strlen(c.how))+L" \""+dir.wstring()+L"\"";
        STARTUPINFOW si{sizeof si};PROCESS_INFORMATION pi{};const auto t=GetTickCount64();
        require(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi),"child starts");
        require(WaitForSingleObject(pi.hProcess,8000)==WAIT_OBJECT_0,std::string(c.how)+": the child ends");
        DWORD code{};GetExitCodeProcess(pi.hProcess,&code);CloseHandle(pi.hProcess);CloseHandle(pi.hThread);
        std::ifstream in(dir/"exit-record.txt",std::ios::binary);const std::string text((std::istreambuf_iterator<char>(in)),{});
        std::printf("%-12s code %lu in %llu ms: %s",c.how,code,GetTickCount64()-t,text.substr(0,text.find('\n')+1).c_str());
        require(code==c.code,std::string(c.how)+": its own exit code");require(text.find(c.via)!=std::string::npos,std::string(c.how)+": the way out");
        require(text.find("vTEST")!=std::string::npos && text.find("IN GAMEPLAY")!=std::string::npos,std::string(c.how)+": version and mask");
        require(text.find("exit_recorder_check.exe+0x")!=std::string::npos,std::string(c.how)+": a frame of the child");
        require(text.find("===",4)==std::string::npos,std::string(c.how)+": one record");
        require(fs::exists(dir/"exit-record.stack.bin") && fs::file_size(dir/"exit-record.stack.bin")>64,std::string(c.how)+": the raw stack");
    }
    {std::ofstream big(dir/"exit-record.txt",std::ios::binary);big<<std::string(70*1024,'x');}
    STARTUPINFOW si{sizeof si};PROCESS_INFORMATION pi{};std::wstring cmd=L"\""+std::wstring(self)+L"\" exitprocess \""+dir.wstring()+L"\"";
    if(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)) {WaitForSingleObject(pi.hProcess,8000);CloseHandle(pi.hProcess);CloseHandle(pi.hThread);}
    require(fs::exists(dir/"exit-record.previous.txt") && fs::file_size(dir/"exit-record.txt")<16384,"a full file rotates");
    std::puts(failures?"FAILED":"PASS exit_recorder_check");return failures?1:0;
}
