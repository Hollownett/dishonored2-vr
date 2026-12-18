"""Valve regression: a held grip keeps native Use down; the game turns the wheel itself.

The v1669 hand-driven experiment paused the game's crankable update by detouring its Up state.
That gated a valve on hand motion and could leave it short of full travel. Valves are the
native held-Use interaction, so the detour must stay uninstalled.
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
probe = (root / "src" / "dxgi_probe.cpp").read_text(encoding="utf-8")
hold = (root / "src" / "native_crank_hold.hpp").read_text(encoding="utf-8")

assert "NativeCrankHold::install(" not in probe, "crankable Up detour is installed again"
assert "NativeCrankHold::frame(" not in probe, "hand-motion gating is fed again"
assert "NativeCrankHold::enabled.store(false)" in probe, "hand-driven valve gate is not forced off"
assert "inline static std::atomic<bool> enabled{false};" in hold, "NativeCrankHold default is not off"

# Kept from the old valve fix (v732/v963): while the native CRANK state is active, the grip holds Use.
assert "const bool cranking=interaction.interact && use_now-grip_use_since>=200" in probe
assert "use_now-grip_use_since<200 || cranking" in probe
assert "if(cranking) ++crank_hold_frames;" in probe
assert "input.x=true;last_use_hand=right_grip_interact?1u:0u;++interact_presses;" in probe

print("valve_native_hold_check PASS: held grip keeps native Use down; crankable update is not gated")
