/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#if defined(HAVE_cpu_context_x86_64)
#include<tls.h>
#endif
#include"../task.h"
#include<platform.h>
#include<kernel/task/syscall.h>
#include<kernel/task/restart.h>
#include<kernel/task/exec.h>
#include"arm-number.h"
#include<kernel/security/seccomp.h>
#include<kernel/security/security.h>

#if defined(HAVE_cpu_context_x86_64)
static long x86_64_syscall_number(uintn_t nr){
	switch(nr){
		case 0:return SYS_read;
		case 1:return SYS_write;
		case 3:return SYS_close;
		case 5:return SYS_fstat;
		case 8:return SYS_lseek;
		case 9:return SYS_mmap;
		case 10:return SYS_mprotect;
		case 11:return SYS_munmap;
		case 12:return SYS_brk;
		case 13:return SYS_rt_sigaction;
		case 14:return SYS_rt_sigprocmask;
		case 15:return SYS_rt_sigreturn;
		case 16:return SYS_ioctl;
		case 17:return SYS_pread64;
		case 18:return SYS_pwrite64;
		case 19:return SYS_readv;
		case 20:return SYS_writev;
		case 24:return SYS_sched_yield;
		case 25:return SYS_mremap;
		case 26:return SYS_msync;
		case 27:return SYS_mincore;
		case 28:return SYS_madvise;
		case 29:return SYS_shmget;
		case 30:return SYS_shmat;
		case 31:return SYS_shmctl;
		case 32:return SYS_dup;
		case 35:return SYS_nanosleep;
		case 36:return SYS_getitimer;
		case 38:return SYS_setitimer;
		case 39:return SYS_getpid;
		case 40:return SYS_sendfile;
		case 41:return SYS_socket;
		case 42:return SYS_connect;
		case 43:return SYS_accept;
		case 44:return SYS_sendto;
		case 45:return SYS_recvfrom;
		case 46:return SYS_sendmsg;
		case 47:return SYS_recvmsg;
		case 48:return SYS_shutdown;
		case 49:return SYS_bind;
		case 50:return SYS_listen;
		case 51:return SYS_getsockname;
		case 52:return SYS_getpeername;
		case 53:return SYS_socketpair;
		case 54:return SYS_setsockopt;
		case 55:return SYS_getsockopt;
		case 56:return SYS_clone;
		case 59:return SYS_execve;
		case 322:return SYS_execveat;
		case 60:return SYS_exit;
		case 61:return SYS_wait4;
		case 62:return SYS_kill;
		case 63:return SYS_uname;
		case 67:return SYS_shmdt;
		case 72:return SYS_fcntl;
		case 73:return SYS_flock;
		case 74:return SYS_fsync;
		case 75:return SYS_fdatasync;
		case 76:return SYS_truncate;
		case 77:return SYS_ftruncate;
		case 79:return SYS_getcwd;
		case 80:return SYS_chdir;
		case 81:return SYS_fchdir;
		case 91:return SYS_fchmod;
		case 93:return SYS_fchown;
		case 95:return SYS_umask;
		case 96:return SYS_gettimeofday;
		case 98:return SYS_getrusage;
		case 99:return SYS_sysinfo;
		case 100:return SYS_times;
		case 101:return SYS_ptrace;
		case 102:return SYS_getuid;
		case 103:return SYS_syslog;
		case 104:return SYS_getgid;
		case 105:return SYS_setuid;
		case 106:return SYS_setgid;
		case 107:return SYS_geteuid;
		case 108:return SYS_getegid;
		case 109:return SYS_setpgid;
		case 110:return SYS_getppid;
		case 112:return SYS_setsid;
		case 113:return SYS_setreuid;
		case 114:return SYS_setregid;
		case 115:return SYS_getgroups;
		case 116:return SYS_setgroups;
		case 117:return SYS_setresuid;
		case 118:return SYS_getresuid;
		case 119:return SYS_setresgid;
		case 120:return SYS_getresgid;
		case 121:return SYS_getpgid;
		case 124:return SYS_getsid;
		case 125:return SYS_capget;
		case 126:return SYS_capset;
		case 127:return SYS_rt_sigpending;
		case 130:return SYS_rt_sigsuspend;
		case 131:return SYS_sigaltstack;
		case 135:return SYS_personality;
		case 137:return SYS_statfs;
		case 138:return SYS_fstatfs;
		case 140:return SYS_getpriority;
		case 141:return SYS_setpriority;
		case 142:return SYS_sched_setparam;
		case 143:return SYS_sched_getparam;
		case 144:return SYS_sched_setscheduler;
		case 145:return SYS_sched_getscheduler;
		case 146:return SYS_sched_get_priority_max;
		case 147:return SYS_sched_get_priority_min;
		case 149:return SYS_mlock;
		case 150:return SYS_munlock;
		case 151:return SYS_mlockall;
		case 152:return SYS_munlockall;
		case 155:return SYS_pivot_root;
		case 157:return SYS_prctl;
		case 158:return SYS_arch_prctl;
		case 159:return SYS_adjtimex;
		case 161:return SYS_chroot;
		case 162:return SYS_sync;
		case 164:return SYS_settimeofday;
		case 165:return SYS_mount;
		case 166:return SYS_umount2;
		case 169:return SYS_reboot;
		case 170:return SYS_sethostname;
		case 171:return SYS_setdomainname;
		case 186:return SYS_gettid;
		case 188:return SYS_setxattr;
		case 189:return SYS_lsetxattr;
		case 190:return SYS_fsetxattr;
		case 191:return SYS_getxattr;
		case 192:return SYS_lgetxattr;
		case 193:return SYS_fgetxattr;
		case 194:return SYS_listxattr;
		case 195:return SYS_llistxattr;
		case 196:return SYS_flistxattr;
		case 197:return SYS_removexattr;
		case 198:return SYS_lremovexattr;
		case 199:return SYS_fremovexattr;
		case 202:return SYS_futex;
		case 203:return SYS_sched_setaffinity;
		case 204:return SYS_sched_getaffinity;
		case 217:return SYS_getdents64;
		case 218:return SYS_set_tid_address;
		case 219:return SYS_restart_syscall;
		case 227:return SYS_clock_settime;
		case 228:return SYS_clock_gettime;
		case 229:return SYS_clock_getres;
		case 230:return SYS_clock_nanosleep;
		case 231:return SYS_exit_group;
		case 233:return SYS_epoll_ctl;
		case 234:return SYS_tgkill;
		case 237:return SYS_mbind;
		case 238:return SYS_set_mempolicy;
		case 239:return SYS_get_mempolicy;
		case 246:return SYS_kexec_load;
		case 247:return SYS_waitid;
		case 256:return SYS_migrate_pages;
		case 257:return SYS_openat;
		case 258:return SYS_mkdirat;
		case 259:return SYS_mknodat;
		case 260:return SYS_fchownat;
		case 262:return SYS_newfstatat;
		case 263:return SYS_unlinkat;
		case 264:return SYS_renameat;
		case 265:return SYS_linkat;
		case 266:return SYS_symlinkat;
		case 267:return SYS_readlinkat;
		case 268:return SYS_fchmodat;
		case 269:return SYS_faccessat;
		case 270:return SYS_pselect6;
		case 271:return SYS_ppoll;
		case 272:return SYS_unshare;
		case 275:return SYS_splice;
		case 276:return SYS_tee;
		case 277:return SYS_sync_file_range;
		case 278:return SYS_vmsplice;
		case 279:return SYS_move_pages;
		case 280:return SYS_utimensat;
		case 281:return SYS_epoll_pwait;
		case 283:return SYS_timerfd_create;
		case 285:return SYS_fallocate;
		case 286:return SYS_timerfd_settime;
		case 287:return SYS_timerfd_gettime;
		case 288:return SYS_accept4;
		case 289:return SYS_signalfd4;
		case 290:return SYS_eventfd2;
		case 291:return SYS_epoll_create1;
		case 292:return SYS_dup3;
		case 293:return SYS_pipe2;
		case 294:return SYS_inotify_init1;
		case 295:return SYS_preadv;
		case 296:return SYS_pwritev;
		case 298:return SYS_perf_event_open;
		case 299:return SYS_recvmmsg;
		case 302:return SYS_prlimit64;
		case 303:return SYS_name_to_handle_at;
		case 305:return SYS_clock_adjtime;
		case 306:return SYS_syncfs;
		case 307:return SYS_sendmmsg;
		case 308:return SYS_setns;
		case 309:return SYS_getcpu;
		case 310:return SYS_process_vm_readv;
		case 311:return SYS_process_vm_writev;
		case 314:return SYS_sched_setattr;
		case 316:return SYS_renameat2;
		case 317:return SYS_seccomp;
		case 318:return SYS_getrandom;
		case 319:return SYS_memfd_create;
		case 320:return SYS_kexec_file_load;
		case 324:return SYS_membarrier;
		case 325:return SYS_mlock2;
		case 326:return SYS_copy_file_range;
		case 332:return SYS_statx;
		case 334:return SYS_rseq;
		case 424:return SYS_pidfd_send_signal;
		case 425:return SYS_io_uring_setup;
		case 434:return SYS_pidfd_open;
		case 435:return SYS_clone3;
		case 436:return SYS_close_range;
		case 438:return SYS_pidfd_getfd;
		case 447:return SYS_memfd_secret;
		case 452:return SYS_fchmodat2;
		case 457:return SYS_statmount;
		case 458:return SYS_listmount;
		case 459:return SYS_lsm_get_self_attr;
		case 460:return SYS_lsm_set_self_attr;
		case 461:return SYS_lsm_list_modules;
		default:return -ENOSYS;
	}
}
#endif

static bool arm_eabi_internal_syscall(uintn_t nr){
	return (nr>=SYS_compat_socket_send&&nr<=SYS_compat_recvmmsg_time32)||
		nr==SYS_compat_fcntl32||nr==SYS_compat_fcntl64||
		nr==SYS_compat_setitimer32||nr==SYS_compat_llseek||
		nr==SYS_compat_ftruncate64||nr==SYS_compat_arm_fstatat64||
		nr==SYS_compat_pselect6_time32;
}

intn_t syscall_dispatch_arm_eabi(
	uint32_t nr,uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	uintn_t args[]={a0,a1,a2,a3,a4,a5};
	uintn_t translated=arm_eabi_syscall_number(nr);
	/* Linux ARM passes preadv/pwritev offsets as two words in r3 and r4. */
	if(nr==361||nr==362)
		args[3]=0,args[4]=a3,args[5]=a4;
	if(arm_eabi_internal_syscall(translated))
		return syscall_dispatch_internal(translated,args[0],args[1],args[2],
			args[3],args[4],args[5]);
	return syscall_dispatch(translated,args[0],args[1],args[2],
		args[3],args[4],args[5]);
}

static void syscall_set_result(cpu_context*ctx,intn_t result){
#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.x0=(uintn_t)result;
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.r0=(uintn_t)result;
#elif defined(HAVE_cpu_context_x86_64)
	ctx->x86_64.rax=(uintn_t)result;
#elif defined(HAVE_cpu_context_riscv)
	ctx->riscv.gregs[10]=(uintn_t)result;
#else
	(void)ctx;(void)result;
#endif
}

syscall_result syscall_handle(cpu_context*ctx){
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
	if((current=task_current())){
		current->trap_ctx=ctx;
		syscall_restart_clear(current);
	}
	bool binding_syscall=exec_task_owns_syscall(current,ctx);
	if(current&&seccomp_reject(current,ctx,binding_syscall)){
		current->trap_ctx=NULL;
		return SYSCALL_REJECTED;
	}
	if(binding_syscall){
		exec_fast_result fast=exec_task_fast_trap(current,ctx);
		if(fast!=EXEC_FAST_NONE){
			current->trap_ctx=NULL;
			return fast==EXEC_FAST_DONE?SYSCALL_FAST:SYSCALL_HANDLED;
		}
		if(exec_task_syscall(current,ctx)){
			security_audit_flush();
			current->trap_ctx=NULL;
			return SYSCALL_HANDLED;
		}
		/* Classification is final, even if the binding declines execution. */
		syscall_set_result(ctx,-ENOSYS);
		current->trap_ctx=NULL;
		return SYSCALL_REJECTED;
	}
	if(current)syscall_restart_begin(current,ctx);
#if defined(HAVE_cpu_context_aarch64)
	cpu->x0=(uint64_t)syscall_dispatch(cpu->x8,cpu->x0,cpu->x1,cpu->x2,cpu->x3,cpu->x4,cpu->x5);
#elif defined(HAVE_cpu_context_arm)
	cpu->r0=(uint32_t)syscall_dispatch_arm_eabi(cpu->r7,cpu->r0,cpu->r1,
		cpu->r2,cpu->r3,cpu->r4,cpu->r5);
#elif defined(HAVE_cpu_context_x86_64)
	{
		long nr=x86_64_syscall_number(cpu->rax);
		intn_t result;
		uint64_t args[]={cpu->rdi,cpu->rsi,cpu->rdx,cpu->r10,
			cpu->r8,cpu->r9};
		if(cpu->rax==56){
			args[3]=cpu->r8;
			args[4]=cpu->r10;
		}
		if(nr>=0)result=syscall_dispatch((uintn_t)nr,args[0],args[1],
			args[2],args[3],args[4],args[5]);
		else if(cpu->rax>=65536)result=syscall_dispatch((uintn_t)cpu->rax,
			args[0],args[1],args[2],args[3],args[4],args[5]);
		else result=-ENOSYS;
		cpu->rax=(uint64_t)result;
	}
#elif defined(HAVE_cpu_context_riscv)
	{
		uintn_t nr=cpu->gregs[17];
		if(ctx->arch==ARCH_RISCV32){
			if(nr==SYS_lseek)nr=SYS_compat_llseek;
			else if(nr==SYS_ftruncate)nr=SYS_compat_ftruncate64;
		}
		if(ctx->arch==ARCH_RISCV32&&nr==SYS_compat_ftruncate64)
			cpu->gregs[10]=(uintn_t)syscall_dispatch_internal(nr,
				cpu->gregs[10],0,cpu->gregs[11],cpu->gregs[12],
				cpu->gregs[13],cpu->gregs[14]);
		else cpu->gregs[10]=(uintn_t)((nr==SYS_compat_llseek||
			nr==SYS_compat_ftruncate64)?
			syscall_dispatch_internal(nr,cpu->gregs[10],cpu->gregs[11],
			cpu->gregs[12],cpu->gregs[13],cpu->gregs[14],cpu->gregs[15]):
			syscall_dispatch(nr,cpu->gregs[10],cpu->gregs[11],cpu->gregs[12],
			cpu->gregs[13],cpu->gregs[14],cpu->gregs[15]));
	}
#endif
	security_audit_flush();
	if(current){
		syscall_restart_end(current,ctx);
		current->trap_ctx=NULL;
	}
	return SYSCALL_HANDLED;
}
