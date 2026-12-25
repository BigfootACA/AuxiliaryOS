/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Focused regression for the Linux ABI calls added around the native set. */
#include<errno.h>
#include<elf.h>
#include<fcntl.h>
#include<sched.h>
#include<signal.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<pthread.h>
#include<sys/mman.h>
#include<poll.h>
#include<sys/stat.h>
#include<sys/ioctl.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<sys/uio.h>
#include<sys/un.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<termios.h>
#include<sys/capability.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static void signal_stop(int sig){
	(void)sig;
}

static bool process_sleeping(pid_t pid)
{
	char path[64], state[512];
	int fd, n;

	snprintf(path, sizeof(path), "/proc/%d/status", pid);
	fd = open(path, O_RDONLY);
	n = fd >= 0 ? read(fd, state, sizeof(state) - 1) : -1;
	if (fd >= 0)
		close(fd);
	if (n <= 0)
		return false;
	state[n] = 0;
	return strstr(state, "State:\tS") != NULL;
}

static uint64_t monotonic_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 +
		(uint64_t)ts.tv_nsec / 1000000;
}

#ifndef SYS_futex
#if WORD_SIZE==4
#define SYS_futex 240
#elif defined(__x86_64__)
#define SYS_futex 202
#else
#define SYS_futex 98
#endif
#endif

#define NR_inotify_init1 SYS_inotify_init1
#define NR_flock SYS_flock
#define NR_mkdirat SYS_mkdirat
#define NR_linkat SYS_linkat
#define NR_truncate SYS_truncate
#define NR_fallocate SYS_fallocate
#define NR_fchdir SYS_fchdir
#define NR_chroot SYS_chroot
#define NR_sendfile SYS_sendfile
#define NR_vmsplice SYS_vmsplice
#define NR_splice SYS_splice
#define NR_tee SYS_tee
#define NR_pselect6 SYS_pselect6
#define NR_sync_file_range SYS_sync_file_range
#define NR_utimensat SYS_utimensat
#define NR_waitid SYS_waitid
#define NR_capget SYS_capget
#define NR_capset SYS_capset
#define NR_personality SYS_personality
#define NR_getitimer SYS_getitimer
#define NR_setitimer SYS_setitimer
#define NR_clock_gettime SYS_clock_gettime
#define NR_clock_nanosleep SYS_clock_nanosleep
#define NR_sched_setparam SYS_sched_setparam
#define NR_sched_setscheduler SYS_sched_setscheduler
#define NR_sched_getscheduler SYS_sched_getscheduler
#define NR_sched_getparam SYS_sched_getparam
#define NR_sched_setaffinity SYS_sched_setaffinity
#define NR_sched_getaffinity SYS_sched_getaffinity
#define NR_sched_get_priority_max SYS_sched_get_priority_max
#define NR_sched_get_priority_min SYS_sched_get_priority_min
#define NR_times SYS_times
#define NR_getcpu SYS_getcpu
#define NR_sysinfo SYS_sysinfo
#define NR_msync SYS_msync
#define NR_mlock SYS_mlock
#define NR_munlock SYS_munlock
#define NR_mlockall SYS_mlockall
#define NR_munlockall SYS_munlockall
#define NR_mincore SYS_mincore
#define NR_madvise SYS_madvise
#define NR_mlock2 SYS_mlock2
#define NR_name_to_handle_at SYS_name_to_handle_at
#define NR_syncfs SYS_syncfs
#define NR_process_vm_readv SYS_process_vm_readv
#define NR_process_vm_writev SYS_process_vm_writev
#define NR_renameat2 SYS_renameat2
#define NR_membarrier SYS_membarrier
#define NR_copy_file_range SYS_copy_file_range
#define NR_statx SYS_statx
#define NR_rseq SYS_rseq
#define NR_pidfd_send_signal SYS_pidfd_send_signal
#define NR_io_uring_setup SYS_io_uring_setup
#define NR_pidfd_open SYS_pidfd_open
#define NR_clone3 SYS_clone3
#define NR_close_range SYS_close_range
#define NR_pidfd_getfd SYS_pidfd_getfd
#define NR_memfd_secret SYS_memfd_secret
#define NR_prlimit64 SYS_prlimit64
#define NR_nanosleep SYS_nanosleep

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1
#endif
#define STATX_BASIC_STATS 0x7ffU
#define MS_SYNC 4
#define MCL_CURRENT 1
#define MCL_FUTURE 2
#define MCL_ONFAULT 4
#define MADV_DONTNEED 4
#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_FREE 8
#define MADV_REMOVE 9
#define MADV_DONTFORK 10
#define MADV_DOFORK 11
#define MADV_HUGEPAGE 14
#define MADV_NOHUGEPAGE 15
#define MADV_DONTDUMP 16
#define MADV_DODUMP 17
#define MADV_WIPEONFORK 18
#define MADV_KEEPONFORK 19
#define MADV_COLD 20
#define MADV_PAGEOUT 21
#define MADV_POPULATE_READ 22
#define MADV_POPULATE_WRITE 23
#define MLOCK_ONFAULT 1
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

struct syscall_linux_dirent64{
	uint64_t d_ino;
	int64_t d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[];
};

typedef struct syscall_linux_xfer_case{
	int operation;
	int input;
	int output;
	off_t input_offset;
	off_t output_offset;
	size_t length;
	volatile unsigned*ready;
	volatile unsigned*go;
	ssize_t result;
}syscall_linux_xfer_case;

enum{
	SYSCALL_LINUX_SENDFILE,
	SYSCALL_LINUX_COPY_FILE_RANGE,
	SYSCALL_LINUX_SPLICE,
};

static void*syscall_linux_xfer_thread(void*arg){
	syscall_linux_xfer_case*test=arg;
	const uintn_t no_flags = 0;
	struct timespec pause={.tv_nsec=1000000};
	__atomic_add_fetch(test->ready,1U,__ATOMIC_RELEASE);
	while(!__atomic_load_n(test->go,__ATOMIC_ACQUIRE))nanosleep(&pause,NULL);
	switch(test->operation){
		case SYSCALL_LINUX_SENDFILE:
			test->result=syscall(NR_sendfile,(uintn_t)test->output,
				(uintn_t)test->input,(uintn_t)&test->input_offset,test->length,0,0);
			break;
		case SYSCALL_LINUX_COPY_FILE_RANGE:
			test->result=syscall(NR_copy_file_range,(uintn_t)test->input,
				(uintn_t)&test->input_offset,(uintn_t)test->output,
				(uintn_t)&test->output_offset, test->length, no_flags);
			break;
		default:
			test->result=syscall(NR_splice,(uintn_t)test->input,
				(uintn_t)&test->input_offset,(uintn_t)test->output,
				(uintn_t)&test->output_offset, test->length, no_flags);
			break;
	}
	return NULL;
}

static bool syscall_linux_xfer_bytes(int fd,char expected,size_t length){
	char buffer[1024];
	while(length){
		size_t want=length<sizeof(buffer)?length:sizeof(buffer);
		ssize_t got=read(fd,buffer,want);
		if(got!=(ssize_t)want)return false;
		for(size_t i=0;i<want;i++)if(buffer[i]!=expected)return false;
		length-=want;
	}
	return true;
}

static void syscall_linux_xfer_race(int operation,int input,const char*first_path,
	const char*second_path,size_t length){
	int outputs[2]={-1,-1};
	pthread_t threads[2];
	bool started[2]={false,false};
	volatile unsigned ready=0,go=0;
	syscall_linux_xfer_case tests[2]={0};
	char values[2]={'a','b'};
	for(unsigned i=0;i<2;i++){
		const char*path=i?second_path:first_path;
		outputs[i]=open(path,O_CREAT|O_RDWR|O_TRUNC,0644);
		if(outputs[i]<0)break;
		tests[i]=(syscall_linux_xfer_case){
			.operation=operation,.input=input,.output=outputs[i],
			.input_offset=(off_t)(length*i),.length=length,
			.ready=&ready,.go=&go,
		};
		if(pthread_create(&threads[i],NULL,syscall_linux_xfer_thread,&tests[i]))break;
		started[i]=true;
	}
	bool created=started[0]&&started[1];
	if(created){
		struct timespec pause={.tv_nsec=1000000};
		while(__atomic_load_n(&ready,__ATOMIC_ACQUIRE)<2)nanosleep(&pause,NULL);
	}
	__atomic_store_n(&go,1U,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2;i++)if(started[i])pthread_join(threads[i],NULL);
	if(!created||tests[0].result!=(ssize_t)length||tests[1].result!=(ssize_t)length)
		printf("file transfer race %d: %ld/%ld bytes, expected %zu\n",
			operation,(long)tests[0].result,(long)tests[1].result,length);
	check(created&&tests[0].result==(ssize_t)length&&
		tests[1].result==(ssize_t)length,
		"positioned file transfer writers complete concurrently");
	for(unsigned i=0;i<2;i++)if(outputs[i]>=0){
		const char*path=i?second_path:first_path;
		close(outputs[i]);
		int verify=open(path,O_RDONLY);
		bool valid=verify>=0&&syscall_linux_xfer_bytes(verify,values[i],length);
		if(!valid)printf("file transfer race %d output %u is incomplete\n",operation,i);
		check(valid,
			"positioned file transfer leaves its own source range intact");
		if(verify>=0)close(verify);
	}
}

static void file_sync_flag_calls(void){
	const char*path=DIR_"/sync-flags";
	int fd=open(path,O_CREAT|O_RDWR|O_DIRECT|O_SYNC,0600);
	int flags,status;
	pid_t child;
	check(fd>=0,"tmpfs accepts direct and synchronous open flags");
	if(fd>=0){
		flags=fcntl(fd,F_GETFL);
		check((flags&(O_DIRECT|O_SYNC))==(O_DIRECT|O_SYNC),
			"F_GETFL reports direct and synchronous flags");
		check(fcntl(fd,F_SETFL,flags&~O_DIRECT)==0&&
			!(fcntl(fd,F_GETFL)&O_DIRECT),"F_SETFL clears direct I/O");
		check(fcntl(fd,F_SETFL,flags)==0&&
			(fcntl(fd,F_GETFL)&O_DIRECT),"F_SETFL enables direct I/O");
		check(fcntl(fd,F_SETFL,flags|O_NOATIME)==0&&
			(fcntl(fd,F_GETFL)&O_NOATIME),"F_SETFL preserves O_NOATIME");
		check(fcntl(fd,F_SETFL,O_NOATIME)==0&&
			(fcntl(fd,F_GETFL)&O_SYNC)==O_SYNC,"F_SETFL cannot clear O_SYNC");
		check(fdatasync(fd)==0,"fdatasync succeeds on tmpfs");
		close(fd);
	}
	check(chmod(path,0644)==0,"prepare noatime ownership fixture");
	child=fork();
	if(child==0){
		int plain;
		if(setuid(1000)!=0)_exit(1);
		errno=0;
		plain=open(path,O_RDONLY|O_NOATIME);
		if(plain>=0||errno!=EPERM)_exit(2);
		plain=open(path,O_RDONLY);
		if(plain<0)_exit(3);
		errno=0;
		if(fcntl(plain,F_SETFL,O_NOATIME)!=-1||errno!=EPERM)_exit(4);
		close(plain);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"O_NOATIME requires ownership or capability");
	unlink(path);
	errno=0;
	fd=open("/dev/null",O_RDONLY|O_DIRECT);
	check(fd<0&&errno==EINVAL,"unsupported direct I/O is rejected at open");
	if(fd>=0)close(fd);
	fd=open("/dev/null",O_RDONLY);
	if(fd>=0){
		errno=0;
		check(fcntl(fd,F_SETFL,O_DIRECT)==-1&&errno==EINVAL,
			"F_SETFL rejects unsupported direct I/O");
		close(fd);
	}else check(false,"open null to test direct I/O capability");
}

static void file_calls(void){
	char a[128],b[128],c[128],d[128],e[128],f[128];
	struct stat st;
	struct statx stx;
	struct timespec times[2]={{123,0},{456,0}};
	off_t in_off=0,out_off=0;
	char buf[32];
	int fd,out,dir;

	snprintf(a,sizeof(a),"%s/a",DIR_);
	snprintf(b,sizeof(b),"%s/b",DIR_);
	snprintf(c,sizeof(c),"%s/c",DIR_);
	snprintf(d,sizeof(d),"%s/d",DIR_);
	snprintf(e,sizeof(e),"%s/e",DIR_);
	snprintf(f,sizeof(f),"%s/f",DIR_);
	unlink(a),unlink(b),unlink(c),unlink(d),unlink(e),unlink(f);
	fd=open(a,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create a regular file");
	if(fd>=0)close(fd);
	fd=open(a,O_RDWR);
	check(fd>=0&&write(fd,"0123456789",10)==10,"write the file");
	check(syscall(NR_utimensat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)times,0,0,0)==0,"utimensat sets both timestamps");
#if __SIZEOF_POINTER__==4
	check(syscall(SYS_utimensat_time64,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)a,
		(uintn_t)times,0,0,0)==0,"utimensat_time64 sets both timestamps");
#endif
	check(syscall(NR_utimensat,(uintn_t)fd,0,(uintn_t)times,0,0,0)==0,
		"utimensat accepts a NULL path with a file descriptor");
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
	check(syscall(NR_flock,(uintn_t)fd,2,0,0,0,0)==0,
		"flock exclusive succeeds through the ABI number");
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
	{
		int dir=open(DIR_,O_RDONLY|O_DIRECTORY);
		char entries[512],first[128]={0};
		ssize_t length=dir>=0?getdents64(dir,entries,sizeof(entries)):-1;
		if(length>=(ssize_t)sizeof(struct syscall_linux_dirent64)){
			struct syscall_linux_dirent64*entry=(void*)entries;
			if(entry->d_reclen>=sizeof(*entry)+1&&entry->d_reclen<=(size_t)length)
				strncpy(first,entry->d_name,sizeof(first)-1);
		}
		check(dir>=0&&first[0]&&lseek(dir,0,SEEK_SET)==0,
			"seek a directory back to its first entry");
		length=dir>=0?getdents64(dir,entries,sizeof(entries)):-1;
		if(length>=(ssize_t)sizeof(struct syscall_linux_dirent64)){
			struct syscall_linux_dirent64*entry=(void*)entries;
			check(entry->d_reclen>=sizeof(*entry)+1&&entry->d_reclen<=(size_t)length&&
				!strcmp(first,entry->d_name),"directory lseek resets the enumeration cursor");
		}else check(false,"directory lseek resets the enumeration cursor");
		if(dir>=0)close(dir);
	}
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
	{
		const size_t transfer=256U*1024U;
		char data[1024];
		int source=open(d,O_CREAT|O_RDWR|O_TRUNC,0644);
		memset(data,'a',sizeof(data));
		for(size_t left=transfer;source>=0&&left;left-=sizeof(data))
			if(write(source,data,sizeof(data))!=(ssize_t)sizeof(data))break;
		memset(data,'b',sizeof(data));
		for(size_t left=transfer;source>=0&&left;left-=sizeof(data))
			if(write(source,data,sizeof(data))!=(ssize_t)sizeof(data))break;
		check(source>=0&&lseek(source,0,SEEK_SET)==0,"prepare transfer race input ranges");
		if(source>=0){
			syscall_linux_xfer_race(SYSCALL_LINUX_SENDFILE,source,b,c,transfer);
			syscall_linux_xfer_race(SYSCALL_LINUX_COPY_FILE_RANGE,source,b,c,transfer);
			syscall_linux_xfer_race(SYSCALL_LINUX_SPLICE,source,b,c,transfer);
			close(source);
		}
	}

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
	unlink(c);
	check(syscall(NR_linkat,(uintn_t)(intn_t)AT_FDCWD,(uintn_t)b,
		(uintn_t)(intn_t)AT_FDCWD,(uintn_t)c,0,0)==0&&
		stat(b,&st)==0&&st.st_nlink==2,
		"linkat gives a file on tmpfs a second name");
	check(syscall(NR_inotify_init1,0,0,0,0,0,0)==-ENOSYS,
		"inotify reports no event source");
	unlink(b),unlink(c);
}

static void mm_calls(void){
	char*pages=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	char*lazy,*fresh,*future,*nocow;
	unsigned char vec[2]={0};
	pid_t child;
	int status,ttyfd;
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
	ttyfd=open("/dev/console",O_RDONLY);
	check(ttyfd>=0,"open the console for a tty query");
	child=fork();
	if(child==0){
		int foreground=0;
		if(setsid()<0)_exit(2);
		/* Dropping the controlling session must make the tty query fail. */
		_exit(ioctl(ttyfd,TIOCGPGRP,&foreground)<0&&errno==ENOTTY?0:1);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"TIOCGPGRP reports ENOTTY without a controlling session");
	close(ttyfd);
	check(syscall(NR_msync,(uintn_t)pages,4096,MS_SYNC,0,0,0)==0,
		"msync succeeds on a mapped range");
	check(syscall(NR_madvise,(uintn_t)pages,4096,MADV_DONTNEED,0,0,0)==0,
		"madvise DONTNEED succeeds");
	check(pages[0]==0,"MADV_DONTNEED discarded the private page");
	munmap(pages,2*4096);

	lazy=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	memset(vec,0,sizeof(vec));
	check(lazy!=MAP_FAILED&&syscall(NR_mincore,(uintn_t)lazy,4096,
		(uintn_t)vec,0,0,0)==0&&!(vec[0]&1),"a fresh mapping starts unresident");
	check(syscall(NR_mlock2,(uintn_t)lazy,4096,MLOCK_ONFAULT,0,0,0)==0,
		"mlock2 accepts MLOCK_ONFAULT");
	memset(vec,0,sizeof(vec));
	check(syscall(NR_mincore,(uintn_t)lazy,4096,(uintn_t)vec,0,0,0)==0&&
		!(vec[0]&1),"MLOCK_ONFAULT does not populate the page");
	lazy[0]='z';
	memset(vec,0,sizeof(vec));
	check(syscall(NR_mincore,(uintn_t)lazy,4096,(uintn_t)vec,0,0,0)==0&&
		(vec[0]&1),"the on-fault page is resident after it is touched");
	check(syscall(NR_munlock,(uintn_t)lazy,4096,0,0,0,0)==0,
		"munlock releases an on-fault lock");
	munmap(lazy,4096);
	check(syscall(NR_mlock2,(uintn_t)pages,4096,2,0,0,0)==-EINVAL,
		"mlock2 rejects unknown flags");

	fresh=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(fresh!=MAP_FAILED&&
		syscall(NR_mlock2,(uintn_t)fresh,4096,0,0,0,0)==0,
		"mlock2 without flags succeeds");
	memset(vec,0,sizeof(vec));
	check(syscall(NR_mincore,(uintn_t)fresh,4096,(uintn_t)vec,0,0,0)==0&&
		(vec[0]&1),"plain mlock2 populates the page");
	syscall(NR_munlock,(uintn_t)fresh,4096,0,0,0,0);
	munmap(fresh,4096);

	check(syscall(NR_mlockall,MCL_FUTURE,0,0,0,0,0)==0,
		"mlockall MCL_FUTURE succeeds");
	future=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	memset(vec,0,sizeof(vec));
	check(future!=MAP_FAILED&&syscall(NR_mincore,(uintn_t)future,2*4096,
		(uintn_t)vec,0,0,0)==0&&(vec[0]&1)&&(vec[1]&1),
		"MCL_FUTURE populates a new mapping at map time");
	child=fork();
	if(child==0){
		unsigned char child_vec=0;
		char*probe=mmap(NULL,4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(probe==MAP_FAILED)_exit(1);
		if(syscall(NR_mincore,(uintn_t)probe,4096,
			(uintn_t)&child_vec,0,0,0)!=0)_exit(2);
		_exit(child_vec&1?3:0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"fork does not inherit MCL_FUTURE");
	child=fork();
	if(child==0){
		struct user_rlimit64 limit={4096,4096};
		char*probe;
		if(syscall(NR_prlimit64,0,8,(uintn_t)&limit,0,0,0)!=0)_exit(1);
		if(setuid(1000)!=0)_exit(2);
		probe=mmap(NULL,4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(probe==MAP_FAILED)_exit(3);
		_exit(syscall(NR_mlock,(uintn_t)probe,4096,0,0,0,0)==0?0:4);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"fork does not inherit a locked VMA");
	munmap(future,2*4096);
	check(syscall(NR_mlockall,MCL_FUTURE|MCL_ONFAULT,0,0,0,0,0)==0,
		"mlockall MCL_FUTURE|MCL_ONFAULT succeeds");
	future=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	memset(vec,0,sizeof(vec));
	check(future!=MAP_FAILED&&syscall(NR_mincore,(uintn_t)future,4096,
		(uintn_t)vec,0,0,0)==0&&!(vec[0]&1),
		"MCL_ONFAULT leaves a future mapping unpopulated");
	future[0]='q';
	memset(vec,0,sizeof(vec));
	check(syscall(NR_mincore,(uintn_t)future,4096,(uintn_t)vec,0,0,0)==0&&
		(vec[0]&1),"the future on-fault page becomes resident");
	munmap(future,4096);
	check(syscall(NR_munlockall,0,0,0,0,0,0)==0,"munlockall clears MCL_FUTURE");
	future=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	memset(vec,0,sizeof(vec));
	check(future!=MAP_FAILED&&syscall(NR_mincore,(uintn_t)future,4096,
		(uintn_t)vec,0,0,0)==0&&!(vec[0]&1),
		"munlockall stops locking future mappings");
	munmap(future,4096);

	child=fork();
	if(child==0){
		struct user_rlimit64 limit={0,0};
		char*probe=mmap(NULL,4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(probe==MAP_FAILED)_exit(1);
		if(syscall(NR_prlimit64,0,8,(uintn_t)&limit,0,0,0)!=0)_exit(2);
		if(setuid(1000)!=0)_exit(3);
		if(syscall(NR_mlock,(uintn_t)probe,4096,0,0,0,0)!=-EPERM)_exit(4);
		if(syscall(NR_mlockall,MCL_FUTURE,0,0,0,0,0)!=-EPERM)_exit(5);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"an unprivileged zero memlock limit reports EPERM");
	child=fork();
	if(child==0){
		struct user_rlimit64 limit={4096,4096};
		char*probe=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(probe==MAP_FAILED)_exit(1);
		if(syscall(NR_prlimit64,0,8,(uintn_t)&limit,0,0,0)!=0)_exit(2);
		if(setuid(1000)!=0)_exit(3);
		if(syscall(NR_mlock,(uintn_t)probe,2*4096,0,0,0,0)!=-ENOMEM)_exit(4);
		if(syscall(NR_mlockall,MCL_CURRENT,0,0,0,0,0)!=-ENOMEM)_exit(5);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"unprivileged mlock obeys RLIMIT_MEMLOCK");
	child=fork();
	if(child==0){
		struct user_rlimit64 limit={4096,4096};
		char*probe;
		if(syscall(NR_mlockall,MCL_FUTURE,0,0,0,0,0)!=0)_exit(1);
		if(syscall(NR_prlimit64,0,8,(uintn_t)&limit,0,0,0)!=0)_exit(2);
		if(setuid(1000)!=0)_exit(3);
		errno=0;
		probe=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		_exit(probe==MAP_FAILED&&errno==EAGAIN?0:4);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"a future mapping over the memlock limit reports EAGAIN");
#if __SIZEOF_POINTER__==8
	child=fork();
	if(child==0){
		struct user_rlimit64 limit={4096,4096};
		char*probe=mmap(NULL,4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(probe==MAP_FAILED)_exit(1);
		if(syscall(NR_prlimit64,0,8,(uintn_t)&limit,0,0,0)!=0)_exit(2);
		if(setuid(1000)!=0)_exit(3);
		if(syscall(NR_mlock,(uintn_t)probe,(uintn_t)180<<30,
			0,0,0,0)!=-ENOMEM)_exit(5);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"an oversized mlock range is rejected without a page walk");
#endif

	lazy=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	lazy[0]='A',lazy[4096]='B';
	check(syscall(NR_madvise,(uintn_t)lazy,4096,MADV_DONTFORK,0,0,0)==0,
		"madvise DONTFORK succeeds");
	child=fork();
	if(child==0){
		memset(vec,0,sizeof(vec));
		_exit(syscall(NR_mincore,(uintn_t)lazy,4096,(uintn_t)vec,0,0,0)==-ENOMEM?0:1);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"MADV_DONTFORK removes the region from a child");
	check(syscall(NR_madvise,(uintn_t)lazy,4096,MADV_DOFORK,0,0,0)==0,
		"madvise DOFORK succeeds");
	child=fork();
	if(child==0)_exit(lazy[0]=='A'?0:1);
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"MADV_DOFORK keeps the region in a child");

	check(syscall(NR_madvise,(uintn_t)lazy,4096,MADV_WIPEONFORK,0,0,0)==0,
		"madvise WIPEONFORK succeeds");
	child=fork();
	if(child==0)_exit(lazy[0]==0?0:1);
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"MADV_WIPEONFORK gives the child a zero-filled page");
	check(lazy[0]=='A',"the parent keeps its page after WIPEONFORK");
	check(syscall(NR_madvise,(uintn_t)lazy,4096,MADV_KEEPONFORK,0,0,0)==0,
		"madvise KEEPONFORK succeeds");
	child=fork();
	if(child==0)_exit(lazy[0]=='A'?0:1);
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"MADV_KEEPONFORK keeps the page contents in a child");
	munmap(lazy,2*4096);

	nocow=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(nocow!=MAP_FAILED&&
		syscall(NR_madvise,(uintn_t)nocow,4096,MADV_POPULATE_READ,0,0,0)==0,
		"madvise POPULATE_READ succeeds");
	memset(vec,0,sizeof(vec));
	check(syscall(NR_mincore,(uintn_t)nocow,4096,(uintn_t)vec,0,0,0)==0&&
		(vec[0]&1),"MADV_POPULATE_READ makes the page resident");
	munmap(nocow,4096);
	nocow=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(nocow!=MAP_FAILED&&
		syscall(NR_madvise,(uintn_t)nocow,4096,MADV_HUGEPAGE,0,0,0)==-ENOSYS,
		"madvise reports no transparent huge pages");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_DONTDUMP,0,0,0)==-ENOSYS,
		"madvise reports no core-dump support");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_NOHUGEPAGE,0,0,0)==-ENOSYS,
		"madvise reports no huge page opt-out");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_DODUMP,0,0,0)==-ENOSYS,
		"madvise reports no core-dump opt-in");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_FREE,0,0,0)==-ENOSYS,
		"madvise reports no lazy free");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_POPULATE_WRITE,0,0,0)==-ENOSYS,
		"madvise reports no write population");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_REMOVE,0,0,0)==-EOPNOTSUPP,
		"madvise reports no hole punch");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_NORMAL,0,0,0)==0,
		"madvise accepts the normal hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_RANDOM,0,0,0)==0,
		"madvise accepts the random hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_SEQUENTIAL,0,0,0)==0,
		"madvise accepts the sequential hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_WILLNEED,0,0,0)==0,
		"madvise accepts the willneed hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_COLD,0,0,0)==0,
		"madvise accepts the cold hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,MADV_PAGEOUT,0,0,0)==0,
		"madvise accepts the pageout hint");
	check(syscall(NR_madvise,(uintn_t)nocow,4096,999,0,0,0)==-EINVAL,
		"madvise rejects an unknown advice");
	munmap(nocow,4096);
}

static void data_movement_calls(void){
	char a[128],b[128],buf[8];
	struct iovec vec;
	int p[2],fd;
	const uintn_t no_flags = 0;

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
	check(syscall(NR_splice, (uintn_t)fd, 0, (uintn_t)p[1], 0, 5,
		no_flags) == 5,
		"splice moves a file into a pipe");
	memset(buf,0,sizeof(buf));
	check(read(p[0],buf,5)==5&&!memcmp(buf,"hello",5),"the splice pipe has the data");
	close(p[0]),close(p[1]),close(fd);

	fd=open(b,O_CREAT|O_RDWR|O_TRUNC,0644);
	check(fd>=0,"create splice target");
	if(fd>=0)close(fd);
	fd=open(b,O_RDWR);
	check(pipe(p)==0&&write(p[1],"world",5)==5,"create a splice source pipe");
	check(syscall(NR_splice, (uintn_t)p[0], 0, (uintn_t)fd, 0, 5,
		no_flags) == 5,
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
	siginfo_t wi;
	struct clone_args ca={0};
	struct iovec li,ri;
	struct select_fdset rf;
	struct select_sigmask sig={0,8};
	struct timespec timeout={0,0};
	uint32_t cpu=99,node=99;
	uint64_t mask=0;
	uint8_t large_mask[64];
	char src[8]="hello",dst[8]={0},src2[8]="world",dst2[8]={0};
	int param=0,fd,pipefd[2],status=0;
	pid_t child;
	intn_t r;
	struct user_rlimit64 limits={0},saved={0};

	check(syscall(NR_getcpu,(uintn_t)&cpu,(uintn_t)&node,0,0,0,0)==0&&
		node==0,"getcpu reports a node");
	check(syscall(NR_times,(uintn_t)&tms,0,0,0,0,0)>=0,"times succeeds");
	check(syscall(NR_sysinfo,(uintn_t)&si,0,0,0,0,0)==0&&si.totalram>0,
		"sysinfo reports memory");
	check(syscall(NR_sched_getaffinity,0,8,(uintn_t)&mask,0,0,0)==8&&mask,
		"sched_getaffinity returns a non-empty mask");
	check(syscall(NR_sched_getaffinity,0,12,(uintn_t)large_mask,0,0,0)==-EINVAL,
		"sched_getaffinity rejects non-word-aligned lengths");
	check(syscall(NR_sched_setaffinity,0,8,(uintn_t)&mask,0,0,0)==0,
		"sched_setaffinity accepts the current mask");
	memset(large_mask,0,sizeof(large_mask));
	memcpy(large_mask,&mask,sizeof(mask));
	check(syscall(NR_sched_getaffinity,0,1ULL<<32,
		(uintn_t)large_mask,0,0,0)==-EINVAL,
		"sched_getaffinity rejects lengths above unsigned int");
	check(syscall(NR_sched_setaffinity,0,1ULL<<32,
		(uintn_t)large_mask,0,0,0)==-EINVAL,
		"sched_setaffinity rejects lengths above unsigned int");
	memset(large_mask,0xa5,sizeof(large_mask));
	r=syscall(NR_sched_getaffinity,0,sizeof(large_mask),
		(uintn_t)large_mask,0,0,0);
	bool affinity_tail=r>0&&(size_t)r<=sizeof(large_mask);

	for(size_t i=affinity_tail?(size_t)r:0;
		affinity_tail&&i<sizeof(large_mask);i++)
		if(large_mask[i]!=0xa5)affinity_tail=false;
	check(affinity_tail,
		"sched_getaffinity leaves output beyond the supported mask untouched");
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
		caps[0].effective==0xffffffffU&&caps[0].permitted==0xffffffffU&&
		!caps[0].inheritable&&caps[1].effective==0x1ffU&&caps[1].permitted==0x1ffU&&
		!caps[1].inheritable,"capget reports the root capability set");
	check(PR_GET_KEEPCAPS==7&&prctl(7,0,0,0,0)==0,
		"Linux option 7 reads the initial KEEPCAPS flag");
	check(prctl(9,0,0,0,0)==-1&&errno==EINVAL,
		"the old KEEPCAPS number is no longer handled");
	child=fork();
	if(child==0){
		struct cap_data keep[2]={{0}};

		keep[0].permitted = keep[0].effective = (1U << 13) | (1U << 7);
		if(syscall(NR_capset,(uintn_t)&ch,(uintn_t)keep,0,0,0,0)!=0)_exit(1);
		if(prctl(PR_SET_KEEPCAPS,1,0,0,0)!=0)_exit(2);
		if(prctl(7,0,0,0,0)!=1)_exit(6);
		if(setuid(12345)!=0)_exit(3);
		memset(keep,0,sizeof(keep));
		if(syscall(NR_capget,(uintn_t)&ch,(uintn_t)keep,0,0,0,0)!=0)_exit(4);
		if(prctl(PR_SET_KEEPCAPS,0,0,0,0)||prctl(7,0,0,0,0))_exit(7);
		_exit(keep[0].permitted == ((1U << 13) | (1U << 7)) &&
		      !keep[0].effective ? 0 : 5);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"KEEPCAPS retains permitted but not effective after setuid");
	check(prctl(PR_CAPBSET_READ, 13, 0, 0, 0) == 1,
	      "the bounding set contains net_raw at first");
	child = fork();
	if (child == 0) {
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) != 0)
			_exit(1);
		if (prctl(PR_CAPBSET_READ, 13, 0, 0, 0) != 0)
			_exit(2);
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) != 0)
			_exit(3);
		_exit(0);
	}
	check(child > 0 && waitpid(child, &status, 0) == child &&
		  WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
		  prctl(PR_CAPBSET_READ, 13, 0, 0, 0) == 1,
	      "PR_CAPBSET_DROP lowers only the caller's bounding set");
	child = fork();
	if (child == 0) {
		memset(caps, 0, sizeof(caps));
		if (syscall(NR_capset, (uintn_t)&ch, (uintn_t)caps, 0, 0, 0, 0) != 0)
			_exit(1);
		if (syscall(NR_capget, (uintn_t)&ch, (uintn_t)caps, 0, 0, 0, 0) != 0 ||
		    caps[0].effective || caps[0].permitted || caps[1].effective ||
		    caps[1].permitted)
			_exit(2);
		_exit(0);
	}
	status = 0;
	int cap_wait = child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status);

	check(cap_wait && WEXITSTATUS(status) != 1, "capset accepts the empty set");
	check(cap_wait && WEXITSTATUS(status) == 0, "capget returns the empty set");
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

	{
		int pfd;
		pid_t pinned,reused;
		struct pollfd pfdset;
		child=fork();
		if(child==0)_exit(5);
		pinned=child;
		pfd=(int)syscall(NR_pidfd_open,(uintn_t)pinned,0,0,0,0,0);
		check(pfd>=0,"pidfd_open names a running child");
		check(waitpid(pinned,&status,0)==pinned&&WIFEXITED(status)&&
			WEXITSTATUS(status)==5,"the pidfd target is reaped normally");
		/*
		 * The pid may be handed to another process later. The pidfd must
		 * keep naming the pinned task: it reports the exit and never
		 * reaches a new owner of the number.
		 */
		pfdset=(struct pollfd){.fd=pfd,.events=POLLIN};
		check(poll(&pfdset,1,0)==1&&(pfdset.revents&POLLIN),
			"a pidfd stays readable after its target is reaped");
		check(syscall(NR_pidfd_send_signal,(uintn_t)pfd,SIGTERM,0,0,0,0)==-ESRCH,
			"a reaped pidfd target reports ESRCH instead of a new task");
		child=fork();
		if(child==0){
			struct timespec ts={1,0};
			nanosleep(&ts,NULL);
			_exit(0);
		}
		reused=child;
		check(reused>0&&reused!=pinned,
			"a fresh process does not inherit the reaped pid");
		check(syscall(NR_pidfd_send_signal,(uintn_t)pfd,0,0,0,0,0)==-ESRCH&&
			kill(reused,0)==0,
			"the stale pidfd cannot reach the new process");
		kill(reused,SIGTERM);
		waitpid(reused,&status,0);
		check(syscall(NR_pidfd_send_signal,(uintn_t)pfd,0,0,0,0,0)==-ESRCH,
			"the pidfd remains inert for its own lifetime");
		close(pfd);
	}

	li=(struct iovec){dst,sizeof(dst)};
	ri=(struct iovec){src,sizeof(src)};
	r=syscall(NR_process_vm_readv,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)&ri, 1, (uintn_t)0);
	if(r!=(intn_t)sizeof(dst))printf("process_vm_readv returned %ld\n",(long)r);
	check(r==(intn_t)sizeof(dst)&&!memcmp(dst,"hello",5),
		"process_vm_readv reads another address space");
	li=(struct iovec){src2,sizeof(src2)};
	ri=(struct iovec){dst2,sizeof(dst2)};
	r=syscall(NR_process_vm_writev,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)&ri, 1, (uintn_t)0);
	if(r!=(intn_t)sizeof(src2))printf("process_vm_writev returned %ld\n",(long)r);
	check(r==(intn_t)sizeof(src2)&&!memcmp(dst2,"world",5),
		"process_vm_writev writes another address space");

	struct iovec fault[]={{src,1},{NULL,1}};
	li=(struct iovec){dst,2};
	dst[0]=0;
	r=syscall(NR_process_vm_readv,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)fault,2,0);
	check(r==1&&dst[0]==src[0],"process_vm_readv reports bytes before a later fault");
	r=syscall(NR_process_vm_readv,(uintn_t)getpid(),(uintn_t)&li,1,
		(uintn_t)&fault[1],1,0);
	check(r==-EFAULT,"process_vm_readv reports EFAULT before transferring data");
	ri=(struct iovec){dst2,2};
	dst2[0]=0;
	r=syscall(NR_process_vm_writev,(uintn_t)getpid(),(uintn_t)fault,2,
		(uintn_t)&ri,1,0);
	check(r==1&&dst2[0]==src[0],"process_vm_writev reports bytes before a later fault");
	r=syscall(NR_process_vm_writev,(uintn_t)getpid(),(uintn_t)&fault[1],1,
		(uintn_t)&ri,1,0);
	check(r==-EFAULT,"process_vm_writev reports EFAULT before transferring data");
	{
		const size_t page=4096U;
		char*edge=mmap(NULL,2*page,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		char one[2]={0};
		check(edge!=MAP_FAILED,
			"mmap two pages for page-boundary process_vm transfers");
		if(edge!=MAP_FAILED){
			edge[page-1]='A';
			check(munmap(edge+page,page)==0,
				"leave the second page unmapped for page-boundary process_vm transfers");
			li=(struct iovec){one,2};
			ri=(struct iovec){edge+page-1,2};
			r=syscall(NR_process_vm_readv,(uintn_t)getpid(),
				(uintn_t)&li,1,(uintn_t)&ri,1,0);
			check(r==1&&one[0]=='A',
				"process_vm_readv reports the byte before a page-boundary fault");
			one[0]=0;
			li=(struct iovec){edge+page-1,2};
			ri=(struct iovec){one,2};
			r=syscall(NR_process_vm_writev,(uintn_t)getpid(),
				(uintn_t)&li,1,(uintn_t)&ri,1,0);
			check(r==1&&one[0]=='A',
				"process_vm_writev reports the byte before a page-boundary fault");
			li=(struct iovec){one,2};
			ri=(struct iovec){edge+page,2};
			r=syscall(NR_process_vm_readv,(uintn_t)getpid(),
				(uintn_t)&li,1,(uintn_t)&ri,1,0);
			check(r==-EFAULT,
				"process_vm_readv reports EFAULT on an initially unmapped page");
			li=(struct iovec){edge+page,2};
			ri=(struct iovec){one,2};
			r=syscall(NR_process_vm_writev,(uintn_t)getpid(),
				(uintn_t)&li,1,(uintn_t)&ri,1,0);
			check(r==-EFAULT,
				"process_vm_writev reports EFAULT on an initially unmapped page");
			munmap(edge,page);
		}
	}

	check(pipe(pipefd)==0&&write(pipefd[1],"x",1)==1,"create a ready pipe");
	memset(&rf,0,sizeof(rf));
	rf.bits[(unsigned)pipefd[0]/64]|=1UL<<((unsigned)pipefd[0]%64);
	r=syscall(NR_pselect6,(uintn_t)pipefd[0]+1,(uintn_t)&rf,0,0,
		(uintn_t)&timeout,(uintn_t)&sig);
	check(r==1&&(rf.bits[(unsigned)pipefd[0]/64]&
		(1UL<<((unsigned)pipefd[0]%64))),"pselect6 reports the ready read fd");
#if __SIZEOF_POINTER__==4
	memset(&rf,0,sizeof(rf));
	rf.bits[(unsigned)pipefd[0]/64]|=1UL<<((unsigned)pipefd[0]%64);
	r=syscall(SYS_pselect6_time64,(uintn_t)pipefd[0]+1,(uintn_t)&rf,0,0,
		(uintn_t)&timeout,(uintn_t)&sig);
	check(r==1&&(rf.bits[(unsigned)pipefd[0]/64]&
		(1UL<<((unsigned)pipefd[0]%64))),
		"pselect6_time64 reports the ready read fd");
#endif
	close(pipefd[0]);
	memset(&rf,0,sizeof(rf));
	rf.bits[(unsigned)pipefd[0]/64]|=1UL<<((unsigned)pipefd[0]%64);
	r=syscall(NR_pselect6,(uintn_t)pipefd[0]+1,(uintn_t)&rf,0,0,
		(uintn_t)&timeout,(uintn_t)&sig);
	check(r==-EBADF,"pselect6 rejects a closed descriptor");
	close(pipefd[1]);

	check(syscall(NR_prlimit64,0,7,0,(uintn_t)&saved,0,0)==0,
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

	child=fork();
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
	ca.flags=CLONE_SYSVSEM;
	r=syscall(NR_clone3,(uintn_t)&ca,sizeof(ca),0,0,0,0);
	if(r==0)_exit(0);
	check(r>0&&waitpid((pid_t)r,&status,0)==r&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"clone3 accepts CLONE_SYSVSEM with no semaphore state");
	ca.flags|=CLONE_NEWIPC;
	r=syscall(NR_clone3,(uintn_t)&ca,sizeof(ca),0,0,0,0);
	if(r==0)_exit(1);
	if(r>0)waitpid((pid_t)r,&status,0);
	check(r==-EINVAL,"clone3 rejects sharing semaphore state across IPC namespaces");

	const uintn_t wait_bitset=9|128,wake_bitset=10|128,clock_realtime=256;
	struct timespec past={0,0};
	int futex=0;
	check(syscall(SYS_futex,(uintn_t)&futex,wait_bitset|clock_realtime,1,0,0,UINT32_MAX)==-EAGAIN,
		"realtime futex bitset wait compares the word without a deadline");
	check(syscall(SYS_futex,(uintn_t)&futex,wait_bitset,0,(uintn_t)&past,0,1)==-ETIMEDOUT,
		"futex bitset wait uses an absolute monotonic deadline");
	check(syscall(SYS_futex,(uintn_t)&futex,wake_bitset,1,0,0,0)==-EINVAL,
		"futex bitset wake rejects an empty mask");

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

static void time_calls(void){
	struct timespec req={0,20000000},abs;
	struct timespec huge={INT64_MAX,999999999};
	pid_t child;
	int handshake[2];
	int status;
	intn_t r;
	check(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
		(uintn_t)&req,0,0,0)==0,
		"clock_nanosleep sleeps on the monotonic clock");
#if __SIZEOF_POINTER__==4
	check(syscall(SYS_clock_nanosleep_time64,CLOCK_MONOTONIC,0,
		(uintn_t)&req,0,0,0)==0,
		"clock_nanosleep_time64 sleeps on the monotonic clock");
#endif
	r=syscall(NR_clock_gettime,CLOCK_MONOTONIC,(uintn_t)&abs,0,0,0);
	abs.tv_nsec+=10000000;
	if(abs.tv_nsec>=1000000000L)abs.tv_sec++,abs.tv_nsec-=1000000000L;
	check(r==0&&syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,TIMER_ABSTIME,
		(uintn_t)&abs,0,0,0)==0,
		"clock_nanosleep accepts an absolute deadline");
	req.tv_sec=0,req.tv_nsec=0;
	check(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
		(uintn_t)&req,0,0,0)==0,
		"clock_nanosleep returns immediately for a zero delay");
	{
		struct timespec short_req={0,1},limit={2,0};
		check(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
			(uintn_t)&short_req,0,0,0)==0,
			"clock_nanosleep accepts a short relative delay");
		child=fork();
		if(child==0){
			for(int i=0;i<256;i++)
				if(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
					(uintn_t)&req,0,0,0)!=0)_exit(2);
			_exit(0);
		}
		if(child>0)syscall(NR_nanosleep,(uintn_t)&limit,0,0,0,0,0);
		int waited=child>0?waitpid(child,&status,WNOHANG):-1;
		if(waited==0)kill(child,SIGKILL),waitpid(child,&status,0);
		check(child>0&&waited==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"repeated zero relative sleeps do not underflow");
	}
	check(syscall(NR_clock_nanosleep,42,0,(uintn_t)&req,0,0,0)==-EINVAL,
		"clock_nanosleep rejects an unknown clock");
	check(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,2,
		(uintn_t)&req,0,0,0)==-EINVAL,
		"clock_nanosleep rejects unknown flags");
	child=fork();
	if(child==0){
		if(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
			(uintn_t)&huge,0,0,0)!=0)_exit(2);
		_exit(3);
	}
	req.tv_sec=0,req.tv_nsec=20000000;
	if(child>0)syscall(NR_nanosleep,(uintn_t)&req,0,0,0,0,0);
	check(child>0&&waitpid(child,&status,WNOHANG)==0,
		"clock_nanosleep does not wrap a huge request");
	if(child>0)kill(child,SIGKILL),waitpid(child,&status,0);
	req.tv_sec=INT64_MAX,req.tv_nsec=999999999;
	child=fork();
	if(child==0){
		if(syscall(NR_nanosleep,(uintn_t)&req,0,0,0,0,0)!=0)_exit(2);
		_exit(3);
	}
	req.tv_sec=0,req.tv_nsec=20000000;
	if(child>0)syscall(NR_nanosleep,(uintn_t)&req,0,0,0,0,0);
	check(child>0&&waitpid(child,&status,WNOHANG)==0,
		"nanosleep does not wrap a huge request");
	if(child>0)kill(child,SIGKILL),waitpid(child,&status,0);
	if(pipe(handshake)!=0)check(false,"create relative remainder handshake");
	child=fork();
	if(child==0){
		struct timespec rem={0};
		char ready=1;
		signal(SIGTERM,signal_stop);
		close(handshake[0]);
		if(write(handshake[1],&ready,1)!=1)_exit(2);
		close(handshake[1]);
		req.tv_sec=0,req.tv_nsec=100000000;
		if(syscall(NR_clock_nanosleep,CLOCK_MONOTONIC,0,
			(uintn_t)&req,(uintn_t)&rem,0,0)==-EINTR&&
			rem.tv_sec==0&&rem.tv_nsec>0&&rem.tv_nsec<=100000000)
			_exit(3);
		_exit(rem.tv_sec==0?2:4);
	}
	if(child>0){
		char ready;
		check(read(handshake[0],&ready,1)==1,
			"relative remainder child starts before interruption");
		close(handshake[0]),close(handshake[1]);
	}
	if(child>0){
		uint64_t deadline = monotonic_ms() + 1000;
		bool sleeping = false;

		while (child > 0 && !sleeping && monotonic_ms() < deadline) {
			sleeping = process_sleeping(child);
			if (sleeping)
				break;
			syscall(NR_nanosleep,
				(uintn_t)&(struct timespec){.tv_nsec = 1000000},
				0, 0, 0, 0, 0);
		}
		check(child > 0 && sleeping,
			"relative remainder child is sleeping");
	}
	req.tv_sec=0,req.tv_nsec=10000000;
	if(child>0)syscall(NR_nanosleep,(uintn_t)&req,0,0,0,0,0);
	check(child>0&&kill(child,SIGTERM)==0,
		"clock_nanosleep relative remainder is measurable");
	check(child>0&&waitpid(child,&status,0)==child&&
		(WIFEXITED(status)&&WEXITSTATUS(status)==3),
		"clock_nanosleep relative remainder is correct");
	{
		struct kernel_itimerval huge_it={0}, observed={0};
		huge_it.it_value.tv_sec=1LL<<62;
		huge_it.it_interval.tv_sec=1LL<<62;
		check(syscall(NR_setitimer,0,(uintn_t)&huge_it,0,0,0,0)==0,
			"setitimer saturates huge timeval fields");
		check(syscall(NR_getitimer,0,(uintn_t)&observed,0,0,0,0)==0&&
			observed.it_value.tv_sec!=0&&observed.it_interval.tv_sec!=0,
			"setitimer preserves huge timeval fields");
		huge_it.it_value.tv_sec=INT64_MAX;
		huge_it.it_interval.tv_sec=INT64_MAX;
		check(syscall(NR_setitimer,0,(uintn_t)&huge_it,0,0,0,0)==0,
			"setitimer accepts a huge interval");
	}
}

static void static_linux_binary(void){
	pid_t child=fork();
	int status=0;
	if(child==0){
		char *const argv[]={"/usr/bin/linux-static-tls",NULL};
		extern char **environ;
		execve(argv[0],argv,environ);
		_exit(127);
	}
	check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"a static glibc program starts with PT_TLS and AT_RANDOM");
}

static void plain_url_path_binary(void){
	static const char directory[]=DIR_ "/a:";
	static const char path[]=DIR_ "/a://b";
	char buffer[512];
	ssize_t count;
	size_t copied=0;
	int source=-1,destination=-1,status=0;
	pid_t child=-1;
	bool ready=false;
	if(mkdir(directory,0755))goto done;
	if((source=open("/usr/bin/linux-static-tls",O_RDONLY))<0)goto done;
	if((destination=open(path,O_WRONLY|O_CREAT|O_TRUNC,0755))<0)goto done;
	while((count=read(source,buffer,sizeof(buffer)))>0){
		if(write(destination,buffer,(size_t)count)!=count)goto done;
		copied+=(size_t)count;
	}
	ready=count==0&&copied>0;
done:
	if(source>=0)close(source);
	if(destination>=0&&close(destination))ready=false;
	check(ready,"prepare an executable at a plain path containing ://");
	if(ready){
		child=fork();
		if(child==0){
			char*const argv[]={"plain-url-path",NULL};
			char*const envp[]={NULL};
			execve(path,argv,envp);
			_exit(127);
		}
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"execve accepts a plain path containing ://");
	(void)unlink(path);
	(void)rmdir(directory);
}

static void nonroot_url_mount_child(void){
	const char*url="ext4://[block:partlabel:missing-review-device]/";
	if(geteuid()==0&&setuid(1000))_exit(77);
	int fd=open(url,O_RDONLY);
	_exit(fd<0&&errno==EPERM?0:1);
}

static void syscall_linux_url_calls(void){
	pid_t child=fork();
	int status=0;
	check(child>=0,"fork an unprivileged filesystem URL probe");
	if(child==0)nonroot_url_mount_child();
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"an unprivileged process cannot mount a filesystem URL");
}

#define URL_NMF1 "ext4://[block:partlabel:missing-review-nmf1]/missing"
#define URL_NMF1_INTERP "ext4://[block:partlabel:missing-review-nmf1]/ld.so"
#define URL_NMF3 "zip://[ext4://[block:partlabel:missing-review-nmf1]/a.zip]/e"

static bool syscall_linux_url_interp_fixture(const char*path){
	const size_t interp_offset=sizeof(Elf64_Ehdr)+2U*sizeof(Elf64_Phdr);
	size_t interp_len=strlen(URL_NMF1_INTERP)+1U;
	size_t length=interp_offset+interp_len;
	unsigned char*image=NULL;
	Elf64_Ehdr*header;
	Elf64_Phdr*program;
	int output=-1;
	bool ok=false;
	if(!(image=calloc(1,length)))goto done;
	header=(Elf64_Ehdr*)image;
	program=(Elf64_Phdr*)(image+sizeof(*header));
	memcpy(header->e_ident,ELFMAG,SELFMAG);
	header->e_ident[EI_CLASS]=ELFCLASS64;
	header->e_ident[EI_DATA]=ELFDATA2LSB;
	header->e_ident[EI_VERSION]=EV_CURRENT;
	header->e_type=ET_EXEC;
	header->e_machine=EM_AARCH64;
	header->e_version=EV_CURRENT;
	header->e_entry=0x400000;
	header->e_phoff=sizeof(*header);
	header->e_ehsize=sizeof(*header);
	header->e_phentsize=sizeof(*program);
	header->e_phnum=2;
	program[0]=(Elf64_Phdr){
		.p_type=PT_LOAD,.p_flags=PF_R|PF_X,.p_offset=0,
		.p_vaddr=0x400000,.p_filesz=length,.p_memsz=length,.p_align=4096,
	};
	program[1]=(Elf64_Phdr){
		.p_type=PT_INTERP,.p_offset=interp_offset,
		.p_filesz=interp_len,.p_memsz=interp_len,
	};
	memcpy(image+interp_offset,URL_NMF1_INTERP,interp_len);
	output=open(path,O_WRONLY|O_CREAT|O_TRUNC,0755);
	if(output<0)goto done;
	if(write(output,image,length)!=(ssize_t)length)goto done;
	ok=true;
done:
	if(output>=0)close(output);
	free(image);
	if(!ok)unlink(path);
	return ok;
}

static void syscall_linux_url_exec_child(const char*path,int expected_errno){
	char*argv[]={(char*)path,NULL};
	char*envp[]={NULL};
	if(geteuid()==0&&setuid(1000))_exit(77);
	execve(path,argv,envp);
	_exit(errno==expected_errno?0:1);
}

static void syscall_linux_url_open_child(const char*path,int expected_errno){
	int fd,error;

	if(geteuid()==0&&setuid(1000))_exit(77);
	fd=open(path,O_RDONLY);
	error=errno;
	if(fd>=0)close(fd);
	_exit(fd<0&&error==expected_errno?0:1);
}

static void syscall_linux_url_unix_child(bool bind_path,const char*path_override){
	static const char*const paths[]={
		"ext4://[block:partlabel:missing-review-nmf1]/dir/connect.sock",
		"ext4://[block:partlabel:missing-review-nmf1]/dir/bind.sock",
	};
	struct sockaddr_un address={.sun_family=AF_UNIX};
	const char*path=path_override?path_override:paths[bind_path?1:0];
	int fd,r,error;
	if(geteuid()==0&&setuid(1000))_exit(77);
	fd=socket(AF_UNIX,SOCK_STREAM,0);
	if(fd<0)_exit(2);
	strlcpy(address.sun_path,path,sizeof(address.sun_path));
	if(bind_path)r=bind(fd,(struct sockaddr*)&address,
		offsetof(struct sockaddr_un,sun_path)+strlen(address.sun_path)+1U);
	else r=connect(fd,(struct sockaddr*)&address,
		offsetof(struct sockaddr_un,sun_path)+strlen(address.sun_path)+1U);
	error=errno;
	close(fd);
	_exit(r<0&&error==EPERM?0:1);
}

static void syscall_linux_url_entry_calls(void){
	const char*interp_path=DIR_ "/url-interp";
	pid_t child;
	int status=0;
	int fd=open(URL_NMF1,O_RDONLY);
	int error=errno;
	if(fd>=0)close(fd);
	if(fd<0&&error==ENXIO)
		check(true,"an authorized root URL open reaches block lookup");
	else check(fd<0&&error==EPERM,
		"an isolated URL open is denied before block lookup");
	child=fork();
	if(child==0)syscall_linux_url_open_child(URL_NMF3,EPERM);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"non-root nested filesystem URLs cannot probe a block URL");
	child=fork();
	status=0;
	if(child==0)syscall_linux_url_exec_child(URL_NMF3,EPERM);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"non-root execve cannot probe a nested block URL");
	child=fork();
	status=0;
	if(child==0)syscall_linux_url_unix_child(false,URL_NMF3);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"non-root AF_UNIX connect cannot probe a nested block URL");
	check(syscall_linux_url_interp_fixture(interp_path),
		"prepare a dynamic ELF with a block URL PT_INTERP");
	if(access(interp_path,F_OK)==0){
		child=fork();
		status=0;
		if(child==0)syscall_linux_url_exec_child(URL_NMF1,EPERM);
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"non-root execve cannot probe a block URL");
		child=fork(),status=0;
		if(child==0)syscall_linux_url_exec_child(interp_path,ENOEXEC);
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"non-root PT_INTERP rejects a relative URL path");
		for(unsigned bind_path=0;bind_path<2;bind_path++){
			child=fork(),status=0;
			if(child==0)syscall_linux_url_unix_child(bind_path!=0,NULL);
			check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
				WEXITSTATUS(status)==0,bind_path?
				"non-root AF_UNIX bind cannot access a block URL":
				"non-root AF_UNIX connect cannot access a block URL");
		}
		unlink(interp_path);
	}
}

static bool child_ok(pid_t child)
{
	int status = 0;

	return child > 0 && waitpid(child, &status, 0) == child &&
	       WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void cap_exec_sets_calls(void)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}};
	char *const envp[] = {NULL};
	char *const root[] = {"/bin/ktest", "--cap-exec-sets-probe",
		"1ffffffffff", "1ffffffffff", "6000", "1ffffffbfff", "2000", NULL};
	char *const real_root[] = {"/bin/ktest", "--cap-exec-sets-probe",
		"1ffffffffff", "2000", "6000", "1ffffffbfff", "2000", NULL};
	char *const nonroot[] = {"/bin/ktest", "--cap-exec-sets-probe",
		"2000", "2000", "6000", "1ffffffffff", "2000", NULL};
	pid_t child;

	for (unsigned int mode = 0; mode < 3; mode++) {
		child = fork();
		if (child == 0) {
			char *const *argv = mode == 0 ? root : mode == 1 ? real_root : nonroot;

			if (mode == 2 && prctl(PR_SET_SECUREBITS,
				SECBIT_NOROOT | SECBIT_NO_SETUID_FIXUP, 0, 0, 0) < 0)
				_exit(1);
			if (capget(&ch, caps) < 0)
				_exit(2);
			caps[0].inheritable = (1U << 13) | (1U << 14);
			if (mode == 2) {
				caps[0].permitted = caps[0].effective = (1U << 13) | (1U << 7);
				caps[1].permitted = caps[1].effective = 0;
			}
			if (capset(&ch, caps) < 0 ||
			    prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, 13, 0, 0) < 0)
				_exit(3);
			if (mode != 2 && prctl(PR_CAPBSET_DROP, 14, 0, 0, 0) < 0)
				_exit(4);
			if (mode == 1 && seteuid(12345) < 0)
				_exit(5);
			if (mode == 2 && setresuid(12345, 12345, 12345) < 0)
				_exit(6);
			if (mode == 2) {
				caps[0].permitted = caps[0].effective = 1U << 13;
				if (capset(&ch, caps) < 0)
					_exit(8);
			}
			execve(argv[0], argv, envp);
			_exit(7);
		}
		check(child_ok(child), mode == 0 ?
		      "L1: root exec combines bounding, inheritable and ambient sets" :
		      mode == 1 ? "L1: real root exec keeps ambient effective capabilities" :
		      "L2: non-root exec preserves inheritable outside permitted");
	}
}

static void cap_inherited_bound_calls(void)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}};
	pid_t child;

	for (unsigned int privileged = 0; privileged < 2; privileged++) {
		child = fork();
		if (child == 0) {
			if (capget(&ch, caps) < 0)
				_exit(1);
			caps[0].inheritable = 1U << 14;
			if (capset(&ch, caps) < 0 || prctl(PR_CAPBSET_DROP, 14, 0, 0, 0) < 0)
				_exit(2);
			if (!privileged)
				caps[0].effective = caps[1].effective = 0;
			if (capset(&ch, caps) < 0)
				_exit(3);
			caps[0].inheritable = 0;
			if (capset(&ch, caps) < 0)
				_exit(4);
			caps[0].inheritable = 1U << 14;
			if (capset(&ch, caps) != -1 || errno != EPERM)
				_exit(5);
			_exit(0);
		}
		check(child_ok(child), privileged ?
		      "L3: SETPCAP preserves an inherited bit outside bounding" :
		      "L3: capset preserves an inherited bit outside bounding");
	}
}

static void cap_bounding_calls(void)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}}, none[2] = {{0}};
	char *const argv[] = {"/bin/ktest", "--cap-bounding-probe", NULL};
	char *const no_new_privs_argv[] = {
		"/bin/ktest", "--cap-no-new-privs-probe", NULL
	};
	char *const envp[] = {NULL};
	pid_t child, grandchild;
	int status = 0;

	check(prctl(PR_CAPBSET_READ, 13, 0, 0, 0) == 1,
	      "the bounding set starts with net_raw");
	check(PR_GET_SECUREBITS == 27 && prctl(27, 0, 0, 0, 0) == 0,
	      "Linux option 27 reads the initial securebits");
	check(prctl(PR_CAPBSET_READ, 41, 0, 0, 0) == -1 && errno == EINVAL,
	      "PR_CAPBSET_READ rejects an unknown capability");
	check(prctl(PR_CAPBSET_DROP, 41, 0, 0, 0) == -1 && errno == EINVAL,
	      "PR_CAPBSET_DROP rejects an unknown capability");
	child = fork();
	if (child == 0) {
		caps[0].permitted = caps[0].effective = 1U << 13;
		if (capset(&ch, caps) < 0)
			_exit(1);
		if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
			_exit(2);
		execve(no_new_privs_argv[0], no_new_privs_argv, envp);
		_exit(3);
	}
	check(child_ok(child),
	      "no-new-privs prevents root exec restoring dropped capabilities");
	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct current[2] = {{0}};

		if (capget(&ch, current) < 0)
			_exit(1);
		current[0].effective = 0;
		current[1].effective = 0;
		current[0].permitted = 1U << 13;
		current[0].inheritable = 1U << 13;
		if (capset(&ch, current) < 0)
			_exit(3);
		_exit(0);
	}
	check(child_ok(child),
	      "capset allows a permitted capability in inheritable without SETPCAP");
	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct current[2] = {{0}};

		if (capget(&ch, current) < 0)
			_exit(1);
		current[0].effective = 0;
		current[1].effective = 0;
		if (capset(&ch, current) < 0)
			_exit(2);
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) != -1 || errno != EPERM)
			_exit(3);
		_exit(0);
	}
	check(child_ok(child),
	      "PR_CAPBSET_DROP without CAP_SETPCAP fails with EPERM");

	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct current[2] = {{0}};

		if (capget(&ch, current) < 0)
			_exit(1);
		current[0].effective = 0;
		current[1].effective = 0;
		current[0].permitted = 1U << 13;
		current[0].inheritable = 1U << 13;
		if (capset(&ch, current) < 0)
			_exit(2);
		_exit(0);
	}
	check(child_ok(child),
	      "a permitted capability may be made inheritable without SETPCAP");

	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct current[2] = {{0}};

		if (capget(&ch, current) < 0)
			_exit(1);
		if (prctl(PR_CAPBSET_DROP, 14, 0, 0, 0) < 0)
			_exit(2);
		if (prctl(PR_CAPBSET_DROP, 15, 0, 0, 0) < 0)
			_exit(3);
		current[0].effective = 0;
		current[0].permitted = 1U << 13;
		current[0].inheritable = 1U << 13;
		if (capset(&ch, current) < 0)
			_exit(4);
		current[0].inheritable = 1U << 14;
		if (capset(&ch, current) != -1 || errno != EPERM)
			_exit(5);
		current[0].inheritable = 1U << 15;
		if (capset(&ch, current) != -1 || errno != EPERM)
			_exit(6);
		_exit(0);
	}
	check(child_ok(child),
	      "capset rejects inheritable outside permitted/inheritable or bounding");

	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct proposed[2] = {{0}};

		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) < 0)
			_exit(1);
		proposed[0].inheritable = 1U << 13;
		if (capset(&ch, proposed) != -1 || errno != EPERM)
			_exit(2);
		_exit(0);
	}
	check(child_ok(child),
	      "capset cannot add an inheritable capability outside the bound");

	child = fork();
	if (child == 0) {
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) < 0)
			_exit(1);
		if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
			_exit(2);
		grandchild = fork();
		if (grandchild == 0) {
			execve(argv[0], argv, envp);
			_exit(3);
		}
		if (grandchild < 0 ||
		    waitpid(grandchild, &status, 0) != grandchild ||
		    !WIFEXITED(status) || WEXITSTATUS(status))
			_exit(4);
		_exit(0);
	}
	check(child_ok(child),
	      "a dropped capability stays dropped through fork and exec");
	check(prctl(PR_CAPBSET_READ, 13, 0, 0, 0) == 1,
	      "a child's bound leaves its parent's unchanged");

	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct setuid_only[2] = {{0}};

		setuid_only[0].permitted = setuid_only[0].effective = 1U << 7;
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) < 0)
			_exit(1);
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0)
			_exit(2);
		if (capset(&ch, setuid_only) < 0)
			_exit(3);
		if (setresuid(12345, 12345, 12345) < 0)
			_exit(4);
		if (capset(&ch, none) < 0)
			_exit(8);
		if (capget(&ch, caps) < 0)
			_exit(5);
		if (caps[0].permitted || caps[0].effective ||
		    caps[0].inheritable)
			_exit(6);
		caps[0].permitted = caps[0].effective = 1U << 13;
		if (capset(&ch, caps) != -1 || errno != EPERM)
			_exit(7);
		_exit(0);
	}
	check(child_ok(child),
	      "KEEPCAPS and setresuid cannot restore a dropped capability");

	child = fork();
	if (child == 0) {
		struct __user_cap_data_struct setuid_only[2] = {{0}};

		setuid_only[0].permitted = setuid_only[0].effective = 1U << 7;
		if (prctl(PR_CAPBSET_DROP, 13, 0, 0, 0) < 0)
			_exit(1);
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0)
			_exit(2);
		if (capset(&ch, setuid_only) < 0)
			_exit(3);
		if (setuid(12345) < 0)
			_exit(4);
		if (capset(&ch, none) < 0)
			_exit(8);
		if (capget(&ch, caps) < 0)
			_exit(5);
		if (caps[0].permitted || caps[0].effective)
			_exit(6);
		caps[0].permitted = caps[0].effective = 1U << 13;
		if (capset(&ch, caps) != -1 || errno != EPERM)
			_exit(7);
		_exit(0);
	}
	check(child_ok(child),
	      "KEEPCAPS and setuid cannot restore a dropped capability");

	child = fork();
	if (child == 0) {
		if (setresuid(12345, 12345, 12345) < 0)
			_exit(1);
		if (capget(&ch, caps) < 0)
			_exit(2);
		if (caps[0].permitted || caps[0].effective)
			_exit(3);
		_exit(0);
	}
	check(child_ok(child),
	      "setresuid without KEEPCAPS leaves no permitted capability");

	child = fork();
	if (child == 0) {
		if (prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) != 0)
			_exit(1);
		if (prctl(PR_SET_SECUREBITS,
			  SECBIT_NOROOT | SECBIT_NOROOT_LOCKED, 0, 0, 0) < 0)
			_exit(2);
		if (prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) !=
		    (SECBIT_NOROOT | SECBIT_NOROOT_LOCKED))
			_exit(3);
		if (prctl(PR_SET_SECUREBITS, 0, 0, 0, 0) != -1 ||
		    errno != EPERM)
			_exit(4);
		if (prctl(PR_SET_SECUREBITS, 0x100, 0, 0, 0) != -1 ||
		    errno != EINVAL)
			_exit(5);
		grandchild = fork();
		if (grandchild == 0) {
			if (prctl(PR_GET_SECUREBITS, 0, 0, 0, 0) !=
			    (SECBIT_NOROOT | SECBIT_NOROOT_LOCKED))
				_exit(6);
			_exit(0);
		}
		if (grandchild < 0 ||
		    waitpid(grandchild, &status, 0) != grandchild ||
		    !WIFEXITED(status) || WEXITSTATUS(status))
			_exit(7);
		_exit(0);
	}
	check(child_ok(child), "securebits are inherited and locked once set");

	child = fork();
	if (child == 0) {
		if (prctl(PR_SET_SECUREBITS,
			  SECBIT_KEEP_CAPS | SECBIT_KEEP_CAPS_LOCKED, 0, 0,
			  0) < 0)
			_exit(1);
		if (prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0) != -1 || errno != EPERM)
			_exit(2);
		_exit(0);
	}
	check(child_ok(child), "a locked KEEP_CAPS cannot be cleared");

	child = fork();
	if (child == 0) {
		caps[0].permitted = caps[0].effective = (1U << 13) | (1U << 8) | (1U << 7);
		caps[0].inheritable = 1U << 13;
		caps[1].permitted = caps[1].effective = caps[1].inheritable = 0;
		if (capset(&ch, caps) < 0)
			_exit(1);
		if (prctl(PR_SET_SECUREBITS, SECBIT_NOROOT | SECBIT_NOROOT_LOCKED |
			  SECBIT_NO_SETUID_FIXUP |
			  SECBIT_NO_SETUID_FIXUP_LOCKED, 0, 0, 0) < 0)
			_exit(2);
		if (setresuid(12345, 12345, 12345) < 0)
			_exit(3);
		if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, 13, 0, 0) < 0)
			_exit(4);
		if (prctl(PR_SET_SECUREBITS,
			  SECBIT_NOROOT | SECBIT_NOROOT_LOCKED |
			  SECBIT_NO_SETUID_FIXUP |
			  SECBIT_NO_SETUID_FIXUP_LOCKED |
			  SECBIT_NO_CAP_AMBIENT_RAISE, 0, 0, 0) < 0)
			_exit(5);
		if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) < 0)
			_exit(6);
		if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, 13, 0, 0) != -1 ||
		    errno != EPERM)
			_exit(7);
		_exit(0);
	}
	check(child_ok(child),
	      "NO_CAP_AMBIENT_RAISE stops a non-root process raising ambient");
}

void test_syscall_linux(void){
	mkdir(DIR_,0755);
	static_linux_binary();
	plain_url_path_binary();
	file_calls();
	file_sync_flag_calls();
	syscall_linux_url_calls();
	syscall_linux_url_entry_calls();
	check(syscall(NR_mkdirat,(uintn_t)(intn_t)AT_FDCWD,
		(uintn_t)(DIR_"/slash/"),0755)==0,
		"mkdirat accepts a trailing slash");
	check(syscall(NR_mkdirat,(uintn_t)(intn_t)AT_FDCWD,
		(uintn_t)(DIR_"/slash/"),0755)==-EEXIST,
		"mkdirat reports EEXIST for an existing trailing-slash path");
	rmdir(DIR_"/slash");
	check(syscall(NR_mkdirat,(uintn_t)(intn_t)AT_FDCWD,
		(uintn_t)"/",0755)==-EEXIST,
		"mkdirat reports EEXIST for the root");
	time_calls();
	check(access("/",F_OK)==0&&access("/lib/ld.so",F_OK)==0,
		"the root survives the file calls");
	mm_calls();
	data_movement_calls();
	cap_bounding_calls();
	cap_exec_sets_calls();
	cap_inherited_bound_calls();
	process_calls();
	check(access("/",F_OK)==0&&access("/lib/ld.so",F_OK)==0,
		"the root survives the process calls");
	rmdir(DIR_);
}
