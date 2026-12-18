#include "model_internal.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace huxerui::live2d {
namespace {

struct SessionCell {
  ModelAsset asset;
  SessionMode mode = SessionMode::ExternalTexture;
  std::uint64_t blink_seed = 0;
  ModelSession session;
};

struct ViewOutput {
  ModelSession session;
  std::shared_ptr<ExternalTexture> texture;
  bool operator==(const ViewOutput&) const = default;
};

struct Host {
  class Extension;
  ModelSession session;
  ModelViewOptions options;
  State<ViewOutput> output;
  State<std::uint64_t> notification;
  TaskScope tasks;
  EventEmitter events;
  std::uint64_t revision;
};

class Host::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const Host& host)
      : output_(host.output), notification_(host.notification), tasks_(host.tasks) {
    Update(node, host);
  }

  ~Extension() override { DetachDriver(); }

  void Update(ViewNode&, const Host& host) {
    const bool session_changed = session_ != host.session || options_.drive != host.options.drive;
    if (session_changed) {
      DetachDriver();
      session_ = host.session;
      connected_ = false;
      ready_emitted_ = false;
      failure_emitted_ = false;
      advancing_ = false;
      AttachDriver(host.options.drive);
    }
    options_ = host.options;
    events_ = host.events;
    dirty_ = true;
  }

  FrameResult OnFrame(ViewNode&, const FrameInfo& frame) override {
    if (!session_.HasValue()) return {};
    const auto status = session_.Status();
    if (status == SessionStatus::Closed) return {};
    if (status == SessionStatus::Failed) {
      if (!failure_emitted_) {
        failure_emitted_ = true;
        events_.Emit<ModelEvents::PlaybackFailed>(session_.LastError());
      }
      return {};
    }
    if (status == SessionStatus::Preparing) return {.needs_frame = true};

    if (options_.drive == DriveMode::External) {
      auto texture = session_.Texture();
      if (texture && !connected_) {
        connected_ = true;
        std::weak_ptr<int> alive = alive_;
        tasks_.Post([alive, output = output_, session = session_, texture] {
          if (!alive.expired()) output = ViewOutput{session, texture};
        });
      }
      if (texture && !ready_emitted_) {
        ready_emitted_ = true;
        events_.Emit<ModelEvents::Ready>();
      }
      return {};
    }

    if (bounds_.width <= 0.0F || bounds_.height <= 0.0F) {
      advancing_ = false;
      return {};
    }

    auto impl = detail::Access::Session(session_);
    {
      std::lock_guard op_lock(impl->op_mutex);
      if (impl->player) {
        auto prepared = impl->player->Prepare();
        if (prepared.code == PlaybackErrorCode::NotReady) return {.needs_frame = true};
        if (prepared.code != PlaybackErrorCode::None) {
          {
            std::lock_guard state_lock(impl->state_mutex);
            impl->failure = std::move(prepared);
            impl->status = SessionStatus::Failed;
          }
          return {.needs_frame = true};
        }
      }
    }

    const bool has_before_physics = std::any_of(
        options_.parameters.begin(), options_.parameters.end(),
        [](const ParameterWrite& w) { return w.stage == ParameterStage::BeforePhysics && w.handle.IsValid(); });
    const bool animate = !options_.paused && options_.playback_rate > 0.0F && !frame.reduced_motion &&
                         (options_.auto_blink || options_.auto_breath || has_before_physics || session_.IsAnimating());

    if (dirty_ || animate) {
      const float max_side = std::max(bounds_.width, bounds_.height);
      const float scale = std::min(2.0F, 4096.0F / std::max(1.0F, max_side));
      const int pixel_width = std::clamp(static_cast<int>(std::ceil(bounds_.width * scale)), 1, 4096);
      const int pixel_height = std::clamp(static_cast<int>(std::ceil(bounds_.height * scale)), 1, 4096);
      const double elapsed = animate && advancing_
                                 ? std::clamp(frame.delta_time, 0.0, 0.1) * options_.playback_rate
                                 : 0.0;

      const FrameOptions frame_options{
          .evaluation = {
              .auto_blink = options_.auto_blink,
              .auto_breath = options_.auto_breath,
              .stabilize_physics = false,
              .ignore_invalid_handles = true,
              .parameters = options_.parameters,
              .parts = options_.parts,
          },
          .camera = options_.camera,
          .clear_color = options_.clear_color,
      };
      auto error = session_.Render(pixel_width, pixel_height, elapsed, frame_options);
      if (error.code != PlaybackErrorCode::None) {
        if (!failure_emitted_) {
          failure_emitted_ = true;
          events_.Emit<ModelEvents::PlaybackFailed>(std::move(error));
        }
        return {};
      }
      dirty_ = false;
      if (!connected_) {
        connected_ = true;
        std::weak_ptr<int> alive = alive_;
        auto texture = session_.Texture();
        tasks_.Post([alive, output = output_, session = session_, texture] {
          if (!alive.expired()) output = ViewOutput{session, texture};
        });
      }
      if (!ready_emitted_) {
        ready_emitted_ = true;
        events_.Emit<ModelEvents::Ready>();
      }
    }

    advancing_ = animate;
    for (auto event : session_.TakeFinishedMotions()) {
      events_.Emit<ModelEvents::MotionFinished>(event);
    }
    return {.needs_frame = animate};
  }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    if (bounds_ != node.ContentBounds()) {
      bounds_ = node.ContentBounds();
      dirty_ = true;
      std::weak_ptr<int> alive = alive_;
      tasks_.Post([alive, notification = notification_] {
        if (!alive.expired()) notification += 1;
      });
    }
    return PaintInvalidation::None;
  }

  bool HitTest(ViewNode& node, Point position) const override {
    return node.IsEnabled() && ready_emitted_ && Contains(bounds_, position);
  }

  PointerResult OnPointer(ViewNode&, const PointerEvent& event) override {
    if (event.type == PointerEventType::Down && event.changed_button == PointerButton::Primary && !pointer_) {
      pointer_ = event.pointer_id;
      down_ = event.position;
      return PointerResult::Observe;
    }
    if (pointer_ != event.pointer_id) return PointerResult::Ignored;
    if (event.type == PointerEventType::Cancel ||
        std::hypot(event.position.x - down_.x, event.position.y - down_.y) > 8.0F) {
      pointer_.reset();
      return PointerResult::Ignored;
    }
    if (event.type == PointerEventType::Up) {
      pointer_.reset();
      if (ready_emitted_ && !failure_emitted_ && Contains(bounds_, event.position) &&
          bounds_.width > 0.0F && bounds_.height > 0.0F) {
        const Point normalized{
            (event.position.x - bounds_.x) / bounds_.width,
            (event.position.y - bounds_.y) / bounds_.height};
        const auto name = session_.HitTest(normalized, {bounds_.width, bounds_.height}, options_.camera);
        if (!name.empty()) events_.Emit<ModelEvents::HitAreaTapped>(name);
      }
    }
    return PointerResult::Observe;
  }

private:
  void AttachDriver(DriveMode drive) {
    if (!session_.HasValue()) return;
    auto impl = detail::Access::Session(session_);
    std::weak_ptr<int> alive = alive_;
    std::function<void()> wake = [alive, tasks = tasks_, notification = notification_] {
      tasks.Post([alive, notification] {
        if (!alive.expired()) notification += 1;
      });
    };
    std::lock_guard state_lock(impl->state_mutex);
    if (drive == DriveMode::ViewFrame) {
      if (impl->view_frame_driver && impl->view_frame_driver != this) {
        throw std::logic_error("A Live2D ModelSession can have at most one DriveMode::ViewFrame ModelView");
      }
      impl->view_frame_driver = this;
      impl->wake_owner = this;
      impl->wake = std::move(wake);
    } else if (!impl->wake) {
      impl->wake_owner = this;
      impl->wake = std::move(wake);
    }
  }

  void DetachDriver() {
    if (!session_.HasValue()) return;
    auto impl = detail::Access::Session(session_);
    std::lock_guard state_lock(impl->state_mutex);
    if (impl->view_frame_driver == this) {
      impl->view_frame_driver = nullptr;
    }
    if (impl->wake_owner == this) {
      impl->wake_owner = nullptr;
      impl->wake = {};
    }
  }

  static bool Contains(Rect rect, Point point) {
    return point.x >= rect.x && point.y >= rect.y && point.x < rect.x + rect.width && point.y < rect.y + rect.height;
  }

  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  ModelSession session_;
  ModelViewOptions options_;
  State<ViewOutput> output_;
  State<std::uint64_t> notification_;
  TaskScope tasks_;
  EventEmitter events_;
  Rect bounds_{};
  std::optional<std::int64_t> pointer_;
  Point down_{};
  bool dirty_ = true;
  bool connected_ = false;
  bool ready_emitted_ = false;
  bool failure_emitted_ = false;
  bool advancing_ = false;
};

} // namespace

ModelSession UseModelSession(ModelAsset asset, SessionOptions options) {
  auto cell_state = UseState(std::make_shared<SessionCell>());
  const std::shared_ptr<SessionCell> cell = cell_state;
  auto tasks = UseTaskScope();

  if (cell->asset != asset || cell->mode != options.mode || cell->blink_seed != options.initial_reset.blink_seed) {
    cell->asset = asset;
    cell->mode = options.mode;
    cell->blink_seed = options.initial_reset.blink_seed;
    if (asset.HasValue()) {
      auto impl = std::make_shared<detail::SessionImpl>();
      impl->asset = asset;
      impl->options = options;
      impl->status = SessionStatus::Preparing;
      cell->session = detail::Access::MakeSession(std::move(impl));
    } else {
      cell->session = ModelSession{};
    }
  }
  const ModelSession active = cell->session;

  Lifecycle([tasks, asset, options, active] {
    if (!active.HasValue()) return std::function<void()>([] {});
    auto impl = detail::Access::Session(active);
    auto handle = tasks.Launch([impl, asset, options]() -> Task<void> {
      auto created = co_await detail::CreatePlayerAsync(detail::Access::Asset(asset), options);
      std::function<void()> wake;
      {
        std::lock_guard op_lock(impl->op_mutex);
        std::lock_guard state_lock(impl->state_mutex);
        if (impl->status != SessionStatus::Preparing) co_return;
        if (created.Succeeded()) {
          impl->player = std::move(created).Value();
          impl->texture = impl->player->Texture();
          impl->status = SessionStatus::Ready;
        } else {
          impl->failure = created.Error();
          impl->status = SessionStatus::Failed;
        }
        wake = impl->wake;
      }
      if (wake) wake();
    });
    return std::function<void()>([handle, active]() mutable {
      handle.Cancel();
      active.Close();
    });
  }, asset, options.mode, options.initial_reset.blink_seed);

  return active;
}

[[huxerui::composable]]
View ModelView(ModelSession session, ModelViewOptions options) {
  if (!session.HasValue()) throw std::invalid_argument("ModelView requires a non-empty ModelSession");
  if (session.Mode() != SessionMode::ExternalTexture) {
    throw std::invalid_argument("ModelView requires a ModelSession created in SessionMode::ExternalTexture");
  }
  if (!std::isfinite(options.playback_rate) || options.playback_rate < 0.0F || options.playback_rate > 8.0F) {
    throw std::invalid_argument("Live2D playback rate must be finite and between zero and eight");
  }
  detail::ValidateCamera(options.camera);
  detail::ValidateEvaluation(session.Asset(), {
      .auto_blink = options.auto_blink,
      .auto_breath = options.auto_breath,
      .parameters = options.parameters,
      .parts = options.parts,
  });

  auto output = UseState(ViewOutput{});
  auto notification = UseState(std::uint64_t{0});
  auto tasks = UseTaskScope();
  auto events = UseEvents();

  const ViewOutput current = output;
  const auto canvas = session.Asset().Info().canvas;
  const ImageFit image_fit = options.drive == DriveMode::ViewFrame ? ImageFit::Fill : options.camera.fit;
  View content = current.session == session && current.texture
                     ? View(Image(current.texture).Fit(image_fit))
                     : View(Spacer().With(Frame{.width = canvas.width, .height = canvas.height}));
  return Stack {
    content,
  }.With(
      Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
      Host{std::move(session), std::move(options), output, notification, tasks, events, notification}
  );
}

} // namespace huxerui::live2d
