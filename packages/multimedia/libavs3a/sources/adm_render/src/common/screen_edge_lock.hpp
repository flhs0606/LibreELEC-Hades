#pragma once
#include <Eigen/Core>
#include <optional>
#include "render/exceptions.hpp"
#include "render/metadata.hpp"
#include "render/screen.hpp"

namespace render {
  class ScreenEdgeLockHandler {
   public:
    ScreenEdgeLockHandler(std::optional<Screen> reproductionScreen)
        : _reproductionScreen(reproductionScreen){};

    std::pair<double, double> handleAzimuthElevation(
        double azimuth, double elevation, ScreenEdgeLock screenEdgeLock) {
      if (screenEdgeLock.horizontal || screenEdgeLock.vertical)
        throw not_implemented("screenEdgeLock");

      return std::make_pair(azimuth, elevation);
    }

    std::tuple<double, double, double> handleVector(
        Eigen::Vector3d pos, ScreenEdgeLock screenEdgeLock) {
      if (screenEdgeLock.horizontal || screenEdgeLock.vertical)
        throw not_implemented("screenEdgeLock");

      return std::make_tuple(pos(0), pos(1), pos(2));
    }

   private:
    std::optional<Screen> _reproductionScreen;
  };
}  // namespace render
