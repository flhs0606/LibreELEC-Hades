# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026-present Team LibreELEC (https://libreelec.tv)

PKG_NAME="libavs3a"
PKG_VERSION="4.0.0"
PKG_LICENSE="GPL-2.0-or-later"
PKG_SITE=""
PKG_URL=""
PKG_DEPENDS_TARGET="toolchain"
PKG_DEPENDS_UNPACK="ort-eigen3"
PKG_LONGDESC="Audio Vivid (AVS3-P3 / T/UWA 009.2) floating-point decoder and ITU-R BS.2051/BS.2127 3D renderer."
PKG_TOOLCHAIN="cmake"

pre_configure_target() {
  PKG_CMAKE_OPTS_TARGET="-DEIGEN3_INCLUDE_DIR=$(get_build_dir ort-eigen3) \
                         -DBUILD_SHARED_LIBS=ON"
}
