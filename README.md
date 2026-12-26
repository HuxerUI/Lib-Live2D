# HuxerUI Live2D

Load, simulate, and render Live2D Cubism `.model3.json` characters in HuxerUI applications and headless offscreen pipelines.

`HuxerUI::Live2D` centers on a unified `ModelSession` covering declarative UI (`UseModelSession` + `ModelView`), offscreen GPU rendering (`SessionMode::ExternalTexture` / `PixelsOnly`), and pure-CPU simulation (`SessionMode::SimulationOnly` + `<huxerui/live2d_render_data.h>`). All platform shaders are embedded inside the library or JS bundle — no `Install()` hook or extra shader-copy step is required.

## Showcase

![Haru, Mao, and Hiyori blinking, tilting their heads, and changing expressions](docs/showcase/characters.webp)

Haru, Mao, and Hiyori from the [preview app](examples/preview/) were rendered offscreen with `ModelSession::RenderPixels()`.

## Platform support

All six HuxerUI platforms are supported with embedded shaders:

| Platform | Backend | Notes |
| --- | --- | --- |
| macOS (arm64, x86_64) | Metal (`macos::MetalTexture`) | Xcode (offline `.metallib` or runtime MSL fallback) |
| iOS (arm64 device & Simulator) | Metal (`ios::MetalTexture`) | Xcode (offline `.metallib` or runtime MSL fallback) |
| Windows (x86_64, x86) | D3D11 (`windows::D3D11Texture`) | Hardware D3D11 with WARP fallback |
| Android (arm64-v8a, x86, x86_64) | OpenGL ES 2 / EGL (`android::GlTexture`) | JDK 17; Cubism 5 R5 has no `armeabi-v7a` Core |
| Linux (x86_64, arm64) | OpenGL 3.2 (`linux::GlTexture`) | GTK 4.6+, GLEW; auto-detects EGL for headless `PixelsOnly`; `arm64` falls back to Cubism 5 R5 experimental Core |
| Web (WASM) | Cubism Web / WebGL (`web::VideoFrameTexture`) | Emscripten, Node.js, browser `VideoFrame`; async APIs only |

See [tests/README.md](tests/README.md) for test commands and validation records, and [docs/cubism-sdk.md](docs/cubism-sdk.md) for SDK/toolchain details.

## Requirements & preview

Requires HuxerUI SDK 0.8.0+, a C++20 toolchain, CMake 3.20+, Python 3, and Cubism Native/Web 5 R5 (`5-r.5`).

Download the pinned Cubism SDKs into `.cache/cubism`:

```sh
python3 tools/fetch_cubism.py
```

Run or build the bundled preview (Mao, Haru, and Hiyori under `examples/preview/resources/raw/`):

```sh
cd examples/preview
huxerui run windows   # or macos / web
huxerui build android --java-home /path/to/jdk17
huxerui build ios
```

For Web, install bundler tools in the repository root first:

```sh
npm install --prefix .cache/web-tools --no-audit --no-fund esbuild@0.25.12 typescript@5.9.3
```

## Installation

Add `HuxerUI::Live2D` after `huxerui_add_app(...)` in your `CMakeLists.txt`:

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::Live2D
    URL "https://github.com/HuxerUI/Lib-Live2D.git"
    COMMIT "<full-commit-sha>"
)
```

Include `<huxerui/live2d.h>` and use `huxerui::live2d`. To use an external Cubism 5 R5 checkout, set `LIVE2D_CUBISM_NATIVE_ROOT` or `LIVE2D_CUBISM_WEB_ROOT` (CMake cache or environment variable). Downstream libraries that want optional integration can include `cmake/CubismProbe.cmake` to check `LIVE2D_CUBISM_AVAILABLE` before calling `add_subdirectory()`.

## Quick start

### Declarative UI

```cpp
#include <huxerui/huxerui.h>
#include <huxerui/live2d.h>

using namespace huxerui;
using namespace huxerui::live2d;

[[huxerui::composable]]
View CharacterView(File manifest) {
  auto asset = UseState(ModelAsset{});
  auto paused = UseState(false);
  auto tasks = UseTaskScope();

  Lifecycle([tasks, manifest, asset] {
    auto req = tasks.Launch([manifest, asset]() -> Task<void> {
      auto loaded = co_await LoadModelAsync(PackageSource::FromFile(manifest));
      if (loaded.Succeeded()) asset = std::move(loaded).Value();
    });
    return [req] { req.Cancel(); };
  });

  const ModelAsset loaded = asset;
  const ModelSession session = UseModelSession(loaded);
  if (!session.HasValue()) return Text("Loading...");

  return Column {
    ModelView(session, {.paused = paused})
        .On<ModelEvents::Ready>([session, loaded] {
          for (const auto& group : loaded.Info().motion_groups) {
            if (!group.motions.empty()) {
              session.PlayMotion(group.name, 0, {.loop = true});
              break;
            }
          }
        })
        .With(Frame{.width = 360.0F, .height = 480.0F}),
    Button(paused ? "Resume" : "Pause").OnClick([paused] { paused = !paused; }),
  }.With(Spacing(8.0F));
}
```

Use `DriveMode::External` on `ModelView` to passively preview a session rendered externally. See [examples/preview/src/app.cpp](examples/preview/src/app.cpp) for bundled `RawResource` loading, character switching, error retries, and localization.

### Headless & offscreen rendering

`LoadModel()` and `ModelSession::Create()` work synchronously on any Native thread without a HuxerUI `Runtime`:

```cpp
auto asset = LoadModel(PackageSource::FromFile(File("/path/to/Mao.model3.json"))).Value();
const auto yaw = asset.FindParameter("ParamAngleX").value_or(ParameterHandle{});
const auto mouth = asset.FindParameter("ParamMouthOpenY").value_or(ParameterHandle{});

auto session = ModelSession::Create(asset, {.mode = SessionMode::PixelsOnly}).Value();
session.Reset({.blink_seed = 42});

std::vector<std::byte> rgba(1080 * 1920 * 4);
const std::array writes{ParameterWrite{yaw, 18.0F}, ParameterWrite{mouth, 0.85F}};
session.RenderPixelsInto(
    1080, 1920, 1.0 / 30.0,
    {.evaluation = {.stabilize_physics = true, .parameters = writes},
     .camera = {.fit = ImageFit::Contain, .zoom = 1.4F}},
    rgba, 1080 * 4);
session.Close();
```

Use `SessionMode::ExternalTexture` + `session.Render(...)` for zero-copy GPU texture publication, or `SessionMode::SimulationOnly` with `<huxerui/live2d_render_data.h>` (`InspectTextures` / `InspectRenderFrame`) for custom renderers.

## Documentation

- [Architecture and design](docs/live2d-design.md)
- [Cubism SDK setup and compatibility](docs/cubism-sdk.md)
- [Tests and validation records](tests/README.md)
- [Public API](include/huxerui/live2d.h) · [Custom renderer data API](include/huxerui/live2d_render_data.h)

## License

Wrapper code is licensed under the [MIT License](LICENSE). Cubism SDK components and sample models remain under their respective licenses; see [examples/preview/resources/raw/model_licenses/NOTICE.txt](examples/preview/resources/raw/model_licenses/NOTICE.txt) and [CubismSdkForNative-LICENSE.txt](examples/preview/resources/raw/model_licenses/CubismSdkForNative-LICENSE.txt).
