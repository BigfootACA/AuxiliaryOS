# libcoro

AuxiliaryOS stackful cooperative coroutines, using the native libc and syscall
ABI. Supported context backends are AArch64 base AAPCS64, x86_64 SysV and
riscv64 LP64D. Stacks are private anonymous mappings with inaccessible guards
on both sides, writable interior and no executable permissions.

Switches are ordinary C calls. Caller-saved vector registers obey the base
ABI. The runtime preserves nonvolatile registers and FP environment; it does
not support yielding from signal handlers, SVE/vector variant calling
conventions, SME/ZA regions or changing thread-wide vector length. Thread
pointers remain thread-owned. Shadow-call-stack and active CET shadow-stack
execution are unsupported; IBT-compatible entry points use landing pads.
PAC callers retain their original SP/return relationship across suspension.

The context foundation uses private headers; applications use `<coro.h>`.
No host library or setjmp-buffer manipulation is involved. No automatic
interception of libc I/O is provided.

Build `coro-selftest` and the native kernel/loader. The test harness accepts
`utils/run-coro-tests.sh pack BUILD OUTPUT` and `run ARCH OUTPUT`; run the VM
under the host admission scheduler. Tests use our libc inside AuxiliaryOS.
Packaged test images are disposable.

Link `libcoro.so` and start one `coro_run` per OS thread. Create scopes from
their owner coroutine, spawn children into them, and close each scope before
returning. Closing cancels and joins its children. Every operation accepts an
absolute monotonic deadline; `CORO_NEVER` still inherits the enclosing scope's
deadline. Cancellation is cooperative at runtime operations and checkpoints.
Cleanup callbacks must not yield. Loops and their objects belong to one thread.

`coro_fd_adopt` takes ownership on success and makes the descriptor nonblocking
and close-on-exec. Close adopted descriptors with `coro_fd_close`; do not close
or reuse their numeric descriptors directly. A pending operation retains the
handle and reports a concurrent close. One reader and one writer may wait on a
descriptor. Socket and pipe writes report how many bytes were committed.

`coro_bus` uses bounded ipcbus dispatch, copies replies, and owns passed reply
descriptors until taken or released. Deferred methods belong to a scope.
`DumpCoroutines` and `CoroutineStats` use owner-only permissions; dumps are paged
and rate limited. Poll and epoll providers register through userspace initdata.

Channels bound both item size and capacity. Mutexes belong to the coroutine
holding them and release at task completion. A condition wait always reacquires
its mutex before returning, including cancellation and timeout. Destroying an
object with active operations fails with `EBUSY`. `coro_pool` provides bounded
handoff between independent loops; create and close it outside a running loop.
Close drains work while retaining the handle for racing submitters. Join those
submitters, then call `coro_pool_destroy` from the thread that created the pool.

RISC-V currently supports single-thread loops; pools return `ENOTSUP` until
its libc pthread bootstrap supports them.

Scheduling is cooperative: runtime loop operations checkpoint even when they
can complete immediately. Pure computation must call `coro_checkpoint`; a
CPU loop with no runtime operation cannot be preempted by this library.
