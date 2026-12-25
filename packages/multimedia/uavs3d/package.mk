# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026-present Team LibreELEC (https://libreelec.tv)

PKG_NAME="uavs3d"
PKG_VERSION="1.2"
PKG_SHA256="faa1f1f82badc0603d9944bb5af7b961dd42236e2c3a7aa8fcfc080bbeb5b157"
PKG_LICENSE="BSD-3-Clause"
PKG_SITE="https://github.com/uavs3/uavs3d"
PKG_URL="https://github.com/uavs3/uavs3d/archive/refs/tags/${PKG_VERSION}.tar.gz"
PKG_DEPENDS_TARGET="toolchain"
PKG_LONGDESC="An open-source decoder of AVS3-P2/IEEE1857.10 video coding standard."

PKG_CMAKE_OPTS_TARGET="-DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
                       -DBUILD_SHARED_LIBS=ON \
                       -DCOMPILE_10BIT=ON"

pre_configure_target() {
  CFLAGS="${CFLAGS//-O2/} -O3"
}
