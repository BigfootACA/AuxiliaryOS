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
#define SYS_inotify_init1 26
#define SYS_inotify_add_watch 27
#define SYS_inotify_rm_watch 28
#define SYS_flock        32
#define SYS_linkat       37
#define SYS_truncate     45
#define SYS_fallocate    47
#define SYS_faccessat    48
#define SYS_fchdir       50
#define SYS_chroot       51
#define SYS_fchmod       52
#define SYS_fchmodat     53
#define SYS_fchownat     54
#define SYS_fchown       55
#define SYS_umask        166
#define SYS_faccessat2   439
#define SYS_fchmodat2    452
#define SYS_getrlimit    163
#define SYS_setrlimit    164
#define SYS_prlimit64    261
#define SYS_eventfd2     19
#define SYS_signalfd4    74
#define SYS_timerfd_create  85
#define SYS_timerfd_settime 86
#define SYS_timerfd_gettime 87
#define SYS_timerfd_gettime64 410
#define SYS_timerfd_settime64 411
#define SYS_utimensat_time64 412
#define SYS_pselect6_time64 413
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
#define SYS_pivot_root    41
#define SYS_statfs       43
#define SYS_fstatfs      44
#define SYS_ftruncate    46
#define SYS_chdir        49
#define SYS_fchdir       50
#define SYS_chroot       51
#define SYS_getcwd       17
#define SYS_epoll_create1 20
#define SYS_epoll_ctl    21
#define SYS_epoll_pwait  22
#define SYS_openat       56
#define SYS_close        57
#define SYS_pipe2        59
#define SYS_getdents64   61
#define SYS_lseek        62
#define SYS_sendfile     71
#define SYS_pselect6     72
#define SYS_read         63
#define SYS_write        64
#define SYS_readv        65
#define SYS_writev       66
#define SYS_pread64      67
#define SYS_pwrite64     68
#define SYS_preadv       69
#define SYS_pwritev      70
#define SYS_ppoll        73
#define SYS_vmsplice     75
#define SYS_splice       76
#define SYS_tee          77
#define SYS_readlinkat   78
#define SYS_newfstatat   79
#define SYS_fstat        80
#define SYS_sync         81
#define SYS_fsync        82
#define SYS_fdatasync    83
#define SYS_sync_file_range 84
#define SYS_exit         93
#define SYS_exit_group   94
#define SYS_unshare      97
#define SYS_set_tid_address 96
#define SYS_futex        98
#define SYS_nanosleep    101
#define SYS_kexec_load   104
#define SYS_clock_settime 112
#define SYS_clock_gettime 113
#define SYS_clock_getres 114
#define SYS_clock_nanosleep 115
#define SYS_utimensat    88
#define SYS_personality  92
#define SYS_waitid       95
#define SYS_getitimer    102
#define SYS_setitimer    103
#define SYS_syslog       116
#define SYS_sched_yield  124
#define SYS_sched_setparam 118
#define SYS_sched_setscheduler 119
#define SYS_sched_setattr 274
#define SYS_ptrace       117
#define SYS_sched_getscheduler 120
#define SYS_sched_getparam 121
#define SYS_sched_get_priority_max 125
#define SYS_sched_get_priority_min 126
#define SYS_sched_rr_get_interval 127
#define SYS_restart_syscall 128
#define SYS_kill         129
#define SYS_tkill        130
#define SYS_tgkill       131
#define SYS_rt_sigsuspend 133
#define SYS_rt_sigaction 134
#define SYS_rt_sigprocmask 135
#define SYS_rt_sigpending 136
#define SYS_rt_sigreturn 139
#define SYS_sigaltstack 132
#define SYS_setpriority  140
#define SYS_getpriority  141
#define SYS_reboot       142
#define SYS_setpgid      154
#define SYS_getpgid      155
#define SYS_getsid       156
#define SYS_setsid       157
#define SYS_uname        160
#define SYS_sethostname  161
#define SYS_setdomainname 162
#define SYS_getrusage    165
#define SYS_times        153
#define SYS_gettimeofday 169
#define SYS_settimeofday 170
#define SYS_adjtimex     171
#define SYS_getpid       172
#define SYS_getppid      173
#define SYS_gettid       178
#define SYS_waitid       95
#define SYS_socket       198
#define SYS_socketpair   199
#define SYS_bind         200
#define SYS_listen       201
#define SYS_accept       202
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
#define SYS_execveat     281
#define SYS_mmap         222
#define SYS_mprotect     226
#if defined(__x86_64__)
#define SYS_mbind        237
#define SYS_get_mempolicy 239
#define SYS_set_mempolicy 238
#define SYS_migrate_pages 256
#define SYS_move_pages   279
#define SYS_getcpu       309
#define SYS_connect      65537
#define SYS_memfd_create 65566
#define SYS_capget       65567
#define SYS_capset       65568
#define SYS_prctl        65569
#define SYS_setgid       65570
#define SYS_setuid       65571
#define SYS_setgroups    65572
#define SYS_getuid       65573
#define SYS_getgid       65574
#define SYS_geteuid      65575
#define SYS_getegid      65576
#define SYS_setreuid     65577
#define SYS_setregid     65578
#define SYS_getgroups    65579
#define SYS_setresuid    65580
#define SYS_getresuid    65581
#define SYS_setresgid    65582
#define SYS_getresgid    65583
#define SYS_sched_setaffinity 65584
#define SYS_sched_getaffinity 65585
#else
#define SYS_mbind        235
#define SYS_get_mempolicy 236
#define SYS_set_mempolicy 237
#define SYS_migrate_pages 238
#define SYS_move_pages   239
#define SYS_getcpu       168
#define SYS_connect      203
#define SYS_capget       90
#define SYS_capset       91
#define SYS_prctl        167
#define SYS_setgid       144
#define SYS_setuid       146
#define SYS_setgroups    159
#define SYS_getuid       174
#define SYS_geteuid      175
#define SYS_getgid       176
#define SYS_getegid      177
#define SYS_setregid     143
#define SYS_setreuid     145
#define SYS_setresuid    147
#define SYS_getresuid    148
#define SYS_setresgid    149
#define SYS_getresgid    150
#define SYS_getgroups    158
#define SYS_sched_setaffinity 122
#define SYS_sched_getaffinity 123
#endif
#define SYS_perf_event_open 241
#define SYS_accept4      242
#define SYS_wait4        260
#define SYS_setns        268
#define SYS_clock_adjtime 266
#define SYS_getrandom     278
#define SYS_membarrier    283
#define SYS_mlock2        284
#define SYS_copy_file_range 285
#define SYS_statx         291
#define SYS_rseq          293
#if !defined(__x86_64__)
#define SYS_memfd_create  279
#endif
#define SYS_shmget        194
#define SYS_shmctl        195
#define SYS_shmat         196
#define SYS_shmdt         197
#define SYS_kexec_file_load 294
#define SYS_clock_gettime64 403
#define SYS_clock_settime64 404
#define SYS_clock_adjtime64 405
#define SYS_clock_getres_time64 406
#define SYS_clock_nanosleep_time64 407
#define SYS_ppoll_time64 414
#define SYS_epoll_pwait2 441
#define SYS_recvmmsg_time64 417
#define SYS_statmount    457
#define SYS_listmount    458
#define SYS_msync        227
#define SYS_mlock        228
#define SYS_munlock      229
#define SYS_mlockall     230
#define SYS_munlockall   231
#define SYS_mincore      232
#define SYS_madvise      233
#define SYS_name_to_handle_at 264
#define SYS_open_by_handle_at 265
#define SYS_syncfs       267
#define SYS_process_vm_readv 270
#define SYS_process_vm_writev 271
#define SYS_renameat2    276
#define SYS_seccomp      277
#define SYS_sysinfo      179
#define SYS_pidfd_send_signal 424
#define SYS_io_uring_setup 425
#define SYS_io_uring_enter 426
#define SYS_io_uring_register 427
#define SYS_pidfd_open   434
#define SYS_clone3       435
#define SYS_close_range  436
#define SYS_openat2      437
#define SYS_pidfd_getfd  438
#define SYS_process_madvise 440
#define SYS_memfd_secret 447
#define SYS_futex_waitv  449
#define SYS_lsm_get_self_attr 459
#define SYS_lsm_set_self_attr 460
#define SYS_lsm_list_modules 461

/*
 * Internal dispatch ids for foreign 32 bit ABIs. They are not native syscall
 * numbers: entry.c selects them from the old ABI's number and native
 * callers never reach this table.
 */
#define SYS_compat_socket_send 65538
#define SYS_compat_socket_recv 65539
#define SYS_compat_poll 65540
#define SYS_compat_ppoll_time32 65541
#define SYS_compat_epoll_create 65542
#define SYS_compat_epoll_wait 65543
#define SYS_compat_clock_settime32 65544
#define SYS_compat_clock_gettime32 65545
#define SYS_compat_clock_getres32 65546
#define SYS_compat_adjtimex_time32 65547
#define SYS_compat_clock_adjtime32 65548
#define SYS_compat_gettimeofday32 65549
#define SYS_compat_settimeofday32 65550
#define SYS_compat_recvmmsg_time32 65551
#define SYS_compat_fcntl32 65567
#define SYS_compat_fcntl64 65568
#define SYS_compat_setitimer32 65569
#define SYS_compat_llseek 65586
#define SYS_compat_ftruncate64 65587
#define SYS_compat_arm_fstatat64 65600
#define SYS_compat_pselect6_time32 65601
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
#define SYS_anr_trace 65588

#if defined(HAVE_intn_t)&&defined(HAVE_uintn_t)
typedef intn_t(*syscall_fn)(
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);

struct syscall_entry{
	uintn_t number;
	const char*name;
	syscall_fn fn;
	/*
	 * Safe to re-run the whole entry when a path lookup was blocked by an
	 * active mount move. Entries that may have observable effects before a
	 * later lookup must opt out with REGISTER_SYSCALL_NORESTART.
	 */
	bool restart_safe;
};
#define HAVE_syscall_entry

// kernel/task/syscall.c: run one syscall, returning what goes back to userspace
extern intn_t syscall_dispatch(
	uintn_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);
/* Dispatch an entry selected by an ABI translator, never by native number. */
extern intn_t syscall_dispatch_internal(
	uintn_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);
/* Translate and dispatch a 32-bit ARM EABI syscall number. */
extern intn_t syscall_dispatch_arm_eabi(
	uint32_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
);

// kernel/task/syscall.c: how many syscalls have been serviced
extern uint64_t syscall_count(void);
#ifdef CONFIG_FULL_SELFTEST
extern void syscall_setgroups_test_set_hook(
	void(*hook)(void*context,unsigned before,unsigned after),void*context
);
#endif
#endif

#if defined(HAVE_cpu_context)&&defined(HAVE_bool)
typedef enum syscall_result{
	SYSCALL_NOT_HANDLED,
	SYSCALL_HANDLED,
	SYSCALL_FAST,
	SYSCALL_REJECTED,
}syscall_result;

/* Rejected calls must return without invoking executable binding resume. */
extern syscall_result syscall_handle(cpu_context*ctx);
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
		.fn=(_fn),\
		.restart_safe=true\
	};\
	INITDATA(syscall_##_key,INITDATA_SYSCALL,&syscall_entry_##_key)
#define REGISTER_SYSCALL_NORESTART(_key,_nr,_name,_fn) \
	static const syscall_entry syscall_entry_##_key={\
		.number=(_nr),\
		.name=(_name),\
		.fn=(_fn),\
		.restart_safe=false\
	};\
	INITDATA(syscall_##_key,INITDATA_SYSCALL,&syscall_entry_##_key)
#define REGISTER_SYSCALL_INTERNAL(_key,_nr,_name,_fn) \
	static const syscall_entry syscall_internal_entry_##_key={\
		.number=(_nr),\
		.name=(_name),\
		.fn=(_fn),\
		.restart_safe=true\
	};\
	INITDATA(syscall_internal_##_key,INITDATA_SYSCALL_INTERNAL,\
		&syscall_internal_entry_##_key)
#endif

#ifdef __cplusplus
}
#endif
#endif
