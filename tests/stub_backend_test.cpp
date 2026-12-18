#include <huxerui/live2d.h>
#include <huxerui/live2d_render_data.h>

#include <iostream>
#include <stdexcept>

using namespace huxerui;
using namespace huxerui::live2d;

int main() {
  try {
    auto result = LoadModel(PackageSource::FromMemory("empty.model3.json", {}));
    if (result.Succeeded() || result.Error().code != LoadErrorCode::UnsupportedBackend) {
      throw std::runtime_error("Stub backend did not return LoadErrorCode::UnsupportedBackend");
    }
    ModelSession empty;
    if (empty.Status() != SessionStatus::Empty || empty.Step(1.0 / 60.0).code != PlaybackErrorCode::Closed) {
      throw std::runtime_error("Empty ModelSession status contract failed in stub build");
    }
    std::cout << "Live2D stub backend (LIVE2D_ALLOW_MISSING_SDK=ON) contract passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
