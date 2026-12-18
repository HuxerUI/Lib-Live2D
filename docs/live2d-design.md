# HuxerUI::Live2D v2 Architecture & Design

This document describes the clean-slate v2 architecture of `HuxerUI::Live2D`, designed to serve both declarative HuxerUI UI applications and headless real-time/offline media engines (such as `Lib-AVKit` with bgfx compositing, face/body tracking, lip-sync DSP, and MP4 export).

## Goals and Scope

- **One unified runtime (`ModelSession`)** serving UI (`UseModelSession` + `ModelView`), headless GPU offscreen rendering (`SessionMode::ExternalTexture` / `PixelsOnly`), and pure-CPU simulation (`SessionMode::SimulationOnly` + `<huxerui/live2d_render_data.h>` for custom renderers such as `CubismRenderer_Bgfx`).
- **Zero-allocation real-time parameter/part pipeline**: load-time `O(1)` pre-resolved `ParameterHandle` / `PartHandle`, `BeforePhysics` as the default evaluation stage, non-accumulating paused evaluation, and `stabilize_physics` + `Reset(blink_seed)` + `MotionOptions::start_time_seconds` for deterministic video timeline seeking.
- **Value-safe unified loading (`PackageSource`)**: local `File`, `RawResource`, owned `MemoryPackage`, synchronous `ReadResource` (`ResourceCatalog`), and generic `OpenResourceAsync`, exposed through `LoadModel()` (Runtime-free Native sync) and `LoadModelAsync()` (all 6 platforms).
- **Zero external shader deployment**: single embedded Metal library via Metal Function Constants (replacing 477 external `.metallib` files and `live2d_configure_app()`), inline WebGL shaders in `live2d-web.js`, and existing embedded GL/D3D11 shaders.
- **Optional CMake integration**: environment variable SDK discovery, read-only `cmake/CubismProbe.cmake`, optional stub fallback (`LIVE2D_ALLOW_MISSING_SDK`), and CPU-only builds (`LIVE2D_BUILD_GPU_BACKENDS=OFF`).

Out of scope: camera/mic capture, face/pose inference, audio decoding/FFT lip-sync DSP, archive extraction, HTTP downloads, and global asset caches.

## Public Identity

| Item | Identity |
| --- | --- |
| Public CMake target | `HuxerUI::Live2D` |
| Implementation target | `huxerui_live2d` |
| C++ namespace | `huxerui::live2d` |
| Main public header | `<huxerui/live2d.h>` |
| Custom renderer header | `<huxerui/live2d_render_data.h>` |

## Layered Architecture

1. **Layer 1 — Package & Asset (`PackageSource`, `LoadModel`, `LoadModelAsync`, `ModelAsset`)**:
   - Normalizes and validates package-relative paths, enforces `LoadLimits`, parses `.model3.json` + per-motion timing (`Meta.Duration`, fade-in/fade-out) + `EyeBlink`/`LipSync` groups, decodes PNG textures (Native) or `ImageBitmap` (Web), and builds `O(1)` parameter/part lookup tables.
2. **Layer 2 — Simulation Core (`ModelSession::Step`, `SessionMode::SimulationOnly`)**:
   - Owns Cubism Core model, motions (`start_time_seconds`), expressions, deterministic `SeededEyeBlink` (seeded PRNG replacing `rand()`), `CubismBreath`, `CubismPhysics` (`Evaluate` + `Stabilization`), `CubismPose`, and dual-snapshot parameter/part caches (`post_effects_` and `post_physics_`).
   - Evaluation order:
     ```text
     LoadParameters -> Motion -> SaveParameters
       -> SeededEyeBlink -> Expression -> Breath
       -> snapshot post_effects_
       -> BeforePhysics ParameterWrite (default)
       -> Physics (Stabilization or Evaluate) -> Pose
       -> snapshot post_physics_ & post_pose_parts_
       -> AfterPhysics ParameterWrite & PartOpacityWrite
       -> CoreModel::Update
     ```
   - `Reset(ResetOptions)` resets parameters to defaults, part opacities to initial values, clears motions/expressions/events, recreates `_physics`/`_pose`/`_breath`, and reseeds `SeededEyeBlink` without reallocating GPU surfaces.
3. **Layer 3 — Headless Offscreen GPU & Readback (`ModelSession::Render`, `RenderPixelsInto`, `ReadPixelsInto`)**:
   - `Camera2D` (`fit`, `zoom`, `offset`) computes aspect-preserving projections for arbitrary pixel dimensions (e.g., 16:9 / 9:16) and matching inverse hit-testing.
   - Premultiplied sRGB RGBA8 output preserves additive glow (`A == 0, RGB > 0`); `RenderedPixels::ToBitmap()` explicitly converts to straight-alpha `huxerui::Bitmap`.
   - `RenderPixelsInto` writes top-down premultiplied RGBA8 into caller-owned storage with zero per-frame heap allocation and skips `ExternalTexture::Publish()` copy overhead.
   - Optional `<huxerui/live2d_render_data.h>` exposes `InspectTextures()` and `InspectRenderFrame()` for custom GPU renderers (`CubismRenderer_Bgfx`).
4. **Layer 4 — Thin Declarative UI Shell (`UseModelSession`, `ModelView`)**:
   - `UseModelSession(asset)` returns a stable-identity `ModelSession` starting in `SessionStatus::Preparing`, transitioning to `Ready` or `Failed` (preserving `LastError()`), and automatically calling `Close()` on asset replacement or unmount.
   - `ModelView(session, options)` supports `DriveMode::ViewFrame` (single UI driver per session) and `DriveMode::External` (passive zero-copy preview of externally rendered sessions).

## Concurrency & Lock Hierarchy

- `CubismLifecycleMutex`: guards Cubism framework startup/shutdown and load-time `CubismIdManager` interning (never acquired in per-frame rendering).
- Per-session `SessionMutex`: serializes mutable operations on one `ModelSession`; `Status()`, `LastError()`, and `Texture()` are safely readable across threads.
- `AndroidEglMutex`: serializes Android's shared `EGLContext` across `PreparePlatformSurfaceAsync` and `GlSurface` operations.
- `D3dContextMutex`: serializes Windows shared `ID3D11Device` / `ID3D11DeviceContext` across `PreparePlatformSurfaceAsync` and `D3dSurface` operations.
- Shared Native graphics contexts (Windows D3D11, macOS/iOS Metal, Android EGL, Linux GDK/headless EGL) are retained on `CubismGraphicsContext(runtime)` so switching characters reuses compiled shaders instead of rebuilding them; Windows, macOS, iOS, and Android run asynchronous shader/device preparation on a per-context `WorkerSequence`.

## Platform Matrix

| Platform | GPU Backend | Shader Packaging | Headless Non-UI Thread |
| --- | --- | --- | --- |
| macOS | Metal (`macos::MetalTexture`) | Embedded `.metallib` (Function Constants) or embedded MSL source fallback | Full support (`.app`, CLI, CTest, `.dylib`) |
| iOS | Metal (`ios::MetalTexture`) | Embedded `.metallib` (Function Constants) or embedded MSL source fallback | Full support (foreground GPU rule applies) |
| Android | EGL Pbuffer + GLES2 (`android::GlTexture`) | Embedded GLSL | Full support (serialized via `AndroidEglMutex`) |
| Windows | D3D11 (`windows::D3D11Texture`) | Embedded HLSL | Full support (Win7 compat uses `PixelsOnly`) |
| Linux | GDK GL (`ExternalTexture`) + EGL Surfaceless (`PixelsOnly`) | Embedded GLSL | `PixelsOnly` / `SimulationOnly` displayless; `ExternalTexture` GDK-thread affine |
| Web | Cubism Web + WebGL (`web::VideoFrameTexture`) | Inline GLSL inside `live2d-web.js` | Main-thread `CreateAsync` / `LoadModelAsync` |
