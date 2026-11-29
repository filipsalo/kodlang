/* The switches behind stdlib/tasks.kod (docs/tasks.md): each task runs on a
 * stack of its own (mapped there), and a switch saves the registers a call
 * keeps and loads another task's; and the ticker thread that has a busy task
 * give way. What the scheduler waits on, and which task runs next, is the
 * Kod side's. */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "kod_wdata.h"

/* Saved registers: x19..x28, fp, lr, sp, d8..d15; and the innermost catch. */
#define KOD_TASK_CTX_WORDS 22

int64_t kod_task_ctx_new(void) {
    return (int64_t)calloc(KOD_TASK_CTX_WORDS, 8);
}

void kod_task_ctx_free(int64_t ctx) {
    free((void *)ctx);
}

/* Where a new task starts: it runs the task through the scheduler's entry for
 * a task's first turn (stdlib/tasks.kod), which switches away for good. The
 * frame chain ends there (fp 0), so a backtrace stops at the task's first
 * call. */
__attribute__((naked)) static void kod_task_entry(void) {
    __asm__(
        "mov fp, #0\n"
        "mov lr, #0\n"
        "bl \"$tasks$_run_current\"\n"
        "brk #1\n");
}

/* Makes `ctx` start kod_task_entry on a stack whose top is `top`. */
void kod_task_ctx_init(int64_t ctx, int64_t top) {
    uint64_t *c = (uint64_t *)ctx;
    c[10] = 0;
    c[11] = (uint64_t)kod_task_entry;
    c[12] = (uint64_t)top;
}

/* Saves this task's registers (and its innermost catch, runtime.c) in `from`
 * and goes on as the task
 * saved in `to`, returning where that one last called this (or into its
 * entry). */
__attribute__((naked)) void kod_task_switch(int64_t from, int64_t to) {
    __asm__(
        "stp x19, x20, [x0, #0]\n"
        "stp x21, x22, [x0, #16]\n"
        "stp x23, x24, [x0, #32]\n"
        "stp x25, x26, [x0, #48]\n"
        "stp x27, x28, [x0, #64]\n"
        "stp fp, lr, [x0, #80]\n"
        "mov x9, sp\n"
        "str x9, [x0, #96]\n"
        "stp d8, d9, [x0, #104]\n"
        "stp d10, d11, [x0, #120]\n"
        "stp d12, d13, [x0, #136]\n"
        "stp d14, d15, [x0, #152]\n"
        KOD_WADDR("x9", "x10", "_kod_catch_top")
        "ldr x10, [x9]\n"
        "str x10, [x0, #168]\n"
        "ldr x10, [x1, #168]\n"
        "str x10, [x9]\n"
        "ldp x19, x20, [x1, #0]\n"
        "ldp x21, x22, [x1, #16]\n"
        "ldp x23, x24, [x1, #32]\n"
        "ldp x25, x26, [x1, #48]\n"
        "ldp x27, x28, [x1, #64]\n"
        "ldp fp, lr, [x1, #80]\n"
        "ldr x9, [x1, #96]\n"
        "mov sp, x9\n"
        "ldp d8, d9, [x1, #104]\n"
        "ldp d10, d11, [x1, #120]\n"
        "ldp d12, d13, [x1, #136]\n"
        "ldp d14, d15, [x1, #152]\n"
        "ret\n");
}

/* The task scheduler's wait (stdlib/tasks.kod), which kod_wait_event calls
 * once a task has been started. */
extern int64_t (*kod_wait_hook)(int64_t ident, int64_t filter, int64_t data);
extern int64_t kod_tasks_wait_event(int64_t ident, int64_t filter, int64_t data) __asm__("$tasks$_wait_event");

/* After a panic's backtrace, where the running task was spawned. */
extern void (*kod_backtrace_hook)(void);
extern void kod_tasks_print_spawn_trace(void) __asm__("$tasks$_print_spawn_trace");

/* A module variable another task is initializing (runtime.c, kod_var_busy). */
extern int64_t kod_task_now;
extern void (*kod_var_wait_hook)(int64_t cell);
extern void (*kod_var_wake_hook)(int64_t cell);
extern void kod_tasks_wait_var(int64_t cell) __asm__("$tasks$_wait_var");
extern void kod_tasks_wake_var(int64_t cell) __asm__("$tasks$_wake_var");

/* A caught panic abandons a function that has spawned tasks. */
extern void (*kod_unwind_group_hook)(void *group);
extern void kod_tasks_unwind_group(void *group) __asm__("$tasks$_unwind_group");

/* A descriptor is about to be closed (runtime.c). */
extern void (*kod_close_hook)(int64_t fd);
extern void kod_tasks_closing(int64_t fd) __asm__("$tasks$_closing");

static void kod_preempt_start(void);

/* A loop's check found it time to give way (runtime.c, kod_poll_stub). */
extern void (*kod_poll_hook)(void);
extern void kod_tasks_poll_due(void) __asm__("$tasks$_poll_due");

void kod_task_hook(void) {
    kod_preempt_start();
    kod_poll_hook = kod_tasks_poll_due;
    kod_unwind_group_hook = kod_tasks_unwind_group;
    kod_wait_hook = kod_tasks_wait_event;
    kod_close_hook = kod_tasks_closing;
    kod_backtrace_hook = kod_tasks_print_spawn_trace;
    kod_var_wait_hook = kod_tasks_wait_var;
    kod_var_wake_hook = kod_tasks_wake_var;
}

/* The task about to run, by its stack (0 for the program's first). */
void kod_task_set_now(int64_t stack) {
    W(kod_task_now) = stack;
}

/* Preemption (docs/tasks.md#preemption). Every 10 ms a ticker thread marks
 * each thread running Kod due and sets bit 0 of kod_poll_flag, which each loop
 * iteration and function call checks, for KOD_TICK_US: the check calls
 * kod_poll_stub (runtime.c), which has the task give way if its thread is due,
 * and clears the mark. A thread that didn't come to a check in that time (it
 * was in a system call, or the system didn't run it) gives way at the next. */
#define KOD_PREEMPT_US 10000
#define KOD_TICK_US 100
#define KOD_MAX_WORKERS 256

extern int64_t kod_poll_flag;
extern KodPoll kod_poll;

/* Where each thread's mark is: thread 0's where the image has it, a worker's
 * in its copy of the section (kod_worker_thread). */
static int64_t *_Atomic kod_tick_marks[KOD_MAX_WORKERS + 1];

static void *kod_ticker(void *arg) {
    (void)arg;
    for (;;) {
        usleep(KOD_PREEMPT_US);
        for (int i = 0; i <= KOD_MAX_WORKERS; i++) {
            int64_t *mark = atomic_load_explicit(&kod_tick_marks[i], memory_order_relaxed);
            if (!mark) continue;
            *(volatile int64_t *)mark = 1;
        }
        __atomic_fetch_or(&kod_poll_flag, 1, __ATOMIC_RELEASE);
        usleep(KOD_TICK_US);
        __atomic_fetch_and(&kod_poll_flag, ~(int64_t)1, __ATOMIC_RELAXED);
    }
    return NULL;
}

/* A child made by fork has no ticker: its loops go on undisturbed. */
static void kod_preempt_forked(void) {
    __atomic_fetch_and(&kod_poll_flag, ~(int64_t)1, __ATOMIC_RELAXED);
}

static void kod_preempt_begin(void) {
    atomic_store(&kod_tick_marks[0], &kod_poll.due);
    pthread_atfork(NULL, NULL, kod_preempt_forked);
    pthread_t ticker;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&ticker, &attr, kod_ticker, NULL);
    pthread_attr_destroy(&attr);
}

/* One ticker for all the threads. */
static void kod_preempt_start(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, kod_preempt_begin);
}

/* Workers (docs/concurrency.md, step 2): threads with their own copy of
 * __DATA,__kod_wdata, each running its own tasks. Threads are numbered: 0 is
 * the program's first, 1 to kod_workers the workers. Each has an inbox, which
 * other threads put messages in, and a pipe they write a byte to so that its
 * scheduler wakes (stdlib/tasks.kod, _dispatch). */
#include <fcntl.h>
#include <string.h>
#include <sys/sysctl.h>

extern char kod_wdata_start __asm__("section$start$__DATA$__kod_wdata");
extern char kod_wdata_end __asm__("section$end$__DATA$__kod_wdata");
extern void *rc_free_lists[128];
extern uint64_t kod_rkey;

/* The section as it was before main, which each worker starts from. */
static char *kod_wdata_template;

/* A child made by fork once the workers have started has none of their
 * threads: its calls run on its own thread (stdlib/tasks.kod, _on_worker).
 * One made before starts workers of its own. */
static int kod_workers_started = 0;
static int kod_workers_forked = 0;

static void kod_workers_fork_child(void) {
    if (kod_workers_started) kod_workers_forked = 1;
}

__attribute__((constructor)) static void kod_wdata_keep(void) {
    pthread_atfork(NULL, NULL, kod_workers_fork_child);
    size_t n = (size_t)(&kod_wdata_end - &kod_wdata_start);
    kod_wdata_template = malloc(n ? n : 1);
    if (!kod_wdata_template) abort();
    memcpy(kod_wdata_template, &kod_wdata_start, n);
}

typedef struct KodMsg {
    struct KodMsg *next;
    int64_t kind, id, root, from;
} KodMsg;

typedef struct {
    pthread_mutex_t lock;
    KodMsg *head, *tail;
    int wake[2];
    /* How many calls it is running, for kod_worker_pick. */
    _Atomic int64_t load;
    /* How many messages wait, which its thread reads without a call; and
     * whether it is asleep, so that a message must wake it through the pipe.
     * Both sequentially consistent: a poster adds and then looks at `asleep`,
     * the thread sets `asleep` and then looks again, so one of them sees the
     * other (kod_inbox_sleep). */
    _Atomic int64_t queued;
    _Atomic int64_t asleep;
} KodInbox;

static KodInbox kod_inboxes[KOD_MAX_WORKERS + 1];
static int64_t kod_workers;
static pthread_once_t kod_workers_once = PTHREAD_ONCE_INIT;

/* This thread's number. */
KOD_WDATA int64_t kod_thread_number = 0;

extern void kod_tasks_worker_main(int64_t number) __asm__("$tasks$_worker_main");

static void *kod_worker_thread(void *arg) {
    int64_t number = (int64_t)arg;
    size_t n = (size_t)(&kod_wdata_end - &kod_wdata_start);
    char *mine = malloc(n ? n : 1);
    if (!mine) abort();
    memcpy(mine, kod_wdata_template, n);
    int64_t bias = mine - &kod_wdata_start;
    pthread_setspecific((pthread_key_t)kod_wkey, (void *)bias);
    pthread_setspecific((pthread_key_t)kod_rkey, (char *)rc_free_lists + bias);
    W(kod_thread_number) = number;
    atomic_store(&kod_tick_marks[number], &W(kod_poll).due);
    kod_tasks_worker_main(number);
    return NULL;
}

static void kod_inbox_init(int64_t number) {
    KodInbox *box = &kod_inboxes[number];
    pthread_mutex_init(&box->lock, NULL);
    if (pipe(box->wake) != 0) abort();
    fcntl(box->wake[0], F_SETFD, FD_CLOEXEC);
    fcntl(box->wake[1], F_SETFD, FD_CLOEXEC);
    fcntl(box->wake[0], F_SETFL, O_NONBLOCK);
    fcntl(box->wake[1], F_SETFL, O_NONBLOCK);
}

/* How many cores the machine has running, at least 1 (tasks.cores). */
int64_t kod_cores(void) {
    int cores = 0;
    size_t len = sizeof(cores);
    if (sysctlbyname("hw.activecpu", &cores, &len, NULL, 0) != 0 || cores < 1) cores = 1;
    return cores;
}

static void kod_workers_begin(void) {
    int64_t n = -1;
    const char *env = getenv("KOD_WORKERS");
    if (env && *env) n = atoll(env);
    if (n < 0 || (n == 0 && strcmp(env, "0") != 0)) n = kod_cores();
    if (n > KOD_MAX_WORKERS) n = KOD_MAX_WORKERS;
    kod_workers_started = 1;
    for (int64_t i = 0; i <= n; i++) kod_inbox_init(i);
    kod_workers = n;
    for (int64_t i = 1; i <= n; i++) {
        pthread_t t;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        /* As much as the program's first thread has. */
        pthread_attr_setstacksize(&attr, 8 << 20);
        if (pthread_create(&t, &attr, kod_worker_thread, (void *)i) != 0) abort();
        pthread_attr_destroy(&attr);
    }
}

/* Starts the workers, the first time: how many there are, 0 when the calls
 * are to run where they are sent from (KOD_WORKERS=0, or after fork). */
int64_t kod_workers_start(void) {
    if (kod_workers_forked) return 0;
    pthread_once(&kod_workers_once, kod_workers_begin);
    return kod_workers;
}

int64_t kod_thread_now(void) {
    return W(kod_thread_number);
}

/* The descriptor thread `number`'s scheduler waits on for its inbox. */
int64_t kod_inbox_fd(int64_t number) {
    return kod_inboxes[number].wake[0];
}

/* Puts a message in thread `to`'s inbox, and wakes it. */
void kod_inbox_post(int64_t to, int64_t kind, int64_t id, int64_t root, int64_t from) {
    KodMsg *m = malloc(sizeof(KodMsg));
    if (!m) abort();
    m->next = NULL;
    m->kind = kind;
    m->id = id;
    m->root = root;
    m->from = from;
    KodInbox *box = &kod_inboxes[to];
    pthread_mutex_lock(&box->lock);
    if (box->tail) {
        box->tail->next = m;
    } else {
        box->head = m;
    }
    box->tail = m;
    pthread_mutex_unlock(&box->lock);
    atomic_fetch_add(&box->queued, 1);
    if (atomic_load(&box->asleep)) {
        /* A full pipe has wakings in it already. */
        char byte = 1;
        ssize_t r = write(box->wake[1], &byte, 1);
        (void)r;
    }
}

/* How many messages wait in thread `number`'s inbox. */
int64_t kod_inbox_queued(int64_t number) {
    return atomic_load(&kod_inboxes[number].queued);
}

/* Thread `number` is about to sleep until its pipe wakes it (on 1), or is
 * awake (0): how many messages wait, which it reads instead of sleeping when
 * there are any. */
int64_t kod_inbox_sleep(int64_t number, int64_t on) {
    atomic_store(&kod_inboxes[number].asleep, on);
    return atomic_load(&kod_inboxes[number].queued);
}

/* Takes the oldest message from thread `number`'s inbox into the four words
 * at `out` (kind, id, root, from): 1, or 0 when there is none. */
int64_t kod_inbox_take(int64_t number, int64_t *out) {
    KodInbox *box = &kod_inboxes[number];
    pthread_mutex_lock(&box->lock);
    KodMsg *m = box->head;
    if (m) {
        box->head = m->next;
        if (!box->head) box->tail = NULL;
    }
    pthread_mutex_unlock(&box->lock);
    if (!m) return 0;
    atomic_fetch_sub(&box->queued, 1);
    out[0] = m->kind;
    out[1] = m->id;
    out[2] = m->root;
    out[3] = m->from;
    free(m);
    return 1;
}

/* The worker running the fewest calls, which is given one more. */
int64_t kod_worker_pick(void) {
    int64_t best = 1;
    int64_t least = INT64_MAX;
    for (int64_t i = 1; i <= kod_workers; i++) {
        int64_t load = atomic_load(&kod_inboxes[i].load);
        if (load < least) {
            least = load;
            best = i;
        }
    }
    atomic_fetch_add(&kod_inboxes[best].load, 1);
    return best;
}

void kod_worker_done(int64_t number) {
    atomic_fetch_sub(&kod_inboxes[number].load, 1);
}
