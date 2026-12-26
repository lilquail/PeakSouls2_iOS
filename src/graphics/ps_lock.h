// Canonical lightweight non-recursive lock shared across src/graphics,
// src/ios, src/recomp, and src/audio (freestanding on iOS).
#ifndef PEAKSOULS_PS_LOCK_H
#define PEAKSOULS_PS_LOCK_H

#include <stdint.h>

#ifdef __APPLE__
typedef struct { uint32_t _os_unfair_lock_opaque; } PSFastLock;
extern void os_unfair_lock_lock(PSFastLock *lock);
extern void os_unfair_lock_unlock(PSFastLock *lock);
extern _Bool os_unfair_lock_trylock(PSFastLock *lock);
#define PS_FAST_LOCK_INIT { 0 }
static inline void ps_fast_init(PSFastLock *l) { l->_os_unfair_lock_opaque = 0; }
static inline void ps_fast_lock(PSFastLock *l) { os_unfair_lock_lock(l); }
static inline int  ps_fast_trylock(PSFastLock *l) { return os_unfair_lock_trylock(l) != 0; }
static inline void ps_fast_unlock(PSFastLock *l) { os_unfair_lock_unlock(l); }
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef SRWLOCK PSFastLock;
#define PS_FAST_LOCK_INIT SRWLOCK_INIT
static inline void ps_fast_init(PSFastLock *l) { InitializeSRWLock(l); }
static inline void ps_fast_lock(PSFastLock *l) { AcquireSRWLockExclusive(l); }
static inline int  ps_fast_trylock(PSFastLock *l) { return TryAcquireSRWLockExclusive(l) != 0; }
static inline void ps_fast_unlock(PSFastLock *l) { ReleaseSRWLockExclusive(l); }
#else
#include <pthread.h>
typedef pthread_mutex_t PSFastLock;
#define PS_FAST_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void ps_fast_init(PSFastLock *l) { pthread_mutex_init(l, NULL); }
static inline void ps_fast_lock(PSFastLock *l) { pthread_mutex_lock(l); }
static inline int  ps_fast_trylock(PSFastLock *l) { return pthread_mutex_trylock(l) == 0; }
static inline void ps_fast_unlock(PSFastLock *l) { pthread_mutex_unlock(l); }
#endif

#endif
