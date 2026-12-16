/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Minimal Android Bionic LP64 -> GNU glibc AArch64 ABI compatibility shim
 * built as liblog.so (first DT_NEEDED of libHwAudio_dtsx.so).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    (void)prio;
    (void)tag;
    (void)fmt;
    return 0;
}

int __system_property_get(const char *name, char *value) {
    (void)name;
    if (value)
        value[0] = '\0';
    return 0;
}

void android_set_abort_message(const char *msg) {
    (void)msg;
}

int *__errno(void) {
    return __errno_location();
}

size_t __strlen_chk(const char *s, size_t s_len) {
    size_t ret = strlen(s);
    if (__builtin_expect(ret >= s_len, 0))
        abort();
    return ret;
}

/* Bionic LP64 FILE __sF[3] (152 bytes each) -> glibc stdin/stdout/stderr */
#define BIONIC_FILE_SIZE 152
unsigned char __sF[3 * BIONIC_FILE_SIZE];

static inline FILE *map_bionic_fp(FILE *fp) {
    uintptr_t p = (uintptr_t)fp;
    uintptr_t base = (uintptr_t)__sF;
    if (p >= base && p < base + sizeof(__sF)) {
        size_t idx = (size_t)(p - base) / BIONIC_FILE_SIZE;
        if (idx == 0) return stdin;
        if (idx == 1) return stdout;
        return stderr;
    }
    return fp;
}

int vfprintf(FILE *stream, const char *format, va_list ap) {
    static int (*real_vfprintf)(FILE *, const char *, va_list) = NULL;
    if (!real_vfprintf)
        real_vfprintf = (int (*)(FILE *, const char *, va_list))dlsym(RTLD_NEXT, "vfprintf");
    return real_vfprintf(map_bionic_fp(stream), format, ap);
}

int fprintf(FILE *stream, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfprintf(map_bionic_fp(stream), format, ap);
    va_end(ap);
    return r;
}

int fputc(int c, FILE *stream) {
    static int (*real_fputc)(int, FILE *) = NULL;
    if (!real_fputc)
        real_fputc = (int (*)(int, FILE *))dlsym(RTLD_NEXT, "fputc");
    return real_fputc(c, map_bionic_fp(stream));
}

int fputs(const char *s, FILE *stream) {
    static int (*real_fputs)(const char *, FILE *) = NULL;
    if (!real_fputs)
        real_fputs = (int (*)(const char *, FILE *))dlsym(RTLD_NEXT, "fputs");
    return real_fputs(s, map_bionic_fp(stream));
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream) {
    static size_t (*real_fwrite)(const void *, size_t, size_t, FILE *) = NULL;
    if (!real_fwrite)
        real_fwrite = (size_t (*)(const void *, size_t, size_t, FILE *))dlsym(RTLD_NEXT, "fwrite");
    return real_fwrite(ptr, size, nmemb, map_bionic_fp(stream));
}

int fflush(FILE *stream) {
    static int (*real_fflush)(FILE *) = NULL;
    if (!real_fflush)
        real_fflush = (int (*)(FILE *))dlsym(RTLD_NEXT, "fflush");
    return real_fflush(stream ? map_bionic_fp(stream) : NULL);
}

int fclose(FILE *stream) {
    static int (*real_fclose)(FILE *) = NULL;
    if (!real_fclose)
        real_fclose = (int (*)(FILE *))dlsym(RTLD_NEXT, "fclose");
    FILE *mapped = map_bionic_fp(stream);
    if (mapped == stdin || mapped == stdout || mapped == stderr)
        return 0;
    return real_fclose(mapped);
}

/* Bionic LP64 pthread_mutex_t (40 bytes) -> glibc AArch64 pthread_mutex_t (48 bytes) */
#define BIONIC_MTX_MAGIC 0x42494f4e4d545831ULL

typedef struct BionicMutexSlot {
    uint32_t         bionic_state;
    uint32_t         pad;
    uint64_t         magic;
    pthread_mutex_t *native_mtx;
    uint64_t         reserved[2];
} BionicMutexSlot;

_Static_assert(sizeof(BionicMutexSlot) == 40, "Bionic LP64 pthread_mutex_t must be 40 bytes");

typedef int (*pfn_mtx_init_t)(pthread_mutex_t *, const pthread_mutexattr_t *);
typedef int (*pfn_mtx_op_t)(pthread_mutex_t *);

static pfn_mtx_init_t real_mtx_init;
static pfn_mtx_op_t   real_mtx_lock;
static pfn_mtx_op_t   real_mtx_trylock;
static pfn_mtx_op_t   real_mtx_unlock;
static pfn_mtx_op_t   real_mtx_destroy;
static volatile uint32_t g_shim_spin = 0;

static void resolve_real_mutex_syms(void) {
    if (__atomic_load_n(&real_mtx_unlock, __ATOMIC_ACQUIRE))
        return;
    real_mtx_init    = (pfn_mtx_init_t)dlsym(RTLD_NEXT, "pthread_mutex_init");
    real_mtx_lock    = (pfn_mtx_op_t)dlsym(RTLD_NEXT, "pthread_mutex_lock");
    real_mtx_trylock = (pfn_mtx_op_t)dlsym(RTLD_NEXT, "pthread_mutex_trylock");
    real_mtx_destroy = (pfn_mtx_op_t)dlsym(RTLD_NEXT, "pthread_mutex_destroy");
    __atomic_store_n(&real_mtx_unlock, (pfn_mtx_op_t)dlsym(RTLD_NEXT, "pthread_mutex_unlock"), __ATOMIC_RELEASE);
}

static void spin_acquire(void) {
    uint32_t expected = 0;
    while (!__atomic_compare_exchange_n(&g_shim_spin, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        expected = 0;
}

static void spin_release(void) {
    __atomic_store_n(&g_shim_spin, 0u, __ATOMIC_RELEASE);
}

static pthread_mutex_t *ensure_native_mutex(BionicMutexSlot *slot, const pthread_mutexattr_t *attr, int force_reinit) {
    resolve_real_mutex_syms();
    if (!force_reinit && __atomic_load_n(&slot->magic, __ATOMIC_ACQUIRE) == BIONIC_MTX_MAGIC && slot->native_mtx)
        return slot->native_mtx;

    spin_acquire();
    if (force_reinit || slot->magic != BIONIC_MTX_MAGIC || !slot->native_mtx) {
        pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
        if (m) {
            int mtype = 0;
            if (attr)
                mtype = (int)(*(const uint32_t *)attr & 3u);
            else
                mtype = (int)((slot->bionic_state >> 14) & 3u);

            pthread_mutexattr_t gattr;
            pthread_mutexattr_init(&gattr);
            if (mtype == 1)
                pthread_mutexattr_settype(&gattr, PTHREAD_MUTEX_RECURSIVE);
            else if (mtype == 2)
                pthread_mutexattr_settype(&gattr, PTHREAD_MUTEX_ERRORCHECK);
            real_mtx_init(m, &gattr);
            pthread_mutexattr_destroy(&gattr);

            slot->native_mtx = m;
            __atomic_store_n(&slot->magic, BIONIC_MTX_MAGIC, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_t *res = slot->native_mtx;
    spin_release();
    return res;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr) {
    BionicMutexSlot *slot = (BionicMutexSlot *)mutex;
    return ensure_native_mutex(slot, attr, 1) ? 0 : ENOMEM;
}

int pthread_mutex_lock(pthread_mutex_t *mutex) {
    pthread_mutex_t *m = ensure_native_mutex((BionicMutexSlot *)mutex, NULL, 0);
    return m ? real_mtx_lock(m) : EINVAL;
}

int pthread_mutex_trylock(pthread_mutex_t *mutex) {
    pthread_mutex_t *m = ensure_native_mutex((BionicMutexSlot *)mutex, NULL, 0);
    return m ? real_mtx_trylock(m) : EINVAL;
}

int pthread_mutex_unlock(pthread_mutex_t *mutex) {
    pthread_mutex_t *m = ensure_native_mutex((BionicMutexSlot *)mutex, NULL, 0);
    return m ? real_mtx_unlock(m) : EINVAL;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex) {
    resolve_real_mutex_syms();
    BionicMutexSlot *slot = (BionicMutexSlot *)mutex;
    int rc = 0;
    spin_acquire();
    if (slot->magic == BIONIC_MTX_MAGIC && slot->native_mtx) {
        rc = real_mtx_destroy(slot->native_mtx);
        free(slot->native_mtx);
        slot->native_mtx = NULL;
        slot->magic = 0;
    }
    spin_release();
    return rc;
}
