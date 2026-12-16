// SPDX-License-Identifier: GPL-2.0-or-later
#include "hoa.hpp"
#include <algorithm>
#include <cmath>

Eigen::Matrix<double, Eigen::Dynamic, 3> render::hoa::load_points() {
  constexpr size_t kNumPoints = 1024;
  constexpr double kGoldenAngle = 2.39996322972865332223;
  Eigen::Matrix<double, Eigen::Dynamic, 3> points(kNumPoints, 3);
  for (size_t i = 0; i < kNumPoints; ++i) {
    const double z = 1.0 - (2.0 * static_cast<double>(i) + 1.0) / static_cast<double>(kNumPoints);
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double phi = static_cast<double>(i) * kGoldenAngle;
    points(static_cast<Eigen::Index>(i), 0) = r * std::cos(phi);
    points(static_cast<Eigen::Index>(i), 1) = r * std::sin(phi);
    points(static_cast<Eigen::Index>(i), 2) = z;
  }
  return points;
}
