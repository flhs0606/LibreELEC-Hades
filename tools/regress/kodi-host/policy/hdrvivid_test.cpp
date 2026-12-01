// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades
//
// Host test for HDR Vivid Stage 1 policy, demux classification (CDVHdrVivid),
// player info (HadesPlayerInfo.h, CoreELECLabels.h), and source invariants.

#include "DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDDemuxers/DVHdrVivid.h"
#include "cores/VideoPlayer/DVDDemuxers/DVLayerMerge.h"
#include "guilib/guiinfo/CoreELECLabels.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/HevcSei.h"
#include "windowing/gbm/DVHdrVividMeasure.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

extern "C"
{
#include <libavcodec/codec_par.h>
#include <libavutil/pixfmt.h>
}

void HevcAddStartCodeEmulationPrevention3Byte(std::vector<uint8_t>& buf);

// Stub for CDVLayerMerge::RecordFromRpu (not exercised here; DVHdrVivid::Record links against it)
bool CDVLayerMerge::RecordFromRpu(const dvbridge_rpu_probe&,
                                  const AVCodecParameters*,
                                  AVRational,
                                  AVDOVIDecoderConfigurationRecord&)
{
  return false;
}

using namespace DVBRIDGE;
using namespace KODI::GUILIB::GUIINFO::COREELEC;
using namespace KODI::UTILS::PLAYERINFO;

static int g_checks = 0;
static int g_failures = 0;

static void Check(bool ok, const char* what)
{
  ++g_checks;
  if (!ok)
  {
    ++g_failures;
    std::printf("FAIL: %s\n", what);
  }
}

static std::string ReadFile(const std::string& rel)
{
  std::ifstream in(std::string(KODI_TREE) + "/" + rel);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Build an Annex-B HEVC access unit with an optional DV RPU, a VCL IDR slice, and an HDR Vivid SEI.
static std::vector<uint8_t> MakeHevcAu(bool withDvRpu, bool suffixSei)
{
  std::vector<uint8_t> out;
  auto pushStartCode = [&out]()
  {
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
  };

  if (withDvRpu)
  {
    pushStartCode();
    // NAL type 62 (UNSPEC62 - DV RPU)
    out.push_back(62 << 1);
    out.push_back(0x01);
    out.push_back(0x19);
    out.push_back(0x08);
  }

  // Minimal VCL picture NAL (IDR_W_RADL = 19, layer = 0)
  pushStartCode();
  out.push_back(19 << 1);
  out.push_back(0x01);
  out.push_back(0xAA);

  // HDR Vivid T.35 payload (13 bytes): country 0x26, terminal 0x0004, oriented 0x0005, start_code 1,
  // min=10, avg=900, var=200, max=2500, tm_mode=1
  const uint8_t payload[] = {
      0x26, 0x00, 0x04, 0x00, 0x05, 0x01,
      0x00, 0xA3, 0x84, // min=10 (0x00A), avg=900 (0x384)
      0x0C, 0x89, 0xC4, // var=200 (0x0C8), max=2500 (0x9C4)
      0x80,             // tm_mode=1
  };
  std::vector<uint8_t> seiBody;
  seiBody.push_back(4); // user_data_registered_itu_t_t35
  seiBody.push_back(sizeof(payload));
  seiBody.insert(seiBody.end(), std::begin(payload), std::end(payload));
  seiBody.push_back(0x80); // rbsp_trailing_bits
  HevcAddStartCodeEmulationPrevention3Byte(seiBody);

  pushStartCode();
  const uint8_t seiType = suffixSei ? 40 : 39;
  out.push_back(seiType << 1);
  out.push_back(0x01);
  out.insert(out.end(), seiBody.begin(), seiBody.end());
  return out;
}

int main()
{
  // 1. CDVHdrVivid classification: only BT.2020 PQ is HDR_VIVID; HLG+Vivid is NOT_PQ; DV RPU wins
  {
    AVCodecParameters parPq{};
    parPq.color_primaries = AVCOL_PRI_BT2020;
    parPq.color_trc = AVCOL_TRC_SMPTE2084;

    AVCodecParameters parHlg{};
    parHlg.color_primaries = AVCOL_PRI_BT2020;
    parHlg.color_trc = AVCOL_TRC_ARIB_STD_B67;

    const auto prefixAu = MakeHevcAu(false, false);
    const auto suffixAu = MakeHevcAu(false, true);
    const auto dvAu = MakeHevcAu(true, false);

    const auto parsedPrefix = CDVHdrVivid::Read(prefixAu.data(), prefixAu.size(), 0);
    const auto parsedSuffix = CDVHdrVivid::Read(suffixAu.data(), suffixAu.size(), 0);
    const auto parsedDv = CDVHdrVivid::Read(dvAu.data(), dvAu.size(), 0);

    Check(CDVHdrVivid::Judge(parsedPrefix, &parPq) == CDVHdrVivid::Verdict::HDR_VIVID,
          "BT.2020 PQ prefix HDR Vivid SEI judged HDR_VIVID");
    Check(CDVHdrVivid::Judge(parsedSuffix, &parPq) == CDVHdrVivid::Verdict::HDR_VIVID,
          "BT.2020 PQ suffix HDR Vivid SEI judged HDR_VIVID");
    Check(CDVHdrVivid::Judge(parsedPrefix, &parHlg) == CDVHdrVivid::Verdict::NOT_PQ,
          "HLG+Vivid judged NOT_PQ, never HDR_VIVID");
    Check(CDVHdrVivid::Judge(parsedDv, &parPq) == CDVHdrVivid::Verdict::DOLBY_VISION,
          "native DV RPU + HDR Vivid SEI judged DOLBY_VISION");
  }

  // 2. Policy & ChoiceSource priority: DV > HDR10+ > HDR Vivid > HDR10
  {
    Check(ChoiceSourceOf(8, 0, true, false, false, true) == ChoiceSource::DOLBY_VISION,
          "profile > 0 wins over HDR Vivid");
    Check(ChoiceSourceOf(0, 0, true, true, false, true) == ChoiceSource::HDR10PLUS,
          "HDR10+ wins over HDR Vivid");
    Check(ChoiceSourceOf(0, 0, true, false, false, true) == ChoiceSource::HDR_VIVID,
          "BT.2020 PQ HDR Vivid gives ChoiceSource::HDR_VIVID");
    Check(ChoiceSourceOf(0, 4, true, false, false, false) == ChoiceSource::HDR_VIVID,
          "origin 4 gives ChoiceSource::HDR_VIVID");
    Check(ChoiceSourceOf(0, 4, true, true, false, false) == ChoiceSource::HDR10PLUS,
          "origin 4 with HDR10+ gives ChoiceSource::HDR10PLUS");

    Check(ChoiceOffered(OutputChoice::AUTOMATIC, ChoiceSource::HDR_VIVID, 0, 0, false),
          "HDR_VIVID offers AUTOMATIC");
    Check(ChoiceOffered(OutputChoice::DOLBY_VISION, ChoiceSource::HDR_VIVID, 0, 0, false),
          "HDR_VIVID offers DOLBY_VISION");
    Check(ChoiceOffered(OutputChoice::KODI, ChoiceSource::HDR_VIVID, 0, 0, false),
          "HDR_VIVID offers KODI");
    Check(ChoiceOffered(OutputChoice::SDR, ChoiceSource::HDR_VIVID, 0, 0, false),
          "HDR_VIVID offers SDR");
    Check(!ChoiceOffered(OutputChoice::MEASURED, ChoiceSource::HDR_VIVID, 0, 0, false),
          "HDR_VIVID does not offer MEASURED");
    Check(KeptChoiceHolds(OutputChoice::DOLBY_VISION, ChoiceSource::HDR_VIVID, 0, 0),
          "KeptChoiceHolds retains DOLBY_VISION for HDR_VIVID");
  }

  // 3. CoreELECLabels & HadesPlayerInfo support for "hdrvivid"
  {
    Check(StreamHdrName(StreamHdr::HDR10, 4, false, false) == "hdrvivid",
          "StreamHdrName(origin=4) returns hdrvivid");
    Check(StreamHdrName(StreamHdr::HDR10, 0, false, true) == "hdrvivid",
          "StreamHdrName(hdrVividNow=true) returns hdrvivid");
    Check(StreamHdrName(StreamHdr::HDR10, 0, true, true) == "hdr10plus",
          "StreamHdrName: HDR10+ beats HDR Vivid");
    Check(DETAIL::HdrText("hdrvivid") == "HDR Vivid", "HdrText(hdrvivid) is HDR Vivid");
    Check(VideoBadge("hdrvivid", false, 0, 0, "") == "HDR Vivid",
          "VideoBadge(hdrvivid) returns HDR Vivid");

    SummaryInput in;
    in.video = true;
    in.source = "hdrvivid";
    in.dvState = "native";
    in.signal = "dv";
    Check(HeadCode(in) == "dv", "HeadCode(hdrvivid native dv) returns dv");

    in.dvState.clear();
    in.signal = "pq";
    Check(HeadCode(in) == "hdr10", "HeadCode(hdrvivid over PQ) returns hdr10");

    in.signal = "sdr";
    in.hdrAsSdr = false;
    Check(HeadCode(in) == "hdr_lost", "HeadCode(hdrvivid as sdr unintended) returns hdr_lost");

    in.hdrAsSdr = true;
    Check(HeadCode(in) == "hdr_as_sdr", "HeadCode(hdrvivid as sdr chosen) returns hdr_as_sdr");

    in.signal.clear();
    in.hdrAsSdr = false;
    in.hdrNotSent.clear();
    const auto notes = Notes(in);
    bool hasUnknownOutput = false;
    for (const auto& n : notes)
      if (n.code == "unknown_output")
        hasUnknownOutput = true;
    Check(hasUnknownOutput, "Notes(hdrvivid with unknown output signal) emits unknown_output");
  }

  // 4. Source invariants in Demuxer, Codec, Renderer, and WinSystem
  {
    const std::string dmx = ReadFile("xbmc/cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.cpp");
    const size_t probePos = dmx.find("bool CDVDDemuxFFmpeg::ProbeHdrVivid(");
    const size_t judgePos = dmx.find("CDVHdrVivid::Judge(unit, avStream->codecpar)", probePos);
    const size_t foundPos = dmx.find("DVBRIDGE::HdrVividFound();", probePos);
    const size_t unmakeMeasuredInVivid =
        dmx.find("UnmakeMeasured(stream, streamIdx, \"it has HDR Vivid metadata of its own\")", probePos);
    const size_t asDvCheck = dmx.find("if (!DVBRIDGE::HdrVividAsDolbyVision())", probePos);
    Check(probePos != std::string::npos && judgePos != std::string::npos &&
              foundPos != std::string::npos && foundPos > judgePos,
          "ProbeHdrVivid calls HdrVividFound() only after Judge() confirms HDR_VIVID");
    Check(unmakeMeasuredInVivid != std::string::npos && asDvCheck != std::string::npos &&
              unmakeMeasuredInVivid < asDvCheck,
          "ProbeHdrVivid calls UnmakeMeasured() before HdrVividAsDolbyVision() gating");

    const size_t h10Pos = dmx.find("void CDVDDemuxFFmpeg::ProbeHdr10Plus(");
    const size_t seenGuard =
        dmx.find("if (m_dvHdrVividSeen.count(streamIdx) || m_dvFromHdrVivid.count(streamIdx))", h10Pos);
    const size_t measurablePos = dmx.find("CDVHdr10Plus::Measurable(", h10Pos);
    Check(h10Pos != std::string::npos && seenGuard != std::string::npos &&
              measurablePos != std::string::npos && seenGuard < measurablePos,
          "ProbeHdr10Plus guards Measurable() against m_dvHdrVividSeen");

    const size_t unmakeVividPos = dmx.find("void CDVDDemuxFFmpeg::UnmakeFromHdrVivid(");
    const size_t clearT35Pos = dmx.find("video->doviHdrVividT35 = {};", unmakeVividPos);
    Check(unmakeVividPos != std::string::npos && clearT35Pos != std::string::npos,
          "UnmakeFromHdrVivid clears video->doviHdrVividT35");

    const size_t addStreamPos = dmx.find("CDemuxStream* CDVDDemuxFFmpeg::AddStream(");
    const size_t restoreT35Pos = dmx.find("st->doviHdrVividT35 = FFmpegExtraData", addStreamPos);
    Check(addStreamPos != std::string::npos && restoreT35Pos != std::string::npos,
          "AddStream restores st->doviHdrVividT35");

    const std::string ws = ReadFile("xbmc/windowing/gbm/WinSystemGbmGLESContext.cpp");
    const size_t madePos = ws.find("std::string DVBRIDGE::MadeDolbyVisionFromNow()");
    const size_t madeEnd = ws.find("}", madePos);
    const size_t madeVivid = ws.find("origin == 4", madePos);
    Check(madePos != std::string::npos && madeVivid != std::string::npos && madeVivid < madeEnd &&
              ws.find("\"hdrvivid\"", madeVivid) < madeEnd,
          "MadeDolbyVisionFromNow returns hdrvivid for origin == 4");

    const std::string rm = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp");
    const size_t aaPos = rm.find("CRenderManager::ActiveAreaOf(");
    const size_t l5Pos = rm.find("CRenderManager::L5BarsOf(");
    Check(aaPos != std::string::npos && l5Pos != std::string::npos &&
              rm.find("picture.doviFromHdrVivid", aaPos) < l5Pos &&
              rm.find("picture.doviFromHdrVivid", l5Pos) != std::string::npos,
          "ActiveAreaOf and L5BarsOf filter picture.doviFromHdrVivid");

    const std::string cdc = ReadFile("xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp");
    Check(cdc.find("m_hdrVividT35s[avpkt->pts]") != std::string::npos &&
              cdc.find("m_hdrVividT35s.clear()") != std::string::npos &&
              cdc.find("!m_dvHdrVividScene->made") != std::string::npos,
          "DVDVideoCodecFFmpeg caches T.35 by pts and never falls back to probe T.35 once s->made exists");
    Check(cdc.find("picture->doviHdrVividCut =") != std::string::npos &&
              cdc.find("picture->doviMeasured = !DVBRIDGE::MeasurementUnavailable();") != std::string::npos,
          "MakeHdrVividMetadata marks doviHdrVividCut and enables doviMeasured unless unavailable");

    const std::string lrg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.cpp");
    const std::string rvg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVAAPIGLES.cpp");
    Check(lrg.find("buffer.doviFromHdrVivid, buffer.doviHdrVividCut") != std::string::npos &&
              lrg.find("buf.doviFromHdrVivid = picture.doviFromHdrVivid;") != std::string::npos &&
              lrg.find("buf.doviHdrVividCut = picture.doviHdrVividCut;") != std::string::npos &&
              rvg.find("buffer.doviFromHdrVivid, buffer.doviHdrVividCut") != std::string::npos,
          "Renderers propagate doviFromHdrVivid and doviHdrVividCut into RenderDVBridge()");

    Check(ws.find("else if (fromHdrVivid)\n    DVHdrVividMetadata(layer, metadata, hdrVividCut);") !=
                  std::string::npos &&
              ws.find("DVCheckL5(layer, metadata, still || measuredPicture || hdr10Plus != 0 || fromHdrVivid);") !=
                  std::string::npos &&
              ws.find("dvbridge_measured_take_cut(m_dvMeasured.get(), layer.pts, &l1)") !=
                  std::string::npos &&
              ws.find("dvbridge_measured_apply_level1") != std::string::npos,
          "WinSystemGbmGLESContext wires DVHdrVividMetadata, take_cut, apply_level1, and L5 skip");
  }

  // 5. Stage 2 GPU measurement state machine (CDVHdrVividMeasure)
  {
    using KODI::WINDOWING::GBM::CDVHdrVividMeasure;
    CDVHdrVividMeasure m;

    // Frame 0 cut, measurement still pending (no previous scene measured): keep HDR Vivid L1
    Check(m.Before(true) == CDVHdrVividMeasure::Take::CUT, "cut frame requests Take::CUT");
    auto out = m.After(true, {false, false, false, 0, 0, 0});
    Check(!out.apply && !m.IsSceneMeasured(),
          "first cut frame pending measurement keeps HDR Vivid L1");

    // Frame 1 same scene, measurement now ready: switch to measured L1 with refresh
    Check(m.Before(false) == CDVHdrVividMeasure::Take::DETECT, "non-cut frame requests Take::DETECT");
    out = m.After(false, {true, true, true, 10, 2200, 1100});
    Check(out.apply && out.refresh && out.min == 10 && out.max == 2200 && out.avg == 1100 &&
              m.IsSceneMeasured(),
          "delayed measurement arriving on frame 1 switches to measured L1");

    // Frame 2 steady state in same scene
    out = m.After(false, {true, true, false, 10, 2210, 1105});
    Check(out.apply && !out.refresh && out.avg == 1105, "steady frame applies updated L1 without refresh");

    // Scene 2 cut while GPU measurement lags behind (measured==true STILL holds Scene 1's L1!):
    // MUST NOT apply Scene 1's stale L1 onto Scene 2; keep decoder's HDR Vivid L1!
    Check(m.Before(true) == CDVHdrVividMeasure::Take::CUT, "Scene 2 cut requests Take::CUT");
    out = m.After(true, {false, true, false, 10, 2210, 1105});
    Check(!out.apply && !m.IsSceneMeasured(),
          "Scene 2 cut pending measurement refuses stale Scene 1 L1 and holds HDR Vivid placeholder");

    // Frame +1 after Scene 2 cut, measurement still pending after 1 frame
    out = m.After(false, {false, true, false, 10, 2210, 1105});
    Check(!out.apply && !m.IsSceneMeasured(),
          "Scene 2 frame 1 still pending measurement holds HDR Vivid placeholder");

    // Frame +2: Scene 2's cut frame finished on GPU (refresh=true even if this PTS's own was late)
    out = m.After(false, {false, true, true, 5, 3100, 1800});
    Check(out.apply && out.refresh && out.max == 3100 && out.avg == 1800 && m.IsSceneMeasured(),
          "Scene 2 transitions cleanly to measured L1 when new scene measurement arrives");
    Check(m.GetCounts().measuredCuts == 0,
          "delayed Scene 2 cut refresh is not miscounted as internal measuredCut");

    // Internal GPU-detected cut within an already measured scene
    out = m.After(false, {true, true, true, 8, 2500, 1400});
    Check(out.apply && out.refresh && m.GetCounts().measuredCuts == 1,
          "internal GPU scene cut refreshes and increments measuredCuts");

    m.Reset();
    Check(!m.IsSceneMeasured(), "Reset clears IsSceneMeasured()");
  }

  // 6. Stage 3 shared Ch 9/10 shader wiring & BT.2020 PQ isolation
  {
    const std::string cdc = ReadFile("xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp");
    Check(cdc.find("dvbridge_hdrvivid_parse_t35(mapVividT35, mapVividT35Size") != std::string::npos &&
              cdc.find("if (pVideoPicture->color_transfer == AVCOL_TRC_SMPTE2084)\n  {\n    if (mapVividT35") !=
                  std::string::npos &&
              cdc.find("m_hdrVividMapLast.reset();") != std::string::npos,
          "DVDVideoCodecFFmpeg parses HDR Vivid T.35 only for PQ pictures and clears m_hdrVividMapLast");

    const std::string dvg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp");
    Check(dvg.find("dvbridge_render_set_hdrvivid(m_renderer, &base.hdrvivid);") != std::string::npos,
          "DVBridgeGLES forwards layer.hdrvivid via dvbridge_render_set_hdrvivid()");

    const std::string lrg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.cpp");
    const std::string rvg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVAAPIGLES.cpp");
    const std::string drg = ReadFile("xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIMEGLES.cpp");
    Check(lrg.find("DVHdrVivid(idx, layer.hdrvivid);") != std::string::npos &&
              lrg.find("PlainHdrVivid(buffer.hdrVividDynamic, buffer.m_srcColTransfer, plain);") !=
                  std::string::npos &&
              lrg.find("!picture.hdr10PlusDynamic && !picture.hdrVividDynamic") != std::string::npos &&
              rvg.find("DVHdrVivid(idx, layer.hdrvivid);") != std::string::npos &&
              rvg.find("if (buffer.sceneMeasured && !plain.hdr10plus.present && !plain.hdrvivid.present)") !=
                  std::string::npos &&
              drg.find("plain.hdrvivid = *buf.hdrVividDynamic;") != std::string::npos,
          "All three GLES renderers wire DVHdrVivid/PlainHdrVivid and suppress conflicting scene measurement");

    const std::string ws = ReadFile("xbmc/windowing/gbm/WinSystemGbmGLESContext.cpp");
    Check(ws.find("(picture->hdrVividDynamic && picture->hdrVividDynamic->present)") != std::string::npos &&
              ws.find("if (p.mdl <= 0 && p.maxCll <= 0 && picture.hdrVividDynamic") != std::string::npos &&
              ws.find("else if (mapping.enabled && !plain.hdrvivid.present)") != std::string::npos,
          "WinSystemGbmGLESContext enables plain mapping without MDCV and skips GPU L1 measurement when hdrvivid.present");

    const std::string dr = ReadFile("tools/dvbridge/dvbridge_render.c");
    Check(dr.find("ll_vivid_retry(r, ok)") != std::string::npos &&
              dr.find("ll_vivid_kept(r, ok)") != std::string::npos &&
              dr.find("plain_vivid_retry(r, r->hdr10_ready)") != std::string::npos &&
              dr.find("plain_vivid_kept(r, r->hdr10_ready)") != std::string::npos,
          "dvbridge_render provides lossless retry fallback for both LLDV and Plain HDR Vivid shaders");
  }

  std::printf("hdrvivid_policy: %d checks, %d failed\n%s\n", g_checks, g_failures,
              g_failures ? "FAILED" : "ALL PASSED");
  return g_failures != 0;
}
