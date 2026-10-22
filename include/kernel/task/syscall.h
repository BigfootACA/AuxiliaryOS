/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System calls
 *
 * The register ABI follows Linux for each architecture: AArch64 uses x8 and
 * x0-x5, while ARM uses r7 and r0-r5. Both enter through svc #0 and return a
 * value or negative errno in x0/r0. These are internal asm-generic dispatch
 * IDs; the ARM exception entry normalizes older EABI numbers before lookup.
 *
 */

#ifndef _KERNEL_SYSCALL_H
#define _KERNEL_SYSCALL_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct syscall_entry syscall_entry;

// linux generic syscall numbers, only the ones implemented here
#define SYS_setxattr     5
#define SYS_lsetxattr    6
#define SYS_fsetxattr    7
#define SYS_getxattr     8
#define SYS_lgetxattr    9
#define SYS_fgetxattr    10
#define SYS_listxattr    11
#define SYS_llistxattr   12
#define SYS_flistxattr   13
#define SYS_removexattr  14
#define SYS_lremovexattr 15
#define SYS_fremovexattr 16
#define SYS_faccessat    48
#define SYS_fchmod       52
#define SYS_fchmodat     53
#define SYS_fchownat     54
#define SYS_fchown       55
#define SYS_umask        166
#define SYS_faccessat2   439
#define SYS_fchmodat2    452
#define SYS_getrlimit    163
#define SYS_setrlimit    164
#define SYS_prctl        167
#define SYS_prlimit64    261
#define SYS_eventfd2     19
#define SYS_signalfd4    74
#define SYS_timerfd_create  85
#define SYS_timerfd_settime 86
#define SYS_timerfd_gettime 87
#define SYS_timerfd_gettime64 410
#define SYS_timerfd_settime64 411
#define SYS_dup          23
#define SYS_dup3         24
#define SYS_fcntl        25
#define SYS_ioctl        29
#define SYS_mknodat      33
#define SYS_mkdirat      34
#define SYS_unlinkat     35
#define SYS_symlinkat    36
#define SYS_renameat     38
#define SYS_umount2      39
#define SYS_mount        40
#define SYS_statfs       43
#define SYS_fstatfs      44
#define SYS_ftruncate    46
#define SYS_chdir        49
#define SYS_getcwd       17
#define SYS_epoll_create1 20
#define SYS_epoll_ctl    21
#define SYS_epoll_pwait  22
#define SYS_openat       56
#define SYS_close        57
#define SYS_pipe2        59
#define SYS_getdents64   61
#define SYS_lseek        62
#define SYS_read         63
#define SYS_write        64
#define SYS_readv        65
#define SYS_writev       66
#define SYS_ppoll        73
#define SYS_readlinkat   78
#define SYS_newfstatat   79
#define SYS_fstat        80
#define SYS_sync         81
#define SYS_fsync        82
#define SYS_fdatasync    83
#define SYS_exit         93
#define SYS_exit_group   94
#define SYS_set_tid_address 96
#define SYS_futex        98
#define SYS_nanosleep    101
#define SYS_kexec_load   104
#define SYS_clock_settime 112
#define SYS_clock_gettime 113
#define SYS_clock_getres 114
#define SYS_syslog       116
#define SYS_sched_yield  124
#define SYS_kill         129
#define SYS_tkill        130
#define SYS_tgkill       131
#define SYS_rt_sigsuspend 133
#define SYS_rt_sigaction 134
#define SYS_rt_sigprocmask 135
#define SYS_rt_sigpending 136
#define SYS_rt_sigreturn 139
#define SYS_setpriority  140
#define SYS_getpriority  141
#define SYS_reboot       142
#define SYS_setregid     143
#define SYS_setgid       144
#define SYS_setreuid     145
#define SYS_setuid       146
#define SYS_setresuid    147
#define SYS_getresuid    148
#define SYS_setresgid    149
#define SYS_getresgid    150
#define SYS_getgroups    158
#define SYS_setgroups    159
#define SYS_getuid       174
#define SYS_geteuid      175
#define SYS_getgid       176
#define SYS_getegid      177
#define SYS_setpgid      154
#define SYS_getpgid      155
#define SYS_getsid       156
#define SYS_setsid       157
#define SYS_uname        160
#define SYS_sethostname  161
#define SYS_setdomainname 162
#define SYS_getrusage    165
#define SYS_gettimeofday 169
#define SYS_settimeofday 170
#define SYS_adjtimex     171
#define SYS_getpid       172
#define SYS_getppid      173
#define SYS_gettid       178
#define SYS_socket       198
#define SYS_socketpair   199
#define SYS_bind         200
#define SYS_listen       201
#define SYS_accept       202
#define SYS_connect      203
#define SYS_getsockname  204
#define SYS_getpeername  205
#define SYS_sendto       206
#define SYS_recvfrom     207
#define SYS_setsockopt   208
#define SYS_getsockopt   209
#define SYS_shutdown     210
#define SYS_sendmsg      211
#define SYS_recvmsg      212
#define SYS_recvmmsg     243
#define SYS_sendmmsg     269
#define SYS_brk          214
#define SYS_munmap       215
#define SYS_mremap       216
#define SYS_clone        220
#define SYS_execve       221
#define SYS_mmap         222
#define SYS_mprotect     226
#define SYS_perf_event_open 241
#define SYS_accept4      242
#define SYS_wait4        260
#define SYS_clock_adjtime 266
#define SYS_getrandom     278
#define SYS_memfd_create  279
#define SYS_shmget        194
#define SYS_shmctl        195
#define SYS_shmat         196
#define SYS_shmdt         197
#define SYS_kexec_file_load 294
#define SYS_clock_gettime64 403
#define SYS_clock_settime64 404
#define SYS_clock_adjtime64 405
#define SYS_clock_getres_time64 406
#define SYS_ppoll_time64 414
#define SYS_epoll_pwait2 441
#define SYS_recvmmsg_time64 417
#define SYS_statmount    457
#define SYS_listmount    458

/*
 * Not a Linux number. The userspace libc probes it and treats -ENOSYS as
 * proof it is running on Linux, so this kernel has to answer with something
 * else. It is the very first syscall any program makes.
 */
#define SYS_kernel_ident 65536
#define SYS_kernel_tasks 65537
#define SYS_socket_send_compat 65538
#define SYS_socket_recv_compat 65539
#define SYS_poll_compat 65540
#define SYS_ppoll_time32_compat 65541
#define SYS_epoll_create_compat 65542
#define SYS_epoll_wait_compat 65543
#define SYS_clock_settime32_compat 65544
#define SYS_clock_gettime32_compat 65545
#define SYS_clock_getres32_compat 65546
#define SYS_adjtimex_time32_compat 65547
#define SYS_clock_adjtime32_compat 65548
#define SYS_gettimeofday32_compat 65549
#define SYS_settimeofday32_compat 65550
#define SYS_recvmmsg_time32_compat 65551
// the message bus, see include/stdc/sys/ipcbus.h
#define SYS_ipcbus_create 65552
#define SYS_ipcbus_channel 65553
#define SYS_ipcbus_subscribe 65554
#define SYS_ipcbus_send 65555
#define SYS_ipcbus_method 65556
#define SYS_ipcbus_call 65557
#define SYS_ipcbus_call_async 65558
#define SYS_ipcbus_reply 65559
#define SYS_ipcbus_recv 65560
#define SYS_ipcbus_ctl 65561
#define SYS_ipcbus_property 65562
#define SYS_ipcbus_property_get 65563
#define SYS_ipcbus_property_set 65564
#define SYS_ipcbus_property_set_many 65565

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

// kernel/task/syscall.c: run one syscall, returning what goes back to userspace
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
		.number=(_nr),\
		.name=(_name),\
		.fn=(_fn)\
	};\
	INITDATA(syscall_##_key,INITDATA_SYSCALL,&syscall_entry_##_key)
#endif

#ifdef __cplusplus
}
#endif
#endif
