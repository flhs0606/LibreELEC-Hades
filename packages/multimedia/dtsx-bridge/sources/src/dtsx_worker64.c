/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Dual-channel AArch64 shared-memory worker for DTS:X Profile 2 decoding (Core 1)
 * and real-time lossless DTS-HD MA / DTS:X XLL encoding (Core 2).
 */
#define _GNU_SOURCE
#include "dtsx_shm.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct DtsxXcoderPcmInput64 {
    uint32_t bit_width;
    uint32_t sample_rate;
    uint32_t spkr_mask;
    uint32_t num_channels;
    uint32_t num_samples;
    uint32_t pad_14;
    int32_t *ch_planes[31];
    uint64_t reserved[3];
} DtsxXcoderPcmInput64;

_Static_assert(sizeof(DtsxXcoderPcmInput64) == 296, "LP64 DtsxXcoderPcmInput64 must be 296 bytes");

typedef int (*dtsx_decoder_init_t)(void **ppDec, int argc, const char **argv);
typedef int (*dtsx_decoder_process_t)(void *pDec, const uint8_t *inBuf, uint32_t inSize,
                                      uint8_t **ppOutBuf, uint32_t *pOutSize);
typedef int (*dtsx_decoder_deinit_t)(void *pDec);

typedef uint32_t (*xcoder_get_sizeof_t)(uint32_t mode);
typedef int (*xcoder_init_t)(void *ctx, uint32_t mode);
typedef int (*xcoder_reset_t)(void *ctx);
typedef int (*xcoder_process_t)(void *ctx, DtsxXcoderPcmInput64 *pcm_in,
                                uint8_t **pp_out, uint32_t *p_total_bytes,
                                uint32_t subframe_sizes[2]);
typedef int (*xcoder_deinit_t)(void *ctx);

static DtsxBridgeShm *g_shm = NULL;
static volatile sig_atomic_t g_running = 1;

static dtsx_decoder_init_t    p_dec_init;
static dtsx_decoder_process_t p_dec_proc;
static dtsx_decoder_deinit_t  p_dec_deinit;

static xcoder_get_sizeof_t    p_xcoder_sizeof;
static xcoder_init_t          p_xcoder_init;
static xcoder_reset_t         p_xcoder_reset;
static xcoder_process_t       p_xcoder_proc;
static xcoder_deinit_t        p_xcoder_deinit;

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
    if (g_shm) {
        g_shm->dec.cmd = DTSX_CMD_SHUTDOWN;
        g_shm->enc.cmd = DTSX_CMD_SHUTDOWN;
        sem_post(&g_shm->dec.sem_req.sem);
        sem_post(&g_shm->enc.sem_req.sem);
    }
}

static uint32_t infer_spkr_mask_from_channels(uint32_t nch) {
    switch (nch) {
        case 1:  return DTSX_SPKR_MASK_1_0;
        case 2:  return DTSX_SPKR_MASK_2_0;
        case 3:  return DTSX_SPKR_MASK_3_0;
        case 4:  return DTSX_SPKR_MASK_4_0;
        case 5:  return DTSX_SPKR_MASK_5_0;
        case 6:  return DTSX_SPKR_MASK_5_1;
        case 7:  return DTSX_SPKR_MASK_6_1;
        case 8:  return DTSX_SPKR_MASK_7_1;
        case 10: return DTSX_SPKR_MASK_5_1_4;
        case 12: return DTSX_SPKR_MASK_7_1_4;
        default: return DTSX_SPKR_MASK_5_1;
    }
}

static void *dec_worker_thread(void *arg) {
    (void)arg;
    DtsxDecChannel *ch = &g_shm->dec;
    void *h_dec = NULL;

    while (g_running) {
        if (sem_wait(&ch->sem_req.sem) != 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        uint32_t cmd = ch->cmd;
        ch->cmd = DTSX_CMD_NONE;

        if (cmd == DTSX_CMD_SHUTDOWN || !g_running)
            break;

        if (!p_dec_init || !p_dec_proc || !p_dec_deinit) {
            ch->status = -ENOSYS;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        if (cmd == DTSX_CMD_RESET) {
            if (h_dec) {
                p_dec_deinit(h_dec);
                h_dec = NULL;
            }
            ch->status = 0;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        if (cmd == DTSX_CMD_PROCESS) {
            if (!h_dec) {
                const char *dec_argv[] = { "dtsx" };
                if (p_dec_init(&h_dec, 1, dec_argv) != 0 || !h_dec) {
                    h_dec = NULL;
                    ch->status = -EIO;
                    sem_post(&ch->sem_resp.sem);
                    continue;
                }
            }

            uint32_t in_len = ch->in_bytes;
            if (in_len == 0 || in_len > DTSX_MAX_PACKET_BYTES) {
                ch->status = -EINVAL;
                sem_post(&ch->sem_resp.sem);
                continue;
            }

            uint8_t *out_buf = NULL;
            uint32_t out_size = 0;
            int rc = p_dec_proc(h_dec, ch->in_data, in_len, &out_buf, &out_size);
            if (rc != 0 || !out_buf || out_size < 2048u) {
                ch->out_samples = 0;
                ch->status = (rc != 0) ? rc : -EAGAIN;
                sem_post(&ch->sem_resp.sem);
                continue;
            }

            uint32_t nch = out_size / 2048u;
            uint32_t nsamples = 1024u;
            if (nch == 0 || nch > DTSX_MAX_DEC_CHANNELS) {
                ch->out_samples = 0;
                ch->status = -ERANGE;
                sem_post(&ch->sem_resp.sem);
                continue;
            }

            const int16_t *src = (const int16_t *)out_buf;
            for (uint32_t s = 0; s < nsamples; ++s) {
                const int16_t *row = &src[s * nch];
                for (uint32_t c = 0; c < nch; ++c) {
                    ch->out_pcm[c][s] = row[c];
                }
            }

            ch->out_sample_rate = 48000u;
            ch->out_channels    = nch;
            ch->out_samples     = nsamples;
            ch->out_spkr_mask   = infer_spkr_mask_from_channels(nch);
            ch->status          = 0;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        ch->status = -EINVAL;
        sem_post(&ch->sem_resp.sem);
    }

    if (h_dec && p_dec_deinit)
        p_dec_deinit(h_dec);
    return NULL;
}

static void *enc_worker_thread(void *arg) {
    (void)arg;
    DtsxEncChannel *ch = &g_shm->enc;
    void *h_xcoder = NULL;
    uint32_t active_mask = 0;
    uint32_t active_samples = 0;

    while (g_running) {
        if (sem_wait(&ch->sem_req.sem) != 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        uint32_t cmd = ch->cmd;
        ch->cmd = DTSX_CMD_NONE;

        if (cmd == DTSX_CMD_SHUTDOWN || !g_running)
            break;

        if (!p_xcoder_sizeof || !p_xcoder_init || !p_xcoder_proc || !p_xcoder_deinit) {
            ch->status = -ENOSYS;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        if (cmd == DTSX_CMD_RESET) {
            if (h_xcoder) {
                if (p_xcoder_reset) {
                    p_xcoder_reset(h_xcoder);
                } else {
                    p_xcoder_deinit(h_xcoder);
                    free(h_xcoder);
                    h_xcoder = NULL;
                    active_mask = 0;
                    active_samples = 0;
                }
            }
            ch->status = 0;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        if (cmd == DTSX_CMD_PROCESS) {
            uint32_t mask = ch->spkr_mask;
            uint32_t nsamples = ch->num_samples;
            uint32_t nch = (uint32_t)__builtin_popcount(mask);

            if (mask == 0 || (mask >> 31) != 0 || nch == 0 || nch > 16 ||
                (nsamples != 512u && nsamples != 1024u)) {
                ch->status = -EINVAL;
                sem_post(&ch->sem_resp.sem);
                continue;
            }

            if (!h_xcoder || active_mask != mask || active_samples != nsamples) {
                if (h_xcoder) {
                    p_xcoder_deinit(h_xcoder);
                    free(h_xcoder);
                    h_xcoder = NULL;
                }
                uint32_t ctx_sz = p_xcoder_sizeof(1u);
                h_xcoder = calloc(1, (size_t)ctx_sz + 128u);
                if (!h_xcoder || p_xcoder_init(h_xcoder, 1u) != 0) {
                    free(h_xcoder);
                    h_xcoder = NULL;
                    ch->status = -EIO;
                    sem_post(&ch->sem_resp.sem);
                    continue;
                }
                active_mask = mask;
                active_samples = nsamples;
            }

            DtsxXcoderPcmInput64 pcm_in;
            memset(&pcm_in, 0, sizeof(pcm_in));
            pcm_in.bit_width    = 24u;
            pcm_in.sample_rate  = (ch->sample_rate > 0) ? ch->sample_rate : 48000u;
            pcm_in.spkr_mask    = mask;
            pcm_in.num_channels = nch;
            pcm_in.num_samples  = nsamples;

            for (uint32_t b = 0; b < DTSX_MAX_ENC_PLANES; ++b) {
                if ((mask >> b) & 1u)
                    pcm_in.ch_planes[b] = ch->in_pcm_planes[b];
            }

            uint8_t *encoded_bs = NULL;
            uint32_t total_bytes = 0;
            uint32_t sub_sizes[2] = { 0, 0 };
            int rc = p_xcoder_proc(h_xcoder, &pcm_in, &encoded_bs, &total_bytes, sub_sizes);
            if (rc != 0 || !encoded_bs || total_bytes == 0 || total_bytes > DTSX_MAX_XLL_BYTES) {
                ch->out_total_bytes = 0;
                ch->out_sub_sizes[0] = 0;
                ch->out_sub_sizes[1] = 0;
                ch->status = (rc != 0) ? rc : -EIO;
                sem_post(&ch->sem_resp.sem);
                continue;
            }

            memcpy(ch->out_xll, encoded_bs, total_bytes);
            ch->out_total_bytes  = total_bytes;
            ch->out_sub_sizes[0] = (sub_sizes[0] > 0) ? sub_sizes[0] : total_bytes;
            ch->out_sub_sizes[1] = sub_sizes[1];
            ch->status           = 0;
            sem_post(&ch->sem_resp.sem);
            continue;
        }

        ch->status = -EINVAL;
        sem_post(&ch->sem_resp.sem);
    }

    if (h_xcoder && p_xcoder_deinit) {
        p_xcoder_deinit(h_xcoder);
        free(h_xcoder);
    }
    return NULL;
}

int main(int argc, char **argv) {
    const char *lib_path = (argc > 1 && argv[1][0] != '\0') ? argv[1] : getenv("DTSX_LIB_OVERRIDE");
    if (!lib_path || lib_path[0] == '\0')
        lib_path = DTSX_LIB_PATH;

    const char *shm_name = getenv("DTSX_SHM_OVERRIDE");
    if (!shm_name || shm_name[0] == '\0')
        shm_name = DTSX_SHM_NAME;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    mode_t old_umask = umask(0);
    int fd = shm_open(shm_name, O_CREAT | O_RDWR, 0666);
    umask(old_umask);
    if (fd < 0) {
        perror("dtsx_worker64: shm_open");
        return 1;
    }
    if (ftruncate(fd, (off_t)sizeof(DtsxBridgeShm)) != 0) {
        perror("dtsx_worker64: ftruncate");
        close(fd);
        return 1;
    }

    g_shm = (DtsxBridgeShm *)mmap(NULL, sizeof(DtsxBridgeShm),
                                  PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_shm == MAP_FAILED) {
        g_shm = NULL;
        perror("dtsx_worker64: mmap");
        return 1;
    }

    memset(g_shm, 0, sizeof(DtsxBridgeShm));
    g_shm->magic      = DTSX_SHM_MAGIC;
    g_shm->version    = DTSX_SHM_VERSION;
    g_shm->worker_pid = (uint32_t)getpid();
    sem_init(&g_shm->dec.sem_req.sem, 1, 0);
    sem_init(&g_shm->dec.sem_resp.sem, 1, 0);
    sem_init(&g_shm->enc.sem_req.sem, 1, 0);
    sem_init(&g_shm->enc.sem_resp.sem, 1, 0);

    void *h_lib = dlopen(lib_path, RTLD_NOW);
    if (!h_lib) {
        fprintf(stderr, "dtsx_worker64: dlopen(%s) failed: %s\n", lib_path, dlerror());
        g_shm->worker_error = -ENOENT;
        g_shm->worker_ready = 0xFFFFFFFFu;
        munmap(g_shm, sizeof(DtsxBridgeShm));
        return 2;
    }

    p_dec_init      = (dtsx_decoder_init_t)dlsym(h_lib, "dtsx_decoder_init");
    p_dec_proc      = (dtsx_decoder_process_t)dlsym(h_lib, "dtsx_decoder_process");
    p_dec_deinit    = (dtsx_decoder_deinit_t)dlsym(h_lib, "dtsx_decoder_deinit");

    p_xcoder_sizeof = (xcoder_get_sizeof_t)dlsym(h_lib, "DTS_Xcoder_Transcode_API_GetSizeOf");
    p_xcoder_init   = (xcoder_init_t)dlsym(h_lib, "DTS_Xcoder_Transcode_API_Initialize");
    p_xcoder_reset  = (xcoder_reset_t)dlsym(h_lib, "DTS_Xcoder_Transcode_API_Reset");
    p_xcoder_proc   = (xcoder_process_t)dlsym(h_lib, "DTS_Xcoder_Transcode_API_Process");
    p_xcoder_deinit = (xcoder_deinit_t)dlsym(h_lib, "DTS_Xcoder_Transcode_API_Deinitialize");

    uint32_t caps = 0;
    if (p_dec_init && p_dec_proc && p_dec_deinit)
        caps |= DTSX_CAP_DECODER_P2;
    if (p_xcoder_sizeof && p_xcoder_init && p_xcoder_proc && p_xcoder_deinit)
        caps |= DTSX_CAP_XCODER_XLL;

    if ((caps & DTSX_CAP_XCODER_XLL) == 0) {
        fprintf(stderr, "dtsx_worker64: missing DTS_Xcoder_Transcode_API_* symbols in %s\n", lib_path);
        g_shm->worker_error = -ENOSYS;
        g_shm->worker_ready = 0xFFFFFFFFu;
        dlclose(h_lib);
        munmap(g_shm, sizeof(DtsxBridgeShm));
        return 3;
    }

    g_shm->capabilities = caps;

    pthread_t th_dec, th_enc;
    if (pthread_create(&th_dec, NULL, dec_worker_thread, NULL) != 0 ||
        pthread_create(&th_enc, NULL, enc_worker_thread, NULL) != 0) {
        fprintf(stderr, "dtsx_worker64: pthread_create failed\n");
        g_shm->worker_error = -ENOMEM;
        g_shm->worker_ready = 0xFFFFFFFFu;
        dlclose(h_lib);
        munmap(g_shm, sizeof(DtsxBridgeShm));
        return 4;
    }

    __atomic_store_n(&g_shm->worker_ready, 1u, __ATOMIC_RELEASE);
    fprintf(stderr, "dtsx_worker64: ready (pid=%u caps=0x%x lib=%s)\n",
            g_shm->worker_pid, caps, lib_path);

    pthread_join(th_dec, NULL);
    pthread_join(th_enc, NULL);

    __atomic_store_n(&g_shm->worker_ready, 0u, __ATOMIC_RELEASE);
    dlclose(h_lib);
    munmap(g_shm, sizeof(DtsxBridgeShm));
    shm_unlink(shm_name);
    return 0;
}
