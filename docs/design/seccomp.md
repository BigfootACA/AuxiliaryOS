# Minimal seccomp filters

The first seccomp implementation follows SEC §10.7/S6.1. Applications must
set `PR_SET_NO_NEW_PRIVS` before installing a filter, including privileged
applications. `seccomp(SECCOMP_SET_MODE_FILTER, 0, &prog)` and
`prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)` copy and validate a Linux
`sock_fprog`. `PR_GET_SECCOMP` reports disabled or filter mode.
`SECCOMP_GET_ACTION_AVAIL` advertises only ALLOW and ERRNO.

The supported classic BPF instructions are word-sized absolute loads from
`seccomp_data`, immediate AND, forward unconditional jumps, immediate
JEQ/JGT/JGE/JSET, and constant returns of ALLOW or ERRNO. All other opcodes,
actions, modes and filter flags return an error at load time. The final
instruction must return. Load offsets must be aligned and inside the
64-byte data structure; both jump targets must stay inside the program.
Programs have at most 4096 instructions, and the chain has at most 32768
instructions including four instructions of overhead per ancestor.

Filters execute before syscall number and argument translation and before
executable bindings handle a syscall. `nr`, `arch`, the instruction pointer
and all six arguments describe the native ABI. ARM, AArch64, x86_64 and
RISC-V audit architecture constants follow Linux. This also covers native
extension syscalls: filters must explicitly permit them if needed.

Executable bindings classify each syscall trap before filtering, without
executing it. Claimed traps report `nr = -1` with the native audit arch;
unclaimed traps retain the native syscall number and skip binding dispatch.
The SVC immediate alone cannot select this marker. A binding with syscall
handlers and no classifier claims every syscall trap. EFI claims all its
AArch64 SVCs, including unsupported immediates and patched instructions.
Such calls need an explicit allow rule for -1. The same decision gates fast
traps and service dispatch. If both handlers decline a claimed trap, it
returns ENOSYS without native dispatch. Rejected calls skip binding resume
on return, preserving errno and the instruction pointer while still
processing scheduler, handoff and signal work.

An allow list must return ERRNO for its default path. No installed filter
means unrestricted dispatch. ALLOW executes the syscall; ERRNO skips it,
returns the negative low 16-bit value, and clamps values above 4095. ERRNO
with zero data skips the syscall and returns zero, as Linux does. The
interpreter's defensive fallback denies with EPERM.

Each task owns an immutable, reference-counted filter chain. Fork and clone
inherit it; exec keeps it. Installing another filter intersects its result
with all ancestors: ERRNO dominates ALLOW, and the newest filter supplies
the errno when several filters deny the same syscall. A failed installation
keeps the original chain. No interface removes or weakens filters.

`PR_GET_SECCOMP` ignores all unused arguments; `PR_SET_SECCOMP` ignores the
arguments after the filter pointer. This includes the short variadic forms
documented by Linux.

Filters apply to the calling thread. Existing siblings are unchanged;
TSYNC is rejected until synchronization is implemented. Strict mode,
KILL/TRAP/TRACE/LOG/USER_NOTIF, the remaining cBPF instructions, and generated
service/app policy lists are future SEC S6.1/S6.2 work. This mechanism does
not automatically sandbox services or applications.

Run `ktest --only seccomp` or the `seccomp` test-runner group for syscall
tests. The host validator/interpreter harness can be run under sanitizers:

```
make O=/path/to/output seccomp-filter-test
```

`tests/linux-static/seccomp-probe.c` is a static Linux libc probe of the same
ABI. Build it with the optional `$(O)/tests/linux-static/seccomp-probe` target
and execute it in Linux or in a test initramfs using `rdinit=`.
