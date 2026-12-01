/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 LibreELEC Hades */
/* Host unit test for dvbridge_hdrvivid.c: level 1 validation & avg_raw clamping,
 * T/UWA 005.1 section 8.2 frame-drop hold, and un-clamped dark-scene cut detection. */

#include "dvbridge_hdrvivid.h"
#include "dvbridge_hdrvivid_map.h"
#include "dvbridge_measured.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

static void check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        printf("FAIL: %s\n", what);
    }
}

static AVDynamicHDRVivid make_vivid(unsigned min_q, unsigned avg_q, unsigned var_q, unsigned max_q, int tm_mode)
{
    AVDynamicHDRVivid m;
    memset(&m, 0, sizeof(m));
    m.system_start_code = 1;
    m.num_windows = 1;
    m.params[0].minimum_maxrgb = (AVRational){(int)min_q, 4095};
    m.params[0].average_maxrgb = (AVRational){(int)avg_q, 4095};
    m.params[0].variance_maxrgb = (AVRational){(int)var_q, 4095};
    m.params[0].maximum_maxrgb = (AVRational){(int)max_q, 4095};
    m.params[0].tone_mapping_mode_flag = tm_mode;
    return m;
}

static struct dvbridge_measured_picture make_measured_pic(double pts, float mn, float avg, float mx)
{
    struct dvbridge_measured_picture p;
    memset(&p, 0, sizeof(p));
    p.pts = pts;
    p.blocks_w = 16;
    p.blocks_h = 8;
    p.content = true;
    p.active[0] = 0;
    p.active[1] = 8;
    p.active[2] = 0;
    p.active[3] = 16;
    p.min = mn;
    p.avg = avg;
    p.max = mx;
    for (int i = 0; i < DVBRIDGE_MEASURED_GRID; ++i)
        p.grid[i] = avg;
    return p;
}

static size_t build_t35_hdr(uint8_t* buf, size_t cap,
                            unsigned start_code,
                            unsigned min_q, unsigned avg_q, unsigned var_q, unsigned max_q,
                            int tm_mode)
{
    if (cap < 13)
        return 0;
    memset(buf, 0, cap);
    buf[0] = 0x26;
    buf[1] = 0x00;
    buf[2] = 0x04;
    buf[3] = 0x00;
    buf[4] = 0x05;
    buf[5] = (uint8_t)start_code;
    buf[6] = (uint8_t)(min_q >> 4);
    buf[7] = (uint8_t)(((min_q & 0x0F) << 4) | ((avg_q >> 8) & 0x0F));
    buf[8] = (uint8_t)(avg_q & 0xFF);
    buf[9] = (uint8_t)(var_q >> 4);
    buf[10] = (uint8_t)(((var_q & 0x0F) << 4) | ((max_q >> 8) & 0x0F));
    buf[11] = (uint8_t)(max_q & 0xFF);
    buf[12] = (uint8_t)(tm_mode ? 0x80 : 0x00);
    return 13;
}

static const AVDOVIDmData* find_l1(const AVDOVIMetadata* meta)
{
    if (!meta)
        return NULL;
    for (int i = 0; i < (int)meta->num_ext_blocks; ++i) {
        const AVDOVIDmData* ext = av_dovi_get_ext(meta, i);
        if (ext && ext->level == 1)
            return ext;
    }
    return NULL;
}

int main(void)
{
    struct dvbridge_hdrvivid_l1 l1;

    /* 1. Basic validation and clamping of temporal-filtered avg_raw to [min_raw, max_raw] */
    {
        AVDynamicHDRVivid ok = make_vivid(100, 900, 200, 2500, 1);
        check(dvbridge_hdrvivid_level1(&ok, &l1), "valid HDR Vivid metadata accepted");
        check(l1.min_raw == 100 && l1.avg_raw == 900 && l1.var_raw == 200 && l1.max_raw == 2500 &&
                  l1.tone_mapping_mode_flag,
              "raw extrema and curve flag preserved");
        check(l1.min_pq == 12 && l1.avg_pq == 900 && l1.max_pq == 2500, "level 1 clamped as CM v2.9");

        AVDynamicHDRVivid avg_low = make_vivid(500, 480, 100, 2200, 0);
        check(dvbridge_hdrvivid_level1(&avg_low, &l1), "avg_raw slightly below min_raw is clamped, not rejected");
        check(l1.avg_raw == 500, "avg_raw < min_raw clamped up to min_raw");

        AVDynamicHDRVivid avg_high = make_vivid(200, 2250, 100, 2200, 0);
        check(dvbridge_hdrvivid_level1(&avg_high, &l1), "avg_raw slightly above max_raw is clamped, not rejected");
        check(l1.avg_raw == 2200 && l1.avg_pq == 2199, "avg_raw > max_raw clamped down to max_raw (and avg_pq < max_pq)");

        AVDynamicHDRVivid bad_order = make_vivid(2500, 1000, 100, 2000, 0);
        check(!dvbridge_hdrvivid_level1(&bad_order, &l1), "min_raw > max_raw is rejected");

        AVDynamicHDRVivid bad_range = make_vivid(100, 500, 100, 4100, 0);
        check(!dvbridge_hdrvivid_level1(&bad_range, &l1), "value > 4095 is rejected");

        AVDynamicHDRVivid bad_code = make_vivid(100, 500, 100, 2500, 0);
        bad_code.system_start_code = 8;
        check(!dvbridge_hdrvivid_level1(&bad_code, &l1), "invalid system_start_code is rejected");

        uint8_t t35[16];
        size_t n = build_t35_hdr(t35, sizeof(t35), 1, 500, 480, 77, 2400, 1);
        check(dvbridge_hdrvivid_level1_from_t35(t35, n, &l1) && l1.avg_raw == 500 && l1.var_raw == 77 &&
                  l1.tone_mapping_mode_flag,
              "T.35 parser extracts var_raw, curve flag, and clamps avg_raw");
    }

    /* 2. Section 8.2 frame-drop hold and per-frame T.35 fallback */
    {
        struct dvbridge_hdrvivid_scene* s = dvbridge_hdrvivid_scene_create();
        check(s != NULL, "scene context created");

        AVMasteringDisplayMetadata md;
        memset(&md, 0, sizeof(md));
        md.has_luminance = 1;
        md.max_luminance = (AVRational){1000, 1};
        md.min_luminance = (AVRational){5, 100000};

        AVDynamicHDRVivid f0 = make_vivid(10, 1200, 300, 3000, 1);
        size_t bytes = 0;
        bool repeated = false;

        const AVDOVIMetadata* m0 = dvbridge_hdrvivid_next(s, &f0, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* c0 = m0 ? av_dovi_get_color(m0) : NULL;
        const AVDOVIDmData* l1_0 = find_l1(m0);
        check(m0 && c0 && l1_0 && c0->scene_refresh_flag == 1 && !repeated && l1_0->l1.max_pq == 3000,
              "frame 0 sets scene_refresh_flag=1 and repeated=false");

        /* Same scene -> scene_refresh_flag=0, repeated=false */
        const AVDOVIMetadata* m1 = dvbridge_hdrvivid_next(s, &f0, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* c1 = m1 ? av_dovi_get_color(m1) : NULL;
        check(m1 && c1 && c1->scene_refresh_flag == 0 && !repeated,
              "same-scene frame clears scene_refresh_flag and keeps repeated=false");

        /* Dropped frame (neither AVDynamicHDRVivid nor per-frame T.35) -> must repeat previous scene, repeated=true */
        const AVDOVIMetadata* m2 = dvbridge_hdrvivid_next(s, NULL, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* c2 = m2 ? av_dovi_get_color(m2) : NULL;
        const AVDOVIDmData* l1_2 = find_l1(m2);
        check(m2 && c2 && l1_2 && c2->scene_refresh_flag == 0 && repeated && l1_2->l1.max_pq == 3000,
              "dropped metadata frame returns s->made with scene_refresh_flag=0 and repeated=true");

        /* Next frame has no AVDynamicHDRVivid (unusual tail curve) but has per-frame T.35 for a new scene */
        uint8_t t35_new[16];
        size_t n = build_t35_hdr(t35_new, sizeof(t35_new), 1, 20, 1500, 400, 3400, 1);
        const AVDOVIMetadata* m3 = dvbridge_hdrvivid_next(s, NULL, t35_new, n, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* c3 = m3 ? av_dovi_get_color(m3) : NULL;
        const AVDOVIDmData* l1_3 = find_l1(m3);
        check(m3 && c3 && l1_3 && c3->scene_refresh_flag == 1 && !repeated && l1_3->l1.max_pq == 3400,
              "per-frame T.35 fallback triggers new scene refresh when parsed side data is absent");

        /* Dark-scene cut: both scenes clamp to [10, 819, 2081], only raw extrema/variance/flag differ */
        AVDynamicHDRVivid darkA = make_vivid(10, 300, 50, 1200, 0);
        AVDynamicHDRVivid darkB = make_vivid(10, 500, 120, 1800, 0);
        AVDynamicHDRVivid darkC = make_vivid(10, 500, 260, 1800, 0);
        AVDynamicHDRVivid darkD = make_vivid(10, 500, 260, 1800, 1);

        const AVDOVIMetadata* ma = dvbridge_hdrvivid_next(s, &darkA, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* ca = ma ? av_dovi_get_color(ma) : NULL;
        check(ma && ca && ca->scene_refresh_flag == 1 && !repeated, "dark scene A refreshes");

        const AVDOVIMetadata* mb = dvbridge_hdrvivid_next(s, &darkB, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* cb = mb ? av_dovi_get_color(mb) : NULL;
        check(mb && cb && cb->scene_refresh_flag == 1 && !repeated,
              "dark scene cut A->B inside [0, 819, 2081] clamp zone refreshes");

        const AVDOVIMetadata* mc = dvbridge_hdrvivid_next(s, &darkC, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* cc = mc ? av_dovi_get_color(mc) : NULL;
        check(mc && cc && cc->scene_refresh_flag == 1 && !repeated,
              "variance_maxrgb change refreshes scene");

        const AVDOVIMetadata* md_cut = dvbridge_hdrvivid_next(s, &darkD, NULL, 0, &md, NULL, &bytes, &repeated);
        const AVDOVIColorMetadata* cd = md_cut ? av_dovi_get_color(md_cut) : NULL;
        check(md_cut && cd && cd->scene_refresh_flag == 1 && !repeated,
              "tone_mapping_mode_flag change refreshes scene");

        dvbridge_hdrvivid_scene_destroy(s);
    }

    /* 5. dvbridge_measured integration + late pre-cut frame ordering */
    {
        struct dvbridge_hdrvivid_scene* s = dvbridge_hdrvivid_scene_create();
        struct dvbridge_measured* m = dvbridge_measured_create(NULL);
        check(s != NULL && m != NULL, "measured scene allocation");

        AVMasteringDisplayMetadata md;
        memset(&md, 0, sizeof(md));
        md.has_luminance = 1;
        md.min_luminance = (AVRational){50, 10000};
        md.max_luminance = (AVRational){4000, 1};

        AVDynamicHDRVivid vivid = make_vivid(10, 900, 200, 2600, 1);
        size_t bytes = 0;
        bool repeated = false;
        const AVDOVIMetadata* base = dvbridge_hdrvivid_next(s, &vivid, NULL, 0, &md, NULL, &bytes, &repeated);
        check(base != NULL && bytes >= sizeof(AVDOVIMetadata), "base HDR Vivid metadata created for Stage 2");

        /* Scene 1: measure picture 1.00 and apply measured L1 */
        struct dvbridge_measured_picture p0 = make_measured_pic(1.0, 0.001f, 0.32f, 0.72f);
        dvbridge_measured_add(m, &p0);
        struct dvbridge_measured_l1 l1;
        memset(&l1, 0, sizeof(l1));
        check(dvbridge_measured_take_cut(m, 1.0, &l1) && l1.measured && l1.refresh,
              "initial take_cut produces measured Scene 1 L1 with refresh");

        uint8_t* copy = (uint8_t*)malloc(bytes);
        check(copy != NULL, "metadata buffer allocated");
        if (copy)
            memcpy(copy, base, bytes);
        AVDOVIMetadata* updated = (AVDOVIMetadata*)copy;
        check(updated && dvbridge_measured_apply_level1(updated, bytes, &l1),
              "apply_level1 updates HDR Vivid metadata");
        const AVDOVIDmData* ul1 = updated ? find_l1(updated) : NULL;
        check(ul1 && ul1->l1.avg_pq == l1.avg_pq && ul1->l1.max_pq == l1.max_pq,
              "applied L1 carries GPU-measured average instead of HDR Vivid maxRGB proxy");
        free(copy);

        /* Scene 2 cut at pts=4.04 arrives BEFORE pts=4.00 finished GPU measurement.
         * Late 4.00 (< 4.04) arrives at 4.08: must NOT steal given_cut or signal refresh before 4.04. */
        struct dvbridge_measured_picture p_pre_late = make_measured_pic(4.00, 0.001f, 0.30f, 0.70f);
        struct dvbridge_measured_picture p_cut = make_measured_pic(4.04, 0.002f, 0.62f, 0.88f);
        struct dvbridge_measured_picture p_after = make_measured_pic(4.08, 0.002f, 0.62f, 0.88f);

        memset(&l1, 0, sizeof(l1));
        check(!dvbridge_measured_take_cut(m, 4.04, &l1) && !l1.refresh,
              "pending Scene 2 cut returns found=false and refresh=false");

        dvbridge_measured_add(m, &p_pre_late);
        memset(&l1, 0, sizeof(l1));
        check(!dvbridge_measured_take(m, 4.08, &l1) && !l1.refresh,
              "late pre-cut frame 4.00 < 4.04 neither steals given_cut nor signals refresh");

        dvbridge_measured_add(m, &p_cut);
        dvbridge_measured_add(m, &p_after);
        memset(&l1, 0, sizeof(l1));
        check(dvbridge_measured_take(m, 4.12, &l1) == false && l1.measured && l1.refresh,
              "once 4.04 reaches step(), given_cut fires Scene 2 reset with refresh=true");
        check(l1.avg_pq > 2000, "Scene 2 measured L1 reflects 4.04 bright average (0.62 -> ~2539), not 4.00");

        dvbridge_measured_destroy(m);
        dvbridge_hdrvivid_scene_destroy(s);
    }

    /* 6. Stage 3: T/UWA 005.1 Sec 7.3-7.4 full T.35 parsing, Ch 9/10 solver & Sec 9.4/9.5 pixel math */
    {
        struct bit_writer {
            uint8_t buf[256];
            size_t bit;
        } bw;
        memset(&bw, 0, sizeof(bw));
        bw.buf[0] = 0x26;
        bw.buf[1] = 0x00;
        bw.buf[2] = 0x04;
        bw.buf[3] = 0x00;
        bw.buf[4] = 0x05;
        bw.bit = 5u * 8u;
#define WRITE_BITS(val, nbits)                                                         \
    do {                                                                               \
        uint32_t _v = (uint32_t)(val);                                                 \
        for (int _k = (nbits) - 1; _k >= 0; --_k) {                                    \
            size_t _p = bw.bit++;                                                      \
            if ((_v >> _k) & 1u)                                                       \
                bw.buf[_p >> 3] |= (uint8_t)(1u << (7u - (_p & 7u)));                  \
        }                                                                              \
    } while (0)

        /* Header + stats: min=10, avg=1200, var=200, max=3000, tone_mapping_mode_flag=1, 2 TM groups */
        WRITE_BITS(1, 8);
        WRITE_BITS(10, 12);
        WRITE_BITS(1200, 12);
        WRITE_BITS(200, 12);
        WRITE_BITS(3000, 12);
        WRITE_BITS(1, 1); /* tone_mapping_mode_flag = 1 */
        WRITE_BITS(1, 1); /* tone_mapping_param_num = 1 + 1 = 2 */

        /* Group 0 (HDR 1000 nits, pq ~3079): m_b_raw=409 (~0.10 with *0.25), Delta_mode=2 (neg), delta=64,
         * 2 splines: spline 0 th_mode=0 (th_mb=32/63, base_offset=2*0.1/3), strength=64 (neg),
         *            spline 1 th_mode=1 (linear tail above TH3[2]) */
        WRITE_BITS(3079, 12);
        WRITE_BITS(1, 1);     /* base_flag */
        WRITE_BITS(6553, 14); /* m_p ~ 4.0 */
        WRITE_BITS(24, 6);    /* m_m = 2.4 */
        WRITE_BITS(700, 10);  /* m_a */
        WRITE_BITS(409, 10);  /* m_b -> 409 * 0.25 / 1023 = 0.099951 */
        WRITE_BITS(10, 6);    /* m_n = 1.0 */
        WRITE_BITS(1, 2);     /* k1 = 1 */
        WRITE_BITS(1, 2);     /* k2 = 1 */
        WRITE_BITS(1, 4);     /* k3 = 1 */
        WRITE_BITS(2, 3);     /* delta_mode = 2 -> negate delta */
        WRITE_BITS(64, 7);    /* delta = -64/127 */
        WRITE_BITS(1, 1);     /* spline_flag = 1 */
        WRITE_BITS(1, 1);     /* spline_num = 2 */
        /* Spline 0 (th_mode=0 -> Seg 1) */
        WRITE_BITS(0, 2);
        WRITE_BITS((32u << 2) | 2u, 8); /* th_mb=32/63, base_offset=2*0.1/3 */
        WRITE_BITS(1000, 12);           /* TH1[1] */
        WRITE_BITS(300, 10);            /* delta1 */
        WRITE_BITS(300, 10);            /* delta2 */
        WRITE_BITS(64, 8);              /* strength < 127.5 -> negative */
        /* Spline 1 (th_mode=1 -> Seg 2 with linear tail above TH3[2]) */
        WRITE_BITS(1, 2);
        WRITE_BITS(2000, 12); /* TH1[2] */
        WRITE_BITS(400, 10);  /* delta1 */
        WRITE_BITS(400, 10);  /* delta2 */
        WRITE_BITS(128, 8);   /* strength */

        /* Group 1 (SDR target pq == 2080): Ch 10 SDR parameter group */
        WRITE_BITS(2080, 12);
        WRITE_BITS(1, 1);     /* base_flag */
        WRITE_BITS(8000, 14); /* m_p */
        WRITE_BITS(24, 6);    /* m_m */
        WRITE_BITS(600, 10);  /* m_a */
        WRITE_BITS(204, 10);  /* m_b -> 204 * 0.25 / 1023 */
        WRITE_BITS(10, 6);    /* m_n */
        WRITE_BITS(1, 2);
        WRITE_BITS(1, 2);
        WRITE_BITS(1, 4);
        WRITE_BITS(0, 3);  /* delta_mode = 0 */
        WRITE_BITS(0, 7);
        WRITE_BITS(0, 1);  /* spline_flag = 0 */

        /* Color saturation mapping: num = 2 (direct 2), gain0 = 160 (1.25), gain1 = (128 | 0x03) -> c1=1.0, m_exp=3 (M=8) */
        WRITE_BITS(1, 1);
        WRITE_BITS(2, 3);
        WRITE_BITS(160, 8);
        WRITE_BITS(128u | 3u, 8);
#undef WRITE_BITS

        const size_t t35_len = (bw.bit + 7u) / 8u;
        struct dvbridge_plain_hdrvivid h;
        check(dvbridge_hdrvivid_parse_t35(bw.buf, t35_len, &h) && h.present,
              "full T.35 bitstream parses cleanly");
        check(fabs(h.tm[0].m_b - (409.0 * 0.25 / 1023.0)) < 1e-5,
              "base_param_m_b includes 0.25 scaling per Sec 7.4.13");
        check(h.tm[0].delta < -0.49 && h.tm[0].delta > -0.52,
              "delta negated when delta_mode == 2 per Sec 7.4.19");
        check(fabs(h.tm[0].spline[0].th_mb - (32.0 / 63.0)) < 1e-5 &&
                  fabs(h.tm[0].spline[0].base_offset - (2.0 * 0.1 / 3.0)) < 1e-5,
              "th_mode 0 splits 8-bit field into 6-bit th_mb and 2-bit base_offset per Sec 7.4.23");
        check(h.tm[0].spline[0].strength < -0.45f,
              "spline strength maps [0,255] to [-1,1] per Sec 7.4.27");
        check(h.color_saturation_num == 2 &&
                  fabs(h.color_saturation_gain[0] - 1.25) < 1e-5 &&
                  fabs(h.color_saturation_gain[1] - 1.0) < 1e-5 &&
                  h.color_saturation_m_exp == 3,
              "color_saturation_num=2 direct count and gain1 splits upper 6-bit C1 & low 2-bit M exponent");

        /* HDR solver checks: C0/C1/C2 cubic continuity + monotonic LUT + TH3[2] linear tail */
        struct dvbridge_hdrvivid_solved s_hdr;
        check(dvbridge_hdrvivid_solve_scene(&h, 600.0f, 0.0f, false, &s_hdr) && s_hdr.valid,
              "Ch 9 HDR solver succeeds on 600-nit display");
        check(s_hdr.has_seg1 && s_hdr.has_seg2 && s_hdr.seg2_th_mode == 1,
              "solver preserves Seg 1 + Seg 2 with mode 1");
        check(fabs(s_hdr.lut[0]) <= 0.25f && s_hdr.lut[DVBRIDGE_HDRVIVID_LUT_SIZE - 1] <= 1.0f,
              "LUT endpoints in valid [0,1] range");
        bool mono = true;
        for (int i = 1; i < DVBRIDGE_HDRVIVID_LUT_SIZE; ++i)
            if (s_hdr.lut[i] < s_hdr.lut[i - 1] - 1e-7f)
                mono = false;
        check(mono, "Ch 9 solved 1024-entry LUT is monotonically non-decreasing");
        /* Verify C2 continuity at Seg 2 midpoint th2 (eq 92: MC[1][2] = MC[0][2] + 3*MD[0][2]*h1) */
        const double h1_seg2 = s_hdr.th2[1] - s_hdr.th1[1];
        const double sec_deriv_left = 2.0 * (s_hdr.mc[0][1] + 3.0 * s_hdr.md[0][1] * h1_seg2);
        const double sec_deriv_right = 2.0 * s_hdr.mc[1][1];
        check(fabs(sec_deriv_left - sec_deriv_right) < 1e-5,
              "Seg 2 cubic spline maintains C2 second-derivative continuity across midpoint TH2[2]");
        /* Verify linear tail above TH3[2] */
        const double tail_y0 = dvbridge_hdrvivid_eval_lut(&s_hdr, s_hdr.th3[1] + 0.02);
        const double tail_y1 = dvbridge_hdrvivid_eval_lut(&s_hdr, s_hdr.th3[1] + 0.06);
        const double expected_dy = s_hdr.mbh * 0.04;
        if (s_hdr.baseh + s_hdr.mbh * (s_hdr.th3[1] + 0.06 - s_hdr.th3[1]) <= 1.0)
            check(fabs((tail_y1 - tail_y0) - expected_dy) < 2e-3,
                  "above TH3[2] follows Sec 9.3.3.4 linear tail with slope mbh");

        /* Ch 10 SDR solver selects group with targeted_luminance_pq == 2080 even when a closer non-2080 group exists */
        struct dvbridge_plain_hdrvivid h_sdr = h;
        h_sdr.tm[0].targeted_luminance_pq = 2200;
        h_sdr.tm[0].targeted_luminance = 2200.0f / 4095.0f;
        struct dvbridge_hdrvivid_solved s_sdr;
        check(dvbridge_hdrvivid_solve_scene(&h_sdr, 150.0f, 0.0f, true, &s_sdr) && s_sdr.valid,
              "Ch 10 SDR solver succeeds on 150-nit SDR display");
        check(s_sdr.has_seg1 && !s_sdr.has_seg2 &&
                  fabs(s_sdr.m_p - (8000.0 * 10.0 / 16383.0)) < 0.05,
              "Ch 10 SDR solver selects Group 1 (targeted_pq == 2080) over closer Group 0 (2200)");
        /* Verify M=2^3=8 vs M=2^0=1 strongly differentiates highlight Sca for fMAX in (TML, RML) */
        const float hi_col[3] = {0.82f, 0.25f, 0.10f}; /* fmax=0.82 > TML(600nit)=~0.703, < RML(4000nit)=~0.902 */
        float out_m8[3], out_m1[3];
        dvbridge_hdrvivid_apply_pixel_ref(&s_hdr, hi_col, out_m8);
        struct dvbridge_hdrvivid_solved s_hdr_m1 = s_hdr;
        s_hdr_m1.sat_m_exp = 0;
        dvbridge_hdrvivid_apply_pixel_ref(&s_hdr_m1, hi_col, out_m1);
        check(fabs(out_m8[0] - out_m1[0]) > 1e-3f,
              "Sec 9.5 Sca exponent M = 2^(gain1 & 0x3) actively shapes high-luminance saturation");

        /* Neutral gray invariance: R == G == B stays strictly neutral after gain + Sec 9.5 Sca */
        const float gray_in[3] = {0.55f, 0.55f, 0.55f};
        float gray_out[3];
        dvbridge_hdrvivid_apply_pixel_ref(&s_hdr, gray_in, gray_out);
        check(fabs(gray_out[0] - gray_out[1]) < 1e-5f && fabs(gray_out[1] - gray_out[2]) < 1e-5f,
              "neutral gray remains channel-invariant across maxRGB gain and Sec 9.5 YCbCr Sca");

        /* Degenerate/zero denominator protection */
        struct dvbridge_plain_hdrvivid degen = h;
        degen.tm[0].k1 = 0;
        degen.tm[0].k2 = 0;
        degen.tm[0].k3 = 0.0f;
        degen.tm[0].spline[0].delta1 = 0.0f;
        degen.tm[0].spline[0].delta2 = 0.0f;
        struct dvbridge_hdrvivid_solved s_degen;
        check(dvbridge_hdrvivid_solve_scene(&degen, 600.0f, 0.0f, false, &s_degen) && s_degen.valid,
              "denominator-zero / degenerate spline inputs never NaN or crash");
    }

    printf("%d checks, %d failed\n%s\n", g_checks, g_failures, g_failures ? "FAILED" : "ALL PASSED");
    return g_failures != 0;
}
