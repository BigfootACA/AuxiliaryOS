/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ARM_SYSCALL_NUMBER_H
#define _ARM_SYSCALL_NUMBER_H

#include<stdint.h>
#include<arch/arm/arm-syscall-nr.h>
#include<kernel/task/syscall.h>

/* The tagged aliases select native handlers and retain their argument ABI. */
static uint32_t arm_eabi_syscall_number(uint32_t nr)
{
	if (nr >= ARM_EABI_SYSCALL_BASE && nr <= ARM_EABI_SYSCALL(511)) {
		switch (nr - ARM_EABI_SYSCALL_BASE) {
#define ARM_EABI_ALIAS(name, eabi, native) \
		case eabi: \
			return SYS_##native;
#include "arm-eabi-aliases.h"
#undef ARM_EABI_ALIAS
		default:
			return nr;
		}
	}
	switch (nr) {
	case 11:
		return SYS_execve;
	case 347:
		return SYS_kexec_load;
	case 401:
		return SYS_kexec_file_load;
	case 120:
		return SYS_clone;
	case 224:
		return SYS_gettid;
	case 240:
		return SYS_futex;
	case 248:
		return SYS_exit_group;
	case 256:
		return SYS_set_tid_address;
	case 21:
		return SYS_mount;
	case 36:
		return SYS_sync;
	case 52:
		return SYS_umount2;
	case 55:
		return SYS_compat_fcntl32;
	case 143:
		return SYS_flock;
	case 221:
		return SYS_compat_fcntl64;
		// the generic number is umount2's on ARM
	case 94:
		return SYS_fchmod;
	case 78:
		return SYS_compat_gettimeofday32;
	case 79:
		return SYS_compat_settimeofday32;
	case 88:
		return SYS_reboot;
	case 103:
		return SYS_syslog;
	case 104:
		return SYS_compat_setitimer32;
	case 26:
		return SYS_ptrace;
	case 118:
		return SYS_fsync;
	case 124:
		return SYS_compat_adjtimex_time32;
	case 184:
		return SYS_capget;
	case 185:
		return SYS_capset;
	case 145:
		return SYS_readv;
	case 146:
		return SYS_writev;
	case 140:
		return SYS_compat_llseek;
	case 194:
		return SYS_compat_ftruncate64;
	case 361:
		return SYS_preadv;
	case 362:
		return SYS_pwritev;
	case 148:
		return SYS_fdatasync;
	case 168:
		return SYS_compat_poll;
	case 250:
		return SYS_compat_epoll_create;
	case 251:
		return SYS_epoll_ctl;
	case 252:
		return SYS_compat_epoll_wait;
	case 262:
		return SYS_compat_clock_settime32;
	case 263:
		return SYS_compat_clock_gettime32;
	case 264:
		return SYS_compat_clock_getres32;
	case 266:
		return SYS_statfs;
	case 267:
		return SYS_fstatfs;
	case 281:
		return SYS_socket;
	case 282:
		return SYS_bind;
	case 283:
		return SYS_connect;
	case 284:
		return SYS_listen;
	case 285:
		return SYS_accept;
	case 286:
		return SYS_getsockname;
	case 287:
		return SYS_getpeername;
	case 288:
		return SYS_socketpair;
	case 289:
		return SYS_compat_socket_send;
	case 290:
		return SYS_sendto;
	case 291:
		return SYS_compat_socket_recv;
	case 292:
		return SYS_recvfrom;
	case 293:
		return SYS_shutdown;
	case 294:
		return SYS_setsockopt;
	case 295:
		return SYS_getsockopt;
	case 296:
		return SYS_sendmsg;
	case 297:
		return SYS_recvmsg;
	case 365:
		return SYS_compat_recvmmsg_time32;
	case 330:
		return SYS_linkat;
	case 331:
		return SYS_symlinkat;
	case 324:
		return SYS_mknodat;
	case 327:
		return SYS_compat_arm_fstatat64;
	case 332:
		return SYS_readlinkat;
	case 336:
		return SYS_compat_ppoll_time32;
	case 346:
		return SYS_epoll_pwait;
	case 357:
		return SYS_epoll_create1;
	case 364:
		return SYS_perf_event_open;
	case 366:
		return SYS_accept4;
	case 374:
		return SYS_sendmmsg;
	case 372:
		return SYS_compat_clock_adjtime32;
	case 383:
		return SYS_seccomp;
	case 384:
		return SYS_getrandom;
		// the 32 bit id calls; the 16 bit ones before them are not taken
	case 199:
		return SYS_getuid;
	case 200:
		return SYS_getgid;
	case 201:
		return SYS_geteuid;
	case 202:
		return SYS_getegid;
	case 203:
		return SYS_setreuid;
	case 204:
		return SYS_setregid;
	case 205:
		return SYS_getgroups;
	case 206:
		return SYS_setgroups;
	case 207:
		return SYS_fchown;
	case 219:
		return SYS_mincore;
	case 232:
		return SYS_listxattr;
	case 208:
		return SYS_setresuid;
	case 209:
		return SYS_getresuid;
	case 210:
		return SYS_setresgid;
	case 211:
		return SYS_getresgid;
	case 213:
		return SYS_setuid;
	case 214:
		return SYS_setgid;
		// 214, the generic brk, is setgid's here: brk comes by ARM's own number
	case 45:
		return SYS_brk;
	default:
		return nr;
	}
}

#endif
