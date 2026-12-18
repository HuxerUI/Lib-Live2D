#pragma once

/// @file
/// @brief Low-level read-only texture and evaluated drawable views for custom GPU renderers (e.g., bgfx or Vulkan).
/// Exposes no Cubism SDK headers or platform graphics types.

#include <huxerui/live2d.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace huxerui::live2d {

/// @brief Non-owning view of one decoded straight-alpha sRGB RGBA8 texture atlas stored in a ModelAsset.
struct TextureImageView {
  /// Texture width in pixels.
  int width = 0;
  /// Texture height in pixels.
  int height = 0;
  /// Tightly packed top-down straight-alpha sRGB RGBA8 bytes (length == width * height * 4).
  std::span<const std::byte> rgba;
};

/// @brief Cubism color blend modes for custom ArtMesh rendering.
/// Cubism 5.2 compatible additive/multiply modes are mapped to Add and Multiply respectively.
enum class ColorBlendMode : std::uint8_t {
  /// Standard alpha compositing (Cubism 5.2 and 5.3 Normal).
  Normal,
  /// Additive blending (clamped in 5.3; compatible additive in <= 5.2).
  Add,
  /// Unclamped additive glow blending.
  AddGlow,
  /// Per-channel minimum.
  Darken,
  /// Multiplicative blending (5.3 Multiply; compatible multiply in <= 5.2).
  Multiply,
  /// Color burn blending.
  ColorBurn,
  /// Linear burn blending.
  LinearBurn,
  /// Per-channel maximum.
  Lighten,
  /// Screen blending.
  Screen,
  /// Color dodge blending.
  ColorDodge,
  /// Overlay blending.
  Overlay,
  /// Soft light blending.
  SoftLight,
  /// Hard light blending.
  HardLight,
  /// Linear light blending.
  LinearLight,
  /// Hue blending.
  Hue,
  /// Color (hue + saturation) blending.
  Color
};

/// @brief Cubism alpha overlap modes for custom ArtMesh rendering.
enum class AlphaBlendMode : std::uint8_t {
  /// Porter-Duff source-over.
  Over,
  /// Porter-Duff source-atop.
  Atop,
  /// Porter-Duff destination-out.
  Out,
  /// Conjoint source-over.
  ConjointOver,
  /// Disjoint source-over.
  DisjointOver
};

/// @brief Zero-copy read-only view of one evaluated Live2D ArtMesh drawable.
/// Borrowed spans point into the session's Cubism Core buffers and remain valid until the next Step(), Render(),
/// RenderPixels(), RenderPixelsInto(), Reset(), or Close() call on the owning ModelSession.
struct DrawableView {
  /// Stable index of this drawable within the Cubism model.
  std::int32_t drawable_index = 0;
  /// Index into InspectTextures(asset) identifying the bound texture atlas.
  std::int32_t texture_index = 0;
  /// Evaluated render order; drawables in RenderFrameView are pre-sorted in ascending render_order.
  std::int32_t render_order = 0;
  /// Effective opacity in [0, 1].
  float opacity = 1.0F;
  /// Dynamic visibility flag for this frame.
  bool visible = true;
  /// True when back-face culling should be disabled for this mesh.
  bool double_sided = false;
  /// True when clipping masks should be inverted for this mesh.
  bool inverted_mask = false;
  /// Color blend equation for this mesh.
  ColorBlendMode color_blend = ColorBlendMode::Normal;
  /// Alpha overlap equation for this mesh.
  AlphaBlendMode alpha_blend = AlphaBlendMode::Over;
  /// Per-drawable RGBA multiply color (default {1, 1, 1, 1}).
  std::array<float, 4> multiply_color{1.0F, 1.0F, 1.0F, 1.0F};
  /// Per-drawable RGBA screen color (default {0, 0, 0, 1}).
  std::array<float, 4> screen_color{0.0F, 0.0F, 0.0F, 1.0F};
  /// Interleaved (x, y) model-space vertex coordinates (length == 2 * vertex_count); multiply by RenderFrameView::mvp_matrix.
  std::span<const float> positions;
  /// Interleaved (u, v) texture coordinates in Cubism bottom-left UV convention (length == 2 * vertex_count).
  std::span<const float> uvs;
  /// Triangle-list vertex indices referencing positions and uvs (length is a multiple of 3).
  std::span<const std::uint16_t> indices;
  /// Drawable indices acting as clipping masks for this mesh; empty when unmasked.
  std::span<const std::int32_t> masks;
};

/// @brief Evaluated ArtMesh render list for one frame, sorted in ascending Cubism draw order.
/// Exposes ArtMesh drawables only; Cubism 5.3 nested offscreen composite groups are not represented here.
struct RenderFrameView {
  /// Column-major 4x4 MVP matrix (projection * model_matrix) transforming model-space positions into OpenGL/Cubism
  /// NDC [-1, 1] with +Y pointing upward. Adapt Y/V conventions when targeting Metal, D3D, or bgfx.
  std::array<float, 16> mvp_matrix{};
  /// All ArtMesh drawables sorted in ascending render_order (filter by visible && opacity > 0 when submitting).
  std::vector<DrawableView> drawables;
};

/// @brief Borrows decoded straight-alpha RGBA8 model textures from a Native ModelAsset for custom GPU upload.
/// Returned spans remain valid while at least one handle or session retains asset.
/// Returns an empty vector on Web (where textures are decoded as browser ImageBitmap objects).
/// @param asset Loaded ModelAsset (HasValue() must be true).
/// @return Texture views ordered by Cubism texture index.
/// @throws std::invalid_argument If !asset.HasValue().
std::vector<TextureImageView> InspectTextures(const ModelAsset& asset);

/// @brief Borrows evaluated ArtMesh drawables sorted in Cubism render order along with the viewport MVP matrix.
/// Works in any Native SessionMode (including SessionMode::SimulationOnly). Returns PlaybackErrorCode::UnsupportedBackend
/// on Web. Returned spans remain valid until the next Step(), Render(), RenderPixels(), RenderPixelsInto(), Reset(), or
/// Close() call on session.
/// @param session Ready Native ModelSession.
/// @param pixel_width Positive target viewport width in pixels (at most 8,192).
/// @param pixel_height Positive target viewport height in pixels (at most 8,192).
/// @param camera Aspect-preserving Camera2D transform; defaults to Camera2D{}.
/// @return RenderFrameView on success, or Closed, NotReady, UnsupportedBackend, or BackendFailed.
/// @throws std::invalid_argument If pixel_width or pixel_height is outside [1, 8192], or camera is invalid.
Result<RenderFrameView, PlaybackError> InspectRenderFrame(
    const ModelSession& session, int pixel_width, int pixel_height, const Camera2D& camera = {});

} // namespace huxerui::live2d
