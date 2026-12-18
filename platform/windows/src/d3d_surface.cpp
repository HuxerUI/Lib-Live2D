#include "native/native_model.h"

#include <Rendering/D3D11/CubismRenderer_D3D11.hpp>
#include <huxerui/windows/external_texture.h>
#include <wrl/client.h>

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace huxerui::live2d::detail {
namespace {

using Microsoft::WRL::ComPtr;
using Renderer = cubism::Rendering::CubismRenderer_D3D11;

void Check(HRESULT result, const char* operation) {
  if (FAILED(result)) throw std::runtime_error(operation);
}

struct Device {
  Device() {
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr)) {
      hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
    }
    Check(hr, "Cannot create a D3D11 device");
  }
  std::mutex context_mutex;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
};

std::shared_ptr<Device> AcquireDevice() {
  std::lock_guard lock(CubismLifecycleMutex());
  static std::weak_ptr<Device> shared;
  auto device = shared.lock();
  if (!device) {
    device = std::make_shared<Device>();
    shared = device;
  }
  return device;
}

class D3dSurface final : public PlatformSurface {
public:
  D3dSurface(const AssetImpl& asset, NativeModel& model, SessionMode mode)
      : device_(AcquireDevice()), model_(model) {
    if (mode == SessionMode::ExternalTexture) {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
      throw std::runtime_error("D3D11 ExternalTexture is unavailable on Windows 7 compatibility builds; use PixelsOnly");
#else
      mailbox_ = std::make_shared<windows::D3D11Texture>(asset.info.canvas);
#endif
    }
    std::lock_guard lock(device_->context_mutex);
    std::vector<ComPtr<ID3D11ShaderResourceView>> textures;
    for (const auto& image : asset.images) {
      D3D11_TEXTURE2D_DESC descriptor{};
      descriptor.Width = static_cast<UINT>(image.width);
      descriptor.Height = static_cast<UINT>(image.height);
      descriptor.MipLevels = descriptor.ArraySize = 1;
      descriptor.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      descriptor.SampleDesc.Count = 1;
      descriptor.Usage = D3D11_USAGE_IMMUTABLE;
      descriptor.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const D3D11_SUBRESOURCE_DATA data{image.rgba.data(), static_cast<UINT>(image.width * 4), 0};
      ComPtr<ID3D11Texture2D> texture;
      Check(device_->device->CreateTexture2D(&descriptor, &data, &texture), "Cannot upload a model texture to D3D11");
      ComPtr<ID3D11ShaderResourceView> view;
      Check(device_->device->CreateShaderResourceView(texture.Get(), nullptr, &view), "Cannot create a D3D11 texture view");
      textures.push_back(std::move(view));
    }
    textures_ = std::move(textures);
    Renderer::SetConstantSettings(1, device_->device.Get());
    model_.CreateRenderer(1, 1);
    auto* shaders = cubism::Rendering::CubismDeviceInfo_D3D11::GetDeviceInfo(device_->device.Get())->GetShader();
    for (cubism::csmUint32 index = 0; index < cubism::ShaderNames_Max; ++index) {
      if (!shaders->GetVertexShader(index) || !shaders->GetPixelShader(index)) {
        model_.DeleteRenderer();
        if (device_.use_count() == 1) cubism::Rendering::CubismDeviceInfo_D3D11::ReleaseAllDeviceInfo();
        throw std::runtime_error("Cannot initialize Cubism D3D11 shaders");
      }
    }
    auto* renderer = model_.GetRenderer<Renderer>();
    renderer->IsPremultipliedAlpha(false);
    for (std::size_t index = 0; index < textures_.size(); ++index) {
      renderer->BindTexture(static_cast<int>(index), textures_[index].Get());
    }
  }

  ~D3dSurface() override {
    {
      std::lock_guard lock(device_->context_mutex);
      model_.DeleteRenderer();
      if (device_.use_count() == 1) cubism::Rendering::CubismDeviceInfo_D3D11::ReleaseAllDeviceInfo();
    }
#if !defined(HUXERUI_WINDOWS_7_COMPAT)
    if (mailbox_) mailbox_->Finish();
#endif
  }

  std::shared_ptr<ExternalTexture> Texture() const noexcept override {
#if !defined(HUXERUI_WINDOWS_7_COMPAT)
    return mailbox_;
#else
    return nullptr;
#endif
  }

  PlaybackError Draw(
      NativeModel& model, int pixel_width, int pixel_height, const Camera2D& camera,
      Color clear_color, bool publish_texture) override {
    try {
      std::lock_guard lock(device_->context_mutex);
      const UINT width = static_cast<UINT>(pixel_width);
      const UINT height = static_cast<UINT>(pixel_height);
      if (rendered_width_ != pixel_width || rendered_height_ != pixel_height || !target_) {
        rendered_width_ = 0;
        rendered_height_ = 0;
        D3D11_TEXTURE2D_DESC descriptor{};
        descriptor.Width = width;
        descriptor.Height = height;
        descriptor.MipLevels = descriptor.ArraySize = 1;
        descriptor.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        descriptor.SampleDesc.Count = 1;
        descriptor.Usage = D3D11_USAGE_DEFAULT;
        descriptor.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> target;
        ComPtr<ID3D11RenderTargetView> view;
        Check(device_->device->CreateTexture2D(&descriptor, nullptr, &target), "Cannot allocate D3D11 render target");
        Check(device_->device->CreateRenderTargetView(target.Get(), nullptr, &view), "Cannot create D3D11 target view");
        target_ = std::move(target);
        view_ = std::move(view);
        staging_.Reset();
        model.SetRenderTargetSize(width, height);
      }

      const float clear_rgba[]{
          clear_color.red * clear_color.alpha,
          clear_color.green * clear_color.alpha,
          clear_color.blue * clear_color.alpha,
          clear_color.alpha};
      auto* context = device_->context.Get();
      auto* view = view_.Get();
      context->OMSetRenderTargets(1, &view, nullptr);
      context->ClearRenderTargetView(view, clear_rgba);
      const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
      context->RSSetViewports(1, &viewport);
      auto* renderer = model.GetRenderer<Renderer>();
      renderer->StartFrame(context);
      auto projection = model.Projection({static_cast<float>(pixel_width), static_cast<float>(pixel_height)}, camera);
      renderer->SetMvpMatrix(&projection);
      renderer->DrawModel();
      renderer->EndFrame();
      Check(device_->device->GetDeviceRemovedReason(), "The D3D11 device was lost");
      rendered_width_ = pixel_width;
      rendered_height_ = pixel_height;

#if !defined(HUXERUI_WINDOWS_7_COMPAT)
      if (publish_texture && mailbox_) {
        mailbox_->Publish({target_.Get(), windows::D3D11Texture::Alpha::Premultiplied});
      }
#else
      (void)publish_texture;
#endif
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (!target_ || rendered_width_ <= 0 || rendered_height_ <= 0) {
      return {PlaybackErrorCode::NotReady, "No frame has been rendered yet"};
    }
    ValidatePixelBuffer(rendered_width_, rendered_height_, destination, bytes_per_row);
    try {
      std::lock_guard lock(device_->context_mutex);
      if (!staging_) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(rendered_width_);
        desc.Height = static_cast<UINT>(rendered_height_);
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Check(device_->device->CreateTexture2D(&desc, nullptr, &staging_), "Cannot allocate D3D11 staging texture");
      }
      auto* context = device_->context.Get();
      context->CopyResource(staging_.Get(), target_.Get());
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Check(context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Cannot map D3D11 staging texture");
      for (int y = 0; y < rendered_height_; ++y) {
        const auto* src = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
        auto* dst = reinterpret_cast<std::uint8_t*>(destination.data()) + static_cast<std::size_t>(y) * bytes_per_row;
        for (int x = 0; x < rendered_width_; ++x) {
          dst[x * 4 + 0] = src[x * 4 + 2];
          dst[x * 4 + 1] = src[x * 4 + 1];
          dst[x * 4 + 2] = src[x * 4 + 0];
          dst[x * 4 + 3] = src[x * 4 + 3];
        }
      }
      context->Unmap(staging_.Get(), 0);
      out_width = rendered_width_;
      out_height = rendered_height_;
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

private:
  std::shared_ptr<Device> device_;
  NativeModel& model_;
#if !defined(HUXERUI_WINDOWS_7_COMPAT)
  std::shared_ptr<windows::D3D11Texture> mailbox_;
#endif
  std::vector<ComPtr<ID3D11ShaderResourceView>> textures_;
  ComPtr<ID3D11Texture2D> target_;
  ComPtr<ID3D11RenderTargetView> view_;
  mutable ComPtr<ID3D11Texture2D> staging_;
  int rendered_width_ = 0;
  int rendered_height_ = 0;
};

} // namespace

std::unique_ptr<PlatformSurface> CreatePlatformSurface(
    const AssetImpl& asset, NativeModel& model, SessionMode mode) {
  return std::make_unique<D3dSurface>(asset, model, mode);
}

} // namespace huxerui::live2d::detail
