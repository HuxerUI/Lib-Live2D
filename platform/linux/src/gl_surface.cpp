#include "native/native_model.h"

#include <Rendering/OpenGL/CubismRenderer_OpenGLES2.hpp>
#include <gdk/gdk.h>
#include <huxerui/linux/external_texture.h>

#if defined(LIVE2D_LINUX_HEADLESS_EGL)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace huxerui::live2d::detail {
namespace {

using Renderer = cubism::Rendering::CubismRenderer_OpenGLES2;
using Mailbox = huxerui::linux::GlTexture;

void ConfigureTexture() {
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

class GdkContext {
public:
  GdkContext() {
    auto* display = gdk_display_get_default();
    if (!display) throw std::runtime_error("No GDK display is available (use SessionMode::PixelsOnly for headless Linux)");
    GError* error = nullptr;
    context = gdk_display_create_gl_context(display, &error);
    if (context) {
      gdk_gl_context_set_use_es(context, false);
      gdk_gl_context_set_required_version(context, 3, 2);
    }
    if (!context || !gdk_gl_context_realize(context, &error)) {
      const std::string message = error ? error->message : "Cannot create a GDK GL context";
      if (error) g_error_free(error);
      if (context) g_object_unref(context);
      throw std::runtime_error(message);
    }
  }
  ~GdkContext();
  GdkGLContext* context = nullptr;
  bool glew_ready = false;
};

#if defined(LIVE2D_LINUX_HEADLESS_EGL)
class HeadlessEglContext;
#endif

struct LinuxGraphicsContext {
  std::shared_ptr<GdkContext> gdk;
#if defined(LIVE2D_LINUX_HEADLESS_EGL)
  std::shared_ptr<HeadlessEglContext> egl;
#endif
};

std::shared_ptr<LinuxGraphicsContext> AcquireLinuxGraphicsContext(const std::shared_ptr<void>& runtime) {
  auto& shared = CubismGraphicsContext(runtime);
  if (!shared) shared = std::make_shared<LinuxGraphicsContext>();
  return std::static_pointer_cast<LinuxGraphicsContext>(shared);
}

class CurrentGdkContext {
public:
  explicit CurrentGdkContext(GdkContext& context) : previous_(gdk_gl_context_get_current()) {
    if (previous_) g_object_ref(previous_);
    gdk_gl_context_make_current(context.context);
    if (gdk_gl_context_get_current() != context.context) throw std::runtime_error("Cannot make GDK GL context current");
    if (!context.glew_ready) {
      glewExperimental = GL_TRUE;
      if (glewInit() != GLEW_OK) throw std::runtime_error("Cannot initialize OpenGL functions");
      while (glGetError() != GL_NO_ERROR) {}
      context.glew_ready = true;
    }
  }
  ~CurrentGdkContext() {
    if (previous_) {
      gdk_gl_context_make_current(previous_);
      g_object_unref(previous_);
    } else {
      gdk_gl_context_clear_current();
    }
  }

private:
  GdkGLContext* previous_;
};

GdkContext::~GdkContext() {
  try {
    CurrentGdkContext current(*this);
    Renderer::StaticRelease();
  } catch (...) {}
  g_object_unref(context);
}

std::shared_ptr<GdkContext> AcquireGdkContext(const std::shared_ptr<void>& runtime) {
  std::lock_guard lock(CubismLifecycleMutex());
  auto graphics = AcquireLinuxGraphicsContext(runtime);
  if (!graphics->gdk) graphics->gdk = std::make_shared<GdkContext>();
  return graphics->gdk;
}

class GdkGlSurface final : public PlatformSurface {
public:
  GdkGlSurface(const AssetImpl& asset, NativeModel& model, SessionMode mode)
      : context_(AcquireGdkContext(asset.runtime)),
        model_(model),
        mailbox_(mode == SessionMode::ExternalTexture ? std::make_shared<Mailbox>(asset.info.canvas) : nullptr) {
    CurrentGdkContext current(*context_);
    try {
      model_.CreateRenderer(1, 1);
      auto* renderer = model_.GetRenderer<Renderer>();
      renderer->IsPremultipliedAlpha(false);
      textures_.resize(asset.manifest.textures.size());
      glGenTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
      for (std::size_t index = 0; index < textures_.size(); ++index) {
        const auto& decoded = asset.images.at(index);
        glBindTexture(GL_TEXTURE_2D, textures_[index]);
        ConfigureTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, decoded.width, decoded.height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, decoded.rgba.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        renderer->BindTexture(static_cast<int>(index), textures_[index]);
      }
      glGenTextures(1, &target_);
      glGenFramebuffers(1, &framebuffer_);
      glGenVertexArrays(1, &vertex_array_);
      if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Cannot upload model textures to OpenGL");
    } catch (...) {
      Release();
      throw;
    }
  }

  ~GdkGlSurface() override {
    try {
      CurrentGdkContext current(*context_);
      Release();
    } catch (...) {}
    if (mailbox_) mailbox_->Finish();
  }

  std::shared_ptr<ExternalTexture> Texture() const noexcept override { return mailbox_; }

  PlaybackError Draw(
      NativeModel& model, int pixel_width, int pixel_height, const Camera2D& camera,
      Color clear_color, bool publish_texture) override {
    try {
      CurrentGdkContext current(*context_);
      glBindVertexArray(vertex_array_);
      glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
      if (rendered_width_ != pixel_width || rendered_height_ != pixel_height) {
        rendered_width_ = 0;
        rendered_height_ = 0;
        glBindTexture(GL_TEXTURE_2D, target_);
        ConfigureTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pixel_width, pixel_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
          return {PlaybackErrorCode::BackendFailed, "Incomplete OpenGL framebuffer"};
        }
        model.SetRenderTargetSize(static_cast<cubism::csmUint32>(pixel_width),
                                  static_cast<cubism::csmUint32>(pixel_height));
      }
      glViewport(0, 0, pixel_width, pixel_height);
      glDisable(GL_SCISSOR_TEST);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(clear_color.red * clear_color.alpha, clear_color.green * clear_color.alpha,
                   clear_color.blue * clear_color.alpha, clear_color.alpha);
      glClear(GL_COLOR_BUFFER_BIT);
      auto projection = model.Projection({static_cast<float>(pixel_width), static_cast<float>(pixel_height)}, camera);
      auto* renderer = model.GetRenderer<Renderer>();
      renderer->SetMvpMatrix(&projection);
      renderer->DrawModel();
      if (glGetError() != GL_NO_ERROR) return {PlaybackErrorCode::BackendFailed, "OpenGL rendering failed"};
      rendered_width_ = pixel_width;
      rendered_height_ = pixel_height;
      if (publish_texture && mailbox_) {
        mailbox_->PublishCurrent({.texture_name = target_, .pixel_width = pixel_width, .pixel_height = pixel_height,
                                  .origin = Mailbox::Origin::BottomLeft, .alpha = Mailbox::Alpha::Premultiplied});
      }
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (rendered_width_ <= 0 || rendered_height_ <= 0) {
      return {PlaybackErrorCode::NotReady, "No frame has been rendered yet"};
    }
    ValidatePixelBuffer(rendered_width_, rendered_height_, destination, bytes_per_row);
    try {
      CurrentGdkContext current(*context_);
      const std::size_t row_bytes = static_cast<std::size_t>(rendered_width_) * 4;
      scratch_.resize(row_bytes * static_cast<std::size_t>(rendered_height_));
      glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
      glPixelStorei(GL_PACK_ALIGNMENT, 1);
      glReadPixels(0, 0, rendered_width_, rendered_height_, GL_RGBA, GL_UNSIGNED_BYTE, scratch_.data());
      if (glGetError() != GL_NO_ERROR) return {PlaybackErrorCode::BackendFailed, "OpenGL pixel readback failed"};
      for (int y = 0; y < rendered_height_; ++y) {
        const int src_y = rendered_height_ - 1 - y;
        std::memcpy(destination.data() + static_cast<std::size_t>(y) * bytes_per_row,
                    scratch_.data() + static_cast<std::size_t>(src_y) * row_bytes, row_bytes);
      }
      out_width = rendered_width_;
      out_height = rendered_height_;
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

private:
  void Release() {
    model_.DeleteRenderer();
    if (!textures_.empty()) glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
    if (target_) glDeleteTextures(1, &target_);
    if (framebuffer_) glDeleteFramebuffers(1, &framebuffer_);
    if (vertex_array_) glDeleteVertexArrays(1, &vertex_array_);
  }

  std::shared_ptr<GdkContext> context_;
  NativeModel& model_;
  std::shared_ptr<Mailbox> mailbox_;
  std::vector<GLuint> textures_;
  GLuint target_ = 0;
  GLuint framebuffer_ = 0;
  GLuint vertex_array_ = 0;
  int rendered_width_ = 0;
  int rendered_height_ = 0;
  mutable std::vector<std::uint8_t> scratch_;
};

#if defined(LIVE2D_LINUX_HEADLESS_EGL)
class HeadlessEglContext {
public:
  HeadlessEglContext() {
    auto get_platform_display =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
#if defined(EGL_PLATFORM_SURFACELESS_MESA)
    if (get_platform_display) {
      display = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    }
#endif
    if (display == EGL_NO_DISPLAY) display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr)) {
      throw std::runtime_error("Cannot initialize headless EGL display");
    }
    auto fail = [&](const char* msg) {
      if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
      if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
      eglTerminate(display);
      display = EGL_NO_DISPLAY;
      throw std::runtime_error(msg);
    };
    if (!eglBindAPI(EGL_OPENGL_API)) fail("Cannot bind desktop OpenGL API on headless EGL");
    const EGLint config_attrs[]{
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE};
    EGLConfig config{};
    EGLint count = 0;
    if (!eglChooseConfig(display, config_attrs, &config, 1, &count) || count < 1) {
      fail("No compatible headless EGL configuration");
    }
    const EGLint pbuffer_attrs[]{EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    surface = eglCreatePbufferSurface(display, config, pbuffer_attrs);
    const EGLint ctx_attrs[]{
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 2,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE};
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (context == EGL_NO_CONTEXT) {
      fail("Cannot create headless EGL OpenGL 3.2 context");
    }
  }

  ~HeadlessEglContext();

  std::mutex egl_mutex;
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;
  bool glew_ready = false;
};

class CurrentHeadlessEgl {
public:
  explicit CurrentHeadlessEgl(HeadlessEglContext& ctx)
      : lock_(ctx.egl_mutex),
        producer_(ctx.display),
        prev_display_(eglGetCurrentDisplay()),
        prev_context_(eglGetCurrentContext()),
        prev_draw_(eglGetCurrentSurface(EGL_DRAW)),
        prev_read_(eglGetCurrentSurface(EGL_READ)) {
    if (!eglMakeCurrent(ctx.display, ctx.surface, ctx.surface, ctx.context)) {
      throw std::runtime_error("Cannot make headless EGL context current");
    }
    if (!ctx.glew_ready) {
      glewExperimental = GL_TRUE;
      if (glewInit() != GLEW_OK) throw std::runtime_error("Cannot initialize OpenGL functions on headless EGL");
      while (glGetError() != GL_NO_ERROR) {}
      ctx.glew_ready = true;
    }
  }

  ~CurrentHeadlessEgl() {
    if (prev_display_ != EGL_NO_DISPLAY) eglMakeCurrent(prev_display_, prev_draw_, prev_read_, prev_context_);
    else eglMakeCurrent(producer_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }

private:
  std::unique_lock<std::mutex> lock_;
  EGLDisplay producer_, prev_display_;
  EGLContext prev_context_;
  EGLSurface prev_draw_, prev_read_;
};

HeadlessEglContext::~HeadlessEglContext() {
  try {
    CurrentHeadlessEgl current(*this);
    Renderer::StaticRelease();
  } catch (...) {}
  if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
  if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
  if (display != EGL_NO_DISPLAY) eglTerminate(display);
}

std::shared_ptr<HeadlessEglContext> AcquireHeadlessEgl(const std::shared_ptr<void>& runtime) {
  std::lock_guard lock(CubismLifecycleMutex());
  auto graphics = AcquireLinuxGraphicsContext(runtime);
  if (!graphics->egl) graphics->egl = std::make_shared<HeadlessEglContext>();
  return graphics->egl;
}

class EglHeadlessSurface final : public PlatformSurface {
public:
  EglHeadlessSurface(const AssetImpl& asset, NativeModel& model)
      : context_(AcquireHeadlessEgl(asset.runtime)), model_(model) {
    CurrentHeadlessEgl current(*context_);
    try {
      model_.CreateRenderer(1, 1);
      auto* renderer = model_.GetRenderer<Renderer>();
      renderer->IsPremultipliedAlpha(false);
      textures_.resize(asset.manifest.textures.size());
      glGenTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
      for (std::size_t index = 0; index < textures_.size(); ++index) {
        const auto& decoded = asset.images.at(index);
        glBindTexture(GL_TEXTURE_2D, textures_[index]);
        ConfigureTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, decoded.width, decoded.height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, decoded.rgba.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        renderer->BindTexture(static_cast<int>(index), textures_[index]);
      }
      glGenTextures(1, &target_);
      glGenFramebuffers(1, &framebuffer_);
      glGenVertexArrays(1, &vertex_array_);
      if (glGetError() != GL_NO_ERROR) throw std::runtime_error("Cannot upload model textures to headless EGL");
    } catch (...) {
      Release();
      throw;
    }
  }

  ~EglHeadlessSurface() override {
    try {
      CurrentHeadlessEgl current(*context_);
      Release();
    } catch (...) {}
  }

  std::shared_ptr<ExternalTexture> Texture() const noexcept override { return nullptr; }

  PlaybackError Draw(
      NativeModel& model, int pixel_width, int pixel_height, const Camera2D& camera,
      Color clear_color, bool) override {
    try {
      CurrentHeadlessEgl current(*context_);
      glBindVertexArray(vertex_array_);
      glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
      if (rendered_width_ != pixel_width || rendered_height_ != pixel_height) {
        rendered_width_ = 0;
        rendered_height_ = 0;
        glBindTexture(GL_TEXTURE_2D, target_);
        ConfigureTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, pixel_width, pixel_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
          return {PlaybackErrorCode::BackendFailed, "Incomplete headless OpenGL framebuffer"};
        }
        model.SetRenderTargetSize(static_cast<cubism::csmUint32>(pixel_width),
                                  static_cast<cubism::csmUint32>(pixel_height));
      }
      glViewport(0, 0, pixel_width, pixel_height);
      glDisable(GL_SCISSOR_TEST);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(clear_color.red * clear_color.alpha, clear_color.green * clear_color.alpha,
                   clear_color.blue * clear_color.alpha, clear_color.alpha);
      glClear(GL_COLOR_BUFFER_BIT);
      auto projection = model.Projection({static_cast<float>(pixel_width), static_cast<float>(pixel_height)}, camera);
      auto* renderer = model.GetRenderer<Renderer>();
      renderer->SetMvpMatrix(&projection);
      renderer->DrawModel();
      if (glGetError() != GL_NO_ERROR) return {PlaybackErrorCode::BackendFailed, "Headless OpenGL rendering failed"};
      rendered_width_ = pixel_width;
      rendered_height_ = pixel_height;
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

  PlaybackError ReadPixelsInto(
      std::span<std::byte> destination, std::size_t bytes_per_row, int& out_width, int& out_height) const override {
    if (rendered_width_ <= 0 || rendered_height_ <= 0) {
      return {PlaybackErrorCode::NotReady, "No frame has been rendered yet"};
    }
    ValidatePixelBuffer(rendered_width_, rendered_height_, destination, bytes_per_row);
    try {
      CurrentHeadlessEgl current(*context_);
      const std::size_t row_bytes = static_cast<std::size_t>(rendered_width_) * 4;
      scratch_.resize(row_bytes * static_cast<std::size_t>(rendered_height_));
      glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
      glPixelStorei(GL_PACK_ALIGNMENT, 1);
      glReadPixels(0, 0, rendered_width_, rendered_height_, GL_RGBA, GL_UNSIGNED_BYTE, scratch_.data());
      if (glGetError() != GL_NO_ERROR) return {PlaybackErrorCode::BackendFailed, "Headless OpenGL readback failed"};
      for (int y = 0; y < rendered_height_; ++y) {
        const int src_y = rendered_height_ - 1 - y;
        std::memcpy(destination.data() + static_cast<std::size_t>(y) * bytes_per_row,
                    scratch_.data() + static_cast<std::size_t>(src_y) * row_bytes, row_bytes);
      }
      out_width = rendered_width_;
      out_height = rendered_height_;
      return {};
    } catch (const std::runtime_error& error) {
      return {PlaybackErrorCode::BackendFailed, error.what()};
    }
  }

private:
  void Release() {
    model_.DeleteRenderer();
    if (!textures_.empty()) glDeleteTextures(static_cast<GLsizei>(textures_.size()), textures_.data());
    if (target_) glDeleteTextures(1, &target_);
    if (framebuffer_) glDeleteFramebuffers(1, &framebuffer_);
    if (vertex_array_) glDeleteVertexArrays(1, &vertex_array_);
  }

  std::shared_ptr<HeadlessEglContext> context_;
  NativeModel& model_;
  std::vector<GLuint> textures_;
  GLuint target_ = 0;
  GLuint framebuffer_ = 0;
  GLuint vertex_array_ = 0;
  int rendered_width_ = 0;
  int rendered_height_ = 0;
  mutable std::vector<std::uint8_t> scratch_;
};
#endif

} // namespace

Task<void> PreparePlatformSurfaceAsync(std::shared_ptr<void>) {
  // GDK GL context creation and activation stay on the GTK main thread; contexts are reused via CubismGraphicsContext.
  co_return;
}

std::unique_ptr<PlatformSurface> CreatePlatformSurface(
    const AssetImpl& asset, NativeModel& model, SessionMode mode) {
#if defined(LIVE2D_LINUX_HEADLESS_EGL)
  if (mode == SessionMode::PixelsOnly) {
    try {
      return std::make_unique<EglHeadlessSurface>(asset, model);
    } catch (const std::runtime_error&) {
      if (gdk_display_get_default()) return std::make_unique<GdkGlSurface>(asset, model, mode);
      throw;
    }
  }
#endif
  return std::make_unique<GdkGlSurface>(asset, model, mode);
}

} // namespace huxerui::live2d::detail
