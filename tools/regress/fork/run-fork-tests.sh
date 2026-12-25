#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Host-side verification runner for LibreELEC-Hades fork optimizations.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

KODI_DIR="$(find "$ROOT"/build.*/build -maxdepth 1 -type d -name 'kodi-*' ! -name 'kodi-theme-*' | head -n 1 || true)"
DAVS2_DIR="$(find "$ROOT"/build.*/build -maxdepth 1 -type d -name 'davs2-*' | head -n 1 || true)"

if [ -n "$KODI_DIR" ]; then
  echo "=== Running ChromaStepDown host + bailout tests ==="
  g++ -std=c++20 -O2 -Wall -Wextra -Wshadow \
    -I"$KODI_DIR/xbmc/cores/VideoPlayer/VideoRenderers" \
    "$ROOT/tools/regress/kodi-host/chroma/chroma_step_test.cpp" -o "$TMP/chroma_step_test"
  "$TMP/chroma_step_test"

  g++ -std=c++20 -O2 -Wall -Wextra -Wshadow \
    -I"$KODI_DIR/xbmc/cores/VideoPlayer/VideoRenderers" \
    "$SELF_DIR/chroma_step_bailout_test.cpp" -o "$TMP/chroma_step_bailout_test"
  "$TMP/chroma_step_bailout_test"

  python3 "$ROOT/tools/regress/kodi-host/chroma/chroma_src_check.py" "$KODI_DIR"

  echo "=== Running HttpSourceMemory + DetectDiscImage host tests ==="
  mkdir -p "$TMP/stubs/utils"
  cat > "$TMP/stubs/utils/log.h" << 'EOF'
#pragma once
#define LOGINFO 0
class CLog
{
public:
  template<typename... Args>
  static void Log(int, const char*, Args&&...) {}
};
EOF
  g++ -std=c++20 -O2 -Wall -Wextra -Wshadow \
    -I"$TMP/stubs" -I"$KODI_DIR/xbmc/filesystem" \
    "$SELF_DIR/http_disc_probe_test.cpp" "$KODI_DIR/xbmc/filesystem/HttpSourceMemory.cpp" \
    -o "$TMP/http_disc_probe_test"
  "$TMP/http_disc_probe_test" "$KODI_DIR"

  echo "=== Running DV converter + dual-mode coexistence host tests ==="
  g++ -std=c++20 -O2 -Wall -Wextra -Wshadow \
    -I"$KODI_DIR/xbmc/windowing/gbm/drm" \
    "$SELF_DIR/dv_pcon_dual_mode_test.cpp" -o "$TMP/dv_pcon_dual_mode_test"
  "$TMP/dv_pcon_dual_mode_test"

  echo "=== Running AVTelemetry optics + audio DSP + timeline + system host tests ==="
  g++ -std=c++20 -O2 -Wall -Wextra -Wdouble-promotion -Werror=double-promotion -Wshadow -DAVTELEMETRY_NO_FFMPEG_TX \
    -I"$KODI_DIR/xbmc/utils/avtelemetry" \
    "$SELF_DIR/avtelemetry_test.cpp" \
    "$KODI_DIR/xbmc/utils/avtelemetry/AVTelemetryMath.cpp" \
    "$KODI_DIR/xbmc/utils/avtelemetry/AVTelemetrySystem.cpp" \
    -o "$TMP/avtelemetry_test"
  "$TMP/avtelemetry_test"

  echo "=== Running DTS:X transcode policy + bridge protocol host test ==="
  g++ -std=c++20 -O2 -Wall -Wextra -Wshadow -DKODI_DTSX_STANDALONE_TEST \
    -I"$KODI_DIR/xbmc" \
    -I"$KODI_DIR/xbmc/cores/AudioEngine/Utils" \
    -I"$KODI_DIR/xbmc/cores/AudioEngine/Encoders" \
    "$SELF_DIR/dtsx_transcode_policy_test.cpp" \
    "$KODI_DIR/xbmc/cores/AudioEngine/Utils/AEDTSXTranscodePolicy.cpp" \
    -o "$TMP/dtsx_transcode_policy_test"
  "$TMP/dtsx_transcode_policy_test"
else
  echo "SKIP: kodi not unpacked (run ./scripts/unpack kodi)"
fi

if [ -n "$DAVS2_DIR" ]; then
  DAVS2_CFG="$DAVS2_DIR/build/linux"
  if [ ! -f "$DAVS2_CFG/config.h" ]; then
    mkdir -p "$TMP/cfg" && printf "#define HAVE_MALLOC_H 1\n" > "$TMP/cfg/config.h"
    DAVS2_CFG="$TMP/cfg"
  fi
  echo "=== Running davs2 10-bit MC and IDCT AVX2 bit-exact tests ==="
  MC_FLAGS="-O3 -std=gnu++11 -DHIGH_BIT_DEPTH=1 -DBIT_DEPTH=10 -DARCH_X86_64=1 -I$DAVS2_CFG -I$DAVS2_DIR/source -I$DAVS2_DIR/source/common"
  g++ $MC_FLAGS -msse4.1 -c "$DAVS2_DIR/source/common/vec/intrinsic_inter_pred_10bit_sse4.cc" -o "$TMP/mc10_sse4.o"
  g++ $MC_FLAGS -mavx2   -c "$DAVS2_DIR/source/common/vec/intrinsic_inter_pred_10bit_avx2.cc" -o "$TMP/mc10_avx2.o"
  g++ $MC_FLAGS "$SELF_DIR/davs2_mc_10bit_test.cc" "$TMP/mc10_sse4.o" "$TMP/mc10_avx2.o" -o "$TMP/mc10_test"
  "$TMP/mc10_test"

  echo "=== Running davs2 10-bit pixel average bit-exact test ==="
  g++ $MC_FLAGS -msse2 -c "$DAVS2_DIR/source/common/vec/intrinsic_pixel.cc" -o "$TMP/pixel_sse.o"
  g++ $MC_FLAGS -mavx2 -c "$DAVS2_DIR/source/common/vec/intrinsic_pixel_avx.cc" -o "$TMP/pixel_avx.o"
  g++ $MC_FLAGS -mavx2 -c "$DAVS2_DIR/source/common/vec/intrinsic.cc" -o "$TMP/intrinsic.o"
  g++ -no-pie $MC_FLAGS -mavx2 "$SELF_DIR/davs2_pixel_avg_10bit_test.cc" "$TMP/pixel_sse.o" "$TMP/pixel_avx.o" "$TMP/intrinsic.o" -o "$TMP/pixel_avg_test"
  "$TMP/pixel_avg_test"
  g++ $MC_FLAGS -msse4.1 -c "$DAVS2_DIR/source/common/vec/intrinsic_idct.cc" -o "$TMP/idct_sse.o"
  g++ $MC_FLAGS -mavx2   -c "$DAVS2_DIR/source/common/vec/intrinsic_idct_avx2.cc" -o "$TMP/idct_avx2.o"
  g++ -no-pie $MC_FLAGS -mavx2 "$SELF_DIR/davs2_idct_avx2_test.cc" "$TMP/idct_sse.o" "$TMP/idct_avx2.o" -o "$TMP/idct_test"
  "$TMP/idct_test"
else
  echo "SKIP: davs2 not unpacked/configured (need build/linux/config.h)"
fi

LINUX_DIR="$(find "$ROOT"/build.*/build -maxdepth 1 -type d -name 'linux-*' ! -name 'linux-firmware-*' ! -name 'linux-headers-*' | head -n 1 || true)"
if [ -n "$LINUX_DIR" ] && [ -d "$LINUX_DIR/drivers/gpu/drm" ]; then
  echo "=== Running AMD + Intel DP PCON policy host tests ==="
  mkdir -p "$TMP/linux-stubs/linux"
  cat > "$TMP/linux-stubs/linux/types.h" << 'EOF'
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
EOF
  cat > "$TMP/linux-stubs/linux/string.h" << 'EOF'
#pragma once
#include <string.h>
EOF
  gcc -std=gnu11 -O2 -Wall -Wextra -Werror \
    -I"$LINUX_DIR/drivers/gpu/drm/amd/display/amdgpu_dm" \
    "$SELF_DIR/amdgpu_dv_pcon_policy_test.c" -o "$TMP/amdgpu_dv_pcon_policy_test"
  "$TMP/amdgpu_dv_pcon_policy_test"

  gcc -std=gnu11 -O2 -Wall -Wextra -Werror \
    -I"$TMP/linux-stubs" -I"$LINUX_DIR/drivers/gpu/drm/i915/display" \
    "$SELF_DIR/intel_dv_pcon_policy_test.c" -o "$TMP/intel_dv_pcon_policy_test"
  "$TMP/intel_dv_pcon_policy_test"
else
  echo "SKIP: linux not unpacked (run ./scripts/unpack linux)"
fi
