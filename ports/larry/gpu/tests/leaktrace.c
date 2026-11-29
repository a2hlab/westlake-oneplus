/* LD_PRELOAD heap tracer: which call sites keep memory between two points of a
 * program? Built as libleaktrace.so (see build-tests.sh).
 *
 *   LD_PRELOAD=/data/local/tmp/gpu/libleaktrace.so ./dmabuf_window --leak 3000
 *
 * The program under test brackets a loop with leaktrace_mark() and
 * leaktrace_report() (looked up with dlsym, so it also runs without the
 * tracer). The report lists the call stacks whose live bytes grew in between,
 * as module+offset frames; symbolize.sh turns those into function names with
 * the unstripped libraries on the build server.
 *
 * Call stacks come from the AArch64 frame records (x29 chain), which clang
 * keeps for non-leaf functions by default.
 *
 * The dynamic linker of OpenHarmony's musl calls malloc before a preloaded
 * library is usable (no thread-local storage yet), so: no TLS here, requests
 * that arrive before this library's constructor ran are served from a static
 * arena, and nothing is traced before the first leaktrace_mark().
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#define DEPTH 14
#define NPTR (1u << 21)          /* live allocations */
#define NSITE (1u << 14)         /* distinct call stacks */

struct site {
    uint64_t hash;
    void *frame[DEPTH];
    int nframe;
    long live_bytes, live_count, mark_bytes, mark_count;
};
struct ptr {
    void *p;                     /* NULL = empty, (void *)1 = deleted */
    uint32_t size, site;
};

static struct ptr *ptrs;
static struct site *sites;
static atomic_flag lock = ATOMIC_FLAG_INIT;
static int ready, tracing;

static void *(*real_malloc)(size_t);
static void *(*real_realloc)(void *, size_t);
static void (*real_free)(void *);
static int (*real_posix_memalign)(void **, size_t, size_t);
static void *(*real_aligned_alloc)(size_t, size_t);
static size_t (*real_usable_size)(void *);

/* ---- early requests: a bump arena whose blocks are never returned */
static char arena[4 << 20] __attribute__((aligned(16)));
static _Atomic size_t arena_used;

static void *arena_alloc(size_t n, size_t align)
{
    if (align < 16) align = 16;
    for (;;) {
        size_t old = atomic_load(&arena_used);
        size_t start = (old + 16 + align - 1) & ~(align - 1);       /* 16 bytes in front hold the size */
        size_t end = start + ((n + 15) & ~(size_t)15);
        if (end > sizeof arena)
            return NULL;
        if (atomic_compare_exchange_weak(&arena_used, &old, end)) {
            *(size_t *)(arena + start - 16) = n;
            return arena + start;
        }
    }
}

static int in_arena(void *p)
{
    return (char *)p >= arena && (char *)p < arena + sizeof arena;
}

__attribute__((constructor)) static void leaktrace_init(void)
{
    ptrs = mmap(NULL, sizeof(struct ptr) * NPTR, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    sites = mmap(NULL, sizeof(struct site) * NSITE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    real_malloc = dlsym(RTLD_NEXT, "malloc");
    real_realloc = dlsym(RTLD_NEXT, "realloc");
    real_free = dlsym(RTLD_NEXT, "free");
    real_posix_memalign = dlsym(RTLD_NEXT, "posix_memalign");
    real_aligned_alloc = dlsym(RTLD_NEXT, "aligned_alloc");
    real_usable_size = dlsym(RTLD_NEXT, "malloc_usable_size");
    if (ptrs != MAP_FAILED && sites != MAP_FAILED && real_malloc && real_realloc && real_free && real_posix_memalign &&
        real_aligned_alloc)
        ready = 1;
}

static void take(void) { while (atomic_flag_test_and_set_explicit(&lock, memory_order_acquire)) ; }
static void give(void) { atomic_flag_clear_explicit(&lock, memory_order_release); }

/* ---- call stacks. Called with the lock held. */
static struct { uintptr_t thread, hi; } stacks[64];

static uintptr_t stack_top(void **fp)
{
    uintptr_t me;
    __asm__("mrs %0, tpidr_el0" : "=r"(me));
    int i = 0;
    for (; i < 64 && stacks[i].thread; i++)
        if (stacks[i].thread == me)
            return stacks[i].hi;
    uintptr_t hi = (uintptr_t)fp + 256;                     /* fallback: stay close */
    pthread_attr_t a;
    void *base = NULL;
    size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &a) == 0) {
        if (pthread_attr_getstack(&a, &base, &size) == 0 && base)
            hi = (uintptr_t)base + size;
        pthread_attr_destroy(&a);
    }
    if (i < 64) { stacks[i].thread = me; stacks[i].hi = hi; }
    return hi;
}

static int stack(void **fp, void **out)
{
    int n = 0;
    const uintptr_t hi = stack_top(fp);
    while (n < DEPTH && (uintptr_t)fp + 16 <= hi && !((uintptr_t)fp & 15)) {
        void **next = fp[0];
        void *lr = fp[1];
        if (!lr)
            break;
        out[n++] = lr;
        if ((uintptr_t)next <= (uintptr_t)fp)
            break;
        fp = next;
    }
    return n;
}

static uint32_t site_for(void **frame, int n)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; i++)
        h = (h ^ (uintptr_t)frame[i]) * 1099511628211ull;
    if (!h) h = 1;
    for (uint32_t i = (uint32_t)h & (NSITE - 1), probes = 0; probes < NSITE; i = (i + 1) & (NSITE - 1), probes++) {
        if (sites[i].hash == h)
            return i;
        if (!sites[i].hash) {
            sites[i].hash = h;
            sites[i].nframe = n;
            memcpy(sites[i].frame, frame, sizeof(void *) * n);
            return i;
        }
    }
    return 0;
}

static uint32_t slot_of(void *p)
{
    return (uint32_t)(((uintptr_t)p >> 4) * 2654435761u) & (NPTR - 1);
}

/* Forget p. Called with the lock held. */
static void forget(void *p)
{
    uint32_t i = slot_of(p);
    for (uint32_t probes = 0; probes < NPTR && ptrs[i].p; i = (i + 1) & (NPTR - 1), probes++) {
        if (ptrs[i].p == p) {
            sites[ptrs[i].site].live_bytes -= ptrs[i].size;
            sites[ptrs[i].site].live_count--;
            ptrs[i].p = (void *)1;
            return;
        }
    }
}

/* libc's own realloc/posix_memalign may come back in here through malloc for
 * the same block, so recording a block replaces what was known about it. */
static void track(void *p, size_t size, void **fp)
{
    void *frame[DEPTH];
    if (!p || !tracing)
        return;
    take();
    forget(p);
    int n = stack(fp, frame);
    uint32_t s = site_for(frame, n);
    sites[s].live_bytes += (long)size;
    sites[s].live_count++;
    uint32_t i = slot_of(p);
    for (uint32_t probes = 0; probes < NPTR; i = (i + 1) & (NPTR - 1), probes++) {
        if (!ptrs[i].p || ptrs[i].p == (void *)1) {
            ptrs[i].p = p; ptrs[i].size = (uint32_t)size; ptrs[i].site = s;
            break;
        }
    }
    give();
}

static void untrack(void *p)
{
    if (!p || !tracing)
        return;
    take();
    forget(p);
    give();
}

void *malloc(size_t n)
{
    if (!ready)
        return arena_alloc(n, 16);
    void *p = real_malloc(n);
    track(p, n, __builtin_frame_address(0));
    return p;
}

void *calloc(size_t a, size_t b)
{
    if (b && a > (size_t)-1 / b) { errno = ENOMEM; return NULL; }
    void *p = ready ? real_malloc(a * b) : arena_alloc(a * b, 16);
    if (p)
        memset(p, 0, a * b);
    if (ready)
        track(p, a * b, __builtin_frame_address(0));
    return p;
}

void *realloc(void *old, size_t n)
{
    if (in_arena(old) || !ready) {
        void *p = ready ? real_malloc(n) : arena_alloc(n, 16);
        if (p && old) {
            size_t had = *(size_t *)((char *)old - 16);
            memcpy(p, old, had < n ? had : n);
        }
        if (ready)
            track(p, n, __builtin_frame_address(0));
        return p;
    }
    untrack(old);
    void *p = real_realloc(old, n);
    track(p, n, __builtin_frame_address(0));
    return p;
}

void free(void *p)
{
    if (!p || in_arena(p) || !ready)
        return;
    untrack(p);
    real_free(p);
}

int posix_memalign(void **out, size_t align, size_t n)
{
    if (!ready) {
        *out = arena_alloc(n, align);
        return *out ? 0 : ENOMEM;
    }
    int r = real_posix_memalign(out, align, n);
    if (!r)
        track(*out, n, __builtin_frame_address(0));
    return r;
}

/* musl's posix_memalign calls aligned_alloc, so each must reach its own original */
void *aligned_alloc(size_t align, size_t n)
{
    if (!ready)
        return arena_alloc(n, align);
    void *p = real_aligned_alloc(align, n);
    track(p, n, __builtin_frame_address(0));
    return p;
}

void *memalign(size_t align, size_t n)
{
    return aligned_alloc(align, n);
}

size_t malloc_usable_size(void *p)
{
    if (!p)
        return 0;
    if (in_arena(p))
        return *(size_t *)((char *)p - 16);
    return real_usable_size ? real_usable_size(p) : 0;
}

/* Start tracing (first call) and remember what every call stack holds now. */
void leaktrace_mark(void)
{
    if (!ready)
        return;
    take();
    tracing = 1;
    for (uint32_t i = 0; i < NSITE; i++) {
        sites[i].mark_bytes = sites[i].live_bytes;
        sites[i].mark_count = sites[i].live_count;
    }
    give();
}

/* The `top` call stacks by growth in live blocks since leaktrace_mark(). (Blocks,
 * not bytes: a leak of zero-sized blocks is still a leak.) */
void leaktrace_report(const char *label, int top)
{
    if (!ready)
        return;
    long total = 0, total_count = 0;
    for (uint32_t i = 0; i < NSITE; i++) {
        total += sites[i].live_bytes - sites[i].mark_bytes;
        total_count += sites[i].live_count - sites[i].mark_count;
    }
    printf("leaktrace %s: live heap changed by %+ld bytes in %+ld blocks since the mark; call stacks that hold more blocks:\n",
           label, total, total_count);
    for (int k = 0; k < top; k++) {
        long best = 0;
        int bi = -1;
        for (uint32_t i = 0; i < NSITE; i++) {
            long g = sites[i].live_count - sites[i].mark_count;
            if (sites[i].hash && g > best) { best = g; bi = (int)i; }
        }
        if (bi < 0)
            break;
        struct site *s = &sites[bi];
        printf("  %+ld blocks, %+ld bytes:", best, s->live_bytes - s->mark_bytes);
        for (int f = 0; f < s->nframe; f++) {
            Dl_info di;
            if (dladdr(s->frame[f], &di) && di.dli_fname) {
                const char *base = strrchr(di.dli_fname, '/');
                printf(" %s+0x%lx", base ? base + 1 : di.dli_fname,
                       (unsigned long)((uintptr_t)s->frame[f] - (uintptr_t)di.dli_fbase));
            } else {
                printf(" %p", s->frame[f]);
            }
        }
        printf("\n");
        s->mark_count = s->live_count;          /* reported: skip it in the next round */
        s->mark_bytes = s->live_bytes;
    }
}
