#pragma once

#include "model_internal.h"

namespace huxerui::live2d::detail {

DecodedImage DecodeImage(const Bytes& bytes, const LoadLimits& limits);
std::vector<DecodedImage> DecodeImagesSync(const AssetImpl& asset);
Task<std::vector<DecodedImage>> DecodeImagesAsync(const AssetImpl& asset);

} // namespace huxerui::live2d::detail
