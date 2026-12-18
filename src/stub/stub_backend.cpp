#include "model_internal.h"

namespace huxerui::live2d::detail {

Result<Manifest, LoadError> ParseManifest(AssetImpl& asset) {
  return Result<Manifest, LoadError>::Failure(
      {LoadErrorCode::UnsupportedBackend, asset.entry, "Cubism SDK is not available in this build"});
}

Result<ModelInfo, LoadError> PrepareAssetSync(AssetImpl& asset) {
  return Result<ModelInfo, LoadError>::Failure(
      {LoadErrorCode::UnsupportedBackend, asset.entry, "Cubism SDK is not available in this build"});
}

Task<Result<ModelInfo, LoadError>> PrepareAssetAsync(AssetImpl& asset) {
  co_return Result<ModelInfo, LoadError>::Failure(
      {LoadErrorCode::UnsupportedBackend, asset.entry, "Cubism SDK is not available in this build"});
}

Result<std::shared_ptr<Player>, PlaybackError> CreatePlayerSync(
    std::shared_ptr<const AssetImpl>, SessionOptions) {
  return Result<std::shared_ptr<Player>, PlaybackError>::Failure(
      {PlaybackErrorCode::UnsupportedBackend, "Cubism SDK is not available in this build"});
}

Task<Result<std::shared_ptr<Player>, PlaybackError>> CreatePlayerAsync(
    std::shared_ptr<const AssetImpl>, SessionOptions) {
  co_return Result<std::shared_ptr<Player>, PlaybackError>::Failure(
      {PlaybackErrorCode::UnsupportedBackend, "Cubism SDK is not available in this build"});
}

} // namespace huxerui::live2d::detail
