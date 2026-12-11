/* threads.h — the three thread primitives Olas2 actually uses, portably.
 *
 * Olas2 marked src/core/ as "portable", but sink.c and engine/pipeline.c spell
 * pthread directly. On Windows (mingw-w64) there is no pthread without a shim
 * library, and pulling in winpthreads just to get a mutex and a condition
 * variable is a dependency with no upside: the whole surface used here is
 *
 *     lock / unlock, signal / broadcast / wait, create / join
 *
 * so it is two typedefs and eight one-line wrappers. On POSIX this file is a
 * rename; there is no behavioural difference, which is the point — the same
 * code runs on both platforms and neither path is the "real" one.
 *
 * Deliberately NOT here: thread priorities, affinity, detach. Affinity is a
 * platform decision and lives in platform/probe_win.c where SetThreadAffinityMask
 * belongs, not in a portable header.
 */
#ifndef OLAS2_THREADS_H
#define OLAS2_THREADS_H

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>

typedef CRITICAL_SECTION     olas_mutex;
typedef CONDITION_VARIABLE   olas_cond;
typedef HANDLE               olas_thread;

/* The Windows thread entry point returns DWORD and takes one void*. The POSIX
 * one returns void* and takes one void*. Wrapping keeps the call sites free of
 * #ifdef: the caller's function has the POSIX signature on both platforms.
 */
typedef void (*olas_thread_fn)(void *);

typedef struct {
    olas_thread_fn fn;
    void          *arg;
} olas_thread_start;

static inline DWORD WINAPI olas_thread_tramp(LPVOID p) {
    olas_thread_start s = *(olas_thread_start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

static inline int olas_mutex_init(olas_mutex *m) {
    if (!m) return -1;
    InitializeCriticalSection(m);
    return 0;
}

static inline int olas_mutex_destroy(olas_mutex *m) {
    if (!m) return -1;
    DeleteCriticalSection(m);
    return 0;
}

static inline void olas_mutex_lock(olas_mutex *m)   { EnterCriticalSection(m); }
static inline void olas_mutex_unlock(olas_mutex *m) { LeaveCriticalSection(m); }

static inline int olas_cond_init(olas_cond *c) {
    if (!c) return -1;
    InitializeConditionVariable(c);
    return 0;
}

static inline int olas_cond_destroy(olas_cond *c) { (void)c; return 0; }

/* INFINITE means "there is always more audio, wait for it". That is the only
 * wait the pipeline does, so a timeout is not offered. */
static inline void olas_cond_wait(olas_cond *c, olas_mutex *m) {
    SleepConditionVariableCS(c, m, INFINITE);
}

static inline void olas_cond_signal(olas_cond *c)    { WakeConditionVariable(c); }
static inline void olas_cond_broadcast(olas_cond *c) { WakeAllConditionVariable(c); }

static inline int olas_thread_create(olas_thread *t, olas_thread_fn fn, void *arg) {
    if (!t || !fn) return -1;
    olas_thread_start *s = malloc(sizeof *s);
    if (!s) return -1;
    s->fn  = fn;
    s->arg = arg;
    *t = CreateThread(NULL, 0, olas_thread_tramp, s, 0, NULL);
    if (!*t) { free(s); return -1; }
    return 0;
}

static inline void olas_thread_join(olas_thread *t) {
    if (!t || !*t) return;
    WaitForSingleObject(*t, INFINITE);
    CloseHandle(*t);
    *t = NULL;
}

#else /* POSIX */

#include <pthread.h>
#include <stdlib.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


typedef pthread_mutex_t olas_mutex;
typedef pthread_cond_t  olas_cond;
typedef pthread_t       olas_thread;
typedef void (*olas_thread_fn)(void *);

static inline int olas_mutex_init(olas_mutex *m)    { return pthread_mutex_init(m, NULL); }
static inline int olas_mutex_destroy(olas_mutex *m) { return pthread_mutex_destroy(m); }
static inline void olas_mutex_lock(olas_mutex *m)   { pthread_mutex_lock(m); }
static inline void olas_mutex_unlock(olas_mutex *m) { pthread_mutex_unlock(m); }

static inline int olas_cond_init(olas_cond *c)    { return pthread_cond_init(c, NULL); }
static inline int olas_cond_destroy(olas_cond *c) { return pthread_cond_destroy(c); }
static inline void olas_cond_wait(olas_cond *c, olas_mutex *m) { pthread_cond_wait(c, m); }
static inline void olas_cond_signal(olas_cond *c)    { pthread_cond_signal(c); }
static inline void olas_cond_broadcast(olas_cond *c) { pthread_cond_broadcast(c); }

typedef struct {
    olas_thread_fn fn;
    void          *arg;
} olas_thread_start;

static inline void *olas_thread_tramp(void *p) {
    olas_thread_start s = *(olas_thread_start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

static inline int olas_thread_create(olas_thread *t, olas_thread_fn fn, void *arg) {
    if (!t || !fn) return -1;
    olas_thread_start *s = (olas_thread_start *)malloc(sizeof *s);
    if (!s) return -1;
    s->fn  = fn;
    s->arg = arg;
    if (pthread_create(t, NULL, olas_thread_tramp, s) != 0) {
        free(s);
        return -1;
    }
    return 0;
}

static inline void olas_thread_join(olas_thread *t) {
    if (!t) return;
    pthread_join(*t, NULL);
}

#endif /* _WIN32 */


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_THREADS_H */
