# Track Start Animation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the “fly into the dock cover slot” start animation with a polished cover glide along a soft arc to the centre of the dock that fades out; the dock miniature stays visible from the first frame and there is no flash.

**Architecture:** Change only the flying-case interpolation in `Renderer.cpp` (target = dock centre, soft arc, slight bank, breathe, shrink, fade) and keep the dock cover always drawn in `main.cpp`. No new draw calls, textures, shaders or state variables.

**Tech Stack:** C++20, OpenGL, Dear ImGui.

**Spec:** docs/superpowers/specs/2026-12-17-track-start-animation-design.md

## Global Constraints

- Keep one instanced case draw call; no new shaders/FBO/blur/textures.
- Do not change dock layout, buttons, flight duration, scene shadows, UI material, or text.
- No glow, flash, wave or gradient overlays in the dock.
- Do not commit/push; existing uncommitted shadow and Calm Glass changes stay untouched.
- Dark and light themes both supported.

## Review Focus

1. **Mid-flight frame** — box is visibly between shelf and dock centre, not already faded or hidden behind UI.
2. **No flash in dock** — dock background/buttons stay constant during the transition; no gradient overlay.
3. **Dock cover always present** — every frame of the flight shows the full dock miniature; no empty/loading state.
4. **Smooth dissolve** — ghost alpha reaches zero by `ease 0.90`; no pop at the end.
5. **Next-track / rapid switching** — repeated starts keep reveal finite and reset cleanly.

---

### Task 1: Dissolve flight and dock cover fade

**Files:**
- Modify: `src/Renderer.cpp` (flight block 1655–1693)
- Modify: `src/main.cpp` (dock block 5506–5560)
- Spec: `docs/superpowers/specs/2026-12-17-track-start-animation-design.md`

**Interfaces:**
- Consumes: `discFlightProgress`, `dockCoverCenter`, `dockCoverSize`, `g_lyricsInspectMode`, `g_selectedTrack`, `displayTrackIdx`, `hudAlpha`.
- Produces: no new public interfaces.

- [x] **Step 1: Retarget the flying box in `src/Renderer.cpp`**

- `landing` x = `m_width * 0.5f`, y from `dockCoverCenter.y`, keep `targetDepth`.
- `screen = mix(start, landing, ease)` with soft upward arc `screen.y -= 20.0f * 4 * t * (1 - t)`.
- `shrinkT = smoothstep(0.10f, 0.88f, ease)`, `curScale = mix(1.0f, dockScale * 0.55f, shrinkT) * (1 + 0.035f * sin(pi * t))`, `dockScale = length(coverTop - coverBottom) / kBoxH`.
- `curYaw = mix(45.0f, 0.0f, ease)`, soft bank `-5.0f * sin(pi * t) * (1 - 0.35f * ease)`.
- `alpha = 1.0f - smoothstep(0.44f, 0.90f, ease)`.

- [x] **Step 2: Keep the dock miniature always visible in `src/main.cpp`**

- Remove `dockFlight`/`coverReveal` gating from the dock cover drawing.
- Draw the cover at full size with `hudAlpha` on every frame, including during the flight; no bloom, glow, wave or gradient drawing in the dock.

- [x] **Step 3: Build and verify**

Run: `ninja -C cmake-build-release` (vcvars64), then `ctest --test-dir cmake-build-release --output-on-failure`.
Expected: build succeeds, 1/1 passed, graceful exit 0.
Capture mid-flight and settled screenshots; check Review Focus items.
