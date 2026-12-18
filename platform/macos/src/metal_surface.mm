#include "native/native_model.h"

#include <huxerui/macos/external_texture.h>
#include <Rendering/Metal/CubismRenderer_Metal.hpp>

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace huxerui::live2d::detail {
namespace {

using Mailbox = huxerui::macos::MetalTexture;
using Renderer = cubism::Rendering::CubismRenderer_Metal;

struct Context {
  ~Context() {
    @autoreleasepool {
      if (device) cubism::Rendering::CubismDeviceInfo_Metal::ReleaseAllDeviceInfo();
    }
  }

  std::mutex device_mutex;
  WorkerSequence preparation;
  bool prepared = false;
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
};

std::shared_ptr<Context> AcquireContext(const std::shared_ptr<void>& runtime) {
  std::lock_guard lock(CubismLifecycleMutex());
  auto& shared = CubismGraphicsContext(runtime);
  if (!shared) shared = std::make_shared<Context>();
  return std::static_pointer_cast<Context>(shared);
}

void EnsurePreparedLocked(Context& context) {
  if (context.prepared) return;
  if (!context.device) {
    context.device = MTLCreateSystemDefaultDevice();
    if (!context.device) throw std::runtime_error("No Metal device is available");
  }
  if (!context.queue) {
    context.queue = [context.device newCommandQueue];
    if (!context.queue) throw std::runtime_error("Cannot create a Metal command queue");
  }
  auto* device_info = cubism::Rendering::CubismDeviceInfo_Metal::GetDeviceInfo(context.device);
  if (!device_info || !device_info->GetShader()) {
    cubism::Rendering::CubismDeviceInfo_Metal::ReleaseDeviceInfo(context.device);
    throw std::runtime_error("Cannot initialize embedded Cubism Metal shaders");
  }
  context.prepared = true;
}

class MetalSurface final : public PlatformSurface {
public:
  MetalSurface(const AssetImpl& asset, NativeModel& model, SessionMode mode)
      : context_(AcquireContext(asset.runtime)),
        model_(model),
        mailbox_(mode == SessionMode::ExternalTexture ? std::make_shared<Mailbox>(asset.info.canvas) : nullptr) {
    @autoreleasepool {
      {
        std::lock_guard lock(context_->device_mutex);
        EnsurePreparedLocked(*context_);
      }

      NSMutableArray<id<MTLTexture>>* textures = [NSMutableArray array];
      for (const auto& decoded : asset.images) {
        auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
            width:decoded.width height:decoded.height mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> texture = [context_->device newTextureWithDescriptor:descriptor];
        if (!texture) throw std::runtime_error("Cannot allocate model texture");
        [texture replaceRegion:MTLRegionMake2D(0, 0, decoded.width, decoded.height) mipmapLevel:0
                     withBytes:decoded.rgba.data() bytesPerRow:static_cast<NSUInteger>(decoded.width) * 4];
        [textures addObject:texture];
      }
      textures_ = textures;

      {
        std::lock_guard lock(context_->device_mutex);
        Renderer::SetConstantSettings(context_->device);
        model_.CreateRenderer(1, 1);
      }

      auto* renderer = model_.GetRenderer<Renderer>();
      renderer->IsPremultipliedAlpha(false);
      for (NSUInteger index = 0; index < textures_.count; ++index) renderer->BindTexture(static_cast<int>(index), textures_[index]);
    }
  }

  ~MetalSurface() override {
    {
      std::lock_guard lock(context_->device_mutex);
      model_.DeleteRenderer();
    }
    if (mailbox_) mailbox_->Finish();
  }

  std::shared_ptr<ExternalTexture> Texture() const noexcept override { return mailbox_; }

  PlaybackError Draw(
      NativeModel& model, int pixel_width, int pixel_height, const Camera2D& camera,
      Color clear_color, bool publish_texture) override {
    @autoreleasepool {
      const NSUInteger width = static_cast<NSUInteger>(pixel_width);
      const NSUInteger height = static_cast<NSUInteger>(pixel_height);
      if (!target_ || !depth_target_ || target_.width != width || target_.height != height) {
        rendered_width_ = 0;
        rendered_height_ = 0;
        auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
            width:width height:height mipmapped:NO];
        descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        descriptor.storageMode = context_->device.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
        target_ = [context_->device newTextureWithDescriptor:descriptor];
        if (!target_) return {PlaybackErrorCode::BackendFailed, "Cannot allocate the Metal render target"};
        auto* depth_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
            width:width height:height mipmapped:NO];
        depth_desc.usage = MTLTextureUsageRenderTarget;
        depth_desc.storageMode = MTLStorageModePrivate;
        depth_target_ = [context_->device newTextureWithDescriptor:depth_desc];
        if (!depth_target_) return {PlaybackErrorCode::BackendFailed, "Cannot allocate the Metal depth target"};
        model.SetRenderTargetSize(static_cast<cubism::csmUint32>(width), static_cast<cubism::csmUint32>(height));
      }

      auto* pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = target_;
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      pass.colorAttachments[0].clearColor = MTLClearColorMake(
          clear_color.red * clear_color.alpha,
          clear_color.green * clear_color.alpha,
          clear_color.blue * clear_color.alpha,
          clear_color.alpha);
      pass.depthAttachment.texture = depth_target_;
      pass.depthAttachment.loadAction = MTLLoadActionClear;
      pass.depthAttachment.storeAction = MTLStoreActionDontCare;
      pass.depthAttachment.clearDepth = 1.0;

      id<MTLCommandBuffer> command = [context_->queue commandBuffer];
      if (!command) return {PlaybackErrorCode::BackendFailed, "Cannot create a Metal command buffer"};

      auto* renderer = model.GetRenderer<Renderer>();
      auto projection = model.Projection({static_cast<float>(pixel_width), static_cast<float>(pixel_height)}, camera);
      renderer->SetMvpMatrix(&projection);
      renderer->SetRenderViewport({0, 0, static_cast<double>(width), static_cast<double>(height), 0, 1});
      renderer->StartFrame(command, pass);
      renderer->DrawModel();

      if (target_.storageMode == MTLStorageModeManaged) {
        id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
        [blit synchronizeResource:target_];
        [blit endEncoding];
      }

      [command commit];
      [command waitUntilCompleted];
      if (command.status == MTLCommandBufferStatusError) {
        return {PlaybackErrorCode::BackendFailed, command.error.localizedDescription.UTF8String};
      }
      rendered_width_ = pixel_width;
      rendered_height_ = pixel_height;

      if (publish_texture && mailbox_) {
        try {
          mailbox_->Publish({target_, Mailbox::Origin::TopLeft, Mailbox::Alpha::Premultiplied});
        } catch (const std::runtime_error& error) {
          return {PlaybackErrorCode::BackendFailed, error.what()};
        }
      }
      return {};
    }
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (!target_ || rendered_width_ <= 0 || rendered_height_ <= 0) {
      return {PlaybackErrorCode::NotReady, "No frame has been rendered yet"};
    }
    ValidatePixelBuffer(rendered_width_, rendered_height_, destination, bytes_per_row);
    const std::size_t row_bytes = static_cast<std::size_t>(rendered_width_) * 4;
    scratch_.resize(row_bytes * static_cast<std::size_t>(rendered_height_));
    @autoreleasepool {
      [target_ getBytes:scratch_.data()
            bytesPerRow:row_bytes
             fromRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(rendered_width_),
                                        static_cast<NSUInteger>(rendered_height_))
            mipmapLevel:0];
    }
    for (int y = 0; y < rendered_height_; ++y) {
      const auto* src = scratch_.data() + static_cast<std::size_t>(y) * row_bytes;
      auto* dst = reinterpret_cast<std::uint8_t*>(destination.data()) + static_cast<std::size_t>(y) * bytes_per_row;
      for (int x = 0; x < rendered_width_; ++x) {
        dst[x * 4 + 0] = src[x * 4 + 2];
        dst[x * 4 + 1] = src[x * 4 + 1];
        dst[x * 4 + 2] = src[x * 4 + 0];
        dst[x * 4 + 3] = src[x * 4 + 3];
      }
    }
    out_width = rendered_width_;
    out_height = rendered_height_;
    return {};
  }

private:
  std::shared_ptr<Context> context_;
  NativeModel& model_;
  std::shared_ptr<Mailbox> mailbox_;
  id<MTLTexture> target_;
  id<MTLTexture> depth_target_;
  NSArray<id<MTLTexture>>* textures_;
  int rendered_width_ = 0;
  int rendered_height_ = 0;
  mutable std::vector<std::uint8_t> scratch_;
};

} // namespace

Task<void> PreparePlatformSurfaceAsync(std::shared_ptr<void> runtime) {
  auto context = AcquireContext(runtime);
  auto lease = std::make_shared<WorkerRuntimeLease>();
  lease->runtime = std::move(runtime);
  co_await context->preparation.Run([lease, context](std::stop_token stop) {
    @autoreleasepool {
      if (stop.stop_requested()) return;
      std::lock_guard lock(context->device_mutex);
      EnsurePreparedLocked(*context);
    }
  });
}

std::unique_ptr<PlatformSurface> CreatePlatformSurface(
    const AssetImpl& asset, NativeModel& model, SessionMode mode) {
  return std::make_unique<MetalSurface>(asset, model, mode);
}

} // namespace huxerui::live2d::detail
