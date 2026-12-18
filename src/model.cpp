#include "model_internal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace huxerui::live2d {

PackageSource::PackageSource(std::shared_ptr<const detail::PackageSourceImpl> impl) : impl_(std::move(impl)) {}

PackageSource PackageSource::FromFile(File entry_file) {
  auto impl = std::make_shared<detail::PackageSourceImpl>(
      detail::PackageSourceImpl{detail::FileSource{std::move(entry_file)}});
  return detail::Access::MakeSource(std::move(impl));
}

PackageSource PackageSource::FromRawResource(RawResource entry_resource, OpenResourceAsync open_resource) {
  if (!open_resource) throw std::invalid_argument("Live2D OpenResourceAsync callback must not be empty");
  auto impl = std::make_shared<detail::PackageSourceImpl>(
      detail::PackageSourceImpl{detail::RawResourceSource{std::move(entry_resource), std::move(open_resource)}});
  return detail::Access::MakeSource(std::move(impl));
}

PackageSource PackageSource::FromMemory(std::string entry_path, MemoryPackage files) {
  auto impl = std::make_shared<detail::PackageSourceImpl>(
      detail::PackageSourceImpl{detail::MemorySource{std::move(entry_path), std::move(files)}});
  return detail::Access::MakeSource(std::move(impl));
}

PackageSource PackageSource::FromReader(std::string entry_path, ReadResource read_resource) {
  if (!read_resource) throw std::invalid_argument("Live2D ReadResource callback must not be empty");
  auto impl = std::make_shared<detail::PackageSourceImpl>(
      detail::PackageSourceImpl{detail::ReaderSource{std::move(entry_path), std::move(read_resource)}});
  return detail::Access::MakeSource(std::move(impl));
}

PackageSource PackageSource::FromAsyncReader(std::string entry_path, OpenResourceAsync open_resource) {
  if (!open_resource) throw std::invalid_argument("Live2D OpenResourceAsync callback must not be empty");
  auto impl = std::make_shared<detail::PackageSourceImpl>(
      detail::PackageSourceImpl{detail::AsyncReaderSource{std::move(entry_path), std::move(open_resource)}});
  return detail::Access::MakeSource(std::move(impl));
}

bool ModelAsset::HasValue() const noexcept { return static_cast<bool>(impl_); }

const ModelInfo& ModelAsset::Info() const {
  if (!impl_) throw std::logic_error("Live2D ModelAsset has no value");
  return impl_->info;
}

std::optional<ParameterHandle> ModelAsset::FindParameter(std::string_view id) const noexcept {
  if (!impl_) return std::nullopt;
  const auto it = impl_->parameter_lookup.find(id);
  if (it == impl_->parameter_lookup.end()) return std::nullopt;
  return it->second;
}

std::optional<PartHandle> ModelAsset::FindPart(std::string_view id) const noexcept {
  if (!impl_) return std::nullopt;
  const auto it = impl_->part_lookup.find(id);
  if (it == impl_->part_lookup.end()) return std::nullopt;
  return it->second;
}

Bitmap RenderedPixels::ToBitmap() const {
  if (width <= 0 || height <= 0 || bytes_per_row < width * 4) return {};
  const std::size_t required = static_cast<std::size_t>(height - 1) * static_cast<std::size_t>(bytes_per_row) +
                               static_cast<std::size_t>(width) * 4;
  if (rgba.size() < required) return {};

  Bytes straight(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
  for (int y = 0; y < height; ++y) {
    const auto* src = reinterpret_cast<const std::uint8_t*>(rgba.data()) +
                      static_cast<std::size_t>(y) * static_cast<std::size_t>(bytes_per_row);
    auto* dst = reinterpret_cast<std::uint8_t*>(straight.data()) +
                static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4;
    for (int x = 0; x < width; ++x) {
      const std::uint32_t a = src[x * 4 + 3];
      if (a == 0) {
        dst[x * 4 + 0] = 0;
        dst[x * 4 + 1] = 0;
        dst[x * 4 + 2] = 0;
        dst[x * 4 + 3] = 0;
      } else if (a == 255) {
        dst[x * 4 + 0] = src[x * 4 + 0];
        dst[x * 4 + 1] = src[x * 4 + 1];
        dst[x * 4 + 2] = src[x * 4 + 2];
        dst[x * 4 + 3] = 255;
      } else {
        dst[x * 4 + 0] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (src[x * 4 + 0] * 255U + a / 2U) / a));
        dst[x * 4 + 1] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (src[x * 4 + 1] * 255U + a / 2U) / a));
        dst[x * 4 + 2] = static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (src[x * 4 + 2] * 255U + a / 2U) / a));
        dst[x * 4 + 3] = static_cast<std::uint8_t>(a);
      }
    }
  }
  return Bitmap::FromRgba8(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                           std::move(straight), 1.0F);
}

namespace detail {

Result<std::string, LoadError> ResolvePath(std::string_view base, std::string_view reference) {
  using PathResult = Result<std::string, LoadError>;
  auto invalid = [] { return PathResult::Failure({LoadErrorCode::InvalidPath, {}, "Invalid model package path"}); };
  if (reference.empty() || reference.front() == '/' || reference.front() == '\\' ||
      reference.find_first_of(":\\") != std::string_view::npos || reference.find('\0') != std::string_view::npos) {
    return invalid();
  }
  std::string path(base);
  if (!path.empty()) path += '/';
  path += reference;
  std::vector<std::string> segments;
  for (std::size_t start = 0; start <= path.size();) {
    const auto end = path.find('/', start);
    auto segment = path.substr(start, end == std::string::npos ? end : end - start);
    if (segment == "..") {
      if (segments.empty()) return invalid();
      segments.pop_back();
    } else if (!segment.empty() && segment != ".") {
      segments.push_back(std::move(segment));
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  if (segments.empty()) return invalid();
  std::string normalized;
  for (const auto& segment : segments) {
    if (!normalized.empty()) normalized += '/';
    normalized += segment;
  }
  return PathResult::Success(std::move(normalized));
}

void ValidateLimits(const LoadLimits& limits) {
  if (limits.file_bytes == 0 || limits.total_bytes == 0 || limits.files == 0 || limits.texture_dimension <= 0) {
    throw std::invalid_argument("Invalid Live2D loading limits");
  }
}

void ValidateCamera(const Camera2D& camera) {
  if (!std::isfinite(camera.zoom) || camera.zoom <= 0.0F ||
      !std::isfinite(camera.offset.x) || !std::isfinite(camera.offset.y)) {
    throw std::invalid_argument("Invalid Live2D Camera2D parameters");
  }
}

void ValidateDelta(double delta_seconds) {
  if (!std::isfinite(delta_seconds) || delta_seconds < 0.0) {
    throw std::invalid_argument("Live2D delta_seconds must be finite and non-negative");
  }
}

void ValidatePixelDimensions(int pixel_width, int pixel_height) {
  if (pixel_width <= 0 || pixel_height <= 0 ||
      pixel_width > kMaxRenderDimension || pixel_height > kMaxRenderDimension) {
    throw std::invalid_argument("Live2D render dimensions must be in [1, 8192]");
  }
}

void ValidateEvaluation(const ModelAsset& asset, const EvaluationOptions& options) {
  const auto param_count = static_cast<std::int32_t>(asset.Info().parameters.size());
  const auto part_count = static_cast<std::int32_t>(asset.Info().parts.size());

  std::set<std::pair<std::int32_t, int>> seen_params;
  for (const auto& write : options.parameters) {
    if (!std::isfinite(write.value) || !std::isfinite(write.weight) ||
        write.weight < 0.0F || write.weight > 1.0F) {
      throw std::invalid_argument("Invalid Live2D ParameterWrite value or weight");
    }
    if (!write.handle.IsValid()) {
      if (options.ignore_invalid_handles) continue;
      throw std::invalid_argument("Invalid Live2D ParameterHandle");
    }
    if (write.handle.index >= param_count) {
      throw std::invalid_argument("Live2D ParameterHandle out of range");
    }
    if (!seen_params.emplace(write.handle.index, static_cast<int>(write.stage)).second) {
      throw std::invalid_argument("Duplicate Live2D ParameterHandle in the same ParameterStage");
    }
  }

  std::set<std::int32_t> seen_parts;
  for (const auto& write : options.parts) {
    if (!std::isfinite(write.opacity) || write.opacity < 0.0F || write.opacity > 1.0F) {
      throw std::invalid_argument("Invalid Live2D PartOpacityWrite opacity");
    }
    if (!write.handle.IsValid()) {
      if (options.ignore_invalid_handles) continue;
      throw std::invalid_argument("Invalid Live2D PartHandle");
    }
    if (write.handle.index >= part_count) {
      throw std::invalid_argument("Live2D PartHandle out of range");
    }
    if (!seen_parts.insert(write.handle.index).second) {
      throw std::invalid_argument("Duplicate Live2D PartHandle override");
    }
  }
}

void ValidatePixelBuffer(int width, int height, std::span<std::byte> destination, std::size_t bytes_per_row) {
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
  if (bytes_per_row < row_bytes) {
    throw std::invalid_argument("Live2D pixel buffer bytes_per_row is smaller than width * 4");
  }
  const std::size_t required = static_cast<std::size_t>(height - 1) * bytes_per_row + row_bytes;
  if (destination.size() < required) {
    throw std::invalid_argument("Live2D pixel destination buffer is too small");
  }
}

void BuildLookups(AssetImpl& asset) {
  asset.parameter_lookup.clear();
  asset.parameter_lookup.reserve(asset.info.parameters.size());
  for (const auto& p : asset.info.parameters) asset.parameter_lookup.emplace(p.id, p.handle);
  asset.part_lookup.clear();
  asset.part_lookup.reserve(asset.info.parts.size());
  for (const auto& p : asset.info.parts) asset.part_lookup.emplace(p.id, p.handle);
}

} // namespace detail

namespace {

Result<Bytes, LoadError> ReadStreamBounded(
    InputStream& stream, const std::string& path, const LoadLimits& limits, std::size_t& total) {
  using ReadResult = Result<Bytes, LoadError>;
  Bytes bytes;
  Bytes chunk(64 * 1024);
  for (;;) {
    auto count = stream.Read(chunk);
    if (!count.Succeeded()) {
      return ReadResult::Failure({LoadErrorCode::Io, path, "Cannot read model resource", count.Error()});
    }
    if (count.Value() == 0) break;
    if (count.Value() > limits.file_bytes - bytes.size() || count.Value() > limits.total_bytes - total) {
      return ReadResult::Failure({LoadErrorCode::ResourceLimit, path, "Model resource byte limit exceeded"});
    }
    bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(count.Value()));
    total += count.Value();
  }
  return ReadResult::Success(std::move(bytes));
}

template <class FetchSync>
Result<ModelAsset, LoadError> LoadPackageSyncImpl(
    std::string_view entry_path, FetchSync fetch_file, const LoadLimits& limits) {
  using LoadResult = Result<ModelAsset, LoadError>;
  auto path = detail::ResolvePath({}, entry_path);
  if (!path.Succeeded()) return LoadResult::Failure(path.Error());

  auto asset = std::make_shared<detail::AssetImpl>();
  asset->entry = path.Value();
  asset->limits = limits;

  std::vector<std::string> pending{asset->entry};
  std::size_t total = 0;
  for (std::size_t index = 0; index < pending.size(); ++index) {
    const std::string current = pending[index];
    if (asset->files.contains(current)) continue;
    if (asset->files.size() >= limits.files) {
      return LoadResult::Failure({LoadErrorCode::ResourceLimit, current, "Too many model dependencies"});
    }
    auto loaded = fetch_file(current, total);
    if (!loaded.Succeeded()) return LoadResult::Failure(loaded.Error());
    asset->files.emplace(current, std::move(loaded).Value());
    if (index == 0) {
      auto manifest = detail::ParseManifest(*asset);
      if (!manifest.Succeeded()) return LoadResult::Failure(manifest.Error());
      asset->manifest = std::move(manifest).Value();
      pending.insert(pending.end(), asset->manifest.dependencies.begin(), asset->manifest.dependencies.end());
    }
  }
  auto prepared = detail::PrepareAssetSync(*asset);
  if (!prepared.Succeeded()) return LoadResult::Failure(prepared.Error());
  asset->info = std::move(prepared).Value();
  detail::BuildLookups(*asset);
  return LoadResult::Success(detail::Access::MakeAsset(std::move(asset)));
}

Task<Result<ModelAsset, LoadError>> LoadPackageAsyncStream(
    std::string entry_path, OpenResourceAsync open_resource, LoadLimits limits) {
  using LoadResult = Result<ModelAsset, LoadError>;
  auto path = detail::ResolvePath({}, entry_path);
  if (!path.Succeeded()) co_return LoadResult::Failure(path.Error());

  auto asset = std::make_shared<detail::AssetImpl>();
  asset->entry = path.Value();
  asset->limits = limits;

  std::vector<std::string> pending{asset->entry};
  std::size_t total = 0;
  for (std::size_t index = 0; index < pending.size(); ++index) {
    const std::string current = pending[index];
    if (asset->files.contains(current)) continue;
    if (asset->files.size() >= limits.files) {
      co_return LoadResult::Failure({LoadErrorCode::ResourceLimit, current, "Too many model dependencies"});
    }
    auto opened = co_await open_resource(current);
    if (!opened.Succeeded()) {
      co_return LoadResult::Failure({LoadErrorCode::Io, current, "Cannot open model resource", opened.Error()});
    }
    auto stream = std::move(opened).Value();
    Bytes bytes;
    for (;;) {
      auto read = co_await stream.ReadAsync(64 * 1024);
      if (!read.Succeeded()) {
        co_return LoadResult::Failure({LoadErrorCode::Io, current, "Cannot read model resource", read.Error()});
      }
      const auto& chunk = read.Value();
      if (chunk.empty()) break;
      if (chunk.size() > limits.file_bytes - bytes.size() || chunk.size() > limits.total_bytes - total) {
        co_return LoadResult::Failure({LoadErrorCode::ResourceLimit, current, "Model resource byte limit exceeded"});
      }
      bytes.insert(bytes.end(), chunk.begin(), chunk.end());
      total += chunk.size();
    }
    asset->files.emplace(current, std::move(bytes));
    if (index == 0) {
      auto manifest = detail::ParseManifest(*asset);
      if (!manifest.Succeeded()) co_return LoadResult::Failure(manifest.Error());
      asset->manifest = std::move(manifest).Value();
      pending.insert(pending.end(), asset->manifest.dependencies.begin(), asset->manifest.dependencies.end());
    }
  }
  auto prepared = co_await detail::PrepareAssetAsync(*asset);
  if (!prepared.Succeeded()) co_return LoadResult::Failure(prepared.Error());
  asset->info = std::move(prepared).Value();
  detail::BuildLookups(*asset);
  co_return LoadResult::Success(detail::Access::MakeAsset(std::move(asset)));
}

template <class FetchSync>
Task<Result<ModelAsset, LoadError>> LoadPackageAsyncDirect(
    std::string entry_path, FetchSync fetch_file, LoadLimits limits) {
  using LoadResult = Result<ModelAsset, LoadError>;
  auto path = detail::ResolvePath({}, entry_path);
  if (!path.Succeeded()) co_return LoadResult::Failure(path.Error());

  auto asset = std::make_shared<detail::AssetImpl>();
  asset->entry = path.Value();
  asset->limits = limits;

  std::vector<std::string> pending{asset->entry};
  std::size_t total = 0;
  for (std::size_t index = 0; index < pending.size(); ++index) {
    const std::string current = pending[index];
    if (asset->files.contains(current)) continue;
    if (asset->files.size() >= limits.files) {
      co_return LoadResult::Failure({LoadErrorCode::ResourceLimit, current, "Too many model dependencies"});
    }
    auto loaded = fetch_file(current, total);
    if (!loaded.Succeeded()) co_return LoadResult::Failure(loaded.Error());
    asset->files.emplace(current, std::move(loaded).Value());
    if (index == 0) {
      auto manifest = detail::ParseManifest(*asset);
      if (!manifest.Succeeded()) co_return LoadResult::Failure(manifest.Error());
      asset->manifest = std::move(manifest).Value();
      pending.insert(pending.end(), asset->manifest.dependencies.begin(), asset->manifest.dependencies.end());
    }
  }
  auto prepared = co_await detail::PrepareAssetAsync(*asset);
  if (!prepared.Succeeded()) co_return LoadResult::Failure(prepared.Error());
  asset->info = std::move(prepared).Value();
  detail::BuildLookups(*asset);
  co_return LoadResult::Success(detail::Access::MakeAsset(std::move(asset)));
}

} // namespace

Result<ModelAsset, LoadError> LoadModel(const PackageSource& source, LoadLimits limits) {
  using LoadResult = Result<ModelAsset, LoadError>;
  detail::ValidateLimits(limits);
  const auto& impl = detail::Access::Source(source);
  if (!impl) throw std::invalid_argument("Live2D PackageSource is empty");
#if defined(LIVE2D_BACKEND_AVAILABLE) && !LIVE2D_BACKEND_AVAILABLE
  return LoadResult::Failure(
      {LoadErrorCode::UnsupportedBackend, {}, "Live2D Cubism SDK was not available when HuxerUI::Live2D was built"});
#endif

  if (const auto* file = std::get_if<detail::FileSource>(&impl->data)) {
    auto root = file->entry_file.Parent();
    if (!root || file->entry_file.Name().empty()) {
      return LoadResult::Failure(
          {LoadErrorCode::InvalidPath, file->entry_file.Path(), "Model entry must have a parent directory and filename"});
    }
    return LoadPackageSyncImpl(
        file->entry_file.Name(),
        [root = *root, limits](const std::string& current, std::size_t& total) -> Result<Bytes, LoadError> {
          auto opened = root.Resolve(current).OpenRead();
          if (!opened.Succeeded()) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::Io, current, "Cannot open model resource", opened.Error()});
          }
          return ReadStreamBounded(opened.Value(), current, limits, total);
        },
        limits);
  }

  if (const auto* memory = std::get_if<detail::MemorySource>(&impl->data)) {
    return LoadPackageSyncImpl(
        memory->entry_path,
        [&](const std::string& current, std::size_t& total) -> Result<Bytes, LoadError> {
          const auto it = memory->files.find(current);
          if (it == memory->files.end()) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::Io, current, "Model resource not found in memory package",
                 IoError{IoErrorCode::NotFound, current}});
          }
          const auto& bytes = it->second;
          if (bytes.size() > limits.file_bytes || bytes.size() > limits.total_bytes - total) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::ResourceLimit, current, "Model resource byte limit exceeded"});
          }
          total += bytes.size();
          return Result<Bytes, LoadError>::Success(bytes);
        },
        limits);
  }

  if (const auto* reader = std::get_if<detail::ReaderSource>(&impl->data)) {
    return LoadPackageSyncImpl(
        reader->entry_path,
        [&](const std::string& current, std::size_t& total) -> Result<Bytes, LoadError> {
          auto read = reader->read_resource(current);
          if (!read.Succeeded()) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::Io, current, "Cannot read model resource", read.Error()});
          }
          auto bytes = std::move(read).Value();
          if (bytes.size() > limits.file_bytes || bytes.size() > limits.total_bytes - total) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::ResourceLimit, current, "Model resource byte limit exceeded"});
          }
          total += bytes.size();
          return Result<Bytes, LoadError>::Success(std::move(bytes));
        },
        limits);
  }

  return LoadResult::Failure(
      {LoadErrorCode::UnsupportedBackend, {}, "Asynchronous PackageSource requires LoadModelAsync()"});
}

Task<Result<ModelAsset, LoadError>> LoadModelAsync(PackageSource source, LoadLimits limits) {
  using LoadResult = Result<ModelAsset, LoadError>;
  detail::ValidateLimits(limits);
  const auto impl = detail::Access::Source(source);
  if (!impl) throw std::invalid_argument("Live2D PackageSource is empty");
#if defined(LIVE2D_BACKEND_AVAILABLE) && !LIVE2D_BACKEND_AVAILABLE
  co_return LoadResult::Failure(
      {LoadErrorCode::UnsupportedBackend, {}, "Live2D Cubism SDK was not available when HuxerUI::Live2D was built"});
#endif

  if (const auto* file = std::get_if<detail::FileSource>(&impl->data)) {
    auto root = file->entry_file.Parent();
    if (!root || file->entry_file.Name().empty()) {
      co_return LoadResult::Failure(
          {LoadErrorCode::InvalidPath, file->entry_file.Path(), "Model entry must have a parent directory and filename"});
    }
    co_return co_await LoadPackageAsyncStream(
        file->entry_file.Name(),
        [root = *root](std::string path) { return root.Resolve(path).OpenReadAsync(); },
        limits);
  }

  if (const auto* raw = std::get_if<detail::RawResourceSource>(&impl->data)) {
    const auto key = raw->entry_resource.Key();
    if (!key.starts_with("raw/") || key.size() == 4) {
      co_return LoadResult::Failure(
          {LoadErrorCode::InvalidPath, std::string(key), "Model resource key must start with raw/ and name a file"});
    }
    co_return co_await LoadPackageAsyncStream(std::string(key.substr(4)), raw->open_resource, limits);
  }

  if (const auto* async_reader = std::get_if<detail::AsyncReaderSource>(&impl->data)) {
    co_return co_await LoadPackageAsyncStream(async_reader->entry_path, async_reader->open_resource, limits);
  }

  if (const auto* memory = std::get_if<detail::MemorySource>(&impl->data)) {
    co_return co_await LoadPackageAsyncDirect(
        memory->entry_path,
        [impl, memory, limits](const std::string& current, std::size_t& total) -> Result<Bytes, LoadError> {
          const auto it = memory->files.find(current);
          if (it == memory->files.end()) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::Io, current, "Model resource not found in memory package",
                 IoError{IoErrorCode::NotFound, current}});
          }
          const auto& bytes = it->second;
          if (bytes.size() > limits.file_bytes || bytes.size() > limits.total_bytes - total) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::ResourceLimit, current, "Model resource byte limit exceeded"});
          }
          total += bytes.size();
          return Result<Bytes, LoadError>::Success(bytes);
        },
        limits);
  }

  if (const auto* reader = std::get_if<detail::ReaderSource>(&impl->data)) {
    co_return co_await LoadPackageAsyncDirect(
        reader->entry_path,
        [impl, reader, limits](const std::string& current, std::size_t& total) -> Result<Bytes, LoadError> {
          auto read = reader->read_resource(current);
          if (!read.Succeeded()) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::Io, current, "Cannot read model resource", read.Error()});
          }
          auto bytes = std::move(read).Value();
          if (bytes.size() > limits.file_bytes || bytes.size() > limits.total_bytes - total) {
            return Result<Bytes, LoadError>::Failure(
                {LoadErrorCode::ResourceLimit, current, "Model resource byte limit exceeded"});
          }
          total += bytes.size();
          return Result<Bytes, LoadError>::Success(std::move(bytes));
        },
        limits);
  }

  co_return LoadResult::Failure({LoadErrorCode::InvalidModel, {}, "Unsupported PackageSource variant"});
}

// ============================================================================
// ModelSession
// ============================================================================

ModelSession::ModelSession(std::shared_ptr<detail::SessionImpl> impl) : impl_(std::move(impl)) {}

Result<ModelSession, PlaybackError> ModelSession::Create(ModelAsset asset, SessionOptions options) {
  using Created = Result<ModelSession, PlaybackError>;
  if (!asset.HasValue()) throw std::invalid_argument("ModelSession::Create requires a loaded ModelAsset");
  auto player = detail::CreatePlayerSync(detail::Access::Asset(asset), options);
  if (!player.Succeeded()) return Created::Failure(player.Error());
  auto impl = std::make_shared<detail::SessionImpl>();
  impl->asset = std::move(asset);
  impl->options = options;
  impl->player = std::move(player).Value();
  impl->texture = impl->player->Texture();
  impl->status = SessionStatus::Ready;
  return Created::Success(ModelSession(std::move(impl)));
}

Task<Result<ModelSession, PlaybackError>> ModelSession::CreateAsync(ModelAsset asset, SessionOptions options) {
  using Created = Result<ModelSession, PlaybackError>;
  if (!asset.HasValue()) throw std::invalid_argument("ModelSession::CreateAsync requires a loaded ModelAsset");
  auto player = co_await detail::CreatePlayerAsync(detail::Access::Asset(asset), options);
  if (!player.Succeeded()) co_return Created::Failure(player.Error());
  auto impl = std::make_shared<detail::SessionImpl>();
  impl->asset = std::move(asset);
  impl->options = options;
  impl->player = std::move(player).Value();
  impl->texture = impl->player->Texture();
  impl->status = SessionStatus::Ready;
  co_return Created::Success(ModelSession(std::move(impl)));
}

bool ModelSession::HasValue() const noexcept { return static_cast<bool>(impl_); }

SessionStatus ModelSession::Status() const noexcept {
  if (!impl_) return SessionStatus::Empty;
  std::lock_guard lock(impl_->state_mutex);
  return impl_->status;
}

PlaybackError ModelSession::LastError() const {
  if (!impl_) return {};
  std::lock_guard lock(impl_->state_mutex);
  return impl_->status == SessionStatus::Failed ? impl_->failure : PlaybackError{};
}

SessionMode ModelSession::Mode() const noexcept {
  return impl_ ? impl_->options.mode : SessionMode::SimulationOnly;
}

const ModelAsset& ModelSession::Asset() const {
  if (!impl_) throw std::logic_error("Live2D ModelSession has no value");
  return impl_->asset;
}

void ModelSession::Close() const noexcept {
  if (!impl_) return;
  std::shared_ptr<detail::Player> to_destroy;
  {
    std::lock_guard op_lock(impl_->op_mutex);
    std::lock_guard state_lock(impl_->state_mutex);
    if (impl_->status == SessionStatus::Closed) return;
    impl_->status = SessionStatus::Closed;
    impl_->view_frame_driver = nullptr;
    impl_->wake_owner = nullptr;
    impl_->wake = {};
    to_destroy = std::move(impl_->player);
  }
  to_destroy.reset();
}

std::shared_ptr<ExternalTexture> ModelSession::Texture() const noexcept {
  if (!impl_) return nullptr;
  std::lock_guard lock(impl_->state_mutex);
  return impl_->texture;
}

namespace {

PlaybackError CheckSessionReadyLocked(const detail::SessionImpl& impl) {
  std::lock_guard state_lock(impl.state_mutex);
  switch (impl.status) {
    case SessionStatus::Empty:
    case SessionStatus::Closed:
      return {PlaybackErrorCode::Closed, "The Live2D session is closed"};
    case SessionStatus::Preparing:
      return {PlaybackErrorCode::NotReady, "The Live2D session is still preparing"};
    case SessionStatus::Failed:
      return impl.failure;
    case SessionStatus::Ready:
      if (!impl.player) return {PlaybackErrorCode::Closed, "The Live2D session is closed"};
      return {};
  }
  return {PlaybackErrorCode::Closed, "The Live2D session is closed"};
}

void NotifyWake(const detail::SessionImpl& impl) {
  std::function<void()> wake;
  {
    std::lock_guard state_lock(impl.state_mutex);
    wake = impl.wake;
  }
  if (wake) wake();
}

} // namespace

PlaybackError ModelSession::Step(double delta_seconds, const EvaluationOptions& options) const {
  detail::ValidateDelta(delta_seconds);
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  detail::ValidateEvaluation(impl_->asset, options);
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) return err;
  return impl_->player->Step(delta_seconds, options);
}

PlaybackError ModelSession::Render(
    int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options) const {
  detail::ValidatePixelDimensions(pixel_width, pixel_height);
  detail::ValidateDelta(delta_seconds);
  detail::ValidateCamera(options.camera);
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  detail::ValidateEvaluation(impl_->asset, options.evaluation);
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) return err;
  return impl_->player->Render(pixel_width, pixel_height, delta_seconds, options);
}

PlaybackError ModelSession::RenderPixelsInto(
    int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options,
    std::span<std::byte> destination, std::size_t bytes_per_row) const {
  detail::ValidatePixelDimensions(pixel_width, pixel_height);
  detail::ValidateDelta(delta_seconds);
  detail::ValidateCamera(options.camera);
  detail::ValidatePixelBuffer(pixel_width, pixel_height, destination, bytes_per_row);
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  detail::ValidateEvaluation(impl_->asset, options.evaluation);
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) return err;
  return impl_->player->RenderPixelsInto(pixel_width, pixel_height, delta_seconds, options, destination, bytes_per_row);
}

Result<RenderedPixels, PlaybackError> ModelSession::RenderPixels(
    int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options) const {
  using RenderResult = Result<RenderedPixels, PlaybackError>;
  detail::ValidatePixelDimensions(pixel_width, pixel_height);
  detail::ValidateDelta(delta_seconds);
  detail::ValidateCamera(options.camera);
  if (!impl_) return RenderResult::Failure({PlaybackErrorCode::Closed, "The Live2D session is empty"});
  detail::ValidateEvaluation(impl_->asset, options.evaluation);

  RenderedPixels out;
  out.width = pixel_width;
  out.height = pixel_height;
  out.bytes_per_row = pixel_width * 4;
  out.rgba.resize(static_cast<std::size_t>(out.bytes_per_row) * static_cast<std::size_t>(pixel_height));
  auto err = RenderPixelsInto(pixel_width, pixel_height, delta_seconds, options,
                              out.rgba, static_cast<std::size_t>(out.bytes_per_row));
  if (err.code != PlaybackErrorCode::None) return RenderResult::Failure(std::move(err));
  return RenderResult::Success(std::move(out));
}

PlaybackError ModelSession::ReadPixelsInto(
    std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const {
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) return err;
  return impl_->player->ReadPixelsInto(destination, bytes_per_row, out_width, out_height);
}

Result<PlaybackId, PlaybackError> ModelSession::PlayMotion(
    std::string_view group, int index, MotionOptions options) const {
  using PlayResult = Result<PlaybackId, PlaybackError>;
  if (options.priority <= 0) throw std::invalid_argument("Live2D motion priority must be positive");
  if (!std::isfinite(options.start_time_seconds) || options.start_time_seconds < 0.0F) {
    throw std::invalid_argument("Live2D motion start_time_seconds must be finite and non-negative");
  }
  if (!impl_) return PlayResult::Failure({PlaybackErrorCode::Closed, "The Live2D session is empty"});
  PlaybackId id{};
  {
    std::lock_guard op_lock(impl_->op_mutex);
    if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) {
      return PlayResult::Failure(std::move(err));
    }
    if (impl_->next_playback == std::numeric_limits<std::uint64_t>::max()) {
      throw std::overflow_error("Live2D playback identity exhausted");
    }
    id = PlaybackId{impl_->next_playback};
    auto err = impl_->player->PlayMotion(id, group, index, options);
    if (err.code != PlaybackErrorCode::None) return PlayResult::Failure(std::move(err));
    ++impl_->next_playback;
  }
  NotifyWake(*impl_);
  return PlayResult::Success(id);
}

PlaybackError ModelSession::StopMotion() const {
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  PlaybackError err;
  {
    std::lock_guard op_lock(impl_->op_mutex);
    err = CheckSessionReadyLocked(*impl_);
    if (err.code != PlaybackErrorCode::None) return err;
    err = impl_->player->StopMotion();
  }
  if (err.code == PlaybackErrorCode::None) NotifyWake(*impl_);
  return err;
}

PlaybackError ModelSession::SetExpression(std::string_view name) const {
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  PlaybackError err;
  {
    std::lock_guard op_lock(impl_->op_mutex);
    err = CheckSessionReadyLocked(*impl_);
    if (err.code != PlaybackErrorCode::None) return err;
    err = impl_->player->SetExpression(name);
  }
  if (err.code == PlaybackErrorCode::None) NotifyWake(*impl_);
  return err;
}

PlaybackError ModelSession::ClearExpression() const {
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  PlaybackError err;
  {
    std::lock_guard op_lock(impl_->op_mutex);
    err = CheckSessionReadyLocked(*impl_);
    if (err.code != PlaybackErrorCode::None) return err;
    err = impl_->player->ClearExpression();
  }
  if (err.code == PlaybackErrorCode::None) NotifyWake(*impl_);
  return err;
}

std::vector<MotionFinished> ModelSession::TakeFinishedMotions() const {
  if (!impl_) return {};
  std::lock_guard op_lock(impl_->op_mutex);
  if (CheckSessionReadyLocked(*impl_).code != PlaybackErrorCode::None) return {};
  return impl_->player->TakeFinished();
}

PlaybackError ModelSession::Reset(ResetOptions options) const {
  if (!impl_) return {PlaybackErrorCode::Closed, "The Live2D session is empty"};
  PlaybackError err;
  {
    std::lock_guard op_lock(impl_->op_mutex);
    err = CheckSessionReadyLocked(*impl_);
    if (err.code != PlaybackErrorCode::None) return err;
    err = impl_->player->Reset(options);
  }
  if (err.code == PlaybackErrorCode::None) NotifyWake(*impl_);
  return err;
}

bool ModelSession::IsAnimating() const {
  if (!impl_) return false;
  std::lock_guard op_lock(impl_->op_mutex);
  if (CheckSessionReadyLocked(*impl_).code != PlaybackErrorCode::None) return false;
  return impl_->player->IsAnimating();
}

Result<float, PlaybackError> ModelSession::GetParameterValue(ParameterHandle handle) const {
  using ValueResult = Result<float, PlaybackError>;
  if (!impl_) return ValueResult::Failure({PlaybackErrorCode::Closed, "The Live2D session is empty"});
  if (!handle.IsValid() || handle.index >= static_cast<std::int32_t>(impl_->asset.Info().parameters.size())) {
    throw std::invalid_argument("Live2D ParameterHandle out of range");
  }
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) {
    return ValueResult::Failure(std::move(err));
  }
  return impl_->player->GetParameterValue(handle);
}

Result<float, PlaybackError> ModelSession::GetPartOpacity(PartHandle handle) const {
  using ValueResult = Result<float, PlaybackError>;
  if (!impl_) return ValueResult::Failure({PlaybackErrorCode::Closed, "The Live2D session is empty"});
  if (!handle.IsValid() || handle.index >= static_cast<std::int32_t>(impl_->asset.Info().parts.size())) {
    throw std::invalid_argument("Live2D PartHandle out of range");
  }
  std::lock_guard op_lock(impl_->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl_); err.code != PlaybackErrorCode::None) {
    return ValueResult::Failure(std::move(err));
  }
  return impl_->player->GetPartOpacity(handle);
}

std::string ModelSession::HitTest(Point normalized, Size viewport_pixels, const Camera2D& camera) const {
  if (!std::isfinite(viewport_pixels.width) || !std::isfinite(viewport_pixels.height) ||
      viewport_pixels.width <= 0.0F || viewport_pixels.height <= 0.0F) {
    throw std::invalid_argument("Live2D HitTest viewport_pixels must be finite and positive");
  }
  detail::ValidateCamera(camera);
  if (!impl_) return {};
  std::lock_guard op_lock(impl_->op_mutex);
  if (CheckSessionReadyLocked(*impl_).code != PlaybackErrorCode::None) return {};
  return impl_->player->HitTest(normalized, viewport_pixels, camera);
}

// ============================================================================
// live2d_render_data.h
// ============================================================================

std::vector<TextureImageView> InspectTextures(const ModelAsset& asset) {
  if (!asset.HasValue()) throw std::invalid_argument("InspectTextures requires a loaded ModelAsset");
  const auto& impl = detail::Access::Asset(asset);
  std::vector<TextureImageView> views;
  views.reserve(impl->images.size());
  for (const auto& img : impl->images) {
    views.push_back({img.width, img.height, img.rgba});
  }
  return views;
}

Result<RenderFrameView, PlaybackError> InspectRenderFrame(
    const ModelSession& session, int pixel_width, int pixel_height, const Camera2D& camera) {
  using FrameResult = Result<RenderFrameView, PlaybackError>;
  detail::ValidatePixelDimensions(pixel_width, pixel_height);
  detail::ValidateCamera(camera);
  const auto& impl = detail::Access::Session(session);
  if (!impl) return FrameResult::Failure({PlaybackErrorCode::Closed, "The Live2D session is empty"});
  std::lock_guard op_lock(impl->op_mutex);
  if (auto err = CheckSessionReadyLocked(*impl); err.code != PlaybackErrorCode::None) {
    return FrameResult::Failure(std::move(err));
  }
  return impl->player->InspectRenderFrame(pixel_width, pixel_height, camera);
}

} // namespace huxerui::live2d
