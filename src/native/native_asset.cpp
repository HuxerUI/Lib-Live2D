#include "native_model.h"
#include "image_decode.h"

#include <Id/CubismId.hpp>
#include <Id/CubismIdManager.hpp>
#include <Utils/CubismJson.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>

#if defined(LIVE2D_EMBEDDED_SHADERS)
#include "embedded_shaders.h"
#endif

namespace huxerui::live2d::detail {

std::recursive_mutex& CubismLifecycleMutex() {
  static std::recursive_mutex mutex;
  return mutex;
}

namespace {

class Allocator final : public cubism::ICubismAllocator {
public:
  void* Allocate(cubism::csmSizeType size) override { return std::malloc(size); }
  void Deallocate(void* memory) override { std::free(memory); }
  void* AllocateAligned(cubism::csmSizeType size, cubism::csmUint32 alignment) override {
    const auto align = std::max<std::size_t>(alignment, alignof(void*));
    auto* raw = std::malloc(size + align - 1 + sizeof(void*));
    if (!raw) return nullptr;
    const auto address = reinterpret_cast<std::uintptr_t>(raw) + sizeof(void*);
    auto* aligned = reinterpret_cast<void*>((address + align - 1) & ~(align - 1));
    reinterpret_cast<void**>(aligned)[-1] = raw;
    return aligned;
  }
  void DeallocateAligned(void* memory) override {
    if (memory) std::free(reinterpret_cast<void**>(memory)[-1]);
  }
};

#if defined(LIVE2D_EMBEDDED_SHADERS)
cubism::csmByte* LoadShader(const std::string path, cubism::csmSizeInt* size) {
  *size = 0;
  for (const auto& shader : embedded_shaders) {
    if (shader.path != path) continue;
    auto* bytes = static_cast<cubism::csmByte*>(std::malloc(shader.source.size()));
    if (!bytes) return nullptr;
    std::memcpy(bytes, shader.source.data(), shader.source.size());
    *size = static_cast<cubism::csmSizeInt>(shader.source.size());
    return bytes;
  }
  return nullptr;
}

void ReleaseShader(cubism::csmByte* bytes) { std::free(bytes); }
#endif

class Runtime {
public:
  Runtime() {
    if (cubism::CubismFramework::IsStarted()) throw std::logic_error("Another Cubism provider is already initialized");
    options_.LoggingLevel = cubism::CubismFramework::Option::LogLevel_Off;
#if defined(LIVE2D_EMBEDDED_SHADERS)
    options_.LoadFileFunction = LoadShader;
    options_.ReleaseBytesFunction = ReleaseShader;
#endif
    if (!cubism::CubismFramework::StartUp(&allocator_, &options_)) throw std::runtime_error("Cannot start Cubism");
    cubism::CubismFramework::Initialize();
  }
  ~Runtime() {
    std::lock_guard lock(CubismLifecycleMutex());
    graphics.reset();
    cubism::CubismFramework::Dispose();
    cubism::CubismFramework::CleanUp();
  }
  std::shared_ptr<void> graphics;

private:
  Allocator allocator_;
  cubism::CubismFramework::Option options_{};
};

MotionInfo ParseMotionTiming(
    const Bytes& bytes, cubism::CubismModelSettingJson& setting, const std::string& group, int index) {
  MotionInfo info;
  info.index = index;
  float motion_fade_in = 1.0F;
  float motion_fade_out = 1.0F;
  if (!bytes.empty() && bytes.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    if (auto* json = cubism::Utils::CubismJson::Create(
            reinterpret_cast<const cubism::csmByte*>(bytes.data()), static_cast<cubism::csmSizeInt>(bytes.size()))) {
      auto& root = json->GetRoot();
      if (root.IsMap() && root["Meta"].IsMap()) {
        auto& meta = root["Meta"];
        if (meta["Duration"].IsFloat()) {
          info.duration_seconds = std::max(0.0F, meta["Duration"].ToFloat());
        }
        if (meta["FadeInTime"].IsFloat()) {
          motion_fade_in = std::max(0.0F, meta["FadeInTime"].ToFloat());
        }
        if (meta["FadeOutTime"].IsFloat()) {
          motion_fade_out = std::max(0.0F, meta["FadeOutTime"].ToFloat());
        }
      }
      cubism::Utils::CubismJson::Delete(json);
    }
  }
  const float override_in = setting.GetMotionFadeInTimeValue(group.c_str(), index);
  const float override_out = setting.GetMotionFadeOutTimeValue(group.c_str(), index);
  info.fade_in_seconds = override_in >= 0.0F ? override_in : motion_fade_in;
  info.fade_out_seconds = override_out >= 0.0F ? override_out : motion_fade_out;
  return info;
}

Result<ModelInfo, LoadError> BuildModelInfo(AssetImpl& asset) {
  using Prepared = Result<ModelInfo, LoadError>;
  std::lock_guard lock(CubismLifecycleMutex());
  NativeModel model(asset);
  auto* core_model = model.GetModel();
  ModelInfo info;
  info.canvas = {core_model->GetCanvasWidthPixel(), core_model->GetCanvasHeightPixel()};
  if (!(info.canvas.width > 0 && info.canvas.height > 0) || core_model->GetDrawableCount() > 100000) {
    return Prepared::Failure({LoadErrorCode::ResourceLimit, asset.manifest.moc, "Unsupported model geometry"});
  }
  info.parameters.reserve(static_cast<std::size_t>(core_model->GetParameterCount()));
  for (int index = 0; index < core_model->GetParameterCount(); ++index) {
    info.parameters.push_back({
        ParameterHandle{index},
        core_model->GetParameterId(index)->GetString().GetRawString(),
        core_model->GetParameterMinimumValue(index),
        core_model->GetParameterMaximumValue(index),
        core_model->GetParameterDefaultValue(index),
    });
  }
  info.parts.reserve(static_cast<std::size_t>(core_model->GetPartCount()));
  for (int index = 0; index < core_model->GetPartCount(); ++index) {
    info.parts.push_back({
        PartHandle{index},
        core_model->GetPartId(index)->GetString().GetRawString(),
        core_model->GetPartOpacity(index),
    });
  }
  const auto& entry = asset.files.at(asset.entry);
  cubism::CubismModelSettingJson setting(
      reinterpret_cast<const cubism::csmByte*>(entry.data()), static_cast<cubism::csmSizeInt>(entry.size()));
  for (int i = 0; i < setting.GetMotionGroupCount(); ++i) {
    MotionGroup group;
    group.name = setting.GetMotionGroupName(i);
    const int count = setting.GetMotionCount(group.name.c_str());
    group.motions.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
      const auto found = std::find_if(asset.manifest.motions.begin(), asset.manifest.motions.end(),
          [&](const MotionFile& file) { return file.group == group.name && file.index == index; });
      const Bytes empty;
      const Bytes& motion_bytes = found != asset.manifest.motions.end() ? asset.files.at(found->path) : empty;
      group.motions.push_back(ParseMotionTiming(motion_bytes, setting, group.name, index));
    }
    info.motion_groups.push_back(std::move(group));
  }
  for (const auto& [name, path] : asset.manifest.expressions) info.expressions.push_back(name);
  for (int i = 0; i < setting.GetHitAreasCount(); ++i) info.hit_areas.emplace_back(setting.GetHitAreaName(i));
  for (int i = 0; i < setting.GetEyeBlinkParameterCount(); ++i) {
    const int idx = core_model->GetParameterIndex(setting.GetEyeBlinkParameterId(i));
    if (idx >= 0 && idx < core_model->GetParameterCount()) info.eye_blink_parameters.push_back(ParameterHandle{idx});
  }
  for (int i = 0; i < setting.GetLipSyncParameterCount(); ++i) {
    const int idx = core_model->GetParameterIndex(setting.GetLipSyncParameterId(i));
    if (idx >= 0 && idx < core_model->GetParameterCount()) info.lip_sync_parameters.push_back(ParameterHandle{idx});
  }
  return Prepared::Success(std::move(info));
}

} // namespace

std::shared_ptr<void>& CubismGraphicsContext(const std::shared_ptr<void>& runtime) {
  return std::static_pointer_cast<Runtime>(runtime)->graphics;
}

std::shared_ptr<void> AcquireCubism() {
  std::lock_guard lock(CubismLifecycleMutex());
  static std::weak_ptr<Runtime> runtime;
  auto current = runtime.lock();
  if (!current) {
    current = std::make_shared<Runtime>();
    runtime = current;
  }
  return current;
}

Result<Manifest, LoadError> ParseManifest(AssetImpl& asset) {
  using Parsed = Result<Manifest, LoadError>;
  std::lock_guard lock(CubismLifecycleMutex());
  asset.runtime = AcquireCubism();
  const auto& bytes = asset.files.at(asset.entry);
  if (bytes.empty() || bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return Parsed::Failure({LoadErrorCode::InvalidModel, asset.entry, "Invalid model manifest size"});
  }
  cubism::CubismModelSettingJson setting(
      reinterpret_cast<const cubism::csmByte*>(bytes.data()), static_cast<cubism::csmSizeInt>(bytes.size()));
  auto* json = setting.GetJsonPointer();
  if (!json || !json->GetRoot().IsMap() || json->GetRoot()["Version"].ToInt() != 3 ||
      !json->GetRoot()["FileReferences"].IsMap() ||
      !json->GetRoot()["FileReferences"]["Moc"].IsString() || setting.GetTextureCount() <= 0) {
    return Parsed::Failure({LoadErrorCode::InvalidModel, asset.entry, "Expected a Cubism model3 manifest"});
  }
  Manifest manifest;
  const auto slash = asset.entry.rfind('/');
  const std::string base = slash == std::string::npos ? "" : asset.entry.substr(0, slash);
  std::optional<LoadError> error;
  std::set<std::string> dependencies;
  auto resolve = [&](const char* value) {
    auto path = ResolvePath(base, value ? value : "");
    if (!path.Succeeded()) {
      error = path.Error();
      error->path = asset.entry;
      return std::string{};
    }
    dependencies.insert(path.Value());
    return path.Value();
  };
  manifest.moc = resolve(setting.GetModelFileName());
  for (int i = 0; i < setting.GetTextureCount(); ++i) manifest.textures.push_back(resolve(setting.GetTextureFileName(i)));
  for (int group = 0; group < setting.GetMotionGroupCount(); ++group) {
    const std::string name = setting.GetMotionGroupName(group);
    for (int index = 0; index < setting.GetMotionCount(name.c_str()); ++index) {
      manifest.motions.push_back({name, index, resolve(setting.GetMotionFileName(name.c_str(), index))});
    }
  }
  for (int index = 0; index < setting.GetExpressionCount(); ++index) {
    const auto [entry, inserted] = manifest.expressions.emplace(
        setting.GetExpressionName(index), resolve(setting.GetExpressionFileName(index)));
    if (!inserted) return Parsed::Failure({LoadErrorCode::InvalidModel, asset.entry, "Duplicate expression name"});
  }
  for (const char* file : {setting.GetPhysicsFileName(), setting.GetPoseFileName(),
                           setting.GetDisplayInfoFileName(), setting.GetUserDataFile()}) {
    if (file && *file) resolve(file);
  }
  if (error) return Parsed::Failure(*error);
  manifest.dependencies.assign(dependencies.begin(), dependencies.end());
  return Parsed::Success(std::move(manifest));
}

Result<ModelInfo, LoadError> PrepareAssetSync(AssetImpl& asset) {
  using Prepared = Result<ModelInfo, LoadError>;
  const auto& moc = asset.files.at(asset.manifest.moc);
  if (moc.size() < 64 || moc.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return Prepared::Failure({LoadErrorCode::InvalidModel, asset.manifest.moc, "Invalid moc size"});
  }
  try {
    asset.images = DecodeImagesSync(asset);
    return BuildModelInfo(asset);
  } catch (const std::runtime_error& error) {
    return Prepared::Failure({LoadErrorCode::InvalidModel, asset.entry, error.what()});
  }
}

Task<Result<ModelInfo, LoadError>> PrepareAssetAsync(AssetImpl& asset) {
  using Prepared = Result<ModelInfo, LoadError>;
  const auto& moc = asset.files.at(asset.manifest.moc);
  if (moc.size() < 64 || moc.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    co_return Prepared::Failure({LoadErrorCode::InvalidModel, asset.manifest.moc, "Invalid moc size"});
  }
  try {
    asset.images = co_await DecodeImagesAsync(asset);
    co_return BuildModelInfo(asset);
  } catch (const std::runtime_error& error) {
    co_return Prepared::Failure({LoadErrorCode::InvalidModel, asset.entry, error.what()});
  }
}

} // namespace huxerui::live2d::detail
