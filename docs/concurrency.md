---
icon: lucide/git-fork
---

# Concurrency (design)

Status: step 1 is built: `spawn`,
`Task[T]` and `wait()`, a function waiting for its tasks, channels and
`for v in ch`, tasks waiting for I/O, cancellation, `select`, generators, the
helpers, HTTP and TLS in tasks with a server, backtraces that say where a
task was spawned, module variables initialized once across tasks, and
preemption ([Tasks](tasks.md) describes what works); step 2,
workers on several cores, is being built. It describes what Kod would add for doing several things at
once, in two steps, and what it promises now so that those
steps stay possible. The building blocks are Go's (tasks, channels, `select`),
used in a structured way (a task belongs to the function that starts it), on
one thread: Kod doesn't share memory between threads.

## What it is for

Programs that wait: an HTTP server answering several clients, a client
fetching several URLs at once, a language server that stays responsive while
it checks a file, a tool that runs subprocesses and reads their output as it
comes. These need **concurrency**: many things in progress, each spending most
of its time waiting for I/O.

Using several cores for one computation, **parallelism**, is a second and
smaller need. Today processes cover it: `kod test` and the test runner run
files in parallel, and `testing.run` forks.

Not a goal: threads sharing objects, locks around shared data, or an `async`
keyword.

## What the runtime decides already

Four facts of today's runtime rule out the usual answer, threads that share
memory:

- **A count that reaches zero frees the object at once.** If threads shared
  objects, one could read a reference out of a field while another stores
  over it and releases the old object, freeing it before the reader retains
  it: a use-after-free from ordinary code, which Kod has none of outside
  `unsafe`. Copy-on-write has the same gap: an array whose count is 1, in a
  field two threads reach, is changed in place while the other reads it. Go
  is spared this because its garbage collector frees nothing still
  reachable. Atomic counts don't close the gap, and they are not the cost
  they are often said to be: with `stadd` and `ldaddal` they measured 0%
  compiling `codegen.kod`, +1% on trees and +2% on words (cycles,
  2026-11-23), as long as one core owns each object. An object many cores
  retain at once would move its count's cache line between them on every
  retain and release.
- **The allocator's free lists were one global** (`rc_free_lists` in
  `stdlib/rc.c`, now one per thread), and the stdlib keeps state in module variables
  (`posix._read_buf`, `time._ts`, `testing`'s counters).
- **Arrays, `Map`s and plain structs are values** with copy-on-write: one can
  be handed to other code without being shared.
- **`shared struct` marks every type that is shared by reference**, so the
  compiler can tell a value that holds one from one that doesn't.

The first two say: never let two threads reach one object. The last two say
Kod is well placed to live with that.

## Step 1: tasks on one thread

A **task** is a call running on a stack of its own. All tasks run on the
program's one thread, one at a time; a task runs until it would wait, then the
next ready one runs. Nothing is shared between threads, so there are no data
races, and reference counts, the allocator and module variables stay as they
are.

The building blocks are Go's: tasks, channels, `select`. How they are used is
structured, as in Kotlin, Swift and Trio: a task belongs to the function that
started it, gives back its result, and is cancelled when that function gives
up on it. That takes the place of Go's `WaitGroup`, `errgroup` and `Context`,
and no task is left running by mistake.

### `spawn`, and a task's result

<!-- no-check -->
```kod
let user = spawn fetch_user(id)          // Task[User or Error]
let orders = spawn fetch_orders(id)
show(try user.wait(), try orders.wait())
```

`spawn` takes a call: the function and its arguments are evaluated where it
is, and the call then runs as a new task. It gives a `Task[T]`, `T` the call's
result, and `wait()` gives that result once the task has ended, so `try`,
`must` and `? or default` work on it as on the call. A call that gives back
`none` can be spawned as a statement; one that gives back a value has its
task kept, as any value must be (`let _t = spawn f()` to drop it on purpose).

### Tasks belong to the function that starts them

A function doesn't return while a task it spawned is running: at its end it
waits for each one it hasn't waited for. When the function returns an error,
by `throw` or a `try` that passes one up, the tasks it hasn't waited for are
**cancelled** first; a plain `return` just waits, so that `spawn log(x)` before
one still logs. A cancelled task carries on until it next waits, and that wait
gives up: one that can fail gives an `IoError` of kind `.Cancelled`, which
`try` passes up as any error, so it ends; a sleep ends, a `receive` gives
`none`, a `send` isn't made; `wait()` and `give_way()` go on, as they can't
fail. What such a task gave back is dropped.

It is the function a task belongs to, not the block it was spawned in: a
loop that spawns a task each time leaves them running until the function
ends, unless it waits for them. That is simpler to follow than a wait at the
end of every block (as Kotlin's `coroutineScope` has).

<!-- no-check -->
```kod
func dashboard(anon id: int64) -> Page or Error {
    let user = spawn fetch_user(id)
    let orders = spawn fetch_orders(id)
    return Page(user: try user.wait(), orders: try orders.wait())
}   // when fetch_user fails, fetch_orders is cancelled, not left running
```

A `Task` can be kept, returned or stored like any value: the function that
spawned it has waited for it by the time it returns, so a `Task` that has
left that function holds a result, and nothing needs checking.

A task that should outlive its function, such as a server's connection
handler, is started with `spawn detached`: it gives no `Task`, nothing waits
for it, and it runs until its call returns or the program ends.

<!-- no-check -->
```kod
for true {
    let conn = try listener.accept()
    spawn detached serve(conn)
}
```

`main` is a function like any other: it waits for its tasks before the
program ends; detached ones end with the program.

### Timeouts

`tasks.within(d, f)` runs `f` as a task and gives back what it gives back, or
an `IoError` of kind `.TimedOut` after `d`, when it cancels `f` and so the
tasks `f` started:

<!-- no-check -->
```kod
let page = try tasks.within(Duration(seconds: 5), func() -> Page or Error {
    return dashboard(id)
})
```

### Channels

`Channel[T]` is `tasks.Channel[T]`, as `Task[T]` is `tasks.Task[T]`: the
scheduler they call can't move into the builtins, whose module would then
have variables, which stops the compiler inlining any builtin into other
modules. `for v in ch` is the language's, as `chan` is Go's.

<!-- no-check -->
```kod
let jobs = Channel[str]()                 // unbuffered: a send waits for a receive
let results = Channel[int64](capacity: 8) // buffered: a send waits only when full
jobs.send("a.txt")
let n = results.receive()                 // int64?: none once closed and drained
jobs.close()
for job in jobs {                         // receives until the channel is closed
    work(job)
}
```

A channel carries any value, shared structs included: everything is on one
thread. Sending on a closed channel, or closing one twice, panics, as in Go.
A wait on a channel is a wait like any other: cancelling a task that waits in
`send` or `receive` ends that wait with `.Cancelled`.

### `select`

Waiting on whichever of several channel operations is ready first needs
syntax, and takes the shape of `match`:

<!-- no-check -->
```kod
select {
    receive(results) is r -> total += r
    send(jobs, next) -> sent += 1
    after(Duration(seconds: 5)) -> throw Timeout()
    else -> idle()
}
```

`receive(ch) is v` binds what was received (and takes the arm with `none` once
the channel is closed), `send(ch, v)` takes the arm once the value is taken,
`after(d)` once `d` has passed, and `else` at once when no other is ready.
When several are ready, one is picked at random, as in Go, so none starves.

### Generators

A function with `yield` in it is a generator: it gives back a `Channel[T]`,
and calling it starts its body as a task, which each `yield v` sends `v` on:

<!-- no-check -->
```kod
func lines(anon r: Reader) -> Channel[str] {
    for not r.at_end() {
        yield r.read_line()
    }
}

for line in lines(conn) {
    handle(line)
}
```

The channel is unbuffered, so the body runs only as far ahead as the reader
reads, and it is closed when the body ends. The task belongs to the caller,
not to the generator, which returns at once: a caller that stops reading
early cancels it when it returns, as with any task. `yield` is allowed only
in a function that gives back a `Channel`, and a generator's `return` takes
no value.

As built, the body's task belongs to no function, and ends once nothing holds
the channel: its hold on the channel is weak, so a reader that lets go of it
early frees it, and the body's next `yield` finds it gone and ends the body.
One already waiting in a `yield` ends when the next generator starts, which
wakes those whose channel is gone. Belonging to the caller instead would
cancel the body where the caller returns, which goes wrong for a function
that hands a generator's channel on to its own caller.

### Actors

A task that owns some state and serves messages needs nothing new; an enum
with payloads says what it can be asked:

<!-- no-check -->
```kod
type Msg = enum {
    Add(n: int64)
    Total(reply: Channel[int64])
}

func counter(anon inbox: Channel[Msg]) -> none {
    mut n = 0
    for msg in inbox {
        match msg {
            .Add(k) -> n += k
            .Total(reply) -> reply.send(n)
        }
    }
}
```

Only `counter` touches `n`, so nothing guards it.

### Helpers

In `tasks`, written with the above:

- `tasks.all(fs)` runs calls together and gives back their results in order,
  or the first error, cancelling the rest;
- `tasks.first(fs)` gives back the first to succeed and cancels the others;
- `xs.map_concurrently(f, limit: n)` maps over an array with at most `n`
  calls running at once;
- `tasks.Mutex`, for logic that holds a value across a wait (below);
- `tasks.give_way()` lets the other tasks run.

Outside tasks nothing changes: a program that never spawns one runs exactly
as today.

### When a task gives way

At the points where it would wait:

- reading or writing a descriptor that isn't ready (`posix.Fd`, `tcp`,
  `tls`, and so `http`, `stream` and `jsonrpc` above them), accepting,
  connecting;
- waiting for a child process (`process.Child.wait`);
- sleeping (`time.sleep`), sending, receiving, `select`, waiting for a
  task (`wait()`, and the wait at a function's end);
- `tasks.give_way()`.

These are also where cancellation reaches a task.

A task that runs long without waiting is preempted (below).
Waiting works the same through every layer, because the stack is the task's
own: when C code calls back into Kod and the callback has to wait, it gives
way with the C frames still on the task's stack, and carries on when what it
waits for comes. Stackless designs (`async`/`await`)
cannot do that, and would also split every function into the kinds that may
wait and those that may not.

When no task can run and none waits for anything that can come (a
descriptor, a timer, a child), the program panics with
`all tasks are asleep: deadlock`, as Go does, instead of hanging.

### Preemption

A task that runs long without waiting is also made to give way, as in Go, so
one busy loop can't keep the others waiting. The compiler puts a check at the
top of every loop iteration: a load from a **polling page**, the JVM's way,
with no branch. While more than one task is ready, a timer makes that page
unreadable every 10 ms; the next check then faults, and the fault handler
sends the task into the scheduler from there. The point is a known one, the
top of a loop: no reference count is half changed, and a stub that keeps
every register makes the switch, so the loop goes on as it was once the task
runs again. The handler tells the page from a real fault by its address, and
makes it readable again.

Measured on the benchmarks (cycles, 2026-11-23; the experiment is kept out of
the tree), against no check, and against a flag that each iteration loads
and branches on:

| check at each loop iteration | qsort | sieve | loop | words | trees | fib |
|---|---|---|---|---|---|---|
| load a flag, branch if set | +17% | +11% | +5% | 0% | 0% | +1% |
| load from the polling page | 0% | +9% | 0% | 0% | 0% | +2% |
| as built (2026-11-24) | +16% | +10% | 0% | 0% | 0% | 0% |
| as built, a local's copy-on-write check hoisted | +16% | +8% | 0% | 0% | 0% | 0% |

The branch is what costs, in tight loops. The experiment left out what the
check must stop the optimiser doing: reusing after the check a value loaded
from the heap before it, or hoisting a heap load out of the loop, or a loop's
copy-on-write check, since at the check another task may change (or free)
what was loaded, or take a reference to the array. As built, the check is
opaque to load reuse, and a loop with one isn't hoisted from: qsort's inner
loops load `self.xs`'s buffer and length again after each check (+8%) and on
each iteration (+8% more): `self` is a shared struct, so that is the price
of reading what another task may have stored. A loop's copy-on-write check on
a local's array is still hoisted, since no other task can reach the frame or
take an array a local holds alone (sieve: +10% to +8%); one on a field isn't.
What is left of sieve's cost is the check's own load, in a loop of a few
instructions. The compiler, with the check in its own loops, is about 1%
slower, within the noise. Loads, unlike the copy-on-write check, aren't told
apart by where they come from: a slot may hold a shared struct as well as an
array, and the passes that would reuse or hoist them see no types.

As built until 2026-11-27, every 10 ms a thread made the page unreadable once
a program had started a task; the fault handler made it readable again and
sent the task to a stub that saves every register a call may change, calls
`give_way`, and goes on past the load. No check is put in the scheduler
(`tasks`), the builtins it uses, or the backtrace printer, which a switch
mustn't land in.

A [simulation](simulation.md) needs more: to preempt a task at a check the
seed picks, the same one each time, it must count the checks, which a fault
on each would make take microseconds apiece. So the check became a flag
after all: a load, and a branch to a call out of line, after the function's
`ret`, which isn't taken until the flag is set. The call goes to a stub that
changes nothing a value may be in, so the passes see the check as before:
text that may change memory and names no register. The thread sets the flag
every 10 ms, and outside a simulation the stub has the task give way; a
simulation keeps the flag set and a countdown at what the seed says, so that
every check calls the stub, a few instructions until the countdown is out.
The countdown, and whether the thread simulates, are each thread's own
(step 2, "How it works"). Measured against the
page (best of 7 runs, 2026-11-27):

| check at each loop iteration | qsort | sieve | loop |
|---|---|---|---|
| load a flag, branch out of line if set | 0% | +1.5% | +1% |

The branch, measured at +11% to +17% on 2026-11-23, was then in the loop's
straight line; out of line, the branch not taken costs next to nothing.
Under a simulation, a TLS connection writing and reading 300 KB at once
takes 20 ms a seed on average against 13 ms without preemption; a seed that
preempts every few checks switches tasks hundreds of thousands of times, so
a preemption looks for I/O that has come (a system call per descriptor) only
one time in 16.
Once the snapshot that builds the compiler's own modules had the flag too,
the page and its fault handler went.

Counting alone rarely finds a race whose window is a few checks among
hundreds of thousands, such as a writer preempted between queueing records
and sending them (a TLS bug, put back on purpose: 0 of 200 seeds). Three
things find it, in 55 of 200 seeds (the count moves a little as code changes where seeds preempt):

- A store to a `shared struct`'s field or a module-level variable sets a
  word to the struct's address (`adrp`, `str`: no branch; for a variable,
  an address outside the counted heap); the next check that finds it set
  clears it and, if another task can reach the struct, counts a second,
  short countdown down. Modules are compiled apart, so which structs other
  tasks reach is known only at run time: under a simulation, `spawn` marks
  what the new task's body refers to, and all it refers to in turn, in a
  byte map beside the counted heap (one byte for 16 bytes, address space
  reserved per run), and so does a channel's send for the value sent. Marks
  stay when an object is freed, so the walk always looks into the object
  it starts from, which may be new in a marked one's memory. The preemption is at the check, never between the store and the
  next one, so the simulation interleaves only as a real run could.
- Under half the seeds tasks run by priority (PCT): the highest ready one,
  a preempted one dropping below the rest, so that a writer can run on while
  a reader that is ready waits, as on a busy machine.
- Every switch looks for I/O that has come (one `poll(2)` for all of a run's
  descriptors), as the kernel would have woken those tasks meanwhile.

Without the store bias, or without priorities, none of the 200 seeds found
it. While every shared struct's stores counted, 32 did: stores to ones no
other task sees, such as a byte buffer's, diluted the bias, half of a run's
stores. A mark stays on a freed object's bytes until the run ends, so a new
object there counts too; clearing it on reuse, a branch in every
allocation, found 56 seeds instead of 54, so it isn't done.

Outside a simulation the store's word costs little: with the address of
the struct, which takes a load when it isn't in a register, the compiler
takes 367 ms against 365 with a constant, and a loop storing to a shared
struct's fields 200 million times is within the noise. A TLS hunt takes
6.3 s for 200 seeds, against 4.2 s before any of this.

The check is in every loop of every program, since a module is compiled
without knowing whether the program starts tasks; a program that never does
pays for it too, and it is the one thing step 1 costs such a program. Code
that loops by recursion, without a loop, needs the check at function entry
as well: measured on top of the loop checks, fib +1%, trees +1%, the compiler
+1%, the rest 0%, and built.

### The runtime

- **A task's stack** is reserved with `mmap` (8 MB of address space, as the
  main thread has, with a guard page below it). Pages are committed as they
  are touched, so a task that uses 20 KB costs 20 KB, and thousands fit, the
  way Go's small growing stacks do. Overflowing hits the guard page, as on
  the main stack.
- **Switching** saves the registers a call keeps (`x19`–`x28`, `fp`, `lr`,
  `sp`, `d8`–`d15`) and loads the next task's: a few dozen instructions in a
  naked function in the runtime, like the reference-count stubs.
- **The scheduler** keeps a queue of ready tasks. When it is empty it waits
  in `kevent` for whatever the waiting tasks wait on: a descriptor to become
  readable or writable, a timer, a child process to exit
  (`EVFILT_READ`/`WRITE`/`TIMER`/`PROC`).
- **Descriptors** a task uses are set non-blocking; a read that would block
  (`EAGAIN`) registers with `kevent` and gives way. While no task has been
  started the calls block as today; checking which applies is one load and
  branch per call.
- **`spawn`** compiles to a closure over the evaluated arguments, handed to the
  runtime with a fresh stack; the task ends when the call returns, and keeps
  what it gave back for `wait()`.
- **Belonging to a function**: a function that spawns gets a list of its
  tasks in its frame, and its exits (each `return`, and the paths `throw` and
  `try` take) wait for the list, cancelling first when the exit is early.
  Cancelling sets a flag on the task and wakes it if it waits; each wait
  point checks the flag. A function that spawns nothing pays nothing.
- **Backtraces** walk the frame chain of the task that panicked, which ends
  at its entry function. A panic ends the program, as now (and as in Go),
  wherever it happens, unless it is [caught](panics.md).
- **Module variables**: a lazy initializer may now give way halfway (it reads
  a file, say). Another task that reads the variable meanwhile waits for it,
  instead of starting a second initialization.

### Limits of step 1

- **One core.** Tasks interleave; they don't run at the same time. Step 2 is
  the way to several cores.
- **DNS**: `getaddrinfo` has no non-blocking form here, so a lookup holds up
  every task until it returns. Later, a C helper thread could make the call
  and wake the task; it touches no Kod object, so it needs no changes to
  reference counting.
- **Regular files** are always "ready" to `kevent`; reading a large file
  blocks the thread while it does, which is short.
- **Interleaving still happens** where a task gives way: code that checks a
  shared value, waits, then acts on it can see it change in between. No data
  races, but logic races are still possible, as in Go; `tasks.Mutex` covers
  the cases that hold a value across a wait.

## Step 2: workers that share nothing

Here Kod departs from Go. Go runs goroutines on every core over one shared
heap. For Kod that would take one of three things: data races that may
free memory still in use, which gives up memory safety in racy programs (as
C++ and Swift 5 do); a compile-time proof that there are none (Swift 6's
actors and `Sendable`, Rust's `Send` and `Sync`), the largest language
change of the three; or frees delayed until every thread has moved on, with
each read of a shared field retaining through an increment-if-not-zero, a
cost on every such read. None is worth it yet, so Kod doesn't share memory
between threads.

Instead a **worker** is a thread with its own module variables, free lists
and scheduler, running tasks of its own. What goes from one worker to
another is copied: no object is ever reachable from two threads, so
reference counts stay plain adds, and a program without `unsafe` still has
no use-after-free. This is the model of Erlang processes and Dart isolates.

### `spawn worker`

<!-- no-check -->
```kod
func count_words(anon text: str) -> int64 { ... }

func main() -> int64 {
    let parts = split_in(must io.read_file("big.txt"), 8)
    mut counting: [Task[int64]] = []
    for part in parts {
        counting += [spawn worker count_words(part)]
    }
    mut total = 0
    for t in counting {
        total += t.wait()
    }
    print(total)
    return 0
}
```

`spawn worker f(args)` is `spawn f(args)` run on another thread. The
arguments are worked out where it is, as for `spawn`, then copied to a
worker, which runs the call as one of its tasks; `wait()` gives a copy of
what it returned. Everything else is as for any task: it belongs to the
function that spawned it, which waits for it at its end and cancels it on an
error exit; `spawn worker detached f(args)` runs until its call returns or
the program ends; a panic in it is the spawning task's, with the worker's
backtrace.

The program has one worker per core (`KOD_WORKERS` sets how many), started
when the first `spawn worker` runs, and the program's first thread is not
one of them: it goes on running the tasks it has. A `spawn worker` gives the
call to the worker running the fewest tasks. A worker's tasks interleave as
the first thread's do, preempted every 10 ms.

### What can be sent

The function must be a named function, not a function value: a closure
would carry what it captured. The arguments and the result must be of a
type that can be copied without changing what the program means:

- `int64`, `float64`, `bool`, `str`, `bytes`, and `none`;
- arrays, `Map`s and `Set`s, tuples, plain structs, enums, optionals and
  unions of such types;
- `T or Error`, whose error is copied as the value it is;
- a `Channel[T]` of such a `T`, which isn't copied: the other thread gets the
  same channel ([below](#channels-between-threads)).

Not a `shared struct`, which is shared by reference, so that a copy would
be a second struct where the program has one; not a function value or an
interface (other than `Error`), which can hold one; not a `Task`. Each of these is a compile error at the `spawn`, naming the type
and the field or element that holds it.

A copy keeps what was shared within the value: an array that holds one
string twice holds one string twice after it. It is a cost paid only for
what is sent, in proportion to its size, about the cost of building the
value in the first place; a large input is better split, or read by the
worker itself.

### What a worker has of its own

- **Module variables**: each worker starts with none worked out, and works
  each out from its initializer when it first reads it. What the first
  thread stored in a `mut` variable isn't seen by a worker, nor the other
  way round. Constants are worked out the same way, and are the same
  everywhere.
- **Its tasks and their stacks**, its own `kqueue`, and its own
  memory for new objects (the counted heap is one range of address space,
  of which each worker takes pieces).
- **What the process has once is shared**, as libc has it: open files and
  their descriptors (a worker can serve a socket the first thread
  accepted, sent as its `int64`), the working directory, environment
  variables, and stdout and stderr, which are written whole by each `print`,
  so lines from different workers don't mix within a line.

### How it works

Every piece of state that a thread needs a copy of, the cells of the module
variables generated code reads and the C runtime's own (free lists, the
innermost `catch`, the running task), is in one section, `__DATA,__kod_wdata`.
The first thread uses the section where the program image has it. A
worker uses a copy of the section as it was before `main` started, at an
offset its thread-local slot holds: a read of a module variable adds that
offset to the cell's address, found with `mrs` from `TPIDRRO_EL0` and one
load, five instructions in all. On the first thread the offset is 0, so it
needs no setting up. This was measured against keeping the offset in a
reserved register (2026-11-28, cycles, best of 8): the slot costs 0% on the
compiler, deflate and the map benchmark, and 0.3 ns a read in a loop that
does nothing but read three module variables (127 → 157 ms for 10⁸
iterations); a reserved x27 cost the compiler 0.7% and deflate 6%,
since every function has one register fewer.
Allocating and freeing, which need only the free lists of all this, find them
through a slot of their own, which holds their address: four instructions
more for each, which made the map benchmark 1.4% more instructions and the
others under 1%, and the cycles of none move past the noise (±2%).

A constant's shared copy (the one an index, `len` or `for` reads, which
saves building the value at each read) is the thread's own as well, except
an array of numbers or bools read by an index or `len`: that read takes no
reference to the array nor to anything counted, and the thread that built
it keeps it unchanged for good, so one pointer serves the process, set by
the first thread to build it and read with a single load. Through the
thread's offset, deflate's tables cost 2% (cycles, gzip and gunzip of a 1 MB
source file); that much is gone with the one pointer.

A copy is made by the sending thread, into its own heap, by the same
description of each object's references that freeing uses
(docs/memory-layout.md), and then handed over: the sender keeps no
reference to it, so the receiver owns all of it, and when it frees it the
memory goes on the receiver's free lists. Strings, vtables and other objects
outside the counted heap are never changed, so they are handed over as they
are.

Each thread that has sent or been sent a call has an inbox: a call to run, a
result, a cancellation, an operation on one of its channels. A message is
counted where its thread reads the count without a system call, so a thread
with nothing else to run looks at the count for 10 µs before it sleeps; only
one that has said it is asleep is woken through a pipe in its `kqueue`. A
result goes to the inbox of the thread that spawned the task, and wakes the
task waiting for it there; an operation on a channel that doesn't wait (a
send with room, a receive with a value there) is made as its message is
read, without a task of its own.

The kqueues are used through `kevent64`, whose `KEVENT_FLAG_IMMEDIATE` finds
that nothing has come in 0.15 µs, where `kevent` takes 12 µs whatever its
timeout (macOS 27, 2026-11-29): a look for I/O that doesn't wait, as a task
that gives way makes, cost that much before. A round trip to a worker went
from 10.8 to 5.5 µs for a call (`spawn worker f(x)` and `wait()`), and from
10.8 to 2.7 µs for a `send` into another thread's channel; the spin costs a
thread 10 µs of CPU each time it runs out of work (1000 calls a millisecond
apart: 0.03 s more CPU than before, in 1.6 s).

Every 10 ms the ticker marks each thread due, in that thread's copy of the
section, and sets the one flag every thread's loops check, as before; it
clears the flag 100 µs later. A check that finds the flag set looks at its own
thread's mark: a thread gives way once per tick, however many threads run,
and one that missed the window (it was in a system call, say) gives way at
the next. While the window is open a thread that has given way pays a call
and a load at each check, 1% of the time.

Under a [simulation](simulation.md) there are no workers: `spawn worker`
runs the call as a task of the simulated program, copying its arguments
and result as a worker would, so that a seed replays the same run. A child
that `fork` made after the workers started has none of their threads, so it
does the same.

### Channels between threads

A `Channel[T]` can be sent when a `T` can: as an argument of `spawn worker`,
inside one, or in what the call gives back. It is the same channel on the
other thread, not a copy of it. A channel stays on the thread that made it,
its home: the values waiting in it and the tasks waiting on it are there.
Elsewhere each `send`, `receive`, `for`, `close`, `send_now` and
`receive_now` is a message to the home thread, which does it in a task of
its own and sends the answer back, the way a `spawn worker` call goes and
comes back. A value goes through as a copy, as an argument does.

So a channel means what it does on one thread: an unbuffered send on a worker
ends once a task, on any thread, has received the value; `close` on any
thread ends every `for` over it once the values left are received; a send on
a closed channel panics in the task that sent; a task cancelled while it
waits on another thread's channel stops waiting, and so does the task doing
the operation at home.

- **Cost**: an operation on another thread's channel is two messages and the
  copy of the value, and a task on the home thread when it has to wait:
  2.7 µs for a worker's `send` into the first thread's buffered channel
  (2026-11-29, 10⁵ values; 11 µs before the inbox's count, above). One on
  its home thread costs what it did: an unbuffered send and receive between
  two tasks, 270–280 ns a round before and after; a `send_now` and
  `receive_now` pair, 41 ns before and 21 ns after, since a send or a
  receive no longer wakes an empty list of waiting tasks.
- **A channel that has been sent** is kept by its home thread until it is
  closed and empty: one never closed stays until the program ends.
- **`select`** takes channels of other threads too. One of its own thread
  that can go is taken first; else it asks each other thread's channel, without
  waiting, whether its arm can go, a receive taking the value there and then
  if there is one, so that no other thread gets it; else a task asks each
  home thread to say when its arm could go, and the `select` looks again once
  one has, the others asked to stop. So a receive arm of another thread's
  channel is taken only with its value, and a send arm when the channel had
  room, or a receiver waiting, as it looked: should another thread fill it
  before the send, the send waits, where on one thread nothing could come
  between. Each look at another thread's channel is a round trip, about 3 µs:
  a worker's `select` over two of the first thread's channels took 4.7 µs a
  value, where a `for` over one took 2.8 µs (2026-11-29). A `select` over
  channels of its own thread costs what it did, 540 ns a value when it waits,
  and less when an arm can go at once (176 ns, from 218, since that is now
  looked for first).
- **`send_now` and `receive_now`** on another thread wait for the answer from
  home, though not for room or a value.

The copy that goes to another thread is of the channel's handle: a struct
with the number of its home thread and its number there, and a box that holds
its state. The box is marked so that a copy leaves it empty (rc.c,
`kod_local_box`), as a weak box does, and the copy notes each box it emptied,
so that the home thread keeps the channel in its table of sent channels, by
number. An operation on a handle whose box is empty goes to its home, or,
when this is its home (the handle came back), to the table.

### Limits

- **No sharing on purpose**: a large read-only table that every worker
  needs is copied to each, or worked out by each from a module variable.

## What holds from now on

- **No object is shared between threads**, in either step, so a program
  without `unsafe` has no use-after-free. That also lets reference counts
  stay non-atomic, though they could be made atomic for little.
- **`spawn`, `select` and `yield` become keywords** when step 1 lands
  (`detached` is one only after `spawn`). No code in the repository uses
  `select` or `yield` as a name. `process.spawn`, a shorthand for
  `process.start(argv, stdin: .Null, stdout: .Null, stderr: .Null)` and its
  pid, is gone already.
- **`IoKind` gains `.Cancelled`**, the error a cancelled task's wait gives.
- **New mutable module state in the stdlib** is a cost for step 2; keep it to
  what a worker could have its own copy of.
- **Blocking calls go through a few low-level functions** (`posix.Fd.read`
  and `write`, `tcp`'s accept and connect, the TLS callbacks,
  `process.wait_status`, `time.sleep`): step 1 changes those, not their
  callers, so new I/O code should build on them rather than call `libc`
  directly.

## Building it

Each step lands with its tests, and the first is measured: the cost of a
switch, and that a program without tasks is no slower than the loop checks
make it.

1. Stacks, switching and `tasks.give_way` in the runtime; `spawn`, `Task[T]`
   and `wait()`, and the wait at a function's end. Tests of order, of deep
   recursion inside a task, and of a function not returning before its
   tasks.
2. `Channel[T]`, `close`, `for v in ch`, and deadlock detection.
3. `kevent`: descriptors, timers and child processes; `posix.Fd`, `tcp`,
   `process` and `time.sleep` give way inside a task.
4. Cancellation: an error exit cancels, every wait point gives up,
   `spawn detached`, `tasks.within`.
5. `select`, generators and `yield`, `tasks.all`, `tasks.first`,
   `map_concurrently`, `tasks.Mutex`.
6. TLS and HTTP inside tasks; a demo that fetches several URLs at once, and
   a small concurrent HTTP server.
7. Backtraces, and lazily initialized module variables, across tasks.

Preemption comes after them: the loop checks, the polling page and its timer,
the fault handler, and the check at function entry, measured before it goes in.

Step 2 is built in this order, each measured against the one before:

1. The per-thread section: module variables' cells, the shared copies of
   constants and the C runtime's state in `__DATA,__kod_wdata`, reached
   through the thread's offset; a snapshot refresh, so that the modules every
   program links do so too. No workers yet, and no program slower.
2. Workers: threads with their own heap pieces and schedulers, their inboxes,
   and `spawn worker` with the check of what can be sent, the copy, results,
   panics and cancellation.
3. Preemption across threads, `spawn worker detached`, `fork` with workers
   running, and `spawn worker` under a simulation.
4. A program that needs it: one that uses every core, measured against the
   same work on one.
