# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026-present Team LibreELEC (https://libreelec.tv)

PKG_NAME="dtsx-bridge"
PKG_VERSION="11.1.3"
PKG_SHA256="5a8289c7940dc77d3873c81a6c29ba3afe1446fc9d36e77fa1658cdbecb84b22"
PKG_ARCH="x86_64"
PKG_LICENSE="GPL-2.0-or-later"
PKG_SITE="https://www.qemu.org"
PKG_URL="https://download.qemu.org/qemu-${PKG_VERSION}.tar.xz"
PKG_SOURCE_DIR="qemu-${PKG_VERSION}"
PKG_DEPENDS_TARGET="toolchain Python3:host distlib:host meson:host ninja:host wheel:host glib zlib"
PKG_LONGDESC="User-mode AArch64 QEMU runtime and shared-memory worker for DTS:X Profile 2 and lossless DTS-HD MA / DTS:X transcoding."
PKG_TOOLCHAIN="manual"
PKG_BUILD_FLAGS="-ndebug"

configure_target() {
  export DONT_BUILD_LEGACY_PYC=1

  mkdir -p "${PKG_BUILD}/.${TARGET_NAME}"
  cd "${PKG_BUILD}/.${TARGET_NAME}"

  "${PKG_BUILD}/configure" \
    --prefix=/usr \
    --cross-prefix="${TARGET_PREFIX}" \
    --target-list=aarch64-linux-user \
    --enable-linux-user \
    --enable-malloc=system \
    --disable-system \
    --disable-tools \
    --disable-attr \
    --disable-auth-pam \
    --disable-capstone \
    --disable-curl \
    --disable-debug-info \
    --disable-debug-mutex \
    --disable-debug-tcg \
    --disable-docs \
    --disable-download \
    --disable-gcrypt \
    --disable-gnutls \
    --disable-install-blobs \
    --disable-vnc \
    --disable-werror \
    --disable-xkbcommon \
    --disable-zstd
}

make_target() {
  ninja -C "${PKG_BUILD}/.${TARGET_NAME}" ${NINJA_OPTS} qemu-aarch64

  local arm64_cc=""
  if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    arm64_cc="aarch64-linux-gnu-gcc"
  else
    die "${PKG_NAME}: host compiler aarch64-linux-gnu-gcc (package gcc-aarch64-linux-gnu) is required"
  fi

  mkdir -p "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/lib"
  mkdir -p "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/bin"

  local lib_name lib_path
  for lib_name in ld-linux-aarch64.so.1 libc.so.6 libdl.so.2 libm.so.6 libmvec.so.1 libpthread.so.0 librt.so.1; do
    lib_path="$("${arm64_cc}" -print-file-name="${lib_name}")"
    [ -e "${lib_path}" -a "${lib_path}" != "${lib_name}" ] || \
      die "${PKG_NAME}: ${arm64_cc} runtime library ${lib_name} not found"
    cp -L "${lib_path}" "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/lib/${lib_name}"
  done

  "${arm64_cc}" -O2 -Wall -Wextra -fPIC -shared \
    -Wl,-soname,liblog.so \
    "${PKG_BUILD}/src/bionic_shim.c" \
    -o "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/lib/liblog.so" \
    -ldl -lpthread

  "${arm64_cc}" -O2 -Wall -Wextra -fPIE -pie \
    -I"${PKG_BUILD}/include" \
    -Wl,-rpath,/usr/lib/dtsx-bridge/arm64/lib \
    "${PKG_BUILD}/src/dtsx_worker64.c" \
    -L"${PKG_BUILD}/.${TARGET_NAME}/arm64-out/lib" \
    -o "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/bin/dtsx_worker64" \
    -llog -ldl -lpthread -lrt
}

makeinstall_target() {
  mkdir -p "${SYSROOT_PREFIX}/usr/include"
    cp -p "${PKG_BUILD}/include/dtsx_shm.h" "${SYSROOT_PREFIX}/usr/include/dtsx_shm.h"

  mkdir -p "${INSTALL}/usr/bin"
    cp -p "${PKG_BUILD}/.${TARGET_NAME}/qemu-aarch64" "${INSTALL}/usr/bin/qemu-aarch64"
    ${STRIP} "${INSTALL}/usr/bin/qemu-aarch64"

  mkdir -p "${INSTALL}/usr/lib/dtsx-bridge/arm64/lib"
    cp -PR "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/lib/"* "${INSTALL}/usr/lib/dtsx-bridge/arm64/lib/"

  mkdir -p "${INSTALL}/usr/lib/dtsx-bridge/arm64/bin"
    cp -p "${PKG_BUILD}/.${TARGET_NAME}/arm64-out/bin/dtsx_worker64" "${INSTALL}/usr/lib/dtsx-bridge/arm64/bin/dtsx_worker64"
}

post_install() {
  enable_service dtsx-bridge.path
}
