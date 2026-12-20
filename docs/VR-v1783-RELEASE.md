# VR v1783: hip hint guard and smoother weapon selection

Dishonored 2 **v1783** · Death of the Outsider **v145976** · launcher **v1783**

> **Update 2026-12-19 (v1784 candidate):** two follow-up fixes are implemented in the working tree
> and combined in `build/d2vr_render_probe_v1784_candidate.dll`
> (sha256 `9939c1e46261d6d59eb2b859b7141adbfa2a9799eb460ebf698b7064795992f4`; not headset-tested):
> - **Holster mod-only gun icon:** the v1783 distance-only guard was insufficient (0.722 m eye-level
>   passed; solve-frame vs drawn-body root differed 359.999 mm on one walking frame).
>   Drawn-pelvis placement everywhere, unstable/stale drops, draw-time hand/place guards and slot
>   content validation are in
>   [`docs/research/HOLSTER-ICON-FIX-2026-12-19.md`](research/HOLSTER-ICON-FIX-2026-12-19.md);
>   the failure was then reproduced with the mod's real icons from the game install and validated in
>   the GameXr sim (`build/legacy-holster` A/B, including the v1739-style 0.083 m near-eye/opaque and
>   0.26 m close front hints):
>   [`docs/research/HOLSTER-ICON-REPRO-2026-12-19.md`](research/HOLSTER-ICON-REPRO-2026-12-19.md).
> - **Menu-chain freeze:** the v1693 3 s pre-emptive sleep of menu-only chains was the post-1739
>   wheel freeze (~790 ms destroy frames). Default no longer timer-sleeps them; a real
>   `XR_ERROR_LIMIT_REACHED` retires one idle menu-only chain and retries once. `build/menu-sleep`
>   restores the old timer for A/B. Details and lab results are in
>   [`docs/research/MENU-CHAIN-FREEZE-FIX-2026-12-19.md`](research/MENU-CHAIN-FREEZE-FIX-2026-12-19.md).

Changes since the public **v1782** release:

- **The oversized hip weapon icon is fixed.** The holster hint is a 7–8 cm quad, but a bad body/root frame or a stale recenter mapping could put its centre at the eye for one frame, covering the view with the slot icon. The hint is now dropped when it is outside 0.20–2.0 m of the head, mappings from an older pose/reference epoch are ignored, and a one-tick body-root step is capped at 0.25 m. The status counters `holster_hint_rejected`, `holster_hint_closest_mm` and `hint_root_rejected` report this path.
- **Less hitching when a weapon or power selection closes the wheel.** The prompt/reticle and hand-wheel UI-art shaders are warmed during menus instead of compiling on the render thread at first use. The mod's own-device GPU priority is limited to frame-generation modes, so native stereo no longer pre-empts the game's GPU queue. `build/own-gpu-priority` and `build/no-own-gpu-priority` override it.
- **DOTO v145976 is unchanged.** The launcher installs the current release build for Death of the Outsider; the v1783 changes are in Dishonored 2 only.
- **Launcher v1783 installs both mods.** It embeds the D2 v1783 test candidate and the DOTO v145976 release build.

The wheel-close hitch has not been measured in a headset; these changes remove two of its candidates.

## Known issues

- The hip-icon guard and the wheel-close hitch changes are lab-checked only; a headset session is still needed.
- This is a pre-release test candidate; D2 v1783 is a clang-cl build, not the usual Windows MSVC release build. DOTO is the current release build.
- Some short hitches can still occur during level loading or the first use of a new asset.
- Enabling diagnostic logging can still produce severe hitches, including around weapon selection. Keep it off for play.

## Verification note

The holster hint, holster rig, slot icon and presenter-hitch lab checks pass. The launcher's package check passes for both D2 v1783 and DOTO v145976. No headset or gameplay simulation was run for this candidate.
