"""v1779: the D2 frame-sync Flush skip is opt-in only (build/frame-flush-skip), off by default.

The 2026-12-16 D2 VD headset test with it on showed moving-object ghosting; with
build/no-frame-flush-skip the user reported the ghosting reduced a lot. Public v1739 did not
contain this patch at all, so the default must be the untouched engine Flush.
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
header = (root / "src/frame_flush_skip.hpp").read_text(encoding="utf-8")
assert "inline std::atomic<bool> enabled{false}" in header, "frame-flush skip must default off"
assert "OFF BY DEFAULT" in header and "build/frame-flush-skip" in header
assert "build/no-frame-flush-skip remains a hard off" in header

dxgi = (root / "src/dxgi_probe.cpp").read_text(encoding="utf-8", errors="replace")
needle = 'const bool flush_skip=fs::exists(root/L"build"/L"frame-flush-skip",error)&&!fs::exists(root/L"build"/L"no-frame-flush-skip",error);'
assert dxgi.count(needle) == 1, "live knob must be opt-in and allow a hard off"
init = 'const bool flush_skip=fs::exists(root/L"build"/L"frame-flush-skip")&&!fs::exists(root/L"build"/L"no-frame-flush-skip");'
assert init in dxgi, "startup must only request/install the patch with the opt-in knob"
assert "frame_flush_skip_requested.store(flush_skip" in dxgi, "no opt-in must mean no code patch at all"
assert 'absent: v1779 default - the engine\'s frame-sync Flush is kept' in dxgi

print("frame_flush_skip_default_check ok")
