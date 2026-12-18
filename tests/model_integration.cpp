#include <huxerui/huxerui.h>
#include <huxerui/live2d.h>
#include <huxerui/testing/ui_test.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::live2d;
using namespace huxerui::testing;
using namespace std::chrono_literals;

namespace {

void Require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}

struct Fixture {
  State<ModelAsset> asset;
  State<bool> mounted;
  State<float> playback_rate;
  State<bool> external_mode;
  ModelSession active_session;
  ModelSession external_session;
  bool loaded = false;
  std::string error;
  int ready = 0;
  int external_ready = 0;
  std::vector<MotionFinished> finished;
  bool orientation_checked = false;
  bool orientation_matched = false;
};

Fixture* active = nullptr;

Task<IoResult<AsyncInputStream>> OpenManifest(RawAsset manifest) {
  co_return IoResult<AsyncInputStream>::Success(co_await manifest.OpenReadAsync());
}

Task<void> VerifyOrientation(Fixture* fixture, ModelSession session) {
  auto tex = session.Texture();
  if (!tex) co_return;
  auto snapshot = co_await tex->SnapshotAsync();
  if (!snapshot || !snapshot->HasValue()) co_return;

  // Render exact same dimensions with RenderPixels (zero delta) and compare top vs bottom half alpha centroid!
  const int w = static_cast<int>(snapshot->PixelWidth());
  const int h = static_cast<int>(snapshot->PixelHeight());
  auto direct = session.RenderPixels(w, h, 0.0, {.evaluation = {.auto_blink = false, .auto_breath = false}});
  if (!direct.Succeeded()) co_return;

  const auto snap_bytes = snapshot->Pixels();
  const auto direct_bmp = direct->ToBitmap();
  const auto direct_bytes = direct_bmp.Pixels();
  Require(snap_bytes.size() == direct_bytes.size(), "Snapshot and RenderPixels bitmap sizes differed");

  // Compute upright vs vertically-flipped L1 pixel difference to verify MetalTexture::Origin empirically!
  double diff_upright = 0.0;
  double diff_flipped = 0.0;
  const std::size_t row_bytes = static_cast<std::size_t>(w) * 4;
  for (int y = 0; y < h; ++y) {
    const auto* s_row = reinterpret_cast<const std::uint8_t*>(snap_bytes.data() + static_cast<std::size_t>(y) * row_bytes);
    const auto* d_row = reinterpret_cast<const std::uint8_t*>(direct_bytes.data() + static_cast<std::size_t>(y) * row_bytes);
    const auto* f_row = reinterpret_cast<const std::uint8_t*>(
        direct_bytes.data() + static_cast<std::size_t>(h - 1 - y) * row_bytes);
    for (std::size_t i = 0; i < row_bytes; ++i) {
      diff_upright += std::abs(static_cast<int>(s_row[i]) - static_cast<int>(d_row[i]));
      diff_flipped += std::abs(static_cast<int>(s_row[i]) - static_cast<int>(f_row[i]));
    }
  }
  const double total_samples = static_cast<double>(row_bytes) * static_cast<double>(h);
  const double mean_upright = diff_upright / total_samples;
  const double mean_flipped = diff_flipped / total_samples;
  std::cout << "MetalTexture::SnapshotAsync orientation check: mean_upright_diff=" << mean_upright
            << " mean_flipped_diff=" << mean_flipped << '\n';
  fixture->orientation_checked = true;
  fixture->orientation_matched = (mean_upright < 3.0 && mean_upright < mean_flipped * 0.25);
}

Task<void> Load(Fixture* fixture) {
  const File model_file = File(LIVE2D_TEST_MODEL_ROOT).Child("Wanko.model3.json");
  auto invalid_file = co_await LoadModelAsync(PackageSource::FromFile(File("/")));
  Require(!invalid_file.Succeeded() && invalid_file.Error().code == LoadErrorCode::InvalidPath,
          "Root directory accepted as model entry");
  auto missing = co_await LoadModelAsync(PackageSource::FromFile(File(LIVE2D_TEST_MODEL_ROOT).Child("missing.model3.json")));
  Require(!missing.Succeeded() && missing.Error().code == LoadErrorCode::Io && missing.Error().cause &&
              missing.Error().cause->code == IoErrorCode::NotFound,
          "Missing file did not preserve its IO error");
  auto limited = co_await LoadModelAsync(PackageSource::FromFile(model_file), {.file_bytes = 8});
  Require(!limited.Succeeded() && limited.Error().code == LoadErrorCode::ResourceLimit, "Byte limit not enforced");
  auto oversized = co_await LoadModelAsync(PackageSource::FromFile(model_file), {.texture_dimension = 1});
  Require(!oversized.Succeeded() && oversized.Error().code == LoadErrorCode::InvalidModel,
          "Worker texture validation did not return a load error");

  bool rejected_empty_opener = false;
  try {
    static_cast<void>(PackageSource::FromRawResource(RawResource("test", "raw/Wanko.model3.json"), {}));
  } catch (const std::invalid_argument&) {
    rejected_empty_opener = true;
  }
  Require(rejected_empty_opener, "Empty resource opener accepted");

  const std::string unsafe_manifest =
      R"({"Version":3,"FileReferences":{"Moc":"../outside.moc3","Textures":["texture.png"]}})";
  const auto manifest = RawAsset::CopyBytes(std::as_bytes(std::span(unsafe_manifest)));
  std::vector<std::string> requests;
  const auto open_manifest = [&requests, manifest](std::string path) {
    requests.push_back(std::move(path));
    return OpenManifest(manifest);
  };
  auto invalid_resource = co_await LoadModelAsync(
      PackageSource::FromRawResource(RawResource("test", "images/entry"), open_manifest));
  Require(!invalid_resource.Succeeded() && invalid_resource.Error().code == LoadErrorCode::InvalidPath &&
              requests.empty(),
          "Invalid raw key reached the opener");
  auto traversal = co_await LoadModelAsync(
      PackageSource::FromRawResource(RawResource("test", "raw/entry.model3.json"), open_manifest));
  Require(!traversal.Succeeded() && traversal.Error().code == LoadErrorCode::InvalidPath &&
              requests == std::vector<std::string>{"entry.model3.json"},
          "Raw package traversal accepted");

  requests.clear();
  const auto open_resource = [&requests](std::string path) {
    Require(path.starts_with("models/Wanko/"), "Callback path lost the raw-root-relative entry directory");
    requests.push_back(path);
    return File(LIVE2D_TEST_MODEL_ROOT).Resolve(path.substr(13)).OpenReadAsync();
  };
  const RawResource raw_entry("test", "raw/models/Wanko/Wanko.model3.json");
  auto raw_model = co_await LoadModelAsync(PackageSource::FromRawResource(raw_entry, open_resource));
  Require(raw_model.Succeeded(), "Raw model failed to load");
  Require(requests.front() == "models/Wanko/Wanko.model3.json" &&
              std::find(requests.begin(), requests.end(), "models/Wanko/Wanko.1024/texture_00.png") != requests.end(),
          "Raw dependency callback paths were incorrect");

  // Generic FromAsyncReader without raw/ prefix
  auto async_reader_model = co_await LoadModelAsync(PackageSource::FromAsyncReader(
      "Wanko.model3.json",
      [](std::string path) { return File(LIVE2D_TEST_MODEL_ROOT).Resolve(path).OpenReadAsync(); }));
  Require(async_reader_model.Succeeded(), "FromAsyncReader failed to load Wanko");

  auto result = co_await LoadModelAsync(PackageSource::FromFile(model_file));
  Require(result.Succeeded() && result->Info().parameters.size() == raw_model->Info().parameters.size(),
          "File and raw loaders produced different metadata");
  fixture->loaded = true;
  fixture->asset = std::move(result).Value();
}

[[huxerui::composable]]
View ModelStage(ModelAsset asset, Fixture* fixture) {
  const ModelSession session = UseModelSession(asset);
  fixture->active_session = session;
  auto tasks = UseTaskScope();
  if (!session.HasValue()) return Text("No session");
  return ModelView(session, {.playback_rate = fixture->playback_rate, .auto_blink = false, .auto_breath = false})
      .On<ModelEvents::Ready>([fixture, session, tasks] {
        ++fixture->ready;
        if (!fixture->orientation_checked) {
          tasks.Launch(VerifyOrientation(fixture, session));
        }
      })
      .On<ModelEvents::PlaybackFailed>([fixture](PlaybackError error) { fixture->error = error.message; })
      .On<ModelEvents::MotionFinished>([fixture](MotionFinished event) { fixture->finished.push_back(event); });
}

View App() {
  auto* fixture = active;
  fixture->asset = UseState(ModelAsset{});
  fixture->mounted = UseState(true);
  fixture->playback_rate = UseState(1.0F);
  fixture->external_mode = UseState(false);
  auto tasks = UseTaskScope();
  Lifecycle([tasks, fixture] {
    auto req = tasks.Launch(Load(fixture));
    return [req] { req.Cancel(); };
  });

  if (fixture->external_mode && fixture->external_session.HasValue()) {
    // Two simultaneous DriveMode::External views on the same session must succeed
    return Row {
      ModelView(fixture->external_session, {.drive = DriveMode::External})
          .On<ModelEvents::Ready>([fixture] { ++fixture->external_ready; })
          .With(Frame{.width = 200.0F, .height = 200.0F}),
      ModelView(fixture->external_session, {.drive = DriveMode::External})
          .On<ModelEvents::Ready>([fixture] { ++fixture->external_ready; })
          .With(Frame{.width = 200.0F, .height = 200.0F}),
    };
  }

  const ModelAsset current = fixture->asset;
  if (!current.HasValue() || !fixture->mounted) return Text("Waiting");
  return Column {
    ModelStage(current, fixture).Key("stage"),
  };
}

const ModelSession* duplicate_target = nullptr;

View DuplicateDriverApp() {
  return Row {
    ModelView(*duplicate_target, {.drive = DriveMode::ViewFrame}).With(Frame{.width = 100.0F, .height = 100.0F}),
    ModelView(*duplicate_target, {.drive = DriveMode::ViewFrame}).With(Frame{.width = 100.0F, .height = 100.0F}),
  };
}

void CheckDuplicateViewFrameRejected(const ModelAsset& asset) {
  auto session = ModelSession::Create(asset, {.mode = SessionMode::ExternalTexture}).Value();
  duplicate_target = &session;
  const Application dup_app{DuplicateDriverApp};
  bool threw = false;
  try {
    UiTest ui(dup_app);
    ui.Pump(16ms);
  } catch (const std::logic_error&) {
    threw = true;
  }
  duplicate_target = nullptr;
  session.Close();
  Require(threw, "Mounting two DriveMode::ViewFrame views on the same session did not throw std::logic_error");
}

} // namespace

int main() {
  try {
    Fixture fixture;
    active = &fixture;

    ModelSession empty;
    Require(empty.StopMotion().code == PlaybackErrorCode::Closed, "Empty session accepted StopMotion");

    {
      const Application application{App};
      UiTest ui(application);
      const auto deadline = std::chrono::steady_clock::now() + 15s;
      while ((!fixture.ready || !fixture.orientation_checked) && fixture.error.empty() &&
             std::chrono::steady_clock::now() < deadline) {
        ui.Pump(16ms);
        std::this_thread::sleep_for(1ms);
      }
      if (!fixture.error.empty()) throw std::runtime_error(fixture.error);
      Require(fixture.loaded && fixture.ready == 1, "Real model did not publish its first frame");
      Require(fixture.orientation_checked && fixture.orientation_matched,
              "MetalTexture orientation did not match upright RenderPixels output");
      ui.Pump(16ms);
      Require(ui.Find(UiSelector::Type<Image>()).Count() == 1, "Published texture was not mounted");

      const ModelSession session = fixture.active_session;
      Require(session.HasValue() && session.Status() == SessionStatus::Ready, "Active session not Ready");
      auto unknown = session.PlayMotion("unknown", 0);
      Require(!unknown.Succeeded() && unknown.Error().code == PlaybackErrorCode::UnknownMotion, "Unknown motion accepted");
      auto first = session.PlayMotion("Idle", 0, {.loop = true});
      Require(first.Succeeded(), "Idle motion rejected");
      auto denied = session.PlayMotion("TapBody", 0);
      Require(!denied.Succeeded() && denied.Error().code == PlaybackErrorCode::PriorityRejected, "Priority was ignored");
      auto second = session.PlayMotion("TapBody", 0, {.priority = 2, .force = true});
      Require(second.Succeeded() && second.Value() != first.Value(), "Playback identity was reused");
      ui.Pump(16ms);
      Require(fixture.finished.size() == 1 && fixture.finished[0].playback == first.Value() &&
                  fixture.finished[0].reason == MotionEndReason::Interrupted,
              "Interruption event mismatch");
      Require(session.StopMotion().code == PlaybackErrorCode::None, "Stop failed");
      ui.Pump(16ms);
      Require(fixture.finished.size() == 2 && fixture.finished[1].reason == MotionEndReason::Stopped,
              "Stop event missing");

      fixture.playback_rate = 8.0F;
      ui.Pump();
      auto fast = session.PlayMotion("TapBody", 0, {.force = true});
      Require(fast.Succeeded(), "Fast motion rejected");
      for (int frame = 0; frame < 19; ++frame) ui.Pump(std::chrono::duration<double>(1.0 / 60.0));
      Require(std::any_of(fixture.finished.begin(), fixture.finished.end(), [&](const MotionFinished& event) {
        return event.playback == fast.Value() && event.reason == MotionEndReason::Completed;
      }), "Eightfold playback was truncated by the frame-time cap");
      fixture.playback_rate = 1.0F;

      // Unmount closes UseModelSession cleanly
      fixture.mounted = false;
      ui.Pump();
      Require(session.Status() == SessionStatus::Closed && session.StopMotion().code == PlaybackErrorCode::Closed,
              "Unmount did not close UseModelSession");

      // Remount creates a fresh Ready session
      const auto previous_ready = fixture.ready;
      fixture.mounted = true;
      const auto remount_deadline = std::chrono::steady_clock::now() + 15s;
      while (fixture.ready == previous_ready && fixture.error.empty() &&
             std::chrono::steady_clock::now() < remount_deadline) {
        ui.Pump(16ms);
        std::this_thread::sleep_for(1ms);
      }
      Require(fixture.error.empty() && fixture.ready == previous_ready + 1, "Asset remount did not become ready");

      // Test DriveMode::External with two simultaneous passive views
      const ModelAsset loaded_asset = fixture.asset;
      fixture.external_session = ModelSession::Create(loaded_asset, {.mode = SessionMode::ExternalTexture}).Value();
      Require(fixture.external_session.Render(256, 256, 1.0 / 60.0).code == PlaybackErrorCode::None,
              "External session Render failed");
      fixture.external_mode = true;
      for (int f = 0; f < 4; ++f) ui.Pump(16ms);
      Require(fixture.external_ready == 2, "Two simultaneous DriveMode::External views did not both become Ready");
      Require(ui.Find(UiSelector::Type<Image>()).Count() == 2, "Both External views did not mount Image");
      fixture.external_mode = false;
      ui.Pump();
      fixture.external_session.Close();
    }

    // Duplicate DriveMode::ViewFrame check (standalone fixture)
    const ModelAsset loaded_asset = LoadModel(
        PackageSource::FromFile(File(LIVE2D_TEST_MODEL_ROOT).Child("Wanko.model3.json"))).Value();
    CheckDuplicateViewFrameRejected(loaded_asset);

    std::cout << "Live2D v2 UI integration, UseModelSession, DriveMode::ViewFrame/External, and Metal orientation passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
