# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026-present Team LibreELEC (https://libreelec.tv)

PKG_NAME="davs2"
PKG_VERSION="21d64c8f8e36af71fc7a488cd6f789c86cdd1200"
PKG_SHA256="b048fb17c976d4733b6ac21114db648f16c906e1f9fd67de639b4fe80c518d25"
PKG_LICENSE="GPL-2.0-or-later"
PKG_SITE="https://github.com/xatabhk/davs2-10bit"
PKG_URL="https://github.com/xatabhk/davs2-10bit/archive/${PKG_VERSION}.tar.gz"
PKG_DEPENDS_TARGET="toolchain"
PKG_LONGDESC="An open-source decoder of AVS2-P2/IEEE1857.4 video coding standard with 10-bit support."
PKG_TOOLCHAIN="manual"

if [ "${TARGET_ARCH}" = "x86_64" ]; then
  PKG_DEPENDS_TARGET+=" nasm:host"
fi

configure_target() {
  cd "${PKG_BUILD}/build/linux"
  if [ "${TARGET_ARCH}" = "x86_64" ]; then
    export AS="${TOOLCHAIN}/bin/nasm"
  else
    unset AS
  fi
  local davs2_cflags="${CFLAGS//-O2/}"
  CFLAGS="${davs2_cflags}" \
  AR="${TARGET_PREFIX}gcc-ar" \
  RANLIB="${TARGET_PREFIX}gcc-ranlib" \
  ./configure --prefix="/usr" \
              --libdir="/usr/lib" \
              --includedir="/usr/include" \
              --host="${TARGET_NAME}" \
              --cross-prefix="${TARGET_PREFIX}" \
              --sysroot="${SYSROOT_PREFIX}" \
              --enable-shared \
              --enable-pic \
              --enable-lto \
              --disable-cli \
              --bit-depth="10" \
              --extra-cflags="-O3" \
              --extra-ldflags="${LDFLAGS}"
}

make_target() {
  cd "${PKG_BUILD}/build/linux"
  make
}

makeinstall_target() {
  cd "${PKG_BUILD}/build/linux"
  make install DESTDIR="${SYSROOT_PREFIX}" -j1
  make install DESTDIR="${INSTALL}"
}
