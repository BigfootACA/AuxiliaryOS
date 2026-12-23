/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * POSIX file descriptor calls
 *
 * The kernel returns a negative errno; POSIX wants -1 and errno set. That
 * translation is the only thing these wrappers do, so a program written
 * against the C library sees the interface it expects while the syscall
 * layer stays the Linux one.
 *
 */

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<sys/file.h>
#include<stdarg.h>
#include<syscall.h>
#include<termios.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<signal.h>
#include<pthread.h>
#include<time.h>
#include<sys/ioctl.h>
#include<sys/utsname.h>
#include<sys/uio.h>

#if defined(__arm__)
#include<arm-syscall-nr.h>
#endif

#if WORD_SIZE==4
#define SYS_dup        23
#define SYS_dup3       24
#define SYS_fcntl      25
#if defined(__riscv)
#define SYS_flock      32
#else
#define SYS_flock      143
#endif
#define SYS_ftruncate  46
#define SYS_fsync      118
#define SYS_fdatasync  148
#define SYS_openat     56
#define SYS_close      57
#define SYS_pipe2      59
#define SYS_getdents64 61
#define SYS_lseek      62
#if defined(__arm__)
#define SYS_llseek     140
#define SYS_ftruncate64 194
#else
#define SYS_llseek     62
#define SYS_ftruncate64 46
#endif
#define SYS_read       63
#define SYS_write      64
#define SYS_pread64    180
#define SYS_pwrite64   181
#define SYS_readv      145
#define SYS_writev     146
#define SYS_preadv     361
#define SYS_pwritev    362
#define SYS_getcwd     17
#define SYS_ioctl      29
#define SYS_mkdirat    34
#define SYS_unlinkat   35
#define SYS_symlinkat  331
#define SYS_linkat     330
#define SYS_renameat   38
#if defined(__arm__)
#define SYS_renameat2  382
#else
#define SYS_renameat2  276
#endif
#define SYS_chdir      49
#define SYS_fchdir     50
#define SYS_chroot     51
#define SYS_readlinkat 332
#if defined(__arm__)
#define SYS_newfstatat ARM_EABI_SYSCALL(327)
#else
#define SYS_newfstatat 327
#endif
#define SYS_fstat      80
#define SYS_nanosleep  101
#define SYS_kill       129
#define SYS_sigsuspend 133
#define SYS_sigaction  134
#define SYS_sigmask    135
#define SYS_setpgid    154
#define SYS_getpgid    155
#define SYS_getsid     156
#define SYS_setsid     157
#define SYS_sched_yield 124
#define SYS_uname      160
#define SYS_sethostname 161
#define SYS_setdomainname 162
#define SYS_getpid     172
#define SYS_getppid    173
/* the 32 bit id calls */
#define SYS_getuid     199
#define SYS_getgid     200
#define SYS_geteuid    201
#define SYS_getegid    202
#define SYS_setreuid   203
#define SYS_setregid   204
#define SYS_getgroups  205
#define SYS_setgroups  206
#define SYS_setresuid  208
#define SYS_getresuid  209
#define SYS_setresgid  210
#define SYS_getresgid  211
#define SYS_setuid     213
#define SYS_setgid     214
#define SYS_clone      220
#if defined(__arm__)
#define SYS_execve     11
#else
#define SYS_execve     221
#endif
#define SYS_wait4      260
#define SYS_waitid     95
#define SYS_unshare    97
#define SYS_setns      268
#define SYS_perf_event_open 364
#elif defined(__x86_64__)
#define SYS_dup        32
#define SYS_dup3       292
#define SYS_fcntl      72
#define SYS_flock      73
#define SYS_ftruncate  77
#define SYS_fsync      74
#define SYS_fdatasync  75
#define SYS_openat     257
#define SYS_close      3
#define SYS_pipe2      293
#define SYS_getdents64 217
#define SYS_lseek      8
#define SYS_read       0
#define SYS_write      1
#define SYS_pread64    17
#define SYS_pwrite64   18
#define SYS_readv      19
#define SYS_writev     20
#define SYS_preadv     295
#define SYS_pwritev    296
#define SYS_getcwd     79
#define SYS_ioctl      16
#define SYS_mkdirat    258
#define SYS_unlinkat   263
#define SYS_symlinkat  266
#define SYS_linkat     265
#define SYS_renameat   264
#define SYS_renameat2  316
#define SYS_chdir      80
#define SYS_fchdir     81
#define SYS_chroot     161
#define SYS_readlinkat 267
#define SYS_newfstatat 262
#define SYS_fstat      5
#define SYS_nanosleep  35
#define SYS_kill       62
#define SYS_sigsuspend 130
#define SYS_sigaction  13
#define SYS_sigmask    14
#define SYS_setpgid    109
#define SYS_getpgid    121
#define SYS_getsid     124
#define SYS_setsid     112
#define SYS_sched_yield 24
#define SYS_uname      63
#define SYS_sethostname 170
#define SYS_setdomainname 171
#define SYS_getpid     39
#define SYS_getppid    110
#define SYS_getuid     102
#define SYS_getgid     104
#define SYS_setuid     105
#define SYS_setgid     106
#define SYS_geteuid    107
#define SYS_getegid    108
#define SYS_setreuid   113
#define SYS_setregid   114
#define SYS_getgroups  115
#define SYS_setgroups  116
#define SYS_setresuid  117
#define SYS_getresuid  118
#define SYS_setresgid  119
#define SYS_getresgid  120
#define SYS_clone      56
#define SYS_execve     59
#define SYS_wait4      61
#define SYS_waitid     247
#define SYS_unshare    272
#define SYS_setns      308
#define SYS_perf_event_open 298
#else
#define SYS_dup        23
#define SYS_dup3       24
#define SYS_fcntl      25
#define SYS_flock      32
#define SYS_ftruncate  46
#define SYS_fsync      82
#define SYS_fdatasync  83
#define SYS_openat     56
#define SYS_close      57
#define SYS_pipe2      59
#define SYS_getdents64 61
#define SYS_lseek      62
#define SYS_read       63
#define SYS_write      64
#define SYS_pread64    67
#define SYS_pwrite64   68
#define SYS_readv      65
#define SYS_writev     66
#define SYS_preadv     69
#define SYS_pwritev    70
#define SYS_getcwd     17
#define SYS_ioctl      29
#define SYS_mkdirat    34
#define SYS_unlinkat   35
#define SYS_symlinkat  36
#define SYS_linkat     37
#define SYS_renameat   38
#define SYS_renameat2  276
#define SYS_chdir      49
#define SYS_fchdir     50
#define SYS_chroot     51
#define SYS_readlinkat 78
#define SYS_newfstatat 79
#define SYS_fstat      80
#define SYS_nanosleep  101
#define SYS_kill       129
#define SYS_sigsuspend 133
#define SYS_sigaction  134
#define SYS_sigmask    135
#define SYS_setpgid    154
#define SYS_getpgid    155
#define SYS_getsid     156
#define SYS_setsid     157
#define SYS_sched_yield 124
#define SYS_uname      160
#define SYS_sethostname 161
#define SYS_setdomainname 162
#define SYS_getpid     172
#define SYS_getppid    173
#define SYS_setregid   143
#define SYS_setgid     144
#define SYS_setreuid   145
#define SYS_setuid     146
#define SYS_setresuid  147
#define SYS_getresuid  148
#define SYS_setresgid  149
#define SYS_getresgid  150
#define SYS_getgroups  158
#define SYS_setgroups  159
#define SYS_getuid     174
#define SYS_geteuid    175
#define SYS_getgid     176
#define SYS_getegid    177
#define SYS_clone      220
#define SYS_execve     221
#define SYS_wait4      260
#define SYS_waitid     95
#define SYS_unshare    97
#define SYS_setns      268
#define SYS_perf_event_open 241
#endif

#if defined(__riscv) && __riscv_xlen == 32
_Static_assert(SYS_execve == 221, "riscv32 execve syscall ABI");
#endif

extern char**environ;

// -errno into errno, and anything else straight through
static intn_t sysret(intn_t r){
	if(r<0){
		errno=(int)-r;
		return -1;
	}
	return r;
}

int close_range(unsigned first,unsigned last,int flags){
	return (int)sysret(syscall(436,(uintn_t)first,(uintn_t)last,(uintn_t)flags));
}

ssize_t pread(int fd,void*buf,size_t len,off_t off){
#if WORD_SIZE==4
	return sysret(syscall(SYS_pread64,fd,(uintn_t)buf,len,0,(uint32_t)off,(uint32_t)((uint64_t)off>>32)));
#else
	return sysret(syscall(SYS_pread64,fd,(uintn_t)buf,len,(uintn_t)off));
#endif
}

ssize_t pwrite(int fd,const void*buf,size_t len,off_t off){
#if WORD_SIZE==4
	return sysret(syscall(SYS_pwrite64,fd,(uintn_t)buf,len,0,(uint32_t)off,(uint32_t)((uint64_t)off>>32)));
#else
	return sysret(syscall(SYS_pwrite64,fd,(uintn_t)buf,len,(uintn_t)off));
#endif
}

ssize_t preadv(int fd,const struct iovec*iov,int iovcnt,off_t off){
#if defined(__arm__)
	return sysret(syscall(SYS_preadv,fd,(uintn_t)iov,iovcnt,
		(uint32_t)off,(uint32_t)((uint64_t)off>>32),0));
#elif WORD_SIZE==4
	return sysret(syscall(SYS_preadv,fd,(uintn_t)iov,iovcnt,0,
		(uint32_t)off,(uint32_t)((uint64_t)off>>32)));
#else
	return sysret(syscall(SYS_preadv,fd,(uintn_t)iov,iovcnt,(uintn_t)off));
#endif
}

ssize_t pwritev(int fd,const struct iovec*iov,int iovcnt,off_t off){
#if defined(__arm__)
	return sysret(syscall(SYS_pwritev,fd,(uintn_t)iov,iovcnt,
		(uint32_t)off,(uint32_t)((uint64_t)off>>32),0));
#elif WORD_SIZE==4
	return sysret(syscall(SYS_pwritev,fd,(uintn_t)iov,iovcnt,0,
		(uint32_t)off,(uint32_t)((uint64_t)off>>32)));
#else
	return sysret(syscall(SYS_pwritev,fd,(uintn_t)iov,iovcnt,(uintn_t)off));
#endif
}

int openat(int dirfd,const char*path,int flags,...){
	va_list va;
	unsigned mode=0;
	/*
	 * The mode argument only exists when the file may be created, and
	 * reading it otherwise would pull a value out of nowhere.
	 */
	if(flags&O_CREAT){
		va_start(va,flags);
		mode=va_arg(va,unsigned);
		va_end(va);
	}
	return (int)sysret(syscall(
		SYS_openat,(uintn_t)(intn_t)dirfd,
		(uintn_t)path,(uintn_t)flags,(uintn_t)mode
	));
}

int open(const char*path,int flags,...){
	va_list va;
	unsigned mode=0;
	if(flags&O_CREAT){
		va_start(va,flags);
		mode=va_arg(va,unsigned);
		va_end(va);
	}
	return openat(AT_FDCWD,path,flags,mode);
}

int close(int fd){
	return (int)sysret(syscall(SYS_close,(uintn_t)(intn_t)fd));
}

ssize_t read(int fd,void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_read,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}

ssize_t write(int fd,const void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_write,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}

ssize_t readv(int fd,const struct iovec*iov,int iovcnt){
	return (ssize_t)sysret(syscall(
		SYS_readv,(uintn_t)(intn_t)fd,(uintn_t)iov,(uintn_t)(intn_t)iovcnt
	));
}

ssize_t writev(int fd,const struct iovec*iov,int iovcnt){
	return (ssize_t)sysret(syscall(
		SYS_writev,(uintn_t)(intn_t)fd,(uintn_t)iov,(uintn_t)(intn_t)iovcnt
	));
}

off_t lseek(int fd,off_t off,int whence){
#if WORD_SIZE==4
	off_t result;
	intn_t r=syscall(
		SYS_llseek,(uintn_t)(intn_t)fd,
		(uintn_t)(uint32_t)((uint64_t)off>>32),(uintn_t)(uint32_t)off,
		(uintn_t)&result,(uintn_t)(intn_t)whence
	);
	if(r<0){errno=(int)-r;return (off_t)-1;}
	return result;
#else
	return (off_t)sysret(syscall(
		SYS_lseek,(uintn_t)(intn_t)fd,(uintn_t)off,(uintn_t)(intn_t)whence
	));
#endif
}

int ftruncate(int fd,off_t len){
#if WORD_SIZE==4
	return (int)sysret(syscall(
		SYS_ftruncate64,(uintn_t)(intn_t)fd,
		#if defined(__arm__)
		0,(uintn_t)(uint32_t)len,(uintn_t)(uint32_t)((uint64_t)len>>32)
		#else
		(uintn_t)(uint32_t)len,(uintn_t)(uint32_t)((uint64_t)len>>32)
		#endif
	));
#else
	return (int)sysret(syscall(
		SYS_ftruncate,(uintn_t)(intn_t)fd,(uintn_t)len
	));
#endif
}

int fsync(int fd){
	return (int)sysret(syscall(SYS_fsync,(uintn_t)(intn_t)fd));
}

int fdatasync(int fd){
	return (int)sysret(syscall(SYS_fdatasync,(uintn_t)(intn_t)fd));
}

int dup(int fd){
	return (int)sysret(syscall(SYS_dup,(uintn_t)(intn_t)fd));
}

int dup3(int old,int new,int flags){
	return (int)sysret(syscall(
		SYS_dup3,(uintn_t)(intn_t)old,
		(uintn_t)(intn_t)new,(uintn_t)flags
	));
}

int dup2(int old,int new){
	/*
	 * aarch64 has no dup2 syscall, only dup3, and the two differ on one
	 * point: dup2 of a descriptor onto itself is a successful no-op while
	 * dup3 rejects it. Every libc handles that here rather than in the
	 * kernel, so this one does too.
	 */
	if(old==new){
		// still has to fail if the descriptor is not open
		if(fcntl(old,F_GETFD)<0)return -1;
		return new;
	}
	return dup3(old,new,0);
}

int fcntl(int fd,int cmd,...){
	va_list va;
	uintn_t arg=0;
	if(cmd==F_DUPFD||cmd==F_DUPFD_CLOEXEC||cmd==F_SETFD||cmd==F_SETFL||
	   cmd==F_ADD_SEALS||cmd==F_GETLK||cmd==F_SETLK||cmd==F_SETLKW||
	   cmd==F_OFD_GETLK||cmd==F_OFD_SETLK||cmd==F_OFD_SETLKW){
		va_start(va,cmd);
		arg=va_arg(va,uintn_t);
		va_end(va);
	} else if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW || cmd == F_OFD_GETLK ||
		   cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW) {
		va_start(va, cmd);
		arg = (uintn_t)va_arg(va, void *);
		va_end(va);
	}
	return (int)sysret(syscall(
		SYS_fcntl,(uintn_t)(intn_t)fd,(uintn_t)cmd,arg
	));
}

int flock(int fd,int operation){
	return (int)sysret(syscall(
		SYS_flock,(uintn_t)(intn_t)fd,(uintn_t)operation
	));
}

int pipe2(int fds[2],int flags){
	return (int)sysret(syscall(SYS_pipe2,(uintn_t)fds,(uintn_t)flags));
}

int pipe(int fds[2]){
	return pipe2(fds,0);
}

ssize_t getdents64(int fd,void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_getdents64,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}

extern void __pthread_fork_child(void);

#define ATFORK_MAX 32U

typedef struct atfork_handler{
	void(*prepare)(void);
	void(*parent)(void);
	void(*child)(void);
}atfork_handler;

static atfork_handler atfork_handlers[ATFORK_MAX];
static size_t atfork_count;
static pthread_mutex_t atfork_lock=PTHREAD_MUTEX_INITIALIZER;

int pthread_atfork(void(*prepare)(void),void(*parent)(void),void(*child)(void)){
	int r=0;
	pthread_mutex_lock(&atfork_lock);
	if(atfork_count>=ATFORK_MAX)r=ENOMEM;
	else{
		atfork_handlers[atfork_count]=(atfork_handler){prepare,parent,child};
		__atomic_store_n(&atfork_count,atfork_count+1U,__ATOMIC_RELEASE);
	}
	pthread_mutex_unlock(&atfork_lock);
	return r;
}

pid_t fork(void){
	size_t count=__atomic_load_n(&atfork_count,__ATOMIC_ACQUIRE);
	pid_t pid;
	int saved;
	for(size_t index=count;index-->0;)if(atfork_handlers[index].prepare)atfork_handlers[index].prepare();
	pid=(pid_t)sysret(syscall(SYS_clone,SIGCHLD,0,0,0,0));
	saved=errno;
	if(!pid)__pthread_fork_child();
	for(size_t index=0;index<count;index++){
		void(*handler)(void)=pid?atfork_handlers[index].parent:atfork_handlers[index].child;
		if(handler)handler();
	}
	errno=saved;
	return pid;
}

int execve(const char*path,char*const argv[],char*const envp[]){
	return (int)sysret(syscall(SYS_execve,(uintn_t)path,(uintn_t)argv,(uintn_t)envp));
}

int execv(const char*path,char*const argv[]){ return execve(path,argv,environ); }

static const char*env_value(const char*name){
	size_t n=strlen(name),i;
	if(!environ)return NULL;
	for(i=0;environ[i];i++)if(!strncmp(environ[i],name,n)&&environ[i][n]=='=')
		return environ[i]+n+1;
	return NULL;
}

int execvp(const char*file,char*const argv[]){
	char path[512];
	const char*p,*end;
	size_t n;
	if(strchr(file,'/'))return execve(file,argv,environ);
	p=env_value("PATH");
	if(!p)p="/bin:/sbin";
	while(1){
		end=strchrnul(p,':');
		n=end-p;
		if(n==0)n=1,p=".";
		if(n+strlen(file)+2<sizeof(path)){
			memcpy(path,p,n),path[n]='/';
			strlcpy(path+n+1,file,sizeof(path)-n-1);
			execve(path,argv,environ);
		}
		if(!*end)break;
		p=end+1;
	}
	errno=ENOENT;
	return -1;
}

pid_t getpid(void){ return (pid_t)sysret(syscall(SYS_getpid)); }
pid_t getppid(void){ return (pid_t)sysret(syscall(SYS_getppid)); }
pid_t getpgid(pid_t pid){ return (pid_t)sysret(syscall(SYS_getpgid,(uintn_t)pid)); }
pid_t getpgrp(void){ return getpgid(0); }
int setpgid(pid_t pid,pid_t pgid){ return (int)sysret(syscall(SYS_setpgid,(uintn_t)pid,(uintn_t)pgid)); }
pid_t getsid(pid_t pid){ return (pid_t)sysret(syscall(SYS_getsid,(uintn_t)pid)); }
pid_t setsid(void){ return (pid_t)sysret(syscall(SYS_setsid)); }
int sched_yield(void){ return (int)sysret(syscall(SYS_sched_yield)); }

uid_t getuid(void){ return (uid_t)syscall(SYS_getuid); }
uid_t geteuid(void){ return (uid_t)syscall(SYS_geteuid); }
gid_t getgid(void){ return (gid_t)syscall(SYS_getgid); }
gid_t getegid(void){ return (gid_t)syscall(SYS_getegid); }
extern void __ipcbus_credentials_changed(void) __attribute__((weak));
static void credentials_changed(void){
	if(__ipcbus_credentials_changed)__ipcbus_credentials_changed();
}
int setuid(uid_t uid){
	int r=(int)sysret(syscall(SYS_setuid,(uintn_t)uid));
	if(!r)credentials_changed();
	return r;
}
int setgid(gid_t gid){
	int r=(int)sysret(syscall(SYS_setgid,(uintn_t)gid));
	if(!r)credentials_changed();
	return r;
}
int setreuid(uid_t r,uid_t e){
	int rc=(int)sysret(syscall(SYS_setreuid,(uintn_t)r,(uintn_t)e));
	if(!rc)credentials_changed();
	return rc;
}
int setregid(gid_t r,gid_t e){
	int rc=(int)sysret(syscall(SYS_setregid,(uintn_t)r,(uintn_t)e));
	if(!rc)credentials_changed();
	return rc;
}
// the effective id alone: setreuid would set the saved one to it too, and the old one could not be taken back
int seteuid(uid_t e){ return setresuid((uid_t)-1,e,(uid_t)-1); }
int setegid(gid_t e){ return setresgid((gid_t)-1,e,(gid_t)-1); }
int setresuid(uid_t r,uid_t e,uid_t s){
	int rc=(int)sysret(syscall(SYS_setresuid,(uintn_t)r,(uintn_t)e,(uintn_t)s));
	if(!rc)credentials_changed();
	return rc;
}
int setresgid(gid_t r,gid_t e,gid_t s){
	int rc=(int)sysret(syscall(SYS_setresgid,(uintn_t)r,(uintn_t)e,(uintn_t)s));
	if(!rc)credentials_changed();
	return rc;
}
int getresuid(uid_t*r,uid_t*e,uid_t*s){ return (int)sysret(syscall(SYS_getresuid,(uintn_t)r,(uintn_t)e,(uintn_t)s)); }
int getresgid(gid_t*r,gid_t*e,gid_t*s){ return (int)sysret(syscall(SYS_getresgid,(uintn_t)r,(uintn_t)e,(uintn_t)s)); }
int getgroups(int size,gid_t list[]){ return (int)sysret(syscall(SYS_getgroups,(uintn_t)size,(uintn_t)list)); }
int setgroups(size_t size,const gid_t*list){
	int rc=(int)sysret(syscall(SYS_setgroups,(uintn_t)size,(uintn_t)list));
	if(!rc)credentials_changed();
	return rc;
}

pid_t waitpid(pid_t pid,int*status,int options){
	return (pid_t)sysret(syscall(SYS_wait4,(uintn_t)pid,(uintn_t)status,(uintn_t)options,0));
}
pid_t wait(int*status){ return waitpid(-1,status,0); }
int waitid(int which,pid_t pid,siginfo_t*info,int options){
	return (int)sysret(syscall(
		SYS_waitid,(uintn_t)which,(uintn_t)pid,
		(uintn_t)info,(uintn_t)options,0,0
	));
}

int chdir(const char*path){ return (int)sysret(syscall(SYS_chdir,(uintn_t)path)); }
int fchdir(int fd){ return (int)sysret(syscall(SYS_fchdir,(uintn_t)fd)); }
int chroot(const char*path){ return (int)sysret(syscall(SYS_chroot,(uintn_t)path)); }
char*getcwd(char*buf,size_t len){
	if(sysret(syscall(SYS_getcwd,(uintn_t)buf,(uintn_t)len))<0)return NULL;
	return buf;
}
int mkdir(const char*path,mode_t mode){ return (int)sysret(syscall(SYS_mkdirat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,(uintn_t)mode)); }
int mkdirat(int dirfd,const char*path,mode_t mode){
	return (int)sysret(syscall(SYS_mkdirat,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)mode));
}
int unlink(const char*path){ return (int)sysret(syscall(SYS_unlinkat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,0)); }
int unlinkat(int dir,const char*path,int flags){
	return (int)sysret(syscall(SYS_unlinkat,(uintn_t)(intn_t)dir,(uintn_t)path,(uintn_t)flags));
}
int linkat(int olddir,const char*oldpath,int newdir,const char*newpath,int flags){
	return (int)sysret(syscall(SYS_linkat,(uintn_t)(intn_t)olddir,(uintn_t)oldpath,
		(uintn_t)(intn_t)newdir,(uintn_t)newpath,(uintn_t)flags));
}
int link(const char*oldpath,const char*newpath){
	return linkat(AT_FDCWD,oldpath,AT_FDCWD,newpath,0);
}
int renameat(int olddir,const char*old,int newdir,const char*new){
	return (int)sysret(syscall(SYS_renameat,(uintn_t)(intn_t)olddir,(uintn_t)old,
		(uintn_t)(intn_t)newdir,(uintn_t)new));
}
int renameat2(int olddir,const char*old,int newdir,const char*new,unsigned flags){
	return (int)sysret(syscall(SYS_renameat2,(uintn_t)(intn_t)olddir,
		(uintn_t)old,(uintn_t)(intn_t)newdir,(uintn_t)new,(uintn_t)flags));
}
int rmdir(const char*path){ return (int)sysret(syscall(SYS_unlinkat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,AT_REMOVEDIR)); }
int symlink(const char*target,const char*path){ return (int)sysret(syscall(SYS_symlinkat,(uintn_t)target,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path)); }
int symlinkat(const char*target,int dirfd,const char*path){
	return (int)sysret(syscall(SYS_symlinkat,(uintn_t)target,(uintn_t)(intn_t)dirfd,(uintn_t)path));
}
ssize_t readlink(const char*path,char*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_readlinkat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,
		(uintn_t)buf,(uintn_t)len
	));
}
ssize_t readlinkat(int dirfd,const char*path,char*buf,size_t len){
	return (ssize_t)sysret(syscall(SYS_readlinkat,(uintn_t)(intn_t)dirfd,
		(uintn_t)path,(uintn_t)buf,(uintn_t)len));
}
int rename(const char*old,const char*new){
	return (int)sysret(syscall(
		SYS_renameat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)old,
		(uintn_t)(intn_t)AT_FDCWD,(uintn_t)new
	));
}
int fstat(int fd,struct stat*st){ return (int)sysret(syscall(SYS_fstat,(uintn_t)(intn_t)fd,(uintn_t)st)); }
int stat(const char*path,struct stat*st){ return (int)sysret(syscall(SYS_newfstatat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,(uintn_t)st,0)); }
int lstat(const char*path,struct stat*st){
	return (int)sysret(syscall(
		SYS_newfstatat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)path,
		(uintn_t)st,AT_SYMLINK_NOFOLLOW
	));
}
int fstatat(int dirfd,const char*path,struct stat*st,int flags){
	return (int)sysret(syscall(
		SYS_newfstatat,(uintn_t)(intn_t)dirfd,(uintn_t)path,
		(uintn_t)st,(uintn_t)flags
	));
}

int ioctl(int fd,unsigned long action,...){
	va_list va;uintn_t arg;
	va_start(va,action);arg=va_arg(va,uintn_t);va_end(va);
	return (int)sysret(syscall(SYS_ioctl,(uintn_t)(intn_t)fd,(uintn_t)action,arg));
}

int perf_event_open(
	const struct perf_event_attr*attr,pid_t pid,int cpu,
	int group_fd,unsigned long flags
){
	return (int)sysret(syscall(
		SYS_perf_event_open,(uintn_t)attr,(uintn_t)pid,(uintn_t)cpu,
		(uintn_t)group_fd,(uintn_t)flags
	));
}

speed_t cfgetispeed(const struct termios*t){
	return t?(speed_t)(t->c_cflag&CBAUD):B0;
}

speed_t cfgetospeed(const struct termios*t){
	return cfgetispeed(t);
}

int cfsetispeed(struct termios*t,speed_t speed){
	if(!t||speed>CBAUD){errno=EINVAL;return -1;}
	t->c_cflag=(t->c_cflag&~CBAUD)|speed;
	return 0;
}

int cfsetospeed(struct termios*t,speed_t speed){
	return cfsetispeed(t,speed);
}

int cfsetspeed(struct termios*t,speed_t speed){
	return cfsetispeed(t,speed);
}

void cfmakeraw(struct termios*t){
	if(!t)return;
	t->c_iflag&=~(IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|ICRNL|IXON|IXOFF|IXANY);
	t->c_oflag&=~OPOST;
	t->c_cflag&=~(CSIZE|PARENB);
	t->c_cflag|=CS8;
	t->c_lflag&=~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
	t->c_cc[VMIN]=1;
	t->c_cc[VTIME]=0;
}

int tcgetattr(int fd,struct termios*t){ return ioctl(fd,TCGETS,t); }
int tcsetattr(int fd,int action,const struct termios*t){
	unsigned long cmd=action==TCSADRAIN?TCSETSW:(action==TCSAFLUSH?TCSETSF:TCSETS);
	return ioctl(fd,cmd,t);
}
pid_t tcgetpgrp(int fd){ pid_t pgid;if(ioctl(fd,TIOCGPGRP,&pgid)<0)return -1;return pgid; }
int tcsetpgrp(int fd,pid_t pgid){ return ioctl(fd,TIOCSPGRP,&pgid); }
int tcflush(int fd,int queue){ return ioctl(fd,TCFLSH,(uintn_t)(intn_t)queue); }
int isatty(int fd){ struct termios t;return tcgetattr(fd,&t)==0; }

int kill(pid_t pid,int sig){ return (int)sysret(syscall(SYS_kill,(uintn_t)pid,(uintn_t)sig)); }
int sigaction(int sig,const struct sigaction*act,struct sigaction*old){ return (int)sysret(syscall(SYS_sigaction,(uintn_t)sig,(uintn_t)act,(uintn_t)old,8)); }
void(*signal(int sig,void(*handler)(int)))(int){
	struct sigaction act={.sa_handler=handler},old;
	if(sigaction(sig,&act,&old)<0)return SIG_ERR;
	return old.sa_handler;
}
int sigprocmask(int how,const sigset_t*set,sigset_t*old){ return (int)sysret(syscall(SYS_sigmask,(uintn_t)how,(uintn_t)set,(uintn_t)old,8)); }
static uint64_t sigset_value(const sigset_t*set){
	#if __SIZEOF_POINTER__==4
	return (uint64_t)set->bits[0]|((uint64_t)set->bits[1]<<32);
	#else
	return *set;
	#endif
}
static void sigset_set_value(sigset_t*set,uint64_t value){
	#if __SIZEOF_POINTER__==4
	set->bits[0]=(uint32_t)value;
	set->bits[1]=(uint32_t)(value>>32);
	#else
	*set=value;
	#endif
}
int sigemptyset(sigset_t*set){
	if(!set){errno=EINVAL;return -1;}
	sigset_set_value(set,0);
	return 0;
}
int sigfillset(sigset_t*set){
	if(!set){errno=EINVAL;return -1;}
	sigset_set_value(set,~(uint64_t)0);
	return 0;
}
int sigaddset(sigset_t*set,int sig){
	if(!set||sig<1||sig>64){errno=EINVAL;return -1;}
	sigset_set_value(set,sigset_value(set)|(1ULL<<(sig-1)));
	return 0;
}
int sigdelset(sigset_t*set,int sig){
	if(!set||sig<1||sig>64){errno=EINVAL;return -1;}
	sigset_set_value(set,sigset_value(set)&~(1ULL<<(sig-1)));
	return 0;
}
int sigismember(const sigset_t*set,int sig){
	if(!set||sig<1||sig>64){errno=EINVAL;return -1;}
	return (sigset_value(set)>>(sig-1))&1;
}
int sigsuspend(const sigset_t*mask){ return (int)sysret(syscall(SYS_sigsuspend,(uintn_t)mask,8)); }
int raise(int sig){ return kill(getpid(),sig); }

int nanosleep(const struct timespec*request,struct timespec*remaining){
	return (int)sysret(syscall(
		SYS_nanosleep,(uintn_t)request,(uintn_t)remaining
	));
}
int usleep(unsigned usec){
	struct timespec ts={
		.tv_sec=(time_t)(usec/1000000),
		.tv_nsec=(int64_t)(usec%1000000)*1000,
	};
	return nanosleep(&ts,NULL);
}
unsigned sleep(unsigned seconds){ return usleep(seconds*1000000U)<0?seconds:0; }
int pause(void){
	sigset_t mask;
	if(sigprocmask(SIG_SETMASK,NULL,&mask)<0)return -1;
	return (int)sysret(syscall(SYS_sigsuspend,(uintn_t)&mask,8));
}
int uname(struct utsname*name){ return (int)sysret(syscall(SYS_uname,(uintn_t)name)); }

// what uname says of it, cut to len with ENAMETOOLONG as glibc does
static int uts_copy(const char*from,char*name,size_t len){
	size_t n=strlen(from);
	if(!name&&len){
		errno=EFAULT;
		return -1;
	}
	if(n>=len){
		if(len){
			memcpy(name,from,len-1);
			name[len-1]=0;
		}
		errno=ENAMETOOLONG;
		return -1;
	}
	memcpy(name,from,n+1);
	return 0;
}

int gethostname(char*name,size_t len){
	struct utsname uts;
	return uname(&uts)?-1:uts_copy(uts.nodename,name,len);
}

int getdomainname(char*name,size_t len){
	struct utsname uts;
	return uname(&uts)?-1:uts_copy(uts.domainname,name,len);
}

int sethostname(const char*name,size_t len){
	return (int)sysret(syscall(SYS_sethostname,(uintn_t)name,(uintn_t)len));
}

int setdomainname(const char*name,size_t len){
	return (int)sysret(syscall(SYS_setdomainname,(uintn_t)name,(uintn_t)len));
}

// a new user namespace takes the role away, though the ids read the same
int unshare(int flags){
	int rc=(int)sysret(syscall(SYS_unshare,(uintn_t)flags));
	if(!rc)credentials_changed();
	return rc;
}

int setns(int fd,int nstype){
	int rc=(int)sysret(syscall(SYS_setns,(uintn_t)fd,(uintn_t)nstype));
	if(!rc)credentials_changed();
	return rc;
}
