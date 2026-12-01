// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades
//
// Host GPU render test for shared HDR Vivid T/UWA 005.1-2024 Ch 9/10 mapping on software GL ES
// (zink on lavapipe): verifies Plain HDR10, Plain SDR, Low-Latency DV, HLG exclusion, and
// exact agreement against the CPU pixel reference (dvbridge_hdrvivid_apply_pixel_ref).

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <libplacebo/opengl.h>
#include <libavutil/hdr_dynamic_vivid_metadata.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dvbridge_gl_frame.h"
#include "dvbridge_hdrvivid.h"
#include "dvbridge_hdrvivid_map.h"
#include "dvbridge_placebo.h"
#include "dvbridge_render.h"

#define SRC_W 384
#define SRC_H 216
#define LL_W 3840
#define LL_H 2160

static int g_checks = 0;
static int g_failures = 0;

static void check(int ok, const char *what)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        printf("FAIL: %s\n", what);
    }
}

static void pl_log_cb(void *priv, enum pl_log_level level, const char *msg)
{
    (void)priv;
    if (level <= PL_LOG_ERR)
        fprintf(stderr, "libplacebo[%d]: %s\n", level, msg);
}

static int read_tex_pixel(pl_gpu gpu, pl_tex tex, int x, int y, float out_rgba[4])
{
    if (!gpu || !tex)
        return 0;
    const GLuint t = pl_opengl_unwrap(gpu, tex, NULL, NULL, NULL);
    if (!t)
        return 0;
    GLuint fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_FLOAT, out_rgba);
    const int ok = glGetError() == GL_NO_ERROR;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    while (glGetError() != GL_NO_ERROR)
        ;
    return ok;
}

static void encode_bt2020_limited_10(const float rgb[3], uint16_t *y10, uint16_t *cb10, uint16_t *cr10,
                                     float decoded_rgb[3])
{
    const double r = rgb[0], g = rgb[1], b = rgb[2];
    const double y = 0.2627 * r + 0.6780 * g + 0.0593 * b;
    const double cb = (b - y) / 1.8814;
    const double cr = (r - y) / 1.4746;
    const long yq = lround(64.0 + 876.0 * y);
    const long cbq = lround(512.0 + 896.0 * cb);
    const long crq = lround(512.0 + 896.0 * cr);
    *y10 = (uint16_t)(yq < 64 ? 64 : yq > 940 ? 940 : yq);
    *cb10 = (uint16_t)(cbq < 64 ? 64 : cbq > 960 ? 960 : cbq);
    *cr10 = (uint16_t)(crq < 64 ? 64 : crq > 960 ? 960 : crq);

    const double yn = (*y10 - 64.0) / 876.0;
    const double cbn = (*cb10 - 512.0) / 896.0;
    const double crn = (*cr10 - 512.0) / 896.0;
    const double dr = yn + 1.4746 * crn;
    const double dg = yn - (0.2627 * 1.4746 / 0.6780) * crn - (0.0593 * 1.8814 / 0.6780) * cbn;
    const double db = yn + 1.8814 * cbn;
    decoded_rgb[0] = (float)(dr < 0.0 ? 0.0 : dr > 1.0 ? 1.0 : dr);
    decoded_rgb[1] = (float)(dg < 0.0 ? 0.0 : dg > 1.0 ? 1.0 : dg);
    decoded_rgb[2] = (float)(db < 0.0 ? 0.0 : db > 1.0 ? 1.0 : db);
}

static void build_test_hdrvivid(struct dvbridge_plain_hdrvivid *h)
{
    memset(h, 0, sizeof(*h));
    h->present = true;
    h->system_start_code = 1;
    h->minimum_maxrgb_pq = 10;
    h->average_maxrgb_pq = 1200;
    h->variance_maxrgb_pq = 200;
    h->maximum_maxrgb_pq = 3000;
    h->minimum_maxrgb = 10.0f / 4095.0f;
    h->average_maxrgb = 1200.0f / 4095.0f;
    h->variance_maxrgb = 200.0f / 4095.0f;
    h->maximum_maxrgb = 3000.0f / 4095.0f;
    h->master_max_luma = 4000.0f;
    h->tone_mapping_mode_flag = true;
    h->tone_mapping_param_num = 2;

    /* Group 0: HDR 1000-nit target with Seg1 + Seg2 */
    h->tm[0].targeted_luminance_pq = 3079;
    h->tm[0].targeted_luminance = 3079.0f / 4095.0f;
    h->tm[0].base_flag = true;
    h->tm[0].m_p = 4.0f;
    h->tm[0].m_m = 2.4f;
    h->tm[0].m_a = 700.0f / 1023.0f;
    h->tm[0].m_b = (float)(400.0 * 0.25 / 1023.0);
    h->tm[0].m_n = 1.0f;
    h->tm[0].k1 = 1;
    h->tm[0].k2 = 1;
    h->tm[0].k3_raw = 1;
    h->tm[0].k3 = 1.0f;
    h->tm[0].delta_mode = 0;
    h->tm[0].delta = 0.25f;
    h->tm[0].spline_flag = true;
    h->tm[0].spline_num = 2;
    h->tm[0].spline[0].th_mode = 0;
    h->tm[0].spline[0].th_mb = 0.55f;
    h->tm[0].spline[0].base_offset = 0.02f;
    h->tm[0].spline[0].th = 1000.0f / 4095.0f;
    h->tm[0].spline[0].delta1 = 300.0f * 0.25f / 1023.0f;
    h->tm[0].spline[0].delta2 = 300.0f * 0.25f / 1023.0f;
    h->tm[0].spline[0].strength = -0.3f;
    h->tm[0].spline[1].th_mode = 1;
    h->tm[0].spline[1].th = 2400.0f / 4095.0f;
    h->tm[0].spline[1].delta1 = 700.0f * 0.25f / 1023.0f;
    h->tm[0].spline[1].delta2 = 700.0f * 0.25f / 1023.0f;
    h->tm[0].spline[1].strength = 0.1f;

    /* Group 1: SDR 100-nit target (pq == 2080) */
    h->tm[1].targeted_luminance_pq = DVBRIDGE_HDRVIVID_SDR_TARGET_PQ;
    h->tm[1].targeted_luminance = 2080.0f / 4095.0f;
    h->tm[1].base_flag = true;
    h->tm[1].m_p = 5.2f;
    h->tm[1].m_m = 2.4f;
    h->tm[1].m_a = 550.0f / 1023.0f;
    h->tm[1].m_b = (float)(120.0 * 0.25 / 1023.0);
    h->tm[1].m_n = 1.0f;
    h->tm[1].k1 = 1;
    h->tm[1].k2 = 1;
    h->tm[1].k3_raw = 1;
    h->tm[1].k3 = 1.0f;
    h->tm[1].delta_mode = 0;
    h->tm[1].spline_flag = false;

    h->color_saturation_mapping_flag = true;
    h->color_saturation_num = 2;
    h->color_saturation_gain[0] = 1.25f;
    h->color_saturation_gain[1] = 1.00f;
    h->color_saturation_m_exp = 2; /* M = 4 */
}

static int max_rgb_diff(const float a[3], const float b[3], float *max_d)
{
    float md = 0.0f;
    for (int i = 0; i < 3; ++i) {
        float d = fabsf(a[i] - b[i]);
        if (d > md)
            md = d;
    }
    *max_d = md;
    return md < 2.5e-3f;
}

int main(void)
{
    EGLDisplay dpy = EGL_NO_DISPLAY;
    PFNEGLGETPLATFORMDISPLAYEXTPROC get =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (get)
        dpy = get(0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */, EGL_DEFAULT_DISPLAY, NULL);
    EGLint major, minor, n = 0;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor) || !eglBindAPI(EGL_OPENGL_ES_API)) {
        fprintf(stderr, "EGL init failed\n");
        return 1;
    }
    EGLint cfgAttr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    if (!eglChooseConfig(dpy, cfgAttr, &cfg, 1, &n) || !n)
        return 1;
    EGLint ctxAttr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    EGLint pbAttr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pbAttr);
    if (ctx == EGL_NO_CONTEXT || pb == EGL_NO_SURFACE || !eglMakeCurrent(dpy, pb, pb, ctx))
        return 1;
    printf("renderer: %s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

    pl_log log = pl_log_create(PL_API_VER, pl_log_params(.log_cb = pl_log_cb, .log_level = PL_LOG_ERR));
    pl_opengl gl = pl_opengl_create(
        log, pl_opengl_params(.get_proc_addr = (pl_voidfunc_t(*)(const char *))eglGetProcAddress,
                              .egl_display = dpy, .egl_context = ctx, .allow_software = true));
    check(gl != NULL, "pl_opengl created on software GLES");
    if (!gl)
        return 1;

    /* Prepare 4 clean constant-color quadrants in P010 */
    const float patch_in[4][3] = {
        {0.00f, 0.00f, 0.00f}, /* top-left: black */
        {0.55f, 0.55f, 0.55f}, /* top-right: neutral mid-gray */
        {0.84f, 0.26f, 0.10f}, /* bottom-left: bright saturated > 600-nit TML (~0.703) */
        {0.15f, 0.62f, 0.48f}, /* bottom-right: saturated teal <= TML */
    };
    float exact_in[4][3];
    uint16_t y10[4], cb10[4], cr10[4];
    for (int q = 0; q < 4; ++q)
        encode_bt2020_limited_10(patch_in[q], &y10[q], &cb10[q], &cr10[q], exact_in[q]);

    uint16_t *y_buf = malloc((size_t)SRC_W * SRC_H * sizeof(uint16_t));
    uint16_t *uv_buf = malloc((size_t)(SRC_W / 2) * (SRC_H / 2) * 2 * sizeof(uint16_t));
    for (int y = 0; y < SRC_H; ++y) {
        for (int x = 0; x < SRC_W; ++x) {
            int q = (y >= SRC_H / 2 ? 2 : 0) + (x >= SRC_W / 2 ? 1 : 0);
            y_buf[y * SRC_W + x] = (uint16_t)(y10[q] << 6);
        }
    }
    for (int y = 0; y < SRC_H / 2; ++y) {
        for (int x = 0; x < SRC_W / 2; ++x) {
            int q = (y >= SRC_H / 4 ? 2 : 0) + (x >= SRC_W / 4 ? 1 : 0);
            size_t idx = ((size_t)y * (SRC_W / 2) + x) * 2;
            uv_buf[idx + 0] = (uint16_t)(cb10[q] << 6);
            uv_buf[idx + 1] = (uint16_t)(cr10[q] << 6);
        }
    }
    GLuint tex[2];
    glGenTextures(2, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x822A, SRC_W, SRC_H, 0, GL_RED, GL_UNSIGNED_SHORT, y_buf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x822C, SRC_W / 2, SRC_H / 2, 0, GL_RG, GL_UNSIGNED_SHORT, uv_buf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    free(y_buf);
    free(uv_buf);

    const struct dvbridge_gl_plane planes[3] = {{tex[0], SRC_W, SRC_H}, {tex[1], SRC_W / 2, SRC_H / 2}, {0, 0, 0}};
    struct dvbridge_gl_frame frame = {0};
    check(glGetError() == GL_NO_ERROR &&
              dvbridge_gl_frame_import(&frame, gl->gpu, DVBRIDGE_P010, SRC_W, SRC_H, planes, AVCHROMA_LOC_LEFT),
          "P010 test frame imported");

    struct dvbridge_plain_hdrvivid h;
    build_test_hdrvivid(&h);
    struct dvbridge_hdrvivid_solved ref_solved;
    check(dvbridge_hdrvivid_solve_scene(&h, 600.0f, 0.0f, false, &ref_solved), "ref solver builds 600-nit HDR LUT");
    float ref_out[4][3];
    for (int q = 0; q < 4; ++q)
        dvbridge_hdrvivid_apply_pixel_ref(&ref_solved, exact_in[q], ref_out[q]);

    /* ---- Path A: Non-DV Plain HDR10 adaptation (600 nits, BT.2020 gamut) ---- */
    float plain_hdr_out[4][3];
    {
        struct dvbridge_renderer *r_hdr = dvbridge_renderer_create_hdr10(gl->gpu, log);
        struct dvbridge_hdr10_mapping map = {
            .enabled = true,
            .target = DVBRIDGE_HDR10_TARGET_HDR10,
            .peak = 600.0f,
            .black = 0.0f,
            .gamut = DVBRIDGE_HDR10_GAMUT_BT2020,
            .curve = DVBRIDGE_HDR10_CURVE_SPLINE,
        };
        check(r_hdr && dvbridge_render_hdr10_mapping(r_hdr, &map), "HDR10 renderer configured (600-nit BT.2020)");
        struct dvbridge_plain plain = {
            .hlg = false, .full_range = false, .max_luma = 4000.0f, .min_luma = 0.005f, .hdrvivid = h};
        const struct dvbridge_view view = {0, 0, (float)SRC_W, (float)SRC_H, 0, 0, SRC_W, SRC_H};
        const bool ok = r_hdr && dvbridge_render_plain(r_hdr, &frame.frame, &plain, view, SRC_W, SRC_H, NULL);
        check(ok, "Plain HDR10 HDR Vivid frame renders cleanly");
        pl_tex out_tex = ok ? dvbridge_render_hdr10_texture(r_hdr) : NULL;
        check(out_tex != NULL, "Plain HDR10 output texture available");
        const int coords[4][2] = {{96, 54}, {288, 54}, {96, 162}, {288, 162}};
        for (int q = 0; q < 4; ++q) {
            float rgba[4] = {0};
            check(out_tex && read_tex_pixel(gl->gpu, out_tex, coords[q][0], coords[q][1], rgba),
                  "read Plain HDR10 pixel");
            memcpy(plain_hdr_out[q], rgba, sizeof(plain_hdr_out[q]));
            float md = 0.0f;
            check(max_rgb_diff(rgba, ref_out[q], &md), "Plain HDR10 GPU pixel matches Ch 9 CPU reference");
            if (md >= 2.5e-3f)
                printf("  q=%d gpu=(%.5f %.5f %.5f) ref=(%.5f %.5f %.5f) diff=%.5f\n",
                       q, rgba[0], rgba[1], rgba[2], ref_out[q][0], ref_out[q][1], ref_out[q][2], md);
        }

        /* Also test Plain SDR adaptation (Ch 10 group targeted_pq == 2080) */
        struct dvbridge_hdr10_mapping sdr_map = dvbridge_sdr_mapping(NULL);
        sdr_map.gamut = DVBRIDGE_HDR10_GAMUT_BT709;
        check(dvbridge_render_hdr10_mapping(r_hdr, &sdr_map), "SDR 100-nit mapping configured");
        const bool sdr_ok = dvbridge_render_plain(r_hdr, &frame.frame, &plain, view, SRC_W, SRC_H, NULL);
        check(sdr_ok, "Plain SDR HDR Vivid (targeted_pq==2080) renders cleanly");
        if (sdr_ok) {
            pl_tex st = dvbridge_render_hdr10_texture(r_hdr);
            float gray[4] = {0}, hi[4] = {0};
            check(st && read_tex_pixel(gl->gpu, st, 288, 54, gray) &&
                      read_tex_pixel(gl->gpu, st, 96, 162, hi),
                  "read Plain SDR output pixels");
            check(isfinite(gray[0]) && gray[0] >= 0.0f && gray[0] <= 1.0f &&
                      fabsf(gray[0] - gray[1]) < 2e-3f && fabsf(gray[1] - gray[2]) < 2e-3f,
                  "Plain SDR gray remains neutral and in [0,1]");
            check(isfinite(hi[0]) && hi[0] >= 0.0f && hi[0] <= 1.0f && hi[0] > gray[0],
                  "Plain SDR bright red stays valid & brighter than mid-gray");
        }

        /* HLG with stale/accidental hdrvivid must NOT trigger HDR Vivid (Decision 1) */
        struct dvbridge_plain hlg_plain = {.hlg = true, .hdrvivid = h};
        dvbridge_render_hdr10_mapping(r_hdr, &map);
        check(dvbridge_render_plain(r_hdr, &frame.frame, &hlg_plain, view, SRC_W, SRC_H, NULL),
              "Plain HLG frame renders through normal HLG path");
        dvbridge_renderer_destroy(r_hdr);
    }

    /* ---- Path B: LLDV (dvbridge_render_set_hdrvivid + dvbridge_render_rgb) ---- */
    {
        struct dvbridge_renderer *r_ll = dvbridge_renderer_create(gl->gpu, log);
        check(r_ll != NULL, "DV renderer created for LLDV");
        if (r_ll)
            dvbridge_render_use_picture16(r_ll, false);
        struct dvbridge_hdr10_mapping ll_map = {
            .enabled = true,
            .target = DVBRIDGE_HDR10_TARGET_HDR10,
            .peak = 600.0f,
            .black = 0.0f,
            .gamut = DVBRIDGE_HDR10_GAMUT_BT2020,
            .curve = DVBRIDGE_HDR10_CURVE_SPLINE,
        };
        check(dvbridge_render_set_low_latency(r_ll, &ll_map), "LLDV configured for 600-nit BT.2020");

        /* Build identity DV P8.1 metadata via dvbridge_hdrvivid_next() */
        struct dvbridge_hdrvivid_scene *scene = dvbridge_hdrvivid_scene_create();
        AVDynamicHDRVivid avv;
        memset(&avv, 0, sizeof(avv));
        avv.system_start_code = 1;
        avv.num_windows = 1;
        avv.params[0].minimum_maxrgb = (AVRational){10, 4095};
        avv.params[0].average_maxrgb = (AVRational){1200, 4095};
        avv.params[0].variance_maxrgb = (AVRational){200, 4095};
        avv.params[0].maximum_maxrgb = (AVRational){3000, 4095};
        avv.params[0].tone_mapping_mode_flag = 1;
        AVMasteringDisplayMetadata md;
        memset(&md, 0, sizeof(md));
        md.has_luminance = 1;
        md.min_luminance = (AVRational){50, 10000};
        md.max_luminance = (AVRational){4000, 1};
        size_t meta_bytes = 0;
        bool rep = false;
        const AVDOVIMetadata *dovi = dvbridge_hdrvivid_next(scene, &avv, NULL, 0, &md, NULL, &meta_bytes, &rep);
        check(dovi != NULL && meta_bytes > 0, "identity P8.1 DV metadata generated");

        dvbridge_render_set_base_transfer(r_ll, DVBRIDGE_BASE_PQ);
        dvbridge_render_set_hdrvivid(r_ll, &h);
        const struct dvbridge_geometry geom = {SRC_W, SRC_H, 0, 0, LL_W, LL_H};
        const bool ll_ok =
            r_ll && dovi && dvbridge_render_rgb(r_ll, &frame.frame, dovi, meta_bytes, 0.0, NAN, geom);
        if (!ll_ok)
            printf("  LLDV why: refused=%s not_drawn=%s\n",
                   dvbridge_render_refused(r_ll) ? dvbridge_render_refused(r_ll) : "(null)",
                   dvbridge_render_not_drawn(r_ll) ? dvbridge_render_not_drawn(r_ll) : "(null)");
        check(ll_ok, "LLDV HDR Vivid frame rendered cleanly");
        check(dvbridge_render_hdrvivid_curve(r_ll), "dvbridge_render_hdrvivid_curve() reports true");
        struct dvbridge_render_notes notes = {0};
        check(dvbridge_render_take_notes(r_ll, &notes) && notes.hdrvivid_ll,
              "dvbridge_render_take_notes() records hdrvivid_ll");

        pl_tex ll_tex = ll_ok ? dvbridge_render_texture(r_ll) : NULL;
        check(ll_tex != NULL, "LLDV RGB output texture available");
        const int ll_coords[4][2] = {{960, 540}, {2880, 540}, {960, 1620}, {2880, 1620}};
        for (int q = 0; q < 4; ++q) {
            float rgba[4] = {0};
            check(ll_tex && read_tex_pixel(gl->gpu, ll_tex, ll_coords[q][0], ll_coords[q][1], rgba),
                  "read LLDV pixel");
            float md1 = 0.0f, md2 = 0.0f;
            check(max_rgb_diff(rgba, ref_out[q], &md1),
                  "LLDV GPU pixel matches Ch 9 CPU reference");
            check(max_rgb_diff(rgba, plain_hdr_out[q], &md2),
                  "LLDV GPU pixel matches Plain HDR10 GPU pixel (shared shader)");
            if (md1 >= 2.5e-3f || md2 >= 2.5e-3f)
                printf("  LL q=%d ll=(%.5f %.5f %.5f) plain=(%.5f %.5f %.5f) ref=(%.5f %.5f %.5f)\n",
                       q, rgba[0], rgba[1], rgba[2], plain_hdr_out[q][0], plain_hdr_out[q][1],
                       plain_hdr_out[q][2], ref_out[q][0], ref_out[q][1], ref_out[q][2]);
        }

        /* HLG base transfer in LLDV must NOT activate HDR Vivid curve (Decision 1) */
        dvbridge_render_set_base_transfer(r_ll, DVBRIDGE_BASE_HLG_TO_PQ);
        check(dvbridge_render_rgb(r_ll, &frame.frame, dovi, meta_bytes, 1.0, NAN, geom),
              "LLDV HLG base transfer still renders cleanly");
        check(!dvbridge_render_hdrvivid_curve(r_ll),
              "LLDV HLG base transfer does NOT apply HDR Vivid Ch 9 shader");

        dvbridge_hdrvivid_scene_destroy(scene);
        dvbridge_renderer_destroy(r_ll);
    }

    dvbridge_gl_frame_release(&frame);
    glDeleteTextures(2, tex);
    pl_opengl_destroy(&gl);
    pl_log_destroy(&log);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, pb);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);

    printf("%d checks, %d failed\n%s\n", g_checks, g_failures, g_failures ? "FAILED" : "ALL PASSED");
    return g_failures != 0;
}
