// SPDX-License-Identifier: GPL-2.0-or-later
// Host unit tests for Hades AVTelemetry optics, audio DSP, and timeline aggregation.

#include "AVTelemetryMath.h"
#include "AVTelemetrySystem.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <vector>

using namespace KODI::UTILS::AVTELEMETRY;
using namespace KODI::UTILS::AVTELEMETRY::MATH;

namespace
{

void TestOpticsEotfAndGamut()
{
  assert(std::fabs(PqToNits(0.0f) - 0.0f) < 1e-4f);
  assert(std::fabs(PqToNits(1.0f) - 10000.0f) < 1.0f);
  // 100 nits in 12-bit ST 2084 PQ is ~2081/4095
  const float nits100 = PqCode12ToNits(2081);
  assert(nits100 > 99.0f && nits100 < 101.5f);
  // 1000 nits in 12-bit ST 2084 PQ is ~3079/4095
  const float nits1000 = PqCode12ToNits(3079);
  assert(nits1000 > 995.0f && nits1000 < 1005.0f);

  float hr = 0, hg = 0, hb = 0;
  HlgToLinearNits(1.0f, 1.0f, 1.0f, 1000.0f, hr, hg, hb);
  assert(std::fabs(hr - 1000.0f) < 2.0f);

  // Pure BT.2020 green should classify as BT.2020 (tier 2)
  assert(ClassifyGamutTier(0.0f, 1.0f, 0.0f, VideoPrimariesKind::BT2020) == 2);
  // Neutral white should classify as BT.709 (tier 0)
  assert(ClassifyGamutTier(0.5f, 0.5f, 0.5f, VideoPrimariesKind::BT2020) == 0);
}

void TestVideoThumbnailAnalysis()
{
  constexpr int W = 128;
  constexpr int H = 72;
  std::vector<float> rgba(W * H * 4, 0.0f);

  // Active region rows [10, 62): ~100 nit grey (PQ ~0.5081), plus one 2000 nit highlight block
  // (PQ ~0.8254) and a wide-gamut BT.2020 green patch
  for (int y = 10; y < 62; ++y)
  {
    for (int x = 0; x < W; ++x)
    {
      float* p = &rgba[(y * W + x) * 4];
      p[0] = 0.5081f;
      p[1] = 0.5081f;
      p[2] = 0.5081f;
      p[3] = 0.5081f;
      if (y == 36 && x == 64)
      {
        p[0] = 0.8254f;
        p[1] = 0.8254f;
        p[2] = 0.8254f;
        p[3] = 0.8254f;
      }
      else if (y >= 20 && y < 30 && x >= 10 && x < 30)
      {
        p[0] = 0.0f;
        p[1] = 0.65f;
        p[2] = 0.0f;
        p[3] = 0.65f;
      }
    }
  }

  VideoFrameMetrics vf;
  AnalyzeVideoThumbnail(rgba.data(), W, H, VideoTransferKind::PQ, VideoPrimariesKind::BT2020, 12.5,
                        vf);
  assert(vf.valid);
  assert(vf.activeTop == 10);
  assert(vf.activeBottom == 10);
  assert(vf.maxNits > 1950.0f && vf.maxNits < 2100.0f);
  assert(vf.avgNits > 80.0f && vf.avgNits < 160.0f);
  assert(vf.bt2020Pct > 1.0f);
}

void TestAudioDspSineAndLfe()
{
  CAudioFrameAnalyzer analyzer;
  constexpr int N = CAudioFrameAnalyzer::kFftSize;
  constexpr int SR = 48000;

  std::vector<float> chL(N, 0.0f);
  std::vector<float> chR(N, 0.0f);
  std::vector<float> chC(N, 0.0f);
  std::vector<float> chLfe(N, 0.0f);

  // 1000 Hz at 0.5 amplitude (-6.02 dBFS) on L/R; 28 Hz at 0.25 (-12.04 dBFS) on LFE
  for (int i = 0; i < N; ++i)
  {
    const double t = static_cast<double>(i) / SR;
    const float s1k = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * t));
    const float s28 = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 28.0 * t));
    chL[i] = s1k;
    chR[i] = s1k;
    chLfe[i] = s28;
  }

  const float* ptrs[4] = {chL.data(), chR.data(), chC.data(), chLfe.data()};
  std::array<std::string, kMaxChannels> names = {"L", "R", "C", "LFE"};
  std::array<float, kMaxChannels> weights = {1.0f, 1.0f, 1.0f, 0.0f};

  AudioFrameMetrics af;
  analyzer.AnalyzeWindow(ptrs, 4, N, SR, 3, names, weights, 5.0, "PCM", af);

  assert(af.valid);
  assert(af.hasLfe);
  assert(std::fabs(af.peakDbfs - (-6.02f)) < 0.1f);
  assert(std::fabs(af.lfePeakDbfs - (-12.04f)) < 0.1f);
  assert(std::fabs(af.peakHz - 1000.0f) < 12.0f);
  assert(std::fabs(af.lfePeakHz - 28.0f) < 12.0f);
  assert(af.lfeBandwidthHz > 8.0f && af.lfeBandwidthHz <= 36.0f);
  // 1000 Hz is RTA band index 17
  assert(af.rtaBands[17] > af.rtaBands[14] + 20.0f);
  assert(af.rtaBands[17] > af.rtaBands[20] + 20.0f);
}

void TestTimelineSeekDeduplicationAndJson()
{
  CTelemetryTimeline tl;
  VideoFrameMetrics vf;
  vf.valid = true;
  vf.avgNits = 100.0f;
  vf.maxNits = 500.0f;
  vf.minNits = 0.05f;
  vf.p99Nits = 420.0f;

  AudioFrameMetrics af;
  af.valid = true;
  af.hasLfe = true;
  af.peakDbfs = -8.0f;
  af.truePeakDbtp = -7.8f;
  af.rmsDbfs = -20.0f;
  af.lfePeakDbfs = -14.0f;
  af.momentaryLufs = -18.0f;
  af.effMinHz = 24.0f;
  af.effMaxHz = 16500.0f;
  af.lfeBandwidthHz = 22.0f;

  for (int s = 0; s < 10; ++s)
  {
    tl.RecordVideo(static_cast<double>(s) + 0.2, vf);
    tl.RecordAudio(static_cast<double>(s) + 0.2, af);
  }
  // Simulate user seeking back to seconds 3..5 and re-watching
  for (int s = 3; s <= 5; ++s)
  {
    tl.RecordVideo(static_cast<double>(s) + 0.5, vf);
    tl.RecordAudio(static_cast<double>(s) + 0.5, af);
  }
  vf.maxNits = 900.0f;
  tl.RecordVideo(10.3, vf);
  af.peakDbfs = -0.05f;
  af.truePeakDbtp = -0.05f;
  af.lfePeakDbfs = -5.0f;
  tl.RecordAudio(10.4, af);

  const VideoMovieStats vm = tl.ComputeVideoStats();
  const AudioMovieStats am = tl.ComputeAudioStats();
  assert(vm.observedSec == 11);
  assert(vm.maxNitsAtSec == 10);
  assert(am.observedSec == 11);
  assert(am.maxDbAtSec == 10);
  assert(am.maxLfeDbAtSec == 10);
  assert(am.clipCount == 1);
  assert(std::fabs(vm.avgNits - 100.0f) < 0.1f);
  assert(std::fabs(am.minHz - 24.0f) < 0.1f);
  assert(std::fabs(am.maxHz - 16500.0f) < 0.1f);
  assert(std::fabs(am.lfeMinHz - 22.0f) < 0.1f);

  TelemetrySnapshot snap;
  snap.playing = true;
  snap.videoFrame = vf;
  snap.videoMovie = vm;
  snap.audioFrame = af;
  snap.audioMovie = am;
  snap.videoInfo.title = "Test \"HDR\" Movie";
  snap.videoInfo.dvComposer = "CCM 001";
  snap.videoInfo.dvDepth = "8-bit RGB Tunnel";
  const std::string json = SerializeSnapshotJson(snap);
  assert(json.find("\"title\":\"Test \\\"HDR\\\" Movie\"") != std::string::npos);
  assert(json.find("\"vf\":{\"valid\":true") != std::string::npos);
  assert(json.find("\"maxSec\":10") != std::string::npos);
  assert(json.find("\"dvComp\":\"CCM 001\"") != std::string::npos);
  assert(json.find("\"af\":{\"valid\":true,\"hasLfe\":true") != std::string::npos);
  assert(json.find("\"maxDbSec\":10") != std::string::npos);
  assert(json.find("\"clips\":1") != std::string::npos);
  assert(json.find("\"sys\":{\"valid\":") != std::string::npos);
}

void TestSystemParsers()
{
  const std::string procStat =
      "cpu  100 0 50 850 0 0 0 0 0 0\n"
      "cpu0 50 0 25 425 0 0 0 0 0 0\n"
      "cpu1 50 0 25 425 0 0 0 0 0 0\n";
  CAVTelemetrySystem::CpuTimes tot{};
  std::vector<CAVTelemetrySystem::CpuTimes> cores;
  assert(CAVTelemetrySystem::ParseProcStat(procStat, tot, cores));
  assert(tot.total == 1000 && tot.idle == 850);
  assert(cores.size() == 2 && cores[0].total == 500);

  const std::string memInfo =
      "MemTotal:       16384000 kB\n"
      "MemFree:         2000000 kB\n"
      "MemAvailable:   12288000 kB\n";
  float usedMb = 0, totMb = 0;
  assert(CAVTelemetrySystem::ParseMemInfo(memInfo, usedMb, totMb));
  assert(std::fabs(totMb - 16000.0f) < 1.0f);
  assert(std::fabs(usedMb - 4000.0f) < 1.0f);

  const std::string fdInfo =
      "drm-driver:\ti915\n"
      "drm-client-id:\t4\n"
      "drm-pdev:\t0000:00:02.0\n"
      "drm-engine-render:\t1200000000 ns\n"
      "drm-engine-video:\t450000000 ns\n";
  CAVTelemetrySystem::DrmClientSample cs;
  assert(CAVTelemetrySystem::ParseFdInfo(fdInfo, cs));
  assert(cs.driver == "i915");
  assert(cs.key == "i915|0000:00:02.0|4");
  assert(cs.renderNs == 1200000000ULL);
  assert(cs.videoNs == 450000000ULL);

  CAVTelemetrySystem sampler;
  const auto s0 = sampler.Sample(1000);
  const auto s1 = sampler.Sample(1500);
  assert(s0.valid && s1.valid);
  assert(s1.kodiCpuPct >= 0.0f && s1.kodiCpuPct <= s1.cpuPct);
}

// Helpers for encoding synthetic Profile 5 (IPT-PQ-c2) and Profile 7/8 (BT.2020 YCbCr) thumbnails
float NitsToPqExact(float nits)
{
  const double l = std::clamp(static_cast<double>(nits) / 10000.0, 0.0, 1.0);
  if (l <= 0.0)
    return 0.0f;
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = (2523.0 / 4096.0) * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = (2413.0 / 4096.0) * 32.0;
  constexpr double c3 = (2392.0 / 4096.0) * 32.0;
  const double lm1 = std::pow(l, m1);
  return static_cast<float>(std::pow((c1 + c2 * lm1) / (1.0 + c3 * lm1), m2));
}

bool Invert3x3(const std::array<double, 9>& m, std::array<double, 9>& inv)
{
  const double a = m[0], b = m[1], c = m[2];
  const double d = m[3], e = m[4], f = m[5];
  const double g = m[6], h = m[7], i = m[8];
  const double A = e * i - f * h;
  const double B = -(d * i - f * g);
  const double C = d * h - e * g;
  const double D = -(b * i - c * h);
  const double E = a * i - c * g;
  const double F = -(a * h - b * g);
  const double G = b * f - c * e;
  const double H = -(a * f - c * d);
  const double I = a * e - b * d;
  const double det = a * A + b * B + c * C;
  if (std::fabs(det) < 1e-12)
    return false;
  const double invDet = 1.0 / det;
  inv = {A * invDet, D * invDet, G * invDet, B * invDet, E * invDet,
         H * invDet, C * invDet, F * invDet, I * invDet};
  return true;
}

std::array<double, 9> Mul3x3(const std::array<double, 9>& a, const std::array<double, 9>& b)
{
  std::array<double, 9> r{};
  for (int row = 0; row < 3; ++row)
  {
    for (int col = 0; col < 3; ++col)
    {
      r[row * 3 + col] = a[row * 3 + 0] * b[0 * 3 + col] + a[row * 3 + 1] * b[1 * 3 + col] +
                         a[row * 3 + 2] * b[2 * 3 + col];
    }
  }
  return r;
}

DoviSourceColorParams MakeProfile5Params(std::array<double, 9>& outYccInv,
                                         std::array<double, 9>& outLmsInv)
{
  // Real Dolby Vision Profile 5 / IPT-PQ-c2 matrices (matching dvbridge_ipt.h)
  const std::array<int, 9> iptYccInt = {8194, 799, 1681, 8194, -933, 1091, 8194, 267, -5545};
  const std::array<int, 9> iptLmsInt = {17080, -348, -348, -348, 17080, -348, -348, -348, 17080};
  const std::array<int, 9> lms2020Int = {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962};

  std::array<double, 9> yccFwd{};
  std::array<double, 9> iptLms{};
  std::array<double, 9> lms2020{};
  for (size_t k = 0; k < 9; ++k)
  {
    yccFwd[k] = static_cast<double>(iptYccInt[k]) / 8192.0;
    iptLms[k] = static_cast<double>(iptLmsInt[k]) / 16384.0;
    lms2020[k] = static_cast<double>(lms2020Int[k]) / 16384.0;
  }
  std::array<double, 9> lms2020Inv{};
  std::array<double, 9> iptLmsInv{};
  assert(Invert3x3(yccFwd, outYccInv));
  assert(Invert3x3(lms2020, lms2020Inv));
  assert(Invert3x3(iptLms, iptLmsInv));

  const auto lmsFwd = Mul3x3(lms2020Inv, iptLms);
  outLmsInv = Mul3x3(iptLmsInv, lms2020);

  DoviSourceColorParams cp;
  cp.active = true;
  cp.affine = false;
  cp.offset = {0.0f, 0.5f, 0.5f};
  for (size_t k = 0; k < 9; ++k)
  {
    cp.yccForward[k] = static_cast<float>(yccFwd[k]);
    cp.lmsForward[k] = static_cast<float>(lmsFwd[k]);
  }
  return cp;
}

DoviSourceColorParams MakeBt2020LimitedYccParams()
{
  // ITU-R BT.2020 Limited-range YCbCr (10-bit/12-bit normalized [0, 1]) -> R'G'B'
  // Y = 16/255 + (219/255)*Y', Cb/Cr = 128/255 + (224/255)*C'
  constexpr float yScale = 255.0f / 219.0f;
  constexpr float cScale = 255.0f / 224.0f;
  DoviSourceColorParams cp;
  cp.active = true;
  cp.affine = true;
  cp.offset = {16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f};
  cp.yccForward = {yScale, 0.0f,           1.4746f * cScale,
                   yScale, -0.164553f * cScale, -0.571353f * cScale,
                   yScale, 1.8814f * cScale, 0.0f};
  cp.lmsForward = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  return cp;
}

void EncodeBt2020LimitedYcc(float rNits, float gNits, float bNits, float outRaw[4])
{
  const float rp = NitsToPqExact(rNits);
  const float gp = NitsToPqExact(gNits);
  const float bp = NitsToPqExact(bNits);
  const float yp = 0.2627f * rp + 0.6780f * gp + 0.0593f * bp;
  const float cb = (bp - yp) / 1.8814f;
  const float cr = (rp - yp) / 1.4746f;
  outRaw[0] = (16.0f / 255.0f) + yp * (219.0f / 255.0f);
  outRaw[1] = (128.0f / 255.0f) + cb * (224.0f / 255.0f);
  outRaw[2] = (128.0f / 255.0f) + cr * (224.0f / 255.0f);
  outRaw[3] = -1.0f;
}

void EncodeProfile5Ipt(float rNits,
                       float gNits,
                       float bNits,
                       const DoviSourceColorParams& cp,
                       const std::array<double, 9>& yccInv,
                       const std::array<double, 9>& lmsInv,
                       float outRaw[4])
{
  const double rD = static_cast<double>(rNits);
  const double gD = static_cast<double>(gNits);
  const double bD = static_cast<double>(bNits);
  const double t0 = lmsInv[0] * rD + lmsInv[1] * gD + lmsInv[2] * bD;
  const double t1 = lmsInv[3] * rD + lmsInv[4] * gD + lmsInv[5] * bD;
  const double t2 = lmsInv[6] * rD + lmsInv[7] * gD + lmsInv[8] * bD;
  const double tp0 = static_cast<double>(NitsToPqExact(static_cast<float>(std::max(0.0, t0))));
  const double tp1 = static_cast<double>(NitsToPqExact(static_cast<float>(std::max(0.0, t1))));
  const double tp2 = static_cast<double>(NitsToPqExact(static_cast<float>(std::max(0.0, t2))));
  outRaw[0] = static_cast<float>(yccInv[0] * tp0 + yccInv[1] * tp1 + yccInv[2] * tp2) + cp.offset[0];
  outRaw[1] = static_cast<float>(yccInv[3] * tp0 + yccInv[4] * tp1 + yccInv[5] * tp2) + cp.offset[1];
  outRaw[2] = static_cast<float>(yccInv[6] * tp0 + yccInv[7] * tp1 + yccInv[8] * tp2) + cp.offset[2];
  outRaw[3] = -1.0f;
}

// 1. Profile 5 non-affine IPT-PQ-c2 decode & gamut accuracy
void TestDoviProfile5NonAffineDecode()
{
  std::array<double, 9> yccInv{};
  std::array<double, 9> lmsInv{};
  const DoviSourceColorParams cp = MakeProfile5Params(yccInv, lmsInv);

  constexpr int W = 64;
  constexpr int H = 36;
  std::vector<float> rgba(W * H * 4, 0.0f);

  // Neutral 100 nit BT.709 white -> expect avgNits/maxNits ~100 nit and 100% BT.709
  float pxWhite[4]{};
  EncodeProfile5Ipt(100.0f, 100.0f, 100.0f, cp, yccInv, lmsInv, pxWhite);
  for (int i = 0; i < W * H; ++i)
    std::copy_n(pxWhite, 4, &rgba[static_cast<size_t>(i) * 4]);

  VideoFrameMetrics vfWhite;
  AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 1.0, vfWhite);
  assert(vfWhite.valid && vfWhite.hasPixelStats);
  assert(std::fabs(vfWhite.avgNits - 100.0f) < 1.0f);
  assert(std::fabs(vfWhite.maxNits - 100.0f) < 1.0f);
  assert(vfWhite.bt709Pct > 99.0f);

  // Pure BT.2020 green (0, 200, 0) nits -> expect luma = 0.678*200 = 135.6 nit, 100% BT.2020
  float pxGreen[4]{};
  EncodeProfile5Ipt(0.0f, 200.0f, 0.0f, cp, yccInv, lmsInv, pxGreen);
  for (int i = 0; i < W * H; ++i)
    std::copy_n(pxGreen, 4, &rgba[static_cast<size_t>(i) * 4]);

  VideoFrameMetrics vfGreen;
  AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 2.0, vfGreen);
  assert(vfGreen.valid && vfGreen.hasPixelStats);
  assert(std::fabs(vfGreen.avgNits - 135.6f) < 1.5f);
  assert(vfGreen.bt2020Pct > 99.0f);

  // BT.2020 red (400, 0, 0) nits -> expect luma = 0.2627*400 = 105.08 nit, 100% BT.2020
  float pxRed[4]{};
  EncodeProfile5Ipt(400.0f, 0.0f, 0.0f, cp, yccInv, lmsInv, pxRed);
  for (int i = 0; i < W * H; ++i)
    std::copy_n(pxRed, 4, &rgba[static_cast<size_t>(i) * 4]);

  VideoFrameMetrics vfRed;
  AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 3.0, vfRed);
  assert(vfRed.valid && vfRed.hasPixelStats);
  assert(std::fabs(vfRed.avgNits - 105.08f) < 1.2f);
  assert(vfRed.bt2020Pct > 99.0f);
}

// 2. Profile 7/8 affine BT.2020 Limited YCbCr decode accuracy
void TestDoviAffineYcbcrDecode()
{
  const DoviSourceColorParams cp = MakeBt2020LimitedYccParams();
  constexpr int W = 64;
  constexpr int H = 36;
  std::vector<float> rgba(W * H * 4, 0.0f);

  for (float target : {100.0f, 1000.0f})
  {
    float px[4]{};
    EncodeBt2020LimitedYcc(target, target, target, px);
    for (int i = 0; i < W * H; ++i)
      std::copy_n(px, 4, &rgba[static_cast<size_t>(i) * 4]);

    VideoFrameMetrics vf;
    AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 4.0, vf);
    assert(vf.valid && vf.hasPixelStats);
    assert(std::fabs(vf.avgNits - target) / target < 0.01f);
    assert(std::fabs(vf.maxNits - target) / target < 0.01f);
    assert(vf.bt709Pct > 99.0f);
  }
}

// 3. Low-luminance ClassifyGamutTier normalization anti-regression test (10 nit & 100 nit)
void TestGamutNormalizationAtLowLuminance()
{
  const DoviSourceColorParams cp = MakeBt2020LimitedYccParams();
  constexpr int W = 64;
  constexpr int H = 36;
  std::vector<float> rgba(W * H * 4, 0.0f);

  for (float nits : {10.0f, 100.0f})
  {
    // Pure Display P3 green converted to Linear BT.2020 RGB:
    // BT.2020 = P3_to_2020 * (0, nits, 0) -> (0.2654, 0.7219, 0.0127) * nits
    float pxP3[4]{};
    EncodeBt2020LimitedYcc(0.2654f * nits, 0.7219f * nits, 0.0127f * nits, pxP3);
    for (int i = 0; i < W * H; ++i)
      std::copy_n(pxP3, 4, &rgba[static_cast<size_t>(i) * 4]);

    VideoFrameMetrics vfP3;
    AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 5.0, vfP3);
    assert(vfP3.valid && vfP3.p3Pct > 99.9f);

    // Pure BT.2020 green (0, nits, 0) -> 100% BT.2020
    float px2020[4]{};
    EncodeBt2020LimitedYcc(0.0f, nits, 0.0f, px2020);
    for (int i = 0; i < W * H; ++i)
      std::copy_n(px2020, 4, &rgba[static_cast<size_t>(i) * 4]);

    VideoFrameMetrics vf2020;
    AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, true, 6.0, vf2020);
    assert(vf2020.valid && vf2020.bt2020Pct > 99.9f);
  }
}

// 4. PqToNits 4096-entry LUT precision test across [0, 1] and all 12-bit codes 0..4095
void TestPqLutPrecision()
{
  assert(std::fabs(PqToNits(0.0f) - 0.0f) < 1e-6f);
  assert(std::fabs(PqToNits(1.0f) - 10000.0f) < 1e-3f);

  for (int code = 0; code <= 4095; ++code)
  {
    const float pq = static_cast<float>(code) / 4095.0f;
    const float lut = PqToNits(pq);
    const float exact = PqToNitsExact(pq);
    if (exact >= 0.01f)
      assert(std::fabs(lut - exact) / exact < 1e-4f); // < 0.01% relative error
    else
      assert(std::fabs(lut - exact) < 1e-4f);
  }

  for (int i = 0; i <= 20000; ++i)
  {
    const float pq = static_cast<float>(i) / 20000.0f;
    const float lut = PqToNits(pq);
    const float exact = PqToNitsExact(pq);
    if (exact >= 0.01f)
      assert(std::fabs(lut - exact) / exact < 1e-4f);
    else
      assert(std::fabs(lut - exact) < 1e-4f);
  }
}

// 5. Dual-track PTS deduplication + independent vDistSamples denominator + real P99
void TestDualTrackPtsDedupAndDistDenominator()
{
  CTelemetryTimeline tl;
  CDualTrackVideoState state;
  VideoFrameMetrics latest;

  // Aux sample at t = 100 ms (sec 0): 40% BT.709, 40% P3, 20% BT.2020, real P99 = 850 nit
  VideoFrameMetrics aux0;
  aux0.valid = true;
  aux0.hasPixelStats = true;
  aux0.bt709Pct = 40.0f;
  aux0.p3Pct = 40.0f;
  aux0.bt2020Pct = 20.0f;
  aux0.p99Nits = 850.0f;
  aux0.highlightPct = 5.0f;
  aux0.darkPct = 10.0f;
  aux0.pixelSource = "DV-CCM";
  assert(state.ApplyPixelJob(state.CurrentEpoch(), true, aux0, 100, true, 0.0, tl, latest));

  // Feed 24 main-track frames per second over seconds 0, 1, 2.
  // In second 1, also feed 3 duplicate-PTS frames (60Hz/OSD redraw) that must NOT double-count.
  for (int s = 0; s < 3; ++s)
  {
    for (int f = 0; f < 24; ++f)
    {
      VideoFrameMetrics mainVf;
      mainVf.valid = true;
      mainVf.ptsSec = static_cast<double>(s) + static_cast<double>(f) / 24.0;
      mainVf.avgNits = 120.0f;
      mainVf.maxNits = 500.0f;
      mainVf.minNits = 0.01f;
      mainVf.p99Nits = 440.0f; // L0 88% estimate (lower than real 850)
      mainVf.source = "DV-L1";
      state.ApplyMainTrack(mainVf, 100 + static_cast<uint64_t>(s) * 1000, true, mainVf.ptsSec, tl,
                           latest);
      if (s == 1 && f < 3)
      {
        state.ApplyMainTrack(mainVf, 100 + static_cast<uint64_t>(s) * 1000, true, mainVf.ptsSec, tl,
                             latest);
      }
    }
  }

  // Second aux sample at t = 2100 ms (sec 2): 60% BT.709, 30% P3, 10% BT.2020, real P99 = 700 nit
  VideoFrameMetrics aux2 = aux0;
  aux2.bt709Pct = 60.0f;
  aux2.p3Pct = 30.0f;
  aux2.bt2020Pct = 10.0f;
  aux2.p99Nits = 700.0f;
  assert(state.ApplyPixelJob(state.CurrentEpoch(), true, aux2, 2100, true, 2.1, tl, latest));

  const VideoMovieStats vm = tl.ComputeVideoStats();
  assert(vm.frameCount == 72);
  assert(vm.observedSec == 3);
  assert(std::fabs((vm.bt709Pct + vm.p3Pct + vm.bt2020Pct) - 100.0f) < 0.1f);
  assert(std::fabs(vm.bt709Pct - 50.0f) < 0.1f);
  assert(std::fabs(vm.p3Pct - 35.0f) < 0.1f);
  assert(std::fabs(vm.bt2020Pct - 15.0f) < 0.1f);
  assert(std::fabs(vm.p99MaxNits - 850.0f) < 0.1f);
}

// 6. L5=0 hard black-bar cropping in linear BT.2020 luma & o.a = -1.0 guard
void TestRawPlanesBlackBarCropAndAlphaGuard()
{
  const DoviSourceColorParams cp = MakeBt2020LimitedYccParams();
  constexpr int W = 64;
  constexpr int H = 36;
  std::vector<float> rgba(W * H * 4, 0.0f);

  float blackPx[4]{};
  float activePx[4]{};
  EncodeBt2020LimitedYcc(0.0f, 0.0f, 0.0f, blackPx);
  EncodeBt2020LimitedYcc(100.0f, 100.0f, 100.0f, activePx);

  for (int y = 0; y < H; ++y)
  {
    const bool isBar = (y < 4 || y >= 32);
    for (int x = 0; x < W; ++x)
    {
      std::copy_n(isBar ? blackPx : activePx, 4, &rgba[(static_cast<size_t>(y) * W + x) * 4]);
    }
  }

  VideoFrameMetrics vf;
  AnalyzeDoviSourceThumbnail(rgba.data(), W, H, cp, /*l5Cropped=*/false, 7.0, vf);
  assert(vf.valid && vf.hasPixelStats);
  assert(vf.activeTop == 4);
  assert(vf.activeBottom == 4);
  assert(vf.maxNits > 98.0f && vf.maxNits < 105.0f); // Must NOT blow up to 10000 nits
  assert(std::fabs(vf.avgNits - 100.0f) < 1.5f);     // Active bars excluded from average
}

// 7. 5-second aux TTL expiry anti-freeze test
void TestAuxTtlExpiryClearsFrozenStats()
{
  CTelemetryTimeline tl;
  CDualTrackVideoState state;
  VideoFrameMetrics latest;

  VideoFrameMetrics aux;
  aux.valid = true;
  aux.hasPixelStats = true;
  aux.histogram.fill(1.0f / static_cast<float>(kHistBins));
  aux.bt709Pct = 70.0f;
  aux.p3Pct = 20.0f;
  aux.bt2020Pct = 10.0f;
  aux.p95Nits = 300.0f;
  aux.p99Nits = 450.0f;
  aux.pixelSource = "DV-CCM";
  assert(state.ApplyPixelJob(state.CurrentEpoch(), true, aux, 1000, true, 1.0, tl, latest));

  // Within 5s window (t = 3000 ms): main track inherits aux distribution
  VideoFrameMetrics mainFresh;
  mainFresh.valid = true;
  mainFresh.ptsSec = 3.0;
  mainFresh.avgNits = 100.0f;
  mainFresh.maxNits = 500.0f;
  mainFresh.source = "DV-L1";
  state.ApplyMainTrack(mainFresh, 3000, true, 3.0, tl, latest);
  assert(latest.hasPixelStats);
  assert(latest.histogram[0] > 0.0f);

  // Past 5s window (t = 6500 ms, elapsed = 5500 ms >= 5000 ms): distribution zeroes out
  VideoFrameMetrics mainExpired;
  mainExpired.valid = true;
  mainExpired.ptsSec = 6.5;
  mainExpired.avgNits = 80.0f;
  mainExpired.maxNits = 400.0f;
  mainExpired.source = "DV-L1";
  state.ApplyMainTrack(mainExpired, 6500, true, 6.5, tl, latest);
  assert(!latest.hasPixelStats);
  assert(latest.pixelSource.empty());
  for (float bin : latest.histogram)
    assert(bin == 0.0f);
  assert(latest.bt709Pct == 0.0f && latest.p3Pct == 0.0f && latest.bt2020Pct == 0.0f);
}

// 8. Seek epoch stale FrameJob rejection test
void TestSeekEpochDropsStalePixelJob()
{
  CTelemetryTimeline tl;
  CDualTrackVideoState state;
  VideoFrameMetrics latest;

  const uint64_t oldEpoch = state.CurrentEpoch();
  // Simulate OnSeek() incrementing epoch
  const uint64_t newEpoch = state.BumpEpoch();
  assert(newEpoch > oldEpoch);

  // Establish clean new-epoch frame
  VideoFrameMetrics newMain;
  newMain.valid = true;
  newMain.ptsSec = 100.0;
  newMain.avgNits = 50.0f;
  newMain.maxNits = 200.0f;
  newMain.source = "DV-L1";
  state.ApplyMainTrack(newMain, 2000, true, 100.0, tl, latest);

  // Old in-flight FrameJob finishes after seek with 5000 nit highlight & 100% BT.2020
  VideoFrameMetrics staleAux;
  staleAux.valid = true;
  staleAux.hasPixelStats = true;
  staleAux.maxNits = 5000.0f;
  staleAux.p99Nits = 4500.0f;
  staleAux.bt2020Pct = 100.0f;
  staleAux.histogram.fill(1.0f / static_cast<float>(kHistBins));
  staleAux.pixelSource = "DV-CCM";

  assert(!state.ApplyPixelJob(oldEpoch, true, staleAux, 2050, true, 100.0, tl, latest));
  assert(!latest.hasPixelStats);
  assert(std::fabs(latest.maxNits - 200.0f) < 0.1f);
  assert(latest.bt2020Pct == 0.0f);
  const VideoMovieStats vm = tl.ComputeVideoStats();
  assert(vm.maxNits < 250.0f);
  assert(vm.p99MaxNits < 250.0f);
}

// 9. High-resolution 16384-pt sub-bass FFT & stereo no-LFE fallback test
void TestSubBass16kResAndStereoFallback()
{
  CAudioFrameAnalyzer analyzer;
  constexpr int N = CAudioFrameAnalyzer::kSubBassFftSize;
  constexpr int SR = 48000;

  std::vector<float> chL(N, 0.0f);
  std::vector<float> chR(N, 0.0f);
  std::vector<float> chLfe(N, 0.0f);

  // 28 Hz sub-bass tone at -12 dBFS (LFE) and mixed with 1000 Hz on 2.0 stereo
  for (int i = 0; i < N; ++i)
  {
    const double t = static_cast<double>(i) / SR;
    const float s28 = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 28.0 * t));
    const float s1k = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * t));
    chL[i] = s28 + s1k;
    chR[i] = s28 + s1k;
    chLfe[i] = s28;
  }

  // Case A: Dedicated LFE channel with 16384-pt resolution eliminates bin-1 (11.7 Hz) leakage
  {
    const float* ptrs[3] = {chL.data(), chR.data(), chLfe.data()};
    std::array<std::string, kMaxChannels> names = {"L", "R", "LFE"};
    std::array<float, kMaxChannels> weights = {1.0f, 1.0f, 0.0f};
    AudioFrameMetrics af;
    analyzer.AnalyzeWindow(ptrs, 3, N, SR, 2, names, weights, 1.0, "PCM", af);
    assert(af.valid);
    assert(af.hasLfe);
    assert(std::fabs(af.lfePeakHz - 28.0f) < 0.8f);
    assert(af.lfeBandwidthHz >= 20.0f && af.lfeBandwidthHz <= 30.0f);
  }

  // Case B: 2.0 stereo without LFE still extracts accurate 28 Hz sub-bass without infrasonic leakage
  analyzer.Reset();
  {
    const float* ptrs[2] = {chL.data(), chR.data()};
    std::array<std::string, kMaxChannels> names = {"L", "R"};
    std::array<float, kMaxChannels> weights = {1.0f, 1.0f};
    AudioFrameMetrics af;
    analyzer.AnalyzeWindow(ptrs, 2, N, SR, -1, names, weights, 2.0, "PCM", af);
    assert(af.valid);
    assert(!af.hasLfe);
    assert(std::fabs(af.lfePeakHz - 28.0f) < 0.8f);
    assert(af.lfeBandwidthHz >= 20.0f && af.lfeBandwidthHz <= 30.0f);
  }

  // Verify 64-byte SIMD alignment for av_tx_init(..., flags = 0) across varied heap offsets
  assert(analyzer.AreFftBuffersAligned(64));
  std::vector<std::unique_ptr<char[]>> spacers;
  std::vector<std::unique_ptr<CAudioFrameAnalyzer>> batch;
  const float* ptrs2[2] = {chL.data(), chR.data()};
  std::array<std::string, kMaxChannels> names2 = {"L", "R"};
  std::array<float, kMaxChannels> weights2 = {1.0f, 1.0f};
  for (int i = 0; i < 16; ++i)
  {
    spacers.push_back(std::make_unique<char[]>(17 + static_cast<size_t>(i) * 16));
    auto a = std::make_unique<CAudioFrameAnalyzer>();
    AudioFrameMetrics af;
    a->AnalyzeWindow(ptrs2, 2, N, SR, -1, names2, weights2, static_cast<double>(i), "PCM", af);
    assert(af.valid);
    assert(a->AreFftBuffersAligned(64));
    batch.push_back(std::move(a));
  }
}

} // namespace

int main()
{
  TestOpticsEotfAndGamut();
  TestVideoThumbnailAnalysis();
  TestAudioDspSineAndLfe();
  TestTimelineSeekDeduplicationAndJson();
  TestSystemParsers();
  TestDoviProfile5NonAffineDecode();
  TestDoviAffineYcbcrDecode();
  TestGamutNormalizationAtLowLuminance();
  TestPqLutPrecision();
  TestDualTrackPtsDedupAndDistDenominator();
  TestRawPlanesBlackBarCropAndAlphaGuard();
  TestAuxTtlExpiryClearsFrozenStats();
  TestSeekEpochDropsStalePixelJob();
  TestSubBass16kResAndStereoFallback();
  std::cout << "PASS: AVTelemetry host unit tests (all 14 suites passed)\n";
  return 0;
}
