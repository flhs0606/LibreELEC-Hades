/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AVS3A_DEC_API_H
#define AVS3A_DEC_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AVS3A_MAX_OUT_CHANNELS  16
#define AVS3A_MAX_FRAME_SAMPLES 2048

/* Output layout enum with planar channel ordering matching FFmpeg AVChannel bit order:
 * - MONO (1ch):    [FC]
 * - STEREO (2ch):  [FL, FR]
 * - 4.0 (4ch):     [FL, FR, BL, BR]
 * - 5.1 (6ch):     [FL, FR, FC, LFE, BL, BR]
 * - 7.1 (8ch):     [FL, FR, FC, LFE, BL, BR, SL, SR]
 * - 5.1.2 (8ch):   [FL, FR, FC, LFE, BL, BR, TFL, TFR]
 * - 5.1.4 (10ch):  [FL, FR, FC, LFE, BL, BR, TFL, TFR, TBL, TBR]
 * - 7.1.2 (10ch):  [FL, FR, FC, LFE, BL, BR, SL, SR, TFL, TFR]
 * - 7.1.4 (12ch):  [FL, FR, FC, LFE, BL, BR, SL, SR, TFL, TFR, TBL, TBR]
 */
typedef enum Avs3aOutputLayout {
    AVS3A_LAYOUT_UNKNOWN = 0,
    AVS3A_LAYOUT_MONO    = 1,
    AVS3A_LAYOUT_STEREO  = 2,
    AVS3A_LAYOUT_4_0     = 3,
    AVS3A_LAYOUT_5_1     = 4,
    AVS3A_LAYOUT_7_1     = 5,
    AVS3A_LAYOUT_5_1_2   = 6,
    AVS3A_LAYOUT_5_1_4   = 7,
    AVS3A_LAYOUT_7_1_2   = 8,
    AVS3A_LAYOUT_7_1_4   = 9,
} Avs3aOutputLayout;

typedef struct Avs3aFrameInfo {
    int sample_rate;
    int channels;
    int nb_samples;
    int bit_depth;
    int bitrate;
    int has_objects;
    int num_objects;
    int has_height;
    Avs3aOutputLayout layout;
} Avs3aFrameInfo;

typedef struct Avs3aDecoderContext Avs3aDecoderContext;

Avs3aDecoderContext *avs3a_decoder_create(const char *model_path);
void avs3a_decoder_destroy(Avs3aDecoderContext *ctx);
void avs3a_decoder_flush(Avs3aDecoderContext *ctx);

/* Probe one AATF frame header (sync 0xFFF, codec_id=2).
 * Returns total frame size in bytes (> 0) on valid header, or < 0 on error. */
int avs3a_probe_frame_header(const uint8_t *buf, int buf_size, Avs3aFrameInfo *info);

/* Decode one AATF frame into planar float32 buffers normalized to [-1.0, 1.0].
 * Returns bytes consumed (> 0) on success, or < 0 on error. */
int avs3a_decoder_decode_frame(Avs3aDecoderContext *ctx,
                               const uint8_t *pkt_data,
                               int pkt_size,
                               float * const *out_planes,
                               int max_planes,
                               int max_samples,
                               Avs3aFrameInfo *out_info);

#ifdef __cplusplus
}
#endif

#endif /* AVS3A_DEC_API_H */
