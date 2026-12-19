# Shelf Shadows Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the shelf cases cast visible, soft, optimized floor shadows in front of the row and between cases instead of hiding them under the cases.

**Architecture:** Rework only the existing instanced shadow shader and its quad transforms in `src/Renderer.cpp`: move the shelf/removal shadow quads forward into the visible floor strip, widen them, and replace the narrow contact-only falloff with a soft contact band plus a forward penumbra. No extra render passes, FBOs, textures, draw calls or geometry.

**Tech Stack:** C++20, OpenGL 3.3, GLSL, GLM, Dear ImGui, CMake/Ninja.

**Spec:** docs/superpowers/specs/2026-12-17-shelf-shadows-design.md

## Global Constraints

- One instanced shadow draw call; 2 triangles per case; batches of 32; no shadow map, FBO, blur pass or new texture.
- Render order stays: shadows → cases → reflections/badges; shadow plane just below case base (`y ≈ -0.688`).
- Do not change case geometry, camera, reflections or playlist behavior.
- Do not commit or push unless the user asks; keep the working tree changes reviewable.
- Verification commands: Release build via vcvars64 + ninja in `cmake-build-release`; tests via `ctest --test-dir cmake-build-release --output-on-failure`; graceful exit by launching `JewelPlayer.exe` and `CloseMainWindow()`.
- Screenshot baseline already at `C:\Users\tezak\AppData\Local\Temp\jf_shadow_before.png`; new screenshots go to the same temp folder.

## Review Focus

1. **Visible quad edge** — shadow must fade to zero inside the quad; no straight horizontal/vertical cut at its border. Check on dark-theme screenshot at all four shadow edges.
2. **Many cases / scroll** — with more than 32 visible cases or scrolling, every visible case still has a shadow, no batch break or pop; culling bounds include the new footprint. Check by scrolling the shelf and taking a screenshot.
3. **Hover / active lift** — lifted case shadow must widen/soften smoothly, not jump or become detached. Check hover and playing screenshots.
4. **Light theme + reflections** — shadow is visible on the light floor and still sits under reflections without hiding covers. Check light-theme screenshot.
5. **Removal / inspect reuse** — removal drag and inspect-mode shadow reuse the same shader; no hard edges/regression in either. Check removal drag and inspect view if reachable, otherwise verify code paths and report untested.

---

### Task 1: Rework shadow footprint and shader

**Files:**
- Modify: `src/Renderer.cpp` (shadow fragment shader around lines 478–504; culling bounds around lines 1356–1362; shelf shadow batch 1388–1446; inspect shadow 1670–1688)
- Spec: `docs/superpowers/specs/2026-12-17-shelf-shadows-design.md`

**Interfaces:**
- Consumes: existing uniforms `uShadowOpacity`, `uModel[]`, `uStyle[]` (`rgb` shadow color, `w` lift), `m_shadowVAO`, `m_shadowShader`, `m_shLoc*`.
- Produces: same shader/uniform contract; no new public C++ API.

- [ ] **Step 1: Record the baseline and confirm no unit-test seam**

Run the existing app capture or reuse `jf_shadow_before.png`. Confirm the shadow is hidden under the row except at the last right edge. Record in the task notes that this is a visual GPU change; there is no unit-test seam, so pass/fail is screenshot comparison plus build/ctest/exit code.

- [ ] **Step 2: Replace `kShadowFS` with soft contact + forward penumbra**

In `src/Renderer.cpp` rewrite only the fragment-shader math. Use `p = vUV * 2.0 - 1.0`; treat `p.y = -0.18` as the base line (new quad offset), positive `p.y` as forward toward the camera. Build:
- smooth window product that reaches definitely zero before `|p.x| = 1` and `|p.y| = 1`;
- narrow contact band along the base line, width/depth increased by `uLift`, alpha reduced with lift;
- broad forward ellipse/penumbra extending from base toward `p.y ≈ 0.9`, alpha reduced more gently with lift;
- clamp total alpha to ≤ `0.78`; multiply by `uShadowOpacity`; output `vec4(vStyle.rgb, alpha * uShadowOpacity)` and discard zero.

Keep all calculations procedural (no texture samples).

- [ ] **Step 3: Move and widen shelf shadow quads**

In the shelf shadow batch loop replace the rotated 45° matrix with a world-aligned floor quad centered at `(item.xPos + 0.52f, -0.688f, 0.18f + shelfPushBackZ)`, scale `(0.78f, 1.0f, 1.02f)` (no rotation). Keep the batch loop, style color/lift, and one-draw-call structure unchanged. For removal shadow use the same unrotated offset/scale anchored at `removal.anchorX + 0.52f` and `z = 0.18f`, still translated by `removal.distance * kRemovalAxis`, and preserve removal opacity.

- [ ] **Step 4: Update culling support and inspect shadow placement**

Extend `shelfSupport` max z from `0.49f` to at least `1.30f` (shadow front edge) so the last shadow is not culled; keep other bounds. In the inspect-mode shadow block use the same floor height/offset convention (`y = -0.688f`, `z = curCenter.z + 0.18f`) and scale z to `1.02f * curScale` so the shared shader does not shift the glow unexpectedly. Do not change `m_shLocOpacity` or profiler draw counts.

- [ ] **Step 5: Build Release and run tests**

```powershell
Get-Process JewelPlayer,ym_bridge,SoundCloudNetworkHelper -ErrorAction SilentlyContinue | Stop-Process -Force
$vc='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$nj='C:\Program Files\JetBrains\CLion 2026.2.1\bin\ninja\win\x64\ninja.exe'
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```
Expected: link succeeds; ctest `1/1` passed.

- [ ] **Step 6: Visual verification and tuning**

Launch Release with dark theme, capture window via `PrintWindow` to `%TEMP%\jf_shadow_after_dark.png`; verify shadow is visible on floor below the row and in gaps, soft edges, covers crisp, reflections still visible. Switch `settings.cfg` to `lightTheme=1` (backup and restore after), relaunch, capture `jf_shadow_after_light.png`. Hover a case and capture `jf_shadow_after_hover.png`; play a track if possible and capture active state. Scroll the shelf and capture `jf_shadow_after_scroll.png`. Tune only numeric constants (center z, x/z scale, contact/penumbra widths and alphas) if a screenshot reveals hard edges, invisibility, or over-darkening. Restore `settings.cfg` to its original values afterward.

- [ ] **Step 7: Graceful exit and final checks**

Close the app via `CloseMainWindow()`; expected exit code `0`. Re-run `ctest`. Check `git diff --check` (line-ending warnings only are okay) and confirm only intended files changed: `src/Renderer.cpp`, spec, plan. Update spec/plan only if tuning changes a pinned decision.

- [ ] **Step 8: Stop and report**

Report changed files, verification output, screenshot paths, and any untested visual paths (inspector/removal interactions). Do not commit/push without asking the user.
