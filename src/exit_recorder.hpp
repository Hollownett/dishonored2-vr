#pragma once
// Who ended the process (2026-12-01; random "freezes, then the desktop" reports, the user's and testers', never with a record: the crash observer
// runs only with diagnostics on, and the exit code says nothing - a normal quit on Virtual Desktop also ends 0xC0000005, after ~4 s in the
// runtime's static destructor). Every way out of the process passes ntdll RtlExitUserProcess (ExitProcess, the CRT's exit, the game's fatal
// error) or TerminateProcess on itself (not ntdll's system-call stub, which a copy protection may check): both are hooked, always, and write one small record before the
// process goes on ending exactly as it would: exit code, the game's logic mask (2 = in gameplay: not a quit from the menu), the caller's stack
// as module+rva, and the raw stack (exit-record.stack.bin, 32 KB: the fatal error's text is on it). No minidump, no locks, no allocation, no
// waiting: a process that is ending must not be able to hang here. Other threads' state is not touched.
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "MinHook.h"

namespace d2vr {
class ExitRecorder {
public:
    // dir: the mod's artifacts folder. mask: the game's last logic mask, readable from any thread. Needs MinHook initialized.
    static bool install(const wchar_t* dir,unsigned (*mask)() noexcept,const char* version) noexcept {
        if(installed_.exchange(true)) return true;
        mask_=mask;
        std::snprintf(version_,sizeof version_,"%s",version?version:"");
        if(swprintf_s(path_,L"%s\\exit-record.txt",dir)<0 || swprintf_s(stack_path_,L"%s\\exit-record.stack.bin",dir)<0) return false;
        // the last sessions' records stay: past 64 KB the file becomes exit-record.previous.txt
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if(GetFileAttributesExW(path_,GetFileExInfoStandard,&a) && (a.nFileSizeHigh || a.nFileSizeLow>64*1024)) {
            wchar_t old[MAX_PATH]{};if(swprintf_s(old,L"%s\\exit-record.previous.txt",dir)>=0) MoveFileExW(path_,old,MOVEFILE_REPLACE_EXISTING);
        }
        const auto ntdll=GetModuleHandleW(L"ntdll.dll"),base=GetModuleHandleW(L"kernelbase.dll");if(!ntdll || !base) return false;
        const auto exit_at=reinterpret_cast<void*>(GetProcAddress(ntdll,"RtlExitUserProcess")),terminate_at=reinterpret_cast<void*>(GetProcAddress(base,"TerminateProcess"));
        bool ok=exit_at && MH_CreateHook(exit_at,reinterpret_cast<void*>(&exit_hook),reinterpret_cast<void**>(&exit_original_))==MH_OK && MH_EnableHook(exit_at)==MH_OK;
        ok=terminate_at && MH_CreateHook(terminate_at,reinterpret_cast<void*>(&terminate_hook),reinterpret_cast<void**>(&terminate_original_))==MH_OK && MH_EnableHook(terminate_at)==MH_OK && ok;
        return ok;
    }
    static unsigned records() noexcept {return records_.load();}
private:
    using Exit=void (NTAPI*)(NTSTATUS);using Terminate=BOOL (WINAPI*)(HANDLE,UINT);
    static void NTAPI exit_hook(NTSTATUS code) noexcept {record("RtlExitUserProcess",code);exit_original_(code);}
    static BOOL WINAPI terminate_hook(HANDLE process,UINT code) noexcept {
        if(process==reinterpret_cast<HANDLE>(-1) || (process && GetProcessId(process)==GetCurrentProcessId())) record("TerminateProcess",static_cast<NTSTATUS>(code));
        return terminate_original_(process,code);
    }
    static void record(const char* how,NTSTATUS code) noexcept {
        if(records_.fetch_add(1)) return;
        __try {write(how,code);} __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    static void write(const char* how,NTSTATUS code) noexcept {
        static char text[16384];int used=0;
        const auto put=[&](int n) {if(n>0) used=(std::min)(used+n,static_cast<int>(sizeof text)-1);};
        SYSTEMTIME t{};GetLocalTime(&t);const unsigned mask=mask_?mask_():0;
        put(std::snprintf(text,sizeof text,"=== %04u-%02u-%02u %02u:%02u:%02u %s pid=%lu thread=%lu via %s code=0x%08lx logic_mask=%u%s\r\n",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,version_,
            GetCurrentProcessId(),GetCurrentThreadId(),how,static_cast<unsigned long>(code),mask,mask==2?" IN GAMEPLAY":""));
        void* frames[62]{};const USHORT n=RtlCaptureStackBackTrace(2,62,frames,nullptr);
        const auto append=[&] {
            const auto file=CreateFileW(path_,FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(file!=INVALID_HANDLE_VALUE) {DWORD w{};WriteFile(file,text,static_cast<DWORD>(used),&w,nullptr);CloseHandle(file);}
            used=0;
        };
        put(std::snprintf(text+used,sizeof text-used,"  image %p frames",static_cast<void*>(GetModuleHandleW(nullptr))));
        for(USHORT i=0;i<n;++i) put(std::snprintf(text+used,sizeof text-used," %p",frames[i]));
        put(std::snprintf(text+used,sizeof text-used,"\r\n"));append();
        for(USHORT i=0;i<n;++i) {
            HMODULE m{};char path[MAX_PATH]{};const char* name="?";
            if(GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,static_cast<LPCSTR>(frames[i]),&m) && m) {
                GetModuleFileNameA(m,path,MAX_PATH);const char* b=std::strrchr(path,'\\');name=b?b+1:path;}
            put(std::snprintf(text+used,sizeof text-used,"  %2u %s+0x%llx\r\n",i,name,static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(frames[i])-reinterpret_cast<std::uintptr_t>(m))));
        }
        append();
        static unsigned char stack[32768];SIZE_T got{};const auto here=reinterpret_cast<const unsigned char*>(_AddressOfReturnAddress());
        const auto base=reinterpret_cast<const unsigned char*>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
        const SIZE_T size=(std::min)(static_cast<SIZE_T>(base-here),sizeof stack);
        if(ReadProcessMemory(GetCurrentProcess(),here,stack,size,&got) && got) {
            const auto bin=CreateFileW(stack_path_,GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(bin!=INVALID_HANDLE_VALUE) {DWORD w{};WriteFile(bin,&here,8,&w,nullptr);WriteFile(bin,stack,static_cast<DWORD>(got),&w,nullptr);CloseHandle(bin);}
        }
    }
    inline static std::atomic<bool> installed_{false};inline static std::atomic<unsigned> records_{0};
    inline static unsigned (*mask_)() noexcept=nullptr;inline static char version_[64]{};
    inline static wchar_t path_[MAX_PATH]{},stack_path_[MAX_PATH]{};
    inline static Exit exit_original_{};inline static Terminate terminate_original_{};
};
}
