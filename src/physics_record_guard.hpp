#pragma once
// 2026-12-08 (crash, headset v1684, choking a guard in Karnaca: null+8 read at Dishonored2.exe+0xd21993 inside the hknp step).
//
// A physics task-graph job (secondary vtable 0x1ec64a8, execute 0xd20d30(this, ctx), built by 0xcefeb0 in the builder 0xcedbe0) builds, by
// counting sort, a {key u64, item*} record array at [this+0x28]+0x50 (capacity dword +0x5c & 0x3fffffff) with groups {int start,int count} at
// +0x60 (count +0x68); the fill (0xd21231) writes {key=[item], item}. The next job (execute 0xd21570, the same object through its +0x20
// interface: +0x30 records, +0x40 groups, groups taken with lock xadd by several workers) sorts each group by key (0xd22320), takes the
// group's bucket from the first record's key (0xd21834 movzx r9d,word [r12+6]) and walks it: 0xd21990 mov rdx,[r8] (item) / 0xd21993
// mov rcx,[rdx+8] / 0xd21997 test rcx,rcx; je -> an item with a null +8 is skipped (+0x2c and +0x6c, read later, also skip on zero).
// The crash dump: 471 records in one group, record 0 = {0,0}: a counted slot never filled (the array is never cleared, so an unfilled
// slot usually holds last step's record instead: a stale item).
// After the build pass, in every group, a record whose item is null or does not carry the record's key ([item] != key) points at a static
// zeroed item (skipped by the engine's own tests) and takes the key of a valid record of the same group, so the group's bucket stays its own.
// Counts, groups and sizes stay as the engine made them. Pinned by the entry bytes, the phase store, the fill and the consume code.
// Review: Fable 5.2, 2026-12-08 (bound = the groups, key of a valid record, stale items).
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace d2vr {
class PhysicsRecordGuard {
public:
    using Read=bool (*)(std::uintptr_t,void*,std::size_t);
    static constexpr std::uintptr_t rva=0xd20d30;
    static constexpr std::array<unsigned char,15> prologue{0x48,0x8b,0xc4,0x57,0x48,0x81,0xec,0xe0,0x00,0x00,0x00,0x48,0x89,0x58,0xf0};
    static constexpr std::uintptr_t phase_rva=0xd212da;   // mov dword ptr [r15+0x20],1 (the build pass ends)
    static constexpr std::array<unsigned char,8> phase_code{0x41,0xc7,0x47,0x20,0x01,0x00,0x00,0x00};
    static constexpr std::uintptr_t fill_rva=0xd21231;    // mov rcx,[r15+0x28]; movsxd rdx,[r8]; shl rdx,4; add rdx,[rcx+0x50]; mov [rdx+8],rax; mov [rdx],r9
    static constexpr std::array<unsigned char,23> fill_code{0x49,0x8b,0x4f,0x28,0x49,0x63,0x10,0x48,0xc1,0xe2,0x04,0x48,0x03,0x51,0x50,0x48,0x89,0x42,0x08,0x4c,0x89,0x0a,0x41};
    static constexpr std::uintptr_t consume_rva=0xd21990; // mov rdx,[r8]; mov rcx,[rdx+8]; test rcx,rcx; je
    static constexpr std::array<unsigned char,12> consume_code{0x49,0x8b,0x10,0x48,0x8b,0x4a,0x08,0x48,0x85,0xc9,0x0f,0x84};

    // Pure: one group of `count` records at `records` (16 bytes {key, item}). Invalid records (null item, or [item] != key, or unreadable
    // item) point at `inert` and take the key of the group's first valid record (none valid: key 0, the whole group inert). Returns how many.
    template<class Reader,class Writer> static unsigned patch_group(Reader&& read,Writer&& write,std::uintptr_t records,std::int32_t count,std::uintptr_t inert) noexcept {
        if(!records || count<=0 || count>0x100000)return 0;
        const auto valid=[&](std::uintptr_t at,std::uint64_t& key) {
            std::uintptr_t item{};std::uint64_t own{};
            if(!read(at,&key,8) || !read(at+8,&item,8))return false;
            return item && item!=inert && read(item,&own,8) && own==key;
        };
        std::uint64_t good_key=0;bool have=false;
        for(std::int32_t i=0;i<count && !have;++i) {std::uint64_t k{};if(valid(records+16u*static_cast<std::uint32_t>(i),k)) {good_key=k;have=true;}}
        unsigned n=0;
        for(std::int32_t i=0;i<count;++i) {
            const auto at=records+16u*static_cast<std::uint32_t>(i);std::uint64_t k{};std::uintptr_t item{};
            if(!read(at+8,&item,8))return n;
            if(item==inert || valid(at,k))continue;
            if(write(at+8,inert) && write(at,static_cast<std::uintptr_t>(have?good_key:0))) ++n;
        }
        return n;
    }
    // Pure: every group of the object (records +0x50, capacity +0x5c, groups +0x60, group count +0x68), each bounded by the capacity.
    template<class Reader,class Writer> static unsigned patch(Reader&& read,Writer&& write,std::uintptr_t obj,std::uintptr_t inert) noexcept {
        std::uintptr_t records{},groups{};std::uint32_t cap_bits{};std::int32_t ngroups{};
        if(!obj || !read(obj+0x50,&records,8) || !read(obj+0x5c,&cap_bits,4) || !read(obj+0x60,&groups,8) || !read(obj+0x68,&ngroups,4))return 0;
        const auto cap=static_cast<std::int64_t>(cap_bits&0x3fffffff);
        if(!records || !groups || ngroups<=0 || ngroups>0x10000)return 0;
        unsigned n=0;
        for(std::int32_t g=0;g<ngroups;++g) {
            std::int32_t span[2]{};if(!read(groups+8u*static_cast<std::uint32_t>(g),span,8))break;
            const std::int64_t start=span[0],count=span[1];
            if(start<0 || count<=0 || start+count>cap)continue;   // outside the array: not ours to judge
            n+=patch_group(read,write,records+16u*static_cast<std::uint64_t>(start),static_cast<std::int32_t>(count),inert);
        }
        return n;
    }
    static bool install(std::uintptr_t base,Read read) noexcept {
        if(original_.load() || !base || !read)return original_.load()!=nullptr;
        const auto pinned=[&](std::uintptr_t at,const auto& code) {std::array<unsigned char,32> got{};return read(base+at,got.data(),code.size()) && std::equal(code.begin(),code.end(),got.begin());};
        if(!pinned(rva,prologue) || !pinned(phase_rva,phase_code) || !pinned(fill_rva,fill_code) || !pinned(consume_rva,consume_code))return false;
        void* trampoline{};
        if(MH_CreateHook(reinterpret_cast<void*>(base+rva),reinterpret_cast<void*>(&hook),&trampoline)!=MH_OK)return false;
        read_=read;original_=reinterpret_cast<Execute>(trampoline);
        if(MH_EnableHook(reinterpret_cast<void*>(base+rva))!=MH_OK) {original_=nullptr;return false;}
        return true;
    }
    static std::uint64_t patched() noexcept {return patched_.load(std::memory_order_relaxed);}
    static std::uint64_t builds() noexcept {return builds_.load(std::memory_order_relaxed);}
    static bool installed() noexcept {return original_.load()!=nullptr;}

private:
    using Execute=void (__fastcall*)(void*,void*);
    inline static std::atomic<Execute> original_{nullptr};
    inline static Read read_{};
    inline static std::atomic<std::uint64_t> patched_{},builds_{};
    alignas(16) inline static unsigned char inert_[0x100]{};   // a zeroed item: +8, +0x2c, +0x6c zero, skipped by the engine; never written by it
    static bool write_(std::uintptr_t at,std::uintptr_t value) noexcept {
        __try {*reinterpret_cast<std::uintptr_t*>(at)=value;return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static void __fastcall hook(void* job,void* ctx) {
        const auto self=reinterpret_cast<std::uintptr_t>(job);std::int32_t phase=-1;
        if(!read_(self+0x20,&phase,4))phase=-1;   // 0xd20e50 cmp [r15+0x20],0: the build pass
        original_.load()(job,ctx);
        if(phase!=0)return;
        builds_.fetch_add(1,std::memory_order_relaxed);
        std::uintptr_t obj{};
        if(!read_(self+0x28,&obj,8) || !obj)return;
        if(const auto n=patch(read_,&write_,obj,reinterpret_cast<std::uintptr_t>(inert_)))patched_.fetch_add(n,std::memory_order_relaxed);
    }
};
} // namespace d2vr
