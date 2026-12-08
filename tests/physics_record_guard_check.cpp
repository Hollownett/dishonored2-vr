// The physics record guard: in each group, invalid records (null item, or an item that no longer carries the record's key) point at the
// inert item and take a valid key of their group; valid records and records outside the groups are untouched.
#include "../src/physics_record_guard.hpp"
#include <cstdio>
#include <cstring>
int main() {
    std::uint64_t items[3]={0x87000004007885ull,0x87000004007900ull,0x5555ull};   // an item's first qword is its key
    const auto I=[&](int i) {return reinterpret_cast<std::uintptr_t>(&items[i]);};
    struct Rec {std::uint64_t key;std::uintptr_t item;};
    Rec recs[6]={{0,0},{items[0],I(0)},{0x87000004007999ull,I(2)},{items[1],I(1)},{7,0},{9,0}};   // group A: 0..3, group B: 4..4, record 5 outside
    struct Obj {unsigned char pad[0x50];std::uintptr_t records;std::uint32_t size,cap;std::uintptr_t groups;std::int32_t ngroups;} obj{};
    std::int32_t groups[4]={0,4,4,1};
    obj.records=reinterpret_cast<std::uintptr_t>(recs);obj.size=6;obj.cap=6;obj.groups=reinterpret_cast<std::uintptr_t>(groups);obj.ngroups=2;
    const auto read=[](std::uintptr_t at,void* out,std::size_t n) {std::memcpy(out,reinterpret_cast<void*>(at),n);return true;};
    const auto write=[](std::uintptr_t at,std::uintptr_t v) {*reinterpret_cast<std::uintptr_t*>(at)=v;return true;};
    const std::uintptr_t inert=0xabc0;
    const auto n=d2vr::PhysicsRecordGuard::patch(read,write,reinterpret_cast<std::uintptr_t>(&obj),inert);
    bool ok=n==3;
    ok=ok && recs[0].item==inert && recs[0].key==items[0];      // empty: inert, the group's valid key
    ok=ok && recs[1].item==I(0) && recs[2].item==inert && recs[2].key==items[0];   // stale (item's key differs): inert
    ok=ok && recs[3].item==I(1);                                 // valid: untouched
    ok=ok && recs[4].item==inert && recs[4].key==0;             // a group with no valid record: inert, key 0
    ok=ok && recs[5].item==0;                                    // outside every group: untouched
    ok=ok && d2vr::PhysicsRecordGuard::patch(read,write,reinterpret_cast<std::uintptr_t>(&obj),inert)==0;   // idempotent
    groups[2]=5;groups[3]=3;ok=ok && d2vr::PhysicsRecordGuard::patch(read,write,reinterpret_cast<std::uintptr_t>(&obj),inert)==0;   // past the capacity: skipped
    std::printf("physics_record_guard_check: %s\n",ok?"all passed":"FAILED");return ok?0:1;
}
