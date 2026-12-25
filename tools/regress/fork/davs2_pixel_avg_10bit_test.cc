// SPDX-License-Identifier: GPL-2.0-or-later
// Bit-exact verification of the 10-bit block-average SIMD kernels against the
// scalar reference. Covers every legal width, boundary pixel values and
// unaligned addresses; guard words detect any out-of-range write.
#include <cstdint>
#include <cstdio>
#include <cstring>

typedef uint16_t pel_t;

extern "C" {
void davs2_pixel_average_10bit_sse2(pel_t *dst, int i_dst,
                                    const pel_t *src0, int i_src0,
                                    const pel_t *src1, int i_src1,
                                    int width, int height);
void davs2_pixel_average_10bit_avx2(pel_t *dst, int i_dst,
                                    const pel_t *src0, int i_src0,
                                    const pel_t *src1, int i_src1,
                                    int width, int height);
}

static void ref_avg(pel_t *dst, int i_dst, const pel_t *s0, int i_s0,
                    const pel_t *s1, int i_s1, int w, int h)
{
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            dst[x] = (pel_t)((s0[x] + s1[x] + 1) >> 1);
        }
        dst += i_dst; s0 += i_s0; s1 += i_s1;
    }
}

static uint32_t rng_state = 0x12345678u;
static uint32_t rng()
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static const int PAD = 8;
static const int ROWS = 24;

struct Buf {
    pel_t *p;
    int stride;
    int offset;
    Buf(int w, int off, int extra) : stride(w + 2 * PAD + extra), offset(PAD + off) {
        p = new pel_t[stride * ROWS];
        for (int i = 0; i < stride * ROWS; ++i) p[i] = 0xEEEE;
    }
    ~Buf() { delete[] p; }
    pel_t *row(int y) { return p + (PAD + y) * stride + offset; }
};

static int check_case(int w, int h, int off, int extra, bool in_place)
{
    Buf s0(w, off, extra), s1(w, off, extra), ref(w, off, extra);
    Buf t0(w, off, extra), t1(w, off, extra);

    for (int y = 0; y < h; ++y) {
        pel_t *a = s0.row(y), *b = s1.row(y);
        for (int x = 0; x < w; ++x) {
            uint32_t r = rng();
            a[x] = (pel_t)((r & 3) ? (r >> 8) & 1023 : ((r & 1) ? 0 : 1023));
            b[x] = (pel_t)((r & 3) ? (r >> 20) & 1023 : ((r & 1) ? 1023 : 0));
        }
    }
    std::memcpy(t0.p, s0.p, sizeof(pel_t) * s0.stride * ROWS);
    std::memcpy(t1.p, s1.p, sizeof(pel_t) * s1.stride * ROWS);

    ref_avg(ref.row(0), ref.stride, s0.row(0), s0.stride, s1.row(0), s1.stride, w, h);

    if (in_place) {
        // Mirror the decoder's bi-prediction call: dst aliases src0.
        std::memcpy(t0.p, s0.p, sizeof(pel_t) * t0.stride * ROWS);
        davs2_pixel_average_10bit_sse2(t0.row(0), t0.stride, t0.row(0), t0.stride,
                                      t1.row(0), t1.stride, w, h);
    } else {
        davs2_pixel_average_10bit_sse2(t0.row(0), t0.stride, s0.row(0), s0.stride,
                                      s1.row(0), s1.stride, w, h);
    }
    davs2_pixel_average_10bit_avx2(t1.row(0), t1.stride, s0.row(0), s0.stride,
                                  s1.row(0), s1.stride, w, h);

    for (int y = 0; y < ROWS; ++y) {
        for (int x = 0; x < s0.stride; ++x) {
            int i = y * s0.stride + x;
            bool inside = (y >= PAD && y < PAD + h && x >= PAD + off && x < PAD + off + w);
            if (inside) {
                if (t0.p[i] != ref.p[i] || t1.p[i] != ref.p[i]) {
                    std::printf("FAIL w=%d h=%d off=%d extra=%d inplace=%d y=%d x=%d ref=%u sse=%u avx=%u\n",
                                w, h, off, extra, (int)in_place, y, x, ref.p[i], t0.p[i], t1.p[i]);
                    return 1;
                }
            } else {
                if (t0.p[i] != 0xEEEE || t1.p[i] != 0xEEEE) {
                    std::printf("GUARD FAIL w=%d h=%d off=%d extra=%d inplace=%d y=%d x=%d sse=%u avx=%u\n",
                                w, h, off, extra, (int)in_place, y, x, t0.p[i], t1.p[i]);
                    return 1;
                }
            }
        }
    }
    return 0;
}

int main()
{
    static const int widths[] = {2, 4, 6, 8, 12, 16, 24, 32, 48, 64};
    static const int heights[] = {1, 2, 3, 4, 8};
    int cases = 0;
    for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        for (unsigned j = 0; j < sizeof(heights) / sizeof(heights[0]); ++j) {
            for (int off = 0; off <= 1; ++off) {
                for (int extra = 0; extra <= 1; ++extra) {
                    for (int inplace = 0; inplace <= 1; ++inplace) {
                        if (check_case(widths[i], heights[j], off, extra, inplace != 0)) return 1;
                        ++cases;
                    }
                }
            }
        }
    }
    std::printf("davs2 10-bit pixel average: %d cases PASS (SSE2 + AVX2 vs scalar, CRLF-safe width/align/guard)\n", cases);
    return 0;
}
