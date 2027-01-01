/*
 * PS4 heap arena.
 *
 * The OpenOrbis musl allocator obtains anonymous mmap() allocations from the
 * application's small flexible-memory pool. Piglet needs that same pool for
 * textures and render targets. Route anonymous read/write mappings through a
 * dedicated system-flexible-memory arena instead, falling back to a reserved
 * direct-memory arena only when the system pool is unavailable.
 *
 * Based on the PS4 heap approach documented by the Ship of Harkinian PS4 port.
 */
#ifdef __PS4__

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>

#include <orbis/libkernel.h>

#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif

#define PS4_PAGE_SIZE          0x4000ULL
#define PS4_ARENA_ALIGN        0x200000ULL
#define PS4_SYSTEM_ARENA_SIZE  (1024ULL * 1024 * 1024)
#define PS4_ARENA_MAX_SIZE     (1024ULL * 1024 * 1024)
#define PS4_ARENA_MIN_SIZE     (256ULL * 1024 * 1024)
#define PS4_MAP_FIXED          0x10
#define PS4_LARGE_PAGES        64

/* Missing from some OpenOrbis header versions. */
int32_t Ps4Heap_MapNamedSystemFlexibleMemory(void **address, size_t length,
                                             int32_t protection, int32_t flags,
                                             const char *name)
    __asm__("sceKernelMapNamedSystemFlexibleMemory");

static uint8_t *s_arena_base;
static size_t s_arena_pages;
static uint8_t *s_page_map;
static size_t s_search_hint;
static size_t s_pages_in_use;
static size_t s_pages_peak;
static int s_init_done;
static int s_arena_kind; /* 0 = unavailable, 1 = system flexible, 2 = direct */
static volatile int s_lock;

static void heap_lock(void) {
    while (__sync_lock_test_and_set(&s_lock, 1)) {
        while (s_lock) __builtin_ia32_pause();
    }
}

static void heap_unlock(void) {
    __sync_lock_release(&s_lock);
}

static void heap_init_locked(void) {
    if (s_init_done) return;
    s_init_done = 1;

    const size_t direct_size = (size_t)sceKernelGetDirectMemorySize();
    size_t size = PS4_SYSTEM_ARENA_SIZE;
    void *address = NULL;

    if (sceKernelReserveVirtualRange(&address, size, 0, PS4_PAGE_SIZE) == 0 &&
        address != NULL) {
        if (Ps4Heap_MapNamedSystemFlexibleMemory(&address, size,
                ORBIS_KERNEL_PROT_CPU_RW, PS4_MAP_FIXED, "GlitchCollection heap") == 0) {
            s_arena_base = (uint8_t *)address;
            s_arena_kind = 1;
        } else {
            sceKernelMunmap(address, size);
        }
    }

    /* Keep the fallback away from the low physical range preferred by Piglet. */
    if (!s_arena_base) size = PS4_ARENA_MAX_SIZE;
    while (!s_arena_base && size >= PS4_ARENA_MIN_SIZE) {
        off_t physical = 0;
        int32_t result = -1;

        if (direct_size > size) {
            result = sceKernelAllocateDirectMemory((off_t)(direct_size - size),
                (off_t)direct_size, size, PS4_ARENA_ALIGN,
                ORBIS_KERNEL_WB_ONION, &physical);
        }
        if (result != 0) {
            result = sceKernelAllocateDirectMemory(0, (off_t)direct_size,
                size, PS4_ARENA_ALIGN, ORBIS_KERNEL_WB_ONION, &physical);
        }

        if (result == 0) {
            address = NULL;
            if (sceKernelMapDirectMemory(&address, size, ORBIS_KERNEL_PROT_CPU_RW,
                    0, physical, PS4_ARENA_ALIGN) == 0) {
                s_arena_base = (uint8_t *)address;
                s_arena_kind = 2;
                break;
            }
            sceKernelReleaseDirectMemory(physical, size);
        }
        size /= 2;
    }

    if (!s_arena_base) return;

    s_arena_pages = size / PS4_PAGE_SIZE;
    const size_t map_pages = (s_arena_pages + PS4_PAGE_SIZE - 1) / PS4_PAGE_SIZE;
    s_page_map = s_arena_base;
    memset(s_page_map, 0, map_pages * PS4_PAGE_SIZE);
    memset(s_page_map, 1, map_pages);
    s_search_hint = map_pages;
    s_pages_in_use = map_pages;
    s_pages_peak = map_pages;
}

int ps4_heap_init(void) {
    heap_lock();
    heap_init_locked();
    const int ok = s_arena_base != NULL;
    heap_unlock();
    return ok;
}

void ps4_heap_get_stats(size_t *arena_size, size_t *in_use, size_t *peak, int *kind) {
    heap_lock();
    if (arena_size) *arena_size = s_arena_pages * PS4_PAGE_SIZE;
    if (in_use) *in_use = s_pages_in_use * PS4_PAGE_SIZE;
    if (peak) *peak = s_pages_peak * PS4_PAGE_SIZE;
    if (kind) *kind = s_arena_kind;
    heap_unlock();
}

static void *heap_alloc(size_t length) {
    const size_t pages = (length + PS4_PAGE_SIZE - 1) / PS4_PAGE_SIZE;
    void *result = NULL;

    heap_lock();
    heap_init_locked();

    if (s_arena_base && pages && pages <= s_arena_pages) {
        size_t first = (size_t)-1;

        if (pages >= PS4_LARGE_PAGES) {
            size_t run = 0;
            for (size_t i = s_arena_pages; i-- > 0;) {
                if (s_page_map[i]) run = 0;
                else if (++run == pages) {
                    first = i;
                    break;
                }
            }
        } else {
            for (int pass = 0; pass < 2 && first == (size_t)-1; ++pass) {
                const size_t start = pass == 0 ? s_search_hint : 0;
                const size_t end = pass == 0 ? s_arena_pages : s_search_hint + pages;
                size_t run = 0;

                for (size_t i = start; i < end && i < s_arena_pages; ++i) {
                    if (s_page_map[i]) run = 0;
                    else if (++run == pages) {
                        first = i + 1 - pages;
                        s_search_hint = i + 1;
                        break;
                    }
                }
            }
        }

        if (first != (size_t)-1) {
            memset(s_page_map + first, 1, pages);
            s_pages_in_use += pages;
            if (s_pages_in_use > s_pages_peak) s_pages_peak = s_pages_in_use;
            result = s_arena_base + first * PS4_PAGE_SIZE;
        }
    }
    heap_unlock();

    if (result) memset(result, 0, pages * PS4_PAGE_SIZE);
    return result;
}

static int heap_contains(const void *address) {
    return s_arena_base && (const uint8_t *)address >= s_arena_base &&
           (const uint8_t *)address < s_arena_base + s_arena_pages * PS4_PAGE_SIZE;
}

static void heap_free(void *address, size_t length) {
    const size_t first = (size_t)((uint8_t *)address - s_arena_base) / PS4_PAGE_SIZE;
    size_t pages = (length + PS4_PAGE_SIZE - 1) / PS4_PAGE_SIZE;

    heap_lock();
    if (first + pages > s_arena_pages) pages = s_arena_pages - first;
    for (size_t i = first; i < first + pages; ++i) {
        if (s_page_map[i]) {
            s_page_map[i] = 0;
            --s_pages_in_use;
        }
    }
    heap_unlock();
}

void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset) {
    if (!address && fd == -1 && (flags & MAP_ANON) && !(flags & MAP_FIXED) &&
        protection == (PROT_READ | PROT_WRITE)) {
        void *result = heap_alloc(length);
        if (result) return result;
    }

    void *mapped = NULL;
    const int32_t result = sceKernelMmap(address, length, protection, flags, fd, offset, &mapped);
    if (result < 0) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mapped;
}

int munmap(void *address, size_t length) {
    if (heap_contains(address)) {
        heap_free(address, length);
        return 0;
    }

    if (sceKernelMunmap(address, length) < 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

#endif /* __PS4__ */
