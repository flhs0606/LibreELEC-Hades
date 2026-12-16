#pragma once
#include <optional>
#include "render/screen.hpp"

namespace render {
  class ScreenScaleHandler {
   public:
    ScreenScaleHandler(std::optional<Screen> reproductionScreen)
        : _reproductionScreen(reproductionScreen){};

   private:
    std::optional<Screen> _reproductionScreen;
  };
}  // namespace render
