/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DTSX_SHM_H
#define DTSX_SHM_H

#include <errno.h>
#include <limits.h>
#include <semaphore.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <linux/futex.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DTSX_SHM_NAME          "/dtsx_bridge"
#define DTSX_SHM_PATH          "/dev/shm/dtsx_bridge"
#define DTSX_LIB_PATH          "/storage/.config/dtsx/libHwAudio_dtsx.so"

#define DTSX_SHM_MAGIC         0x44545832u /* "DTX2" */
#define DTSX_SHM_VERSION       2u

#define DTSX_CAP_DECODER_P2    (1u << 0)
#define DTSX_CAP_XCODER_XLL    (1u << 1)

#define DTSX_CMD_NONE          0u
#define DTSX_CMD_PROCESS       1u
#define DTSX_CMD_RESET         2u
#define DTSX_CMD_SHUTDOWN      99u

#define DTSX_MAX_PACKET_BYTES  65536u
#define DTSX_MAX_XLL_BYTES     65536u
#define DTSX_MAX_DEC_CHANNELS  16u
#define DTSX_MAX_DEC_SAMPLES   2048u
#define DTSX_MAX_ENC_PLANES    31u
#define DTSX_MAX_ENC_SAMPLES   1024u

/* Verified DTS-HD MA / DTS:X XLL speaker activity masks:
 * bit 0:  FC   | bit 1:  FL   | bit 2:  FR   | bit 3:  Ls   | bit 4:  Rs
 * bit 5:  LFE  | bit 6:  BC   | bit 7:  BL   | bit 8:  BR   | bit 9:  SL
 * bit 10: SR   | bit 13: TFL  | bit 15: TFR  | bit 23: TBL  | bit 24: TBR
 */
#define DTSX_SPKR_MASK_1_0     0x00000001u
#define DTSX_SPKR_MASK_2_0     0x00000006u
#define DTSX_SPKR_MASK_2_1     0x00000026u
#define DTSX_SPKR_MASK_3_0     0x00000007u
#define DTSX_SPKR_MASK_3_1     0x00000027u
#define DTSX_SPKR_MASK_4_0     0x0000001eu
#define DTSX_SPKR_MASK_4_1     0x0000003eu
#define DTSX_SPKR_MASK_5_0     0x0000001fu
#define DTSX_SPKR_MASK_5_1     0x0000003fu
#define DTSX_SPKR_MASK_6_1     0x0000007fu
#define DTSX_SPKR_MASK_7_1     0x000007a7u
#define DTSX_SPKR_MASK_5_1_2   0x0000a03fu
#define DTSX_SPKR_MASK_7_1_2   0x0000a7a7u
#define DTSX_SPKR_MASK_5_1_4   0x0180a03fu
#define DTSX_SPKR_MASK_7_1_4   0x0180a7a7u

typedef union DtsxAlignedSem {
    sem_t   sem;
    uint8_t pad[64];
} __attribute__((aligned(64))) DtsxAlignedSem;

/* Channel 0: Core 1 DTS:X Profile 2 compressed frame -> planar int16 PCM */
typedef struct DtsxDecChannel {
    DtsxAlignedSem    sem_req;
    DtsxAlignedSem    sem_resp;
    volatile uint32_t client_lock;
    volatile uint32_t cmd;
    volatile int32_t  status;
    uint32_t          in_bytes;
    uint32_t          out_sample_rate;
    uint32_t          out_channels;
    uint32_t          out_samples;
    uint32_t          out_spkr_mask;
    uint8_t           reserved[32];
    uint8_t           in_data[DTSX_MAX_PACKET_BYTES];
    int16_t           out_pcm[DTSX_MAX_DEC_CHANNELS][DTSX_MAX_DEC_SAMPLES];
} __attribute__((aligned(64))) DtsxDecChannel;

/* Channel 1: Core 2 planar 24-bit int32 PCM -> lossless DTS-HD MA / DTS:X XLL ES */
typedef struct DtsxEncChannel {
    DtsxAlignedSem    sem_req;
    DtsxAlignedSem    sem_resp;
    volatile uint32_t client_lock;
    volatile uint32_t cmd;
    volatile int32_t  status;
    uint32_t          bit_width;
    uint32_t          sample_rate;
    uint32_t          spkr_mask;
    uint32_t          num_channels;
    uint32_t          num_samples;
    uint32_t          out_total_bytes;
    uint32_t          out_sub_sizes[2];
    uint8_t           reserved[20];
    int32_t           in_pcm_planes[DTSX_MAX_ENC_PLANES][DTSX_MAX_ENC_SAMPLES];
    uint8_t           out_xll[DTSX_MAX_XLL_BYTES];
} __attribute__((aligned(64))) DtsxEncChannel;

typedef struct DtsxBridgeShm {
    uint32_t          magic;
    uint32_t          version;
    volatile uint32_t worker_ready;
    volatile int32_t  worker_error;
    uint32_t          worker_pid;
    uint32_t          capabilities;
    uint8_t           reserved_hdr[40];
    DtsxDecChannel    dec;
    DtsxEncChannel    enc;
} __attribute__((aligned(64))) DtsxBridgeShm;

#if defined(__cplusplus)
static_assert(sizeof(DtsxBridgeShm) == 324032, "DtsxBridgeShm cross-arch size mismatch");
#else
_Static_assert(sizeof(DtsxBridgeShm) == 324032, "DtsxBridgeShm cross-arch size mismatch");
#endif

/* Cross-process futex mutex for x86_64 callers (0=unlocked, 1=locked, 2=contended). */
static inline void dtsx_channel_lock(volatile uint32_t *lock) {
    uint32_t c = 0;
    if (__atomic_compare_exchange_n(lock, &c, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    if (c != 2u)
        c = __atomic_exchange_n(lock, 2u, __ATOMIC_ACQUIRE);
    while (c != 0u) {
        syscall(SYS_futex, (uint32_t *)lock, FUTEX_WAIT, 2u, NULL, NULL, 0);
        c = __atomic_exchange_n(lock, 2u, __ATOMIC_ACQUIRE);
    }
}

static inline void dtsx_channel_unlock(volatile uint32_t *lock) {
    if (__atomic_fetch_sub(lock, 1u, __ATOMIC_RELEASE) != 1u) {
        __atomic_store_n(lock, 0u, __ATOMIC_RELEASE);
        syscall(SYS_futex, (uint32_t *)lock, FUTEX_WAKE, 1, NULL, NULL, 0);
    }
}

static inline int dtsx_sem_wait_ms(sem_t *sem, int timeout_ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return -1;
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    while (sem_timedwait(sem, &ts) != 0) {
        if (errno == EINTR)
            continue;
        return -1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DTSX_SHM_H */
