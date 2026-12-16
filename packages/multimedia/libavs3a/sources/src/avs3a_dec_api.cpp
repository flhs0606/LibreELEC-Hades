// SPDX-License-Identifier: GPL-2.0-or-later
#include "avs3a_dec_api.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "render/bs2051.hpp"
#include "render/gain_calculators.hpp"
#include "render/layout.hpp"
#include "render/metadata.hpp"

extern "C" {
#include "avs3_cnst_com.h"
#include "avs3_prot_com.h"
#include "avs3_prot_dec.h"
#include "avs3_stat_dec.h"
}

namespace {

constexpr float kPcm16Norm = 1.0f / 32768.0f;
constexpr double kRadToDeg = 180.0 / 3.14159265358979323846264338327950288;

render::PolarPosition cartesianToAdmPolar(double x, double y, double z) {
  const double dist = std::sqrt(x * x + y * y + z * z);
  if (dist < 1e-9) {
    return render::PolarPosition{0.0, 0.0, 0.0};
  }
  const double az = -std::atan2(x, y) * kRadToDeg;
  const double el = std::atan2(z, std::hypot(x, y)) * kRadToDeg;
  return render::PolarPosition{az, el, dist};
}

void classifyOutputLayout(const AVS3Decoder &dec,
                          Avs3aOutputLayout &layout,
                          int &out_channels,
                          int &has_height) {
  has_height = 0;
  if (dec.isMixedContent) {
    has_height = 1;
    if (dec.soundBedType == 1 &&
        (dec.channelNumConfig == CHANNEL_CONFIG_MC_7_1 ||
         dec.channelNumConfig == CHANNEL_CONFIG_MC_7_1_2 ||
         dec.channelNumConfig == CHANNEL_CONFIG_MC_7_1_4)) {
      layout = AVS3A_LAYOUT_7_1_4;
      out_channels = 12;
    } else {
      layout = AVS3A_LAYOUT_5_1_4;
      out_channels = 10;
    }
    return;
  }

  if (dec.avs3CodecFormat == AVS3_HOA_FORMAT) {
    has_height = 1;
    layout = AVS3A_LAYOUT_5_1_4;
    out_channels = 10;
    return;
  }

  switch (dec.channelNumConfig) {
    case CHANNEL_CONFIG_MONO:
      layout = AVS3A_LAYOUT_MONO;
      out_channels = 1;
      break;
    case CHANNEL_CONFIG_STEREO:
      layout = AVS3A_LAYOUT_STEREO;
      out_channels = 2;
      break;
    case CHANNEL_CONFIG_MC_4_0:
      layout = AVS3A_LAYOUT_4_0;
      out_channels = 4;
      break;
    case CHANNEL_CONFIG_MC_5_1:
      layout = AVS3A_LAYOUT_5_1;
      out_channels = 6;
      break;
    case CHANNEL_CONFIG_MC_7_1:
      layout = AVS3A_LAYOUT_7_1;
      out_channels = 8;
      break;
    case CHANNEL_CONFIG_MC_5_1_2:
      layout = AVS3A_LAYOUT_5_1_2;
      out_channels = 8;
      has_height = 1;
      break;
    case CHANNEL_CONFIG_MC_5_1_4:
      layout = AVS3A_LAYOUT_5_1_4;
      out_channels = 10;
      has_height = 1;
      break;
    case CHANNEL_CONFIG_MC_7_1_2:
      layout = AVS3A_LAYOUT_7_1_2;
      out_channels = 10;
      has_height = 1;
      break;
    case CHANNEL_CONFIG_MC_7_1_4:
      layout = AVS3A_LAYOUT_7_1_4;
      out_channels = 12;
      has_height = 1;
      break;
    default:
      layout = AVS3A_LAYOUT_STEREO;
      out_channels = std::max<int>(1, dec.numChansOutput);
      break;
  }
}

/* Map AVS3/BS.2051 bed channel index -> FFmpeg native planar channel index for target layout. */
void mapBedToFFmpegPlanes(ChannelNumConfig bedCfg,
                          int bedChans,
                          Avs3aOutputLayout targetLayout,
                          const float synth[MAX_CHANNELS][FRAME_LEN],
                          int frameLen,
                          float * const *out_planes,
                          int outChans) {
  for (int c = 0; c < outChans; ++c) {
    std::memset(out_planes[c], 0, static_cast<size_t>(frameLen) * sizeof(float));
  }
  if (bedChans <= 0) {
    return;
  }

  /* BS.2051 7.x layouts place SL,SR at [4,5] and BL,BR at [6,7]; FFmpeg places BL,BR at [4,5] and SL,SR at [6,7]. */
  int chMap[MAX_CHANNELS];
  for (int i = 0; i < MAX_CHANNELS; ++i) {
    chMap[i] = i;
  }

  if (targetLayout == AVS3A_LAYOUT_7_1 ||
      targetLayout == AVS3A_LAYOUT_7_1_2 ||
      targetLayout == AVS3A_LAYOUT_7_1_4) {
    if (bedCfg == CHANNEL_CONFIG_MC_7_1 ||
        bedCfg == CHANNEL_CONFIG_MC_7_1_2 ||
        bedCfg == CHANNEL_CONFIG_MC_7_1_4) {
      chMap[4] = 6; /* SL -> FFmpeg SL */
      chMap[5] = 7; /* SR -> FFmpeg SR */
      chMap[6] = 4; /* BL -> FFmpeg BL */
      chMap[7] = 5; /* BR -> FFmpeg BR */
      /* Height channels [8..11] (TFL, TFR, TBL, TBR) match FFmpeg [8..11] directly */
    }
  } else if (targetLayout == AVS3A_LAYOUT_5_1_4) {
    if (bedCfg == CHANNEL_CONFIG_STEREO) {
      chMap[0] = 0; /* FL */
      chMap[1] = 1; /* FR */
    } else if (bedCfg == CHANNEL_CONFIG_MC_4_0) {
      chMap[0] = 0; /* FL */
      chMap[1] = 1; /* FR */
      chMap[2] = 4; /* BL */
      chMap[3] = 5; /* BR */
    }
    /* MC_5_1 (0..5), MC_5_1_2 (0..7), MC_5_1_4 (0..9) match FFmpeg 5.1.4 [0..9] 1:1 */
  }

  for (int srcCh = 0; srcCh < bedChans && srcCh < MAX_CHANNELS; ++srcCh) {
    const int dstCh = chMap[srcCh];
    if (dstCh >= 0 && dstCh < outChans) {
      float *dst = out_planes[dstCh];
      const float *src = synth[srcCh];
      for (int s = 0; s < frameLen; ++s) {
        dst[s] = src[s] * kPcm16Norm;
      }
    }
  }
}

}  // namespace

struct Avs3aDecoderContext {
  std::string model_path;
  AVS3DecoderHandle dec = nullptr;
  bool initialized = false;

  /* Cached stream config to detect mid-stream format changes */
  short cached_format = -1;
  short cached_chans = -1;
  short cached_objs = -1;
  ChannelNumConfig cached_bed_cfg = CHANNEL_CONFIG_UNKNOWN;
  long cached_fs = 0;
  long cached_br = 0;

  /* SineMedia ITU-R BS.2051 / BS.2127 3D VBAP & HOA renderers */
  std::unique_ptr<render::GainCalculatorObjects> obj_calc_514;
  std::unique_ptr<render::GainCalculatorObjects> obj_calc_714;
  std::unique_ptr<render::GainCalculatorHOA> hoa_calc_514;
  std::vector<std::vector<float>> hoa_matrix;
  int hoa_cached_chans = 0;

  /* Previous object gains for click-free linear frame interpolation */
  float prev_obj_gains[MAX_CHANNELS][AVS3A_MAX_OUT_CHANNELS] = {};
  bool has_prev_obj_gains = false;

  void resetDecoder() {
    if (dec) {
      Avs3DecoderDestroy(dec);
      dec = nullptr;
    }
    initialized = false;
    has_prev_obj_gains = false;
    hoa_cached_chans = 0;
  }
};

extern "C" {

Avs3aDecoderContext *avs3a_decoder_create(const char *model_path) {
  auto *ctx = new (std::nothrow) Avs3aDecoderContext();
  if (!ctx) {
    return nullptr;
  }
  if (model_path && model_path[0] != '\0') {
    ctx->model_path = model_path;
  } else if (const char *env_p = std::getenv("AVS3A_MODEL_PATH"); env_p && env_p[0] != '\0') {
    ctx->model_path = env_p;
  } else {
    ctx->model_path = "/usr/share/avs3a/model.bin";
  }

  try {
    ctx->obj_calc_514 = std::make_unique<render::GainCalculatorObjects>(render::getLayout("4+5+0"));
    ctx->obj_calc_714 = std::make_unique<render::GainCalculatorObjects>(render::getLayout("4+7+0"));
  } catch (...) {
    delete ctx;
    return nullptr;
  }
  return ctx;
}

void avs3a_decoder_destroy(Avs3aDecoderContext *ctx) {
  if (!ctx) {
    return;
  }
  ctx->resetDecoder();
  delete ctx;
}

void avs3a_decoder_flush(Avs3aDecoderContext *ctx) {
  if (!ctx) {
    return;
  }
  ctx->has_prev_obj_gains = false;
  if (ctx->dec) {
    for (int ch = 0; ch < MAX_CHANNELS; ++ch) {
      if (ctx->dec->hDecCore[ch]) {
        SetZero(ctx->dec->hDecCore[ch]->synthBuffer, MAX_OVL_SIZE);
        SetZero(ctx->dec->hDecCore[ch]->origSpectrum, FRAME_LEN);
      }
    }
    if (ctx->dec->hBitstream) {
      ResetBitstream(ctx->dec->hBitstream);
    }
  }
}

int avs3a_probe_frame_header(const uint8_t *buf, int buf_size, Avs3aFrameInfo *info) {
  if (!buf || buf_size < 7) {
    return -1;
  }
  AVS3Decoder probe = {};
  int32_t header_bytes = 0;
  uint16_t crc_bs = 0;
  if (Avs3ParseBsFrameHeaderMem(&probe, buf, buf_size, 1, &header_bytes, &crc_bs) != AVS3_TRUE) {
    return -1;
  }
  if (probe.bitsPerFrame <= 0) {
    return -1;
  }
  const int payload_bytes = static_cast<int>(std::ceil(static_cast<float>(probe.bitsPerFrame) / 8.0f));
  const int total_bytes = header_bytes + payload_bytes;
  if (total_bytes <= header_bytes || total_bytes > MAX_BS_BYTES + MAX_NBYTES_FRAME_HEADER) {
    return -1;
  }

  if (info) {
    Avs3aOutputLayout layout = AVS3A_LAYOUT_STEREO;
    int out_ch = 2;
    int has_height = 0;
    classifyOutputLayout(probe, layout, out_ch, has_height);
    info->sample_rate = static_cast<int>(probe.outputFs);
    info->channels = out_ch;
    info->nb_samples = probe.frameLength;
    info->bit_depth = probe.bitDepth;
    info->bitrate = static_cast<int>(probe.totalBitrate);
    info->has_objects = probe.isMixedContent ? 1 : 0;
    info->num_objects = probe.isMixedContent ? probe.numObjsOutput : 0;
    info->has_height = has_height;
    info->layout = layout;
  }
  return total_bytes;
}

int avs3a_decoder_decode_frame(Avs3aDecoderContext *ctx,
                               const uint8_t *pkt_data,
                               int pkt_size,
                               float * const *out_planes,
                               int max_planes,
                               int max_samples,
                               Avs3aFrameInfo *out_info) {
  if (!ctx || !pkt_data || pkt_size < 7 || !out_planes) {
    return -1;
  }

  AVS3Decoder probe = {};
  int32_t header_bytes = 0;
  uint16_t crc_bs = 0;
  if (Avs3ParseBsFrameHeaderMem(&probe, pkt_data, pkt_size, 1, &header_bytes, &crc_bs) != AVS3_TRUE) {
    return -1;
  }
  const int payload_bytes = static_cast<int>(std::ceil(static_cast<float>(probe.bitsPerFrame) / 8.0f));
  const int total_bytes = header_bytes + payload_bytes;
  if (payload_bytes <= 0 || payload_bytes > MAX_BS_BYTES || total_bytes > pkt_size) {
    return -1;
  }

  /* Re-initialize core decoder if uninitialized or stream topology changed */
  if (!ctx->initialized || !ctx->dec ||
      ctx->cached_format != probe.avs3CodecFormat ||
      ctx->cached_chans != probe.numChansOutput ||
      ctx->cached_objs != probe.numObjsOutput ||
      ctx->cached_bed_cfg != probe.channelNumConfig ||
      ctx->cached_fs != probe.outputFs ||
      (probe.avs3CodecFormat == AVS3_HOA_FORMAT && ctx->cached_br != probe.totalBitrate)) {
    ctx->resetDecoder();
    ctx->dec = static_cast<AVS3DecoderHandle>(std::calloc(1, sizeof(AVS3Decoder)));
    if (!ctx->dec) {
      return -1;
    }
    if (Avs3ParseBsFrameHeaderMem(ctx->dec, pkt_data, pkt_size, 1, &header_bytes, &crc_bs) != AVS3_TRUE) {
      std::free(ctx->dec);
      ctx->dec = nullptr;
      return -1;
    }
    if (Avs3InitDecoderWithModel(ctx->dec, ctx->model_path.c_str()) != 0) {
      std::free(ctx->dec);
      ctx->dec = nullptr;
      return -1;
    }
    ctx->initialized = true;
    ctx->cached_format = ctx->dec->avs3CodecFormat;
    ctx->cached_chans = ctx->dec->numChansOutput;
    ctx->cached_objs = ctx->dec->numObjsOutput;
    ctx->cached_bed_cfg = ctx->dec->channelNumConfig;
    ctx->cached_fs = ctx->dec->outputFs;
    ctx->cached_br = ctx->dec->totalBitrate;
  } else {
    /* Update dynamic frame bitrate / bitsPerFrame on existing handle */
    if (Avs3ParseBsFrameHeaderMem(ctx->dec, pkt_data, pkt_size, 0, &header_bytes, &crc_bs) != AVS3_TRUE) {
      return -1;
    }
  }

  Avs3aOutputLayout layout = AVS3A_LAYOUT_STEREO;
  int out_chans = 2;
  int has_height = 0;
  classifyOutputLayout(*ctx->dec, layout, out_chans, has_height);

  const int frame_len = ctx->dec->frameLength;
  if (out_chans > max_planes || frame_len > max_samples) {
    return -1;
  }

  /* Copy payload into bitstream buffer and decode float synthesis */
  ResetBitstream(ctx->dec->hBitstream);
  std::memcpy(ctx->dec->hBitstream->bitstream, pkt_data + header_bytes, static_cast<size_t>(payload_bytes));

  float synth[MAX_CHANNELS][FRAME_LEN];
  Avs3DecodeFloat(ctx->dec, synth);

  if (ctx->dec->avs3CodecFormat == AVS3_HOA_FORMAT) {
    /* Render HOA transport channels via AllRAD to 5.1.4 ("4+5+0") */
    const int hoa_chans = ctx->dec->numChansOutput;
    if (!ctx->hoa_calc_514) {
      try {
        ctx->hoa_calc_514 = std::make_unique<render::GainCalculatorHOA>(render::getLayout("4+5+0"));
      } catch (...) {
        return -1;
      }
    }
    if (ctx->hoa_cached_chans != hoa_chans) {
      render::HOATypeMetadata hoa_meta;
      hoa_meta.normalization = "SN3D";
      for (int acn = 0; acn < hoa_chans; ++acn) {
        const int n = static_cast<int>(std::sqrt(static_cast<double>(acn)));
        const int m = acn - n * n - n;
        hoa_meta.orders.push_back(n);
        hoa_meta.degrees.push_back(m);
      }
      ctx->hoa_matrix.assign(static_cast<size_t>(out_chans), std::vector<float>(static_cast<size_t>(hoa_chans), 0.0f));
      try {
        ctx->hoa_calc_514->calculate(hoa_meta, ctx->hoa_matrix);
        ctx->hoa_cached_chans = hoa_chans;
      } catch (...) {
        return -1;
      }
    }
    for (int dst = 0; dst < out_chans; ++dst) {
      float *out_p = out_planes[dst];
      std::memset(out_p, 0, static_cast<size_t>(frame_len) * sizeof(float));
      for (int acn = 0; acn < hoa_chans && acn < MAX_CHANNELS; ++acn) {
        const float g = ctx->hoa_matrix[static_cast<size_t>(dst)][static_cast<size_t>(acn)] * kPcm16Norm;
        if (std::fabs(g) < 1e-8f) {
          continue;
        }
        const float *src_p = synth[acn];
        for (int s = 0; s < frame_len; ++s) {
          out_p[s] += src_p[s] * g;
        }
      }
    }
  } else if (!ctx->dec->isMixedContent) {
    /* Pure channel bed */
    mapBedToFFmpegPlanes(ctx->dec->channelNumConfig,
                         ctx->dec->numChansOutput,
                         layout,
                         synth,
                         frame_len,
                         out_planes,
                         out_chans);
  } else {
    /* Mixed content: bed (if soundBedType == 1) + 3D objects rendered via SineMedia VBAP */
    const int num_objs = ctx->dec->numObjsOutput;
    const int bed_chans = (ctx->dec->soundBedType == 1) ? (ctx->dec->numChansOutput - num_objs) : 0;

    mapBedToFFmpegPlanes(ctx->dec->channelNumConfig,
                         bed_chans,
                         layout,
                         synth,
                         frame_len,
                         out_planes,
                         out_chans);

    render::GainCalculatorObjects *calc =
        (layout == AVS3A_LAYOUT_7_1_4) ? ctx->obj_calc_714.get() : ctx->obj_calc_514.get();

    const Avs3MetaData *meta = ctx->dec->hMetadataDec ? &ctx->dec->hMetadataDec->avs3MetaData : nullptr;
    const bool has_dyn = (meta && meta->hasDynamicMeta != 0);

    std::vector<float> direct_bs(static_cast<size_t>(out_chans), 0.0f);
    std::vector<float> diffuse_bs(static_cast<size_t>(out_chans), 0.0f);
    const float inv_len = 1.0f / static_cast<float>(frame_len);

    for (int o = 0; o < num_objs && (bed_chans + o) < MAX_CHANNELS; ++o) {
      float curr_ff_gains[AVS3A_MAX_OUT_CHANNELS] = {};
      bool jump = !ctx->has_prev_obj_gains;
      int obj_src_ch = bed_chans + o;

      if (has_dyn && o < meta->avs3MetaDataDynamic.numDmChans) {
        const auto &dyn = meta->avs3MetaDataDynamic;
        if (dyn.transChRef[o] >= 0 && dyn.transChRef[o] < ctx->dec->numChansOutput) {
          obj_src_ch = dyn.transChRef[o];
        }
        if (dyn.muteFlag[o]) {
          jump = true;
        } else {
          const auto &dm = dyn.avs3DmL1MetaData[o];
          if (dm.jumpPosition) {
            jump = true;
          }
          render::ObjectsTypeMetadata adm_obj;
          adm_obj.cartesian = false;
          if (dm.cartesian) {
            adm_obj.position = cartesianToAdmPolar(dm.obj_x, dm.obj_y, dm.obj_z);
            adm_obj.width = std::clamp(static_cast<double>(dm.objWidth_x) * 180.0, 0.0, 360.0);
            adm_obj.height = std::clamp(static_cast<double>(dm.objHeight_y) * 180.0, 0.0, 360.0);
            adm_obj.depth = std::clamp(static_cast<double>(dm.objDepth_z), 0.0, 1.0);
          } else {
            adm_obj.position = render::PolarPosition{dm.objAzimuth, dm.objElevation, dm.objDistance};
            adm_obj.width = std::clamp(static_cast<double>(dm.objWidth), 0.0, 360.0);
            adm_obj.height = std::clamp(static_cast<double>(dm.objHeight), 0.0, 360.0);
            adm_obj.depth = std::clamp(static_cast<double>(dm.objDepth), 0.0, 1.0);
          }
          adm_obj.gain = (dm.gain >= 0.0f) ? static_cast<double>(dm.gain) : 1.0;
          adm_obj.diffuse = std::clamp(static_cast<double>(dm.diffuse), 0.0, 1.0);

          std::fill(direct_bs.begin(), direct_bs.end(), 0.0f);
          std::fill(diffuse_bs.begin(), diffuse_bs.end(), 0.0f);
          try {
            calc->calculate(adm_obj, direct_bs, diffuse_bs);
            for (int c = 0; c < out_chans; ++c) {
              /* Energy-preserving combination of direct and non-decorrelated diffuse gain */
              const float gd = direct_bs[static_cast<size_t>(c)];
              const float gf = diffuse_bs[static_cast<size_t>(c)];
              int ff_c = c;
              if (layout == AVS3A_LAYOUT_7_1_4) {
                if (c == 4) ff_c = 6;
                else if (c == 5) ff_c = 7;
                else if (c == 6) ff_c = 4;
                else if (c == 7) ff_c = 5;
              }
              curr_ff_gains[ff_c] = std::sqrt(gd * gd + gf * gf);
            }
          } catch (...) {
            curr_ff_gains[2] = 1.0f; /* Fallback to FC */
          }
        }
      } else {
        /* No dynamic metadata: route object to Front Center at -3 dB */
        curr_ff_gains[2] = 0.70710678f;
      }

      const float *obj_pcm = synth[obj_src_ch];
      for (int c = 0; c < out_chans; ++c) {
        const float g0 = (jump ? curr_ff_gains[c] : ctx->prev_obj_gains[o][c]) * kPcm16Norm;
        const float g1 = curr_ff_gains[c] * kPcm16Norm;
        ctx->prev_obj_gains[o][c] = curr_ff_gains[c];
        if (g0 < 1e-8f && g1 < 1e-8f) {
          continue;
        }
        float *dst = out_planes[c];
        const float dg = (g1 - g0) * inv_len;
        float g = g0;
        for (int s = 0; s < frame_len; ++s) {
          dst[s] += obj_pcm[s] * g;
          g += dg;
        }
      }
    }
    ctx->has_prev_obj_gains = true;
  }

  if (out_info) {
    out_info->sample_rate = static_cast<int>(ctx->dec->outputFs);
    out_info->channels = out_chans;
    out_info->nb_samples = frame_len;
    out_info->bit_depth = ctx->dec->bitDepth;
    out_info->bitrate = static_cast<int>(ctx->dec->totalBitrate);
    out_info->has_objects = ctx->dec->isMixedContent ? 1 : 0;
    out_info->num_objects = ctx->dec->isMixedContent ? ctx->dec->numObjsOutput : 0;
    out_info->has_height = has_height;
    out_info->layout = layout;
  }

  return total_bytes;
}

}  // extern "C"
