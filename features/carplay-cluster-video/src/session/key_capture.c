/*
 * key_capture.c - runtime scanner and in-memory hook for the Wave 2
 * libNmeCarPlay screen key derivation function.
 *
 * No fixed address is assumed: the library may be loaded at any base and may
 * differ from the one analysed, as long as it still has the two protocol
 * strings and the same ARM PIC shape around them.  If the pattern is not
 * found the hook simply does not install and the rest of the session hook
 * stays inert for decryption.
 */

#define _GNU_SOURCE
#include "key_capture.h"

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAX_LOAD_SEGMENTS 8

typedef struct {
    uintptr_t vaddr;   /* relative to load bias */
    uintptr_t memsz;
    uint32_t flags;
} LoadSeg;

typedef struct {
    uintptr_t base;
    LoadSeg segs[MAX_LOAD_SEGMENTS];
    int nsegs;
    uintptr_t got_vaddr;
    int have_got;
} LibInfo;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static uint8_t g_key[16];
static int g_have_key;
static int g_install_started;
static int g_patched;
static pthread_once_t g_install_once = PTHREAD_ONCE_INIT;

/* Original function reached through our trampoline. */
typedef void (*KeyDeriveFn)(const void *key, uint32_t keylen, uint64_t cid,
                            void *out_a, void *out_b);
static KeyDeriveFn g_real_derive;

/* Saved prologue, for restoring on unload. */
static uintptr_t g_patch_entry;
static uint32_t g_saved_prologue[2];
static void *g_trampoline;

static int debug_enabled(void)
{
    const char *s = getenv("NWR_CARPLAY_CLUSTER_DEBUG");
    return s && *s && strcmp(s, "0") != 0;
}

#define DBG(...) do { if (debug_enabled()) { fprintf(stderr, "nwr-carplay-hook: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static void key_derive_hook(const void *key, uint32_t keylen, uint64_t cid,
                            void *out_a, void *out_b)
{
    if (key && keylen >= 16 && keylen <= 32) {
        pthread_mutex_lock(&g_lock);
        if (!g_have_key) {
            memcpy(g_key, key, 16);
            g_have_key = 1;
            pthread_cond_broadcast(&g_cond);
            DBG("session key captured from stock key derivation (cid=%llu, len=%u)",
                (unsigned long long)cid, keylen);
        }
        pthread_mutex_unlock(&g_lock);
    }
    if (g_real_derive) {
        g_real_derive(key, keylen, cid, out_a, out_b);
    }
}

static int read_elf_info(uintptr_t base, LibInfo *out)
{
    memset(out, 0, sizeof(*out));
    out->base = base;
    const ElfW(Ehdr) *eh = (const ElfW(Ehdr) *)base;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0) {
        return -1;
    }
    const ElfW(Phdr) *ph = (const ElfW(Phdr) *)(base + eh->e_phoff);
    uintptr_t dyn_addr = 0;
    size_t dyn_size = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && out->nsegs < MAX_LOAD_SEGMENTS) {
            LoadSeg *s = &out->segs[out->nsegs++];
            s->vaddr = (uintptr_t)ph[i].p_vaddr;
            s->memsz = (uintptr_t)ph[i].p_memsz;
            s->flags = ph[i].p_flags;
        } else if (ph[i].p_type == PT_DYNAMIC) {
            dyn_addr = base + (uintptr_t)ph[i].p_vaddr;
            dyn_size = (size_t)ph[i].p_memsz;
        }
    }
    if (dyn_addr) {
        const ElfW(Dyn) *dyn = (const ElfW(Dyn) *)dyn_addr;
        size_t count = dyn_size / sizeof(*dyn);
        for (size_t i = 0; i < count && dyn[i].d_tag != DT_NULL; i++) {
            if (dyn[i].d_tag == DT_PLTGOT) {
                uintptr_t v = (uintptr_t)dyn[i].d_un.d_ptr;
                if (v >= base && v < base + 0x40000000u) {
                    out->got_vaddr = v - base;
                } else {
                    out->got_vaddr = v;
                }
                out->have_got = 1;
                break;
            }
        }
    }
    return out->nsegs > 0 ? 0 : -1;
}

static int find_lib_cb(struct dl_phdr_info *info, size_t size, void *user)
{
    (void)size;
    LibInfo *out = (LibInfo *)user;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "libNmeCarPlay.so")) {
        return 0;
    }
    if (read_elf_info((uintptr_t)info->dlpi_addr, out) != 0) {
        return 0;
    }
    return 1;
}

static int find_bytes(uintptr_t start, size_t len, const char *needle,
                      size_t nlen, uintptr_t *addr_out)
{
    if (nlen == 0 || len < nlen) {
        return 0;
    }
    const unsigned char *p = (const unsigned char *)start;
    for (size_t i = 0; i + nlen <= len; i++) {
        if (p[i] == (unsigned char)needle[0] && memcmp(p + i, needle, nlen) == 0) {
            *addr_out = start + i;
            return 1;
        }
    }
    return 0;
}

static int ldr_literal_target(uint32_t insn, uintptr_t insn_addr, uintptr_t *target)
{
    /* ARM mode: cond 010 P U ... L Rn=1111 Rd imm12 (immediate offset).
     * 0xE59Fxxxx with U=1, 0xE51Fxxxx with U=0. */
    if ((insn & 0x0F7F0000u) != 0x051F0000u) {
        return 0;
    }
    uint32_t imm = insn & 0xfffu;
    intptr_t delta = (intptr_t)imm;
    if (!(insn & 0x00800000u)) {
        delta = -delta;
    }
    *target = (uintptr_t)((intptr_t)insn_addr + 8 + delta);
    return 1;
}

static int is_push_lr(uint32_t insn)
{
    /* stmdb sp!, {..., lr} */
    return (insn & 0xffff0000u) == 0xe92d0000u && (insn & 0x00004000u) != 0;
}

static int try_patch_lib(const LibInfo *li)
{
    uintptr_t str1_addr = 0, str2_addr = 0;
    uintptr_t ro_start = 0, ro_len = 0;
    uintptr_t tx_start = 0, tx_len = 0;

    for (int i = 0; i < li->nsegs; i++) {
        const LoadSeg *s = &li->segs[i];
        if ((s->flags & PF_X) && !tx_start) {
            tx_start = li->base + s->vaddr;
            tx_len = s->memsz;
        }
    }
    if (!tx_start || !li->have_got) {
        return 0;
    }
    for (int i = 0; i < li->nsegs && (!str1_addr || !str2_addr); i++) {
        const LoadSeg *s = &li->segs[i];
        if (!(s->flags & PF_R)) {
            continue;
        }
        uintptr_t start = li->base + s->vaddr;
        if (!str1_addr) {
            find_bytes(start, s->memsz, "AirPlayStreamKey", 17, &str1_addr);
        }
        if (!str2_addr) {
            find_bytes(start, s->memsz, "AirPlayStreamIV", 16, &str2_addr);
        }
        if (str1_addr) {
            ro_start = start;
            ro_len = s->memsz;
        }
    }
    (void)ro_start;
    (void)ro_len;
    if (!str1_addr || !str2_addr) {
        return 0;
    }
    uintptr_t s1 = str1_addr - li->base;
    uintptr_t s2 = str2_addr - li->base;
    uint32_t delta1 = (uint32_t)(s1 - li->got_vaddr);
    uint32_t delta2 = (uint32_t)(s2 - li->got_vaddr);

    const uint32_t *words = (const uint32_t *)tx_start;
    size_t nwords = tx_len / 4;
    for (size_t i = 0; i + 1 < nwords; i++) {
        if (words[i] != delta1 || words[i + 1] != delta2) {
            continue;
        }
        uintptr_t lit_addr = tx_start + i * 4;
        /* Find a literal-load instruction pointing at either word. */
        for (size_t j = 0; j + 1 < nwords; j++) {
            uintptr_t insn_addr = tx_start + j * 4;
            uint32_t insn = words[j];
            uintptr_t target = 0;
            if (!ldr_literal_target(insn, insn_addr, &target)) {
                continue;
            }
            if (target != lit_addr && target != lit_addr + 4) {
                continue;
            }
            /* Walk backwards to the function's push {..., lr}. */
            uintptr_t entry = 0;
            for (size_t back = 0; back < 0x400 / 4 && j >= back; back++) {
                uintptr_t a = tx_start + (j - back) * 4;
                uint32_t w = words[j - back];
                if (is_push_lr(w)) {
                    entry = a;
                    if ((insn_addr - entry) <= 0x300) {
                        break;
                    }
                }
            }
            if (!entry || entry < tx_start || entry + 16 > tx_start + tx_len) {
                continue;
            }
            if (((uintptr_t)&key_derive_hook) & 1u) {
                DBG("key hook was built in Thumb state; cannot install ARM jump");
                return 0;
            }
            uint32_t *patch = (uint32_t *)entry;
            if (patch[0] == 0xe51ff004u) {
                g_patched = 1;
                return 1;
            }
            /* The second instruction must not be PC-relative (we copy the
             * first 8 bytes into the trampoline).  A vpush or other simple
             * instruction is fine; a literal load or branch is not. */
            uint32_t second = patch[1];
            if ((second & 0x0f7f0000u) == 0x051f0000u ||
                (second & 0x0e000000u) == 0x0a000000u) {
                continue;
            }

            long pagesz = sysconf(_SC_PAGESIZE);
            if (pagesz <= 0) {
                pagesz = 4096;
            }
            uintptr_t page = entry & ~((uintptr_t)pagesz - 1);
            if (mprotect((void *)page, (size_t)pagesz,
                         PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
                DBG("mprotect text failed: %s", strerror(errno));
                return 0;
            }
            g_saved_prologue[0] = patch[0];
            g_saved_prologue[1] = patch[1];

            void *tramp = mmap(NULL, (size_t)pagesz,
                               PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (tramp == MAP_FAILED) {
                mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC);
                return 0;
            }
            uint32_t *tw = (uint32_t *)tramp;
            tw[0] = g_saved_prologue[0];
            tw[1] = g_saved_prologue[1];
            tw[2] = 0xe51ff004u; /* ldr pc, [pc, #-4] */
            tw[3] = (uint32_t)(entry + 8);
            if (mprotect(tramp, (size_t)pagesz,
                         PROT_READ | PROT_EXEC) != 0) {
                munmap(tramp, (size_t)pagesz);
                mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC);
                return 0;
            }
            __builtin___clear_cache((char *)tramp, (char *)tramp + 32);
            g_trampoline = tramp;
            g_real_derive = (KeyDeriveFn)(uintptr_t)tramp;
            g_patch_entry = entry;
            __sync_synchronize();

            patch[0] = 0xe51ff004u;
            patch[1] = (uint32_t)(uintptr_t)&key_derive_hook;
            __builtin___clear_cache((char *)entry, (char *)entry + 8);
            mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC);
            g_patched = 1;
            DBG("installed key capture at %p (base %p, literal %p)",
                (void *)entry, (void *)li->base, (void *)lit_addr);
            return 1;
        }
    }
    return 0;
}

static int try_scan_once(void)
{
    LibInfo li;
    memset(&li, 0, sizeof(li));
    if (!dl_iterate_phdr(find_lib_cb, &li)) {
        return 0;
    }
    return try_patch_lib(&li);
}

static void sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void *scan_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 300; i++) {
        if (__sync_fetch_and_or(&g_patched, 0)) {
            return NULL;
        }
        if (try_scan_once()) {
            return NULL;
        }
        sleep_ms(200);
    }
    DBG("libNmeCarPlay screen key derivation pattern not found; key capture disabled");
    return NULL;
}

static void install_once(void)
{
    if (try_scan_once()) {
        return;
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, scan_thread, NULL) == 0) {
        pthread_detach(tid);
    }
}

void nwr_key_capture_install(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_install_started) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_install_started = 1;
    pthread_mutex_unlock(&g_lock);
    pthread_once(&g_install_once, install_once);
}

int nwr_key_capture_poll(uint8_t key[16])
{
    int have;
    pthread_mutex_lock(&g_lock);
    have = g_have_key;
    if (have && key) {
        memcpy(key, g_key, 16);
    }
    pthread_mutex_unlock(&g_lock);
    return have;
}

int nwr_key_capture_wait(uint8_t key[16], int timeout_ms)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&g_lock);
    while (!g_have_key) {
        int rc = pthread_cond_timedwait(&g_cond, &g_lock, &deadline);
        if (rc == ETIMEDOUT) {
            break;
        }
    }
    int have = g_have_key;
    if (have && key) {
        memcpy(key, g_key, 16);
    }
    pthread_mutex_unlock(&g_lock);
    return have;
}

__attribute__((destructor))
static void key_capture_restore(void)
{
    if (g_patched && g_patch_entry) {
        long pagesz = sysconf(_SC_PAGESIZE);
        if (pagesz <= 0) {
            pagesz = 4096;
        }
        uintptr_t page = g_patch_entry & ~((uintptr_t)pagesz - 1);
        if (mprotect((void *)page, (size_t)pagesz,
                     PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            uint32_t *patch = (uint32_t *)g_patch_entry;
            patch[0] = g_saved_prologue[0];
            patch[1] = g_saved_prologue[1];
            __builtin___clear_cache((char *)g_patch_entry,
                                    (char *)g_patch_entry + 8);
            mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC);
        }
    }
}
