/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Focused regression for the Linux ABI calls added around the native set. */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/time.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<syscall.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define NR_inotify_init1 26
#define NR_flock 32
#define NR_linkat 37
#define NR_truncate 45
#define NR_fallocate 47
#define NR_fchdir 50
#define NR_chroot 51
#define NR_sendfile 71
#define NR_vmsplice 75
#define NR_splice 76
#define NR_tee 77
#define NR_pselect6 72
#define NR_pselect6_time64 413
#define NR_sync_file_range 84
#define NR_utimensat 88
#define NR_utimensat_time64 412
#define NR_waitid 95
#define NR_capget 90
#define NR_capset 91
#define NR_personality 92
#define NR_getitimer 102
#define NR_setitimer 103
#define NR_sched_setparam 118
#define NR_sched_setscheduler 119
#define NR_sched_getscheduler 120
#define NR_sched_getparam 121
#define NR_sched_setaffinity 122
#define NR_sched_getaffinity 123
#define NR_sched_get_priority_max 125
#define NR_sched_get_priority_min 126
#define NR_times 153
#define NR_getcpu 168
#define NR_sysinfo 179
#define NR_msync 227
#define NR_mlock 228
#define NR_munlock 229
#define NR_mlockall 230
#define NR_munlockall 231
#define NR_mincore 232
#define NR_madvise 233
#define NR_name_to_handle_at 264
#define NR_syncfs 267
#define NR_process_vm_readv 270
#define NR_process_vm_writev 271
#define NR_renameat2 276
#define NR_membarrier 283
#define NR_copy_file_range 285
#define NR_statx 291
#define NR_rseq 293
#define NR_pidfd_send_signal 424
#define NR_io_uring_setup 425
#define NR_pidfd_open 434
#define NR_clone3 435
#define NR_close_range 436
#define NR_pidfd_getfd 438
#define NR_memfd_secret 447
#define NR_prlimit64 261

#define RENAME_NOREPLACE 1
#define STATX_BASIC_STATS 0x7ffU
#define MS_SYNC 4
#define MCL_CURRENT 1
#define MCL_FUTURE 2
#define MADV_DONTNEED 4
#define P_PID 1
#define WEXITED 4

struct statx_timestamp{
	int64_t tv_sec;
	uint32_t tv_nsec;
	int32_t reserved;
};

struct statx{
	uint32_t stx_mask;
	uint32_t stx_blksize;
	uint64_t stx_attributes;
	uint32_t stx_nlink;
	uint32_t stx_uid;
	uint32_t stx_gid;
	uint16_t stx_mode;
	uint16_t spare0;
	uint64_t stx_ino;
	uint64_t stx_size;
	uint64_t stx_blocks;
	uint64_t stx_attributes_mask;
	struct statx_timestamp stx_atime;
	struct statx_timestamp stx_btime;
	struct statx_timestamp stx_ctime;
	struct statx_timestamp stx_mtime;
	uint32_t stx_rdev_major;
	uint32_t stx_rdev_minor;
	uint32_t stx_dev_major;
	uint32_t stx_dev_minor;
	uint64_t spare2[14];
};

struct select_fdset{
	unsigned long bits[16];
};

struct select_sigmask{
	uint64_t mask;
	uint64_t size;
};

struct linux_sysinfo{
	int64_t uptime;
	uint64_t loads[3];
	uint64_t totalram;
	uint64_t freeram;
	uint64_t sharedram;
	uint64_t bufferram;
	uint64_t totalswap;
	uint64_t freeswap;
	uint16_t procs;
	uint16_t pad;
	uint64_t totalhigh;
	uint64_t freehigh;
	uint32_t mem_unit;
};

struct linux_tms{
	int64_t tms_utime;
	int64_t tms_stime;
	int64_t tms_cutime;
	int64_t tms_cstime;
};

struct kernel_itimerval{
	struct timeval it_interval;
	struct timeval it_value;
};

struct cap_header{
	uint32_t version;
	int32_t pid;
};

struct cap_data{
	uint32_t effective;
	uint32_t permitted;
	uint32_t inheritable;
};

struct user_rlimit64{
	uint64_t cur;
	uint64_t max;
};

struct wait_siginfo{
	int32_t si_signo;
	int32_t si_errno;
	int32_t si_code;
	int32_t pad0;
	int32_t si_pid;
	uint32_t si_uid;
	int32_t si_status;
	uint8_t rest[100];
};

struct clone_args{
	uint64_t flags;
	uint64_t pidfd;
	uint64_t child_tid;
	uint64_t parent_tid;
	uint64_t exit_signal;
	uint64_t stack;
	uint64_t stack_size;
	uint64_t tls;
	uint64_t set_tid;
	uint64_t set_tid_size;
	uint64_t cgroup;
};

#define DIR_ "/tmp/ktest-syscall-linux"

static void file_calls(void){
	char a[128],b[128],c[128];
	struct stat st;
	struct statx stx;
	struct timespec times[2]={{123,0},{456,0}};
	off_t in_off=0,out_off=0;
	char buf[32];
	int fd,out,dir;

	snprintf(a,sizeof(a),"%s/a",DIR_);
	snprintf(b,sizeof(b),"%s/b",DIR_);
	snprintf(c,sizeof(c),"%s/c",DIR_);
	unlink(a),unlink(b),unlink(c);
	fd=open(a,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create a regular file");
	if(fd>=0)close(fd);
	fd=open(a,O_RDWR);
	check(fd>=0&&write(fd,"0123456789",10)==10,"write the file");
	check(syscall(NR_utimensat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)times,0,0,0)==0,"utimensat sets both timestamps");
	check(syscall(NR_utimensat_time64,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)times,0,0,0)==0,"utimensat_time64 sets both timestamps");
	check(stat(a,&st)==0&&st.st_atime==123&&st.st_mtime==456,
		"stat sees the timestamps");
	check(syscall(NR_statx,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,0,
		STATX_BASIC_STATS,(uintn_t)&stx,0)==0,"statx succeeds");
	check(stx.stx_mask==STATX_BASIC_STATS&&stx.stx_size==10&&
		S_ISREG(stx.stx_mode),"statx reports basic metadata");
	check(syscall(NR_syncfs,(uintn_t)fd,0,0,0,0,0)==0,"syncfs succeeds");
	check(syscall(NR_sync_file_range,(uintn_t)fd,0,0,0,0,0)==0,
		"sync_file_range succeeds");
	check(syscall(NR_fallocate,(uintn_t)fd,0,0,0,0,0)==-EOPNOTSUPP,
		"fallocate reports an unsupported filesystem");
	check(syscall(NR_flock,(uintn_t)fd,8,0,0,0,0)==0,"flock unlock succeeds");
	close(fd);

	fd=open(b,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create sendfile target");
	if(fd>=0)close(fd);
	fd=open(a,O_RDONLY),out=open(b,O_RDWR);
	check(syscall(NR_sendfile,(uintn_t)out,(uintn_t)fd,0,10,0,0)==10,
		"sendfile moves the bytes");
	close(fd),close(out);
	fd=open(b,O_RDONLY);
	memset(buf,0,sizeof(buf));
	check(read(fd,buf,10)==10&&!memcmp(buf,"0123456789",10),
		"sendfile target has the original data");
	close(fd);
	fd=open(a,O_RDONLY),out=open(c,O_CREAT|O_RDWR|O_TRUNC,0644);
	{
		off_t offset=2;
		check(syscall(NR_sendfile,(uintn_t)out,(uintn_t)fd,
			(uintn_t)&offset,5,0,0)==5&&offset==7,
			"sendfile advances an explicit input offset");
	}
	close(fd),close(out);

	fd=open(c,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create copy target");
	if(fd>=0)close(fd);
	fd=open(a,O_RDONLY),out=open(c,O_RDWR);
	check(syscall(NR_copy_file_range,(uintn_t)fd,(uintn_t)&in_off,
		(uintn_t)out,(uintn_t)&out_off,10,0)==10,
		"copy_file_range moves the bytes");
	check(in_off==10&&out_off==10,
		"copy_file_range advances both explicit offsets");
	close(fd),close(out);

	check(syscall(NR_truncate,(uintn_t)a,3,0,0,0,0)==0,"truncate succeeds");
	check(stat(a,&st)==0&&st.st_size==3,"truncate changed the size");

	check(syscall(NR_renameat2,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)(intn_t)AT_FDCWD,(uintn_t)b,RENAME_NOREPLACE,0)==-EEXIST,
		"RENAME_NOREPLACE refuses an existing target");
	unlink(b);
	check(syscall(NR_renameat2,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)(intn_t)AT_FDCWD,(uintn_t)b,RENAME_NOREPLACE,0)==0,
		"RENAME_NOREPLACE renames onto a free name");
	check(access(a,F_OK)!=0&&access(b,F_OK)==0,"rename moved the file");

	dir=open(DIR_,O_RDONLY|O_DIRECTORY);
	check(dir>=0&&syscall(NR_fchdir,(uintn_t)dir,0,0,0,0,0)==0,
		"fchdir accepts a directory descriptor");
	close(dir);
	chdir("/");

	pid_t child=fork();
	if(child==0)_exit(syscall(NR_chroot,(uintn_t)"/",0,0,0,0,0)==0?0:1);
	int status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"chroot accepts the current root");

	int null1=open("/dev/null",O_RDONLY),null2=open("/dev/null",O_RDONLY);
	check(null1>=0&&null2>=0&&
		syscall(NR_close_range,(uintn_t)null1,(uintn_t)null2,0,0,0,0)==0,
		"close_range closes an inclusive range");
	check(fcntl(null2,F_GETFD)==-1&&errno==EBADF,
		"the range's last descriptor is gone");
	check(syscall(NR_close_range,1000,1002,0,0,0,0)==0,
		"close_range ignores descriptors that are not open");
	check(syscall(NR_linkat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)b,
		(uintn_t)(intn_t)AT_FDCWD,(uintn_t)c,0,0)==-ENOSYS,
		"linkat reports no hard-link driver");
	check(syscall(NR_inotify_init1,0,0,0,0,0,0)==-ENOSYS,
		"inotify reports no event source");
	unlink(b),unlink(c);
}

static void mm_calls(void){
	char*pages=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	unsigned char vec[2]={0};
	check(pages!=MAP_FAILED,"mmap two anonymous pages");
	pages[0]='x';
	check(syscall(NR_mincore,(uintn_t)pages,4096,(uintn_t)vec,0,0,0)==0&&
		(vec[0]&1),"mincore sees the touched page");
	check(syscall(NR_mlock,(uintn_t)pages,0,0,0,0,0)==0,
		"mlock accepts a zero length");
	check(syscall(NR_mlock,(uintn_t)pages,4096,0,0,0,0)==0,"mlock succeeds");
	check(syscall(NR_munlock,(uintn_t)pages,4096,0,0,0,0)==0,
		"munlock succeeds");
	check(syscall(NR_mlockall,MCL_CURRENT|MCL_FUTURE,0,0,0,0,0)==0,
		"mlockall succeeds");
	check(syscall(NR_munlockall,0,0,0,0,0,0)==0,"munlockall succeeds");
	check(syscall(NR_msync,(uintn_t)pages,4096,MS_SYNC,0,0,0)==0,
		"msync succeeds on a mapped range");
	check(syscall(NR_madvise,(uintn_t)pages,4096,MADV_DONTNEED,0,0,0)==0,
		"madvise DONTNEED succeeds");
	check(pages[0]==0,"MADV_DONTNEED discarded the private page");
	munmap(pages,2*4096);
}

static void data_movement_calls(void){
	char a[128],b[128],buf[8];
	struct iovec vec;
	int p[2],fd;

	snprintf(a,sizeof(a),"%s/splice",DIR_);
	snprintf(b,sizeof(b),"%s/target",DIR_);
	unlink(a),unlink(b);
	fd=open(a,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create splice source");
	if(fd>=0)close(fd);
	fd=open(a,O_RDWR);
	check(fd>=0&&write(fd,"hello",5)==5&&lseek(fd,0,SEEK_SET)==0,
		"write the splice source");
	check(pipe(p)==0,"create the splice target pipe");
	check(syscall(NR_splice,(uintn_t)fd,0,(uintn_t)p[1],0,5,0)==5,
		"splice moves a file into a pipe");
	memset(buf,0,sizeof(buf));
	check(read(p[0],buf,5)==5&&!memcmp(buf,"hello",5),"the splice pipe has the data");
	close(p[0]),close(p[1]),close(fd);

	fd=open(b,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create splice target");
	if(fd>=0)close(fd);
	fd=open(b,O_RDWR);
	check(pipe(p)==0&&write(p[1],"world",5)==5,"create a splice source pipe");
	check(syscall(NR_splice,(uintn_t)p[0],0,(uintn_t)fd,0,5,0)==5,
		"splice moves a pipe into a file");
	memset(buf,0,sizeof(buf));
	check(lseek(fd,0,SEEK_SET)==0&&read(fd,buf,5)==5&&!memcmp(buf,"world",5),
		"the splice file has the data");
	close(p[0]),close(p[1]),close(fd);

	{
		int in[2],out[2];
		check(pipe(in)==0&&pipe(out)==0,"create both tee pipes");
		check(write(in[1],"hello",5)==5,"fill the tee source");
		fd=open(a,O_RDONLY);
		check(fd>=0&&syscall(NR_tee,(uintn_t)fd,(uintn_t)out[1],5,0,0,0)==-EINVAL,
			"tee rejects a non-pipe input");
		close(fd);
		check(syscall(NR_tee,(uintn_t)in[0],(uintn_t)out[1],5,0,0,0)==5,
			"tee duplicates a pipe without consuming it");
		memset(buf,0,sizeof(buf));
		check(read(in[0],buf,5)==5&&!memcmp(buf,"hello",5),
			"the tee source still has the data");
		memset(buf,0,sizeof(buf));
		check(read(out[0],buf,5)==5&&!memcmp(buf,"hello",5),
			"the tee destination has the data");
		close(in[0]),close(in[1]),close(out[0]),close(out[1]);
	}

	check(pipe(p)==0,"create the vmsplice pipe");
	vec=(struct iovec){"hello",5};
	check(syscall(NR_vmsplice,(uintn_t)p[1],(uintn_t)&vec,1,0,0,0)==5,
		"vmsplice moves user pages into a pipe");
	memset(buf,0,sizeof(buf));
	check(read(p[0],buf,5)==5&&!memcmp(buf,"hello",5),
		"the vmsplice pipe has the data");
	close(p[0]),close(p[1]);
	{
		unsigned char set[16]={0};
		struct timespec timeout={0,0};
		check(pipe(p)==0,"create the pselect probe pipe");
		check(write(p[1],"x",1)==1,"fill the pselect probe pipe");
		set[(unsigned)p[0]/8]|=1U<<((unsigned)p[0]%8);
		check(syscall(NR_pselect6,(uintn_t)(p[0]+1),(uintn_t)set,0,0,
			(uintn_t)&timeout,0)==1&&(set[(unsigned)p[0]/8]&
			(1U<<((unsigned)p[0]%8))),"pselect6 reads a short fd set");
		close(p[0]),close(p[1]);
	}
	unlink(a),unlink(b);
}

static void process_calls(void){
	struct linux_tms tms;
	struct linux_sysinfo si;
	struct kernel_itimerval it={0};
	struct cap_header ch={0x20080522,0};
	struct cap_data caps[2];
	struct wait_siginfo wi;
	struct clone_args ca={0};
	struct iovec li,ri;
	struct select_fdset rf;
	struct select_sigmask sig={0,8};
	struct timespec timeout={0,0};
	uint32_t cpu=99,node=99;
	uint64_t mask=0;
	char src[8]="hello",dst[8]={0},src2[8]="world",dst2[8]={0};
	int param=0,fd,pipefd[2],status=0;
	intn_t r;
	struct user_rlimit64 limits={0},saved={0};

	check(syscall(NR_getcpu,(uintn_t)&cpu,(uintn_t)&node,0,0,0,0)==0&&
		node==0,"getcpu reports a node");
	check(syscall(NR_times,(uintn_t)&tms,0,0,0,0,0)>=0,"times succeeds");
	check(syscall(NR_sysinfo,(uintn_t)&si,0,0,0,0,0)==0&&si.totalram>0,
		"sysinfo reports memory");
	check(syscall(NR_sched_getaffinity,0,8,(uintn_t)&mask,0,0,0)==8&&mask,
		"sched_getaffinity returns a non-empty mask");
	check(syscall(NR_sched_setaffinity,0,8,(uintn_t)&mask,0,0,0)==0,
		"sched_setaffinity accepts the current mask");
	check(syscall(NR_sched_getparam,0,(uintn_t)&param,0,0,0,0)==0&&
		param==0,"sched_getparam reports priority zero");
	check(syscall(NR_sched_setparam,0,(uintn_t)&param,0,0,0,0)==0,
		"sched_setparam accepts priority zero");
	check(syscall(NR_sched_getscheduler,0,0,0,0,0,0)>=0,
		"sched_getscheduler returns a policy");
	check(syscall(NR_sched_get_priority_max,0,0,0,0,0,0)==0&&
		syscall(NR_sched_get_priority_min,0,0,0,0,0,0)==0,
		"OTHER priority range is zero");
	check(syscall(NR_capget,(uintn_t)&ch,(uintn_t)caps,0,0,0,0)==0&&
		!caps[0].effective&&!caps[0].permitted,"capget returns an empty set");
	check(syscall(NR_capset,(uintn_t)&ch,(uintn_t)caps,0,0,0,0)==0,
		"capset accepts the empty set");
	check(syscall(NR_personality,0xffffffffU,0,0,0,0,0)>=0,
		"personality query succeeds");
	check(syscall(NR_getitimer,0,(uintn_t)&it,0,0,0,0)==0,
		"getitimer succeeds");
	check(syscall(NR_setitimer,0,(uintn_t)&it,0,0,0,0)==0,
		"setitimer disarms the real timer");

	fd=(int)syscall(NR_pidfd_open,(uintn_t)getpid(),0,0,0,0,0);
	check(fd>=0,"pidfd_open succeeds for self");
	check(syscall(NR_pidfd_send_signal,(uintn_t)fd,0,0,0,0,0)==0,
		"pidfd_send_signal validates signal zero");
	check(syscall(NR_pidfd_getfd,(uintn_t)fd,0,0,0,0,0)==-EPERM,
		"pidfd_getfd is denied without a ptrace model");
	close(fd);

	li=(struct iovec){dst,sizeof(dst)};
	ri=(struct iovec){src,sizeof(src)};
	r=syscall(NR_process_vm_readv,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)&ri,1,0);
	if(r!=(intn_t)sizeof(dst))printf("process_vm_readv returned %ld\n",(long)r);
	check(r==(intn_t)sizeof(dst)&&!memcmp(dst,"hello",5),
		"process_vm_readv reads another address space");
	li=(struct iovec){src2,sizeof(src2)};
	ri=(struct iovec){dst2,sizeof(dst2)};
	r=syscall(NR_process_vm_writev,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)&ri,1,0);
	if(r!=(intn_t)sizeof(src2))printf("process_vm_writev returned %ld\n",(long)r);
	check(r==(intn_t)sizeof(src2)&&!memcmp(dst2,"world",5),
		"process_vm_writev writes another address space");

	check(pipe(pipefd)==0&&write(pipefd[1],"x",1)==1,"create a ready pipe");
	memset(&rf,0,sizeof(rf));
	rf.bits[(unsigned)pipefd[0]/64]|=1UL<<((unsigned)pipefd[0]%64);
	r=syscall(NR_pselect6,(uintn_t)pipefd[0]+1,(uintn_t)&rf,0,0,
		(uintn_t)&timeout,(uintn_t)&sig);
	check(r==1&&(rf.bits[(unsigned)pipefd[0]/64]&
		(1UL<<((unsigned)pipefd[0]%64))),"pselect6 reports the ready read fd");
	memset(&rf,0,sizeof(rf));
	rf.bits[(unsigned)pipefd[0]/64]|=1UL<<((unsigned)pipefd[0]%64);
	r=syscall(NR_pselect6_time64,(uintn_t)pipefd[0]+1,(uintn_t)&rf,0,0,
		(uintn_t)&timeout,(uintn_t)&sig);
	check(r==1&&(rf.bits[(unsigned)pipefd[0]/64]&
		(1UL<<((unsigned)pipefd[0]%64))),
		"pselect6_time64 reports the ready read fd");
	close(pipefd[0]),close(pipefd[1]);

	check(syscall(NR_prlimit64,0,7,(uintn_t)&saved,0,0,0)==0,
		"prlimit64 reads a limit");
	limits=(struct user_rlimit64){1048576,1048576};
	check(syscall(NR_prlimit64,0,7,(uintn_t)&limits,0,0,0)==0,
		"prlimit64 raises a limit above the descriptor table");
	limits=(struct user_rlimit64){1048577,1048577};
	check(syscall(NR_prlimit64,0,7,(uintn_t)&limits,0,0,0)==-EPERM,
		"prlimit64 rejects a limit above Linux's descriptor maximum");
	check(syscall(NR_prlimit64,0,7,(uintn_t)&saved,0,0,0)==0,
		"prlimit64 restores the limit");
	check(syscall(NR_prlimit64,0,16,(uintn_t)&limits,0,0,0)==-EINVAL,
		"prlimit64 rejects an unknown resource");
	check(syscall(NR_prlimit64,0x7fffffffU,0,1,0,0,0)==-ESRCH,
		"prlimit64 resolves the target before the new limit");

	pid_t child=fork();
	if(child==0)_exit(7);
	memset(&wi,0,sizeof(wi));
	check(child>0&&syscall(NR_waitid,P_PID,(uintn_t)child,(uintn_t)&wi,
		WEXITED,0,0)==0&&wi.si_pid==child&&wi.si_status==7,
		"waitid reports and reaps an exited child");

	memset(&ca,0,sizeof(ca));
	ca.exit_signal=SIGCHLD;
	r=syscall(NR_clone3,(uintn_t)&ca,sizeof(ca),0,0,0,0);
	if(r==0)_exit(0);
	check(r>0&&waitpid((pid_t)r,&status,0)==r&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"clone3 creates a child");

	check(syscall(NR_membarrier,0,0,0,0,0,0)==0,
		"membarrier query reports no optional commands");
	check(syscall(NR_rseq,0,32,0,0,0,0)==-ENOSYS,
		"rseq reports no restart machinery");
	check(syscall(NR_io_uring_setup,2,0,0,0,0,0)==-ENOSYS,
		"io_uring reports no implementation");
	check(syscall(NR_memfd_secret,0,0,0,0,0,0)==-ENOSYS,
		"memfd_secret reports no implementation");
	check(syscall(NR_name_to_handle_at,(uintn_t)(intn_t)AT_FDCWD,
		(uintn_t)"/",0,0,0,0)==-EOPNOTSUPP,
		"name_to_handle_at reports no file-handle driver");
}

void test_syscall_linux(void){
	mkdir(DIR_,0755);
	file_calls();
	check(access("/",F_OK)==0&&access("/lib/ld.so",F_OK)==0,
		"the root survives the file calls");
	mm_calls();
	data_movement_calls();
	process_calls();
	check(access("/",F_OK)==0&&access("/lib/ld.so",F_OK)==0,
		"the root survives the process calls");
	rmdir(DIR_);
}
