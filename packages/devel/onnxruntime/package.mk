# SPDX-License-Identifier: GPL-2.0-or-later
PKG_NAME="onnxruntime"
PKG_VERSION="1.23.2"
PKG_SHA256="99bcf964ce4e869d823c99b2294562a9050cbfa8e76ec81c8683cb3c7e19c2b4"
# ONNX Runtime is MIT-licensed; its statically linked third-party dependencies keep their
# own licences, installed from ThirdPartyNotices.txt in post_makeinstall_target().
PKG_LICENSE="MIT"
PKG_SITE="https://github.com/microsoft/onnxruntime"
PKG_URL="https://github.com/microsoft/onnxruntime/archive/refs/tags/v${PKG_VERSION}.tar.gz"
PKG_DEPENDS_TARGET="toolchain Python3:host"
PKG_DEPENDS_UNPACK="ort-abseil-cpp ort-date ort-eigen3 ort-flatbuffers ort-gsl ort-mp11 ort-nlohmann-json ort-onnx ort-protobuf ort-re2 ort-safeint ort-pytorch-cpuinfo ort-protoc-binary"
PKG_LONGDESC="CPU-only ONNX Runtime for bounded, passive PGS subtitle identification."
PKG_BUILD_FLAGS="-lto"
PKG_TOOLCHAIN="cmake"
PKG_CMAKE_OPTS_TARGET="-Donnxruntime_BUILD_SHARED_LIB=ON \
 -Donnxruntime_BUILD_UNIT_TESTS=OFF -Donnxruntime_BUILD_BENCHMARKS=OFF \
 -Donnxruntime_ENABLE_PYTHON=OFF -Donnxruntime_DISABLE_ML_OPS=ON \
 -Donnxruntime_DISABLE_CONTRIB_OPS=ON -Donnxruntime_ENABLE_LTO=OFF \
 -Donnxruntime_USE_CUDA=OFF -Donnxruntime_USE_OPENMP=OFF -Donnxruntime_DEV_MODE=OFF \
 -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
 -DCMAKE_DISABLE_FIND_PACKAGE_flatbuffers=ON -DCMAKE_DISABLE_FIND_PACKAGE_Flatbuffers=ON \
 -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_COMPILE_WARNING_AS_ERROR=OFF"

configure_package() {
  PKG_CMAKE_SCRIPT="${PKG_BUILD}/cmake/CMakeLists.txt"
}

# ONNX Runtime pulls its third-party code through FetchContent. Offline builds therefore need two
# independent mechanisms, because FETCHCONTENT_FULLY_DISCONNECTED=ON alone is not enough: it also
# disables population, so a fresh build directory would hold no dependency sources at all (CMake
# itself documents that the flag must not be used the first time CMake runs in a build directory).
#
#   1. cmake/deps.txt is rewritten to local archive paths, so nothing can resolve to a URL.
#   2. Every locked archive is unpacked here and handed over as FETCHCONTENT_SOURCE_DIR_<NAME>,
#      which is the only supported way to pre-populate content for a disconnected build.
#
# The fifth deps.lock column carries the exact FetchContent_Declare() name, which is not the same
# as the deps.txt key (eigen -> Eigen3, json -> nlohmann_json, protobuf -> Protobuf, ...).
post_unpack() {
  local key package filename checksum content dep_url dest scratch entry count first tmp

  while IFS=';' read -r key package filename checksum content || [ -n "${key}" ]; do
    # The lock file is a literal CSV: skip blank lines and comments, including unterminated lines.
    case "${key}" in
      ''|\#*) continue ;;
    esac
    [ -n "${content}" ] || die "onnxruntime: deps.lock entry ${key} has no FetchContent name"

    dep_url="${SOURCES}/${package}/${filename}"
    printf '%s  %s\n' "${checksum}" "${dep_url}" | sha256sum -c --quiet - ||
      die "onnxruntime: checksum mismatch for ${package}/${filename}"

    # Replace field 2 with a literal value: ${SOURCES} may contain sed metacharacters, and awk's
    # -v would process backslash escapes, so pass both values through the environment instead.
    tmp="${PKG_BUILD}/cmake/deps.txt.new"
    ORT_DEP_KEY="${key}" ORT_DEP_URL="${dep_url}" \
      awk 'BEGIN { FS = OFS = ";" }
           $1 == ENVIRON["ORT_DEP_KEY"] { $2 = ENVIRON["ORT_DEP_URL"]; found = 1 }
           { print }
           END { if (!found) exit 1 }' \
      "${PKG_BUILD}/cmake/deps.txt" >"${tmp}" ||
      { rm -f "${tmp}"; die "onnxruntime: no entry for ${key} in cmake/deps.txt"; }
    mv "${tmp}" "${PKG_BUILD}/cmake/deps.txt"

    # Reproduce exactly what FetchContent would have produced: extract into a scratch directory and
    # strip the single top-level directory when the archive has one (ExternalProject does the same).
    # protoc's release zip is already flat (bin/ and include/), every other archive is a GitHub tag
    # archive with one root directory.
    dest="${PKG_BUILD}/.deps-src/${content}"
    scratch="${PKG_BUILD}/.deps-src/.scratch-${key}"
    rm -rf "${dest}" "${scratch}"
    mkdir -p "${scratch}"

    case "${filename}" in
      *.zip)
        unzip -o -q "${dep_url}" -d "${scratch}" ||
          die "onnxruntime: cannot unpack ${package}/${filename}"
        ;;
      *.tar | *.tar.gz | *.tgz | *.tar.bz2 | *.tbz | *.tar.xz | *.txz)
        tar xf "${dep_url}" -C "${scratch}" ||
          die "onnxruntime: cannot unpack ${package}/${filename}"
        ;;
      *)
        die "onnxruntime: unsupported archive type for ${package}/${filename}"
        ;;
    esac

    count=0
    first=""
    for entry in "${scratch}"/*; do
      [ -e "${entry}" ] || continue
      count=$((count + 1))
      first="${entry}"
    done

    if [ "${count}" -eq 1 ] && [ -d "${first}" ]; then
      mv "${first}" "${dest}"
      rm -rf "${scratch}"
    else
      mv "${scratch}" "${dest}"
    fi

    # Fixes that have to land on the dependency sources themselves. They live outside patches/ so
    # LibreELEC's unpack step never tries to apply them to the ONNX Runtime tree by mistake, and a
    # failed apply aborts the build instead of silently shipping an unpatched dependency.
    local fc_patches="${PKG_DIR}/fetchcontent-patches/${content}"
    if [ -d "${fc_patches}" ]; then
      local patch_file
      for patch_file in "${fc_patches}"/*.patch; do
        [ -e "${patch_file}" ] || continue
        patch -p1 -d "${dest}" --batch --no-backup-if-mismatch <"${patch_file}" ||
          die "onnxruntime: cannot apply ${patch_file##*/} to ${content}"
      done
    fi
  done < "${PKG_DIR}/deps.lock"

  # Fail closed on every locked dependency: none may still resolve to a remote URL. Entries outside
  # the lock file are optional features this configuration never makes available; they keep their
  # upstream URLs and are never fetched (FETCHCONTENT_FULLY_DISCONNECTED=ON).
  while IFS=';' read -r key package filename checksum content || [ -n "${key}" ]; do
    case "${key}" in
      ''|\#*) continue ;;
    esac
    if ORT_DEP_KEY="${key}" awk 'BEGIN { FS = ";" }
         $1 == ENVIRON["ORT_DEP_KEY"] && $2 ~ /^https?:\/\// { remote = 1 }
         END { exit remote ? 0 : 1 }' "${PKG_BUILD}/cmake/deps.txt"; then
      die "onnxruntime: ${key} still has a remote URL in cmake/deps.txt"
    fi
  done < "${PKG_DIR}/deps.lock"
}

pre_configure_target() {
  # CMake must use the host interpreter of the toolchain, not the build host's or the target's.
  PKG_CMAKE_OPTS_TARGET+=" -DPython_EXECUTABLE=${TOOLCHAIN}/bin/python3"
  PKG_CMAKE_OPTS_TARGET+=" -DPython3_EXECUTABLE=${TOOLCHAIN}/bin/python3"

  # Point FetchContent at the trees post_unpack() unpacked. Without these overrides a disconnected
  # configure would look for sources in .deps/ and fail on the first dependency.
  local key package filename checksum content
  while IFS=';' read -r key package filename checksum content || [ -n "${key}" ]; do
    case "${key}" in
      ''|\#*) continue ;;
    esac
    [ -n "${content}" ] || die "onnxruntime: deps.lock entry ${key} has no FetchContent name"
    PKG_CMAKE_OPTS_TARGET+=" -DFETCHCONTENT_SOURCE_DIR_${content^^}=${PKG_BUILD}/.deps-src/${content}"
  done < "${PKG_DIR}/deps.lock"
}

post_makeinstall_target() {
  mkdir -p "${INSTALL}/usr/share/licenses/onnxruntime"
  cp "${PKG_BUILD}/LICENSE" "${PKG_BUILD}/ThirdPartyNotices.txt" \
    "${INSTALL}/usr/share/licenses/onnxruntime/"
}
