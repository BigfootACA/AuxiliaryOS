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

The context foundation uses private headers; applications use `<coro.h>` as
scheduler and I/O APIs are introduced. No host library or setjmp-buffer
manipulation is involved. No automatic interception of libc I/O is provided.

Build `coro-selftest` and the native kernel/loader. The test harness accepts
`utils/run-coro-tests.sh pack BUILD OUTPUT` and `run ARCH OUTPUT`; run the VM
under the host admission scheduler. Tests use our libc inside AuxiliaryOS,
including register preservation, independent FP modes, error state, and guard
faults in child processes. Packaged test images are disposable.
