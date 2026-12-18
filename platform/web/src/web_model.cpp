#include "model_internal.h"

#include <huxerui/task.h>
#include <huxerui/web/external_texture.h>
#include <emscripten/val.h>

#include <chrono>
#include <cstring>
#include <stdexcept>

namespace huxerui::live2d::detail {
namespace {

using emscripten::val;
using namespace std::chrono_literals;

val Bridge() { return val::global("HuxerLive2D"); }

val Buffer(const Bytes& bytes) {
  return val::global("Uint8Array").new_(val(emscripten::typed_memory_view(
      bytes.size(), reinterpret_cast<const unsigned char*>(bytes.data()))))["buffer"];
}

std::string String(const val& object, const char* key) { return object[key].as<std::string>(); }

struct WebAsset {
  val handle;
  explicit WebAsset(val value) : handle(std::move(value)) {}
  ~WebAsset() { Bridge().call<void>("release", handle); }
};

template <class... Args>
val Invoke(const val& model, const char* method, Args... arguments) {
  auto args = val::array();
  (args.call<void>("push", arguments), ...);
  return Bridge().call<val>("invoke", model, std::string(method), args);
}

int FitToInt(ImageFit fit) {
  switch (fit) {
    case ImageFit::Contain: return 0;
    case ImageFit::Cover: return 1;
    case ImageFit::Fill: return 2;
    case ImageFit::None: return 3;
    case ImageFit::ScaleDown: return 4;
  }
  return 0;
}

val EncodeEvaluation(const EvaluationOptions& options) {
  auto eval = val::object();
  eval.set("auto_blink", options.auto_blink);
  eval.set("auto_breath", options.auto_breath);
  eval.set("stabilize_physics", options.stabilize_physics);
  auto params = val::array();
  for (const auto& p : options.parameters) {
    if (!p.handle.IsValid()) continue;
    auto entry = val::object();
    entry.set("index", p.handle.index);
    entry.set("value", p.value);
    entry.set("weight", p.weight);
    entry.set("blend", static_cast<int>(p.blend));
    entry.set("stage", static_cast<int>(p.stage));
    params.call<void>("push", entry);
  }
  eval.set("parameters", params);
  auto parts = val::array();
  for (const auto& part : options.parts) {
    if (!part.handle.IsValid()) continue;
    auto entry = val::object();
    entry.set("index", part.handle.index);
    entry.set("opacity", part.opacity);
    parts.call<void>("push", entry);
  }
  eval.set("parts", parts);
  return eval;
}

val EncodeCamera(const Camera2D& camera) {
  auto cam = val::object();
  cam.set("fit", FitToInt(camera.fit));
  cam.set("zoom", camera.zoom);
  cam.set("offset_x", camera.offset.x);
  cam.set("offset_y", camera.offset.y);
  return cam;
}

val EncodeFrameOptions(const FrameOptions& options) {
  auto cfg = val::object();
  cfg.set("evaluation", EncodeEvaluation(options.evaluation));
  cfg.set("camera", EncodeCamera(options.camera));
  auto clear = val::object();
  clear.set("r", options.clear_color.red);
  clear.set("g", options.clear_color.green);
  clear.set("b", options.clear_color.blue);
  clear.set("a", options.clear_color.alpha);
  cfg.set("clear_color", clear);
  return cfg;
}

class WebPlayer final : public Player {
public:
  WebPlayer(std::shared_ptr<const AssetImpl> asset, val model, SessionMode mode)
      : asset_(std::move(asset)),
        model_(std::move(model)),
        mode_(mode),
        texture_(mode == SessionMode::ExternalTexture
                     ? std::make_shared<huxerui::web::VideoFrameTexture>(asset_->info.canvas)
                     : nullptr) {}

  ~WebPlayer() override {
    Invoke(model_, "dispose");
    if (texture_) texture_->Finish();
  }

  SessionMode Mode() const noexcept override { return mode_; }
  std::shared_ptr<ExternalTexture> Texture() const noexcept override { return texture_; }
  PlaybackError Prepare() override { return Error(Invoke(model_, "prepare")); }

  PlaybackError Step(double delta, const EvaluationOptions& options) override {
    return Error(Invoke(model_, "step", delta, EncodeEvaluation(options)));
  }

  PlaybackError Render(int pixel_width, int pixel_height, double delta, const FrameOptions& options) override {
    if (mode_ != SessionMode::ExternalTexture || !texture_) {
      return {PlaybackErrorCode::UnsupportedBackend, "Session was not created in ExternalTexture mode"};
    }
    auto result = Invoke(model_, "render", pixel_width, pixel_height, delta, EncodeFrameOptions(options), true);
    const auto error = String(result, "error");
    if (!error.empty()) return {PlaybackErrorCode::BackendFailed, error};
    auto frame = result["value"];
    try {
      texture_->Publish(frame);
    } catch (...) {
      frame.call<void>("close");
      throw;
    }
    frame.call<void>("close");
    return {};
  }

  PlaybackError RenderPixelsInto(
      int pixel_width, int pixel_height, double delta, const FrameOptions& options,
      std::span<std::byte> destination, std::size_t bytes_per_row) override {
    if (mode_ == SessionMode::SimulationOnly) {
      return {PlaybackErrorCode::UnsupportedBackend, "Session was created in SimulationOnly mode"};
    }
    auto result = Invoke(model_, "render", pixel_width, pixel_height, delta, EncodeFrameOptions(options), false);
    const auto error = String(result, "error");
    if (!error.empty()) return {PlaybackErrorCode::BackendFailed, error};
    int w = 0, h = 0;
    return ReadPixelsInto(destination, bytes_per_row, w, h);
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (mode_ == SessionMode::SimulationOnly) {
      return {PlaybackErrorCode::UnsupportedBackend, "Session was created in SimulationOnly mode"};
    }
    auto result = Invoke(model_, "readPixels");
    const auto error = String(result, "error");
    if (!error.empty()) return {PlaybackErrorCode::BackendFailed, error};
    auto payload = result["value"];
    if (payload.isNull() || payload.isUndefined()) {
      return {PlaybackErrorCode::NotReady, "No frame has been rendered yet"};
    }
    const int width = payload["width"].as<int>();
    const int height = payload["height"].as<int>();
    ValidatePixelBuffer(width, height, destination, bytes_per_row);
    const auto pixels = emscripten::convertJSArrayToNumberVector<std::uint8_t>(payload["rgba"]);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height; ++y) {
      std::memcpy(destination.data() + static_cast<std::size_t>(y) * bytes_per_row,
                  pixels.data() + static_cast<std::size_t>(y) * row_bytes, row_bytes);
    }
    out_width = width;
    out_height = height;
    return {};
  }

  PlaybackError PlayMotion(PlaybackId id, std::string_view group, int index, MotionOptions options) override {
    return Error(Invoke(model_, "play", std::to_string(id.value), std::string(group), index,
                        options.priority, options.force, options.loop, options.start_time_seconds));
  }

  PlaybackError StopMotion() override { return Error(Invoke(model_, "stop")); }
  PlaybackError SetExpression(std::string_view name) override { return Error(Invoke(model_, "expression", std::string(name))); }
  PlaybackError ClearExpression() override { return Error(Invoke(model_, "clear")); }

  std::vector<MotionFinished> TakeFinished() override {
    auto result = Invoke(model_, "takeFinished");
    std::vector<MotionFinished> events;
    if (!String(result, "error").empty()) return events;
    auto values = result["value"];
    for (unsigned i = 0; i < values["length"].as<unsigned>(); ++i) {
      events.push_back({{std::stoull(String(values[i], "playback"))},
                        static_cast<MotionEndReason>(values[i]["reason"].as<int>())});
    }
    return events;
  }

  PlaybackError Reset(ResetOptions options) override {
    return Error(Invoke(model_, "reset", std::to_string(options.blink_seed)));
  }

  bool IsAnimating() const override {
    auto result = Invoke(model_, "animating");
    return String(result, "error").empty() && result["value"].as<bool>();
  }

  Result<float, PlaybackError> GetParameterValue(ParameterHandle handle) const override {
    auto result = Invoke(model_, "getParameterValue", handle.index);
    const auto error = String(result, "error");
    if (!error.empty()) return Result<float, PlaybackError>::Failure({PlaybackErrorCode::BackendFailed, error});
    return Result<float, PlaybackError>::Success(result["value"].as<float>());
  }

  Result<float, PlaybackError> GetPartOpacity(PartHandle handle) const override {
    auto result = Invoke(model_, "getPartOpacity", handle.index);
    const auto error = String(result, "error");
    if (!error.empty()) return Result<float, PlaybackError>::Failure({PlaybackErrorCode::BackendFailed, error});
    return Result<float, PlaybackError>::Success(result["value"].as<float>());
  }

  std::string HitTest(Point normalized, Size viewport_pixels, const Camera2D& camera) const override {
    auto result = Invoke(model_, "hit", normalized.x, normalized.y, viewport_pixels.width, viewport_pixels.height,
                         EncodeCamera(camera));
    return String(result, "error").empty() ? result["value"].as<std::string>() : "";
  }

  Result<RenderFrameView, PlaybackError> InspectRenderFrame(int, int, const Camera2D&) const override {
    return Result<RenderFrameView, PlaybackError>::Failure(
        {PlaybackErrorCode::UnsupportedBackend, "InspectRenderFrame is only supported on Native backends"});
  }

private:
  static PlaybackError Error(const val& result) {
    const auto message = String(result, "error");
    if (!message.empty()) return {PlaybackErrorCode::BackendFailed, message};
    const auto code = static_cast<PlaybackErrorCode>(result["value"].as<int>());
    return {code, code == PlaybackErrorCode::None ? "" : "Cubism rejected the playback command"};
  }

  std::shared_ptr<const AssetImpl> asset_;
  val model_;
  SessionMode mode_;
  std::shared_ptr<huxerui::web::VideoFrameTexture> texture_;
};

} // namespace

Result<Manifest, LoadError> ParseManifest(AssetImpl& asset) {
  using Parsed = Result<Manifest, LoadError>;
  if (Bridge().isUndefined()) {
    return Parsed::Failure({LoadErrorCode::UnsupportedBackend, asset.entry, "Cubism Web bridge is missing"});
  }
  auto result = Bridge().call<val>("manifest", Buffer(asset.files.at(asset.entry)), asset.entry);
  auto error = String(result, "error");
  if (!error.empty()) {
    const auto code = result["invalidPath"].as<bool>() ? LoadErrorCode::InvalidPath : LoadErrorCode::InvalidModel;
    return Parsed::Failure({code, asset.entry, error});
  }
  auto json = result["value"];
  Manifest manifest;
  manifest.moc = String(json, "moc");
  auto strings = [](const val& values) {
    std::vector<std::string> out;
    for (unsigned i = 0; i < values["length"].as<unsigned>(); ++i) out.push_back(values[i].as<std::string>());
    return out;
  };
  manifest.textures = strings(json["textures"]);
  manifest.dependencies = strings(json["dependencies"]);
  auto motions = json["motions"];
  for (unsigned i = 0; i < motions["length"].as<unsigned>(); ++i) {
    manifest.motions.push_back({String(motions[i], "group"), motions[i]["index"].as<int>(), String(motions[i], "path")});
  }
  auto expressions = json["expressions"];
  for (unsigned i = 0; i < expressions["length"].as<unsigned>(); ++i) {
    manifest.expressions.emplace(String(expressions[i], "name"), String(expressions[i], "path"));
  }
  return Parsed::Success(std::move(manifest));
}

Result<ModelInfo, LoadError> PrepareAssetSync(AssetImpl& asset) {
  return Result<ModelInfo, LoadError>::Failure(
      {LoadErrorCode::UnsupportedBackend, asset.entry, "Synchronous LoadModel() is not supported on Web; use LoadModelAsync()"});
}

Task<Result<ModelInfo, LoadError>> PrepareAssetAsync(AssetImpl& asset) {
  using Prepared = Result<ModelInfo, LoadError>;
  auto files = val::object();
  for (const auto& [path, bytes] : asset.files) files.set(path, Buffer(bytes));
  auto prepared = std::make_shared<WebAsset>(Bridge().call<val>("prepare", files, asset.entry,
      asset.limits.texture_dimension, static_cast<double>(asset.limits.total_bytes)));
  while (!prepared->handle["ready"].as<bool>()) co_await Delay(5ms);
  const auto error = String(prepared->handle, "error");
  if (!error.empty()) co_return Prepared::Failure({LoadErrorCode::InvalidModel, asset.entry, error});
  auto json = prepared->handle["info"];
  ModelInfo info;
  info.canvas = {json["width"].as<float>(), json["height"].as<float>()};
  auto parameters = json["parameters"];
  for (unsigned i = 0; i < parameters["length"].as<unsigned>(); ++i) {
    auto p = parameters[i];
    info.parameters.push_back({ParameterHandle{p["index"].as<std::int32_t>()}, String(p, "id"),
                               p["minimum"].as<float>(), p["maximum"].as<float>(), p["default_value"].as<float>()});
  }
  auto parts = json["parts"];
  for (unsigned i = 0; i < parts["length"].as<unsigned>(); ++i) {
    auto p = parts[i];
    info.parts.push_back({PartHandle{p["index"].as<std::int32_t>()}, String(p, "id"), p["default_opacity"].as<float>()});
  }
  auto motion_groups = json["motion_groups"];
  for (unsigned i = 0; i < motion_groups["length"].as<unsigned>(); ++i) {
    auto g = motion_groups[i];
    MotionGroup group;
    group.name = String(g, "name");
    auto motions = g["motions"];
    for (unsigned j = 0; j < motions["length"].as<unsigned>(); ++j) {
      auto m = motions[j];
      group.motions.push_back({m["index"].as<int>(), m["duration_seconds"].as<float>(),
                               m["fade_in_seconds"].as<float>(), m["fade_out_seconds"].as<float>()});
    }
    info.motion_groups.push_back(std::move(group));
  }
  auto hit_areas = json["hit_areas"];
  for (unsigned i = 0; i < hit_areas["length"].as<unsigned>(); ++i) info.hit_areas.push_back(hit_areas[i].as<std::string>());
  auto blink = json["eye_blink_parameters"];
  for (unsigned i = 0; i < blink["length"].as<unsigned>(); ++i) info.eye_blink_parameters.push_back({blink[i].as<std::int32_t>()});
  auto lip = json["lip_sync_parameters"];
  for (unsigned i = 0; i < lip["length"].as<unsigned>(); ++i) info.lip_sync_parameters.push_back({lip[i].as<std::int32_t>()});
  for (const auto& [name, path] : asset.manifest.expressions) info.expressions.push_back(name);
  asset.runtime = std::move(prepared);
  co_return Prepared::Success(std::move(info));
}

Result<std::shared_ptr<Player>, PlaybackError> CreatePlayerSync(std::shared_ptr<const AssetImpl>, SessionOptions) {
  return Result<std::shared_ptr<Player>, PlaybackError>::Failure(
      {PlaybackErrorCode::UnsupportedBackend, "Synchronous ModelSession::Create() is not supported on Web; use CreateAsync()"});
}

Task<Result<std::shared_ptr<Player>, PlaybackError>> CreatePlayerAsync(
    std::shared_ptr<const AssetImpl> asset, SessionOptions options) {
  using Created = Result<std::shared_ptr<Player>, PlaybackError>;
  auto data = std::static_pointer_cast<WebAsset>(asset->runtime);
  auto result = Bridge().call<val>("create", data->handle, static_cast<int>(options.mode),
                                   std::to_string(options.initial_reset.blink_seed));
  const auto error = String(result, "error");
  if (!error.empty()) co_return Created::Failure({PlaybackErrorCode::BackendFailed, error});
  auto player = std::make_shared<WebPlayer>(std::move(asset), result["value"], options.mode);
  for (;;) {
    auto prep = player->Prepare();
    if (prep.code == PlaybackErrorCode::None) break;
    if (prep.code != PlaybackErrorCode::NotReady) co_return Created::Failure(std::move(prep));
    co_await Delay(5ms);
  }
  co_return Created::Success(std::move(player));
}

} // namespace huxerui::live2d::detail
