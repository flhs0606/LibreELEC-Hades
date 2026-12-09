// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades Fork

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define HIGH_BIT_DEPTH 1
#define BIT_DEPTH 10
#define ARCH_X86_64 1

#include "common.h"
#include "vec/intrinsic.h"

int max_pel_value = 1023;
int g_bit_depth   = 10;
int g_dc_value    = 512;

static const int8_t INTPL_FILTERS[4][8] = {
    {  0, 0,   0, 64,  0,  0,  0,  0 },
    { -1, 4, -10, 57, 19, -7,  3, -1 },
    { -1, 4, -11, 40, 40, -11, 4, -1 },
    { -1, 3,  -7, 19, 57, -10, 4, -1 }
};

static const int8_t INTPL_FILTERS_C[8][4] = {
    {  0, 64,  0,  0 },
    { -4, 62,  6,  0 },
    { -6, 56, 15, -1 },
    { -5, 47, 25, -3 },
    { -4, 36, 36, -4 },
    { -3, 25, 47, -5 },
    { -1, 15, 56, -6 },
    {  0,  6, 62, -4 }
};

#define FLT_8TAP_HOR(src, i, coef) (\
    (src)[(i) - 3] * (coef)[0] + \
    (src)[(i) - 2] * (coef)[1] + \
    (src)[(i) - 1] * (coef)[2] + \
    (src)[(i)    ] * (coef)[3] + \
    (src)[(i) + 1] * (coef)[4] + \
    (src)[(i) + 2] * (coef)[5] + \
    (src)[(i) + 3] * (coef)[6] + \
    (src)[(i) + 4] * (coef)[7])

#define FLT_8TAP_VER(src, i, i_src, coef) (\
    (src)[(i) - 3 * (i_src)] * (coef)[0] + \
    (src)[(i) - 2 * (i_src)] * (coef)[1] + \
    (src)[(i) -     (i_src)] * (coef)[2] + \
    (src)[(i)              ] * (coef)[3] + \
    (src)[(i) +     (i_src)] * (coef)[4] + \
    (src)[(i) + 2 * (i_src)] * (coef)[5] + \
    (src)[(i) + 3 * (i_src)] * (coef)[6] + \
    (src)[(i) + 4 * (i_src)] * (coef)[7])

#define FLT_4TAP_HOR(src, i, coef) (\
    (src)[(i) - 1] * (coef)[0] + \
    (src)[(i)    ] * (coef)[1] + \
    (src)[(i) + 1] * (coef)[2] + \
    (src)[(i) + 2] * (coef)[3])

#define FLT_4TAP_VER(src, i, i_src, coef) (\
    (src)[(i) -     (i_src)] * (coef)[0] + \
    (src)[(i)              ] * (coef)[1] + \
    (src)[(i) +     (i_src)] * (coef)[2] + \
    (src)[(i) + 2 * (i_src)] * (coef)[3])

static void ref_luma_hor(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff)
{
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_8TAP_HOR(src, x, coeff) + 32) >> 6;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        src += i_src;
        dst += i_dst;
    }
}

static void ref_luma_ver(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff)
{
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_8TAP_VER(src, x, i_src, coeff) + 32) >> 6;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        src += i_src;
        dst += i_dst;
    }
}

static void ref_luma_ext(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff_h, const int8_t *coeff_v)
{
    const int TMP_STRIDE = 64;
    const int shift1 = g_bit_depth - 8;
    const int add1   = (1 << shift1) >> 1;
    const int shift2 = 20 - g_bit_depth;
    const int add2   = 1 << (shift2 - 1);
    mct_t tmp_buf[(64 + 7) * 64];
    mct_t *tmp = tmp_buf;

    src -= 3 * i_src;
    for (int y = -3; y < height + 4; y++) {
        for (int x = 0; x < width; x++) {
            int v = FLT_8TAP_HOR(src, x, coeff_h);
            tmp[x] = (mct_t)((v + add1) >> shift1);
        }
        src += i_src;
        tmp += TMP_STRIDE;
    }
    tmp = tmp_buf + 3 * TMP_STRIDE;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_8TAP_VER(tmp, x, TMP_STRIDE, coeff_v) + add2) >> shift2;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        dst += i_dst;
        tmp += TMP_STRIDE;
    }
}

static void ref_chroma_hor(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff)
{
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_4TAP_HOR(src, x, coeff) + 32) >> 6;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        src += i_src;
        dst += i_dst;
    }
}

static void ref_chroma_ver(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff)
{
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_4TAP_VER(src, x, i_src, coeff) + 32) >> 6;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        src += i_src;
        dst += i_dst;
    }
}

static void ref_chroma_ext(pel_t *dst, int i_dst, pel_t *src, int i_src, int width, int height, const int8_t *coeff_h, const int8_t *coeff_v)
{
    int32_t tmp_res[(32 + 3) * 32];
    int32_t *tmp = tmp_res;
    const int shift1 = g_bit_depth - 8;
    const int add1   = (1 << shift1) >> 1;
    const int shift2 = 20 - g_bit_depth;
    const int add2   = 1 << (shift2 - 1);

    src -= i_src;
    for (int y = -1; y < height + 2; y++) {
        for (int x = 0; x < width; x++) {
            int v = FLT_4TAP_HOR(src, x, coeff_h);
            tmp[x] = (v + add1) >> shift1;
        }
        src += i_src;
        tmp += 32;
    }
    tmp = tmp_res + 32;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int v = (FLT_4TAP_VER(tmp, x, 32, coeff_v) + add2) >> shift2;
            dst[x] = (pel_t)DAVS2_CLIP1(v);
        }
        dst += i_dst;
        tmp += 32;
    }
}

static uint32_t rng_state = 0x12345678u;
static uint16_t next_rand10(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return (uint16_t)((rng_state >> 16) & 1023u);
}

static void fill_pattern(pel_t *buf, int stride, int h, int pat)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < stride; x++) {
            if (pat == 0)
                buf[y * stride + x] = 0;
            else if (pat == 1)
                buf[y * stride + x] = 1023;
            else if (pat == 2)
                buf[y * stride + x] = ((x ^ y) & 1) ? 1023 : 0;
            else
                buf[y * stride + x] = next_rand10();
        }
    }
}

static int check_buf(const char *tag, int w, int h, int phase_x, int phase_y, int pat,
                     const pel_t *ref, const pel_t *got, int stride)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < stride; x++) {
            uint16_t expected = (x < w) ? ref[y * stride + x] : 0xBEEFu;
            if (got[y * stride + x] != expected) {
                fprintf(stderr, "MISMATCH %s %dx%d phase=(%d,%d) pat=%d at (%d,%d): ref=%u got=%u\n",
                        tag, w, h, phase_x, phase_y, pat, x, y, expected, got[y * stride + x]);
                return 1;
            }
        }
    }
    return 0;
}

int main(void)
{
    const int SRC_STRIDE = 97; // deliberately odd/unaligned stride!
    const int DST_STRIDE = 73;
    const int SRC_H = 80;
    pel_t src_buf[SRC_H * SRC_STRIDE];
    pel_t ref_buf[64 * DST_STRIDE];
    pel_t got_buf[64 * DST_STRIDE];

    const int luma_widths[]  = { 4, 8, 12, 16, 24, 32, 48, 64 };
    const int luma_heights[] = { 4, 8, 12, 16, 24, 32, 48, 64 };
    const int chroma_widths[]  = { 2, 4, 6, 8, 12, 16, 24, 32 };
    const int chroma_heights[] = { 2, 4, 6, 8, 12, 16, 24, 32 };

    int tests = 0;

    for (int pat = 0; pat < 5; pat++) {
        fill_pattern(src_buf, SRC_STRIDE, SRC_H, pat);
        pel_t *src = src_buf + 4 * SRC_STRIDE + 5; // unaligned!

        // Luma
        for (int wi = 0; wi < 8; wi++) {
            int w = luma_widths[wi];
            for (int hi = 0; hi < 8; hi++) {
                int h = luma_heights[hi];
                for (int px = 0; px < 4; px++) {
                    // Hor
                    for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                    ref_luma_hor(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    intpl_luma_block_hor_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    if (check_buf("luma_hor_sse4", w, h, px, 0, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                    intpl_luma_block_hor_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    if (check_buf("luma_hor_avx2", w, h, px, 0, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    tests += 2;

                    // Ver
                    for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                    ref_luma_ver(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    intpl_luma_block_ver_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    if (check_buf("luma_ver_sse4", w, h, 0, px, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                    intpl_luma_block_ver_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px]);
                    if (check_buf("luma_ver_avx2", w, h, 0, px, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    tests += 2;

                    // Ext (all pairs px, py)
                    for (int py = 0; py < 4; py++) {
                        for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                        ref_luma_ext(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px], INTPL_FILTERS[py]);
                        intpl_luma_block_ext_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px], INTPL_FILTERS[py]);
                        if (check_buf("luma_ext_sse4", w, h, px, py, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                        for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                        intpl_luma_block_ext_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS[px], INTPL_FILTERS[py]);
                        if (check_buf("luma_ext_avx2", w, h, px, py, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                        tests += 2;
                    }
                }
            }
        }

        // Chroma
        for (int wi = 0; wi < 8; wi++) {
            int w = chroma_widths[wi];
            for (int hi = 0; hi < 8; hi++) {
                int h = chroma_heights[hi];
                for (int px = 0; px < 8; px++) {
                    // Hor
                    for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                    ref_chroma_hor(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    intpl_chroma_block_hor_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    if (check_buf("chroma_hor_sse4", w, h, px, 0, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                    intpl_chroma_block_hor_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    if (check_buf("chroma_hor_avx2", w, h, px, 0, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    tests += 2;

                    // Ver
                    for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                    ref_chroma_ver(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    intpl_chroma_block_ver_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    if (check_buf("chroma_ver_sse4", w, h, 0, px, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                    intpl_chroma_block_ver_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px]);
                    if (check_buf("chroma_ver_avx2", w, h, 0, px, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                    tests += 2;

                    // Ext (all pairs px, py)
                    for (int py = 0; py < 8; py++) {
                        for (int i = 0; i < h * DST_STRIDE; i++) ref_buf[i] = got_buf[i] = 0xBEEF;
                        ref_chroma_ext(ref_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px], INTPL_FILTERS_C[py]);
                        intpl_chroma_block_ext_10bit_sse4(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px], INTPL_FILTERS_C[py]);
                        if (check_buf("chroma_ext_sse4", w, h, px, py, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                        for (int i = 0; i < h * DST_STRIDE; i++) got_buf[i] = 0xBEEF;
                        intpl_chroma_block_ext_10bit_avx2(got_buf, DST_STRIDE, src, SRC_STRIDE, w, h, INTPL_FILTERS_C[px], INTPL_FILTERS_C[py]);
                        if (check_buf("chroma_ext_avx2", w, h, px, py, pat, ref_buf, got_buf, DST_STRIDE)) return 1;
                        tests += 2;
                    }
                }
            }
        }
    }

    printf("ALL %d C vs SIMD (SSE4.1 & AVX2) MC 10-BIT TESTS PASSED BIT-EXACTLY!\n", tests);
    return 0;
}
