#include "native_model.h"

#include <Effect/CubismBreath.hpp>
#include <Effect/CubismPose.hpp>
#include <Id/CubismIdManager.hpp>
#include <Physics/CubismPhysics.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace huxerui::live2d::detail {
namespace {

constexpr double kBlinkMeanInterval = 4.0;
constexpr double kBlinkClosingSeconds = 0.1;
constexpr double kBlinkClosedSeconds = 0.05;
constexpr double kBlinkOpeningSeconds = 0.15;

ColorBlendMode MapColorBlend(int core_color_blend) {
  switch (core_color_blend) {
    case Live2D::Cubism::Core::csmColorBlendType_AddCompatible:
    case Live2D::Cubism::Core::csmColorBlendType_Add:
      return ColorBlendMode::Add;
    case Live2D::Cubism::Core::csmColorBlendType_AddGlow:
      return ColorBlendMode::AddGlow;
    case Live2D::Cubism::Core::csmColorBlendType_Darken:
      return ColorBlendMode::Darken;
    case Live2D::Cubism::Core::csmColorBlendType_MultiplyCompatible:
    case Live2D::Cubism::Core::csmColorBlendType_Multiply:
      return ColorBlendMode::Multiply;
    case Live2D::Cubism::Core::csmColorBlendType_ColorBurn:
      return ColorBlendMode::ColorBurn;
    case Live2D::Cubism::Core::csmColorBlendType_LinearBurn:
      return ColorBlendMode::LinearBurn;
    case Live2D::Cubism::Core::csmColorBlendType_Lighten:
      return ColorBlendMode::Lighten;
    case Live2D::Cubism::Core::csmColorBlendType_Screen:
      return ColorBlendMode::Screen;
    case Live2D::Cubism::Core::csmColorBlendType_ColorDodge:
      return ColorBlendMode::ColorDodge;
    case Live2D::Cubism::Core::csmColorBlendType_Overlay:
      return ColorBlendMode::Overlay;
    case Live2D::Cubism::Core::csmColorBlendType_SoftLight:
      return ColorBlendMode::SoftLight;
    case Live2D::Cubism::Core::csmColorBlendType_HardLight:
      return ColorBlendMode::HardLight;
    case Live2D::Cubism::Core::csmColorBlendType_LinearLight:
      return ColorBlendMode::LinearLight;
    case Live2D::Cubism::Core::csmColorBlendType_Hue:
      return ColorBlendMode::Hue;
    case Live2D::Cubism::Core::csmColorBlendType_Color:
      return ColorBlendMode::Color;
    case Live2D::Cubism::Core::csmColorBlendType_Normal:
    default:
      return ColorBlendMode::Normal;
  }
}

AlphaBlendMode MapAlphaBlend(int core_alpha_blend) {
  switch (core_alpha_blend) {
    case Live2D::Cubism::Core::csmAlphaBlendType_Atop: return AlphaBlendMode::Atop;
    case Live2D::Cubism::Core::csmAlphaBlendType_Out: return AlphaBlendMode::Out;
    case Live2D::Cubism::Core::csmAlphaBlendType_ConjointOver: return AlphaBlendMode::ConjointOver;
    case Live2D::Cubism::Core::csmAlphaBlendType_DisjointOver: return AlphaBlendMode::DisjointOver;
    case Live2D::Cubism::Core::csmAlphaBlendType_Over:
    default:
      return AlphaBlendMode::Over;
  }
}

} // namespace

SeededEyeBlink::SeededEyeBlink(std::uint64_t seed) { Reset(seed); }

void SeededEyeBlink::Reset(std::uint64_t seed) {
  state_ = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
  phase_ = Phase::Interval;
  elapsed_ = 0.0;
  next_blink_ = NextIntervalSeconds();
  value_ = 1.0F;
}

double SeededEyeBlink::NextUnit() {
  std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
  z = z ^ (z >> 31U);
  return static_cast<double>(z >> 11U) * (1.0 / 9007199254740992.0);
}

double SeededEyeBlink::NextIntervalSeconds() {
  return kBlinkMeanInterval * (0.5 + NextUnit());
}

float SeededEyeBlink::Advance(double delta_seconds) {
  if (delta_seconds <= 0.0) return value_;
  elapsed_ += delta_seconds;
  for (int guard = 0; guard < 16; ++guard) {
    switch (phase_) {
      case Phase::Interval:
        value_ = 1.0F;
        if (elapsed_ < next_blink_) return value_;
        elapsed_ -= next_blink_;
        phase_ = Phase::Closing;
        break;
      case Phase::Closing:
        if (elapsed_ < kBlinkClosingSeconds) {
          const double t = elapsed_ / kBlinkClosingSeconds;
          value_ = static_cast<float>(1.0 - t);
          return value_;
        }
        elapsed_ -= kBlinkClosingSeconds;
        phase_ = Phase::Closed;
        break;
      case Phase::Closed:
        value_ = 0.0F;
        if (elapsed_ < kBlinkClosedSeconds) return value_;
        elapsed_ -= kBlinkClosedSeconds;
        phase_ = Phase::Opening;
        break;
      case Phase::Opening:
        if (elapsed_ < kBlinkOpeningSeconds) {
          const double t = elapsed_ / kBlinkOpeningSeconds;
          value_ = static_cast<float>(t);
          return value_;
        }
        elapsed_ -= kBlinkOpeningSeconds;
        phase_ = Phase::Interval;
        next_blink_ = NextIntervalSeconds();
        break;
    }
  }
  return value_;
}

NativeModel::NativeModel(const AssetImpl& asset, ResetOptions initial)
    : asset_(asset), eye_blink_(initial.blink_seed) {
  const auto& entry = asset.files.at(asset.entry);
  setting_ = std::make_unique<cubism::CubismModelSettingJson>(
      reinterpret_cast<const cubism::csmByte*>(entry.data()), static_cast<cubism::csmSizeInt>(entry.size()));
  const auto& moc = asset.files.at(asset.manifest.moc);
  LoadModel(reinterpret_cast<const cubism::csmByte*>(moc.data()), static_cast<cubism::csmSizeInt>(moc.size()), true);
  if (!_model) throw std::runtime_error("Cubism rejected the moc data");
  cubism::csmMap<cubism::csmString, float> layout;
  setting_->GetLayoutMap(layout);
  _modelMatrix->SetupFromLayout(layout);

  initial_part_opacities_.resize(static_cast<std::size_t>(_model->GetPartCount()));
  for (int i = 0; i < _model->GetPartCount(); ++i) initial_part_opacities_[static_cast<std::size_t>(i)] = _model->GetPartOpacity(i);

  LoadAuxiliaryState();
  _model->SaveParameters();
}

NativeModel::~NativeModel() = default;

void NativeModel::LoadAuxiliaryState() {
  if (_physics) {
    cubism::CubismPhysics::Delete(_physics);
    _physics = nullptr;
  }
  if (_pose) {
    cubism::CubismPose::Delete(_pose);
    _pose = nullptr;
  }
  if (_breath) {
    cubism::CubismBreath::Delete(_breath);
    _breath = nullptr;
  }

  const auto slash = asset_.entry.rfind('/');
  const auto base = slash == std::string::npos ? "" : asset_.entry.substr(0, slash);
  auto load = [&](const char* file, auto reader) {
    if (!file || !*file) return;
    auto path = ResolvePath(base, file);
    if (!path.Succeeded()) throw std::runtime_error("Invalid model dependency path");
    const auto& data = asset_.files.at(path.Value());
    reader(reinterpret_cast<const cubism::csmByte*>(data.data()), static_cast<cubism::csmSizeInt>(data.size()));
  };
  load(setting_->GetPhysicsFileName(), [this](auto bytes, auto size) { LoadPhysics(bytes, size); });
  load(setting_->GetPoseFileName(), [this](auto bytes, auto size) { LoadPose(bytes, size); });

  cubism::CubismIdHandle breath_id = nullptr;
  {
    std::lock_guard lock(CubismLifecycleMutex());
    breath_id = cubism::CubismFramework::GetIdManager()->GetId("ParamBreath");
  }
  for (int i = 0; i < _model->GetParameterCount(); ++i) {
    if (_model->GetParameterId(i) == breath_id) {
      _breath = cubism::CubismBreath::Create();
      cubism::csmVector<cubism::CubismBreath::BreathParameterData> parameters;
      parameters.PushBack({_model->GetParameterId(i), 0.5F, 0.5F, 3.2345F, 1.0F});
      _breath->SetParameters(parameters);
      break;
    }
  }
}

void NativeModel::ApplyParameterWrites(
    std::span<const ParameterWrite> writes, ParameterStage stage, bool ignore_invalid) {
  const int count = _model->GetParameterCount();
  for (const auto& write : writes) {
    if (write.stage != stage) continue;
    if (!write.handle.IsValid()) {
      if (ignore_invalid) continue;
      throw std::invalid_argument("Invalid Live2D ParameterHandle");
    }
    const int index = write.handle.index;
    if (index < 0 || index >= count) throw std::invalid_argument("Live2D ParameterHandle out of range");
    const float current = _model->GetParameterValue(index);
    const float updated = write.blend == ParameterBlend::Add
                              ? current + write.value * write.weight
                              : current * (1.0F - write.weight) + write.value * write.weight;
    _model->SetParameterValue(
        index, std::clamp(updated, _model->GetParameterMinimumValue(index), _model->GetParameterMaximumValue(index)));
  }
}

void NativeModel::ApplyPartWrites(std::span<const PartOpacityWrite> writes, bool ignore_invalid) {
  const int count = _model->GetPartCount();
  for (const auto& write : writes) {
    if (!write.handle.IsValid()) {
      if (ignore_invalid) continue;
      throw std::invalid_argument("Invalid Live2D PartHandle");
    }
    const int index = write.handle.index;
    if (index < 0 || index >= count) throw std::invalid_argument("Live2D PartHandle out of range");
    _model->SetPartOpacity(index, std::clamp(write.opacity, 0.0F, 1.0F));
  }
}

void NativeModel::Advance(double delta, const EvaluationOptions& options) {
  const int param_count = _model->GetParameterCount();
  const int part_count = _model->GetPartCount();

  if (delta > 0.0 || !evaluated_) {
    const float elapsed = static_cast<float>(delta);
    _model->LoadParameters();
    const bool motion_updated = _motionManager->UpdateMotion(_model, elapsed);
    _model->SaveParameters();

    if (!motion_updated && options.auto_blink && !asset_.info.eye_blink_parameters.empty()) {
      const float eye_open = eye_blink_.Advance(delta);
      for (const auto handle : asset_.info.eye_blink_parameters) {
        if (handle.IsValid() && handle.index < param_count) {
          _model->SetParameterValue(handle.index, eye_open);
        }
      }
    }
    _expressionManager->UpdateMotion(_model, elapsed);
    if (options.auto_breath && _breath) _breath->UpdateParameters(_model, elapsed);

    post_effects_parameters_.resize(static_cast<std::size_t>(param_count));
    for (int i = 0; i < param_count; ++i) {
      post_effects_parameters_[static_cast<std::size_t>(i)] = _model->GetParameterValue(i);
    }

    ApplyParameterWrites(options.parameters, ParameterStage::BeforePhysics, options.ignore_invalid_handles);

    if (_physics) {
      if (options.stabilize_physics) _physics->Stabilization(_model);
      else if (elapsed > 0.0F) _physics->Evaluate(_model, elapsed);
    }
    if (_pose) _pose->UpdateParameters(_model, elapsed);

    post_physics_parameters_.resize(static_cast<std::size_t>(param_count));
    for (int i = 0; i < param_count; ++i) {
      post_physics_parameters_[static_cast<std::size_t>(i)] = _model->GetParameterValue(i);
    }
    post_pose_parts_.resize(static_cast<std::size_t>(part_count));
    for (int i = 0; i < part_count; ++i) {
      post_pose_parts_[static_cast<std::size_t>(i)] = _model->GetPartOpacity(i);
    }
    evaluated_ = true;

    if (playing_ && _motionManager->IsFinished(motion_handle_)) {
      finished_.push_back({*playing_, MotionEndReason::Completed});
      playing_.reset();
    }
  } else {
    for (int i = 0; i < param_count; ++i) {
      _model->SetParameterValue(i, post_physics_parameters_[static_cast<std::size_t>(i)]);
    }
    for (const auto idx : last_before_physics_indices_) {
      if (idx >= 0 && idx < param_count) {
        _model->SetParameterValue(idx, post_effects_parameters_[static_cast<std::size_t>(idx)]);
      }
    }
    for (const auto& write : options.parameters) {
      if (write.stage == ParameterStage::BeforePhysics && write.handle.IsValid() && write.handle.index < param_count) {
        _model->SetParameterValue(
            write.handle.index, post_effects_parameters_[static_cast<std::size_t>(write.handle.index)]);
      }
    }
    ApplyParameterWrites(options.parameters, ParameterStage::BeforePhysics, options.ignore_invalid_handles);
    if (_physics && options.stabilize_physics) {
      _physics->Stabilization(_model);
      for (int i = 0; i < param_count; ++i) {
        post_physics_parameters_[static_cast<std::size_t>(i)] = _model->GetParameterValue(i);
      }
    }
    for (int i = 0; i < part_count; ++i) {
      _model->SetPartOpacity(i, post_pose_parts_[static_cast<std::size_t>(i)]);
    }
    if (_pose) _pose->UpdateParameters(_model, 0.0F);
  }

  last_before_physics_indices_.clear();
  for (const auto& write : options.parameters) {
    if (write.stage == ParameterStage::BeforePhysics && write.handle.IsValid() && write.handle.index < param_count) {
      last_before_physics_indices_.push_back(write.handle.index);
    }
  }

  ApplyParameterWrites(options.parameters, ParameterStage::AfterPhysics, options.ignore_invalid_handles);
  ApplyPartWrites(options.parts, options.ignore_invalid_handles);
  _model->Update();
}

PlaybackError NativeModel::Play(PlaybackId id, std::string_view group, int index, MotionOptions options) {
  const auto found = std::find_if(asset_.manifest.motions.begin(), asset_.manifest.motions.end(),
      [&](const MotionFile& file) { return file.group == group && file.index == index; });
  if (found == asset_.manifest.motions.end()) return {PlaybackErrorCode::UnknownMotion, "Unknown model motion"};
  if (!options.force && !_motionManager->ReserveMotion(options.priority)) {
    return {PlaybackErrorCode::PriorityRejected, "Motion priority was rejected"};
  }
  const auto& bytes = asset_.files.at(found->path);
  cubism::CubismMotion* motion = nullptr;
  {
    std::lock_guard lock(CubismLifecycleMutex());
    motion = static_cast<cubism::CubismMotion*>(LoadMotion(
        reinterpret_cast<const cubism::csmByte*>(bytes.data()), static_cast<cubism::csmSizeInt>(bytes.size()),
        found->path.c_str(), nullptr, nullptr, setting_.get(), found->group.c_str(), index, true));
  }
  if (!motion) {
    _motionManager->SetReservePriority(0);
    return {PlaybackErrorCode::BackendFailed, "Cubism rejected the motion data"};
  }
  motion->SetLoop(options.loop);
  if (options.start_time_seconds > 0.0F) {
    motion->SetOffsetTime(options.start_time_seconds);
    motion->SetFadeInTime(0.0F);
  }
  cubism::csmVector<cubism::CubismIdHandle> blink_ids;
  cubism::csmVector<cubism::CubismIdHandle> lip_ids;
  for (int i = 0; i < setting_->GetEyeBlinkParameterCount(); ++i) blink_ids.PushBack(setting_->GetEyeBlinkParameterId(i));
  for (int i = 0; i < setting_->GetLipSyncParameterCount(); ++i) lip_ids.PushBack(setting_->GetLipSyncParameterId(i));
  motion->SetEffectIds(blink_ids, lip_ids);
  if (playing_) finished_.push_back({*playing_, MotionEndReason::Interrupted});
  motion_handle_ = _motionManager->StartMotionPriority(motion, true, options.priority);
  playing_ = id;
  evaluated_ = false;
  return {};
}

PlaybackError NativeModel::Stop() {
  _motionManager->StopAllMotions();
  if (playing_) finished_.push_back({*playing_, MotionEndReason::Stopped});
  playing_.reset();
  return {};
}

PlaybackError NativeModel::Expression(std::string_view name) {
  const auto found = asset_.manifest.expressions.find(std::string(name));
  if (found == asset_.manifest.expressions.end()) return {PlaybackErrorCode::UnknownExpression, "Unknown expression"};
  const auto& bytes = asset_.files.at(found->second);
  cubism::ACubismMotion* expression = nullptr;
  {
    std::lock_guard lock(CubismLifecycleMutex());
    expression = LoadExpression(
        reinterpret_cast<const cubism::csmByte*>(bytes.data()), static_cast<cubism::csmSizeInt>(bytes.size()),
        found->first.c_str());
  }
  if (!expression) return {PlaybackErrorCode::BackendFailed, "Cubism rejected the expression data"};
  _expressionManager->StartMotion(expression, true);
  evaluated_ = false;
  return {};
}

PlaybackError NativeModel::Clear() {
  _expressionManager->StopAllMotions();
  evaluated_ = false;
  return {};
}

std::vector<MotionFinished> NativeModel::TakeFinished() {
  auto events = std::move(finished_);
  finished_.clear();
  return events;
}

void NativeModel::Reset(ResetOptions options) {
  _motionManager->StopAllMotions();
  _motionManager->SetReservePriority(0);
  _expressionManager->StopAllMotions();
  playing_.reset();
  motion_handle_ = nullptr;
  finished_.clear();

  for (int i = 0; i < _model->GetParameterCount(); ++i) {
    _model->SetParameterValue(i, _model->GetParameterDefaultValue(i));
  }
  for (int i = 0; i < _model->GetPartCount(); ++i) {
    _model->SetPartOpacity(i, initial_part_opacities_[static_cast<std::size_t>(i)]);
  }
  _model->SaveParameters();

  eye_blink_.Reset(options.blink_seed);
  LoadAuxiliaryState();

  post_effects_parameters_.clear();
  post_physics_parameters_.clear();
  post_pose_parts_.clear();
  last_before_physics_indices_.clear();
  evaluated_ = false;
  _model->Update();
}

bool NativeModel::Animating() const {
  return !_motionManager->IsFinished() || !_expressionManager->IsFinished();
}

float NativeModel::ParameterValue(ParameterHandle handle) const {
  if (!handle.IsValid() || handle.index >= _model->GetParameterCount()) {
    throw std::invalid_argument("Live2D ParameterHandle out of range");
  }
  return _model->GetParameterValue(handle.index);
}

float NativeModel::PartOpacity(PartHandle handle) const {
  if (!handle.IsValid() || handle.index >= _model->GetPartCount()) {
    throw std::invalid_argument("Live2D PartHandle out of range");
  }
  return _model->GetPartOpacity(handle.index);
}

cubism::CubismMatrix44 NativeModel::Projection(Size viewport_pixels, const Camera2D& camera) const {
  const float cw = _model->GetCanvasWidth();
  const float ch = _model->GetCanvasHeight();
  const float canvas_aspect = cw / ch;
  const float target_aspect = viewport_pixels.width / viewport_pixels.height;

  float sx = 1.0F / canvas_aspect;
  float sy = 1.0F;
  switch (camera.fit) {
    case ImageFit::Fill:
      sx = 1.0F / canvas_aspect;
      sy = 1.0F;
      break;
    case ImageFit::Contain:
      if (target_aspect >= canvas_aspect) {
        sx = 1.0F / target_aspect;
        sy = 1.0F;
      } else {
        sx = 1.0F / canvas_aspect;
        sy = target_aspect / canvas_aspect;
      }
      break;
    case ImageFit::Cover:
      if (target_aspect >= canvas_aspect) {
        sx = 1.0F / canvas_aspect;
        sy = target_aspect / canvas_aspect;
      } else {
        sx = 1.0F / target_aspect;
        sy = 1.0F;
      }
      break;
    case ImageFit::None:
      sx = _model->GetCanvasHeightPixel() / viewport_pixels.width;
      sy = _model->GetCanvasHeightPixel() / viewport_pixels.height;
      break;
    case ImageFit::ScaleDown: {
      const float contain_sy = target_aspect >= canvas_aspect ? 1.0F : target_aspect / canvas_aspect;
      const float none_sy = _model->GetCanvasHeightPixel() / viewport_pixels.height;
      if (none_sy < contain_sy) {
        sx = _model->GetCanvasHeightPixel() / viewport_pixels.width;
        sy = none_sy;
      } else if (target_aspect >= canvas_aspect) {
        sx = 1.0F / target_aspect;
        sy = 1.0F;
      } else {
        sx = 1.0F / canvas_aspect;
        sy = target_aspect / canvas_aspect;
      }
      break;
    }
  }

  cubism::CubismMatrix44 projection;
  projection.Scale(sx * camera.zoom, sy * camera.zoom);
  projection.Translate(camera.offset.x, camera.offset.y);
  projection.MultiplyByMatrix(_modelMatrix);
  return projection;
}

std::string NativeModel::Hit(Point normalized, Size viewport_pixels, const Camera2D& camera) const {
  auto projection = Projection(viewport_pixels, camera);
  const float ndc_x = normalized.x * 2.0F - 1.0F;
  const float ndc_y = 1.0F - normalized.y * 2.0F;
  const float local_x = projection.InvertTransformX(ndc_x);
  const float local_y = projection.InvertTransformY(ndc_y);
  for (int i = 0; i < setting_->GetHitAreasCount(); ++i) {
    const int index = _model->GetDrawableIndex(setting_->GetHitAreaId(i));
    if (index < 0 || _model->GetDrawableVertexCount(index) == 0) continue;
    const auto* vertices = _model->GetDrawableVertices(index);
    float left = vertices[0], right = left, top = vertices[1], bottom = top;
    for (int j = 1; j < _model->GetDrawableVertexCount(index); ++j) {
      left = std::min(left, vertices[j * 2]);
      right = std::max(right, vertices[j * 2]);
      top = std::min(top, vertices[j * 2 + 1]);
      bottom = std::max(bottom, vertices[j * 2 + 1]);
    }
    if (local_x >= left && local_x <= right && local_y >= top && local_y <= bottom) {
      return setting_->GetHitAreaName(i);
    }
  }
  return {};
}

RenderFrameView NativeModel::InspectRenderFrame(
    int pixel_width, int pixel_height, const Camera2D& camera) const {
  RenderFrameView frame;
  auto projection = Projection({static_cast<float>(pixel_width), static_cast<float>(pixel_height)}, camera);
  std::memcpy(frame.mvp_matrix.data(), projection.GetArray(), sizeof(float) * 16);

  const int count = _model->GetDrawableCount();
  if (count <= 0) return frame;

  const auto* render_orders = _model->GetRenderOrders();
  const auto* mask_counts = _model->GetDrawableMaskCounts();
  const auto** masks = _model->GetDrawableMasks();

  std::vector<int> sorted(static_cast<std::size_t>(count));
  std::iota(sorted.begin(), sorted.end(), 0);
  std::stable_sort(sorted.begin(), sorted.end(), [&](int a, int b) {
    return render_orders[a] < render_orders[b];
  });

  frame.drawables.reserve(static_cast<std::size_t>(count));
  for (const int idx : sorted) {
    DrawableView view;
    view.drawable_index = idx;
    view.texture_index = _model->GetDrawableTextureIndex(idx);
    view.render_order = render_orders[idx];
    view.opacity = _model->GetDrawableOpacity(idx);
    view.visible = _model->GetDrawableDynamicFlagIsVisible(idx);
    view.double_sided = _model->GetDrawableCulling(idx) == 0;
    view.inverted_mask = _model->GetDrawableInvertedMask(idx);

    const auto blend = _model->GetDrawableBlendModeType(idx);
    view.color_blend = MapColorBlend(blend.GetColorBlendType());
    view.alpha_blend = MapAlphaBlend(blend.GetAlphaBlendType());

    const auto mul = _model->GetDrawableMultiplyColor(idx);
    const auto scr = _model->GetDrawableScreenColor(idx);
    view.multiply_color = {mul.X, mul.Y, mul.Z, mul.W};
    view.screen_color = {scr.X, scr.Y, scr.Z, scr.W};

    const int vcount = _model->GetDrawableVertexCount(idx);
    const auto* pos = _model->GetDrawableVertices(idx);
    const auto* uvs = reinterpret_cast<const float*>(_model->GetDrawableVertexUvs(idx));
    if (pos && vcount > 0) view.positions = {pos, static_cast<std::size_t>(vcount) * 2};
    if (uvs && vcount > 0) view.uvs = {uvs, static_cast<std::size_t>(vcount) * 2};

    const int icount = _model->GetDrawableVertexIndexCount(idx);
    const auto* indices = _model->GetDrawableVertexIndices(idx);
    if (indices && icount > 0) view.indices = {indices, static_cast<std::size_t>(icount)};

    const int mcount = mask_counts ? mask_counts[idx] : 0;
    if (masks && masks[idx] && mcount > 0) view.masks = {masks[idx], static_cast<std::size_t>(mcount)};

    frame.drawables.push_back(view);
  }
  return frame;
}

namespace {

class NativePlayer final : public Player {
public:
  NativePlayer(std::shared_ptr<const AssetImpl> asset, SessionOptions options)
      : asset_(std::move(asset)), mode_(options.mode) {
    model_ = std::make_unique<NativeModel>(*asset_, options.initial_reset);
  }

  void PrepareSync() {
    if (mode_ == SessionMode::SimulationOnly) return;
    surface_ = CreatePlatformSurface(*asset_, *model_, mode_);
  }

  Task<void> PrepareAsync() {
    if (mode_ == SessionMode::SimulationOnly) co_return;
#if defined(__ANDROID__) && defined(LIVE2D_BUILD_GPU_BACKENDS)
    co_await PrepareGlContextAsync(asset_->runtime);
#endif
    surface_ = CreatePlatformSurface(*asset_, *model_, mode_);
    co_return;
  }

  ~NativePlayer() override {
    surface_.reset();
    model_.reset();
  }

  SessionMode Mode() const noexcept override { return mode_; }
  std::shared_ptr<ExternalTexture> Texture() const noexcept override {
    return surface_ ? surface_->Texture() : nullptr;
  }

  PlaybackError Step(double delta, const EvaluationOptions& options) override {
    model_->Advance(delta, options);
    return {};
  }

  PlaybackError Render(int pixel_width, int pixel_height, double delta, const FrameOptions& options) override {
    if (mode_ != SessionMode::ExternalTexture || !surface_) {
      return {PlaybackErrorCode::UnsupportedBackend, "Session was not created in ExternalTexture mode"};
    }
    model_->Advance(delta, options.evaluation);
    return surface_->Draw(*model_, pixel_width, pixel_height, options.camera, options.clear_color, true);
  }

  PlaybackError RenderPixelsInto(
      int pixel_width, int pixel_height, double delta, const FrameOptions& options,
      std::span<std::byte> destination, std::size_t bytes_per_row) override {
    if (mode_ == SessionMode::SimulationOnly || !surface_) {
      return {PlaybackErrorCode::UnsupportedBackend, "GPU rendering is unavailable in SimulationOnly mode"};
    }
    model_->Advance(delta, options.evaluation);
    auto err = surface_->Draw(*model_, pixel_width, pixel_height, options.camera, options.clear_color, false);
    if (err.code != PlaybackErrorCode::None) return err;
    int width = 0, height = 0;
    return surface_->ReadPixelsInto(destination, bytes_per_row, width, height);
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (mode_ == SessionMode::SimulationOnly || !surface_) {
      return {PlaybackErrorCode::UnsupportedBackend, "GPU pixel readback is unavailable in SimulationOnly mode"};
    }
    return surface_->ReadPixelsInto(destination, bytes_per_row, out_width, out_height);
  }

  PlaybackError PlayMotion(PlaybackId id, std::string_view group, int index, MotionOptions options) override {
    return model_->Play(id, group, index, options);
  }
  PlaybackError StopMotion() override { return model_->Stop(); }
  PlaybackError SetExpression(std::string_view name) override { return model_->Expression(name); }
  PlaybackError ClearExpression() override { return model_->Clear(); }
  std::vector<MotionFinished> TakeFinished() override { return model_->TakeFinished(); }
  PlaybackError Reset(ResetOptions options) override {
    model_->Reset(options);
    return {};
  }
  bool IsAnimating() const override { return model_->Animating(); }
  Result<float, PlaybackError> GetParameterValue(ParameterHandle handle) const override {
    return Result<float, PlaybackError>::Success(model_->ParameterValue(handle));
  }
  Result<float, PlaybackError> GetPartOpacity(PartHandle handle) const override {
    return Result<float, PlaybackError>::Success(model_->PartOpacity(handle));
  }
  std::string HitTest(Point normalized, Size viewport_pixels, const Camera2D& camera) const override {
    return model_->Hit(normalized, viewport_pixels, camera);
  }
  Result<RenderFrameView, PlaybackError> InspectRenderFrame(
      int pixel_width, int pixel_height, const Camera2D& camera) const override {
    return Result<RenderFrameView, PlaybackError>::Success(
        model_->InspectRenderFrame(pixel_width, pixel_height, camera));
  }

private:
  std::shared_ptr<const AssetImpl> asset_;
  SessionMode mode_;
  std::unique_ptr<NativeModel> model_;
  std::unique_ptr<PlatformSurface> surface_;
};

} // namespace

#if !defined(LIVE2D_BUILD_GPU_BACKENDS)
std::unique_ptr<PlatformSurface> CreatePlatformSurface(const AssetImpl&, NativeModel&, SessionMode) {
  throw std::runtime_error("Live2D was built with LIVE2D_BUILD_GPU_BACKENDS=OFF; only SimulationOnly mode is available");
}
#endif

Result<std::shared_ptr<Player>, PlaybackError> CreatePlayerSync(
    std::shared_ptr<const AssetImpl> asset, SessionOptions options) {
  using Created = Result<std::shared_ptr<Player>, PlaybackError>;
  try {
    auto player = std::make_shared<NativePlayer>(std::move(asset), options);
    player->PrepareSync();
    return Created::Success(std::move(player));
  } catch (const std::runtime_error& error) {
    const auto code = options.mode != SessionMode::SimulationOnly
#if !defined(LIVE2D_BUILD_GPU_BACKENDS)
                          ? PlaybackErrorCode::UnsupportedBackend
#else
                          ? PlaybackErrorCode::BackendFailed
#endif
                          : PlaybackErrorCode::BackendFailed;
    return Created::Failure({code, error.what()});
  }
}

Task<Result<std::shared_ptr<Player>, PlaybackError>> CreatePlayerAsync(
    std::shared_ptr<const AssetImpl> asset, SessionOptions options) {
  using Created = Result<std::shared_ptr<Player>, PlaybackError>;
  try {
    auto player = std::make_shared<NativePlayer>(std::move(asset), options);
    co_await player->PrepareAsync();
    co_return Created::Success(std::move(player));
  } catch (const std::runtime_error& error) {
    const auto code = options.mode != SessionMode::SimulationOnly
#if !defined(LIVE2D_BUILD_GPU_BACKENDS)
                          ? PlaybackErrorCode::UnsupportedBackend
#else
                          ? PlaybackErrorCode::BackendFailed
#endif
                          : PlaybackErrorCode::BackendFailed;
    co_return Created::Failure({code, error.what()});
  }
}

} // namespace huxerui::live2d::detail
