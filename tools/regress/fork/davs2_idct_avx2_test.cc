// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades Fork

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include "common/common.h"
#include "common/vec/intrinsic.h"

davs2_log_t gf_log;
int g_bit_depth = 10;

int main() {
    uint32_t seed = 0x13579BDFu;
    auto next_rand = [&]() -> int16_t {
        seed = seed * 1664525u + 1013904223u;
        return (int16_t)((int32_t)(seed >> 16) - 32768);
    };

    const int BUF_SIZE = 64 * 64 + 64;
    coeff_t src[BUF_SIZE];
    coeff_t dst_ref[BUF_SIZE];
    coeff_t dst_avx[BUF_SIZE];

    int total_tests = 0;

    auto run_case = [&](const char *name,
                        void (*fn_ref)(const coeff_t *, coeff_t *, int),
                        void (*fn_avx)(const coeff_t *, coeff_t *, int),
                        int nz_w, int nz_h, int out_w, int out_h, int i_dst, int pat) {
        std::memset(src, 0, sizeof(src));
        std::memset(dst_ref, 0x5A, sizeof(dst_ref));
        std::memset(dst_avx, 0x5A, sizeof(dst_avx));

        for (int r = 0; r < nz_h; r++) {
            for (int c = 0; c < nz_w; c++) {
                int16_t v = 0;
                if (pat == 0) v = next_rand() >> 2;
                else if (pat == 1) v = 8191;
                else if (pat == 2) v = -8192;
                else if (pat == 3) v = ((r + c) & 1) ? 4096 : -4096;
                else if (pat == 4) v = (r == 0 && c == 0) ? 16384 : (next_rand() >> 5);
                else if (pat == 5) v = next_rand();
                src[r * 32 + c] = v;
            }
        }

        fn_ref(src, dst_ref, i_dst);
        fn_avx(src, dst_avx, i_dst);

        const int elems = out_w * out_h;
        for (int i = 0; i < elems; i++) {
            if (dst_ref[i] != dst_avx[i]) {
                std::fprintf(stderr, "MISMATCH %s (pat=%d i_dst=%d) at idx=%d (r=%d c=%d): ref=%d avx=%d\n",
                             name, pat, i_dst, i, i / out_w, i % out_w, (int)dst_ref[i], (int)dst_avx[i]);
                std::exit(1);
            }
        }
        // Sentinel check beyond output buffer
        for (int i = elems; i < BUF_SIZE; i++) {
            if (dst_ref[i] != 0x5A5A || dst_avx[i] != 0x5A5A) {
                std::fprintf(stderr, "OVERFLOW %s at idx=%d: ref=0x%x avx=0x%x\n",
                             name, i, (uint16_t)dst_ref[i], (uint16_t)dst_avx[i]);
                std::exit(1);
            }
        }
        total_tests++;
    };

    for (int iter = 0; iter < 500; iter++) {
        int pat = iter % 6;
        run_case("idct_32x32_half(32)", idct_32x32_half_sse128, idct_32x32_half_avx2, 16, 16, 32, 32, 32, pat);
        run_case("idct_32x32_half(33)", idct_32x32_half_sse128, idct_32x32_half_avx2, 16, 16, 32, 32, 33, pat);
        run_case("idct_32x32_quad(32)", idct_32x32_quad_sse128, idct_32x32_quad_avx2, 8,  8,  32, 32, 32, pat);
        run_case("idct_32x32_quad(33)", idct_32x32_quad_sse128, idct_32x32_quad_avx2, 8,  8,  32, 32, 33, pat);
        run_case("idct_64x64_half",     idct_64x64_half_sse128, idct_64x64_half_avx2, 16, 16, 64, 64, 64, pat);
        run_case("idct_64x64_quad",     idct_64x64_quad_sse128, idct_64x64_quad_avx2, 8,  8,  64, 64, 64, pat);
    }

    std::printf("ALL %d IDCT SSE128 vs AVX2 10-BIT TESTS PASSED BIT-EXACTLY!\n", total_tests);
    return 0;
}
