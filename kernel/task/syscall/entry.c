/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/task/syscall.h>
#include<kernel/task/exec.h>

#if defined(HAVE_cpu_context_arm)
typedef enum arm_eabi_kexec_number{
	ARM_EABI_KEXEC_LOAD=347,
	ARM_EABI_KEXEC_FILE_LOAD=401,
}arm_eabi_kexec_number;

static uintn_t arm_eabi_syscall_number(uintn_t nr){
	switch(nr){
		case ARM_EABI_KEXEC_LOAD:return SYS_kexec_load;
		case ARM_EABI_KEXEC_FILE_LOAD:return SYS_kexec_file_load;
		case 120:return SYS_clone;
		case 224:return SYS_gettid;
		case 240:return SYS_futex;
		case 248:return SYS_exit_group;
		case 256:return SYS_set_tid_address;
		case 21:return SYS_mount;
		case 36:return SYS_sync;
		case 52:return SYS_umount2;
		// the generic number is umount2's on ARM
		case 94:return SYS_fchmod;
		case 78:return SYS_compat_gettimeofday32;
		case 79:return SYS_compat_settimeofday32;
		case 88:return SYS_reboot;
		case 103:return SYS_syslog;
		case 26:return SYS_ptrace;
		case 118:return SYS_fsync;
		case 124:return SYS_compat_adjtimex_time32;
		case 145:return SYS_readv;
		case 146:return SYS_writev;
		case 361:return SYS_preadv;
		case 362:return SYS_pwritev;
		case 148:return SYS_fdatasync;
		case 168:return SYS_compat_poll;
		case 250:return SYS_compat_epoll_create;
		case 251:return SYS_epoll_ctl;
		case 252:return SYS_compat_epoll_wait;
		case 262:return SYS_compat_clock_settime32;
		case 263:return SYS_compat_clock_gettime32;
		case 264:return SYS_compat_clock_getres32;
		case 266:return SYS_statfs;
		case 267:return SYS_fstatfs;
		case 281:return SYS_socket;
		case 282:return SYS_bind;
		case 283:return SYS_connect;
		case 284:return SYS_listen;
		case 285:return SYS_accept;
		case 286:return SYS_getsockname;
		case 287:return SYS_getpeername;
		case 288:return SYS_socketpair;
		case 289:return SYS_compat_socket_send;
		case 290:return SYS_sendto;
		case 291:return SYS_compat_socket_recv;
		case 292:return SYS_recvfrom;
		case 293:return SYS_shutdown;
		case 294:return SYS_setsockopt;
		case 295:return SYS_getsockopt;
		case 296:return SYS_sendmsg;
		case 297:return SYS_recvmsg;
		case 365:return SYS_compat_recvmmsg_time32;
		case 331:return SYS_symlinkat;
		case 324:return SYS_mknodat;
		case 327:return SYS_newfstatat;
		case 332:return SYS_readlinkat;
		case 336:return SYS_compat_ppoll_time32;
		case 346:return SYS_epoll_pwait;
		case 357:return SYS_epoll_create1;
		case 364:return SYS_perf_event_open;
		case 366:return SYS_accept4;
		case 374:return SYS_sendmmsg;
		case 372:return SYS_compat_clock_adjtime32;
		case 384:return SYS_getrandom;
		// the 32 bit id calls; the 16 bit ones before them are not taken
		case 199:return SYS_getuid;
		case 200:return SYS_getgid;
		case 201:return SYS_geteuid;
		case 202:return SYS_getegid;
		case 203:return SYS_setreuid;
		case 204:return SYS_setregid;
		case 205:return SYS_getgroups;
		case 206:return SYS_setgroups;
		case 208:return SYS_setresuid;
		case 209:return SYS_getresuid;
		case 210:return SYS_setresgid;
		case 211:return SYS_getresgid;
		case 213:return SYS_setuid;
		case 214:return SYS_setgid;
		// 214, the generic brk, is setgid's here: brk comes by ARM's own number
		case 45:return SYS_brk;
		default:return nr;
	}
}
#endif

bool syscall_handle(cpu_context*ctx){
	task*current;
	if(unlikely(!ctx))return false;
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&ctx->arm64;
	if(ctx->arch!=ARCH_ARM64||cpu->esr_data.EC!=ESR_EC_SVC_AARCH64)return false;
#elif defined(HAVE_cpu_context_arm)
	cpu_context_arm*cpu=&ctx->arm;
	if(ctx->arch!=ARCH_ARM)return false;
	if(cpu->vector!=2)return false;
#elif defined(HAVE_cpu_context_x86_64)
	cpu_context_x86_64*cpu=&ctx->x86_64;
	if(ctx->arch!=ARCH_X86_64||cpu->vector!=0x80)return false;
#elif defined(HAVE_cpu_context_riscv)
	cpu_context_riscv*cpu=&ctx->riscv;
	if(ctx->arch!=ARCH_RISCV32&&ctx->arch!=ARCH_RISCV64)return false;
	if(cpu->scause!=8)return false;
#else
	return false;
#endif
	if((current=task_current()))current->trap_ctx=ctx;
	if(exec_task_syscall(current,ctx)){
		if(current)current->trap_ctx=NULL;
		return true;
	}
#if defined(HAVE_cpu_context_aarch64)
	cpu->x0=(uint64_t)syscall_dispatch(cpu->x8,cpu->x0,cpu->x1,cpu->x2,cpu->x3,cpu->x4,cpu->x5);
#elif defined(HAVE_cpu_context_arm)
	{
		uintn_t nr=arm_eabi_syscall_number(cpu->r7);
		cpu->r0=(uint32_t)(nr>=SYS_compat_socket_send&&nr<=SYS_compat_recvmmsg_time32?
			syscall_dispatch_internal(nr,cpu->r0,cpu->r1,cpu->r2,cpu->r3,cpu->r4,cpu->r5):
			syscall_dispatch(nr,cpu->r0,cpu->r1,cpu->r2,cpu->r3,cpu->r4,cpu->r5));
	}
#elif defined(HAVE_cpu_context_x86_64)
	cpu->rax=(uint64_t)syscall_dispatch(cpu->rax,cpu->rdi,cpu->rsi,cpu->rdx,cpu->r10,cpu->r8,cpu->r9);
#elif defined(HAVE_cpu_context_riscv)
	cpu->gregs[10]=(uintn_t)syscall_dispatch(cpu->gregs[17],cpu->gregs[10],
		cpu->gregs[11],cpu->gregs[12],cpu->gregs[13],cpu->gregs[14],
		cpu->gregs[15]);
#endif
	if(current)current->trap_ctx=NULL;
	return true;
}
