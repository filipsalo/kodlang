/* Reference counting: the heap behind every value Kod allocates. docs/memory-layout.md
 * has the rules generated code follows.
 *
 * Counted objects live in one reserved range, so "is this counted" is a range
 * check on the address, and string literals, vtables and arena memory need no
 * header. The 8 bytes before an object hold a 32-bit count, then a size class
 * and a 24-bit mask of the 8-byte slots that hold references. Bit 22 of the mask
 * marks an array and bit 21 an array whose elements are references. Bit 23 marks an
 * object with references past slot 20: the last word of its block points at a
 * descriptor of them. The size class takes the low 7 bits of the info word; bit 7
 * (RC_WEAK_BIT) marks an object something refers to weakly, which has a weak box
 * (see kod_weak_box).
 *
 * Build with -DRC_POISON to overwrite freed memory and never reuse it, and to
 * fill memory the caller said it would fill, so a use after free shows up as
 * wrong output or a crash. -DRC_STATS adds counts, printed at exit if KOD_RC_STATS is set. */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sys/mman.h>

#include "kod_wdata.h"

#define RC_BASE 0x300000000000ULL
#define RC_SIZE (1ULL << 36)
#define RC_SMALL 64 /* classes 0..63: (i+1)*16 bytes; then powers of two from 2 KB */

typedef struct { uint32_t count; uint32_t info; } RcHdr;

#define RC_CLASS_MASK 0x7fu
#define RC_WEAK_BIT 0x80u
__attribute__((preserve_most, noinline)) static void rc_weak_clear(void *p);

/* The counted heap is reserved once; each thread takes pieces of it, from
 * rc_top on, and carves its objects out of its piece, rc_cur to rc_end. */
static char *_Atomic rc_top;
static _Atomic int64_t rc_wasted;
#define RC_PIECE (4 << 20)
KOD_WDATA static char *rc_cur, *rc_end;
KOD_WDATA __attribute__((used)) void *rc_free_lists[128];
#ifdef RC_POISON
static int64_t rc_poisoned;
#endif
#ifdef RC_STATS
static int64_t rc_n_alloc, rc_n_free, rc_live, rc_peak;
#endif

static inline int rc_is_counted(const void *p) {
    return ((uint64_t)p >> 36) == (RC_BASE >> 36);
}

static inline int64_t rc_class_size(int cls) {
    return cls < RC_SMALL ? (int64_t)(cls + 1) * 16 : (int64_t)2048 << (cls - RC_SMALL);
}

#ifdef RC_STATS
static void rc_report(void) {
    if (getenv("KOD_RC_STATS")) {
        fprintf(stderr, "rc: allocs %lld frees %lld live %lld peak %lld bytes, heap used %lld\n",
                (long long)rc_n_alloc, (long long)rc_n_free, (long long)rc_live, (long long)rc_peak,
                (long long)(rc_top - (char *)RC_BASE));
    }
}
#endif

/* Takes a block the free lists don't have from the reserved range, whose memory
 * the OS gives zeroed. */
static void rc_reserve_once(void) {
    void *m = mmap((void *)RC_BASE, RC_SIZE, PROT_READ | PROT_WRITE,
                   MAP_ANON | MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (m != (void *)RC_BASE) {
        fprintf(stderr, "rc: can't reserve the counted heap\n");
        abort();
    }
    /* Offset 0 is never on a pending list (rc_free_object): a dummy. */
    rc_top = (char *)RC_BASE + 16;
#ifdef RC_STATS
    atexit(rc_report);
#endif
}

__attribute__((noinline)) static void rc_reserve(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, rc_reserve_once);
}

__attribute__((noinline)) static void *rc_alloc_fresh(int cls, int64_t mask) {
    int64_t bytes = rc_class_size(cls);
    char **cur = &W(rc_cur), **end = &W(rc_end);
    if (*cur + bytes > *end) {
        rc_reserve();
        int64_t piece = bytes > RC_PIECE ? bytes : RC_PIECE;
        char *at = atomic_fetch_add(&rc_top, piece);
        if (at + piece > (char *)RC_BASE + RC_SIZE) {
            fprintf(stderr, "rc: the counted heap is full\n");
            abort();
        }
        if (*cur) atomic_fetch_add(&rc_wasted, *end - *cur);
        *cur = at;
        *end = at + piece;
    }
    RcHdr *h = (RcHdr *)*cur;
    *cur += bytes;
    h->count = 1;
    h->info = (uint32_t)cls | ((uint32_t)mask << 8);
    return h + 1;
}

__attribute__((noinline)) static int rc_big_class(int64_t total) {
    int cls = RC_SMALL;
    while (rc_class_size(cls) < total) cls++;
    return cls;
}

/* An object whose memory the caller fills: its bytes are whatever they were. */
void *rc_alloc_raw(int64_t size, int64_t mask) {
    int64_t total = size + 8;
    int cls = total <= 1024 ? (int)((total - 1) >> 4) : rc_big_class(total);
#ifdef RC_STATS
    rc_n_alloc++;
    rc_live += rc_class_size(cls);
    if (rc_live > rc_peak) rc_peak = rc_live;
#endif
    void **lists = kod_rc_lists();
    RcHdr *h = (RcHdr *)lists[cls];
    if (!h) {
        void *p = rc_alloc_fresh(cls, mask);
#ifdef RC_POISON
        memset(p, 0xDD, (size_t)size);
#endif
        return p;
    }
    lists[cls] = *(void **)(h + 1);
    h->count = 1;
    h->info = (uint32_t)cls | ((uint32_t)mask << 8);
    return h + 1;
}

void *rc_alloc(int64_t size, int64_t mask) {
    uint64_t *w = (uint64_t *)rc_alloc_raw(size, mask);
    /* Mostly a few words, and a call to memset would cost more. */
    if (size > 0) w[0] = 0;
    /* Pairs from then on, the last of which may end past the object, but within
     * its block. */
    for (int64_t i = 1; i < (size + 7) >> 3; i += 2) {
        __asm__ volatile("stp xzr, xzr, [%0]" : : "r"(w + i) : "memory");
    }
    return w;
}

#define RC_BIG_BIT (1u << 23)
/* The mask's bits for slots 0 to 20. */
#define RC_SLOTS 0x1fffffu
/* Bit 21 alone marks a weak box (kod_weak_box), so a copy (kod_send_copy) knows one. */
#define RC_BOX_BIT (1u << 21)

/* An object with references past slot 20. `desc` is a count of words, then that many
 * words of bits, one bit per 8-byte slot. */
void *rc_alloc_big(int64_t size, const int64_t *desc) {
    void *p = rc_alloc(size + 8, RC_BIG_BIT);
    RcHdr *h = (RcHdr *)p - 1;
    *(const int64_t **)((char *)h + rc_class_size((int)(h->info & RC_CLASS_MASK)) - 8) = desc;
    return p;
}

/* Puts a block that nothing refers to on its free list. */
static inline void rc_give_back(void **lists, RcHdr *h) {
    int cls = (int)(h->info & RC_CLASS_MASK);
#ifdef RC_STATS
    rc_n_free++;
    rc_live -= rc_class_size(cls);
#endif
#ifdef RC_POISON
    (void)lists;
    /* Never reused, and any later read sees rubbish. */
    h->count = 0;
    memset(h + 1, 0xDD, (size_t)rc_class_size(cls) - 8);
    rc_poisoned += rc_class_size(cls);
#else
    *(void **)(h + 1) = lists[cls];
    lists[cls] = h;
#endif
}

/* Drops one reference to c, from an object being freed: when it was the last, c is
 * freed at once if it has no references inside and none weak to it, else it is put
 * before `pending`. The list's new start. */
static inline RcHdr *rc_drop(void **lists, void *c, RcHdr *pending) {
    if (!rc_is_counted(c)) return pending;
    RcHdr *h = (RcHdr *)c - 1;
    uint32_t left = h->count - 1;
    if (left != 0) {
        h->count = left;
        return pending;
    }
    if (h->info >> 7 == 0) {
        rc_give_back(lists, h);
        return pending;
    }
    h->count = pending ? (uint32_t)(((char *)pending - (char *)RC_BASE) >> 4) : 0;
    return h;
}

/* Frees p, whose count reached 0, and whatever only it kept alive. Iterative:
 * a long list must not take the C stack with it. The pending list links
 * through the count word, as an offset (0 ends it: the first header in the
 * heap is never on the list twice, and offset 0 is reserved by a dummy). */
__attribute__((preserve_most)) void rc_free_object(void *p) {
    void **lists = kod_rc_lists();
    RcHdr *pending = (RcHdr *)p - 1;
    pending->count = 0;
    while (pending) {
        RcHdr *h = pending;
        pending = h->count ? (RcHdr *)((char *)RC_BASE + ((uint64_t)h->count << 4)) : NULL;
        if (h->info & RC_WEAK_BIT) rc_weak_clear(h + 1);
        void **slots = (void **)(h + 1);
        uint32_t mask = h->info >> 8;
        if (mask & (1u << 22) && !(mask & RC_BIG_BIT)) {
            /* An array: { ptr, len, cap }. Its buffer has one owner. */
            void **buf = (void **)slots[0];
            if ((mask & (1u << 21)) && buf) {
                int64_t n = (int64_t)slots[1];
                for (int64_t i = 0; i < n; i++) pending = rc_drop(lists, buf[i], pending);
            }
            pending = rc_drop(lists, buf, pending);
        } else if (mask & RC_BIG_BIT) {
            const int64_t *desc =
                *(const int64_t **)((char *)h + rc_class_size((int)(h->info & RC_CLASS_MASK)) - 8);
            for (int64_t w = 0; w < desc[0]; w++) {
                for (uint64_t bits = (uint64_t)desc[w + 1]; bits; bits &= bits - 1) {
                    pending = rc_drop(lists, slots[w * 64 + __builtin_ctzll(bits)], pending);
                }
            }
        } else {
            for (mask &= RC_SLOTS; mask; mask &= mask - 1) pending = rc_drop(lists, slots[__builtin_ctz(mask)], pending);
        }
        rc_give_back(lists, h);
    }
}

void rc_retain_c(void *p) {
    if (rc_is_counted(p)) ((RcHdr *)p - 1)->count++;
}

void rc_release_c(void *p) {
    if (rc_is_counted(p) && --((RcHdr *)p - 1)->count == 0) rc_free_object(p);
}

/* Called from generated code with the object in x17: everything but x16, x17
 * and lr survives, so a release can sit anywhere in an expression. What isn't
 * kept here, rc_free_object keeps (preserve_most), as far as it uses it. */
__attribute__((naked)) void rc_free_stub(void) {
    __asm__(
        "stp x0, x1, [sp, #-16]!\n"
        "stp x2, x3, [sp, #-16]!\n"
        "stp x4, x5, [sp, #-16]!\n"
        "stp x6, x7, [sp, #-16]!\n"
        "str x8, [sp, #-16]!\n"
        "stp fp, lr, [sp, #-16]!\n"
        "mov fp, sp\n"
        "mov x0, x17\n"
        "bl _rc_free_object\n"
        "ldp fp, lr, [sp], #16\n"
        "ldr x8, [sp], #16\n"
        "ldp x6, x7, [sp], #16\n"
        "ldp x4, x5, [sp], #16\n"
        "ldp x2, x3, [sp], #16\n"
        "ldp x0, x1, [sp], #16\n"
        "ret\n");
}

/* Copy on write for a struct that is a value: the object at `*place`, made the
 * place's own first. One another place also holds (its count isn't 1) is
 * copied word for word into a block of its size class, with what its fields
 * refer to retained; the copy goes to `*place` and the original loses the
 * place's reference. */
void *kod_obj_unique(void **place) {
    void *p = *place;
    if (!rc_is_counted(p)) return p;
    RcHdr *h = (RcHdr *)p - 1;
    if (h->count == 1) return p;
    int64_t payload = rc_class_size((int)(h->info & RC_CLASS_MASK)) - 8;
    uint32_t mask = h->info >> 8;
    void **c = (void **)rc_alloc_raw(payload, mask);
    memcpy(c, p, (size_t)payload);
    if (mask & RC_BIG_BIT) {
        const int64_t *desc = *(const int64_t **)((char *)h + payload);
        for (int64_t w = 0; w < desc[0]; w++) {
            uint64_t bits = (uint64_t)desc[w + 1];
            for (int i = 0; bits; i++, bits >>= 1) {
                if (bits & 1) rc_retain_c(c[w * 64 + i]);
            }
        }
    } else {
        for (int i = 0; i < 21; i++) {
            if (mask & (1u << i)) rc_retain_c(c[i]);
        }
    }
    *place = c;
    rc_release_c(p);
    return c;
}

/* As kod_arr_unique_stub, for kod_obj_unique: x16 is the place; the object
 * comes back in x17. */
__attribute__((naked)) void kod_obj_unique_stub(void) {
    __asm__(
        "stp x0, x1, [sp, #-16]!\n"
        "stp x2, x3, [sp, #-16]!\n"
        "stp x4, x5, [sp, #-16]!\n"
        "stp x6, x7, [sp, #-16]!\n"
        "stp x8, x9, [sp, #-16]!\n"
        "stp x10, x11, [sp, #-16]!\n"
        "stp x12, x13, [sp, #-16]!\n"
        "stp x14, x15, [sp, #-16]!\n"
        "stp q0, q1, [sp, #-32]!\n"
        "stp q2, q3, [sp, #-32]!\n"
        "stp q4, q5, [sp, #-32]!\n"
        "stp q6, q7, [sp, #-32]!\n"
        "stp fp, lr, [sp, #-16]!\n"
        "mov fp, sp\n"
        "mov x0, x16\n"
        "bl _kod_obj_unique\n"
        "mov x17, x0\n"
        "ldp fp, lr, [sp], #16\n"
        "ldp q6, q7, [sp], #32\n"
        "ldp q4, q5, [sp], #32\n"
        "ldp q2, q3, [sp], #32\n"
        "ldp q0, q1, [sp], #32\n"
        "ldp x14, x15, [sp], #16\n"
        "ldp x12, x13, [sp], #16\n"
        "ldp x10, x11, [sp], #16\n"
        "ldp x8, x9, [sp], #16\n"
        "ldp x6, x7, [sp], #16\n"
        "ldp x4, x5, [sp], #16\n"
        "ldp x2, x3, [sp], #16\n"
        "ldp x0, x1, [sp], #16\n"
        "ret\n");
}

/* Copy on write from generated code: x16 is the address of the word that
 * holds the array, x17 its element width; the array, now the place's own,
 * comes back in x17. Everything but x16, x17, lr and the flags survives. */
void *kod_arr_unique(void **place, int64_t width);
__attribute__((naked)) void kod_arr_unique_stub(void) {
    __asm__(
        "stp x0, x1, [sp, #-16]!\n"
        "stp x2, x3, [sp, #-16]!\n"
        "stp x4, x5, [sp, #-16]!\n"
        "stp x6, x7, [sp, #-16]!\n"
        "stp x8, x9, [sp, #-16]!\n"
        "stp x10, x11, [sp, #-16]!\n"
        "stp x12, x13, [sp, #-16]!\n"
        "stp x14, x15, [sp, #-16]!\n"
        "stp q0, q1, [sp, #-32]!\n"
        "stp q2, q3, [sp, #-32]!\n"
        "stp q4, q5, [sp, #-32]!\n"
        "stp q6, q7, [sp, #-32]!\n"
        "stp fp, lr, [sp, #-16]!\n"
        "mov fp, sp\n"
        "mov x0, x16\n"
        "mov x1, x17\n"
        "bl _kod_arr_unique\n"
        "mov x17, x0\n"
        "ldp fp, lr, [sp], #16\n"
        "ldp q6, q7, [sp], #32\n"
        "ldp q4, q5, [sp], #32\n"
        "ldp q2, q3, [sp], #32\n"
        "ldp q0, q1, [sp], #32\n"
        "ldp x14, x15, [sp], #16\n"
        "ldp x12, x13, [sp], #16\n"
        "ldp x10, x11, [sp], #16\n"
        "ldp x8, x9, [sp], #16\n"
        "ldp x6, x7, [sp], #16\n"
        "ldp x4, x5, [sp], #16\n"
        "ldp x2, x3, [sp], #16\n"
        "ldp x0, x1, [sp], #16\n"
        "ret\n");
}

/* What generated code calls, with the object in x17. Only x16, x17 and lr
 * change, and no flags, until an object is freed. */
__attribute__((naked)) void rc_retain_stub(void) {
    __asm__(
        "lsr x16, x17, #36\n"
        "eor x16, x16, #0x300\n"
        "cbnz x16, 1f\n"
        "ldr w16, [x17, #-8]\n"
        "add w16, w16, #1\n"
        "str w16, [x17, #-8]\n"
        "1: ret\n");
}

__attribute__((naked)) void rc_release_stub(void) {
    __asm__(
        "lsr x16, x17, #36\n"
        "eor x16, x16, #0x300\n"
        "cbnz x16, 1f\n"
        "ldr w16, [x17, #-8]\n"
        "sub w16, w16, #1\n"
        "str w16, [x17, #-8]\n"
        "cbnz w16, 1f\n"
#if !defined(RC_POISON) && !defined(RC_STATS)
        /* No references inside and none weak to it: on to its free list,
         * without touching the frame. */
        "ldr w16, [x17, #-4]\n"
        "stp x0, x1, [sp, #-16]!\n"
        "lsr w0, w16, #7\n"
        "cbnz w0, 2f\n"
        "adrp x0, _kod_rkey@PAGE\n"
        "ldr x0, [x0, _kod_rkey@PAGEOFF]\n"
        "mrs x1, TPIDRRO_EL0\n"
        "ldr x0, [x1, x0, lsl #3]\n"
        "ldr x1, [x0, x16, lsl #3]\n"
        "str x1, [x17]\n"
        "sub x17, x17, #8\n"
        "str x17, [x0, x16, lsl #3]\n"
        "ldp x0, x1, [sp], #16\n"
        "ret\n"
        "2: ldp x0, x1, [sp], #16\n"
        "b _rc_free_stub\n"
#else
        "b _rc_free_stub\n"
#endif
        "1: ret\n");
}

/* Weak references. A `weak` field doesn't point at its struct but at a weak
 * box: a counted one-word object holding the struct's address, uncounted.
 * Each struct something refers to weakly has one box, found through a table
 * from its address and marked by RC_WEAK_BIT in its header; the table holds a
 * reference to the box. Freeing the struct empties the box and drops the
 * table's reference, so the box lives on, empty, while weak fields hold it. */
typedef struct {
    void **keys, **boxes;
    int64_t cap, used;
} RcWeak;
KOD_WDATA static RcWeak rc_weak;

static int64_t rc_weak_slot(void *key) {
    RcWeak *t = &W(rc_weak);
    uint64_t h = ((uint64_t)key >> 4) * 0x9E3779B97F4A7C15ULL;
    int64_t i = (int64_t)(h & (uint64_t)(t->cap - 1));
    while (t->keys[i] && t->keys[i] != key) i = (i + 1) & (t->cap - 1);
    return i;
}

static void rc_weak_grow(void) {
    RcWeak *t = &W(rc_weak);
    void **keys = t->keys, **boxes = t->boxes;
    int64_t cap = t->cap;
    t->cap = cap ? cap * 2 : 64;
    t->keys = calloc((size_t)t->cap, sizeof(void *));
    t->boxes = calloc((size_t)t->cap, sizeof(void *));
    if (!t->keys || !t->boxes) {
        fprintf(stderr, "rc: out of memory for weak references\n");
        abort();
    }
    for (int64_t i = 0; i < cap; i++) {
        if (keys[i]) {
            int64_t j = rc_weak_slot(keys[i]);
            t->keys[j] = keys[i];
            t->boxes[j] = boxes[i];
        }
    }
    free(keys);
    free(boxes);
}

/* `p` is being freed: empty its box and take it out of the table, moving the
 * entries after it back so no probe stops early. */
__attribute__((preserve_most, noinline)) static void rc_weak_clear(void *p) {
    RcWeak *t = &W(rc_weak);
    int64_t i = rc_weak_slot(p);
    if (t->keys[i] != p) return;
    void *box = t->boxes[i];
    *(void **)box = NULL;
    t->keys[i] = NULL;
    t->boxes[i] = NULL;
    t->used--;
    for (int64_t j = (i + 1) & (t->cap - 1); t->keys[j]; j = (j + 1) & (t->cap - 1)) {
        void *k = t->keys[j], *b = t->boxes[j];
        t->keys[j] = NULL;
        t->boxes[j] = NULL;
        int64_t to = rc_weak_slot(k);
        t->keys[to] = k;
        t->boxes[to] = b;
    }
    rc_release_c(box);
}

/* What a weak field stores for the `S?` value `opt` (none, or a Some cell
 * holding the struct): the struct's weak box, counted for the caller, or none. */
void *kod_weak_box(void *opt) {
    RcWeak *t = &W(rc_weak);
    if (!opt) return NULL;
    void *target = *(void **)opt;
    if (!rc_is_counted(target)) {
        /* Never freed, so its box never empties and needs no table. */
        void **box = rc_alloc(8, RC_BOX_BIT);
        *box = target;
        return box;
    }
    RcHdr *th = (RcHdr *)target - 1;
    if (th->info & RC_WEAK_BIT) {
        void *box = t->boxes[rc_weak_slot(target)];
        rc_retain_c(box);
        return box;
    }
    if ((t->used + 1) * 3 > t->cap * 2) rc_weak_grow();
    void **box = rc_alloc(8, RC_BOX_BIT);
    *box = target;
    int64_t i = rc_weak_slot(target);
    t->keys[i] = target;
    t->boxes[i] = box;
    t->used++;
    th->info |= RC_WEAK_BIT;
    /* One reference for the table, one for the caller. */
    rc_retain_c(box);
    return box;
}

/* Reading a weak field: a new Some cell holding the struct, counted, or none
 * when the field is none or the struct has been freed. */
void *kod_weak_get(void *box) {
    if (!box) return NULL;
    void *target = *(void **)box;
    if (!target) return NULL;
    void **cell = rc_alloc(8, 1);
    rc_retain_c(target);
    *cell = target;
    return cell;
}

/* Bytes in use: what the heap took from the OS, less what the free lists hold. */
int64_t rc_live_bytes(void) {
    char *top = rc_top;
    int64_t bytes = top ? top - (char *)RC_BASE - 16 - rc_wasted - (W(rc_end) - W(rc_cur)) : 0;
#ifdef RC_POISON
    bytes -= rc_poisoned;
#endif
    for (int cls = 0; cls < 128; cls++) {
        for (RcHdr *h = (RcHdr *)kod_rc_lists()[cls]; h; h = *(RcHdr **)(h + 1)) {
            bytes -= rc_class_size(cls);
        }
    }
    return bytes;
}

/* Sending a value to another thread (docs/concurrency.md, "How it works"): a
 * copy of everything `root` reaches in the counted heap, made in this thread's
 * heap and counted once for the caller, which hands it over whole. What is
 * outside the counted heap (literals, vtables, a function's cell) is never
 * changed, so it is shared as it is. Each object is copied once, so what was
 * shared within the value is shared within the copy. A weak box arrives
 * empty: what it refers to isn't sent. Iterative, as freeing is. */
typedef struct {
    void **from, **to;
    int64_t cap, used;
    void ***work;
    int64_t work_cap, work_used;
} RcCopy;

static int64_t rc_copy_slot(RcCopy *c, void *p) {
    uint64_t h = ((uint64_t)p >> 3) * 0x9E3779B97F4A7C15ULL;
    int64_t i = (int64_t)(h >> 20) & (c->cap - 1);
    while (c->from[i] && c->from[i] != p) i = (i + 1) & (c->cap - 1);
    return i;
}

static void rc_copy_grow(RcCopy *c) {
    void **from = c->from, **to = c->to;
    int64_t cap = c->cap;
    c->cap = cap ? cap * 2 : 64;
    c->from = calloc((size_t)c->cap, sizeof(void *));
    c->to = calloc((size_t)c->cap, sizeof(void *));
    if (!c->from || !c->to) abort();
    for (int64_t i = 0; i < cap; i++) {
        if (from[i]) {
            int64_t j = rc_copy_slot(c, from[i]);
            c->from[j] = from[i];
            c->to[j] = to[i];
        }
    }
    free(from);
    free(to);
}

/* A place in a copy that still holds the original's reference. */
static void rc_copy_later(RcCopy *c, void **place) {
    if (c->work_used == c->work_cap) {
        c->work_cap = c->work_cap ? c->work_cap * 2 : 64;
        c->work = realloc(c->work, (size_t)c->work_cap * sizeof(void **));
        if (!c->work) abort();
    }
    c->work[c->work_used++] = place;
}

/* A local box (kod_local_box): an object whose one reference, in slot 0, is
 * its thread's own. A copy leaves it empty, as it does a weak box, and the
 * boxes it emptied are noted, counted, for kod_sent_box. Bit 21 is never set
 * otherwise on an object that isn't an array, since slot 21 is past the mask. */
#define RC_LOCAL_MASK (RC_BOX_BIT | 1u)
KOD_WDATA static void **rc_sent;
KOD_WDATA static int64_t rc_sent_n, rc_sent_cap;

void kod_local_box(void *p) {
    if (!rc_is_counted(p)) return;
    RcHdr *h = (RcHdr *)p - 1;
    if ((h->info >> 8) != 1u) abort();
    h->info |= RC_BOX_BIT << 8;
}

/* How many boxes the copies since emptied, and the last of them, counted for
 * the caller, which there must be. */
int64_t kod_sent_boxes(void) {
    return W(rc_sent_n);
}

void *kod_sent_box(void) {
    if (W(rc_sent_n) == 0) abort();
    return W(rc_sent)[--W(rc_sent_n)];
}

static void rc_note_sent(void *p) {
    if (W(rc_sent_n) == W(rc_sent_cap)) {
        W(rc_sent_cap) = W(rc_sent_cap) ? W(rc_sent_cap) * 2 : 8;
        W(rc_sent) = realloc(W(rc_sent), (size_t)W(rc_sent_cap) * sizeof(void *));
        if (!W(rc_sent)) abort();
    }
    rc_retain_c(p);
    W(rc_sent)[W(rc_sent_n)++] = p;
}

/* The copy of `p`, counted once more; its references still the original's,
 * each place noted to be copied in turn. */
static void *rc_copy_ref(RcCopy *c, void *p) {
    if (!rc_is_counted(p)) return p;
    if ((c->used + 1) * 3 > c->cap * 2) rc_copy_grow(c);
    int64_t at = rc_copy_slot(c, p);
    if (c->from[at]) {
        rc_retain_c(c->to[at]);
        return c->to[at];
    }
    RcHdr *h = (RcHdr *)p - 1;
    int64_t payload = rc_class_size((int)(h->info & RC_CLASS_MASK)) - 8;
    uint32_t mask = h->info >> 8;
    void **q = (void **)rc_alloc_raw(payload, mask);
    memcpy(q, p, (size_t)payload);
    c->from[at] = p;
    c->to[at] = q;
    c->used++;
    if (mask == RC_BOX_BIT) {
        *q = NULL;
    } else if (mask == RC_LOCAL_MASK) {
        if (*q) rc_note_sent(p);
        *q = NULL;
    } else if (mask == 0 && payload >= 16 && (char *)q[0] == (char *)p + 16) {
        /* A str or bytes: { buf, len } with the bytes after it in the block
         * (kod_rt.h, kod_str_new). */
        q[0] = (char *)q + 16;
    } else if (mask & (1u << 22) && !(mask & RC_BIG_BIT)) {
        /* An array: { ptr, len, cap }. Its buffer has one owner, so it is
         * copied here, its elements after it. */
        void **buf = (void **)q[0];
        if (rc_is_counted(buf)) {
            RcHdr *bh = (RcHdr *)buf - 1;
            int64_t bytes = rc_class_size((int)(bh->info & RC_CLASS_MASK)) - 8;
            void **nb = (void **)rc_alloc_raw(bytes, bh->info >> 8);
            memcpy(nb, buf, (size_t)bytes);
            q[0] = nb;
            if (mask & (1u << 21)) {
                int64_t n = (int64_t)q[1];
                for (int64_t i = 0; i < n; i++) rc_copy_later(c, &nb[i]);
            }
        }
    } else if (mask & RC_BIG_BIT) {
        const int64_t *desc = *(const int64_t **)((char *)h + payload);
        for (int64_t w = 0; w < desc[0]; w++) {
            for (uint64_t bits = (uint64_t)desc[w + 1]; bits; bits &= bits - 1) {
                rc_copy_later(c, &q[w * 64 + __builtin_ctzll(bits)]);
            }
        }
    } else {
        for (uint32_t m = mask & RC_SLOTS; m; m &= m - 1) rc_copy_later(c, &q[__builtin_ctz(m)]);
    }
    return q;
}

int64_t kod_send_copy(void *root) {
    RcCopy c = {0};
    void *out = rc_copy_ref(&c, root);
    while (c.work_used > 0) {
        void **place = c.work[--c.work_used];
        *place = rc_copy_ref(&c, *place);
    }
    free(c.from);
    free(c.to);
    free(c.work);
    return (int64_t)out;
}

/* What kod_send_copy made, taken over by the thread it was sent to. */
void *kod_send_adopt(int64_t root) {
    return (void *)root;
}
