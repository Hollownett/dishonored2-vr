"""v1775: E + Auto must be the strict-runtime default, and the unpaced G
presenter must not poison (or inherit) the Auto pin state used by E/D.
"""
from pathlib import Path


def check(game: str, settings: str, menu: str) -> None:
    # The G presenter is unpaced; its pacer must not run or retain Auto pin state.
    assert "pacer_.pin_auto=sw_pinned_ && !pr_free_run_();" in game

    # Any real delivery change drops the previous cadence state and starts the
    # new non-presenter path from Auto's normal k=2 start.
    start = game.index("void set_delivery_variant(int v) noexcept {")
    block = game[start:game.index("\n    }", start)]
    assert "const bool changed=delivery_variant!=v;" in block
    assert "if(changed) {pacer_.pin_restart();pacer_.pin_prev_display_=0;}" in block

    # The automatic strict-runtime default is E, not G. G stays selectable
    # through build/frame-delivery 6 or the VR menu.
    start = game.index("if(!delivery_default_done_ && state==XR_SESSION_STATE_FOCUSED && spacewarp_enabled) {")
    block = game[start:start + 700]
    assert "else delivery_default_done_=true;" in block
    assert "set_delivery_variant(6)" not in block
    assert "build/frame-delivery 0..6" in game

    # The in-game help must not tell players that G is the default.
    assert "E (default): a real frame every k refreshes" in settings
    assert "G (default there)" not in settings
    assert "E (default): a real frame every k refreshes" in menu
    assert "G (default there)" not in menu


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    check((root / "src/game_xr.hpp").read_text(encoding="utf-8"),
          (root / "src/settings_panel_image.hpp").read_text(encoding="utf-8"),
          (root / "src/vr_menu_imgui.hpp").read_text(encoding="utf-8"))
    print("e_auto_default_routing_check ok")
