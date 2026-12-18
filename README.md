# HuxerUI Live2D

Load, simulate, and render Live2D Cubism `.model3.json` characters in HuxerUI applications and headless media pipelines (such as `Lib-AVKit` with bgfx compositing, face/body tracking, lip-sync DSP, and offline video export).

`HuxerUI::Live2D` provides one unified session architecture (`ModelSession`) serving:

- **Declarative HuxerUI UI**: `UseModelSession()` + `ModelView()` with `DriveMode::ViewFrame` (automatic UI frame rendering) and `DriveMode::External` (passive zero-copy preview of externally rendered sessions).
- **Headless offscreen GPU rendering**: `ModelSession::Create()` on any thread without a HuxerUI `Runtime` or `.app` bundle, supporting `SessionMode::ExternalTexture` (zero-copy mailbox), `SessionMode::PixelsOnly` (caller-buffer `RenderPixelsInto` / `RenderPixels` / `ReadPixelsInto` with premultiplied RGBA8 output and `RenderedPixels::ToBitmap()`), arbitrary aspect ratios via `Camera2D`, and custom `clear_color`.
- **Pure-CPU simulation & custom renderers**: `SessionMode::SimulationOnly` (zero GPU resources, optionally built with `-DLIVE2D_BUILD_GPU_BACKENDS=OFF`) and `<huxerui/live2d_render_data.h>` (`InspectTextures`, `InspectRenderFrame`) for custom GPU backends such as `CubismRenderer_Bgfx`.
- **Real-time tracking & deterministic timeline seeking**: load-time `O(1)` pre-resolved `ParameterHandle` / `PartHandle`, `ParameterWrite` defaulting to `ParameterStage::BeforePhysics` so face/body/lip-sync inputs naturally drive Live2D hair and cloth physics without polluting saved motion baselines, `PartOpacityWrite`, `EvaluationOptions::stabilize_physics`, `MotionOptions::start_time_seconds`, and deterministic `Reset(ResetOptions)` with seeded eye-blink PRNG.
- **Zero external shader deployment**: all 6 platforms embed their shaders directly inside the library or JS bundle — no `live2d_configure_app()`, no `FrameworkMetallibs`, and no external `live2d-shaders` directory.

The preview under `examples/preview/` includes three official sample characters: Mao, Haru, and Hiyori.

## Platform support

| Platform | Backend | Validation status (v2) |
| --- | --- | --- |
| macOS arm64 | Metal (`macos::MetalTexture`) | Built (`example_live2d.app` + plain non-`.app` CTest binaries); headless CPU/GPU, `BeforePhysics` hair physics, deterministic reset, `Camera2D`, `UseModelSession`/`ModelView`, CPU-only, stub backend, and upright `SnapshotAsync` orientation tests passed |
| iOS Simulator (arm64 + x86_64) | Metal (`ios::MetalTexture`) | Built and signed universal Simulator app (`Live2D Preview.app`); runtime simulator UI checks pending |
| Android arm64-v8a | OpenGL ES / EGL (`android::GlTexture`) | Debug APK built cleanly; physical device runtime checks pending |
| Web | Cubism Web / WebGL / `VideoFrame` | Emscripten preview built (`example_live2d.js`); TypeScript check, inline shader bundling, and Node Core contract tests (`BeforePhysics`, `SeededEyeBlink`, metadata, 8x timing, deferred context cleanup) passed; browser pixel checks pending |
| Windows | D3D11 (`windows::D3D11Texture`) | Implemented; host build and runtime checks pending |
| Linux x86_64 | GDK GL + EGL Surfaceless (`PixelsOnly`) | Implemented; host build and runtime checks pending |

See [validation records](tests/README.md) for exact test commands and coverage. Older Apple OS compatibility is not established for the pinned Core binaries; see [SDK compatibility](docs/cubism-sdk.md#toolchains-and-compatibility).

## Requirements

- HuxerUI SDK and CLI (tested with version 0.8.0).
- A C++20 toolchain, CMake 3.20+, and the platform tools required by HuxerUI.
- Python 3 for downloading the pinned Cubism SDKs.
- Cubism Native and/or Web 5 R5 (`5-r.5`).
- A model package you have permission to use, including its `.model3.json` and every referenced dependency.

Android builds use JDK 17. Apple builds use Xcode (offline `.metallib` compilation when `MetalToolchain` is installed, or automatic embedded MSL source compilation at runtime when `MetalToolchain` is absent). Linux GPU builds require GTK 4.6+, GLEW, and optionally EGL (`LIVE2D_LINUX_HEADLESS_EGL=ON`) for displayless `PixelsOnly` rendering. Web builds require Node.js, npm, Emscripten, and browser support for `VideoFrame`.

## Try the preview

From this repository's root, download the dependencies:

```sh
python3 tools/fetch_cubism.py
```

The script verifies pinned archive hashes and extracts both SDKs into `.cache/cubism`. The preview already includes Mao, Haru, and Hiyori under `examples/preview/resources/raw/`.

Build or run the preview with HuxerUI:

```sh
cd examples/preview
huxerui run macos
huxerui build android --java-home /path/to/jdk17
huxerui build ios
```

For Web, install the npm bundler dependencies in this repository root first:

```sh
npm install --prefix .cache/web-tools --no-audit --no-fund esbuild@0.25.12 typescript@5.9.3
cd examples/preview
huxerui run web
```

## Add the library to your application or sub-library

### HuxerUI application

In your application's `CMakeLists.txt`, after creating `my_app`:

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Live2D
    URL "https://github.com/HuxerUI/Lib-Live2D.git"
    TAG "v0.2.0"
)
```

Include `<huxerui/live2d.h>` (and optionally `<huxerui/live2d_render_data.h>`) and use the `huxerui::live2d` namespace. No `Install()` call and no `live2d_configure_app()` step are required on any platform.

Set `LIVE2D_CUBISM_NATIVE_ROOT` or `LIVE2D_CUBISM_WEB_ROOT` (via CMake cache variable or environment variable) to override the default `.cache/cubism` location.

### Optional sub-library integration (e.g., `Lib-AVKit`)

Downstream libraries can probe SDK availability without triggering a CMake `FATAL_ERROR`:

```cmake
include("${LIVE2D_DIR}/cmake/CubismProbe.cmake")
if (LIVE2D_CUBISM_AVAILABLE)
    add_subdirectory("${LIVE2D_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/live2d")
    target_link_libraries(my_engine PRIVATE HuxerUI::Live2D)
endif ()
```

Additional CMake options:

| Option | Default | Effect |
| --- | --- | --- |
| `LIVE2D_ALLOW_MISSING_SDK` | `OFF` | When `ON` and Cubism SDK is missing, builds a stub `HuxerUI::Live2D` whose loaders return `LoadErrorCode::UnsupportedBackend` |
| `LIVE2D_BUILD_GPU_BACKENDS` | `ON` | When `OFF`, builds pure-CPU `SessionMode::SimulationOnly` + `live2d_render_data.h` without Metal/GL/D3D GPU dependencies |
| `LIVE2D_LINUX_HEADLESS_EGL` | `ON` | Enables displayless `EGL_PLATFORM_SURFACELESS_MESA` backend for `SessionMode::PixelsOnly` on Linux |

## Load a model (`PackageSource`)

Every loading entry point accepts a value-safe `PackageSource`:

| Factory | Sync `LoadModel()` | Async `LoadModelAsync()` | Use case |
| --- | --- | --- | --- |
| `PackageSource::FromFile(file)` | Native | All platforms | Local filesystem (or Web VFS) `.model3.json` |
| `PackageSource::FromMemory(entry, files)` | Native | All platforms | Owned `MemoryPackage` (`std::map<std::string, Bytes>`) |
| `PackageSource::FromReader(entry, callback)` | Native | Native | Lazy sync callback (e.g., `ResourceCatalog` / archive reader) |
| `PackageSource::FromRawResource(res, opener)` | — | All platforms | HuxerUI generated `RawResource` + `OpenResourceAsync` |
| `PackageSource::FromAsyncReader(entry, opener)` | — | All platforms | Generic `OpenResourceAsync` without `raw/` prefix |

Sync loading requires no HuxerUI `Runtime` or `TaskScope` and works on any Native thread:

```cpp
auto loaded = LoadModel(PackageSource::FromFile(File("/path/to/Avatar/Avatar.model3.json")));
if (!loaded.Succeeded()) {
  // Inspect loaded.Error().code, .path, .message, and optional .cause
}
const ModelAsset asset = std::move(loaded).Value();
```

## Declarative UI (`UseModelSession` + `ModelView`)

Use `UseModelSession(asset)` at the top level of a composable to asynchronously prepare a stable-identity `ModelSession` and automatically `Close()` it on asset change or unmount:

```cpp
#include <huxerui/huxerui.h>
#include <huxerui/live2d.h>

using namespace huxerui;
using namespace huxerui::live2d;

Task<void> LoadCharacter(File manifest, State<ModelAsset> asset, State<std::string> status) {
  auto result = co_await LoadModelAsync(PackageSource::FromFile(std::move(manifest)));
  if (!result.Succeeded()) {
    status = result.Error().path + ": " + result.Error().message;
    co_return;
  }
  asset = std::move(result).Value();
  status = "Preparing graphics...";
}

[[huxerui::composable]]
View CharacterView(File manifest) {
  auto asset = UseState(ModelAsset{});
  auto status = UseState(std::string("Loading model..."));
  auto paused = UseState(false);
  auto tasks = UseTaskScope();

  Lifecycle([tasks, manifest, asset, status] {
    auto request = tasks.Launch(LoadCharacter(manifest, asset, status));
    return [request] { request.Cancel(); };
  });

  const ModelAsset loaded = asset;
  const ModelSession session = UseModelSession(loaded);
  if (!session.HasValue()) return Text(status);

  return Column {
    ModelView(session, {.paused = paused})
        .On<ModelEvents::Ready>([session, loaded, status] {
          status = "Ready";
          for (const auto& group : loaded.Info().motion_groups) {
            if (group.motions.empty()) continue;
            auto result = session.PlayMotion(group.name, 0, {.loop = true});
            if (!result.Succeeded()) status = result.Error().message;
            break;
          }
        })
        .On<ModelEvents::HitAreaTapped>([status](std::string name) { status = "Tapped: " + name; })
        .On<ModelEvents::PlaybackFailed>([status](PlaybackError error) { status = error.message; })
        .With(Frame{.width = 360.0F, .height = 480.0F}),
    Text(status),
    Button(paused ? "Resume" : "Pause").OnClick([paused] { paused = !paused; }),
  }.With(Spacing(8.0F));
}
```

For bundled raw resources, model switching, retry handling, and localization, see [examples/preview/src/app.cpp](examples/preview/src/app.cpp).

To display a session driven externally (e.g., by an AV capture/compositor thread), pass `DriveMode::External`:

```cpp
ModelView(external_session, {.drive = DriveMode::External, .camera = {.fit = ImageFit::Contain}})
```

Multiple `DriveMode::External` views may share one session; at most one mounted `DriveMode::ViewFrame` view may drive a session at a time.

## Headless offscreen rendering & face/lip-sync driving

Create a `ModelSession` on any Native thread without mounting a UI tree or `Runtime`, pre-resolve `ParameterHandle` / `PartHandle` once from `ModelAsset`, and render transparent premultiplied RGBA8 frames directly into an `ExternalTexture` mailbox or caller-owned pixel buffer:

```cpp
auto asset = LoadModel(PackageSource::FromFile(File("/path/to/Mao.model3.json"))).Value();
const auto yaw = asset.FindParameter("ParamAngleX").value_or(ParameterHandle{});
const auto mouth_open = asset.FindParameter("ParamMouthOpenY").value_or(ParameterHandle{});

auto session = ModelSession::Create(asset, {.mode = SessionMode::PixelsOnly}).Value();
session.Reset({.blink_seed = 42});

std::vector<std::byte> frame_rgba(1080 * 1920 * 4);
const std::array writes{
    ParameterWrite{yaw, 18.0F},         // defaults to Override, weight 1.0, BeforePhysics
    ParameterWrite{mouth_open, 0.85F},
};

// First frame after timeline Seek: settle physics immediately with stabilize_physics = true
session.RenderPixelsInto(
    1080, 1920, 1.0 / 30.0,
    {
        .evaluation = {.stabilize_physics = true, .parameters = writes},
        .camera = {.fit = ImageFit::Contain, .zoom = 1.4F, .offset = {0.0F, -0.15F}},
    },
    frame_rgba, 1080 * 4);

session.Close();
```

For zero-copy GPU compositing (e.g., bgfx), use `SessionMode::ExternalTexture`, call `session.Render(width, height, delta, frame_options)`, and obtain the platform `ExternalTexture` via `session.Texture()`. For custom GPU renderers (`CubismRenderer_Bgfx`), include `<huxerui/live2d_render_data.h>` and pair `SessionMode::SimulationOnly` + `session.Step(...)` with `InspectTextures(asset)` and `InspectRenderFrame(session, width, height, camera)`.

## Further documentation

- [Architecture and design (v2)](docs/live2d-design.md)
- [SDK setup and compatibility](docs/cubism-sdk.md)
- [Tests and validation records](tests/README.md)
- [Public API](include/huxerui/live2d.h)
- [Custom renderer data API](include/huxerui/live2d_render_data.h)

## License

The wrapper is available under the [MIT License](LICENSE). Cubism SDK components and sample models retain their own license terms; this repository's license does not cover them. The bundled models include [source and license notices](examples/preview/resources/raw/model_licenses/NOTICE.txt) and the [unmodified upstream license notice](examples/preview/resources/raw/model_licenses/CubismSdkForNative-LICENSE.txt).
