/* One lock for libctru's linear and VRAM allocators (docs/archive/PORT_3DS_SANITY.md, finding 1).
 *
 * libctru's linearAlloc / linearFree / vramAlloc / vramFree and their relatives keep a free list and an address
 * tree with no lock (linear.o and vram.o import no lock function). The port calls them from more than one thread:
 *   - the game thread: vertex and index streams (plat_gpu_stream_alloc), textures and copy targets (citro3d's
 *     C3D_TexInit / C3D_TexInitVRAM), read-back buffers, the HUD's free-memory figures;
 *   - the render thread: copy targets and their textures freed (reap_targets), the VRAM texture tier
 *     (plat/vramtex.c), screenshot buffers;
 *   - the audio thread: NDSP sample copies and stream mirrors (plat/audio.c, ndspvoices);
 *   - under gxsplit: the back-end thread.
 * Each caller had its own lock (s_tex_lock, s_stream_lock, the vramtex lock), so two threads could be inside the
 * allocator at one time. That corrupts the free list: two blocks then share memory, and the GPU reads a vertex
 * stream that another thread fills with texture data. Azahar shows this as rarely as the console does.
 *
 * The linker sends every call (the port's, citro3d's, libctru's own from other objects) here (--wrap, see
 * CMakeLists.txt). The lock is a LightLock (no system call when it is free) with an owner, so a wrapped function
 * that calls another wrapped function does not stop itself. The two "space free" readers wait at most 50 ms and
 * then read without the lock: the crash report calls them, and the thread that holds the lock may be a thread
 * that stopped inside the allocator. plat_linstat_largest (the crash report's largest free block) waits the same
 * 50 ms and gives 0 without the lock, because its probe allocates. */
#include <3ds.h>

#include "plat/plat.h"

void* __real_linearAlloc(size_t size);
void* __real_linearMemAlign(size_t size, size_t alignment);
void* __real_linearRealloc(void* mem, size_t size);
size_t __real_linearGetSize(void* mem);
void __real_linearFree(void* mem);
u32 __real_linearSpaceFree(void);
void* __real_vramAlloc(size_t size);
void* __real_vramAllocAt(size_t size, vramAllocPos pos);
void* __real_vramMemAlign(size_t size, size_t alignment);
void* __real_vramMemAlignAt(size_t size, size_t alignment, vramAllocPos pos);
void* __real_vramRealloc(void* mem, size_t size);
size_t __real_vramGetSize(void* mem);
void __real_vramFree(void* mem);
u32 __real_vramSpaceFree(void);

#ifndef TTYD_RETAIL
/* plat/port_linstat.c: the Debug-mode table of live linear blocks */
void plat_linstat_add(void* p, uint32_t pc);
void plat_linstat_del(void* p);
#else
#define plat_linstat_add(p, pc) ((void)0)
#define plat_linstat_del(p) ((void)0)
#endif

static LightLock s_lock = 1;   /* the value LightLock_Init sets: valid before main, when libctru first allocates */
static volatile u32 s_owner;   /* the holder's thread-local-storage address, 0: free */
static u32 s_depth;            /* holder only */
static __thread int t_in;      /* this thread is inside a wrapped linear call: only the outer call is a linstat site */

static inline u32 self_id(void) { return (u32)getThreadLocalStorage(); }

void plat_heaplock_lock(void) {
    u32 me = self_id();
    if (__atomic_load_n(&s_owner, __ATOMIC_RELAXED) == me) {
        s_depth++;
        return;
    }
    LightLock_Lock(&s_lock);
    __atomic_store_n(&s_owner, me, __ATOMIC_RELAXED);
    s_depth = 1;
}

void plat_heaplock_unlock(void) {
    if (--s_depth == 0) {
        __atomic_store_n(&s_owner, 0, __ATOMIC_RELAXED);
        LightLock_Unlock(&s_lock);
    }
}

/* For the readers and the crash report: 1 = locked (unlock after), 0 = not got in 50 ms. */
int plat_heaplock_lock_bounded(void) {
    u32 me = self_id();
    if (__atomic_load_n(&s_owner, __ATOMIC_RELAXED) == me) {
        s_depth++;
        return 1;
    }
    for (int i = 0; i < 50; i++) {
        if (LightLock_TryLock(&s_lock) == 0) {
            __atomic_store_n(&s_owner, me, __ATOMIC_RELAXED);
            s_depth = 1;
            return 1;
        }
        svcSleepThread(1000000LL);
    }
    return 0;
}

void* __wrap_linearAlloc(size_t size) {
    plat_heaplock_lock();
    t_in++;
    void* p = __real_linearAlloc(size);
    t_in--;
    plat_heaplock_unlock();
    if (!t_in) {
        plat_linstat_add(p, (uint32_t)(uintptr_t)__builtin_return_address(0));
    }
    return p;
}

void* __wrap_linearMemAlign(size_t size, size_t alignment) {
    plat_heaplock_lock();
    t_in++;
    void* p = __real_linearMemAlign(size, alignment);
    t_in--;
    plat_heaplock_unlock();
    if (!t_in) {
        plat_linstat_add(p, (uint32_t)(uintptr_t)__builtin_return_address(0));
    }
    return p;
}

void* __wrap_linearRealloc(void* mem, size_t size) {
    plat_heaplock_lock();
    void* p = __real_linearRealloc(mem, size); /* libctru: not implemented, returns NULL and keeps mem */
    plat_heaplock_unlock();
    return p;
}

size_t __wrap_linearGetSize(void* mem) {
    plat_heaplock_lock();
    size_t n = __real_linearGetSize(mem);
    plat_heaplock_unlock();
    return n;
}

void __wrap_linearFree(void* mem) {
    if (!t_in) {
        plat_linstat_del(mem);
    }
    plat_heaplock_lock();
    __real_linearFree(mem);
    plat_heaplock_unlock();
}

u32 __wrap_linearSpaceFree(void) {
    int got = plat_heaplock_lock_bounded();
    u32 n = __real_linearSpaceFree();
    if (got) {
        plat_heaplock_unlock();
    }
    return n;
}

void* __wrap_vramAlloc(size_t size) {
    plat_heaplock_lock();
    void* p = __real_vramAlloc(size);
    plat_heaplock_unlock();
    return p;
}

void* __wrap_vramAllocAt(size_t size, vramAllocPos pos) {
    plat_heaplock_lock();
    void* p = __real_vramAllocAt(size, pos);
    plat_heaplock_unlock();
    return p;
}

void* __wrap_vramMemAlign(size_t size, size_t alignment) {
    plat_heaplock_lock();
    void* p = __real_vramMemAlign(size, alignment);
    plat_heaplock_unlock();
    return p;
}

void* __wrap_vramMemAlignAt(size_t size, size_t alignment, vramAllocPos pos) {
    plat_heaplock_lock();
    void* p = __real_vramMemAlignAt(size, alignment, pos);
    plat_heaplock_unlock();
    return p;
}

void* __wrap_vramRealloc(void* mem, size_t size) {
    plat_heaplock_lock();
    void* p = __real_vramRealloc(mem, size);
    plat_heaplock_unlock();
    return p;
}

size_t __wrap_vramGetSize(void* mem) {
    plat_heaplock_lock();
    size_t n = __real_vramGetSize(mem);
    plat_heaplock_unlock();
    return n;
}

void __wrap_vramFree(void* mem) {
    plat_heaplock_lock();
    __real_vramFree(mem);
    plat_heaplock_unlock();
}

u32 __wrap_vramSpaceFree(void) {
    int got = plat_heaplock_lock_bounded();
    u32 n = __real_vramSpaceFree();
    if (got) {
        plat_heaplock_unlock();
    }
    return n;
}
