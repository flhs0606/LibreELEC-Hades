// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades Fork

#include "ChromaStepDown.h"

#include <cstdio>
#include <cstdlib>

using namespace KODI::CHROMA;

namespace
{
int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* msg)
{
  ++g_checks;
  if (!ok)
  {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", msg);
  }
}
} // namespace

int main()
{
  const double period = 20.0;

  // 1. Severe overload (> 2.0 * period): skip SKIP (8) warmup frames, bail out on
  // FAST_WINDOW (8) frames directly from LANCZOS3 to SITED (bilinear).
  {
    CStepDown s;
    s.Start();
    for (unsigned int i = 0; i < CStepDown::SKIP; ++i)
      Check(!s.Timed(51.3, period), "warmup SKIP frames do not step down");
    Check(s.Current() == Filter::LANCZOS3, "still LANCZOS3 after SKIP frames");

    bool changed = false;
    for (unsigned int i = 0; i + 1 < CStepDown::FAST_WINDOW; ++i)
      changed = s.Timed(51.3, period) || changed;
    Check(!changed, "does not bail out before FAST_WINDOW frames");

    Check(s.Timed(51.3, period), "bails out at FAST_WINDOW when > 2.0x period");
    Check(s.Current() == Filter::SITED, "jumps directly to bilinear (SITED) above SKIP_OVER");
    Check(s.Last().frames == CStepDown::FAST_WINDOW, "reports FAST_WINDOW frame count");
  }

  // 2. Moderate overload (1.5x < avg <= 2.0x period): bail out at FAST_WINDOW by 1 level.
  {
    CStepDown s;
    s.Start();
    for (unsigned int i = 0; i < CStepDown::SKIP; ++i)
      s.Timed(34.0, period);
    for (unsigned int i = 0; i + 1 < CStepDown::FAST_WINDOW; ++i)
      Check(!s.Timed(34.0, period), "waits until FAST_WINDOW for moderate overload");
    Check(s.Timed(34.0, period), "bails out at FAST_WINDOW above FAST_OVER");
    Check(s.Current() == Filter::SPLINE16, "steps down one level to SPLINE16 between 1.5x and 2.0x");
  }

  // 3. Fast GPU with one transient 500ms spike stays at LANCZOS3.
  {
    CStepDown s;
    s.Start();
    for (unsigned int i = 0; i < CStepDown::SKIP; ++i)
      s.Timed(8.0, period);
    Check(!s.Timed(500.0, period), "single transient spike ignored");
    for (unsigned int i = 1; i < CStepDown::FAST_WINDOW; ++i)
      Check(!s.Timed(8.0, period), "earlyAvg excludes slowest spike on fast GPU");
    Check(s.Current() == Filter::LANCZOS3, "fast GPU stays at LANCZOS3");
  }

  // 4. CapInitial(SITED) starts >4K playback at bilinear without marking it forced.
  {
    CStepDown s;
    s.Start(-1, CStepDown::Measure::GPU_TIME);
    s.CapInitial(Filter::SITED);
    Check(s.Current() == Filter::SITED, "CapInitial sets SITED");
    Check(!s.Forced(), "CapInitial does not mark filter as forced");
    Check(!s.Timing(), "SITED stops timing");

    s.Start(0, CStepDown::Measure::GPU_TIME);
    s.CapInitial(Filter::SITED);
    Check(s.Current() == Filter::LANCZOS3 && s.Forced(), "CapInitial respects forced level");
  }

  std::printf("%d checks, %d failed\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
