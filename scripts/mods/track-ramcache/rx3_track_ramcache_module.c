/* SPDX-License-Identifier: MPL-2.0 */
/* Track RAM Cache & USB/LINK Unplug Resilience (rbp 1.20).
 *
 * When a track is loaded onto Deck 1 or Deck 2, a background loader job reads
 * the entire audio file into an anonymous mmap RAM buffer (up to 150 MB per
 * deck, provided /proc/meminfo MemAvailable keeps at least 256 MB headroom).
 *
 * rbp's GOT pointers for open/open64/read/lseek/lseek64/close/__fxstat/
 * __xstat/__xstat64 are patched to serve reads/seeks/stats from RAM once
 * cached (or seamlessly fall back to RAM if an already-open fd fails on
 * unplug), and PlayEngine::unload / PlayEngine::stopReader are hooked to keep
 * the cached deck, waveform, and playback alive when USB or LINK disconnects.
 */
#include "../core/api/rx3_platform.h"
#include "../core/api/rx3_module_api.h"

#define SEEK_CUR 1
#define RC_MAX_FILE_BYTES (150u * 1024u * 1024u)
#define RC_MIN_FREE_BYTES (256ULL * 1024ULL * 1024ULL)
#define RC_CHUNK_BYTES    (256u * 1024u)
#define RC_PATH_MAX       512u
#define RC_MAX_FDS        64u

/* rbp 1.20 GOT slots (R_ARM_JUMP_SLOT, non-PIE ELF) */
#define GOT_XSTAT64  ((unsigned long)0x005133ecu)
#define GOT_CLOSE    ((unsigned long)0x00513574u)
#define GOT_READ     ((unsigned long)0x00513594u)
#define GOT_OPEN64   ((unsigned long)0x0051362cu)
#define GOT_OPEN     ((unsigned long)0x00513670u)
#define GOT_LSEEK    ((unsigned long)0x0051379cu)
#define GOT_FXSTAT   ((unsigned long)0x00513818u)
#define GOT_LSEEK64  ((unsigned long)0x005138b8u)
#define GOT_XSTAT    ((unsigned long)0x005138d4u)

/* rbp 1.20 PlayEngine::unload & PlayEngine::stopReader */
#define ADDR_PLAYENGINE_UNLOAD      ((unsigned long)0x0005d2bcu)
#define ADDR_PLAYENGINE_STOPREADER  ((unsigned long)0x0005d338u)
static const uint8_t unload_guard[8]     = {0x02, 0x10, 0x51, 0xe3, 0x08, 0x40, 0x2d, 0xe9};
static const uint8_t stopreader_guard[8] = {0x0c, 0xc0, 0x90, 0xe5, 0x10, 0x00, 0x90, 0xe5};

typedef int     (*open_fn)(const char *, int, ...);
typedef ssize_t (*read_fn)(int, void *, size_t);
typedef off_t   (*lseek_fn)(int, off_t, int);
typedef long long (*lseek64_fn)(int, long long, int);
typedef int     (*close_fn)(int);
typedef int     (*xstat_fn)(int, const char *, void *);
typedef int     (*fxstat_fn)(int, int, void *);
typedef int     (*pe_unload_fn)(void *, unsigned int, int, unsigned char);
typedef int     (*pe_stop_fn)(void *, unsigned int, int, unsigned char);

enum {
    CACHE_EMPTY = 0,
    CACHE_LOADING = 1,
    CACHE_READY = 2,
    CACHE_SKIPPED = 3
};

struct deck_ram_cache {
    char path[RC_PATH_MAX];
    uint8_t *data;
    size_t size;
    uint32_t gen;
    volatile unsigned int state;
};

struct tracked_fd {
    int fd;
    int deck;
    uint32_t gen;
    uint64_t pos;
    int virtual_only;
};

static const struct rx3_services *svc;
static struct deck_ram_cache deck_cache[2];
static struct tracked_fd fd_table[RC_MAX_FDS];
static volatile unsigned int cache_lock;

static open_fn    orig_open, orig_open64;
static read_fn    orig_read;
static lseek_fn   orig_lseek;
static lseek64_fn orig_lseek64;
static close_fn   orig_close;
static xstat_fn   orig_xstat, orig_xstat64;
static fxstat_fn  orig_fxstat;
static int        got_patched;

static struct rx3_hook unload_hook, stopreader_hook;
static pe_unload_fn orig_pe_unload;
static pe_stop_fn   orig_pe_stop;

static void lock_acquire(void)
{
    while (__atomic_exchange_n(&cache_lock, 1u, __ATOMIC_SEQ_CST))
        usleep(50u);
}

static void lock_release(void)
{
    __atomic_store_n(&cache_lock, 0u, __ATOMIC_SEQ_CST);
}

static size_t str_len(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static int str_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void str_copy(char *dst, const char *src, size_t cap)
{
    size_t i = 0;
    if (!cap) return;
    if (src) {
        while (i + 1u < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static uint64_t read_mem_available_bytes(void)
{
    if (!orig_open || !orig_read || !orig_close) return 0;
    int fd = orig_open("/proc/meminfo", O_RDONLY, 0);
    if (fd < 0) return 0;
    char buf[1024];
    ssize_t n = orig_read(fd, buf, sizeof(buf) - 1u);
    orig_close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    const char *key = "MemAvailable:";
    for (ssize_t i = 0; i + 13 < n; i++) {
        int match = 1;
        for (int k = 0; k < 13; k++) {
            if (buf[i + k] != key[k]) { match = 0; break; }
        }
        if (match) {
            ssize_t p = i + 13;
            while (p < n && (buf[p] == ' ' || buf[p] == '\t')) p++;
            uint64_t kb = 0;
            while (p < n && buf[p] >= '0' && buf[p] <= '9') {
                kb = kb * 10ULL + (uint64_t)(buf[p] - '0');
                p++;
            }
            return kb * 1024ULL;
        }
    }
    return 0;
}

static int find_cached_deck_by_path(const char *path, int require_ready)
{
    if (!path || !path[0]) return -1;
    for (int d = 0; d < 2; d++) {
        unsigned int st = __atomic_load_n(&deck_cache[d].state, __ATOMIC_ACQUIRE);
        if (require_ready && st != CACHE_READY) continue;
        if (!require_ready && st != CACHE_LOADING && st != CACHE_READY) continue;
        if (str_eq(path, deck_cache[d].path))
            return d;
    }
    return -1;
}

static int fd_register(int fd, int deck, uint32_t gen, int virtual_only)
{
    if (fd < 0) return -1;
    lock_acquire();
    for (unsigned int i = 0; i < RC_MAX_FDS; i++) {
        if (fd_table[i].fd == fd || fd_table[i].fd <= 0) {
            fd_table[i].fd = fd;
            fd_table[i].deck = deck;
            fd_table[i].gen = gen;
            fd_table[i].pos = 0;
            fd_table[i].virtual_only = virtual_only;
            lock_release();
            return 0;
        }
    }
    lock_release();
    return -1;
}

static int fd_lookup_idx(int fd)
{
    if (fd <= 0) return -1;
    for (unsigned int i = 0; i < RC_MAX_FDS; i++) {
        if (fd_table[i].fd == fd)
            return (int)i;
    }
    return -1;
}

static void fd_unregister(int fd)
{
    if (fd <= 0) return;
    lock_acquire();
    for (unsigned int i = 0; i < RC_MAX_FDS; i++) {
        if (fd_table[i].fd == fd) {
            fd_table[i].fd = 0;
            fd_table[i].deck = -1;
            fd_table[i].pos = 0;
            fd_table[i].virtual_only = 0;
        }
    }
    lock_release();
}

static int hook_open_common(open_fn orig, const char *path, int flags, int mode)
{
    int d = -1;
    uint32_t gen = 0;
    lock_acquire();
    d = find_cached_deck_by_path(path, 1);
    if (d >= 0) gen = deck_cache[d].gen;
    lock_release();

    if (d >= 0 && (flags & 3) == O_RDONLY) {
        int vfd = orig("/dev/null", O_RDONLY, 0);
        if (vfd >= 0) {
            fd_register(vfd, d, gen, 1);
            return vfd;
        }
    }

    int fd = orig(path, flags, mode);
    if (fd >= 0 && (flags & 3) == O_RDONLY) {
        lock_acquire();
        int ld = find_cached_deck_by_path(path, 0);
        uint32_t lgen = (ld >= 0) ? deck_cache[ld].gen : 0;
        lock_release();
        if (ld >= 0)
            fd_register(fd, ld, lgen, 0);
    }
    return fd;
}

static int hook_open(const char *path, int flags, int mode)
{
    return hook_open_common(orig_open, path, flags, mode);
}

static int hook_open64(const char *path, int flags, int mode)
{
    return hook_open_common(orig_open64, path, flags, mode);
}

static ssize_t hook_read(int fd, void *buf, size_t count)
{
    lock_acquire();
    int idx = fd_lookup_idx(fd);
    if (idx >= 0) {
        int d = fd_table[idx].deck;
        uint32_t gen = fd_table[idx].gen;
        uint64_t pos = fd_table[idx].pos;
        int virt = fd_table[idx].virtual_only;
        if (d >= 0 && d < 2 && deck_cache[d].gen == gen &&
            __atomic_load_n(&deck_cache[d].state, __ATOMIC_ACQUIRE) == CACHE_READY &&
            deck_cache[d].data) {
            size_t avail = (pos < deck_cache[d].size) ? (deck_cache[d].size - (size_t)pos) : 0u;
            size_t n = (count < avail) ? count : avail;
            if (n > 0)
                memcpy(buf, deck_cache[d].data + pos, n);
            fd_table[idx].pos = pos + n;
            lock_release();
            return (ssize_t)n;
        }
        if (virt) {
            lock_release();
            return 0;
        }
    }
    lock_release();

    ssize_t got = orig_read(fd, buf, count);
    if (got > 0) {
        lock_acquire();
        int idx2 = fd_lookup_idx(fd);
        if (idx2 >= 0) fd_table[idx2].pos += (uint64_t)got;
        lock_release();
        return got;
    }

    /* Fallback to RAM if orig_read failed right as background cache finished */
    lock_acquire();
    int idx3 = fd_lookup_idx(fd);
    if (idx3 >= 0) {
        int d = fd_table[idx3].deck;
        uint32_t gen = fd_table[idx3].gen;
        uint64_t pos = fd_table[idx3].pos;
        if (d >= 0 && d < 2 && deck_cache[d].gen == gen &&
            __atomic_load_n(&deck_cache[d].state, __ATOMIC_ACQUIRE) == CACHE_READY &&
            deck_cache[d].data) {
            size_t avail = (pos < deck_cache[d].size) ? (deck_cache[d].size - (size_t)pos) : 0u;
            size_t n = (count < avail) ? count : avail;
            if (n > 0)
                memcpy(buf, deck_cache[d].data + pos, n);
            fd_table[idx3].pos = pos + n;
            lock_release();
            return (ssize_t)n;
        }
    }
    lock_release();
    return got;
}

static long long hook_lseek64(int fd, long long offset, int whence)
{
    lock_acquire();
    int idx = fd_lookup_idx(fd);
    if (idx >= 0) {
        int d = fd_table[idx].deck;
        uint32_t gen = fd_table[idx].gen;
        int virt = fd_table[idx].virtual_only;
        if (d >= 0 && d < 2 && deck_cache[d].gen == gen &&
            __atomic_load_n(&deck_cache[d].state, __ATOMIC_ACQUIRE) == CACHE_READY) {
            long long base = 0;
            if (whence == SEEK_SET) base = 0;
            else if (whence == SEEK_CUR) base = (long long)fd_table[idx].pos;
            else if (whence == SEEK_END) base = (long long)deck_cache[d].size;
            long long np = base + offset;
            if (np < 0) np = 0;
            fd_table[idx].pos = (uint64_t)np;
            lock_release();
            return np;
        }
        if (virt) {
            lock_release();
            return -1;
        }
    }
    lock_release();

    long long res = orig_lseek64(fd, offset, whence);
    if (res >= 0) {
        lock_acquire();
        int idx2 = fd_lookup_idx(fd);
        if (idx2 >= 0) fd_table[idx2].pos = (uint64_t)res;
        lock_release();
    }
    return res;
}

static off_t hook_lseek(int fd, off_t offset, int whence)
{
    return (off_t)hook_lseek64(fd, (long long)offset, whence);
}

static int hook_close(int fd)
{
    fd_unregister(fd);
    return orig_close(fd);
}

static int hook_fxstat(int ver, int fd, void *st)
{
    int r = orig_fxstat(ver, fd, st);
    lock_acquire();
    int idx = fd_lookup_idx(fd);
    if (idx >= 0) {
        int d = fd_table[idx].deck;
        uint32_t gen = fd_table[idx].gen;
        if (d >= 0 && d < 2 && deck_cache[d].gen == gen &&
            __atomic_load_n(&deck_cache[d].state, __ATOMIC_ACQUIRE) == CACHE_READY) {
            /* ARM EABI glibc struct stat: st_size at offset 44 (4 bytes) or 48 */
            if (r == 0 && st) {
                *(uint32_t *)((uint8_t *)st + 44u) = (uint32_t)deck_cache[d].size;
            }
        }
    }
    lock_release();
    return r;
}

static int hook_xstat(int ver, const char *path, void *st)
{
    return orig_xstat(ver, path, st);
}

static int hook_xstat64(int ver, const char *path, void *st)
{
    return orig_xstat64(ver, path, st);
}

static int patch_got_slot(unsigned long got_addr, void *new_fn, void **save_orig)
{
    unsigned long page = got_addr & ~4095UL;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0)
        return -1;
    volatile uint32_t *slot = (volatile uint32_t *)got_addr;
    if (save_orig) *save_orig = (void *)(unsigned long)(*slot);
    *slot = (uint32_t)(unsigned long)new_fn;
    return 0;
}

static void restore_got_slot(unsigned long got_addr, void *orig_fn)
{
    if (!orig_fn) return;
    unsigned long page = got_addr & ~4095UL;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) == 0) {
        volatile uint32_t *slot = (volatile uint32_t *)got_addr;
        *slot = (uint32_t)(unsigned long)orig_fn;
    }
}

/* Background loader job */
struct cache_job_ctx {
    unsigned int deck;
    uint32_t gen;
    char path[RC_PATH_MAX];
};

static void run_cache_job(void *arg)
{
    struct cache_job_ctx *ctx = (struct cache_job_ctx *)arg;
    unsigned int d = ctx->deck;
    uint32_t gen = ctx->gen;

    int fd = orig_open(ctx->path, O_RDONLY, 0);
    if (fd < 0) {
        if (svc) svc->log_line("track-ramcache: open failed, skipping");
        lock_acquire();
        if (deck_cache[d].gen == gen) deck_cache[d].state = CACHE_SKIPPED;
        lock_release();
        goto out;
    }

    off_t fsz = orig_lseek(fd, 0, SEEK_END);
    orig_lseek(fd, 0, SEEK_SET);
    if (fsz <= 0 || (uint64_t)fsz > (uint64_t)RC_MAX_FILE_BYTES) {
        orig_close(fd);
        if (svc) svc->log_number("track-ramcache: size out of range, skipping bytes = ",
                                 fsz > 0 ? (unsigned long)fsz : 0ul);
        lock_acquire();
        if (deck_cache[d].gen == gen) deck_cache[d].state = CACHE_SKIPPED;
        lock_release();
        goto out;
    }

    uint64_t avail = read_mem_available_bytes();
    if (avail && avail < (uint64_t)fsz + RC_MIN_FREE_BYTES) {
        orig_close(fd);
        if (svc) svc->log_line("track-ramcache: low MemAvailable, skipping");
        lock_acquire();
        if (deck_cache[d].gen == gen) deck_cache[d].state = CACHE_SKIPPED;
        lock_release();
        goto out;
    }

    uint8_t *buf = mmap(0, (size_t)fsz, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) {
        orig_close(fd);
        lock_acquire();
        if (deck_cache[d].gen == gen) deck_cache[d].state = CACHE_SKIPPED;
        lock_release();
        goto out;
    }

    size_t total = 0;
    while (total < (size_t)fsz) {
        if (__atomic_load_n(&deck_cache[d].gen, __ATOMIC_ACQUIRE) != gen) {
            /* Newer track loaded on this deck: abort cleanly */
            munmap(buf, (size_t)fsz);
            orig_close(fd);
            goto out;
        }
        size_t want = (size_t)fsz - total;
        if (want > RC_CHUNK_BYTES) want = RC_CHUNK_BYTES;
        ssize_t got = orig_read(fd, buf + total, want);
        if (got <= 0) break;
        total += (size_t)got;
        usleep(500u); /* yield briefly to keep audio thread priority smooth */
    }
    orig_close(fd);

    if (total != (size_t)fsz) {
        munmap(buf, (size_t)fsz);
        lock_acquire();
        if (deck_cache[d].gen == gen) deck_cache[d].state = CACHE_SKIPPED;
        lock_release();
        goto out;
    }

    lock_acquire();
    if (deck_cache[d].gen == gen) {
        deck_cache[d].data = buf;
        deck_cache[d].size = total;
        __atomic_store_n(&deck_cache[d].state, CACHE_READY, __ATOMIC_RELEASE);
        if (svc) svc->log_number("track-ramcache: cached deck track bytes = ", (unsigned long)total);
    } else {
        munmap(buf, (size_t)fsz);
    }
    lock_release();

out:
    munmap(ctx, sizeof(*ctx));
}

static void discard_cache_job(void *arg)
{
    if (arg) munmap(arg, sizeof(struct cache_job_ctx));
}

static int hooked_pe_unload(void *engine, unsigned int ch, int devkind, unsigned char unit)
{
    if (ch < 2u && __atomic_load_n(&deck_cache[ch].state, __ATOMIC_ACQUIRE) == CACHE_READY) {
        if (svc) svc->log_number("track-ramcache: blocked PlayEngine::unload on cached deck ", ch + 1u);
        return 1;
    }
    return orig_pe_unload(engine, ch, devkind, unit);
}

static int hooked_pe_stopreader(void *engine, unsigned int ch, int devkind, unsigned char unit)
{
    if (ch < 2u && __atomic_load_n(&deck_cache[ch].state, __ATOMIC_ACQUIRE) == CACHE_READY) {
        if (svc) svc->log_number("track-ramcache: blocked PlayEngine::stopReader on cached deck ", ch + 1u);
        return 1;
    }
    return orig_pe_stop(engine, ch, devkind, unit);
}

static int configured(void)
{
    const char *v = getenv("RX3_TRACK_RAMCACHE");
    return v && v[0] == '1' && !v[1];
}

static void track_will_load(unsigned int deck, void *reader, const void *track_info)
{
    (void)reader;
    if (deck >= 2u || !track_info || !got_patched || !svc) return;
    const char *path = (const char *)track_info;
    if (!path[0]) return;

    lock_acquire();
    uint32_t new_gen = ++deck_cache[deck].gen;
    if (deck_cache[deck].data) {
        munmap(deck_cache[deck].data, deck_cache[deck].size);
        deck_cache[deck].data = 0;
        deck_cache[deck].size = 0;
    }
    str_copy(deck_cache[deck].path, path, sizeof(deck_cache[deck].path));
    __atomic_store_n(&deck_cache[deck].state, CACHE_LOADING, __ATOMIC_RELEASE);
    lock_release();

    struct cache_job_ctx *ctx = mmap(0, sizeof(*ctx), PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ctx == MAP_FAILED) return;
    ctx->deck = deck;
    ctx->gen = new_gen;
    str_copy(ctx->path, path, sizeof(ctx->path));

    struct rx3_load_job job = { run_cache_job, discard_cache_job, ctx };
    if (!svc->submit_load(&deck_cache[0], &job)) {
        munmap(ctx, sizeof(*ctx));
        lock_acquire();
        if (deck_cache[deck].gen == new_gen)
            deck_cache[deck].state = CACHE_SKIPPED;
        lock_release();
    }
}

static int start(const struct rx3_services *services)
{
    svc = services;
    if (!svc || !svc->claim_loader(&deck_cache[0])) {
        if (svc) svc->log_line("track-ramcache: loader unavailable");
        return 0;
    }

    patch_got_slot(GOT_OPEN,    (void *)hook_open,    (void **)&orig_open);
    patch_got_slot(GOT_OPEN64,  (void *)hook_open64,  (void **)&orig_open64);
    patch_got_slot(GOT_READ,    (void *)hook_read,    (void **)&orig_read);
    patch_got_slot(GOT_LSEEK,   (void *)hook_lseek,   (void **)&orig_lseek);
    patch_got_slot(GOT_LSEEK64, (void *)hook_lseek64, (void **)&orig_lseek64);
    patch_got_slot(GOT_CLOSE,   (void *)hook_close,   (void **)&orig_close);
    patch_got_slot(GOT_FXSTAT,  (void *)hook_fxstat,  (void **)&orig_fxstat);
    patch_got_slot(GOT_XSTAT,   (void *)hook_xstat,   (void **)&orig_xstat);
    patch_got_slot(GOT_XSTAT64, (void *)hook_xstat64, (void **)&orig_xstat64);
    got_patched = 1;

    orig_pe_unload = (pe_unload_fn)svc->hook(&unload_hook, ADDR_PLAYENGINE_UNLOAD,
                                             unload_guard, (void *)hooked_pe_unload);
    orig_pe_stop   = (pe_stop_fn)svc->hook(&stopreader_hook, ADDR_PLAYENGINE_STOPREADER,
                                           stopreader_guard, (void *)hooked_pe_stopreader);

    svc->log_line("track-ramcache: active (GOT I/O + PlayEngine::unload/stopReader patched)");
    return 1;
}

static void stop(void)
{
    if (svc) {
        if (orig_pe_unload) { svc->unhook(&unload_hook); orig_pe_unload = 0; }
        if (orig_pe_stop)   { svc->unhook(&stopreader_hook); orig_pe_stop = 0; }
        svc->release_loader(&deck_cache[0]);
    }
    if (got_patched) {
        restore_got_slot(GOT_OPEN,    (void *)orig_open);
        restore_got_slot(GOT_OPEN64,  (void *)orig_open64);
        restore_got_slot(GOT_READ,    (void *)orig_read);
        restore_got_slot(GOT_LSEEK,   (void *)orig_lseek);
        restore_got_slot(GOT_LSEEK64, (void *)orig_lseek64);
        restore_got_slot(GOT_CLOSE,   (void *)orig_close);
        restore_got_slot(GOT_FXSTAT,  (void *)orig_fxstat);
        restore_got_slot(GOT_XSTAT,   (void *)orig_xstat);
        restore_got_slot(GOT_XSTAT64, (void *)orig_xstat64);
        got_patched = 0;
    }
    for (int d = 0; d < 2; d++) {
        if (deck_cache[d].data) {
            munmap(deck_cache[d].data, deck_cache[d].size);
            deck_cache[d].data = 0;
            deck_cache[d].size = 0;
        }
        deck_cache[d].state = CACHE_EMPTY;
    }
}

const struct rx3_module rx3_track_ramcache_module = {
    .name = "track-ramcache",
    .configured = configured,
    .start = start,
    .stop = stop,
    .track_will_load = track_will_load
};
