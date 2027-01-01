/*
 * OpenOrbis musl has no futex on PS4: __wait() returns immediately, so every
 * contended libc lock (malloc, stdio) busy-spins. A spinning high-priority
 * thread can keep the lock holder off its core. These definitions replace the
 * libc.a versions and sleep while waiting.
 */
#ifdef __PS4__
#include <limits.h>
#include <orbis/libkernel.h>

void __wait(volatile int *addr, volatile int *waiters, int val, int priv) {
    (void)waiters; (void)priv;
    while (*addr == val) sceKernelUsleep(50);
}

/* 0 = unlocked, negative = locked (__unlock and musl test for that). */
void __lock(volatile int *l) {
    while (!__sync_bool_compare_and_swap(l, 0, INT_MIN)) sceKernelUsleep(50);
}

void __unlock(volatile int *l) {
    if (*l < 0) __sync_lock_release(l);
}
#endif
