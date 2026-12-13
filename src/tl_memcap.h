/*
 * tl_memcap.h - memory cap for the "smart" processes (tl_policy, tl_copilot). QNX only (src/), header-only.
 *
 * Why: the smart part must not be able to exhaust RAM or /dev/shmem for the critical path. The limits are set before the
 * program reads any input, as hard limits (soft = hard): lowering a hard limit needs no ability, raising it needs
 * PROCMGR_AID_RLIMIT, which both programs deny and lock later.
 *
 * QNX facts (local doc library):
 *   setrlimit            com.qnx.doc.neutrino.lib_ref/topic/s/setrlimit.md (limits are inherited by the processes it creates;
 *                        raising a hard limit needs PROCMGR_AID_RLIMIT)
 *   prlimit, RLIMIT_AS   com.qnx.doc.neutrino.lib_ref/topic/p/prlimit.md: RLIMIT_AS = mapped address space in bytes, exceeded
 *                        -> mmap() fails with ENOMEM. RLIMIT_DATA = heap, "all mappings made by the process that are
 *                        MAP_ANON | MAP_PRIVATE that aren't MAP_STACK", exceeded -> mmap() fails with ENOMEM. Both apply on
 *                        QNX 8.0. Header values: <sys/resource.h> RLIMIT_DATA 2, RLIMIT_AS 6 (SDP target include).
 *   mmap, MAP_ANON       com.qnx.doc.neutrino.lib_ref/topic/m/mmap.md (MAP_ANON needs filedes NOFD)
 *   shared memory limit  com.qnx.doc.neutrino.user_guide/topic/limits_SharedMemory.md (the number of shared memory areas is
 *                        bounded by the process's address space: RLIMIT_AS and RLIMIT_DATA)
 *
 * Self-test line (the gate checks it): TL_MEMCAP <who> as_mib=<n> data_mib=<n> alloc_under=ok alloc_over_as=ENOMEM
 * alloc_over_data=ENOMEM raise_hard=EPERM. Each limit is probed on its own:
 *   - alloc_over_as: a MAP_ANON | MAP_SHARED mapping of the AS cap's size. RLIMIT_DATA covers only MAP_ANON | MAP_PRIVATE
 *     (prlimit.md), so only RLIMIT_AS can refuse it (the process already holds some memory, so the total exceeds the cap).
 *   - alloc_over_data: a MAP_ANON | MAP_PRIVATE mapping of the DATA cap's size. The AS cap is larger than the DATA cap by
 *     more than the process holds, so only RLIMIT_DATA refuses it.
 *   - alloc_under: a 1 MiB private and a 1 MiB shared anonymous mapping must succeed, so a cap that is already below the
 *     process's own use (every mmap failing) cannot pass.
 *   - raise_hard: raising the hard RLIMIT_AS back to unlimited after the abilities were locked must fail with EPERM.
 * Anything else is a failure of the cap (exit 4 / 3). Counts and limits only, no timing.
 */
#ifndef TL_MEMCAP_H
#define TL_MEMCAP_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define TL_MIB (1024ull * 1024ull)

_Static_assert(sizeof(rlim_t) >= 8, "rlim_t must hold the caps without truncation");

static inline const char *tl_memcap_errname(int e)
{
    switch (e) {
    case 0: return "ok";
    case ENOMEM: return "ENOMEM";
    case EPERM: return "EPERM";
    case EACCES: return "EACCES";
    case EAGAIN: return "EAGAIN";
    case EINVAL: return "EINVAL";
    default: return "other";
    }
}

/* Set RLIMIT_AS and RLIMIT_DATA (soft = hard). Returns 0, or the errno of the failing call. */
static inline int tl_memcap_apply(uint64_t as_bytes, uint64_t data_bytes)
{
    struct rlimit rl;

    rl.rlim_cur = (rlim_t)as_bytes;
    rl.rlim_max = (rlim_t)as_bytes;
    if (setrlimit(RLIMIT_AS, &rl) != 0) {
        return errno;
    }
    rl.rlim_cur = (rlim_t)data_bytes;
    rl.rlim_max = (rlim_t)data_bytes;
    if (setrlimit(RLIMIT_DATA, &rl) != 0) {
        return errno;
    }
    return 0;
}

/* Map 'bytes' of anonymous memory (private or shared); 0 if it worked (and was unmapped again), else the errno. */
static inline int tl_memcap_try_map(uint64_t bytes, int shared)
{
    void *p = mmap(NULL, (size_t)bytes, PROT_READ | PROT_WRITE, MAP_ANON | (shared ? MAP_SHARED : MAP_PRIVATE), NOFD, 0);

    if (p == MAP_FAILED) {
        return errno;
    }
    (void)munmap(p, (size_t)bytes);
    return 0;
}

/* Self-test, run after the abilities were locked. Prints the TL_MEMCAP line; returns 0 only when the small mappings
 * succeeded, both over-cap mappings failed with ENOMEM and the hard limit could not be raised. */
static inline int tl_memcap_selftest(const char *who, uint64_t as_bytes, uint64_t data_bytes)
{
    int e_as = tl_memcap_try_map(as_bytes, 1);    /* shared: only RLIMIT_AS can refuse it */
    int e_data = tl_memcap_try_map(data_bytes, 0); /* private: refused by RLIMIT_DATA (the AS cap is larger) */
    int e_under = tl_memcap_try_map(TL_MIB, 0);
    struct rlimit rl;
    int e_raise;

    if (e_under == 0) {
        e_under = tl_memcap_try_map(TL_MIB, 1);
    }
    rl.rlim_cur = RLIM_INFINITY;
    rl.rlim_max = RLIM_INFINITY;
    e_raise = (setrlimit(RLIMIT_AS, &rl) == 0) ? 0 : errno;
    if (e_raise == 0) { /* the raise worked: put the cap back (the test fails anyway) */
        rl.rlim_cur = (rlim_t)as_bytes;
        rl.rlim_max = (rlim_t)as_bytes;
        (void)setrlimit(RLIMIT_AS, &rl);
    }
    printf("TL_MEMCAP %s as_mib=%llu data_mib=%llu alloc_under=%s alloc_over_as=%s alloc_over_data=%s raise_hard=%s\n", who,
           (unsigned long long)(as_bytes / TL_MIB), (unsigned long long)(data_bytes / TL_MIB),
           e_under == 0 ? "ok" : "FAILED", tl_memcap_errname(e_as), tl_memcap_errname(e_data), tl_memcap_errname(e_raise));
    fflush(stdout);
    return (e_under == 0 && e_as == ENOMEM && e_data == ENOMEM && e_raise == EPERM) ? 0 : -1;
}

#endif
