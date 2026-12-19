# Calm Glass UI Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the heavy iOS-like glass panels with one light, semi-transparent material shared by all UI surfaces, keeping layout, readability, both themes and the dock accent fill.

**Architecture:** Centralize the material in three helpers near `DrawPanelDepth` in `src/main.cpp` (`CalmGlassSurface`, `CalmGlassBorder`, `CalmGlassField`), rewrite `DrawPanelDepth`/`DrawMatteFinish` to draw at most one 1 px neutral border and a faint veil, then point every panel/popup palette at the same tokens. No new FBO, blur pass, layout change, or balance changes to the 3D scene.

**Tech Stack:** C++20, Dear ImGui, OpenGL/GLFW.

**Spec:** docs/superpowers/specs/2026-12-17-calm-glass-ui-design.md

## Global Constraints

- No new blur/FBO passes for normal panels; keep editor `ScreenBlur` as-is.
- No changes to layout, sizes, behavior, scene shadows/reflections, or camera.
- Dark/light themes both supported; dock keeps accent fill/border, but lighter and more transparent.
- Radii: `WindowRounding=20`, `PopupRounding=18`, `FrameRounding=12`, `GrabRounding=9`; inner controls 10–12 px; no capsule search toggle/Yandex button.
- Shared tokens: panel dark `(0.055,0.063,0.094,0.56)`, light `(0.961,0.965,0.973,0.52)`; modal dark alpha `0.84`, light alpha `0.80`; border dark `white@0.10`, light `(0.10,0.12,0.16)@0.10`; field dark `white@0.055`, light `(0.12,0.15,0.20)@0.045`.
- Do not commit/push unless asked; previous shadow changes in `src/Renderer.cpp` and `docs/superpowers/*` stay untouched.

## Review Focus

1. **Readability over bright covers/scene** — text and icons stay legible on translucent panels in dark and light themes. Check top bar/dock screenshots.
2. **Search results seam** — open online search results share the field's width/edges without an opaque block or bright seam against the top bar. Check with a query in online mode.
3. **Light theme contrast** — fields, buttons, borders, popups and modal text remain readable on the milk background. Check light-theme screenshots.
4. **Hover/pressed feedback** — lowering surfaces does not erase hover/active distinction on top-bar buttons, source toggle, icon buttons, dock controls. Check hover screenshot.
5. **No regressions in popup states** — settings, context menu, hotkeys, Yandex auth, track editor and annotation card all use the unified material and still clip/animate correctly. Open/check each or report untested.

---

### Task 1: Shared Calm Glass material, shapes and main screen panels

**Files:**
- Modify: `src/main.cpp` (`DrawPanelDepth` 2437–2474, `DrawMatteFinish` 2476–2494, `DrawWindowMaterial` 2496–2506, `DrawSearchSourceToggle` 2511–2548, `DrawYandexAuthButton` 2352–2378, ImGuiStyle 3019–3028, top-left controls 4743–4801, top bar 4982–5164, search results 5220–5263, window controls 5421–5456, dock 5492–5530, empty hint 5467–5490).
- Spec: `docs/superpowers/specs/2026-12-17-calm-glass-ui-design.md`

**Interfaces:**
- Consumes: existing `ImLerp`, `ImVec4`, `DrawWindowMaterial(float light, float opacity)` call sites.
- Produces:
  - `static ImVec4 CalmGlassSurface(float light, float opacity = 1.0f, bool modal = false);`
  - `static ImVec4 CalmGlassBorder(float light, float opacity = 1.0f);`
  - `static ImVec4 CalmGlassField(float light, float opacity = 1.0f);`
  - `DrawPanelDepth` now draws only one 1 px neutral border (no background shadow loops); `DrawMatteFinish` draws only a faint veil; signatures unchanged.

- [ ] **Step 1: Record baseline screenshots**

Use existing capture scripts (`%TEMP%\opencode\jf_capture.ps1` etc.) to save dark main-screen baseline if not already present (`jf_shadow_neutral_dark.png`). No unit-test seam exists for ImGui visuals; verification is build + screenshot review + ctest/exit.

- [ ] **Step 2: Add material tokens and rewrite shared helpers**

Implement the three helpers with the exact colors in Global Constraints. Rewrite `DrawPanelDepth` to draw one rounded border on `ImGui::GetWindowDrawList()` clipped to bounds, with `corners = joinedAtTop ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll`, 1 px thickness, no `GetBackgroundDrawList` loop and no inner strokes. Rewrite `DrawMatteFinish` gradient to a slight top white veil fading to near-transparent bottom (dark top `white@0.055`, bottom `(0.02,0.03,0.05)@0.03`; light top `white@0.07`, bottom `white@0.015`), preserving `opacity`, `fadeIn`, corner masks.

- [ ] **Step 3: Update global radii**

In ImGuiStyle init set `WindowRounding=15`, `PopupRounding=14`, `FrameRounding=10`, `GrabRounding=7`; keep other style fields. Change per-window overrides: settings 16→15, Yandex modal 16→14, editor 16→14, hotkeys 16→15 (context menu 12→14 in Task 2). Change `DrawSearchSourceToggle` rounding to `8.0f`, use `CalmGlassField(lightSurface)` for track and `CalmGlassBorder(lightSurface)` for border; thumb stays accent alpha `0.32`. Change `DrawYandexAuthButton` rounding to `8.0f`, background derived from `CalmGlassField(lightSurface)` with hover/held alpha boost, border from `CalmGlassBorder(lightSurface)`.

- [ ] **Step 4: Apply tokens to top bar, controls, search and dock**

Replace hardcoded `WindowBg`/`Border` in:
- roulette pill (4747–4748) and settings pill (4777–4778): `CalmGlassSurface(rouletteLight/gearLight)` + `CalmGlassBorder(...)`.
- top bar (4990–4993): same with `topLight`; text colors unchanged.
- window controls (5426–5427): same with `windowLight`.
- dock: keep `barBgColor`/`barBorderColor` formulas but lower alpha to `0.72f * hudAlpha` dark and `0.45f * hudAlpha` light; outer material from updated helpers.
- top-bar search: `FrameBg` at 4999 and buttons at 5014–5025 use `CalmGlassField(topLight)`; button base `white@0.06`, hover `white@0.12`, active `white@0.18` (dark) / field-equivalent light; search field surface = `CalmGlassField(topLight)` for the attached join around 5050/5065 and border = `CalmGlassBorder(topLight)`, radius 10; results panel fill at 5255 uses `CalmGlassSurface(topLight)` (same panel glass) + updated matte + border; remove opaque `searchSurface`/old `kLightSearchSurface` use in these paths (keep symbol if other references need it, otherwise delete only if unused).
- Empty hint window (5472–5473) uses `CalmGlassSurface(0.0f)` + `CalmGlassBorder(0.0f)` and `DrawWindowMaterial(0.0f)`.

- [ ] **Step 5: Build and inspect dark/light main screen**

Run Release build (kill JewelPlayer/ym_bridge first) and capture dark screenshot; verify material visibly translucent, no multi-band shadows, dock accent present and lighter, search field/buttons legible, hover state visible. Temporarily set `lightTheme=1` in `cmake-build-release\settings.cfg` (backup original at `%TEMP%\opencode\settings.cfg.jf_shadow_backup`), capture light screenshot, verify contrast, then restore original settings.

---

### Task 2: Unified popups, modals, menus and cards

**Files:**
- Modify: `src/main.cpp` (search input context menu 5093–5095; context menu 5769–5782; hotkeys dialog 5858–5863; dialog palette 5909–5938; Yandex modal 5955–5963; editor 6090–6099; annotation card 4568–4589; settings window 4821–4831).
- Spec: `docs/superpowers/specs/2026-12-17-calm-glass-ui-design.md`

**Interfaces:**
- Consumes: `CalmGlassSurface/Border/Field` from Task 1.
- Produces: no new API; all popup palettes use shared tokens.

- [ ] **Step 1: Settings and search input popup**

Settings window: `WindowBg = CalmGlassSurface(settingsLight, setEase, true)`, `Border = CalmGlassBorder(settingsLight, setEase)`, `WindowRounding=20`; keep `DrawWindowMaterial(settingsLight, setEase)`. Search input context menu (5093): push `CalmGlassSurface(topLight, 1.0f, true)` instead of lerping to opaque `0.97` popup.

- [ ] **Step 2: Context menu, hotkeys, Yandex auth, editor**

Context menu: `PopupBg = CalmGlassSurface(themeEase, 1.0f, true)`, `Border = CalmGlassBorder(themeEase)`, `PopupRounding=16`; keep accent hover/check colors and accent header text, change Separator to `CalmGlassBorder(themeEase)` or subtle accent `0.18`. Hotkeys modal: `PopupBg = CalmGlassSurface(themeEase, 1.0f, true)`, `Border = CalmGlassBorder(themeEase)`, `WindowRounding=18`, call `DrawWindowMaterial(themeEase)` inside `BeginPopupModal`. Dialog palette (`dialogBg`): `CalmGlassSurface(themeEase, 1.0f, true)`; `dialogField`: `CalmGlassField(themeEase, 1.8f)` or equivalent readable translucent field; `PopupRounding` for Yandex/Editor to 18.

- [ ] **Step 3: Annotation card material**

Keep card hover/position/animation logic, but replace manual opaque background `rgba(0.048,0.058,0.082,0.96)` with `CalmGlassSurface(0.0f, cardAlpha, true)` (keep accent border and text/close colors); `WindowRounding` 18. Light-theme card remains legible because panel fill handles background.

- [ ] **Step 4: Build, ctest, capture popup states**

Build Release; run `ctest --test-dir cmake-build-release --output-on-failure` (expect 1/1). Capture settings (click gear or simulate), context menu if possible, editor, Yandex modal, search dropdown, annotation card; if automation can't open a popup, record it as visually unverified. Confirm no page still uses old opaque 0.96–0.98 popup backgrounds or `DrawPanelDepth` multi-stroke shadows.

---

### Task 3: Final verification and tuning

**Files:**
- Modify: `src/main.cpp` only for numeric tuning if screenshots demand; update spec/plan if tuned values change pinned decisions.

- [ ] **Step 1: Full visual pass**

Dark/light main screen + hover screenshot: text readable over scene, translucent panels, no heavy dark halos, dock accent fill lighter, no iOS capsule controls.

- [ ] **Step 2: Regressions and exit**

Run Release build, `ctest` (expect 1/1), capture graceful exit code `0` via capture script; `git diff --check`; confirm only intended `src/main.cpp` (plus existing shadow `src/Renderer.cpp` and docs) changed; leave uncommitted.

- [ ] **Step 3: Report**

Summarize material changes, dock accent kept, files changed, screenshots/tests, and any popup/annotation views not verified interactively.
