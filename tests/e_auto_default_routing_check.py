"""v1777: both D2 and DOTO default to E + Auto (the DOTO G-vs-E test showed E
far fewer repeats); E's single-pass Auto is capped at k=2; the unpaced G
presenter must not poison the pin state.
"""
from pathlib import Path


def check(game: str, profile: str, pacer: str, settings: str, menu: str, vr_settings: str) -> None:
    # The G presenter is unpaced; its pacer must not run or retain Auto pin state.
    assert "pacer_.pin_auto=sw_pinned_ && !pr_free_run_();" in game

    # Any real delivery change drops the previous cadence state and starts the
    # new non-presenter path from Auto's normal k=2 start.
    start = game.index("void set_delivery_variant(int v) noexcept {")
    block = game[start:game.index("\n    }", start)]
    assert "const bool changed=delivery_variant!=v;" in block
    assert "if(changed) {pacer_.pin_restart();pacer_.pin_prev_display_=0;}" in block

    # v1777: both games default E + Auto after DOTO's E-vs-G test (G: 22.7 %
    # repeats; E: 0.4 %). The trait remains as a per-game override point.
    doto = profile[profile.index("#if defined(D2VR_GAME_DOTO)"):profile.index("#else", profile.index("#if defined(D2VR_GAME_DOTO)"))]
    d2 = profile[profile.index("#else"):]
    assert "inline constexpr bool default_free_run_delivery = false;" in doto
    assert "inline constexpr bool default_free_run_delivery = false;" in d2
    start = game.index("if(!delivery_default_done_ && state==XR_SESSION_STATE_FOCUSED && spacewarp_enabled) {")
    block = game[start:start + 1000]
    assert "game_traits::default_free_run_delivery && xr_runtime_name.find(\"VirtualDesktop\")==std::string::npos" in block
    assert "if(delivery_variant!=6) set_delivery_variant(6);" in block
    assert "else delivery_default_done_=true;" in block
    assert "build/frame-delivery 0..6" in game

    # v1776: E's Auto must not park at k=3 while E has only one generated pass.
    assert "pacer_.pin_auto_max_k=(!spacewarp_per_slot && (delivery_variant==3 || delivery_variant==4) && !pr_frame && !sw_vd_pin_ && forced_k<=0)?2:0;" in game
    assert "int pin_auto_max_k{};" in pacer
    assert "if(pin_auto_max_k>0) kmax=std::min(kmax,pin_auto_max_k);" in pacer

    # The help again says E is the default for both games.
    assert "E (default): a real frame every k refreshes" in settings
    assert "The default is E for Dishonored 2 and G for Death of the Outsider." not in settings
    assert "G (default there)" not in settings
    assert "E (default): a real frame every k refreshes" in menu
    assert "The default is E for Dishonored 2 and G for Death of the Outsider." not in menu
    assert "G (default there)" not in menu
    assert "E: game thread submits (default)" in vr_settings


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    check((root / "src/game_xr.hpp").read_text(encoding="utf-8"),
          (root / "src/game_profile.hpp").read_text(encoding="utf-8"),
          (root / "src/frame_pacer.hpp").read_text(encoding="utf-8"),
          (root / "src/settings_panel_image.hpp").read_text(encoding="utf-8"),
          (root / "src/vr_menu_imgui.hpp").read_text(encoding="utf-8"),
          (root / "src/vr_settings.hpp").read_text(encoding="utf-8"))
    print("e_auto_default_routing_check ok")
