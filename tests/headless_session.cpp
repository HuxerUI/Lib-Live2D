#include <huxerui/live2d.h>
#include <huxerui/live2d_render_data.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::live2d;

namespace {

void Require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

Bytes ReadFileBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) throw std::runtime_error("Cannot open fixture file: " + path.string());
  const auto size = input.tellg();
  input.seekg(0, std::ios::beg);
  Bytes bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    input.read(reinterpret_cast<char*>(bytes.data()), size);
  }
  return bytes;
}

MemoryPackage LoadDirectoryIntoMemory(const std::filesystem::path& root) {
  MemoryPackage package;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    if (!entry.is_regular_file()) continue;
    const auto rel = std::filesystem::relative(entry.path(), root).generic_string();
    package.emplace(rel, ReadFileBytes(entry.path()));
  }
  return package;
}

void CheckSyncPackageSources(const ModelAsset& wanko_file) {
  // 1. FromMemory (with unrelated extra file that must not break loading)
  auto memory_files = LoadDirectoryIntoMemory(LIVE2D_TEST_MODEL_ROOT);
  memory_files.emplace("unused_extra.bin", Bytes{std::byte{0x42}, std::byte{0x43}});
  auto mem_loaded = LoadModel(PackageSource::FromMemory("Wanko.model3.json", std::move(memory_files)));
  Require(mem_loaded.Succeeded(), "FromMemory failed to load Wanko");
  Require(mem_loaded->Info().parameters.size() == wanko_file.Info().parameters.size(),
          "FromMemory parameter count mismatch");
  Require(mem_loaded->Info().parts.size() == wanko_file.Info().parts.size(),
          "FromMemory part count mismatch");

  // 2. FromReader (lazy callback simulating Lib-AVKit ResourceCatalog)
  std::vector<std::string> requested;
  const std::filesystem::path wanko_root(LIVE2D_TEST_MODEL_ROOT);
  auto reader_source = PackageSource::FromReader(
      "Wanko.model3.json",
      [&requested, wanko_root](std::string_view rel) -> IoResult<Bytes> {
        requested.emplace_back(rel);
        const auto full = wanko_root / std::filesystem::path(std::string(rel));
        if (!std::filesystem::exists(full)) {
          return IoResult<Bytes>::Failure({IoErrorCode::NotFound, std::string(rel)});
        }
        return IoResult<Bytes>::Success(ReadFileBytes(full));
      });
  auto reader_loaded = LoadModel(reader_source);
  Require(reader_loaded.Succeeded(), "FromReader failed to load Wanko");
  Require(!requested.empty() && requested.front() == "Wanko.model3.json", "FromReader did not request manifest first");
  Require(reader_loaded->Info().motion_groups.size() == wanko_file.Info().motion_groups.size(),
          "FromReader motion groups mismatch");

  // Missing file via FromReader preserves IoError::NotFound
  auto missing_reader = LoadModel(PackageSource::FromReader(
      "missing.model3.json",
      [](std::string_view rel) -> IoResult<Bytes> {
        return IoResult<Bytes>::Failure({IoErrorCode::NotFound, std::string(rel)});
      }));
  Require(!missing_reader.Succeeded() && missing_reader.Error().code == LoadErrorCode::Io &&
              missing_reader.Error().cause && missing_reader.Error().cause->code == IoErrorCode::NotFound,
          "FromReader did not preserve IoError::NotFound");

  // 3. Path traversal rejection in FromMemory
  const std::string unsafe_manifest =
      R"({"Version":3,"FileReferences":{"Moc":"../outside.moc3","Textures":["texture.png"]}})";
  MemoryPackage unsafe_pkg;
  unsafe_pkg.emplace("entry.model3.json",
                     Bytes(reinterpret_cast<const std::byte*>(unsafe_manifest.data()),
                           reinterpret_cast<const std::byte*>(unsafe_manifest.data() + unsafe_manifest.size())));
  auto traversal = LoadModel(PackageSource::FromMemory("entry.model3.json", std::move(unsafe_pkg)));
  Require(!traversal.Succeeded() && traversal.Error().code == LoadErrorCode::InvalidPath,
          "FromMemory accepted path traversal");

  // 4. Async-only sources rejected by sync LoadModel
  auto async_only = PackageSource::FromAsyncReader(
      "Wanko.model3.json",
      [](std::string path) -> Task<IoResult<AsyncInputStream>> {
        co_return IoResult<AsyncInputStream>::Failure({IoErrorCode::NotFound, std::move(path)});
      });
  auto sync_on_async = LoadModel(async_only);
  Require(!sync_on_async.Succeeded() && sync_on_async.Error().code == LoadErrorCode::UnsupportedBackend,
          "Sync LoadModel accepted an async-only PackageSource");

  // 5. Limits & metadata checks
  auto byte_limited = LoadModel(
      PackageSource::FromFile(File(LIVE2D_TEST_MODEL_ROOT).Child("Wanko.model3.json")), {.file_bytes = 8});
  Require(!byte_limited.Succeeded() && byte_limited.Error().code == LoadErrorCode::ResourceLimit,
          "Sync LoadModel did not enforce file_bytes limit");

  bool threw_bad_limits = false;
  try {
    static_cast<void>(LoadModel(
        PackageSource::FromFile(File(LIVE2D_TEST_MODEL_ROOT).Child("Wanko.model3.json")), {.files = 0}));
  } catch (const std::invalid_argument&) {
    threw_bad_limits = true;
  }
  Require(threw_bad_limits, "LoadModel accepted zero file limit");

  // Verify MotionInfo durations, FindParameter, FindPart
  Require(!wanko_file.Info().motion_groups.empty(), "Wanko has no motion groups");
  bool saw_positive_duration = false;
  for (const auto& group : wanko_file.Info().motion_groups) {
    for (const auto& m : group.motions) {
      if (m.duration_seconds > 0.0F) saw_positive_duration = true;
    }
  }
  Require(saw_positive_duration, "MotionInfo::duration_seconds was not parsed from motion3.json");
  Require(!wanko_file.Info().parts.empty(), "Wanko parts metadata is empty");
  const auto first_part = wanko_file.FindPart(wanko_file.Info().parts[0].id);
  Require(first_part.has_value() && *first_part == wanko_file.Info().parts[0].handle, "FindPart lookup mismatch");
  Require(!wanko_file.FindPart("NonExistentPart_XYZ").has_value(), "FindPart returned handle for unknown part");
}

void CheckCpuSimulationAndPhysics(const ModelAsset& mao, const ModelAsset& wanko) {
  const auto angle_x = mao.FindParameter("ParamAngleX");
  const auto hair_front = mao.FindParameter("ParamHairFront");
  Require(angle_x.has_value() && angle_x->IsValid(), "Mao is missing ParamAngleX");
  Require(hair_front.has_value() && hair_front->IsValid(), "Mao is missing ParamHairFront");
  Require(!mao.Info().eye_blink_parameters.empty(), "Mao is missing EyeBlink group metadata");

  // 1. BeforePhysics drives hair physics; AfterPhysics does NOT
  auto before_res = ModelSession::Create(mao, {.mode = SessionMode::SimulationOnly});
  auto after_res = ModelSession::Create(mao, {.mode = SessionMode::SimulationOnly});
  Require(before_res.Succeeded() && after_res.Succeeded(), "SimulationOnly session creation failed");
  const ModelSession before_session = before_res.Value();
  const ModelSession after_session = after_res.Value();

  Require(before_session.Status() == SessionStatus::Ready, "SimulationOnly session not Ready");
  Require(before_session.Texture() == nullptr, "SimulationOnly session unexpectedly created ExternalTexture");
  Require(before_session.Render(64, 64, 1.0 / 60.0).code == PlaybackErrorCode::UnsupportedBackend,
          "SimulationOnly allowed Render()");
  Require(!before_session.RenderPixels(64, 64, 1.0 / 60.0).Succeeded(),
          "SimulationOnly allowed RenderPixels()");

  const std::array before_write{
      ParameterWrite{*angle_x, 30.0F, 1.0F, ParameterBlend::Override, ParameterStage::BeforePhysics}};
  const std::array after_write{
      ParameterWrite{*angle_x, 30.0F, 1.0F, ParameterBlend::Override, ParameterStage::AfterPhysics}};

  float max_hair_before = 0.0F;
  float max_hair_after = 0.0F;
  for (int i = 0; i < 30; ++i) {
    Require(before_session.Step(1.0 / 60.0, {.auto_blink = false, .auto_breath = false, .parameters = before_write})
                    .code == PlaybackErrorCode::None,
            "BeforePhysics step failed");
    Require(after_session.Step(1.0 / 60.0, {.auto_blink = false, .auto_breath = false, .parameters = after_write})
                    .code == PlaybackErrorCode::None,
            "AfterPhysics step failed");
    max_hair_before = std::max(max_hair_before, std::abs(before_session.GetParameterValue(*hair_front).Value()));
    max_hair_after = std::max(max_hair_after, std::abs(after_session.GetParameterValue(*hair_front).Value()));
  }
  Require(max_hair_before > 0.05F, "BeforePhysics ParamAngleX did not drive ParamHairFront physics output");
  Require(max_hair_after < 0.001F, "AfterPhysics ParamAngleX unexpectedly drove ParamHairFront physics output");

  // 2. Removing override restores baseline (no saved-parameter pollution)
  Require(before_session.Step(1.0 / 60.0, {.auto_blink = false, .auto_breath = false}).code == PlaybackErrorCode::None,
          "Baseline restore step failed");
  const float restored_angle = before_session.GetParameterValue(*angle_x).Value();
  Require(std::abs(restored_angle) < 0.01F, "BeforePhysics write polluted saved parameter baseline");

  // 3. Paused delta == 0 with ParameterBlend::Add does not accumulate
  const std::array add_write{
      ParameterWrite{*angle_x, 5.0F, 1.0F, ParameterBlend::Add, ParameterStage::BeforePhysics}};
  Require(before_session.Step(0.0, {.auto_blink = false, .auto_breath = false, .parameters = add_write}).code ==
              PlaybackErrorCode::None,
          "Zero-delta Add step 1 failed");
  const float first_add = before_session.GetParameterValue(*angle_x).Value();
  Require(before_session.Step(0.0, {.auto_blink = false, .auto_breath = false, .parameters = add_write}).code ==
              PlaybackErrorCode::None,
          "Zero-delta Add step 2 failed");
  const float second_add = before_session.GetParameterValue(*angle_x).Value();
  Require(std::abs(first_add - second_add) < 1e-4F && std::abs(first_add - 5.0F) < 1e-3F,
          "Zero-delta Add accumulated across paused frames");

  // 4. PartOpacityWrite override + restore
  const auto part_handle = mao.Info().parts[0].handle;
  const float part_default = mao.Info().parts[0].default_opacity;
  const std::array part_write{PartOpacityWrite{part_handle, 0.25F}};
  Require(before_session.Step(0.0, {.auto_blink = false, .auto_breath = false, .parts = part_write}).code ==
              PlaybackErrorCode::None,
          "PartOpacityWrite step failed");
  Require(std::abs(before_session.GetPartOpacity(part_handle).Value() - 0.25F) < 1e-4F,
          "PartOpacityWrite did not apply");
  Require(before_session.Step(0.0, {.auto_blink = false, .auto_breath = false}).code == PlaybackErrorCode::None,
          "Part restore step failed");
  Require(std::abs(before_session.GetPartOpacity(part_handle).Value() - part_default) < 1e-4F,
          "Omitting PartOpacityWrite did not restore baseline opacity");

  // 5. ignore_invalid_handles true vs false and out-of-range throws
  const std::array invalid_handle_write{ParameterWrite{ParameterHandle{}, 1.0F}};
  Require(before_session.Step(0.0, {.ignore_invalid_handles = true, .parameters = invalid_handle_write}).code ==
              PlaybackErrorCode::None,
          "Default invalid handle was not ignored when ignore_invalid_handles == true");
  bool threw_invalid_handle = false;
  try {
    static_cast<void>(before_session.Step(0.0, {.ignore_invalid_handles = false, .parameters = invalid_handle_write}));
  } catch (const std::invalid_argument&) {
    threw_invalid_handle = true;
  }
  Require(threw_invalid_handle, "Invalid handle did not throw when ignore_invalid_handles == false");

  bool threw_oob_handle = false;
  try {
    const std::array oob_write{ParameterWrite{ParameterHandle{99999}, 1.0F}};
    static_cast<void>(before_session.Step(0.0, {.ignore_invalid_handles = true, .parameters = oob_write}));
  } catch (const std::invalid_argument&) {
    threw_oob_handle = true;
  }
  Require(threw_oob_handle, "Out-of-range non-negative handle did not throw");

  // 6. Deterministic Reset(blink_seed) + auto_blink repeatability
  const auto blink_param = mao.Info().eye_blink_parameters[0];
  auto record_blink = [&](std::uint64_t seed) {
    Require(before_session.Reset({.blink_seed = seed}).code == PlaybackErrorCode::None, "Reset failed");
    std::vector<float> trace;
    trace.reserve(300);
    for (int f = 0; f < 300; ++f) {
      Require(before_session.Step(1.0 / 30.0, {.auto_blink = true, .auto_breath = false}).code ==
                  PlaybackErrorCode::None,
              "Blink trace step failed");
      trace.push_back(before_session.GetParameterValue(blink_param).Value());
    }
    return trace;
  };
  const auto trace_a = record_blink(12345ULL);
  const auto trace_b = record_blink(12345ULL);
  const auto trace_c = record_blink(987654321ULL);
  Require(trace_a == trace_b, "Same blink_seed did not reproduce identical eye-blink sequence");
  Require(trace_a != trace_c, "Different blink_seed produced identical eye-blink sequence");
  const float min_blink = *std::min_element(trace_a.begin(), trace_a.end());
  Require(min_blink < 0.2F, "Seeded auto_blink never closed eyes over 10 seconds");

  // 7. Motion start_time_seconds + stabilize_physics
  auto wanko_sim = ModelSession::Create(wanko, {.mode = SessionMode::SimulationOnly}).Value();
  auto from_start = wanko_sim.PlayMotion("TapBody", 0, {.force = true, .start_time_seconds = 0.0F});
  Require(from_start.Succeeded(), "Wanko TapBody motion failed");
  int frames_full = 0;
  while (frames_full < 400) {
    Require(wanko_sim.Step(1.0 / 60.0, {.auto_blink = false, .auto_breath = false}).code == PlaybackErrorCode::None,
            "Full motion step failed");
    ++frames_full;
    if (!wanko_sim.TakeFinishedMotions().empty()) break;
  }
  Require(frames_full < 400, "Wanko TapBody motion did not finish");

  Require(wanko_sim.Reset().code == PlaybackErrorCode::None, "Wanko Reset failed");
  auto from_mid = wanko_sim.PlayMotion("TapBody", 0, {.force = true, .start_time_seconds = 1.0F});
  Require(from_mid.Succeeded(), "Wanko seeked TapBody motion failed");
  int frames_seeked = 0;
  while (frames_seeked < 400) {
    Require(wanko_sim.Step(1.0 / 60.0, {.auto_blink = false, .auto_breath = false,
                                        .stabilize_physics = (frames_seeked == 0)})
                    .code == PlaybackErrorCode::None,
            "Seeked motion step failed");
    ++frames_seeked;
    if (!wanko_sim.TakeFinishedMotions().empty()) break;
  }
  Require(frames_seeked + 40 < frames_full, "start_time_seconds = 1.0F did not seek motion forward");

  // 8. Low-level live2d_render_data.h inspection
  const auto textures = InspectTextures(mao);
  Require(!textures.empty(), "InspectTextures returned no textures for Mao");
  for (const auto& tex : textures) {
    Require(tex.width > 0 && tex.height > 0 &&
                tex.rgba.size() == static_cast<std::size_t>(tex.width) * static_cast<std::size_t>(tex.height) * 4,
            "InspectTextures returned invalid RGBA dimensions");
  }
  auto frame_view = InspectRenderFrame(before_session, 1080, 1920, Camera2D{});
  Require(frame_view.Succeeded(), "InspectRenderFrame failed in SimulationOnly mode");
  Require(!frame_view->drawables.empty(), "InspectRenderFrame returned zero drawables");
  for (std::size_t i = 1; i < frame_view->drawables.size(); ++i) {
    Require(frame_view->drawables[i - 1].render_order <= frame_view->drawables[i].render_order,
            "InspectRenderFrame drawables were not sorted by ascending render_order");
  }

  // 9. Close() determinism
  before_session.Close();
  Require(before_session.Status() == SessionStatus::Closed, "Close() did not update Status()");
  Require(before_session.Step(1.0 / 60.0).code == PlaybackErrorCode::Closed, "Step succeeded after Close()");
  before_session.Close();  // Idempotent
}

void CheckHeadlessGpuOnWorkerThread(const ModelAsset& mao, const ModelAsset& wanko) {
  std::exception_ptr worker_error;
  std::thread worker([&] {
    try {
#if !LIVE2D_HAS_GPU_BACKEND
      auto res = ModelSession::Create(mao, {.mode = SessionMode::PixelsOnly});
      Require(!res.Succeeded() && res.Error().code == PlaybackErrorCode::UnsupportedBackend,
              "CPU-only build unexpectedly succeeded creating PixelsOnly session");
      return;
#else
      // 1. PixelsOnly session on non-UI worker thread, no .app bundle, no HuxerUI Runtime
      auto session_res = ModelSession::Create(mao, {.mode = SessionMode::PixelsOnly});
      if (!session_res.Succeeded()) {
        throw std::runtime_error("PixelsOnly creation failed: " + session_res.Error().message);
      }
      const ModelSession session = session_res.Value();
      Require(session.Texture() == nullptr, "PixelsOnly session unexpectedly allocated ExternalTexture");

      // ReadPixelsInto before first render returns NotReady
      std::vector<std::byte> scratch(64 * 64 * 4);
      int rw = 0, rh = 0;
      Require(session.ReadPixelsInto(scratch, 64 * 4, rw, rh).code == PlaybackErrorCode::NotReady,
              "ReadPixelsInto succeeded before first render");

      // Multi-aspect rendering (16:9, 9:16, 1:1) with custom padded stride & sentinel check
      const std::array<std::pair<int, int>, 3> sizes{{{640, 360}, {360, 640}, {256, 256}}};
      for (const auto [w, h] : sizes) {
        const std::size_t padding = 64;
        const std::size_t stride = static_cast<std::size_t>(w) * 4 + padding;
        std::vector<std::byte> buffer(stride * static_cast<std::size_t>(h), std::byte{0xAB});

        auto err = session.RenderPixelsInto(w, h, 1.0 / 60.0, {.evaluation = {.auto_blink = false, .auto_breath = false}},
                                            buffer, stride);
        Require(err.code == PlaybackErrorCode::None, ("RenderPixelsInto failed: " + err.message).c_str());

        // Check corner pixel (0,0) is transparent
        const auto* top_left = reinterpret_cast<const std::uint8_t*>(buffer.data());
        Require(top_left[0] == 0 && top_left[1] == 0 && top_left[2] == 0 && top_left[3] == 0,
                "Top-left corner is not transparent with Color::Transparent() clear");

        // Check sentinel padding bytes untouched and count opaque character pixels
        std::size_t visible_pixels = 0;
        for (int y = 0; y < h; ++y) {
          const auto* row = reinterpret_cast<const std::uint8_t*>(buffer.data() + static_cast<std::size_t>(y) * stride);
          for (int x = 0; x < w; ++x) {
            if (row[x * 4 + 3] > 200) ++visible_pixels;
          }
          for (std::size_t p = 0; p < padding; ++p) {
            Require(row[static_cast<std::size_t>(w) * 4 + p] == 0xAB, "RenderPixelsInto overwrote stride padding");
          }
        }
        Require(visible_pixels > static_cast<std::size_t>(w * h) / 20,
                "Rendered frame had too few visible character pixels");

        // ReadPixelsInto without advancing time must match RenderPixelsInto byte-for-byte
        std::vector<std::byte> readback(stride * static_cast<std::size_t>(h), std::byte{0xAB});
        int out_w = 0, out_h = 0;
        auto rb_err = session.ReadPixelsInto(readback, stride, out_w, out_h);
        Require(rb_err.code == PlaybackErrorCode::None && out_w == w && out_h == h, "ReadPixelsInto failed");
        Require(readback == buffer, "ReadPixelsInto pixels differed from preceding RenderPixelsInto");
      }

      // Check colored clear_color
      auto red_clear = session.RenderPixels(
          128, 128, 0.0, {.clear_color = Color::Rgb(255, 0, 0, 1.0F)});
      Require(red_clear.Succeeded(), "RenderPixels with clear_color failed");
      const auto* corner = reinterpret_cast<const std::uint8_t*>(red_clear->rgba.data());
      Require(corner[0] == 255 && corner[1] == 0 && corner[2] == 0 && corner[3] == 255,
              "Custom clear_color did not fill background corner");

      // Check Camera2D zoom & offset visibly changes rendered pixels
      auto cam_default = session.RenderPixels(256, 256, 0.0, {.camera = Camera2D{}});
      auto cam_zoomed = session.RenderPixels(
          256, 256, 0.0, {.camera = {.fit = ImageFit::Contain, .zoom = 2.0F, .offset = {0.0F, -0.3F}}});
      Require(cam_default.Succeeded() && cam_zoomed.Succeeded(), "Camera2D RenderPixels failed");
      Require(cam_default->rgba != cam_zoomed->rgba, "Camera2D zoom/offset did not change rendered pixels");

      // Check RenderedPixels::ToBitmap()
      const Bitmap bmp = cam_default->ToBitmap();
      Require(bmp.HasValue() && bmp.PixelWidth() == 256 && bmp.PixelHeight() == 256 && bmp.Scale() == 1.0F,
              "RenderedPixels::ToBitmap() produced invalid Bitmap");

      // Check HitTest with Camera2D on Wanko (has known "Body" hit area around center)
      auto wanko_gpu = ModelSession::Create(wanko, {.mode = SessionMode::ExternalTexture}).Value();
      Require(wanko_gpu.Texture() != nullptr, "ExternalTexture session returned null Texture()");
      auto ext_err = wanko_gpu.Render(400, 400, 1.0 / 60.0);
      Require(ext_err.code == PlaybackErrorCode::None, ("ExternalTexture Render failed: " + ext_err.message).c_str());

      // Find a hit point on Wanko under default camera, then verify shifted camera moves the hit point
      bool found_default_hit = false;
      Point hit_pt{0.5F, 0.5F};
      std::string hit_name;
      for (int iy = 1; iy < 10 && !found_default_hit; ++iy) {
        for (int ix = 1; ix < 10 && !found_default_hit; ++ix) {
          const Point p{static_cast<float>(ix) * 0.1F, static_cast<float>(iy) * 0.1F};
          const auto name = wanko_gpu.HitTest(p, {400.0F, 400.0F}, Camera2D{});
          if (!name.empty()) {
            found_default_hit = true;
            hit_pt = p;
            hit_name = name;
          }
        }
      }
      Require(found_default_hit, "HitTest did not find any hit area on Wanko");
      // Shift camera +0.4 in NDC X (+0.2 in normalized viewport X)
      const Camera2D shifted{.fit = ImageFit::Contain, .zoom = 1.0F, .offset = {0.4F, 0.0F}};
      const auto shifted_hit = wanko_gpu.HitTest({hit_pt.x + 0.2F, hit_pt.y}, {400.0F, 400.0F}, shifted);
      Require(shifted_hit == hit_name, "HitTest inverse transform did not match Camera2D offset");

      wanko_gpu.Close();
      session.Close();
#endif
    } catch (...) {
      worker_error = std::current_exception();
    }
  });
  worker.join();
  if (worker_error) std::rethrow_exception(worker_error);
}

} // namespace

int main() {
  try {
    auto wanko = LoadModel(PackageSource::FromFile(File(LIVE2D_TEST_MODEL_ROOT).Child("Wanko.model3.json")));
    if (!wanko.Succeeded()) {
      throw std::runtime_error("Failed to load Wanko synchronously: " + wanko.Error().message);
    }
    auto mao = LoadModel(PackageSource::FromFile(File(LIVE2D_TEST_MAO_ROOT).Child("Mao.model3.json")));
    if (!mao.Succeeded()) {
      throw std::runtime_error("Failed to load Mao synchronously: " + mao.Error().message);
    }

    CheckSyncPackageSources(wanko.Value());
    CheckCpuSimulationAndPhysics(mao.Value(), wanko.Value());
    CheckHeadlessGpuOnWorkerThread(mao.Value(), wanko.Value());

    std::cout << "Live2D v2 headless session, physics stage, deterministic reset, render-data, and offscreen GPU tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
