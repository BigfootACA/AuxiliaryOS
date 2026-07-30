/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System calls
 *
 * The ABI is the aarch64 Linux one, because the userspace libc in this tree
 * already targets it: the number is in x8, arguments in x0 to x5, the trap is
 * svc #0, and the result comes back in x0 as either a value or a negative
 * errno. The numbers are Linux's generic set, so a program built for Linux
 * calls the right things.
 *
 */

#ifndef _KERNEL_SYSCALL_H
#define _KERNEL_SYSCALL_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct syscall_entry syscall_entry;

// linux generic syscall numbers, only the ones implemented here
#define SYS_dup          23
#define SYS_dup3         24
#define SYS_fcntl        25
#define SYS_ioctl        29
#define SYS_mknodat      33
#define SYS_mkdirat      34
#define SYS_unlinkat     35
#define SYS_symlinkat    36
#define SYS_renameat     38
#define SYS_ftruncate    46
#define SYS_chdir        49
#define SYS_getcwd       17
#define SYS_openat       56
#define SYS_close        57
#define SYS_pipe2        59
#define SYS_getdents64   61
#define SYS_lseek        62
#define SYS_read         63
#define SYS_write        64
#define SYS_readv        65
#define SYS_writev       66
#define SYS_readlinkat   78
#define SYS_newfstatat   79
#define SYS_fstat        80
#define SYS_exit         93
#define SYS_exit_group   94
#define SYS_set_tid_address 96
#define SYS_nanosleep    101
#define SYS_clock_gettime 113
#define SYS_sched_yield  124
#define SYS_kill         129
#define SYS_tkill        130
#define SYS_tgkill       131
#define SYS_rt_sigsuspend 133
#define SYS_rt_sigaction 134
#define SYS_rt_sigprocmask 135
#define SYS_rt_sigpending 136
#define SYS_rt_sigreturn 139
#define SYS_setpgid      154
#define SYS_getpgid      155
#define SYS_getsid       156
#define SYS_setsid       157
#define SYS_uname        160
#define SYS_getpid       172
#define SYS_getppid      173
#define SYS_brk          214
#define SYS_munmap       215
#define SYS_mremap       216
#define SYS_clone        220
#define SYS_execve       221
#define SYS_mmap         222
#define SYS_mprotect     226
#define SYS_wait4        260

/*
 * Not a Linux number. The userspace libc probes it and treats -ENOSYS as
 * proof it is running on Linux, so this kernel has to answer with something
 * else. It is the very first syscall any program makes.
 */
#define SYS_kernel_ident 65536
#define SYS_kernel_tasks 65537

#if defined(HAVE_intn_t)&&defined(HAVE_uintn_t)
typedef intn_t(*syscall_fn)(
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);

struct syscall_entry{
	uintn_t number;
	const char*name;
	syscall_fn fn;
};
#define HAVE_syscall_entry

// kernel/task/syscall.c: run one syscall, returns what goes back in x0
extern intn_t syscall_dispatch(
	uintn_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);

// kernel/task/syscall.c: how many syscalls have been serviced
extern uint64_t syscall_count(void);
#endif

#if defined(HAVE_cpu_context)&&defined(HAVE_bool)
/*
 * kernel/task/syscall.c: handle an SVC taken from EL0. Returns false when
 * the exception was not a syscall, so the caller can carry on classifying.
 */
extern bool syscall_handle(cpu_context*ctx);
#endif

#if defined(INITDATA)&&defined(HAVE_syscall_entry)
/*
 * Register a syscall. The table is gathered by the linker, so a subsystem
 * declares its own calls without anything central having to know about them.
 * _key names the entry and must be unique: one function can back several
 * numbers, as exit and exit_group do.
 */
#define REGISTER_SYSCALL(_key,_nr,_name,_fn) \
	static const syscall_entry syscall_entry_##_key={\
		.number=(_nr),.name=(_name),.fn=(_fn)\
	};\
	INITDATA(syscall_##_key,INITDATA_SYSCALL,&syscall_entry_##_key)
#endif

#ifdef __cplusplus
}
#endif
#endif
