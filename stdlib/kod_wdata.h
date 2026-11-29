/* State each thread running Kod has a copy of (docs/concurrency.md, "How it
 * works"): it lives in the section __DATA,__kod_wdata, with the cells of the
 * module variables. The program's first thread uses the section where the
 * image has it; a worker uses a copy, at the offset its slot under the
 * pthread key kod_wkey holds. A thread that never set the slot reads 0, so
 * the first thread needs no setting up. */
#ifndef KOD_WDATA_H
#define KOD_WDATA_H

#include <stdint.h>

#define KOD_WDATA __attribute__((section("__DATA,__kod_wdata")))

/* The key, made before main (runtime.c). */
extern uint64_t kod_wkey;

/* This thread's offset: what pthread_getspecific(kod_wkey) gives, without
 * the call. */
static inline int64_t kod_wbias(void) {
    uint64_t tsd;
    __asm__("mrs %0, TPIDRRO_EL0" : "=r"(tsd));
    return ((int64_t *)tsd)[kod_wkey];
}

/* The key whose slot holds this thread's copy of rc_free_lists (rc.c), which
 * the first thread's is set to before main: allocating and freeing need
 * nothing else of the section, and this way they find it in one load. */
extern uint64_t kod_rkey;

static inline void **kod_rc_lists(void) {
    uint64_t tsd;
    __asm__("mrs %0, TPIDRRO_EL0" : "=r"(tsd));
    return ((void ***)tsd)[kod_rkey];
}

/* A thread's preemption state (runtime.c, kod_poll_stub): whether the ticker
 * has marked it due, whether it runs a simulation, and the simulation's
 * countdowns. The offsets are the stub's. */
typedef struct {
    int64_t due;          /* 0 */
    int64_t sim;          /* 8 */
    int64_t budget;       /* 16 */
    int64_t store_budget; /* 24 */
    int64_t held;         /* 32 */
    int64_t kept;         /* 40 */
    int64_t store_kept;   /* 48 */
    int64_t flagged;      /* 56: counted in kod_poll_flag */
} KodPoll;

/* This thread's copy of the per-thread variable `x`. */
#define W(x) (*(__typeof__(&(x)))((char *)&(x) + kod_wbias()))

/* The same, as assembly: the address of `sym` for this thread in `dst`,
 * through `tmp`. */
#define KOD_WADDR(dst, tmp, sym)                     \
    "adrp " dst ", _kod_wkey@PAGE\n"                 \
    "ldr " dst ", [" dst ", _kod_wkey@PAGEOFF]\n"    \
    "mrs " tmp ", TPIDRRO_EL0\n"                     \
    "ldr " tmp ", [" tmp ", " dst ", lsl #3]\n"      \
    "adrp " dst ", " sym "@PAGE\n"                   \
    "add " dst ", " dst ", " sym "@PAGEOFF\n"        \
    "add " dst ", " dst ", " tmp "\n"

#endif
