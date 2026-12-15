#include "frame_flush_skip.hpp"
#include <cassert>
#include <cstdint>

namespace {

int flushes = 0;

void fake_flush(void*) {
    ++flushes;
}

}  // namespace

int main() {
    using namespace d2vr::frame_flush_skip;

    // The replacement over the 16-byte call site must keep the same length and call the detour.
    const std::uintptr_t target = 0x1122334455667788ull;
    const auto site = make_call_site(target);
    assert(site.size() == 16);
    assert(site[0] == 0x48 && site[1] == 0xb8);
    std::uintptr_t got = 0;
    std::memcpy(&got, &site[2], sizeof(got));
    assert(got == target);
    assert(site[10] == 0xff && site[11] == 0xd0);
    for (std::size_t i = 12; i < site.size(); ++i) assert(site[i] == 0x90);
    assert(original_bytes.size() == 16);
    assert(flush_vtable_byte == 0x378);

    // The original path calls vtable +0x378 with the context; detour skips only while enabled and live.
    std::array<FlushFn, 0x380 / sizeof(void*)> vtable{};
    vtable[flush_vtable_byte / sizeof(void*)] = &fake_flush;
    struct Fake {
        FlushFn* vtable;
    } fake{vtable.data()};
    void* node = &fake;

    context_slot.store(reinterpret_cast<std::uintptr_t>(&node), std::memory_order_relaxed);
    const auto before_calls = calls.load();
    const auto before_skipped = skipped.load();
    enabled.store(true, std::memory_order_relaxed);
    live.store(true, std::memory_order_relaxed);
    detour();
    assert(flushes == 0);
    assert(calls.load() == before_calls + 1);
    assert(skipped.load() == before_skipped + 1);

    live.store(false, std::memory_order_relaxed);
    detour();
    assert(flushes == 1);
    assert(skipped.load() == before_skipped + 1);

    live.store(true, std::memory_order_relaxed);
    enabled.store(false, std::memory_order_relaxed);
    detour();
    assert(flushes == 2);
    assert(skipped.load() == before_skipped + 1);

    enabled.store(true, std::memory_order_relaxed);
    live.store(false, std::memory_order_relaxed);
    return 0;
}
