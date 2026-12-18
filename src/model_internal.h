#pragma once

#include <huxerui/live2d.h>
#include <huxerui/live2d_render_data.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace huxerui::live2d::detail {

struct FileSource {
  File entry_file;
};

struct RawResourceSource {
  RawResource entry_resource;
  OpenResourceAsync open_resource;
};

struct MemorySource {
  std::string entry_path;
  MemoryPackage files;
};

struct ReaderSource {
  std::string entry_path;
  ReadResource read_resource;
};

struct AsyncReaderSource {
  std::string entry_path;
  OpenResourceAsync open_resource;
};

struct PackageSourceImpl {
  std::variant<FileSource, RawResourceSource, MemorySource, ReaderSource, AsyncReaderSource> data;
};

struct MotionFile {
  std::string group;
  int index = 0;
  std::string path;
};

struct Manifest {
  std::string moc;
  std::vector<std::string> textures;
  std::vector<MotionFile> motions;
  std::map<std::string, std::string> expressions;
  std::vector<std::string> dependencies;
};

struct DecodedImage {
  int width = 0;
  int height = 0;
  Bytes rgba;
};

struct TransparentStringHash {
  using is_transparent = void;

  std::size_t operator()(std::string_view value) const noexcept {
    return std::hash<std::string_view>{}(value);
  }
};

struct AssetImpl {
  std::shared_ptr<void> runtime;
  std::vector<DecodedImage> images;
  std::string entry;
  Manifest manifest;
  std::map<std::string, Bytes> files;
  ModelInfo info;
  std::unordered_map<std::string, ParameterHandle, TransparentStringHash, std::equal_to<>> parameter_lookup;
  std::unordered_map<std::string, PartHandle, TransparentStringHash, std::equal_to<>> part_lookup;
  LoadLimits limits;
};

class Player {
public:
  virtual ~Player() = default;

  virtual SessionMode Mode() const noexcept = 0;
  virtual std::shared_ptr<ExternalTexture> Texture() const noexcept = 0;
  virtual PlaybackError Prepare() { return {}; }
  virtual PlaybackError Step(double delta, const EvaluationOptions& options) = 0;
  virtual PlaybackError Render(int pixel_width, int pixel_height, double delta, const FrameOptions& options) = 0;
  virtual PlaybackError RenderPixelsInto(
      int pixel_width, int pixel_height, double delta, const FrameOptions& options,
      std::span<std::byte> destination, std::size_t bytes_per_row) = 0;
  virtual PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const = 0;
  virtual PlaybackError PlayMotion(PlaybackId id, std::string_view group, int index, MotionOptions options) = 0;
  virtual PlaybackError StopMotion() = 0;
  virtual PlaybackError SetExpression(std::string_view name) = 0;
  virtual PlaybackError ClearExpression() = 0;
  virtual std::vector<MotionFinished> TakeFinished() = 0;
  virtual PlaybackError Reset(ResetOptions options) = 0;
  virtual bool IsAnimating() const = 0;
  virtual Result<float, PlaybackError> GetParameterValue(ParameterHandle handle) const = 0;
  virtual Result<float, PlaybackError> GetPartOpacity(PartHandle handle) const = 0;
  virtual std::string HitTest(Point normalized, Size viewport_pixels, const Camera2D& camera) const = 0;
  virtual Result<RenderFrameView, PlaybackError> InspectRenderFrame(
      int pixel_width, int pixel_height, const Camera2D& camera) const = 0;
};

struct SessionImpl {
  ModelAsset asset;
  SessionOptions options;

  // Lock ordering: always acquire op_mutex before state_mutex (or state_mutex alone for read-only queries).
  mutable std::mutex op_mutex;
  mutable std::mutex state_mutex;

  SessionStatus status = SessionStatus::Preparing;
  PlaybackError failure;
  std::shared_ptr<Player> player;
  std::shared_ptr<ExternalTexture> texture;
  std::uint64_t next_playback = 1;
  const void* view_frame_driver = nullptr;
  const void* wake_owner = nullptr;
  std::function<void()> wake;
};

struct Access {
  static PackageSource MakeSource(std::shared_ptr<const PackageSourceImpl> impl) {
    return PackageSource(std::move(impl));
  }
  static const std::shared_ptr<const PackageSourceImpl>& Source(const PackageSource& source) {
    return source.impl_;
  }
  static ModelAsset MakeAsset(std::shared_ptr<const AssetImpl> impl) {
    ModelAsset asset;
    asset.impl_ = std::move(impl);
    return asset;
  }
  static const std::shared_ptr<const AssetImpl>& Asset(const ModelAsset& asset) {
    return asset.impl_;
  }
  static ModelSession MakeSession(std::shared_ptr<SessionImpl> impl) {
    return ModelSession(std::move(impl));
  }
  static const std::shared_ptr<SessionImpl>& Session(const ModelSession& session) {
    return session.impl_;
  }
};

constexpr int kMaxRenderDimension = 8192;

Result<std::string, LoadError> ResolvePath(std::string_view base, std::string_view reference);
void ValidateLimits(const LoadLimits& limits);
void ValidateCamera(const Camera2D& camera);
void ValidateDelta(double delta_seconds);
void ValidatePixelDimensions(int pixel_width, int pixel_height);
void ValidateEvaluation(const ModelAsset& asset, const EvaluationOptions& options);
void ValidatePixelBuffer(int width, int height, std::span<std::byte> destination, std::size_t bytes_per_row);
void BuildLookups(AssetImpl& asset);

// Backend entry points implemented by src/native/, platform/web/, or src/stub/.
Result<Manifest, LoadError> ParseManifest(AssetImpl& asset);
Result<ModelInfo, LoadError> PrepareAssetSync(AssetImpl& asset);
Task<Result<ModelInfo, LoadError>> PrepareAssetAsync(AssetImpl& asset);
Result<std::shared_ptr<Player>, PlaybackError> CreatePlayerSync(
    std::shared_ptr<const AssetImpl> asset, SessionOptions options);
Task<Result<std::shared_ptr<Player>, PlaybackError>> CreatePlayerAsync(
    std::shared_ptr<const AssetImpl> asset, SessionOptions options);

} // namespace huxerui::live2d::detail
