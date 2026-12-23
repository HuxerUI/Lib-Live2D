#include "Rendering/Metal/CubismShader_Metal.hpp"
#include "Rendering/Metal/CubismRenderer_Metal.hpp"
#include "embedded_metal_library.h"

#include <dispatch/dispatch.h>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace Live2D { namespace Cubism { namespace Framework { namespace Rendering {
namespace {

struct MetalShaderState {
  std::mutex mutex;
  id<MTLDevice> device = nil;
  id<MTLLibrary> library = nil;
  id<MTLDepthStencilState> shared_depth = nil;
  id<MTLSamplerState> drawable_sampler = nil;
  id<MTLSamplerState> other_sampler = nil;
  id<MTLFunction> vert_blend = nil;
  id<MTLFunction> vert_masked_blend = nil;
  float sampler_anisotropy = -1.0f;
};

std::mutex& RegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

std::unordered_map<const CubismShader_Metal*, std::unique_ptr<MetalShaderState>>& Registry() {
  static std::unordered_map<const CubismShader_Metal*, std::unique_ptr<MetalShaderState>> states;
  return states;
}

MetalShaderState& StateFor(const CubismShader_Metal* self) {
  std::lock_guard lock(RegistryMutex());
  auto& entry = Registry()[self];
  if (!entry) entry = std::make_unique<MetalShaderState>();
  return *entry;
}

void EraseState(const CubismShader_Metal* self) {
  std::unique_ptr<MetalShaderState> owned;
  {
    std::lock_guard lock(RegistryMutex());
    auto it = Registry().find(self);
    if (it != Registry().end()) {
      owned = std::move(it->second);
      Registry().erase(it);
    }
  }
  if (!owned) return;
  [owned->vert_blend release];
  [owned->vert_masked_blend release];
  [owned->drawable_sampler release];
  [owned->other_sampler release];
  [owned->shared_depth release];
  [owned->library release];
}

int CoreColorToShaderConstant(int core_color_blend) {
  if (core_color_blend == Core::csmColorBlendType_Normal) return 0;
  if (core_color_blend >= Core::csmColorBlendType_Add && core_color_blend <= Core::csmColorBlendType_Color) {
    return core_color_blend - 2;
  }
  return 0;
}

const char* BlendFragmentFunctionName(int variant_offset) {
  switch (variant_offset) {
    case 0: return "FragShaderSrcBlend";
    case 1: return "FragShaderSrcMaskBlend";
    case 2: return "FragShaderSrcMaskInvertedBlend";
    case 3: return "FragShaderSrcPremultipliedAlphaBlend";
    case 4: return "FragShaderSrcMaskPremultipliedAlphaBlend";
    case 5: return "FragShaderSrcMaskInvertedPremultipliedAlphaBlend";
    default: return "FragShaderSrcBlend";
  }
}

bool BlendVariantUsesMask(int variant_offset) {
  return variant_offset == 1 || variant_offset == 2 || variant_offset == 4 || variant_offset == 5;
}

} // namespace

csmInt32 CubismShader_Metal::GetShaderNamesBegin(const csmBlendMode blendMode) {
#define CSM_GET_SHADER_NAME(COLOR, ALPHA) ShaderNames_##COLOR##ALPHA
#define CSM_SWITCH_ALPHA_BLEND(COLOR)                                 \
  {                                                                   \
    switch (blendMode.GetAlphaBlendType()) {                          \
      case Core::csmAlphaBlendType_Over:                              \
      default: return CSM_GET_SHADER_NAME(COLOR, Over);               \
      case Core::csmAlphaBlendType_Atop: return CSM_GET_SHADER_NAME(COLOR, Atop); \
      case Core::csmAlphaBlendType_Out: return CSM_GET_SHADER_NAME(COLOR, Out);   \
      case Core::csmAlphaBlendType_ConjointOver: return CSM_GET_SHADER_NAME(COLOR, ConjointOver); \
      case Core::csmAlphaBlendType_DisjointOver: return CSM_GET_SHADER_NAME(COLOR, DisjointOver); \
    }                                                                 \
  }

  switch (blendMode.GetColorBlendType()) {
    case Core::csmColorBlendType_Normal:
    default:
      switch (blendMode.GetAlphaBlendType()) {
        case Core::csmAlphaBlendType_Over:
        default: return ShaderNames_Normal;
        case Core::csmAlphaBlendType_Atop: return CSM_GET_SHADER_NAME(Normal, Atop);
        case Core::csmAlphaBlendType_Out: return CSM_GET_SHADER_NAME(Normal, Out);
        case Core::csmAlphaBlendType_ConjointOver: return CSM_GET_SHADER_NAME(Normal, ConjointOver);
        case Core::csmAlphaBlendType_DisjointOver: return CSM_GET_SHADER_NAME(Normal, DisjointOver);
      }
    case Core::csmColorBlendType_AddCompatible: return ShaderNames_Add;
    case Core::csmColorBlendType_MultiplyCompatible: return ShaderNames_Mult;
    case Core::csmColorBlendType_Add: CSM_SWITCH_ALPHA_BLEND(Add);
    case Core::csmColorBlendType_AddGlow: CSM_SWITCH_ALPHA_BLEND(AddGlow);
    case Core::csmColorBlendType_Darken: CSM_SWITCH_ALPHA_BLEND(Darken);
    case Core::csmColorBlendType_Multiply: CSM_SWITCH_ALPHA_BLEND(Multiply);
    case Core::csmColorBlendType_ColorBurn: CSM_SWITCH_ALPHA_BLEND(ColorBurn);
    case Core::csmColorBlendType_LinearBurn: CSM_SWITCH_ALPHA_BLEND(LinearBurn);
    case Core::csmColorBlendType_Lighten: CSM_SWITCH_ALPHA_BLEND(Lighten);
    case Core::csmColorBlendType_Screen: CSM_SWITCH_ALPHA_BLEND(Screen);
    case Core::csmColorBlendType_ColorDodge: CSM_SWITCH_ALPHA_BLEND(ColorDodge);
    case Core::csmColorBlendType_Overlay: CSM_SWITCH_ALPHA_BLEND(Overlay);
    case Core::csmColorBlendType_SoftLight: CSM_SWITCH_ALPHA_BLEND(SoftLight);
    case Core::csmColorBlendType_HardLight: CSM_SWITCH_ALPHA_BLEND(HardLight);
    case Core::csmColorBlendType_LinearLight: CSM_SWITCH_ALPHA_BLEND(LinearLight);
    case Core::csmColorBlendType_Hue: CSM_SWITCH_ALPHA_BLEND(Hue);
    case Core::csmColorBlendType_Color: CSM_SWITCH_ALPHA_BLEND(Color);
  }
#undef CSM_SWITCH_ALPHA_BLEND
#undef CSM_GET_SHADER_NAME
}

CubismShader_Metal::CubismShader_Metal() : _anisotropy(0.0f) {}

CubismShader_Metal::~CubismShader_Metal() {
  for (csmUint32 i = 0; i < _shaderSets.GetSize(); ++i) {
    CubismShaderSet* set = _shaderSets[i];
    if (!set) continue;
    [set->RenderPipelineState release];
    // Base Add/Mult alias Normal's ShaderProgram; only delete unique owners.
    if (set->ShaderProgram &&
        !(i >= ShaderNames_Add && i < ShaderNames_NormalAtop)) {
      [set->ShaderProgram->vertexFunction release];
      [set->ShaderProgram->fragmentFunction release];
      delete set->ShaderProgram;
    }
    CSM_DELETE(set);
  }
  _shaderSets.Clear();
  EraseState(this);
}

void CubismShader_Metal::SetupShader(id<MTLDevice> device) {
  GenerateShaders(device);
}

void CubismShader_Metal::SetSampler(id<MTLDevice> device, csmFloat32 anisotropy, const csmBool useDrawable) {
  auto& state = StateFor(this);
  std::lock_guard lock(state.mutex);
  if (_shaderSets.GetSize() == 0) return;
  if (state.sampler_anisotropy != anisotropy || state.drawable_sampler == nil || state.other_sampler == nil) {
    [state.drawable_sampler release];
    [state.other_sampler release];
    state.drawable_sampler = MakeDrawableSamplerState(device, anisotropy);
    state.other_sampler = MakeOtherSamplerState(device, anisotropy);
    state.sampler_anisotropy = anisotropy;
    _anisotropy = anisotropy;
  }
  (void)useDrawable;
}

void CubismShader_Metal::GenerateShaders(id<MTLDevice> device) {
  auto& state = StateFor(this);
  std::lock_guard lock(state.mutex);
  if (_shaderSets.GetSize() > 0) return;

  NSError* error = nil;
#if LIVE2D_METAL_EMBEDDED_METALLIB
  dispatch_data_t data = dispatch_data_create(
      huxerui::live2d::detail::kEmbeddedMetalLibrary,
      sizeof(huxerui::live2d::detail::kEmbeddedMetalLibrary),
      nullptr,
      DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  id<MTLLibrary> shaderLib = [device newLibraryWithData:data error:&error];
  dispatch_release(data);
#else
  NSString* source = [[[NSString alloc]
      initWithBytes:huxerui::live2d::detail::kEmbeddedMetalSource
             length:sizeof(huxerui::live2d::detail::kEmbeddedMetalSource) - 1
           encoding:NSUTF8StringEncoding] autorelease];
  id<MTLLibrary> shaderLib = [device newLibraryWithSource:source options:nil error:&error];
#endif
  if (!shaderLib) {
    const std::string detail = error && error.localizedDescription ? error.localizedDescription.UTF8String : "unknown error";
    NSLog(@"ERROR: Failed to load embedded Cubism Metal shader library: %@", error);
    throw std::runtime_error("Failed to load embedded Cubism Metal shader library: " + detail);
  }

  state.device = device;
  state.library = shaderLib;
  state.shared_depth = MakeDepthStencilState(device);
  state.vert_blend = [shaderLib newFunctionWithName:@"VertShaderSrcBlend"];
  state.vert_masked_blend = [shaderLib newFunctionWithName:@"VertShaderSrcMaskedBlend"];

  for (csmInt32 i = 0; i < ShaderNames_ShaderCount; ++i) {
    _shaderSets.PushBack(CSM_NEW CubismShaderSet());
  }

  _shaderSets[ShaderNames_SetupMask]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcSetupMask", "FragShaderSrcSetupMask", shaderLib);
  _shaderSets[ShaderNames_Copy]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcCopy", "FragShaderSrcCopy", shaderLib);

  _shaderSets[ShaderNames_Normal]->ShaderProgram =
      LoadShaderProgram("VertShaderSrc", "FragShaderSrc", shaderLib);
  _shaderSets[ShaderNames_NormalMasked]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcMasked", "FragShaderSrcMask", shaderLib);
  _shaderSets[ShaderNames_NormalMaskedInverted]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcMasked", "FragShaderSrcMaskInverted", shaderLib);
  _shaderSets[ShaderNames_NormalPremultipliedAlpha]->ShaderProgram =
      LoadShaderProgram("VertShaderSrc", "FragShaderSrcPremultipliedAlpha", shaderLib);
  _shaderSets[ShaderNames_NormalMaskedPremultipliedAlpha]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcMasked", "FragShaderSrcMaskPremultipliedAlpha", shaderLib);
  _shaderSets[ShaderNames_NormalMaskedInvertedPremultipliedAlpha]->ShaderProgram =
      LoadShaderProgram("VertShaderSrcMasked", "FragShaderSrcMaskInvertedPremultipliedAlpha", shaderLib);

  _shaderSets[ShaderNames_SetupMask]->RenderPipelineState =
      MakeRenderPipelineState(device, _shaderSets[ShaderNames_SetupMask]->ShaderProgram, CubismRenderer::CubismBlendMode_Mask);
  _shaderSets[ShaderNames_Copy]->RenderPipelineState =
      MakeRenderPipelineState(device, _shaderSets[ShaderNames_Copy]->ShaderProgram, CubismRenderer::CubismBlendMode_Normal);
  _shaderSets[ShaderNames_Copy]->DepthStencilState = state.shared_depth;

  for (int i = 0; i < 6; ++i) {
    auto* base_prog = _shaderSets[ShaderNames_Normal + i]->ShaderProgram;
    _shaderSets[ShaderNames_Normal + i]->RenderPipelineState =
        MakeRenderPipelineState(device, base_prog, CubismRenderer::CubismBlendMode_Normal);
    _shaderSets[ShaderNames_Normal + i]->DepthStencilState = state.shared_depth;

    _shaderSets[ShaderNames_Add + i]->ShaderProgram = base_prog;
    _shaderSets[ShaderNames_Add + i]->RenderPipelineState =
        MakeRenderPipelineState(device, base_prog, CubismRenderer::CubismBlendMode_Additive);
    _shaderSets[ShaderNames_Add + i]->DepthStencilState = state.shared_depth;

    _shaderSets[ShaderNames_Mult + i]->ShaderProgram = base_prog;
    _shaderSets[ShaderNames_Mult + i]->RenderPipelineState =
        MakeRenderPipelineState(device, base_prog, CubismRenderer::CubismBlendMode_Multiplicative);
    _shaderSets[ShaderNames_Mult + i]->DepthStencilState = state.shared_depth;
  }

  state.drawable_sampler = MakeDrawableSamplerState(device, _anisotropy);
  state.other_sampler = MakeOtherSamplerState(device, _anisotropy);
  state.sampler_anisotropy = _anisotropy;
}

void CubismShader_Metal::GenerateBlendShader(
    CubismShaderSet*, const csmString&, const csmString&, const csmString&, const csmString&, id<MTLDevice>) {}

simd::float4x4 CubismShader_Metal::ConvertCubismMatrix44IntoSimdFloat4x4(CubismMatrix44& matrix) {
  csmFloat32* m = matrix.GetArray();
  return simd::float4x4(
      simd::float4{m[0], m[1], m[2], m[3]},
      simd::float4{m[4], m[5], m[6], m[7]},
      simd::float4{m[8], m[9], m[10], m[11]},
      simd::float4{m[12], m[13], m[14], m[15]});
}

void CubismShader_Metal::SetColorChannel(CubismShaderUniforms& shaderUniforms, CubismClippingContext_Metal* contextBuffer) {
  const csmInt32 channelIndex = contextBuffer->_layoutChannelIndex;
  CubismRenderer::CubismTextureColor* colorChannel = contextBuffer->GetClippingManager()->GetChannelFlagAsColor(channelIndex);
  shaderUniforms.channelFlag = (vector_float4){colorChannel->R, colorChannel->G, colorChannel->B, colorChannel->A};
}

void CubismShader_Metal::SetFragmentModelTexture(
    CubismCommandBuffer_Metal::DrawCommandBuffer*, id<MTLRenderCommandEncoder> renderEncoder,
    CubismRenderer_Metal* renderer, const CubismModel& model, const csmInt32 index) {
  const id<MTLTexture> texture = renderer->GetBindedTextureId(model.GetDrawableTextureIndex(index));
  [renderEncoder setFragmentTexture:texture atIndex:0];
}

void CubismShader_Metal::SetVertexBufferForVerticesAndUvs(
    CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer, id<MTLRenderCommandEncoder> renderEncoder) {
  [renderEncoder setVertexBuffer:(drawCommandBuffer->GetVertexBuffer()) offset:0 atIndex:MetalVertexInputIndexVertices];
  [renderEncoder setVertexBuffer:(drawCommandBuffer->GetUvBuffer()) offset:0 atIndex:MetalVertexInputUVs];
}

namespace {

template <typename ShaderSet, typename ShaderProgram, typename MakePso>
ShaderSet* EnsureShaderSetReady(
    MetalShaderState& state,
    csmVector<ShaderSet*>& shaderSets,
    int shader_index,
    int variant_offset,
    const csmBlendMode blend_mode,
    bool is_blend_mode,
    id<MTLDevice> device,
    MakePso&& make_pso) {
  std::lock_guard lock(state.mutex);
  ShaderSet* set = shaderSets[shader_index];
  if (!is_blend_mode || set->RenderPipelineState != nil) return set;

  const int color_const = CoreColorToShaderConstant(blend_mode.GetColorBlendType());
  const int alpha_const = blend_mode.GetAlphaBlendType();
  MTLFunctionConstantValues* constants = [[[MTLFunctionConstantValues alloc] init] autorelease];
  [constants setConstantValue:&color_const type:MTLDataTypeInt atIndex:0];
  [constants setConstantValue:&alpha_const type:MTLDataTypeInt atIndex:1];

  NSError* error = nil;
  NSString* frag_name = [NSString stringWithUTF8String:BlendFragmentFunctionName(variant_offset)];
  id<MTLFunction> frag = [state.library newFunctionWithName:frag_name constantValues:constants error:&error];
  if (!frag) {
    NSLog(@"ERROR: Failed to specialize Cubism Metal blend shader %@ (%d, %d): %@", frag_name, color_const, alpha_const, error);
    return set;
  }
  id<MTLFunction> vert = BlendVariantUsesMask(variant_offset) ? state.vert_masked_blend : state.vert_blend;
  [vert retain];

  auto* program = new ShaderProgram;
  program->vertexFunction = vert;
  program->fragmentFunction = frag;
  set->ShaderProgram = program;
  set->RenderPipelineState = make_pso(device, program, 10);
  set->DepthStencilState = state.shared_depth;
  return set;
}

} // namespace

void CubismShader_Metal::SetupShaderProgramForDrawable(
    CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer, id<MTLRenderCommandEncoder> renderEncoder,
    CubismRenderer_Metal* renderer, const CubismModel& model, const csmInt32 index, id<MTLTexture> blendTexture) {
  id<MTLDevice> device = renderer->GetDevice();
  CubismDeviceInfo_Metal* deviceInfo = CubismDeviceInfo_Metal::GetDeviceInfo(device);
  deviceInfo->GetShader()->SetSampler(device, renderer->GetAnisotropy(), true);

  const csmBool masked = renderer->GetClippingContextBufferForDrawable() != NULL;
  const csmBool invertedMask = model.GetDrawableInvertedMask(index);
  const csmBool isPremultipliedAlpha = renderer->IsPremultipliedAlpha();
  const csmInt32 offset = (masked ? (invertedMask ? 2 : 1) : 0) + (isPremultipliedAlpha ? 3 : 0);

  const csmBlendMode blendMode = model.GetDrawableBlendModeType(index);
  const csmInt32 shaderNameBegin = GetShaderNamesBegin(blendMode);
  const bool isBlendMode = (shaderNameBegin != ShaderNames_Normal &&
                            shaderNameBegin != ShaderNames_Add &&
                            shaderNameBegin != ShaderNames_Mult);

  auto& state = StateFor(this);
  CubismShaderSet* shaderSet = EnsureShaderSetReady<CubismShaderSet, ShaderProgram>(
      state, _shaderSets, shaderNameBegin + offset, offset, blendMode, isBlendMode, device,
      [this](id<MTLDevice> dev, ShaderProgram* prog, int mode) { return MakeRenderPipelineState(dev, prog, mode); });

  SetFragmentModelTexture(drawCommandBuffer, renderEncoder, renderer, model, index);
  SetVertexBufferForVerticesAndUvs(drawCommandBuffer, renderEncoder);

  CubismShaderUniforms shaderUniforms;
  if (masked) {
    id<MTLTexture> tex = renderer->GetDrawableMaskBuffer(renderer->GetClippingContextBufferForDrawable()->_bufferIndex)->GetColorBuffer();
    [renderEncoder setFragmentTexture:tex atIndex:1];
    SetColorChannel(shaderUniforms, renderer->GetClippingContextBufferForDrawable());
    shaderUniforms.clipMatrix = ConvertCubismMatrix44IntoSimdFloat4x4(renderer->GetClippingContextBufferForDrawable()->_matrixForDraw);
  }
  if (isBlendMode) {
    [renderEncoder setFragmentTexture:blendTexture atIndex:(masked ? 2 : 1)];
  }

  CubismMatrix44 mvp = renderer->GetMvpMatrix();
  shaderUniforms.matrix = ConvertCubismMatrix44IntoSimdFloat4x4(mvp);

  CubismRenderer::CubismTextureColor baseColor;
  if (model.IsBlendModeEnabled()) {
    csmFloat32 drawableOpacity = model.GetDrawableOpacity(index);
    baseColor.A = drawableOpacity;
    if (isPremultipliedAlpha) {
      baseColor.R = drawableOpacity;
      baseColor.G = drawableOpacity;
      baseColor.B = drawableOpacity;
    }
  } else {
    baseColor = renderer->GetModelColorWithOpacity(model.GetDrawableOpacity(index));
  }
  const CubismModelMultiplyAndScreenColor& overrideColor = model.GetOverrideMultiplyAndScreenColor();
  const CubismRenderer::CubismTextureColor multiplyColor = overrideColor.GetDrawableMultiplyColor(index);
  const CubismRenderer::CubismTextureColor screenColor = overrideColor.GetDrawableScreenColor(index);

  shaderUniforms.baseColor = (vector_float4){baseColor.R, baseColor.G, baseColor.B, baseColor.A};
  shaderUniforms.multiplyColor = (vector_float4){multiplyColor.R, multiplyColor.G, multiplyColor.B, multiplyColor.A};
  shaderUniforms.screenColor = (vector_float4){screenColor.R, screenColor.G, screenColor.B, screenColor.A};

  id<MTLSamplerState> mainSampler = nil;
  id<MTLSamplerState> subSampler = nil;
  {
    std::lock_guard lock(state.mutex);
    mainSampler = state.drawable_sampler;
    subSampler = state.other_sampler;
  }

  [renderEncoder setVertexBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentSamplerState:mainSampler atIndex:0];
  if (masked || isBlendMode) [renderEncoder setFragmentSamplerState:subSampler atIndex:1];
  [renderEncoder setDepthStencilState:shaderSet->DepthStencilState];
  drawCommandBuffer->GetCommandDraw()->SetRenderPipelineState(shaderSet->RenderPipelineState);
}

void CubismShader_Metal::SetupShaderProgramForMask(
    CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer, id<MTLRenderCommandEncoder> renderEncoder,
    CubismRenderer_Metal* renderer, const CubismModel& model, const csmInt32 index) {
  id<MTLDevice> device = renderer->GetDevice();
  CubismDeviceInfo_Metal* deviceInfo = CubismDeviceInfo_Metal::GetDeviceInfo(device);
  deviceInfo->GetShader()->SetSampler(device, renderer->GetAnisotropy(), true);

  CubismShaderSet* shaderSet = _shaderSets[ShaderNames_SetupMask];
  SetFragmentModelTexture(drawCommandBuffer, renderEncoder, renderer, model, index);
  SetVertexBufferForVerticesAndUvs(drawCommandBuffer, renderEncoder);

  CubismShaderUniforms shaderUniforms;
  SetColorChannel(shaderUniforms, renderer->GetClippingContextBufferForMask());
  shaderUniforms.clipMatrix = ConvertCubismMatrix44IntoSimdFloat4x4(renderer->GetClippingContextBufferForMask()->_matrixForMask);
  csmRectF* rect = renderer->GetClippingContextBufferForMask()->_layoutBounds;
  shaderUniforms.baseColor = (vector_float4){
      rect->X * 2.0f - 1.0f, rect->Y * 2.0f - 1.0f,
      rect->GetRight() * 2.0f - 1.0f, rect->GetBottom() * 2.0f - 1.0f};

  auto& state = StateFor(this);
  id<MTLSamplerState> mainSampler = nil;
  {
    std::lock_guard lock(state.mutex);
    mainSampler = state.drawable_sampler;
  }

  [renderEncoder setVertexBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentSamplerState:mainSampler atIndex:0];
  drawCommandBuffer->GetCommandDraw()->SetRenderPipelineState(shaderSet->RenderPipelineState);
}

void CubismShader_Metal::SetupShaderProgramForRenderTarget(
    CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer, id<MTLRenderCommandEncoder> renderEncoder,
    CubismRenderer_Metal* renderer) {
  const id<MTLTexture> tex = renderer->GetModelRenderTarget(0)->GetColorBuffer();
  CubismShaderUniforms shaderUniforms;
  CubismRenderer::CubismTextureColor baseColor = renderer->GetModelColor();
  baseColor.R *= baseColor.A;
  baseColor.G *= baseColor.A;
  baseColor.B *= baseColor.A;
  shaderUniforms.baseColor = (vector_float4){baseColor.R, baseColor.G, baseColor.B, baseColor.A};
  [renderEncoder setFragmentBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  CopyTexture(tex, drawCommandBuffer, renderEncoder, renderer);
}

void CubismShader_Metal::CopyTexture(
    id<MTLTexture> texture, CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer,
    id<MTLRenderCommandEncoder> renderEncoder, CubismRenderer_Metal* renderer) {
  id<MTLDevice> device = renderer->GetDevice();
  CubismDeviceInfo_Metal* deviceInfo = CubismDeviceInfo_Metal::GetDeviceInfo(device);
  deviceInfo->GetShader()->SetSampler(device, renderer->GetAnisotropy(), false);

  CubismShaderSet* shaderSet = _shaderSets[ShaderNames_Copy];
  [renderEncoder setFragmentTexture:texture atIndex:0];
  SetVertexBufferForVerticesAndUvs(drawCommandBuffer, renderEncoder);

  auto& state = StateFor(this);
  id<MTLSamplerState> otherSampler = nil;
  {
    std::lock_guard lock(state.mutex);
    otherSampler = state.other_sampler;
  }

  [renderEncoder setFragmentSamplerState:otherSampler atIndex:0];
  [renderEncoder setDepthStencilState:shaderSet->DepthStencilState];
  drawCommandBuffer->GetCommandDraw()->SetRenderPipelineState(shaderSet->RenderPipelineState);
}

void CubismShader_Metal::SetupShaderProgramForOffscreen(
    CubismCommandBuffer_Metal::DrawCommandBuffer* drawCommandBuffer, id<MTLRenderCommandEncoder> renderEncoder,
    CubismRenderer_Metal* renderer, const CubismModel& model,
    const CubismOffscreenRenderTarget_Metal* offscreen, id<MTLTexture> blendTexture) {
  const csmInt32 offscreenIndex = offscreen->GetOffscreenIndex();
  id<MTLDevice> device = renderer->GetDevice();
  CubismDeviceInfo_Metal* deviceInfo = CubismDeviceInfo_Metal::GetDeviceInfo(device);
  deviceInfo->GetShader()->SetSampler(device, renderer->GetAnisotropy(), false);

  const csmBool masked = renderer->GetClippingContextBufferForOffscreen() != NULL;
  const csmBool invertedMask = model.GetOffscreenInvertedMask(offscreenIndex);
  const csmInt32 offset = (masked ? (invertedMask ? 2 : 1) : 0) + 3;

  const csmBlendMode blendMode = model.GetOffscreenBlendModeType(offscreenIndex);
  const csmInt32 shaderNameBegin = GetShaderNamesBegin(blendMode);
  const bool isBlendMode = (shaderNameBegin != ShaderNames_Normal &&
                            shaderNameBegin != ShaderNames_Add &&
                            shaderNameBegin != ShaderNames_Mult);

  auto& state = StateFor(this);
  CubismShaderSet* shaderSet = EnsureShaderSetReady<CubismShaderSet, ShaderProgram>(
      state, _shaderSets, shaderNameBegin + offset, offset, blendMode, isBlendMode, device,
      [this](id<MTLDevice> dev, ShaderProgram* prog, int mode) { return MakeRenderPipelineState(dev, prog, mode); });

  [renderEncoder setFragmentTexture:offscreen->GetRenderTarget()->GetColorBuffer() atIndex:0];

  CubismShaderUniforms shaderUniforms;
  if (masked) {
    id<MTLTexture> tex = renderer->GetOffscreenMaskBuffer(renderer->GetClippingContextBufferForOffscreen()->_bufferIndex)->GetColorBuffer();
    [renderEncoder setFragmentTexture:tex atIndex:1];
    SetColorChannel(shaderUniforms, renderer->GetClippingContextBufferForOffscreen());
    CubismMatrix44 mat = renderer->GetClippingContextBufferForOffscreen()->_matrixForDraw;
    shaderUniforms.clipMatrix = ConvertCubismMatrix44IntoSimdFloat4x4(mat);
  }
  if (isBlendMode) {
    [renderEncoder setFragmentTexture:blendTexture atIndex:(masked ? 2 : 1)];
  }

  CubismMatrix44 mvp;
  mvp.LoadIdentity();
  shaderUniforms.matrix = ConvertCubismMatrix44IntoSimdFloat4x4(mvp);

  const csmFloat32 offscreenOpacity = model.GetOffscreenOpacity(offscreenIndex);
  CubismRenderer::CubismTextureColor baseColor(offscreenOpacity, offscreenOpacity, offscreenOpacity, offscreenOpacity);
  const CubismModelMultiplyAndScreenColor& overrideColor = model.GetOverrideMultiplyAndScreenColor();
  const CubismRenderer::CubismTextureColor multiplyColor = overrideColor.GetOffscreenMultiplyColor(offscreenIndex);
  const CubismRenderer::CubismTextureColor screenColor = overrideColor.GetOffscreenScreenColor(offscreenIndex);

  shaderUniforms.baseColor = (vector_float4){baseColor.R, baseColor.G, baseColor.B, baseColor.A};
  shaderUniforms.multiplyColor = (vector_float4){multiplyColor.R, multiplyColor.G, multiplyColor.B, multiplyColor.A};
  shaderUniforms.screenColor = (vector_float4){screenColor.R, screenColor.G, screenColor.B, screenColor.A};

  id<MTLSamplerState> otherSampler = nil;
  {
    std::lock_guard lock(state.mutex);
    otherSampler = state.other_sampler;
  }

  [renderEncoder setVertexBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentBytes:&shaderUniforms length:sizeof(CubismShaderUniforms) atIndex:MetalVertexInputIndexUniforms];
  [renderEncoder setFragmentSamplerState:otherSampler atIndex:0];
  [renderEncoder setFragmentSamplerState:otherSampler atIndex:1];
  [renderEncoder setDepthStencilState:shaderSet->DepthStencilState];
  drawCommandBuffer->GetCommandDraw()->SetRenderPipelineState(shaderSet->RenderPipelineState);
}

CubismShader_Metal::ShaderProgram* CubismShader_Metal::LoadShaderProgram(
    const csmChar* vertShaderSrc, const csmChar* fragShaderSrc, id<MTLLibrary> shaderLib) {
  auto* program = new ShaderProgram;
  NSString* vertStr = [NSString stringWithCString:vertShaderSrc encoding:NSUTF8StringEncoding];
  program->vertexFunction = [shaderLib newFunctionWithName:vertStr];
  if (!program->vertexFunction) {
    delete program;
    return nil;
  }
  NSString* fragStr = [NSString stringWithCString:fragShaderSrc encoding:NSUTF8StringEncoding];
  program->fragmentFunction = [shaderLib newFunctionWithName:fragStr];
  if (!program->fragmentFunction) {
    [program->vertexFunction release];
    delete program;
    return nil;
  }
  return program;
}

CubismShader_Metal::ShaderProgram* CubismShader_Metal::LoadShaderProgram(
    const csmString& vertShaderSrc, const csmString& fragShaderSrc,
    id<MTLLibrary> vertShaderLib, id<MTLLibrary> fragShaderLib) {
  auto* program = new ShaderProgram;
  NSString* vertStr = [NSString stringWithCString:vertShaderSrc.GetRawString() encoding:NSUTF8StringEncoding];
  program->vertexFunction = [vertShaderLib newFunctionWithName:vertStr];
  if (!program->vertexFunction) {
    delete program;
    return nil;
  }
  NSString* fragStr = [NSString stringWithCString:fragShaderSrc.GetRawString() encoding:NSUTF8StringEncoding];
  program->fragmentFunction = [fragShaderLib newFunctionWithName:fragStr];
  if (!program->fragmentFunction) {
    [program->vertexFunction release];
    delete program;
    return nil;
  }
  return program;
}

CubismShader_Metal::ShaderProgram* CubismShader_Metal::LoadShaderProgramFromFile(
    const csmString&, const csmString&, const csmString&, const csmString&, id<MTLDevice>) {
  return nil;
}

id<MTLRenderPipelineState> CubismShader_Metal::MakeRenderPipelineState(
    id<MTLDevice> device, ShaderProgram* shaderProgram, int blendMode) {
  MTLRenderPipelineDescriptor* desc = [[[MTLRenderPipelineDescriptor alloc] init] autorelease];
  NSError* error = nil;
  desc.vertexFunction = shaderProgram->vertexFunction;
  desc.fragmentFunction = shaderProgram->fragmentFunction;
  desc.colorAttachments[0].blendingEnabled = true;
  desc.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
  desc.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
  desc.colorAttachments[0].writeMask = MTLColorWriteMaskAll;
  desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
  desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;

  switch (blendMode) {
    default:
      desc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorZero;
      desc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorZero;
      break;
    case CubismRenderer::CubismBlendMode_Mask:
      desc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorZero;
      desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceColor;
      desc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
      desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      break;
    case CubismRenderer::CubismBlendMode_Normal:
      desc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      desc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      break;
    case CubismRenderer::CubismBlendMode_Additive:
      desc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
      desc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
      desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
      break;
    case CubismRenderer::CubismBlendMode_Multiplicative:
      desc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorDestinationColor;
      desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      desc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
      desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
      break;
  }

  id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:desc error:&error];
  if (!pso) {
    NSLog(@"ERROR: Failed to create Cubism Metal render pipeline state: %@", error);
  }
  return pso;
}

id<MTLDepthStencilState> CubismShader_Metal::MakeDepthStencilState(id<MTLDevice> device) {
  MTLDepthStencilDescriptor* desc = [[[MTLDepthStencilDescriptor alloc] init] autorelease];
  desc.depthCompareFunction = MTLCompareFunctionAlways;
  desc.depthWriteEnabled = YES;
  return [device newDepthStencilStateWithDescriptor:desc];
}

id<MTLSamplerState> CubismShader_Metal::MakeDrawableSamplerState(id<MTLDevice> device, const csmFloat32 anisotropy) {
  MTLSamplerDescriptor* desc = [[[MTLSamplerDescriptor alloc] init] autorelease];
  desc.rAddressMode = MTLSamplerAddressModeRepeat;
  desc.sAddressMode = MTLSamplerAddressModeRepeat;
  desc.tAddressMode = MTLSamplerAddressModeRepeat;
  desc.minFilter = MTLSamplerMinMagFilterLinear;
  desc.magFilter = MTLSamplerMinMagFilterLinear;
  desc.mipFilter = MTLSamplerMipFilterLinear;
  if (anisotropy >= 1.0f) desc.maxAnisotropy = anisotropy;
  return [device newSamplerStateWithDescriptor:desc];
}

id<MTLSamplerState> CubismShader_Metal::MakeOtherSamplerState(id<MTLDevice> device, const csmFloat32 anisotropy) {
  MTLSamplerDescriptor* desc = [[[MTLSamplerDescriptor alloc] init] autorelease];
  desc.rAddressMode = MTLSamplerAddressModeRepeat;
  desc.sAddressMode = MTLSamplerAddressModeRepeat;
  desc.tAddressMode = MTLSamplerAddressModeRepeat;
  desc.minFilter = MTLSamplerMinMagFilterNearest;
  desc.magFilter = MTLSamplerMinMagFilterNearest;
  desc.mipFilter = MTLSamplerMipFilterNotMipmapped;
  if (anisotropy >= 1.0f) desc.maxAnisotropy = anisotropy;
  return [device newSamplerStateWithDescriptor:desc];
}

void CubismShader_Metal::InitializeSampler(id<MTLDevice> device, csmFloat32 anisotropy, const csmBool useDrawable) {
  SetSampler(device, anisotropy, useDrawable);
}

void CubismShader_Metal::ReleaseSampler() {}

}}}}
