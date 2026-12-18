#pragma once

/// @file
/// @brief Model loading, CPU/GPU offscreen sessions, parameter/part controls, and declarative Live2D views for HuxerUI.
/// Examples also include <huxerui/huxerui.h> and use the huxerui and huxerui::live2d namespaces.

#include <huxerui/bitmap.h>
#include <huxerui/color.h>
#include <huxerui/data.h>
#include <huxerui/event.h>
#include <huxerui/external_texture.h>
#include <huxerui/file.h>
#include <huxerui/geometry.h>
#include <huxerui/resource.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>
#include <huxerui/view.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// @brief Live2D model assets, unified simulation/rendering sessions, options, and view events.
namespace huxerui::live2d {

namespace detail {
struct PackageSourceImpl;
struct AssetImpl;
struct SessionImpl;
struct Access;
} // namespace detail

// ============================================================================
// Loading & Model Assets
// ============================================================================

/// @brief Categories of operational failure while loading a model package.
/// Cancellation follows the owning task scope and is not a load-error category.
enum class LoadErrorCode {
  /// Opening or reading a required resource failed; LoadError::cause may contain the original I/O error.
  Io,
  /// A package path is invalid or escapes the package root.
  InvalidPath,
  /// Model data or a required dependency failed parsing or validation, including PNG validation in the Native backend.
  InvalidModel,
  /// A checked file-count, byte, or model-geometry limit was exceeded.
  ResourceLimit,
  /// The selected SDK cannot support the model's format or required capabilities.
  UnsupportedModel,
  /// Required platform or runtime capabilities are unavailable for loading (e.g., sync loading on Web or stub build).
  UnsupportedBackend
};

/// @brief A model-loading failure with package context and an optional underlying storage error.
/// Inspect code for programmatic decisions; message is intended for humans, not stable parsing.
struct LoadError {
  /// Failure category; defaults to InvalidModel and has no success value.
  LoadErrorCode code = LoadErrorCode::InvalidModel;
  /// Related package-relative path, or an empty string when no path applies.
  std::string path;
  /// Human-readable English diagnostic describing the failure.
  std::string message;
  /// Original opening or reading error when returned by the resource source or stream.
  std::optional<IoError> cause;
};

/// @brief Positive resource bounds enforced during LoadModel() and LoadModelAsync().
/// Bounds check individual package loading limits rather than total application memory or GPU usage.
struct LoadLimits {
  /// Maximum encoded bytes read for a single dependency including the manifest; defaults to 64 MiB.
  std::size_t file_bytes = 64 * 1024 * 1024;
  /// Maximum total encoded package bytes and separate Native decoded-image budget; defaults to 256 MiB.
  std::size_t total_bytes = 256 * 1024 * 1024;
  /// Maximum number of distinct files read including the manifest; defaults to 1,024.
  std::size_t files = 1024;
  /// Maximum width or height in pixels for a decoded model texture; defaults to 8,192.
  int texture_dimension = 8192;
};

/// @brief Synchronous resource reader invoked for the manifest and each declared dependency.
/// Receives a normalized package-relative forward-slash path and returns owned file bytes or IoError.
using ReadResource = std::function<IoResult<Bytes>(std::string_view relative_path)>;

/// @brief Asynchronous stream opener invoked for the manifest and each declared dependency.
/// Receives a normalized package-relative forward-slash path and returns an independent stream positioned at byte zero.
using OpenResourceAsync = std::function<Task<IoResult<AsyncInputStream>>(std::string relative_path)>;

/// @brief Owning map from normalized package-relative forward-slash paths to encoded file bytes.
using MemoryPackage = std::map<std::string, Bytes>;

/// @brief Value-safe descriptor identifying where a Cubism model3 package is loaded from.
/// Every factory creates a self-contained source with no dangling non-owning views, safe for sync or async loading.
/// @code{.cpp}
/// auto result = LoadModel(PackageSource::FromFile(File("/path/to/Avatar.model3.json")));
/// @endcode
/// @see LoadModel, LoadModelAsync
class PackageSource {
public:
  PackageSource(const PackageSource&) = default;
  PackageSource(PackageSource&&) noexcept = default;
  PackageSource& operator=(const PackageSource&) = default;
  PackageSource& operator=(PackageSource&&) noexcept = default;
  ~PackageSource() = default;

  /// @brief Creates a source backed by a local filesystem .model3.json manifest.
  /// Its parent directory becomes the package root for all relative dependencies.
  /// Usable with LoadModel() on Native platforms and LoadModelAsync() on all platforms (on Web, File addresses VFS).
  /// @param entry_file Path to the .model3.json manifest file.
  /// @return A PackageSource bound to entry_file.
  static PackageSource FromFile(File entry_file);

  /// @brief Creates a source backed by an owned in-memory file table.
  /// Only the manifest and declared dependencies are retained in the resulting ModelAsset.
  /// Usable with LoadModel() on Native platforms and LoadModelAsync() on all platforms, including Web.
  /// @param entry_path Normalized package-relative path to the manifest within files.
  /// @param files Map of package-relative forward-slash paths to encoded bytes.
  /// @return A PackageSource owning files.
  static PackageSource FromMemory(std::string entry_path, MemoryPackage files);

  /// @brief Creates a source backed by a synchronous reader callback (e.g., ResourceCatalog or archive adapter).
  /// Reads only the manifest and declared dependencies lazily without copying unrelated catalog entries.
  /// Usable with LoadModel() on Native platforms and LoadModelAsync() on all platforms, including Web.
  /// @param entry_path Package-relative path to the manifest.
  /// @param read_resource Nonempty synchronous callback returning bytes or IoError for each requested path.
  /// @return A PackageSource backed by read_resource.
  /// @throws std::invalid_argument If read_resource is empty.
  static PackageSource FromReader(std::string entry_path, ReadResource read_resource);

  /// @brief Creates a source backed by a generated HuxerUI RawResource entry and async opener.
  /// The entry key must start with "raw/" and name a file; the opener receives raw-root-relative paths.
  /// Usable with LoadModelAsync() across all platforms; rejected by synchronous LoadModel() with UnsupportedBackend.
  /// @param entry_resource Generated raw resource identifier for the manifest.
  /// @param open_resource Nonempty asynchronous opener resolving paths in entry_resource's domain.
  /// @return A PackageSource bound to the raw resource domain.
  /// @throws std::invalid_argument If open_resource is empty.
  static PackageSource FromRawResource(RawResource entry_resource, OpenResourceAsync open_resource);

  /// @brief Creates a source backed by a generic asynchronous stream opener without requiring a RawResource prefix.
  /// Usable with LoadModelAsync() across all platforms; rejected by synchronous LoadModel() with UnsupportedBackend.
  /// @param entry_path Package-relative path to the manifest.
  /// @param open_resource Nonempty asynchronous stream opener.
  /// @return A PackageSource backed by open_resource.
  /// @throws std::invalid_argument If open_resource is empty.
  static PackageSource FromAsyncReader(std::string entry_path, OpenResourceAsync open_resource);

private:
  explicit PackageSource(std::shared_ptr<const detail::PackageSourceImpl> impl);

  std::shared_ptr<const detail::PackageSourceImpl> impl_;
  friend struct detail::Access;
};

/// @brief Compact O(1) handle identifying one model parameter within the ModelAsset that issued it.
/// Resolve handles once via ModelAsset::FindParameter() and reuse them in per-frame ParameterWrite spans.
struct ParameterHandle {
  /// Zero-based internal parameter index, or -1 for an invalid handle.
  std::int32_t index = -1;

  /// @brief Tests whether this handle refers to a valid parameter index.
  /// @return True when index >= 0; false for a default-constructed or unresolved handle.
  constexpr bool IsValid() const noexcept { return index >= 0; }

  bool operator==(const ParameterHandle&) const = default;
};

/// @brief Compact O(1) handle identifying one model part within the ModelAsset that issued it.
/// Resolve handles once via ModelAsset::FindPart() for outfit, accessory, or background visibility overrides.
struct PartHandle {
  /// Zero-based internal part index, or -1 for an invalid handle.
  std::int32_t index = -1;

  /// @brief Tests whether this handle refers to a valid part index.
  /// @return True when index >= 0; false for a default-constructed or unresolved handle.
  constexpr bool IsValid() const noexcept { return index >= 0; }

  bool operator==(const PartHandle&) const = default;
};

/// @brief Declared metadata, bounds, and handle for one model parameter.
struct ParameterInfo {
  /// Pre-resolved handle for zero-allocation per-frame writes and reads.
  ParameterHandle handle;
  /// Exact, case-sensitive model parameter ID, such as ParamAngleX or ParamMouthOpenY.
  std::string id;
  /// Inclusive lower bound declared by the model.
  float minimum = 0.0F;
  /// Inclusive upper bound declared by the model.
  float maximum = 0.0F;
  /// Default value declared by the model.
  float default_value = 0.0F;
};

/// @brief Declared metadata and handle for one model part.
struct PartInfo {
  /// Pre-resolved handle for part opacity overrides and queries.
  PartHandle handle;
  /// Exact, case-sensitive model part ID.
  std::string id;
  /// Initial opacity declared by the model in [0, 1].
  float default_opacity = 1.0F;
};

/// @brief Timing metadata discovered for one motion file in a MotionGroup.
struct MotionInfo {
  /// Zero-based index within the owning MotionGroup.
  int index = 0;
  /// Declared Meta.Duration in seconds, or zero if unspecified by the motion file.
  float duration_seconds = 0.0F;
  /// Effective fade-in duration in seconds (manifest override takes precedence over motion default).
  float fade_in_seconds = 0.0F;
  /// Effective fade-out duration in seconds (manifest override takes precedence over motion default).
  float fade_out_seconds = 0.0F;
};

/// @brief A named motion group exposed by a loaded model.
struct MotionGroup {
  /// Exact group name from the manifest, such as Idle or TapBody.
  std::string name;
  /// Motions in this group ordered by zero-based index.
  std::vector<MotionInfo> motions;
};

/// @brief Read-only capability metadata discovered while preparing a loaded ModelAsset.
struct ModelInfo {
  /// Positive model-declared canvas dimensions in pixels, also used as the texture's intrinsic logical size.
  Size canvas;
  /// Available motion groups and per-motion timing metadata.
  std::vector<MotionGroup> motion_groups;
  /// Exact expression names accepted by ModelSession::SetExpression(); may be empty.
  std::vector<std::string> expressions;
  /// Parameter metadata, bounds, and handles exposed by the model.
  std::vector<ParameterInfo> parameters;
  /// Part metadata and handles exposed by the model.
  std::vector<PartInfo> parts;
  /// Model-defined hit area names reported by HitTest() and ModelEvents::HitAreaTapped.
  std::vector<std::string> hit_areas;
  /// Parameter handles declared in the manifest's EyeBlink group; may be empty.
  std::vector<ParameterHandle> eye_blink_parameters;
  /// Parameter handles declared in the manifest's LipSync group; may be empty.
  std::vector<ParameterHandle> lip_sync_parameters;
};

/// @brief Immutable shared handle to a validated, decoded Live2D model package.
/// Holds dependency bytes, decoded PNG images (Native), capability metadata, pre-resolved handle lookup tables,
/// and a Cubism runtime lease. Holds no per-instance playback state and may be safely shared across threads and sessions.
/// @see LoadModel, LoadModelAsync, ModelSession
class ModelAsset {
public:
  ModelAsset() = default;
  ModelAsset(const ModelAsset&) = default;
  ModelAsset(ModelAsset&&) noexcept = default;
  ModelAsset& operator=(const ModelAsset&) = default;
  ModelAsset& operator=(ModelAsset&&) noexcept = default;
  ~ModelAsset() = default;

  /// @brief Tests whether this handle contains a successfully loaded asset.
  /// @return True when Info(), FindParameter(), FindPart(), and ModelSession can use this asset.
  bool HasValue() const noexcept;

  /// @brief Accesses the loaded model's immutable capability metadata.
  /// @return A reference valid while at least one handle or session retains this asset.
  /// @throws std::logic_error If HasValue() is false.
  const ModelInfo& Info() const;

  /// @brief Performs zero-allocation O(1) lookup for a parameter handle by exact case-sensitive parameter ID.
  /// @param id Exact parameter ID such as "ParamAngleX".
  /// @return The parameter handle if declared by this model, or std::nullopt if absent or empty asset.
  std::optional<ParameterHandle> FindParameter(std::string_view id) const noexcept;

  /// @brief Performs zero-allocation O(1) lookup for a part handle by exact case-sensitive part ID.
  /// @param id Exact part ID.
  /// @return The part handle if declared by this model, or std::nullopt if absent or empty asset.
  std::optional<PartHandle> FindPart(std::string_view id) const noexcept;

  bool operator==(const ModelAsset&) const = default;

private:
  std::shared_ptr<const detail::AssetImpl> impl_;
  friend struct detail::Access;
};

/// @brief Synchronously loads, validates, and decodes a Cubism model3 package on the calling thread.
/// Does not require a live HuxerUI Runtime or TaskScope; suitable for headless export threads, CLI tools, and CTest.
/// Operational failures (such as invalid paths, traversal, missing files, exceeded limits, or invalid models) are
/// returned as LoadError rather than thrown. Returns LoadErrorCode::UnsupportedBackend on Web, in stub builds, or for
/// async-only sources (FromRawResource / FromAsyncReader).
/// @param source Package descriptor created through PackageSource factories.
/// @param limits Positive byte, file-count, and texture-dimension bounds; defaults to LoadLimits{}.
/// @return An immutable ModelAsset on success, or LoadError with path and I/O context.
/// @throws std::invalid_argument If any limit bound is non-positive or source is moved-from.
/// @code{.cpp}
/// auto loaded = LoadModel(PackageSource::FromReader("Avatar.model3.json", catalog_reader));
/// if (loaded.Succeeded()) {
///   auto yaw = loaded->FindParameter("ParamAngleX");
/// }
/// @endcode
/// @see PackageSource, LoadModelAsync, LoadLimits
Result<ModelAsset, LoadError> LoadModel(const PackageSource& source, LoadLimits limits = {});

/// @brief Asynchronously loads, validates, and decodes a Cubism model3 package across all platforms including Web.
/// Launch from a HuxerUI TaskScope rather than performing I/O during composition. Cancellation follows the owning task
/// scope and suppresses result delivery. Operational failures (invalid paths, traversal, I/O, limits, invalid models)
/// are returned as LoadError rather than thrown.
/// @param source Package descriptor created through PackageSource factories.
/// @param limits Positive byte, file-count, and texture-dimension bounds; defaults to LoadLimits{}.
/// @return A Task yielding an immutable ModelAsset on success, or LoadError.
/// @throws std::invalid_argument If any limit bound is non-positive or source is moved-from.
/// @see PackageSource, LoadModel, LoadLimits
Task<Result<ModelAsset, LoadError>> LoadModelAsync(PackageSource source, LoadLimits limits = {});

// ============================================================================
// Simulation & Offscreen Sessions
// ============================================================================

/// @brief Success and operational error categories for session creation, commands, stepping, and rendering.
enum class PlaybackErrorCode {
  /// Operation succeeded; never used as a Result failure or PlaybackFailed payload.
  None,
  /// The session is empty or has been closed via ModelSession::Close().
  Closed,
  /// The session has not completed asynchronous preparation or has no rendered frame yet.
  NotReady,
  /// The requested motion group or zero-based index does not exist.
  UnknownMotion,
  /// The requested expression name does not exist.
  UnknownExpression,
  /// Cubism rejected a motion request because of the active or reserved priority.
  PriorityRejected,
  /// Required graphics, simulation, or platform capabilities are unavailable in the selected mode or backend.
  UnsupportedBackend,
  /// Model execution, graphics preparation, rendering, readback, or frame publication failed.
  BackendFailed
};

/// @brief Status returned by session operations that carry no payload.
/// A code equal to PlaybackErrorCode::None indicates success.
/// @see ModelSession, ModelEvents::PlaybackFailed
struct PlaybackError {
  /// Operation status; defaults to success.
  PlaybackErrorCode code = PlaybackErrorCode::None;
  /// Human-readable English failure diagnostic; empty on success.
  std::string message;
};

/// @brief Opaque identity of an accepted motion playback, unique within one ModelSession.
struct PlaybackId {
  /// Monotonically increasing identifier; zero is never issued for an accepted playback.
  std::uint64_t value = 0;

  bool operator==(const PlaybackId&) const = default;
};

/// @brief Options for a single ModelSession::PlayMotion() request.
struct MotionOptions {
  /// Positive Cubism motion priority, defaulting to 1. Without force, current or reserved priority may reject lower requests.
  int priority = 1;
  /// Bypass Cubism's priority reservation check when true; group/index validation still applies.
  bool force = false;
  /// Repeat the motion continuously when true without emitting Completed on each loop boundary.
  bool loop = false;
  /// Non-negative start offset in seconds for seeking directly into the middle of a motion clip.
  /// When strictly positive, fade-in time is forced to zero so the seeked frame adopts the target pose immediately.
  float start_time_seconds = 0.0F;
};

/// @brief Why an accepted motion playback ended.
enum class MotionEndReason {
  /// The non-looping playback reached its natural end.
  Completed,
  /// Another accepted motion replaced this playback.
  Interrupted,
  /// ModelSession::StopMotion() explicitly stopped this playback.
  Stopped
};

/// @brief Record describing a motion playback that finished, was interrupted, or was stopped.
struct MotionFinished {
  /// Playback identity returned by PlayMotion().
  PlaybackId playback;
  /// Classification of how playback ended.
  MotionEndReason reason = MotionEndReason::Completed;

  bool operator==(const MotionFinished&) const = default;
};

/// @brief How an external parameter write combines with the evaluated parameter value.
enum class ParameterBlend {
  /// Linearly blend toward value: current * (1 - weight) + value * weight.
  Override,
  /// Add a weighted offset: current + value * weight.
  Add
};

/// @brief Evaluation stage at which a ParameterWrite is applied during a model step.
enum class ParameterStage {
  /// Applied after motion, blink, expression, and breath, immediately before physics and pose (default).
  /// Drives hair, clothing, accessory, and eye-highlight physics without polluting the saved motion baseline.
  BeforePhysics,
  /// Applied after physics and pose, immediately before final geometry update.
  AfterPhysics
};

/// @brief Zero-allocation POD parameter write using a pre-resolved ParameterHandle.
/// Blended results are clamped to the model's declared [minimum, maximum] parameter range. Within one step, each valid
/// handle may appear at most once per ParameterStage (a handle may appear once in BeforePhysics and once in AfterPhysics).
/// @code{.cpp}
/// const auto yaw = asset.FindParameter("ParamAngleX").value_or(ParameterHandle{});
/// const std::array writes{ParameterWrite{yaw, 18.0F}}; // defaults to Override, weight 1.0, BeforePhysics
/// @endcode
struct ParameterWrite {
  /// Pre-resolved handle from ModelAsset::FindParameter(); invalid handles are skipped when ignore_invalid_handles is true.
  ParameterHandle handle;
  /// Finite target value or additive offset in the parameter's declared units.
  float value = 0.0F;
  /// Finite contribution weight in [0, 1]; defaults to full influence (1).
  float weight = 1.0F;
  /// Combination rule; defaults to Override.
  ParameterBlend blend = ParameterBlend::Override;
  /// Pipeline stage; defaults to BeforePhysics so face/body/lip-sync inputs naturally drive physics.
  ParameterStage stage = ParameterStage::BeforePhysics;

  bool operator==(const ParameterWrite&) const = default;
};

/// @brief Zero-allocation POD part opacity override applied after Pose evaluation.
/// Within one step, each valid PartHandle may appear at most once.
struct PartOpacityWrite {
  /// Pre-resolved handle from ModelAsset::FindPart(); invalid handles are skipped when ignore_invalid_handles is true.
  PartHandle handle;
  /// Finite target opacity in [0, 1]; values outside [0, 1] or non-finite values throw std::invalid_argument.
  float opacity = 1.0F;

  bool operator==(const PartOpacityWrite&) const = default;
};

/// @brief Per-step simulation controls for ModelSession::Step(), Render(), RenderPixels(), and RenderPixelsInto().
struct EvaluationOptions {
  /// Enable deterministic automatic eye-blink when the model declares EyeBlink parameters; defaults to true.
  bool auto_blink = true;
  /// Enable automatic ParamBreath animation when that parameter exists; defaults to true.
  bool auto_breath = true;
  /// Immediately settle physics pendulums after applying BeforePhysics writes on this step.
  /// Recommended on the first frame after Reset() / timeline Seek to eliminate sudden hair or cloth whip.
  bool stabilize_physics = false;
  /// Silently skip default/invalid handles (!handle.IsValid()) so generic tracking rigs need not filter per model.
  /// Out-of-range non-negative indices always throw std::invalid_argument.
  bool ignore_invalid_handles = true;
  /// Borrowed span of parameter writes applied for this step only (never pollutes the saved motion baseline).
  /// Duplicate handles within the same ParameterStage throw std::invalid_argument.
  std::span<const ParameterWrite> parameters;
  /// Borrowed span of part opacity overrides applied after Pose evaluation for this step only.
  /// Duplicate handles throw std::invalid_argument.
  std::span<const PartOpacityWrite> parts;
};

/// @brief Deterministic reset options for ModelSession::Reset() and initial session state.
struct ResetOptions {
  /// Seed for the deterministic automatic eye-blink PRNG.
  /// Using the same seed and delta sequence reproduces identical blink timing across repeated exports.
  std::uint64_t blink_seed = 0x517CC1B727220A95ULL;
};

/// @brief 2D viewport camera transforming the model canvas into arbitrary output pixel dimensions without stretching.
struct Camera2D {
  /// Aspect-preserving fitting rule inside the render target; defaults to Contain.
  ImageFit fit = ImageFit::Contain;
  /// Positive zoom factor (> 1.0 zooms in for head-and-shoulders or half-body framing at full output resolution).
  float zoom = 1.0F;
  /// Post-scale NDC viewport offset where (0, 0) is centered, +X shifts right, +Y shifts upward, and 1.0 equals half
  /// the viewport extent.
  Point offset = {0.0F, 0.0F};

  bool operator==(const Camera2D&) const = default;
};

/// @brief Per-frame evaluation, camera, and clear settings for ModelSession::Render(), RenderPixels(), and RenderPixelsInto().
struct FrameOptions {
  /// Animation, blink, breath, physics stabilization, and parameter/part overrides for this frame.
  EvaluationOptions evaluation{};
  /// Aspect-preserving viewport camera transform.
  Camera2D camera{};
  /// Background clear color; defaults to transparent for alpha compositing.
  Color clear_color = Color::Transparent();
};

/// @brief Top-down premultiplied sRGB RGBA8 pixel buffer produced by headless Live2D rendering.
/// Preserves premultiplied additive/glow pixels (where alpha may be zero while RGB is non-zero) for lossless
/// compositing in GPU engines such as bgfx.
struct RenderedPixels {
  /// Positive width in pixels.
  int width = 0;
  /// Positive height in pixels.
  int height = 0;
  /// Distance in bytes between consecutive rows (ModelSession::RenderPixels() produces tightly packed width * 4).
  int bytes_per_row = 0;
  /// Top-down premultiplied sRGB RGBA8 pixel bytes covering (height - 1) * bytes_per_row + width * 4 bytes.
  Bytes rgba;

  /// @brief Converts premultiplied RGBA8 pixels into an immutable straight-alpha HuxerUI Bitmap (Scale() == 1).
  /// Pure additive glow pixels with alpha == 0 and RGB > 0 cannot be represented in straight alpha and become transparent.
  /// @return A valid Bitmap when width > 0, height > 0, bytes_per_row >= width * 4, and rgba covers all rows;
  ///         otherwise an empty Bitmap.
  Bitmap ToBitmap() const;
};

/// @brief Rendering and resource allocation mode for a ModelSession.
enum class SessionMode {
  /// Allocate an offscreen GPU surface and publish frames to a platform ExternalTexture mailbox (UI + bgfx AcquireFrame).
  ExternalTexture,
  /// Allocate a headless offscreen GPU surface without an ExternalTexture mailbox (displayless Linux EGL, Win7, CPU export).
  PixelsOnly,
  /// Allocate pure-CPU simulation state only with zero GPU resources (CPU tests, physics pre-warm, custom renderers).
  SimulationOnly
};

/// @brief Lifecycle status of a ModelSession handle.
enum class SessionStatus {
  /// Default-constructed handle with no associated session.
  Empty,
  /// Asynchronous creation and graphics preparation are still in progress.
  Preparing,
  /// Session is ready for Step(), commands, and rendering.
  Ready,
  /// Asynchronous preparation or a fatal backend error failed; inspect ModelSession::LastError().
  Failed,
  /// Session was explicitly closed via ModelSession::Close().
  Closed
};

/// @brief Creation options for ModelSession::Create(), CreateAsync(), and UseModelSession().
struct SessionOptions {
  /// Selected backend mode; defaults to SessionMode::ExternalTexture.
  SessionMode mode = SessionMode::ExternalTexture;
  /// Deterministic initial state options (such as blink seed).
  ResetOptions initial_reset{};
};

/// @brief Unified Live2D simulation and headless offscreen rendering session.
/// Lightweight copyable shared handle with stable identity across async preparation and deterministic Close().
/// Usable directly on non-UI export threads without a HuxerUI Runtime, or bound to ModelView in UI trees.
/// Operations are internally mutex-serialized to prevent data races, while Status(), LastError(), and Texture() are safe
/// to read concurrently from UI threads. Callers should still serialize mutable workflows to maintain deterministic frame
/// order and obey platform thread rules (Linux ExternalTexture is GDK-thread affine; Web requires the browser main thread).
/// @code{.cpp}
/// auto session = ModelSession::Create(asset, {.mode = SessionMode::ExternalTexture}).Value();
/// session.Reset();
/// session.Render(1080, 1920, 1.0 / 30.0, {.evaluation = {.stabilize_physics = true, .parameters = writes}});
/// auto texture = session.Texture();
/// session.Close();
/// @endcode
/// @see ModelAsset, UseModelSession, ModelView
class ModelSession {
public:
  ModelSession() = default;
  ModelSession(const ModelSession&) = default;
  ModelSession(ModelSession&&) noexcept = default;
  ModelSession& operator=(const ModelSession&) = default;
  ModelSession& operator=(ModelSession&&) noexcept = default;
  ~ModelSession() = default;

  /// @brief Synchronously creates a Ready session on the calling thread without requiring a HuxerUI Runtime.
  /// Supported on Native platforms; returns PlaybackErrorCode::UnsupportedBackend on Web (use CreateAsync() on Web).
  /// @param asset Loaded ModelAsset (HasValue() must be true).
  /// @param options Backend mode and initial deterministic reset options.
  /// @return A Ready ModelSession on success, or PlaybackError on graphics/backend failure.
  /// @throws std::invalid_argument If !asset.HasValue().
  static Result<ModelSession, PlaybackError> Create(ModelAsset asset, SessionOptions options = {});

  /// @brief Asynchronously creates and warms a Ready session across all platforms, including Web and Android.
  /// @param asset Loaded ModelAsset (HasValue() must be true).
  /// @param options Backend mode and initial deterministic reset options.
  /// @return A Task yielding a Ready ModelSession on success, or PlaybackError.
  /// @throws std::invalid_argument If !asset.HasValue().
  static Task<Result<ModelSession, PlaybackError>> CreateAsync(ModelAsset asset, SessionOptions options = {});

  /// @brief Deterministically releases GPU surfaces and Cubism resources on the calling thread.
  /// Idempotent and safe to call even if other handles or UI closures still hold references; subsequent commands
  /// return PlaybackErrorCode::Closed. Any previously published ExternalTexture retains its final immutable frame.
  void Close() const noexcept;

  /// @brief Tests whether this handle references an allocated session (including Preparing, Ready, Failed, or Closed).
  /// @return True when not default-constructed; false for an empty handle.
  bool HasValue() const noexcept;

  /// @brief Returns the current lifecycle status of this session (thread-safe).
  /// @return SessionStatus::Empty for a default handle, otherwise Preparing, Ready, Failed, or Closed.
  SessionStatus Status() const noexcept;

  /// @brief Returns the stored failure if Status() is Failed, or PlaybackErrorCode::None otherwise (thread-safe).
  /// @return The operational PlaybackError recorded for this session.
  PlaybackError LastError() const;

  /// @brief Returns the SessionMode configured for this session.
  /// @return The session's backend mode, or SessionMode::SimulationOnly for an empty handle.
  SessionMode Mode() const noexcept;

  /// @brief Returns the immutable ModelAsset owned by this session.
  /// @return A reference to the underlying ModelAsset.
  /// @throws std::logic_error If !HasValue().
  const ModelAsset& Asset() const;

  /// @brief Returns the shared ExternalTexture updated by Render(), or nullptr if Mode() != SessionMode::ExternalTexture
  /// or before preparation finishes (thread-safe).
  /// Platform consumers such as bgfx may downcast to the concrete platform ExternalTexture and call AcquireFrame().
  /// @return Shared ExternalTexture handle or nullptr.
  std::shared_ptr<ExternalTexture> Texture() const noexcept;

  /// @brief Advances pure-CPU simulation without issuing GPU draw commands.
  /// Works in all SessionModes; useful for SimulationOnly, physics pre-warming, frame skipping, and custom renderers.
  /// When Status() is Failed, returns LastError().
  /// @param delta_seconds Finite, non-negative time delta in seconds (0.0 updates overrides without advancing clocks).
  /// @param options Automatic effect flags, physics stabilization, and parameter/part override spans.
  /// @return PlaybackError with code == None on success; otherwise Closed, NotReady, UnsupportedBackend, or BackendFailed.
  /// @throws std::invalid_argument If delta_seconds is negative/non-finite or any parameter/part write is invalid.
  PlaybackError Step(double delta_seconds, const EvaluationOptions& options = {}) const;

  /// @brief Steps simulation and renders into Texture() (requires Mode() == SessionMode::ExternalTexture).
  /// Returns PlaybackErrorCode::UnsupportedBackend in PixelsOnly or SimulationOnly modes. When Status() is Failed, returns LastError().
  /// @param pixel_width Positive target width in pixels (at most 8,192).
  /// @param pixel_height Positive target height in pixels (at most 8,192).
  /// @param delta_seconds Finite, non-negative time delta in seconds.
  /// @param options Evaluation settings, Camera2D viewport transform, and clear color.
  /// @return PlaybackError with code == None on success; otherwise Closed, NotReady, UnsupportedBackend, or BackendFailed.
  /// @throws std::invalid_argument For non-positive/oversized dimensions, invalid delta, invalid camera, or invalid writes.
  PlaybackError Render(
      int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options = {}) const;

  /// @brief Steps simulation and returns an owned top-down premultiplied RGBA8 RenderedPixels buffer.
  /// Requires Mode() == SessionMode::ExternalTexture or SessionMode::PixelsOnly; returns UnsupportedBackend in SimulationOnly.
  /// @param pixel_width Positive target width in pixels (at most 8,192).
  /// @param pixel_height Positive target height in pixels (at most 8,192).
  /// @param delta_seconds Finite, non-negative time delta in seconds.
  /// @param options Evaluation settings, Camera2D viewport transform, and clear color.
  /// @return RenderedPixels on success, or PlaybackError.
  /// @throws std::invalid_argument For invalid dimensions, delta, camera, or writes.
  Result<RenderedPixels, PlaybackError> RenderPixels(
      int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options = {}) const;

  /// @brief Steps simulation and reads back top-down premultiplied RGBA8 directly into caller-owned memory.
  /// Zero per-frame heap allocation; skips ExternalTexture::Publish() GPU snapshot copy overhead.
  /// Requires Mode() == SessionMode::ExternalTexture or SessionMode::PixelsOnly; returns UnsupportedBackend in SimulationOnly.
  /// @param pixel_width Positive target width in pixels (at most 8,192).
  /// @param pixel_height Positive target height in pixels (at most 8,192).
  /// @param delta_seconds Finite, non-negative time delta in seconds.
  /// @param options Evaluation settings, Camera2D viewport transform, and clear color.
  /// @param destination Caller-owned writable buffer of at least (pixel_height - 1) * bytes_per_row + pixel_width * 4 bytes.
  /// @param bytes_per_row Byte stride between consecutive rows, at least pixel_width * 4.
  /// @return PlaybackError with code == None on success; otherwise Closed, NotReady, UnsupportedBackend, or BackendFailed.
  /// @throws std::invalid_argument If dimensions, delta, camera, writes, stride, or destination span are invalid.
  PlaybackError RenderPixelsInto(
      int pixel_width, int pixel_height, double delta_seconds, const FrameOptions& options,
      std::span<std::byte> destination, std::size_t bytes_per_row) const;

  /// @brief Reads back the most recently rendered GPU frame without advancing simulation time.
  /// Returns PlaybackErrorCode::UnsupportedBackend in SimulationOnly mode, or PlaybackErrorCode::NotReady if neither
  /// Render() nor RenderPixels()/RenderPixelsInto() has succeeded yet.
  /// @param destination Caller-owned writable buffer of at least (out_height - 1) * bytes_per_row + out_width * 4 bytes.
  /// @param bytes_per_row Byte stride between consecutive rows; must be at least out_width * 4.
  /// @param out_width Receives the width in pixels of the readback frame on success.
  /// @param out_height Receives the height in pixels of the readback frame on success.
  /// @return PlaybackError with code == None on success; otherwise Closed, NotReady, UnsupportedBackend, or BackendFailed.
  /// @throws std::invalid_argument If bytes_per_row or destination is too small for the last rendered frame.
  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const;

  /// @brief Starts a model motion and returns its PlaybackId on acceptance.
  /// Replacing an active playback records MotionEndReason::Interrupted for TakeFinishedMotions() and wakes any bound ModelView.
  /// @param group Exact motion group name from ModelInfo::motion_groups.
  /// @param index Zero-based motion index within that group.
  /// @param options Priority, force replacement, looping, and optional start offset in seconds.
  /// @return Accepted PlaybackId, or UnknownMotion, PriorityRejected, Closed, NotReady, or BackendFailed.
  /// @throws std::invalid_argument If options.priority <= 0 or options.start_time_seconds < 0 / non-finite.
  /// @throws std::overflow_error If the playback identity counter is exhausted.
  Result<PlaybackId, PlaybackError> PlayMotion(
      std::string_view group, int index, MotionOptions options = {}) const;

  /// @brief Stops active motion playback without clearing expressions or physics state.
  /// Any active playback is recorded as MotionEndReason::Stopped for TakeFinishedMotions() and wakes any bound ModelView.
  /// @return PlaybackError with code == None on success, or Closed/NotReady/BackendFailed.
  PlaybackError StopMotion() const;

  /// @brief Starts a named expression using the model's expression blending behavior and wakes any bound ModelView.
  /// @param name Exact expression name from ModelInfo::expressions.
  /// @return PlaybackError with code == None on acceptance, or UnknownExpression/Closed/NotReady/BackendFailed.
  PlaybackError SetExpression(std::string_view name) const;

  /// @brief Clears active expression playback immediately so subsequent steps revert to base model evaluation.
  /// @return PlaybackError with code == None on success, or Closed/NotReady/BackendFailed.
  PlaybackError ClearExpression() const;

  /// @brief Drains motion completion, interruption, and stop records accumulated since the previous call.
  /// @return Vector of MotionFinished events in chronological order.
  std::vector<MotionFinished> TakeFinishedMotions() const;

  /// @brief Deterministically resets parameters, part opacities, motions, expressions, physics, pose, blink, and breath.
  /// Retains existing GPU textures, shaders, and render targets without reallocation; intended for video timeline seeking.
  /// Discards pending finished-motion records.
  /// @param options Deterministic reset options such as the eye-blink PRNG seed.
  /// @return PlaybackError with code == None on success, or Closed/NotReady/BackendFailed.
  PlaybackError Reset(ResetOptions options = {}) const;

  /// @brief Reports whether any motion or expression transition is currently active.
  /// @return True if motions or expressions are active; false if idle, closed, or not ready.
  bool IsAnimating() const;

  /// @brief Reads the latest evaluated value of a parameter (including physics outputs).
  /// Before the first Step() or after Reset(), returns the model's default parameter value.
  /// @param handle Valid ParameterHandle issued by this session's ModelAsset.
  /// @return The current parameter value, or Closed/NotReady/BackendFailed.
  /// @throws std::invalid_argument If handle is invalid or out of range for this asset.
  Result<float, PlaybackError> GetParameterValue(ParameterHandle handle) const;

  /// @brief Reads the latest evaluated opacity of a part in [0, 1].
  /// Before the first Step() or after Reset(), returns the model's initial part opacity.
  /// @param handle Valid PartHandle issued by this session's ModelAsset.
  /// @return The current part opacity, or Closed/NotReady/BackendFailed.
  /// @throws std::invalid_argument If handle is invalid or out of range for this asset.
  Result<float, PlaybackError> GetPartOpacity(PartHandle handle) const;

  /// @brief Hit-tests model-defined hit areas at normalized viewport coordinates [0, 1] x [0, 1] (top-left origin).
  /// Applies the inverse of the specified Camera2D transform matching viewport_pixels. ImageFit::None and ScaleDown use
  /// viewport_pixels directly as the 1:1 pixel scale reference.
  /// @param normalized Point in normalized viewport coordinates (top-left (0, 0), bottom-right (1, 1)).
  /// @param viewport_pixels Positive finite viewport dimensions in pixels used for aspect and scale calculation.
  /// @param camera Camera2D matching the rendered frame; defaults to Camera2D{}.
  /// @return First matching hit-area name, or an empty string if none matched or session is not ready.
  /// @throws std::invalid_argument If viewport_pixels has non-positive/non-finite dimensions or camera is invalid.
  std::string HitTest(Point normalized, Size viewport_pixels, const Camera2D& camera = {}) const;

  bool operator==(const ModelSession&) const = default;

private:
  explicit ModelSession(std::shared_ptr<detail::SessionImpl> impl);

  std::shared_ptr<detail::SessionImpl> impl_;
  friend struct detail::Access;
};

// ============================================================================
// Declarative HuxerUI View
// ============================================================================

/// @brief Selects who advances and renders the ModelSession displayed by a ModelView.
enum class DriveMode {
  /// ModelView automatically calls ModelSession::Render() on each HuxerUI frame (at most one ViewFrame host per session).
  ViewFrame,
  /// External producer (e.g., Lib-AVKit) calls ModelSession::Render(); ModelView only displays Texture() and hit-tests.
  External
};

/// @brief Declarative display and frame-driving options for ModelView().
/// In DriveMode::External, ModelView does not advance simulation or apply clear_color, paused, playback_rate,
/// auto_blink, auto_breath, parameters, or parts, though ModelView() still validates those fields on construction;
/// camera.fit controls how Texture() fits the view bounds and camera is used for inverse pointer HitTest().
struct ModelViewOptions {
  /// Frame driver selection; defaults to DriveMode::ViewFrame.
  DriveMode drive = DriveMode::ViewFrame;
  /// Viewport camera transform used during rendering (ViewFrame), texture fitting (External), and hit testing.
  Camera2D camera{};
  /// Background clear color used in DriveMode::ViewFrame; defaults to transparent.
  Color clear_color = Color::Transparent();
  /// Freeze simulation time when true in DriveMode::ViewFrame.
  bool paused = false;
  /// Finite playback time multiplier in [0, 8] used in DriveMode::ViewFrame; zero freezes time.
  float playback_rate = 1.0F;
  /// Enable automatic eye-blink in DriveMode::ViewFrame; defaults to true.
  bool auto_blink = true;
  /// Enable automatic ParamBreath in DriveMode::ViewFrame; defaults to true.
  bool auto_breath = true;
  /// Declarative parameter overrides applied each frame in DriveMode::ViewFrame (default invalid handles are skipped).
  std::vector<ParameterWrite> parameters;
  /// Declarative part opacity overrides applied each frame in DriveMode::ViewFrame (default invalid handles are skipped).
  std::vector<PartOpacityWrite> parts;
};

/// @brief Typed event keys registered through ModelView(...).On<Key>(handler).
/// @see ModelView
struct ModelEvents {
  /// @brief Emitted once when the session reaches Ready and has a displayable texture
  /// (after first frame publication in DriveMode::ViewFrame, or once Texture() is available in DriveMode::External).
  struct Ready : Event<void()> {};

  /// @brief Emitted when a motion finishes, is interrupted, or is stopped. Only emitted in DriveMode::ViewFrame.
  struct MotionFinished : Event<void(live2d::MotionFinished)> {};

  /// @brief Emitted with the model-defined area name on a recognized primary-pointer tap inside a hit area.
  struct HitAreaTapped : Event<void(std::string)> {};

  /// @brief Emitted once with a non-success PlaybackError if preparation, rendering, or publication fails.
  struct PlaybackFailed : Event<void(PlaybackError)> {};
};

/// @brief Composition hook that asynchronously prepares a ModelSession and closes it on asset change or unmount.
/// Returns a non-empty ModelSession handle with stable identity starting in SessionStatus::Preparing (or an empty
/// handle if !asset.HasValue()), transitioning to Ready or Failed when preparation finishes.
/// @param asset Loaded ModelAsset (or empty ModelAsset to hold an empty session until loaded).
/// @param options Session options; defaults to SessionMode::ExternalTexture.
/// @return Stable-identity ModelSession handle scoped to the calling composable.
/// @code{.cpp}
/// [[huxerui::composable]]
/// View CharacterStage(ModelAsset asset) {
///   ModelSession session = UseModelSession(asset);
///   return ModelView(session)
///       .On<ModelEvents::Ready>([session] { session.PlayMotion("Idle", 0, {.loop = true}); })
///       .With(Frame{.width = 360.0F, .height = 480.0F});
/// }
/// @endcode
/// @see ModelSession, ModelView
ModelSession UseModelSession(ModelAsset asset, SessionOptions options = {});

/// @brief Declares a thin HuxerUI view displaying a ModelSession and routing pointer hit-tests and events.
/// In DriveMode::ViewFrame, at most one mounted ModelView may drive the same ModelSession at a time.
/// In DriveMode::External, multiple views may display the same externally rendered ModelSession simultaneously.
/// @param session Live ModelSession handle (from UseModelSession() or external ModelSession::Create()).
/// @param options Drive mode, camera, playback rate, and declarative parameter/part overrides.
/// @return An ordinary View supporting standard HuxerUI layout, modifiers, and ModelEvents handlers.
/// @throws std::invalid_argument If session is empty, Mode() != SessionMode::ExternalTexture, playback_rate is invalid,
///         camera is invalid, or parameter/part overrides are invalid.
/// @throws std::logic_error If DriveMode::ViewFrame attaches a session already driven by another mounted ModelView.
/// @see UseModelSession, ModelSession, ModelViewOptions, ModelEvents
View ModelView(ModelSession session, ModelViewOptions options = {});

} // namespace huxerui::live2d
