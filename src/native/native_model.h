#pragma once

#include "model_internal.h"

#include <huxerui/task.h>
#include <CubismModelSettingJson.hpp>
#include <Model/CubismUserModel.hpp>
#include <Motion/CubismMotion.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace huxerui::live2d::detail {

namespace cubism = Live2D::Cubism::Framework;

std::recursive_mutex& CubismLifecycleMutex();
std::shared_ptr<void> AcquireCubism();
std::shared_ptr<void>& CubismGraphicsContext(const std::shared_ptr<void>& runtime);

struct SeededEyeBlink {
  enum class Phase { Interval, Closing, Closed, Opening };

  explicit SeededEyeBlink(std::uint64_t seed = 0x517CC1B727220A95ULL);

  void Reset(std::uint64_t seed);
  float Advance(double delta_seconds);

private:
  double NextUnit();
  double NextIntervalSeconds();

  std::uint64_t state_ = 0;
  Phase phase_ = Phase::Interval;
  double elapsed_ = 0.0;
  double next_blink_ = 2.0;
  float value_ = 1.0F;
};

class NativeModel : public cubism::CubismUserModel {
public:
  explicit NativeModel(const AssetImpl& asset, ResetOptions initial = {});
  ~NativeModel() override;

  void Advance(double delta, const EvaluationOptions& options);
  PlaybackError Play(PlaybackId id, std::string_view group, int index, MotionOptions options);
  PlaybackError Stop();
  PlaybackError Expression(std::string_view name);
  PlaybackError Clear();
  std::vector<MotionFinished> TakeFinished();
  void Reset(ResetOptions options);
  bool Animating() const;
  float ParameterValue(ParameterHandle handle) const;
  float PartOpacity(PartHandle handle) const;
  cubism::CubismMatrix44 Projection(Size viewport_pixels, const Camera2D& camera) const;
  std::string Hit(Point normalized, Size viewport_pixels, const Camera2D& camera) const;
  RenderFrameView InspectRenderFrame(int pixel_width, int pixel_height, const Camera2D& camera) const;

private:
  void LoadAuxiliaryState();
  void ApplyParameterWrites(std::span<const ParameterWrite> writes, ParameterStage stage, bool ignore_invalid);
  void ApplyPartWrites(std::span<const PartOpacityWrite> writes, bool ignore_invalid);

  const AssetImpl& asset_;
  std::unique_ptr<cubism::CubismModelSettingJson> setting_;
  std::optional<PlaybackId> playing_;
  cubism::CubismMotionQueueEntryHandle motion_handle_{};
  std::vector<MotionFinished> finished_;
  SeededEyeBlink eye_blink_;
  std::vector<float> initial_part_opacities_;
  std::vector<float> post_effects_parameters_;
  std::vector<float> post_physics_parameters_;
  std::vector<float> post_pose_parts_;
  std::vector<std::int32_t> last_before_physics_indices_;
  bool evaluated_ = false;
};

class PlatformSurface {
public:
  virtual ~PlatformSurface() = default;

  virtual std::shared_ptr<ExternalTexture> Texture() const noexcept = 0;
  virtual PlaybackError Draw(
      NativeModel& model, int pixel_width, int pixel_height, const Camera2D& camera,
      Color clear_color, bool publish_texture) = 0;
  virtual PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const = 0;
};

struct WorkerRuntimeLease {
  std::shared_ptr<void> runtime;
  ~WorkerRuntimeLease() {
    // Serialize the last worker release with acquisition of the next Cubism runtime.
    std::lock_guard lock(CubismLifecycleMutex());
    runtime.reset();
  }
};

Task<void> PreparePlatformSurfaceAsync(std::shared_ptr<void> runtime);

std::unique_ptr<PlatformSurface> CreatePlatformSurface(
    const AssetImpl& asset, NativeModel& model, SessionMode mode);

} // namespace huxerui::live2d::detail
