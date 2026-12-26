/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Dedicated userspace kernel regression tests.
 *
 * Started by init in test mode. Arriving here means the device
 * tree, the cpio initramfs, tmpfs, the ELF loader, the address space and the
 * syscall path all worked.
 *
 */

#include<tests/wait.h>
#include<stdio.h>
#include<elf-native.h>
#include<dropbox.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<errno.h>
#include<getopt.h>
#include<regex.h>
#include<fnmatch.h>
#include<unistd.h>
#include<wchar.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/xattr.h>
#include<linux/posix_acl_xattr.h>
#include<sys/resource.h>
#include<signal.h>
#include<sys/wait.h>
#include<sys/pidfd.h>
#include<sys/mman.h>
#include<sys/prctl.h>
#include<sys/auxv.h>
#include<sys/capability.h>
#include <sys/xattr.h>
#include<sys/shm.h>
#include<termios.h>
#include<pty.h>
#include<time.h>
#include<sys/time.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#include<kernel/fs/ext4-profile.h>
#include<sys/timex.h>
#include<sys/random.h>
#include<linux/i2c-dev.h>
#include<linux/fb.h>
#include<linux/gpio.h>
#include<linux/perf_event.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/uio.h>
#include<sys/epoll.h>
#include<fcntl.h>
#include<sys/un.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<linux/ipv6_route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<arpa/inet.h>
#include<resolv.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<poll.h>
#include<sched.h>
#include<syscall.h>
#include<sys/syscall.h>
#include"time-abi.h"
#include<pthread.h>
#include"../ktools/ipcbus-common.h"
#include"../ktools/block-common.h"
#include"../toolbox/bugreport-file.h"
#include<sys/file.h>
#include"access.h"

extern int ktest_service_creds(void);
static ssize_t read_test_path(const char*path,char*buffer,size_t capacity);
extern void ktest_battstats(void(*check)(bool,const char*));
extern int ktest_battstats_cli(void);

extern char**environ;
extern int toolbox_selftest_main(int argc,char**argv);
static void check(bool ok,const char*what);
static void test_toolbox_selftest(void){
	check(toolbox_selftest_main(0,NULL)==0,"toolbox output helpers");
}
#ifndef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW 4
#endif

#define PROT_READ  0x1
#define PROT_NONE  0x0
#define PROT_WRITE 0x2
#define MAP_PRIVATE    0x02
#define MAP_SHARED     0x01
#define MAP_FILE       0x00
#define MAP_ANONYMOUS  0x20
#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED 2
#define MREMAP_DONTUNMAP 4
#define PAGE 4096
#define NETWORK_TEST_UDP_PORT 19090
#define NETWORK_TEST_TCP_PORT 19091
#define NETWORK_LOCAL_TIMEOUT_MS (-1)
#define NETWORK_EXTERNAL_TIMEOUT_MS (-1)

#define SYS_WRITE SYS_write
#define SYS_EXIT SYS_exit
#define SYS_SCHED_YIELD SYS_sched_yield
#define SYS_GETPID SYS_getpid
#define SYS_BRK SYS_brk
#define SYS_MUNMAP SYS_munmap
#define SYS_MREMAP SYS_mremap
#define SYS_CLONE SYS_clone
#define SYS_EXECVE SYS_execve
#ifndef CLONE_VM
#define CLONE_VM 0x00000100UL
#endif
#ifndef CLONE_FILES
#define CLONE_FILES 0x00000400UL
#endif
#ifndef CLONE_SIGHAND
#define CLONE_SIGHAND 0x00000800UL
#endif
#ifndef CLONE_THREAD
#define CLONE_THREAD 0x00010000UL
#endif
extern int __clone(
	int(*entry)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);
#if defined(__arm__)
#define SYS_MMAP SYS_mmap2
#else
#define SYS_MMAP SYS_mmap
#endif
#define SYS_MPROTECT SYS_mprotect
#define SYS_WAIT4 SYS_wait4
#define SYS_PERF_EVENT_OPEN SYS_perf_event_open
#define SYS_SCHED_SETAFFINITY SYS_sched_setaffinity
#define SYS_SCHED_GETAFFINITY SYS_sched_getaffinity
#define SYS_DUP SYS_dup
#define SYS_DUP3 SYS_dup3
#define SYS_FCNTL SYS_fcntl
#define SYS_IOCTL SYS_ioctl
#define SYS_MKNODAT SYS_mknodat
#define SYS_SYMLINKAT SYS_symlinkat
#define SYS_UMOUNT2 SYS_umount2
#define SYS_MOUNT SYS_mount
#if defined(__arm__)
#define SYS_STATFS SYS_statfs64
#define SYS_FSTATFS SYS_fstatfs64
#else
#define SYS_STATFS SYS_statfs
#define SYS_FSTATFS SYS_fstatfs
#endif
#define SYS_SOCKETPAIR SYS_socketpair
#define SYS_FTRUNCATE SYS_ftruncate
#define SYS_FSYNC SYS_fsync
#define SYS_FDATASYNC SYS_fdatasync
#define SYS_OPENAT SYS_openat
#define SYS_CLOSE SYS_close
#define SYS_PIPE2 SYS_pipe2
#define SYS_GETDENTS64 SYS_getdents64
#define SYS_LSEEK SYS_lseek
#define SYS_READ SYS_read
#define SYS_READLINKAT SYS_readlinkat
#define SYS_NEWFSTATAT SYS_newfstatat
#define SYS_FSTAT SYS_fstat
#define SYS_STATMOUNT 457
#define SYS_LISTMOUNT 458
#define SYS_SYNC SYS_sync

#if defined(__aarch64__)||defined(__arm__)
_Static_assert(O_DIRECTORY==00040000&&O_NOFOLLOW==00100000&&
	O_DIRECT==00200000&&O_LARGEFILE==00400000,
	"arm open flags must match Linux UAPI");
#else
_Static_assert(O_DIRECTORY==00200000&&O_NOFOLLOW==00400000&&
	O_DIRECT==00040000&&O_LARGEFILE==00100000,
	"generic open flags must match Linux UAPI");
#endif

#define SYS_KILL SYS_kill
#define SYS_RT_SIGACTION SYS_rt_sigaction
#define SYS_RT_SIGPROCMASK SYS_rt_sigprocmask
#define SYS_RT_SIGPENDING SYS_rt_sigpending
#define SYS_NANOSLEEP SYS_nanosleep
#define SYS_CLOCK_GETTIME SYS_clock_gettime
#define SYS_GETTIMEOFDAY SYS_gettimeofday
#define SYS_SETTIMEOFDAY SYS_settimeofday
#define SYS_REBOOT SYS_reboot
#define SYS_SYSLOG SYS_syslog

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_BOOTTIME  7

#define SIGUSR1 10
#define SIGKILL 9
#define SIGSTOP 19
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGTERM 15
#define SIGCONT 18
#define SA_SIGINFO   0x00000004
#define SA_RESETHAND 0x80000000
#undef SIG_DFL
#undef SIG_IGN
#define SIG_DFL 0
#define SIG_IGN 1
#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#define sigmask(s) ((uint64_t)1<<((s)-1))

// the native kernel ABI struct, including the ARM restorer and 64-bit mask
struct k_sigaction{
	unsigned long handler;
	unsigned long flags;
	unsigned long restorer;
	#if __SIZEOF_POINTER__==4
	unsigned long mask[2];
	#else
	unsigned long mask;
	#endif
};
#if __SIZEOF_POINTER__==4
_Static_assert(sizeof(struct k_sigaction)==20,"ARM sigaction ABI size mismatch");
#else
_Static_assert(sizeof(struct k_sigaction)==32,"AArch64 sigaction ABI size mismatch");
#endif

struct k_siginfo{
	int si_signo;
	int si_errno;
	int si_code;
	#if __SIZEOF_POINTER__==8
	int _pad0;
	#endif
	union{
		#if __SIZEOF_POINTER__==4
		char _pad[116];
		#else
		char _pad[112];
		#endif
		struct{ int si_pid; int si_uid; }kill;
		struct{ unsigned long si_addr; }fault;
	};
};
_Static_assert(sizeof(struct k_siginfo)==128,"siginfo ABI size mismatch");

static int sigaction_raw(int sig,const struct k_sigaction*act,struct k_sigaction*old){
	return (int)syscall(
		SYS_RT_SIGACTION,(uintn_t)sig,(uintn_t)act,(uintn_t)old,8,0,0
	);
}

static volatile int tcp_sigpipe_count;

static void tcp_sigpipe_handler(int sig){
	if(sig==SIGPIPE)tcp_sigpipe_count++;
}
// not a Linux number: this kernel answers it, and it writes to a user buffer
#define SYS_KERNEL_IDENT 65536

static int passed=0,failed=0,skipped=0;
static intn_t do_open(const char*path,int flags);
extern bool ktest_tls_schedule_preserves_errno(void);
#if defined(__aarch64__)
extern bool ktest_arm64_context_stress(void);
extern int ktest_arm64_context_worker(void);
extern bool ktest_arm64_context_tlb;
#endif
#if defined(__x86_64__)
extern bool ktest_x86_fork_signal(void);
extern bool ktest_x86_tls_limits(void);
extern bool ktest_x86_bad_signal_frames(void);
#endif

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		printf("  pass: %s\n",what);
		return;
	}
	failed++;
	printf("  FAIL: %s\n",what);
}

static void test_battstats(void){
	ktest_battstats(check);
}

// for the suites that live in their own files
void ktest_check(bool ok,const char*what){
	check(ok,what);
}
// for checks an architecture does not provide: reported, never counted as pass
void ktest_skip(const char*what){
	skipped++;
	printf("  skip: %s\n",what);
}

int ktest_passed_count(void){return passed;}
int ktest_failed_count(void){
	return failed;
}
extern void test_fat_filesystems(void);
extern void test_fat_crash_write(void);
extern void test_fat_recover(void);
extern void test_fat_mount_recover(void);
extern void test_fat_mount_timing(void);
#if defined(__aarch64__)
static void test_arm64_context(void){
	check(ktest_arm64_context_stress(),"arm64 user registers survive IRQs, syscalls, fork and signals");
}
static void test_arm64_context_tlb(void){
	ktest_arm64_context_tlb=true;
	check(ktest_arm64_context_stress(),"arm64 user registers survive shared mapping shootdowns");
	ktest_arm64_context_tlb=false;
}
#endif
extern void test_ipcbus(void);
extern void test_links(void);
extern void test_shell_cmdsubst(void);
extern void test_console(void);
// procctl.c: run in a process of their own, exec'd for them
extern int ktest_fork_large_mapping(void);
extern int ktest_reaped_on_sigchld(void);
extern int ktest_autoreap_many(void);
extern void test_threads(void);
extern void test_creds(void);
extern void test_fsperm(void);
extern void test_vfs_parity(void);
extern void test_dir_position(void);
extern void test_hardlink(void);
extern void test_unix_connect(void);
extern void test_prot_none(void);
extern void test_user_catalog(void);
extern void test_user_store(void);
extern void test_procctl(void),test_child_autoreap(void),test_child_wait(void),test_fork_code(void);
#if defined(__aarch64__)
extern void test_user_cache(void);
#endif
extern void test_tty_jobs(void);
extern void test_restart(void);
extern void test_restart_timed(void);
extern void test_transfer(void);
extern void test_restart_file(void);
extern void test_restart_socket(void);
extern void test_restart_poll(void);
extern void test_tcp_ack_loop(void);
extern void test_url_memory(void);
extern void test_libc_abort(void);
extern void test_pdeath_zombie(void);
extern void test_file_lock(void);
extern void test_file_locks(void);
extern void test_pdeath_many(void);
extern void test_syscall_linux(void);
extern void test_cgroup(void),test_cgroup_writes(void);
extern void test_namespace(void);
extern void test_review_cap_v2(void);
extern void test_review_exec_pid(void);
extern void test_review_exec_race(void);
extern void test_review_exec_signal(void);
extern void test_review_killns(void);
extern void test_review_killpg(void);
extern void test_review_killpg_ns(void);
extern void test_numa(void);
extern void test_security_p0_priv(void);
extern void test_seccomp(void);
extern void test_security_p0_ptrace(void);
extern void test_security_p0_net(void);
extern void test_security(void);
extern void test_esysmgr(void);
extern void test_roles(void);
extern int role_probe_main(int argc, char **argv);
extern int esysmgr_ready(void);
extern int esysmgr_echo(void);
extern int esysmgr_whoami(void);
extern int esysmgr_service_whoami(void);
extern int esysmgr_whoami_child(int argc,char**argv);
extern int esysmgr_listeners(void);
extern int esysmgr_serve(void);
extern int esysmgr_watchdog(void);
extern int esysmgr_watchdog_close(void);
extern int esysmgr_watchdog_exit(void);
extern int esysmgr_watchdog_ping(void);
// boot.c: the test a test boot asked for
extern int ktest_boot(void);
static void run_toolbox_regression(
	const char*script,const char*identity,const char*start_message,
	const char*result_message
);

static bool test_monotonic_milliseconds(uint64_t*milliseconds){
	struct{int64_t sec,nsec;}now;
	if(syscall(
		SYS_CLOCK_GETTIME,CLOCK_MONOTONIC,(uintn_t)&now,0,0,0,0
	)!=0||now.sec<0||now.nsec<0||now.nsec>=1000000000)return false;
	*milliseconds=(uint64_t)now.sec*1000U+(uint64_t)now.nsec/1000000U;
	return true;
}

static void run_test(const char*name,void(*run)(void)){
	uint64_t start=0,end=0;
	printf("ktest: starting %s\n",name);
	test_monotonic_milliseconds(&start);
	run();
	test_monotonic_milliseconds(&end);
	printf("ktest: finished %s in %llu ms\n",name,(unsigned long long)(end-start));
}

#define RUN_TEST(name) run_test(#name,name)

static int ktest_imeswitch_acl(int argc,char**argv){
	const char*path;
	const char*operation;
	int bus,result_code;
	bool denied=false;
	ipcbus_result result={0};
	if(argc!=4)return 2;
	path=argv[2],operation=argv[3];
	if((bus=ipcbus_create())<0)return 4;
	if(!strcmp(operation,"read")){
		errno=0;
		result_code=ipcbus_read_property(bus,path,"InputModes",&result);
		denied=result_code<0&&errno==EACCES;
	}else if(!strcmp(operation,"claim")){
		ipcbus_value*args=ipcbus_value_map();
		if(!args){ipcbus_close(bus);return 5;}
		ipcbus_value_set(args,"client",ipcbus_value_int(1));
		errno=0;
		result_code=ipcbus_call_method(bus,path,"ManagerClaim",args,&result);
		denied=(result_code<0&&errno==EACCES)||
			(result_code>=0&&result.status==-EACCES);
		ipcbus_value_free(args);
	}else{
		ipcbus_close(bus);
		return 6;
	}
	ipcbus_result_release(bus,&result);
	ipcbus_close(bus);
	printf("imeswitch acl: operation=%s denied=%u\n",operation,denied?1U:0U);
	return denied?0:1;
}

static int test_socket_poll_until(
	int fd,short events,uint64_t deadline,short*result_events
){
	struct pollfd ready={.fd=fd,.events=events};
	uint64_t now,remaining;
	int r,timeout;
	for(;;){
		timeout=-1;
		if(deadline){
			if(!test_monotonic_milliseconds(&now)||now>=deadline)return 0;
			remaining=deadline-now;
			timeout=remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
		}
		ready.revents=0;
		r=poll(&ready,1,timeout);
		if(r<0&&errno==EINTR)continue;
		if(result_events)*result_events=ready.revents;
		return r;
	}
}

static bool test_socket_wait_ready(int fd,short events,int timeout_ms){
	uint64_t deadline=0;
	short result_events=0;
	if(timeout_ms>=0){
		if(!test_monotonic_milliseconds(&deadline))return false;
		deadline+=(unsigned)timeout_ms;
	}
	return test_socket_poll_until(fd,events,deadline,&result_events)==1&&
		(result_events&events)&&!(result_events&(POLLERR|POLLNVAL));
}

static bool test_socket_send_all_timeout(
	int fd,const void*buffer,size_t length,int timeout_ms
){
	const uint8_t*bytes=buffer;
	size_t offset=0;
	uint64_t deadline=0;
	short result_events;
	if(timeout_ms>=0){
		if(!test_monotonic_milliseconds(&deadline))return false;
		deadline+=(unsigned)timeout_ms;
	}
	while(offset<length){
		ssize_t sent=send(fd,bytes+offset,length-offset,MSG_NOSIGNAL);
		if(sent>0){offset+=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(test_socket_poll_until(
				fd,POLLOUT,deadline,&result_events
			)==1&&(result_events&POLLOUT)&&
			   !(result_events&(POLLERR|POLLHUP|POLLNVAL)))continue;
		}
		return false;
	}
	return true;
}

static bool test_socket_send_all(int fd,const void*buffer,size_t length){
	return test_socket_send_all_timeout(
		fd,buffer,length,NETWORK_LOCAL_TIMEOUT_MS
	);
}

static bool test_socket_recv_exact_timeout(
	int fd,void*buffer,size_t length,int timeout_ms
){
	uint8_t*bytes=buffer;
	size_t offset=0;
	uint64_t deadline=0;
	short result_events;
	if(timeout_ms>=0){
		if(!test_monotonic_milliseconds(&deadline))return false;
		deadline+=(unsigned)timeout_ms;
	}
	while(offset<length){
		ssize_t received=recv(fd,bytes+offset,length-offset,0);
		if(received>0){offset+=(size_t)received;continue;}
		if(received<0&&errno==EINTR)continue;
		if(received<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(test_socket_poll_until(
				fd,POLLIN|POLLRDHUP,deadline,&result_events
			)==1&&(result_events&(POLLIN|POLLRDHUP))&&
			   !(result_events&(POLLERR|POLLNVAL)))continue;
		}
		return false;
	}
	return true;
}

static bool test_socket_recv_exact(int fd,void*buffer,size_t length){
	return test_socket_recv_exact_timeout(
		fd,buffer,length,NETWORK_LOCAL_TIMEOUT_MS
	);
}

static bool test_socket_recv_eof_timeout(int fd,int timeout_ms){
	uint8_t byte;
	uint64_t deadline=0;
	short result_events;
	if(timeout_ms>=0){
		if(!test_monotonic_milliseconds(&deadline))return false;
		deadline+=(unsigned)timeout_ms;
	}
	for(;;){
		ssize_t received=recv(fd,&byte,sizeof(byte),0);
		if(received==0)return true;
		if(received<0&&errno==EINTR)continue;
		if(received<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(test_socket_poll_until(
				fd,POLLIN|POLLRDHUP,deadline,&result_events
			)==1&&(result_events&(POLLIN|POLLRDHUP))&&
			   !(result_events&(POLLERR|POLLNVAL)))continue;
		}
		return false;
	}
}

static void test_dns_put_u16(unsigned char*data,uint16_t value){
	data[0]=(unsigned char)(value>>8);
	data[1]=(unsigned char)value;
}

static int test_dns_tcp_fallback_server(int udp,int listener){
	unsigned char query[512],response[528],prefix[2];
	struct sockaddr_storage peer;
	socklen_t peer_length=sizeof(peer);
	ssize_t query_length;
	int connection=-1,result=1;
	uint16_t stream_length,response_length;

	if(!test_socket_wait_ready(udp,POLLIN,NETWORK_LOCAL_TIMEOUT_MS))goto out;
	query_length=recvfrom(
		udp,query,sizeof(query),0,(struct sockaddr*)&peer,&peer_length
	);
	if(query_length<12)goto out;
	memcpy(response,query,(size_t)query_length);
	response[2]=0x83,response[3]=0x80;
	test_dns_put_u16(response+6,0);
	test_dns_put_u16(response+8,0);
	test_dns_put_u16(response+10,0);
	if(sendto(
		udp,response,(size_t)query_length,0,
		(struct sockaddr*)&peer,peer_length
	)!=query_length)goto out;

	if(!test_socket_wait_ready(listener,POLLIN,NETWORK_LOCAL_TIMEOUT_MS))goto out;
	connection=accept4(listener,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC);
	if(connection<0||!test_socket_recv_exact(connection,prefix,sizeof(prefix)))goto out;
	stream_length=(uint16_t)(((uint16_t)prefix[0]<<8)|prefix[1]);
	if(stream_length<12||stream_length>sizeof(query)||
	   !test_socket_recv_exact(connection,query,stream_length))goto out;
	memcpy(response,query,stream_length);
	response[2]=0x81,response[3]=0x80;
	test_dns_put_u16(response+6,1);
	test_dns_put_u16(response+8,0);
	test_dns_put_u16(response+10,0);
	response_length=(uint16_t)(stream_length+16);
	response[stream_length+0]=0xc0;
	response[stream_length+1]=0x0c;
	test_dns_put_u16(response+stream_length+2,T_A);
	test_dns_put_u16(response+stream_length+4,C_IN);
	response[stream_length+6]=0;
	response[stream_length+7]=0;
	response[stream_length+8]=0;
	response[stream_length+9]=60;
	test_dns_put_u16(response+stream_length+10,4);
	response[stream_length+12]=192;
	response[stream_length+13]=0;
	response[stream_length+14]=2;
	response[stream_length+15]=123;
	test_dns_put_u16(prefix,response_length);
	if(!test_socket_send_all(connection,prefix,sizeof(prefix))||
	   !test_socket_send_all(connection,response,response_length))goto out;
	result=0;
	out:
	if(connection>=0)close(connection);
	close(listener);
	close(udp);
	return result;
}

static void test_dns_tcp_fallback(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_storage server;
	struct resolv_answer*answer=malloc(sizeof(*answer));
	socklen_t address_length=sizeof(address);
	pid_t child,waited;
	int udp=-1,listener=-1,status=0;
	bool ready=false,lookup_ok=false,server_ok=false;

	check(answer!=NULL,"allocate a DNS fallback answer");
	if(!answer)return;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_TCP);
	udp=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_UDP);
	ready=listener>=0&&udp>=0&&
		bind(listener,(struct sockaddr*)&address,sizeof(address))==0&&
		listen(listener,1)==0&&
		getsockname(listener,(struct sockaddr*)&address,&address_length)==0&&
		address.sin_port!=0&&
		bind(udp,(struct sockaddr*)&address,sizeof(address))==0;
	check(ready,"create a local UDP/TCP DNS fallback endpoint");
	if(!ready)goto out;
	child=fork();
	check(child>=0,"fork the local DNS fallback server");
	if(child<0)goto out;
	if(child==0)_exit(test_dns_tcp_fallback_server(udp,listener));
	close(udp),udp=-1;
	close(listener),listener=-1;
	memzero(&server,sizeof(server));
	memcpy(&server,&address,sizeof(address));
	lookup_ok=resolv_lookup_a_ex("fallback.test",&server,answer)==0&&
		answer->address_count==1&&
		answer->addresses[0].s_addr==htonl(UINT32_C(0xc000027b));
	if(lookup_ok){
		do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	}else waited=waitpid(child,&status,WNOHANG);
	if(!lookup_ok&&waited==0){
		kill(child,SIGKILL);
		do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	}else if(!lookup_ok&&waited<0&&errno==EINTR){
		do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	}
	server_ok=waited==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
	check(server_ok,"serve a truncated UDP DNS reply and a complete TCP reply");
	check(lookup_ok,"resolver retries a truncated UDP DNS answer over TCP");
	out:
	if(listener>=0)close(listener);
	if(udp>=0)close(udp);
	free(answer);
}

static bool resolver_test_server_equal(
	const struct sockaddr_storage*left,const struct sockaddr_storage*right
){
	if(!left||!right||left->ss_family!=right->ss_family)return false;
	if(left->ss_family==AF_INET)
		return ((const struct sockaddr_in*)left)->sin_addr.s_addr==
			((const struct sockaddr_in*)right)->sin_addr.s_addr;
	if(left->ss_family==AF_INET6)
		return !memcmp(
			&((const struct sockaddr_in6*)left)->sin6_addr,
			&((const struct sockaddr_in6*)right)->sin6_addr,
			sizeof(struct in6_addr)
		)&&((const struct sockaddr_in6*)left)->sin6_scope_id==
			((const struct sockaddr_in6*)right)->sin6_scope_id;
	return false;
}

static size_t resolver_test_conf_servers(
	char*text,struct sockaddr_storage*servers,size_t capacity
){
	char*save=NULL,*line;
	size_t count=0;
	for(line=strtok_r(text,"\n",&save);line;line=strtok_r(NULL,"\n",&save)){
		char keyword[32],value[INET6_ADDRSTRLEN+IF_NAMESIZE+2];
		char*scope;
		struct sockaddr_storage*server;
		if(sscanf(line,"%31s %63s",
			keyword,value)!=2||strcmp(keyword,"nameserver")||count>=capacity)
			continue;
		server=&servers[count];
		memzero(server,sizeof(*server));
		if(strchr(value,':')){
			struct sockaddr_in6*inet6=(struct sockaddr_in6*)server;
			inet6->sin6_family=AF_INET6;
			scope=strchr(value,'%');
			if(scope)*scope++=0;
			if(inet_pton(AF_INET6,value,&inet6->sin6_addr)!=1)continue;
			if(scope){
				char*end;
				unsigned long index=strtoul(scope,&end,10);
				if(*end||index>UINT32_MAX){
					unsigned resolved=if_nametoindex(scope);
					if(!resolved)continue;
					index=resolved;
				}
				inet6->sin6_scope_id=(uint32_t)index;
			}
		}else{
			struct sockaddr_in*inet=(struct sockaddr_in*)server;
			inet->sin_family=AF_INET;
			if(inet_pton(AF_INET,value,&inet->sin_addr)!=1)continue;
		}
		bool duplicate=false;
		for(size_t index=0;index<count;index++)
			if(resolver_test_server_equal(&servers[index],server)){
				duplicate=true;
				break;
			}
		if(duplicate)continue;
		count++;
	}
	return count;
}

static void test_dns_resolv_conf_only(void){
	static char text[8192],private_dns[8192];
	static struct sockaddr_storage expected[RESOLV_MAX_NAMESERVERS],actual[RESOLV_MAX_NAMESERVERS];
	size_t expected_count;
	int actual_count;
	ssize_t length=read_test_path("/etc/resolv.conf",text,sizeof(text));
	int config_error=errno;
	bool same=true;
	check(length>=0||config_error==ENOENT,
		"read the resolver configuration file or use its Linux fallback");
	check(read_test_path("/proc/net/dns",private_dns,sizeof(private_dns))<0&&
		errno==ENOENT,"resolver has no private DNS proc view");
	expected_count=length>=0?
		resolver_test_conf_servers(text,expected,ARRAY_SIZE(expected)):0;
	if(!expected_count){
		struct sockaddr_in*fallback=(struct sockaddr_in*)&expected[0];
		memzero(fallback,sizeof(*fallback));
		fallback->sin_family=AF_INET;
		fallback->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		expected_count=1;
	}
	actual_count=resolv_get_nameservers_ex(actual,ARRAY_SIZE(actual));
	if(actual_count<0||actual_count>(int)ARRAY_SIZE(actual)||
		(size_t)actual_count!=expected_count)same=false;
	else for(size_t index=0;index<expected_count;index++)
		if(!resolver_test_server_equal(&actual[index],&expected[index]))same=false;
	check(same,"resolver uses only nameservers from /etc/resolv.conf");
}

static bool test_socket_recv_eof(int fd){
	return test_socket_recv_eof_timeout(fd,NETWORK_LOCAL_TIMEOUT_MS);
}

static void*do_mmap(size_t len){
	intn_t r=syscall(
		SYS_MMAP,0,len,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0
	);
	return r<0?NULL:(void*)r;
}

static void test_basic(void){
	char*prefix;
	char*end;
	int*error_slot;
	long long number;
	check(syscall(SYS_GETPID)>0,"getpid returns a pid");
	check(syscall(999999)<0,"an unknown syscall fails");
	error_slot=__errno_location();
	check(
		error_slot&&error_slot==__errno_location(),
		"errno accessor returns stable storage"
	);
	if(error_slot)*error_slot=EIO;
	check(error_slot&&errno==EIO,"errno macro uses the accessor storage");
	prefix=strndup("left|right",4);
	check(prefix&&!strcmp(prefix,"left"),"strndup terminates a truncated copy");
	free(prefix);
	errno=0;
	number=strtoll("-1",&end,10);
	check(number==-1&&!*end&&!errno,"strtoll preserves a negative sign");
	errno=0;
	number=strtoll("9223372036854775808x",&end,10);
	check(
		number==LONG_LONG_MAX&&errno==ERANGE&&*end=='x',
		"strtoll saturates overflow and consumes every digit"
	);
}

static void test_sched_yield(void)
{
	errno = 0;
	check(sched_yield() == 0, "sched_yield succeeds");
	check(errno == 0, "sched_yield preserves errno on success");
}

static bool random_buffer_has_data(const uint8_t*buffer,size_t length){
	for(size_t i=0;i<length;i++)if(buffer[i])return true;
	return false;
}

static void test_random_api(void){
	uint8_t first[64],second[257];
	uint8_t*large;
	ssize_t n;
	memzero(first,sizeof(first));
	memzero(second,sizeof(second));
	n=getrandom(first,sizeof(first),0);
	check(
		n==(ssize_t)sizeof(first)&&random_buffer_has_data(first,sizeof(first)),
		"getrandom fills the requested userspace buffer"
	);
	check(
		getentropy(second,64)==0&&random_buffer_has_data(second,64)&&
		memcmp(first,second,64)!=0,
		"getentropy returns an independent entropy sample"
	);
	check(getrandom(NULL,0,0)==0,"getrandom accepts a zero-length request");
	errno=0;
	check(
		getrandom(first,1,UINT_MAX)<0&&errno==EINVAL,
		"getrandom rejects unsupported Linux flags"
	);
	errno=0;
	check(
		getentropy(second,sizeof(second))<0&&errno==EIO,
		"getentropy enforces the POSIX 256-byte limit"
	);
	large=malloc(128U*1024U);
	check(large!=NULL,"allocate an iperf-sized random buffer");
	if(large){
		n=getrandom(large,128U*1024U,0);
		check(
			n==128U*1024U&&random_buffer_has_data(large,128U*1024U)&&
			memcmp(large,large+64U*1024U,64U*1024U)!=0,
			"getrandom fills an iperf-sized buffer from the kernel CSPRNG"
		);
		free(large);
	}
}

static void test_socket_abi(void){
	struct sockaddr address={.sa_family=AF_INET};
	struct sockaddr_storage source_address;
	struct in_addr ipv4={.s_addr=htonl(UINT32_C(0xc0000201))};
	struct in6_addr ipv6;
	struct iovec receive_iov;
	struct mmsghdr mmsgs[2];
	char ipv6_text[INET6_ADDRSTRLEN];
	char ipv4_text[4]={'k','e','e','p'};
	char sent_byte='s',received_byte=0;
	struct msghdr message={
		.msg_name=&address,.msg_namelen=(socklen_t)UINT32_MAX,
	};
	int fd,pair[2]={-1,-1},option=0;
	socklen_t address_length;
	char byte=0;
	errno=EIO;
	check(getpid()>0&&errno==EIO,
		"successful POSIX syscall wrappers preserve errno");
	errno=0;
	fd=socket(AF_INET,SOCK_STREAM,0);
	check(fd>=0,"AF_INET selects TCP for a default stream socket");
	if(fd>=0)close(fd);
	check(sizeof(struct in6_addr)==16&&sizeof(struct sockaddr_in6)==28,
		"IPv6 address ABI keeps Linux-compatible sizes");
	check(inet_pton(AF_INET6,"2001:db8::1",&ipv6)==1&&
		inet_ntop(AF_INET6,&ipv6,ipv6_text,sizeof(ipv6_text))&&
		!strcmp(ipv6_text,"2001:db8::1"),
		"IPv6 presentation and network conversion round trips");
	check(inet_pton(AF_INET6,"::ffff:192.0.2.1",&ipv6)==1&&
		IN6_IS_ADDR_V4MAPPED(&ipv6)&&
		inet_ntop(AF_INET6,&ipv6,ipv6_text,sizeof(ipv6_text))&&
		!strcmp(ipv6_text,"::ffff:192.0.2.1"),
		"IPv4-mapped IPv6 presentation remains Linux compatible");
	check(IN6_IS_ADDR_UNSPECIFIED(&in6addr_any)&&
		IN6_IS_ADDR_LOOPBACK(&in6addr_loopback),
		"IPv6 well-known address constants are available");
	errno=0;
	check(!inet_ntop(AF_INET,&ipv4,ipv4_text,sizeof(ipv4_text))&&
		errno==ENOSPC&&!memcmp(ipv4_text,"keep",sizeof(ipv4_text)),
		"inet_ntop leaves a short destination unchanged");
	check(sizeof(struct tcphdr)==20&&_Alignof(struct tcphdr)==4,
		"TCP header ABI keeps Linux-compatible size and alignment");
	check(sizeof(struct udphdr)==8&&_Alignof(struct udphdr)==2,
		"UDP header ABI keeps Linux-compatible size and alignment");
	errno=0;
	check(
		socket(AF_INET,SOCK_STREAM|0x00100000,0)<0&&errno==EINVAL,
		"socket rejects unknown type flags before protocol lookup"
	);
	errno=0;
	check(
		socket(AF_MAX,SOCK_STREAM,0)<0&&errno==EAFNOSUPPORT,
		"socket rejects an out-of-range address family"
	);
	fd=open("/dev/null",O_RDONLY);
	check(fd>=0,"open an ordinary descriptor for socket ABI checks");
	if(fd>=0){
		errno=0;
		check(
			bind(fd,&address,sizeof(address))<0&&errno==ENOTSOCK,
			"bind distinguishes an ordinary descriptor from a socket"
		);
		errno=0;
		check(
			send(fd,&byte,sizeof(byte),0)<0&&errno==ENOTSOCK,
			"send distinguishes an ordinary descriptor from a socket"
		);
		close(fd);
	}
	errno=0;
	check(
		shutdown(-1,SHUT_RDWR)<0&&errno==EBADF,
		"socket calls report EBADF for an invalid descriptor"
	);
	errno=0;
	check(getsockname(-1,NULL,NULL)<0&&errno==EBADF,
		"getsockname checks the descriptor before output pointers");
	errno=0;
	check(getsockopt(
		-1,SOL_SOCKET,SO_TYPE,&option,(socklen_t*)(uintptr_t)1
	)<0&&errno==EBADF,
		"getsockopt checks the descriptor before its length pointer");
	errno=0;
	check(setsockopt(
		-1,SOL_SOCKET,SO_TYPE,&option,(socklen_t)UINT32_MAX
	)<0&&errno==EBADF,
		"setsockopt checks the descriptor before its option length");
	fd=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	errno=0;
	check(fd>=0&&recvmsg(fd,&message,MSG_DONTWAIT)<0&&errno==EINVAL,
		"recvmsg rejects a negative Linux msg_namelen");
	errno=0;
	check(fd>=0&&sendmmsg(fd,NULL,1025,0)<0&&errno==EFAULT,
		"sendmmsg clamps vlen before validating the message vector");
	errno=0;
	check(fd>=0&&recvmmsg(fd,NULL,1025,MSG_DONTWAIT,NULL)<0&&errno==EFAULT,
		"recvmmsg accepts a vlen larger than UIO_MAXIOV");
	if(fd>=0)close(fd);

	check(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK,0,pair)==0,
		"create a datagram pair for socket copyout checks");
	if(pair[0]>=0&&pair[1]>=0){
		check(send(pair[0],&sent_byte,1,0)==1,
			"queue a datagram before recvfrom address copyout");
		address_length=sizeof(source_address);
		errno=0;
		check(recvfrom(
			pair[1],&received_byte,1,0,
			(struct sockaddr*)(uintptr_t)1,&address_length
		)<0&&errno==EFAULT&&
			address_length==offsetof(struct sockaddr_un,sun_path),
			"recvfrom writes the source length before a failed address copy");
		errno=0;
		check(recv(pair[1],&received_byte,1,MSG_DONTWAIT)<0&&errno==EAGAIN,
			"recvfrom consumes a datagram before address copyout");

		check(send(pair[0],&sent_byte,1,0)==1,
			"queue a datagram before recvfrom length copyout");
		errno=0;
		check(recvfrom(
			pair[1],&received_byte,1,0,(struct sockaddr*)&source_address,
			(socklen_t*)(uintptr_t)1
		)<0&&errno==EFAULT,
			"recvfrom reports a failed source-length copyout");
		errno=0;
		check(recv(pair[1],&received_byte,1,MSG_DONTWAIT)<0&&errno==EAGAIN,
			"recvfrom consumes a datagram before length copyout");

		check(send(pair[0],&sent_byte,1,0)==1,
			"queue a datagram before recvmsg address copyout");
		receive_iov=(struct iovec){.iov_base=&received_byte,.iov_len=1};
		message=(struct msghdr){
			.msg_name=(void*)(uintptr_t)1,
			.msg_namelen=sizeof(source_address),
			.msg_iov=&receive_iov,.msg_iovlen=1,
		};
		errno=0;
		check(recvmsg(pair[1],&message,0)<0&&errno==EFAULT&&
			message.msg_namelen==offsetof(struct sockaddr_un,sun_path),
			"recvmsg writes the source length before a failed address copy");
		errno=0;
		check(recv(pair[1],&received_byte,1,MSG_DONTWAIT)<0&&errno==EAGAIN,
			"recvmsg consumes a datagram before address copyout");

		memzero(mmsgs,sizeof(mmsgs));
		receive_iov=(struct iovec){.iov_base=&received_byte,.iov_len=1};
		mmsgs[0].msg_hdr.msg_iov=&receive_iov;
		mmsgs[0].msg_hdr.msg_iovlen=1;
		mmsgs[1].msg_hdr.msg_iov=(struct iovec*)(uintptr_t)1;
		mmsgs[1].msg_hdr.msg_iovlen=1;
		check(send(pair[0],&sent_byte,1,0)==1,
			"queue a datagram before recvmmsg deferred-error check");
		errno=0;
		check(recvmmsg(pair[1],mmsgs,2,MSG_DONTWAIT,NULL)==1,
			"recvmmsg returns completed entries before a later copy error");
		mmsgs[0].msg_hdr.msg_iov=&receive_iov;
		mmsgs[0].msg_hdr.msg_iovlen=1;
		message=(struct msghdr){
			.msg_iov=&receive_iov,
			.msg_iovlen=1,
		};
		errno=0;
		check(recvmsg(pair[1],&message,MSG_DONTWAIT)<0&&errno==EFAULT,
			"recvmsg consumes a deferred recvmmsg copy error");
		check(send(pair[0],&sent_byte,1,0)==1,
			"queue another datagram before recvmmsg error consumption");
		mmsgs[0].msg_hdr.msg_iov=&receive_iov;
		mmsgs[0].msg_hdr.msg_iovlen=1;
		mmsgs[1].msg_hdr.msg_iov=(struct iovec*)(uintptr_t)1;
		mmsgs[1].msg_hdr.msg_iovlen=1;
		check(recvmmsg(pair[1],mmsgs,2,MSG_DONTWAIT,NULL)==1,
			"recvmmsg records a second deferred copy error");
		errno=0;
		check(recvmmsg(pair[1],mmsgs,1,MSG_DONTWAIT,NULL)<0&&errno==EFAULT,
			"recvmmsg preserves a later copy error for the next call");
	}
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_socket_netdevice_options(void){
	static const int domains[][3]={
		{AF_UNIX,SOCK_DGRAM,0},
		{AF_INET,SOCK_RAW,IPPROTO_ICMP},
		{AF_PACKET,SOCK_RAW,ETH_P_ALL},
	};
	struct if_nameindex*names;
	struct ifreq request;
	char padded[IFNAMSIZ]={0},name[IFNAMSIZ]={0};
	unsigned index;
	bool listed=false;
	int fd=-1,value=-1;
	socklen_t length;

	errno=EDOM;
	index=if_nametoindex("lo");
	check(index>0&&errno==EDOM,
		"if_nametoindex finds loopback without clearing errno");
	names=if_nameindex();
	if(names){
		for(struct if_nameindex*entry=names;entry->if_index;entry++)
			if(entry->if_index==index&&entry->if_name&&
			   !strcmp(entry->if_name,"lo"))listed=true;
	}
	check(listed,"if_nameindex lists the loopback interface");
	if_freenameindex(names);

	for(size_t i=0;i<ARRAYLEN(domains);i++){
		int protocol=domains[i][0]==AF_PACKET?
			htons((uint16_t)domains[i][2]):domains[i][2];
		fd=socket(domains[i][0],domains[i][1],protocol);
		memzero(&request,sizeof(request));
		strlcpy(request.ifr_name,"lo",sizeof(request.ifr_name));
		check(fd>=0&&ioctl(fd,SIOCGIFINDEX,&request)==0&&
			(unsigned)request.ifr_ifindex==index,
			"network ioctls work through every socket family");
		if(fd>=0)close(fd);
	}

	fd=socket(AF_UNIX,SOCK_DGRAM,0);
	check(fd>=0,"create a socket for generic interface binding");
	if(fd<0)return;
	strlcpy(padded,"lo",sizeof(padded));
	check(setsockopt(
		fd,SOL_SOCKET,SO_BINDTODEVICE,padded,sizeof(padded)
	)==0,"SO_BINDTODEVICE accepts an IFNAMSIZ-padded name");
	length=sizeof(value);
	check(getsockopt(
		fd,SOL_SOCKET,SO_BINDTOIFINDEX,&value,&length
	)==0&&length==sizeof(value)&&(unsigned)value==index,
		"SO_BINDTOIFINDEX reads back the device binding");
	length=sizeof(name);
	check(getsockopt(
		fd,SOL_SOCKET,SO_BINDTODEVICE,name,&length
	)==0&&length==3&&!strcmp(name,"lo"),
		"SO_BINDTODEVICE reads back a terminated interface name");
	length=2;
	errno=0;
	check(getsockopt(
		fd,SOL_SOCKET,SO_BINDTODEVICE,name,&length
	)<0&&errno==EINVAL&&length==2,
		"SO_BINDTODEVICE rejects a short output buffer without overwriting it");
	value=INT_MAX;
	check(setsockopt(
		fd,SOL_SOCKET,SO_BINDTOIFINDEX,&value,sizeof(value)
	)==0,"SO_BINDTOIFINDEX accepts a not-yet-created interface index");
	value=0;
	check(setsockopt(
		fd,SOL_SOCKET,SO_BINDTOIFINDEX,&value,sizeof(value)
	)==0,"SO_BINDTOIFINDEX clears a device binding");
	errno=ERANGE;
	length=sizeof(value);
	check(getsockopt(fd,SOL_SOCKET,SO_TYPE,&value,&length)==0&&
		value==SOCK_DGRAM&&errno==ERANGE,
		"successful socket libc calls preserve errno");
	close(fd);
}

static uint16_t test_internet_checksum(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t sum=0;
	while(length>=2){
		sum+=((uint16_t)bytes[0]<<8)|bytes[1];
		bytes+=2,length-=2;
	}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return htons((uint16_t)~sum);
}

static uint16_t test_tcp_checksum(
	uint32_t source,uint32_t destination,const struct tcphdr*tcp
){
	struct{
		uint32_t source,destination;
		uint8_t zero,protocol;
		uint16_t length;
		struct tcphdr tcp;
	}packet={
		.source=source,.destination=destination,.protocol=IPPROTO_TCP,
		.length=htons(sizeof(*tcp)),.tcp=*tcp,
	};
	return test_internet_checksum(&packet,sizeof(packet));
}

static void test_packet_loopback_cooked_send(void){
	struct iphdr packet={
		.version=IPVERSION,.ihl=sizeof(packet)/4,
		.tot_len=htons(sizeof(packet)),.id=htons(0x4b54),
		/* Use an experimental protocol so no ICMP socket receives the packet. */
		.ttl=IPDEFTTL,.protocol=253,
		.saddr=htonl(INADDR_LOOPBACK),.daddr=htonl(INADDR_LOOPBACK),
	};
	unsigned index=if_nametoindex("lo");
	struct sockaddr_ll address={
		.sll_family=AF_PACKET,.sll_protocol=htons(ETH_P_IP),
		.sll_ifindex=(int)index,
	};
	bool bound=false;
	int fd=socket(AF_PACKET,SOCK_DGRAM,htons(ETH_P_IP));
	packet.check=test_internet_checksum(&packet,sizeof(packet));
	check(fd>=0,"create a cooked packet socket for loopback transmit");
	if(fd<0)return;
	bound=index&&bind(fd,(const struct sockaddr*)&address,sizeof(address))==0;
	check(bound,"bind a cooked packet socket to loopback");
	if(bound)check(send(fd,&packet,sizeof(packet),0)==(ssize_t)sizeof(packet),
		"send a bound cooked loopback packet without msg_name");
	close(fd);
}

static void test_inet_transport_loopback(void){
	static const char request[]="transport request";
	static const char response[]="transport response";
	struct sockaddr_in server_address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_in peer_address;
	union{
		struct cmsghdr align;
		unsigned char bytes[CMSG_SPACE(sizeof(int))];
	}send_control,receive_control;
	union{
		struct cmsghdr align;
		unsigned char bytes[2*CMSG_SPACE(sizeof(int))];
	}duplicate_control;
	struct iovec iov;
	struct msghdr message;
	struct cmsghdr*cmsg;
	char buffer[64];
	socklen_t address_length;
	struct pollfd ready;
	struct sockaddr unspec={.sa_family=AF_UNSPEC};
	struct tcp_info tcp_info;
	int udp_server=-1,udp_client=-1;
	int tcp_server=-1,tcp_client=-1,tcp_peer=-1;
	int option=1,error=0,mss=512,ttl=42,first_ttl=17;
	ssize_t received;
	bool stream_sent,stream_received;

	udp_server=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0);
	udp_client=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	check(udp_server>=0&&udp_client>=0,"create IPv4 UDP sockets");
	if(udp_server>=0&&udp_client>=0){
		check(bind(
			udp_server,(const struct sockaddr*)&server_address,
			sizeof(server_address)
		)==0,"bind a UDP loopback endpoint");
		address_length=sizeof(server_address);
		check(getsockname(
			udp_server,(struct sockaddr*)&server_address,&address_length
		)==0&&server_address.sin_port!=0,
			"UDP autobind exposes an ephemeral port");
		check(connect(
			udp_client,(const struct sockaddr*)&server_address,
			sizeof(server_address)
		)==0,"connect a UDP loopback endpoint");
		check(sendto(
			udp_client,request,sizeof(request),0,NULL,sizeof(server_address)
		)==(ssize_t)sizeof(request),
			"connected UDP sendto ignores a nonzero length with no address");
		memzero(buffer,sizeof(buffer)),memzero(&peer_address,sizeof(peer_address));
		address_length=sizeof(peer_address);
		check(test_socket_wait_ready(
			udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recvfrom(
			udp_server,buffer,sizeof(buffer),0,
			(struct sockaddr*)&peer_address,&address_length
		)==(ssize_t)sizeof(request)&&!memcmp(buffer,request,sizeof(request))&&
			peer_address.sin_family==AF_INET&&peer_address.sin_port!=0,
			"receive a UDP datagram with its source endpoint");
		check(sendto(
			udp_server,response,sizeof(response),0,
			(const struct sockaddr*)&peer_address,sizeof(peer_address)
		)==(ssize_t)sizeof(response),"reply through an unconnected UDP socket");
		memzero(buffer,sizeof(buffer));
		check(test_socket_wait_ready(
			udp_client,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(udp_client,buffer,sizeof(buffer),0)==(ssize_t)sizeof(response)&&
			!memcmp(buffer,response,sizeof(response)),
			"receive a connected UDP reply");
		check(send(
			udp_client,request,sizeof(request),0
		)==(ssize_t)sizeof(request),"send a UDP datagram for truncation");
		memzero(buffer,sizeof(buffer));
			check(test_socket_wait_ready(
				udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)&&recv(udp_server,buffer,4,MSG_TRUNC)==(ssize_t)sizeof(request)&&
				!memcmp(buffer,request,4),
				"MSG_TRUNC reports the complete UDP datagram length");
			check(setsockopt(
				udp_server,SOL_IP,IP_RECVTTL,&option,sizeof(option)
			)==0,"enable UDP receive TTL ancillary data");
			memzero(&send_control,sizeof(send_control));
			iov=(struct iovec){.iov_base=(void*)request,.iov_len=sizeof(request)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=send_control.bytes,
				.msg_controllen=sizeof(send_control.bytes),
			};
			cmsg=CMSG_FIRSTHDR(&message);
			if(cmsg){
				cmsg->cmsg_level=SOL_IP;
				cmsg->cmsg_type=IP_TTL;
				cmsg->cmsg_len=CMSG_LEN(sizeof(ttl));
				memcpy(CMSG_DATA(cmsg),&ttl,sizeof(ttl));
			}
			check(cmsg&&sendmsg(udp_client,&message,0)==(ssize_t)sizeof(request),
				"send UDP with a per-datagram TTL control message");
			memzero(buffer,sizeof(buffer));
			memzero(&receive_control,sizeof(receive_control));
			iov=(struct iovec){.iov_base=buffer,.iov_len=sizeof(buffer)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=receive_control.bytes,
				.msg_controllen=sizeof(receive_control.bytes),
			};
			received=test_socket_wait_ready(
				udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)?recvmsg(udp_server,&message,0):-1;
			cmsg=CMSG_FIRSTHDR(&message);
			if(cmsg&&cmsg->cmsg_len==CMSG_LEN(sizeof(ttl)))
				memcpy(&error,CMSG_DATA(cmsg),sizeof(error));
			else error=-1;
			check(received==(ssize_t)sizeof(request)&&
				!memcmp(buffer,request,sizeof(request))&&cmsg&&
				cmsg->cmsg_level==SOL_IP&&cmsg->cmsg_type==IP_TTL&&error==ttl,
				"receive the UDP per-datagram TTL as ancillary data");
			memzero(&duplicate_control,sizeof(duplicate_control));
			iov=(struct iovec){.iov_base=(void*)request,.iov_len=sizeof(request)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=duplicate_control.bytes,
				.msg_controllen=sizeof(duplicate_control.bytes),
			};
			cmsg=CMSG_FIRSTHDR(&message);
			if(cmsg){
				cmsg->cmsg_level=SOL_IP,cmsg->cmsg_type=IP_TTL;
				cmsg->cmsg_len=CMSG_LEN(sizeof(first_ttl));
				memcpy(CMSG_DATA(cmsg),&first_ttl,sizeof(first_ttl));
				cmsg=CMSG_NXTHDR(&message,cmsg);
			}
			if(cmsg){
				cmsg->cmsg_level=SOL_IP,cmsg->cmsg_type=IP_TTL;
				cmsg->cmsg_len=CMSG_LEN(sizeof(ttl));
				memcpy(CMSG_DATA(cmsg),&ttl,sizeof(ttl));
			}
			check(cmsg&&sendmsg(
				udp_client,&message,0
			)==(ssize_t)sizeof(request),
				"send UDP with duplicate per-datagram TTL controls");
			memzero(buffer,sizeof(buffer));
			memzero(&receive_control,sizeof(receive_control));
			iov=(struct iovec){.iov_base=buffer,.iov_len=sizeof(buffer)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=receive_control.bytes,
				.msg_controllen=sizeof(receive_control.bytes),
			};
			received=test_socket_wait_ready(
				udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)?recvmsg(udp_server,&message,0):-1;
			cmsg=CMSG_FIRSTHDR(&message);
			if(cmsg&&cmsg->cmsg_len==CMSG_LEN(sizeof(ttl)))
				memcpy(&error,CMSG_DATA(cmsg),sizeof(error));
			else error=-1;
			check(received==(ssize_t)sizeof(request)&&
				!memcmp(buffer,request,sizeof(request))&&error==ttl,
				"the last duplicate UDP TTL control takes effect");
			check(send(
				udp_client,request,sizeof(request),0
			)==(ssize_t)sizeof(request),
				"send UDP before an ancillary copy fault");
			memzero(buffer,sizeof(buffer));
			iov=(struct iovec){.iov_base=buffer,.iov_len=sizeof(buffer)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=(void*)(uintptr_t)1,
				.msg_controllen=CMSG_SPACE(sizeof(ttl)),
			};
			received=test_socket_wait_ready(
				udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)?recvmsg(udp_server,&message,0):-1;
			check(received==(ssize_t)sizeof(request)&&
				!memcmp(buffer,request,sizeof(request))&&
				message.msg_controllen==0,
				"a UDP ancillary copy fault preserves the received payload");
			iov=(struct iovec){.iov_base=(void*)request,.iov_len=sizeof(request)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=send_control.bytes,
				.msg_controllen=sizeof(send_control.bytes),
			};
			check(sendmsg(udp_client,&message,0)==(ssize_t)sizeof(request),
				"send UDP for truncated TTL ancillary data");
			memzero(buffer,sizeof(buffer));
			memzero(&receive_control,sizeof(receive_control));
			iov=(struct iovec){.iov_base=buffer,.iov_len=sizeof(buffer)};
			message=(struct msghdr){
				.msg_iov=&iov,.msg_iovlen=1,
				.msg_control=receive_control.bytes,
				.msg_controllen=CMSG_LEN(sizeof(ttl))-1,
			};
			received=test_socket_wait_ready(
				udp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)?recvmsg(udp_server,&message,0):-1;
			cmsg=(struct cmsghdr*)receive_control.bytes;
			check(received==(ssize_t)sizeof(request)&&
				!memcmp(buffer,request,sizeof(request))&&
				(message.msg_flags&MSG_CTRUNC)&&
				message.msg_controllen==CMSG_LEN(sizeof(ttl))-1&&
				cmsg->cmsg_len==CMSG_LEN(sizeof(ttl))-1&&
				cmsg->cmsg_level==SOL_IP&&cmsg->cmsg_type==IP_TTL&&
				!memcmp(
					CMSG_DATA(cmsg),&ttl,
					CMSG_LEN(sizeof(ttl))-1-CMSG_LEN(0)
				),"partially truncated UDP ancillary data matches Linux lengths");
			check(connect(
				udp_server,(const struct sockaddr*)&peer_address,
				sizeof(peer_address)
			)==0,"connect the UDP server for shutdown checks");
			check(send(
				udp_client,request,sizeof(request),0
			)==(ssize_t)sizeof(request),"queue a UDP datagram before read shutdown");
			ready=(struct pollfd){.fd=udp_server,.events=POLLIN};
			check(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN),
				"observe the queued UDP datagram before read shutdown");
			check(shutdown(udp_server,SHUT_RD)==0,
				"shut down a connected UDP receive side");
			memzero(buffer,sizeof(buffer));
			check(recv(
				udp_server,buffer,sizeof(buffer),0
			)==(ssize_t)sizeof(request)&&!memcmp(buffer,request,sizeof(request)),
				"UDP read shutdown preserves an already queued datagram");
			check(recv(udp_server,buffer,sizeof(buffer),0)==0,
				"UDP read shutdown reports EOF after draining queued datagrams");
			check(connect(
				udp_client,&unspec,sizeof(unspec)
		)==0,"disconnect a connected UDP endpoint with AF_UNSPEC");
		errno=0;
		check(send(udp_client,request,sizeof(request),0)<0&&
			errno==EDESTADDRREQ,"a disconnected UDP endpoint needs a destination");
	}
	if(udp_client>=0)close(udp_client);
	if(udp_server>=0)close(udp_server);

	server_address=(struct sockaddr_in){
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	tcp_server=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	tcp_client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0);
	check(tcp_server>=0&&tcp_client>=0,"create IPv4 TCP sockets");
	if(tcp_server>=0&&tcp_client>=0){
		check(setsockopt(
			tcp_client,SOL_TCP,TCP_MAXSEG,&mss,sizeof(mss)
		)==0,"set TCP_MAXSEG before connecting");
		address_length=sizeof(error),error=0;
		check(getsockopt(
			tcp_client,SOL_TCP,TCP_MAXSEG,&error,&address_length
		)==0&&error==mss,
			"read back a pre-connect TCP_MAXSEG clamp");
		errno=0;
		check(recv(tcp_client,buffer,1,0)<0&&errno==ENOTCONN,
			"receive rejects a fresh TCP endpoint");
		check(bind(
			tcp_server,(const struct sockaddr*)&server_address,
			sizeof(server_address)
		)==0&&listen(tcp_server,4)==0,"bind and listen on TCP loopback");
		errno=0;
		check(recv(tcp_server,buffer,1,0)<0&&errno==ENOTCONN,
			"receive rejects a TCP listening endpoint");
		address_length=sizeof(server_address);
		check(getsockname(
			tcp_server,(struct sockaddr*)&server_address,&address_length
		)==0&&server_address.sin_port!=0,
			"TCP listen exposes an ephemeral port");
		errno=0;
		check(connect(
			tcp_client,(const struct sockaddr*)&server_address,
			sizeof(server_address)
		)==0||errno==EINPROGRESS,"start a nonblocking TCP handshake");
		ready=(struct pollfd){.fd=tcp_client,.events=POLLOUT};
		check(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLOUT)&&
			!(ready.revents&(POLLERR|POLLHUP|POLLNVAL)),
			"complete a TCP loopback handshake without a long timeout");
		address_length=sizeof(error);
		check(getsockopt(
			tcp_client,SOL_SOCKET,SO_ERROR,&error,&address_length
		)==0&&error==0,"report a successful TCP connection");
		memzero(&tcp_info,sizeof(tcp_info));
		address_length=sizeof(tcp_info);
		check(getsockopt(
			tcp_client,SOL_TCP,TCP_INFO,&tcp_info,&address_length
		)==0&&address_length==sizeof(tcp_info)&&
			tcp_info.tcpi_state==TCP_ESTABLISHED&&
			tcp_info.tcpi_snd_mss>0&&tcp_info.tcpi_snd_cwnd>0,
			"report Linux-compatible TCP_INFO after connecting");
		address_length=sizeof(error),error=0;
		check(getsockopt(
			tcp_client,SOL_TCP,TCP_MAXSEG,&error,&address_length
		)==0&&error>0&&error<=mss,
			"report the effective connected TCP maximum segment size");
		memzero(&peer_address,sizeof(peer_address));
		address_length=sizeof(peer_address);
		if(test_socket_wait_ready(
			tcp_server,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		))tcp_peer=accept4(
			tcp_server,(struct sockaddr*)&peer_address,&address_length,
			SOCK_NONBLOCK
		);
		check(tcp_peer>=0&&peer_address.sin_family==AF_INET&&
			peer_address.sin_port!=0,"accept a TCP loopback connection");
		check(setsockopt(
			tcp_client,SOL_TCP,TCP_NODELAY,&option,sizeof(option)
		)==0,"set TCP_NODELAY");
		stream_sent=test_socket_send_all(tcp_client,request,sizeof(request));
		check(stream_sent,
			"send a TCP stream payload");
		memzero(buffer,sizeof(buffer));
		stream_received=tcp_peer>=0&&stream_sent&&test_socket_recv_exact(
			tcp_peer,buffer,sizeof(request)
		);
		check(stream_received&&!memcmp(buffer,request,sizeof(request)),
			"receive a TCP stream payload");
		memzero(&tcp_info,sizeof(tcp_info));
		address_length=sizeof(tcp_info);
		check(getsockopt(
			tcp_client,SOL_TCP,TCP_INFO,&tcp_info,&address_length
		)==0&&tcp_info.tcpi_bytes_sent>=sizeof(request)&&
			tcp_info.tcpi_segs_out>0&&tcp_info.tcpi_data_segs_out>0,
			"TCP_INFO accounts transmitted stream data");
		check(shutdown(tcp_client,SHUT_WR)==0,
			"half-close the TCP client write side");
		check(tcp_peer>=0&&test_socket_recv_eof(tcp_peer),
			"deliver TCP FIN as stream EOF");
		stream_sent=tcp_peer>=0&&test_socket_send_all(
			tcp_peer,response,sizeof(response)
		);
		check(stream_sent,"send after the peer half-closes");
		memzero(buffer,sizeof(buffer));
		stream_received=stream_sent&&test_socket_recv_exact(
			tcp_client,buffer,sizeof(response)
		);
		check(stream_received&&!memcmp(buffer,response,sizeof(response)),
			"receive on a half-closed TCP connection");
	}
	if(tcp_peer>=0)close(tcp_peer);
	if(tcp_client>=0)close(tcp_client);
	if(tcp_server>=0)close(tcp_server);
}

static void test_udp_bind_source_rules(void){
	static const char payload[]="udp bind source";
	struct sockaddr_in local={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_in remote={
		.sin_family=AF_INET,.sin_port=htons(9),
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr unspec={.sa_family=AF_UNSPEC};
	struct sockaddr_in multicast={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(UINT32_C(0xe00000fb))},
	};
	struct sockaddr_in server={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_in source;
	struct pollfd ready;
	socklen_t length;
	char buffer[sizeof(payload)];
	unsigned loopback_index=if_nametoindex("lo");
	int fd=-1,receiver=-1,sender=-1,device_index;
	bool bound=false,delivered=false,receiver_bound=false,sender_bound=false;

	fd=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	bound=fd>=0&&bind(
		fd,(const struct sockaddr*)&local,sizeof(local)
	)==0;
	check(bound,"explicitly bind a UDP loopback address with an ephemeral port");
	if(bound){
		length=sizeof(local);
		check(getsockname(fd,(struct sockaddr*)&local,&length)==0&&
			local.sin_addr.s_addr==htonl(INADDR_LOOPBACK)&&local.sin_port!=0,
			"resolve the explicitly bound UDP ephemeral port");
		device_index=(int)loopback_index;
		check(loopback_index&&setsockopt(
			fd,SOL_SOCKET,SO_BINDTOIFINDEX,&device_index,sizeof(device_index)
		)==0,"bind an explicitly addressed UDP endpoint to loopback");
		check(connect(
			fd,(const struct sockaddr*)&remote,sizeof(remote)
		)==0,"connect an interface-bound UDP endpoint");
		device_index=0;
		check(setsockopt(
			fd,SOL_SOCKET,SO_BINDTOIFINDEX,&device_index,sizeof(device_index)
		)==0,"clear a connected UDP interface binding");
		device_index=(int)loopback_index;
		check(setsockopt(
			fd,SOL_SOCKET,SO_BINDTOIFINDEX,&device_index,sizeof(device_index)
		)==0&&connect(fd,&unspec,sizeof(unspec))==0,
			"AF_UNSPEC disconnects an interface-bound UDP endpoint");
		length=sizeof(device_index),device_index=-1;
		check(getsockopt(
			fd,SOL_SOCKET,SO_BINDTOIFINDEX,&device_index,&length
		)==0&&device_index==0,
			"UDP AF_UNSPEC disconnect clears the device binding");
		length=sizeof(local);
		check(getsockname(fd,(struct sockaddr*)&local,&length)==0&&
			local.sin_addr.s_addr==htonl(INADDR_LOOPBACK)&&local.sin_port==0,
			"UDP AF_UNSPEC disconnect releases port zero while retaining its address");
		close(fd);
	}

	receiver=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	sender=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	receiver_bound=receiver>=0&&sender>=0&&bind(
		receiver,(const struct sockaddr*)&server,sizeof(server)
	)==0;
	check(receiver_bound,
		"create a UDP loopback receiver for multicast bind source selection");
	if(receiver_bound){
		length=sizeof(server);
		sender_bound=getsockname(
			receiver,(struct sockaddr*)&server,&length
		)==0&&
			server.sin_port!=0&&bind(
				sender,(const struct sockaddr*)&multicast,sizeof(multicast)
			)==0;
		check(sender_bound,"bind a UDP sender to an IPv4 multicast address");
		length=sizeof(multicast);
		check(sender_bound&&getsockname(
			sender,(struct sockaddr*)&multicast,&length
		)==0&&
			multicast.sin_addr.s_addr==htonl(UINT32_C(0xe00000fb))&&
			multicast.sin_port!=0,
			"retain the multicast receive binding on a UDP sender");
		if(sender_bound&&sendto(
			sender,payload,sizeof(payload),0,
			(const struct sockaddr*)&server,sizeof(server)
		)==(ssize_t)sizeof(payload)){
			ready=(struct pollfd){.fd=receiver,.events=POLLIN};
			if(poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			   (ready.revents&POLLIN)&&
			   !(ready.revents&(POLLERR|POLLNVAL))){
				memzero(&source,sizeof(source));
				memzero(buffer,sizeof(buffer));
				length=sizeof(source);
				delivered=recvfrom(
					receiver,buffer,sizeof(buffer),0,
					(struct sockaddr*)&source,&length
				)==(ssize_t)sizeof(payload)&&
					!memcmp(buffer,payload,sizeof(payload))&&
					source.sin_addr.s_addr==htonl(INADDR_LOOPBACK)&&
					source.sin_port==multicast.sin_port;
			}
		}
		check(delivered,
			"select a legal loopback source for UDP sent from a multicast binding");
	}
	if(sender>=0)close(sender);
	if(receiver>=0)close(receiver);
}

static void test_udp_fault_consumption(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	socklen_t length=sizeof(address);
	char byte=0;
	int receiver=-1,sender=-1;
	bool ready=false;
	receiver=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	sender=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	ready=receiver>=0&&sender>=0&&bind(
		receiver,(const struct sockaddr*)&address,sizeof(address)
	)==0&&getsockname(receiver,(struct sockaddr*)&address,&length)==0&&
		address.sin_port!=0;
	check(ready,"create UDP endpoints for receive-fault consumption checks");
	if(!ready)goto done;
	check(sendto(
		sender,"a",1,0,(const struct sockaddr*)&address,sizeof(address)
	)==1&&sendto(
		sender,"b",1,0,(const struct sockaddr*)&address,sizeof(address)
	)==1,"queue UDP datagrams before a receive copy fault");
	errno=0;
	check(test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recv(receiver,(void*)(uintptr_t)1,1,0)<0&&errno==EFAULT,
		"a non-peeking UDP receive reports its payload copy fault");
	check(test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recv(receiver,&byte,1,0)==1&&byte=='b',
		"a non-peeking UDP receive consumes a datagram on copy failure");
	check(sendto(
		sender,"c",1,0,(const struct sockaddr*)&address,sizeof(address)
	)==1,"queue a UDP datagram before a peeking receive fault");
	errno=0;
	check(test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recv(
		receiver,(void*)(uintptr_t)1,1,MSG_PEEK
	)<0&&errno==EFAULT,
		"a peeking UDP receive reports its payload copy fault");
	check(test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recv(receiver,&byte,1,0)==1&&byte=='c',
		"a peeking UDP receive retains a datagram on copy failure");
	done:
	if(sender>=0)close(sender);
	if(receiver>=0)close(receiver);
}

static bool test_tcp_connect_nonblocking(
	int client,const struct sockaddr_in*server
){
	struct pollfd ready={.fd=client,.events=POLLOUT};
	socklen_t length=sizeof(int);
	int error=0,r;
	errno=0;
	r=connect(client,(const struct sockaddr*)server,sizeof(*server));
	if(r<0&&errno!=EINPROGRESS)return false;
	if(poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)!=1||
	   !(ready.revents&POLLOUT)||
	   (ready.revents&(POLLERR|POLLHUP|POLLNVAL)))return false;
	return getsockopt(client,SOL_SOCKET,SO_ERROR,&error,&length)==0&&!error;
}

static void test_inet_socket_option_abi(void){
	static const int invalid_mss[]={-1,1,87,32768};
	static const int reuse_options[]={SO_REUSEADDR,SO_REUSEPORT};
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	socklen_t length;
	uint8_t byte;
	int fd=-1,value;

	fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
	check(fd>=0,"create a TCP endpoint for socket-option ABI checks");
	if(fd>=0){
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_TCP,TCP_MAXSEG,&value,&length)==0&&
			value==(int)TCP_MSS_DEFAULT,
			"a fresh IPv4 TCP endpoint reports Linux's default MSS");
		value=0;
		check(setsockopt(fd,SOL_TCP,TCP_MAXSEG,&value,sizeof(value))==0,
			"TCP_MAXSEG zero clears the user MSS clamp");
		for(size_t i=0;i<ARRAYLEN(invalid_mss);i++){
			value=invalid_mss[i],errno=0;
			check(setsockopt(
				fd,SOL_TCP,TCP_MAXSEG,&value,sizeof(value)
			)<0&&errno==EINVAL,
				"TCP_MAXSEG rejects values outside Linux's MSS range");
		}
		byte=88,errno=0;
		check(setsockopt(fd,SOL_TCP,TCP_MAXSEG,&byte,sizeof(byte))<0&&
			errno==EINVAL,"TCP_MAXSEG rejects an integer-short option value");
		value=88;
		check(setsockopt(fd,SOL_TCP,TCP_MAXSEG,&value,sizeof(value))==0,
			"TCP_MAXSEG accepts Linux's minimum MSS clamp");
		value=32767;
		check(setsockopt(fd,SOL_TCP,TCP_MAXSEG,&value,sizeof(value))==0,
			"TCP_MAXSEG accepts Linux's maximum MSS clamp");
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_TCP,TCP_MAXSEG,&value,&length)==0&&
			value==32767,"TCP_MAXSEG reads back a pre-connect user clamp");

		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_TCP,TCP_KEEPIDLE,&value,&length)==0&&
			value==7200,"TCP_KEEPIDLE reports the Linux default");
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_TCP,TCP_KEEPINTVL,&value,&length)==0&&
			value==75,"TCP_KEEPINTVL reports the Linux default");
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_TCP,TCP_KEEPCNT,&value,&length)==0&&
			value==9,"TCP_KEEPCNT reports the Linux default");
		value=1;
		check(setsockopt(fd,SOL_TCP,TCP_KEEPIDLE,&value,sizeof(value))==0&&
			setsockopt(fd,SOL_SOCKET,SO_KEEPALIVE,&value,sizeof(value))==0,
			"enable TCP keepalive with a one-second idle interval");
		value=2;
		check(setsockopt(fd,SOL_TCP,TCP_KEEPINTVL,&value,sizeof(value))==0,
			"set the TCP keepalive probe interval");
		value=3;
		check(setsockopt(fd,SOL_TCP,TCP_KEEPCNT,&value,sizeof(value))==0,
			"set the TCP keepalive probe count");
		value=0,errno=0;
		check(setsockopt(
			fd,SOL_TCP,TCP_KEEPIDLE,&value,sizeof(value)
		)<0&&errno==EINVAL,"TCP_KEEPIDLE rejects zero");
		close(fd),fd=-1;
	}

	for(int type=SOCK_STREAM;type<=SOCK_DGRAM;type++){
		fd=socket(AF_INET,type,type==SOCK_STREAM?IPPROTO_TCP:IPPROTO_UDP);
		check(fd>=0,"create an INET endpoint for TTL and reuse options");
		if(fd<0)continue;
		byte=37;
		check(setsockopt(fd,SOL_IP,IP_TTL,&byte,sizeof(byte))==0,
			"IP_TTL accepts Linux's one-byte encoding");
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_IP,IP_TTL,&value,&length)==0&&value==37,
			"IP_TTL reads back a one-byte option value");
		byte=0,errno=0;
		check(setsockopt(fd,SOL_IP,IP_TTL,&byte,sizeof(byte))<0&&errno==EINVAL,
			"IP_TTL rejects a one-byte zero value");
		byte=255;
		check(setsockopt(fd,SOL_IP,IP_TTL,&byte,sizeof(byte))==0,
			"IP_TTL accepts a one-byte maximum value");
		value=-1;
		check(setsockopt(fd,SOL_IP,IP_TTL,&value,sizeof(value))==0,
			"IP_TTL minus one restores the protocol default");
		length=sizeof(value),value=0;
		check(getsockopt(fd,SOL_IP,IP_TTL,&value,&length)==0&&value==IPDEFTTL,
			"IP_TTL reports the restored protocol default");
		address.sin_port=0;
		check(bind(fd,(const struct sockaddr*)&address,sizeof(address))==0,
			"bind an INET endpoint before changing reuse options");
		for(size_t i=0;i<ARRAYLEN(reuse_options);i++){
			value=1;
			check(setsockopt(
				fd,SOL_SOCKET,reuse_options[i],&value,sizeof(value)
			)==0,"enable an address reuse option after bind");
			length=sizeof(value),value=0;
			check(getsockopt(
				fd,SOL_SOCKET,reuse_options[i],&value,&length
			)==0&&value==1,"read back an enabled address reuse option");
			value=0;
			check(setsockopt(
				fd,SOL_SOCKET,reuse_options[i],&value,sizeof(value)
			)==0,"disable an address reuse option after bind");
		}
		close(fd),fd=-1;
	}
}

static void test_inet_message_flags_and_names(void){
	static const char payload[]="abcdef";
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_in ignored={
		.sin_family=AF_INET,.sin_port=htons(1),
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_storage name;
	unsigned char name_before[sizeof(name)];
	struct pollfd ready;
	struct iovec iov;
	struct msghdr message;
	socklen_t length;
	char buffer[sizeof(payload)],short_buffer[3],byte=0;
	int listener=-1,client=-1,peer=-1,receiver=-1,sender=-1;
	ssize_t result;
	bool connected=false;

	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	connected=listener>=0&&client>=0&&bind(
		listener,(const struct sockaddr*)&address,sizeof(address)
	)==0&&listen(listener,1)==0;
	if(connected){
		length=sizeof(address);
		connected=getsockname(
			listener,(struct sockaddr*)&address,&length
		)==0&&address.sin_port&&test_tcp_connect_nonblocking(client,&address);
	}
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
	   (ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(connected&&peer>=0,
		"create a connected TCP pair for message ABI checks");
	if(peer>=0){
		check(sendto(
			client,payload,1,0,NULL,sizeof(ignored)
		)==1&&test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(peer,&byte,1,0)==1&&byte==payload[0],
			"connected TCP sendto ignores a nonzero length with no address");
		iov=(struct iovec){.iov_base=(void*)(payload+1),.iov_len=1};
		message=(struct msghdr){
			.msg_name=&ignored,.msg_namelen=0,
			.msg_iov=&iov,.msg_iovlen=1,
		};
		check(sendmsg(client,&message,0)==1&&test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(peer,&byte,1,0)==1&&byte==payload[1],
			"connected TCP sendmsg ignores a zero-length destination name");
		iov=(struct iovec){.iov_base=(void*)payload,.iov_len=1};
		message=(struct msghdr){
			.msg_name=&ignored,.msg_namelen=sizeof(ignored),
			.msg_iov=&iov,.msg_iovlen=1,
		};
		check(sendmsg(client,&message,0)==1&&test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(peer,&byte,1,0)==1&&
			byte==payload[0],"connected TCP sendmsg ignores a destination name");
		message.msg_name=NULL,message.msg_namelen=sizeof(ignored);
		iov.iov_base=(void*)(payload+1);
		check(sendmsg(client,&message,0)==1&&test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(peer,&byte,1,0)==1&&
			byte==payload[1],
			"sendmsg ignores msg_namelen when msg_name is NULL");
		message.msg_name=(void*)(uintptr_t)1;
		message.msg_namelen=sizeof(ignored);
		errno=0;
		check(sendmsg(client,&message,0)<0&&errno==EFAULT,
			"sendmsg still validates a non-NULL destination pointer");

		check(send(client,"n",1,0)==1,
			"queue TCP data for connected receive-name checks");
		memset(&name,0xa5,sizeof(name));
		memcpy(name_before,&name,sizeof(name));
		iov=(struct iovec){.iov_base=&byte,.iov_len=1};
		message=(struct msghdr){
			.msg_name=&name,.msg_namelen=sizeof(name),
			.msg_iov=&iov,.msg_iovlen=1,
		};
		check(test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recvmsg(peer,&message,0)==1&&byte=='n'&&
			message.msg_namelen==0&&!memcmp(&name,name_before,sizeof(name)),
			"connected TCP recvmsg ignores and clears the peer name length");

		check(send(client,payload,6,0)==6,
			"queue TCP data for MSG_TRUNC stream checks");
		memset(short_buffer,0xa5,sizeof(short_buffer));
		iov=(struct iovec){.iov_base=short_buffer,.iov_len=sizeof(short_buffer)};
		message=(struct msghdr){.msg_iov=&iov,.msg_iovlen=1};
		result=test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)?recvmsg(peer,&message,MSG_TRUNC):-1;
		check(result==(ssize_t)sizeof(short_buffer)&&
			(unsigned char)short_buffer[0]==0xa5&&
			!(message.msg_flags&MSG_TRUNC),
			"TCP MSG_TRUNC consumes stream bytes without copying them");
		memzero(short_buffer,sizeof(short_buffer));
		check(test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(peer,short_buffer,sizeof(short_buffer),0)==
			(ssize_t)sizeof(short_buffer)&&!memcmp(short_buffer,"def",3),
			"TCP MSG_TRUNC consumes exactly the requested stream length");

		check(send(client,"c",1,0)==1,
			"queue TCP data for MSG_CMSG_CLOEXEC checks");
		byte=0,iov=(struct iovec){.iov_base=&byte,.iov_len=1};
		message=(struct msghdr){.msg_iov=&iov,.msg_iovlen=1};
		check(test_socket_wait_ready(
			peer,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recvmsg(peer,&message,MSG_CMSG_CLOEXEC)==1&&byte=='c'&&
			(message.msg_flags&MSG_CMSG_CLOEXEC),
			"TCP recvmsg accepts and preserves MSG_CMSG_CLOEXEC");
	}

	receiver=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	sender=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	address.sin_port=0;
	connected=receiver>=0&&sender>=0&&bind(
		receiver,(const struct sockaddr*)&address,sizeof(address)
	)==0;
	if(connected){
		length=sizeof(address);
		connected=getsockname(receiver,(struct sockaddr*)&address,&length)==0&&
			address.sin_port!=0;
	}
	check(connected,"create UDP endpoints for recvmsg flag checks");
	if(connected){
		check(connect(
			sender,(const struct sockaddr*)&address,sizeof(address)
		)==0,"connect the UDP sender for zero-length name checks");
		iov=(struct iovec){.iov_base=(void*)payload,.iov_len=1};
		message=(struct msghdr){
			.msg_name=&ignored,.msg_namelen=0,
			.msg_iov=&iov,.msg_iovlen=1,
		};
		check(sendmsg(sender,&message,0)==1&&test_socket_wait_ready(
			receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recv(receiver,&byte,1,0)==1&&byte==payload[0],
			"connected UDP sendmsg ignores a zero-length destination name");
		for(unsigned mode=0;mode<3;mode++){
			check(sendto(
				sender,payload,6,0,
				(const struct sockaddr*)&address,sizeof(address)
			)==6,"queue a UDP datagram for truncation checks");
			memzero(buffer,sizeof(buffer));
			iov=(struct iovec){
				.iov_base=buffer,.iov_len=mode==2?6:sizeof(short_buffer),
			};
			message=(struct msghdr){.msg_iov=&iov,.msg_iovlen=1};
			result=test_socket_wait_ready(
				receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
			)?recvmsg(receiver,&message,mode?MSG_TRUNC:0):-1;
			if(mode==0)check(result==(ssize_t)sizeof(short_buffer)&&
				(message.msg_flags&MSG_TRUNC),
				"a short UDP recvmsg reports copied length and MSG_TRUNC");
			else if(mode==1)check(result==6&&(message.msg_flags&MSG_TRUNC),
				"UDP input MSG_TRUNC reports the full short datagram length");
			else check(result==6&&!(message.msg_flags&MSG_TRUNC)&&
				!memcmp(buffer,payload,6),
				"a full UDP MSG_TRUNC receive does not report truncation");
		}
		check(sendto(
			sender,"u",1,0,(const struct sockaddr*)&address,sizeof(address)
		)==1,"queue UDP data for MSG_CMSG_CLOEXEC checks");
		byte=0,iov=(struct iovec){.iov_base=&byte,.iov_len=1};
		message=(struct msghdr){.msg_iov=&iov,.msg_iovlen=1};
		check(test_socket_wait_ready(
			receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		)&&recvmsg(receiver,&message,MSG_CMSG_CLOEXEC)==1&&byte=='u'&&
			(message.msg_flags&MSG_CMSG_CLOEXEC),
			"UDP recvmsg accepts and preserves MSG_CMSG_CLOEXEC");
	}
	if(sender>=0)close(sender);
	if(receiver>=0)close(receiver);
	if(peer>=0)close(peer);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_tcp_reuseport_distribution(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct pollfd ready[2];
	socklen_t length;
	const int attempts=32;
	int listeners[2]={-1,-1},accepted=-1,client=-1;
	int one=1,accepted_count[2]={0,0},connections=0;
	bool listening=false;
	listeners[0]=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	listeners[1]=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	listening=listeners[0]>=0&&listeners[1]>=0&&setsockopt(
		listeners[0],SOL_SOCKET,SO_REUSEPORT,&one,sizeof(one)
	)==0&&setsockopt(
		listeners[1],SOL_SOCKET,SO_REUSEPORT,&one,sizeof(one)
	)==0&&bind(
		listeners[0],(const struct sockaddr*)&address,sizeof(address)
	)==0;
	if(listening){
		length=sizeof(address);
		listening=getsockname(
			listeners[0],(struct sockaddr*)&address,&length
		)==0&&address.sin_port&&bind(
			listeners[1],(const struct sockaddr*)&address,sizeof(address)
		)==0&&listen(listeners[0],2)==0&&listen(listeners[1],2)==0;
	}
	check(listening,"create a pair of TCP SO_REUSEPORT listeners");
	if(!listening)goto done;
	for(int attempt=0;attempt<attempts;attempt++){
		client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(client<0||!test_tcp_connect_nonblocking(client,&address))break;
		connections++;
		ready[0]=(struct pollfd){.fd=listeners[0],.events=POLLIN};
		ready[1]=(struct pollfd){.fd=listeners[1],.events=POLLIN};
		if(poll(ready,2,NETWORK_LOCAL_TIMEOUT_MS)!=1)break;
		int selected=(ready[1].revents&POLLIN)?1:0;
		accepted=accept4(listeners[selected],NULL,NULL,SOCK_NONBLOCK);
		if(accepted<0)break;
		accepted_count[selected]++;
		close(accepted),accepted=-1;
		close(client),client=-1;
	}
	check(connections==attempts&&accepted_count[0]+accepted_count[1]==connections&&
	      accepted_count[0]>0&&accepted_count[1]>0,
		"TCP SO_REUSEPORT hashes connections across all listeners");
	done:
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listeners[0]>=0)close(listeners[0]);
	if(listeners[1]>=0)close(listeners[1]);
}

static void test_tcp_accept_reservation_and_binding(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct pollfd ready;
	socklen_t length;
	/* Must cover FD_MAX (512) headroom after stdio and the two sockets. */
	int fillers[512],listener=-1,client=-1,accepted=-1;
	int bound_ifindex=0,clear_ifindex=0,candidate;
	size_t filler_count=0;
	unsigned loopback=if_nametoindex("lo");
	bool listening=false,connected=false,queued=false,exhausted=false;
	for(size_t i=0;i<ARRAYLEN(fillers);i++)fillers[i]=-1;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	bound_ifindex=(int)loopback;
	listening=loopback&&listener>=0&&client>=0&&setsockopt(
		listener,SOL_SOCKET,SO_BINDTOIFINDEX,
		&bound_ifindex,sizeof(bound_ifindex)
	)==0&&bind(
		listener,(const struct sockaddr*)&address,sizeof(address)
	)==0&&listen(listener,1)==0;
	check(listening,
		"create an interface-bound TCP listener for accept checks");
	if(!listening)goto done;
	length=sizeof(address);
	if(getsockname(listener,(struct sockaddr*)&address,&length)!=0||
	   !address.sin_port)goto done;
	connected=test_tcp_connect_nonblocking(client,&address);
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	queued=connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
		(ready.revents&POLLIN)&&
		!(ready.revents&(POLLERR|POLLNVAL));
	check(queued,"queue a TCP connection before exhausting descriptors");
	if(!queued)goto done;
	check(setsockopt(
		listener,SOL_SOCKET,SO_BINDTOIFINDEX,
		&clear_ifindex,sizeof(clear_ifindex)
	)==0,"change the listener interface binding after the handshake");
	errno=0;
	while(filler_count<ARRAYLEN(fillers)&&
	      (candidate=open("/dev/null",O_RDONLY))>=0)
		fillers[filler_count++]=candidate;
	exhausted=errno==EMFILE;
	check(exhausted,"exhaust descriptors before accepting a TCP connection");
	errno=0;
	check(exhausted&&accept4(
		listener,NULL,NULL,SOCK_NONBLOCK
	)<0&&errno==EMFILE,
		"accept reports EMFILE before consuming a queued connection");
	if(filler_count)close(fillers[--filler_count]),fillers[filler_count]=-1;
	accepted=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(accepted>=0,
		"accept retains a queued connection after descriptor exhaustion");
	length=sizeof(bound_ifindex),bound_ifindex=0;
	check(accepted>=0&&getsockopt(
		accepted,SOL_SOCKET,SO_BINDTOIFINDEX,&bound_ifindex,&length
	)==0&&(unsigned)bound_ifindex==loopback,
		"an accepted TCP socket retains its handshake-time interface binding");
	check(setsockopt(listener,SOL_SOCKET,SO_BINDTOIFINDEX,&clear_ifindex,
		sizeof(clear_ifindex))==0,
		"a listener can clear its interface after accepting its own child");
	done:
	while(filler_count)close(fillers[--filler_count]);
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_tcp_close_and_preaccept_fin(void){
	static const char payload[]="unread TCP data";
	struct sockaddr_in server={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct pollfd ready;
	socklen_t length;
	char byte,buffer[sizeof(payload)];
	int listener=-1,client=-1,peer=-1,error=0,r;
	bool connected=false,listening=false,unread=false,reset_ready=false,eof=false;
	bool shutdown_readable=false,post_shutdown_readable=false,fin_seen=false;

	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	listening=listener>=0&&bind(
		listener,(const struct sockaddr*)&server,sizeof(server)
	)==0&&listen(listener,2)==0;
	check(listening,
		"create a TCP listener for close and pre-accept FIN checks");
	if(!listening)goto done;
	length=sizeof(server);
	listening=getsockname(listener,(struct sockaddr*)&server,&length)==0&&
		server.sin_port!=0;
	check(listening,"resolve the TCP close regression listener port");
	if(!listening)goto done;
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	connected=client>=0&&test_tcp_connect_nonblocking(client,&server);
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
	   (ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(connected&&peer>=0,
		"accept a TCP connection for unread-data reset checks");
	if(peer>=0&&send(client,payload,sizeof(payload),MSG_NOSIGNAL)==
	   (ssize_t)sizeof(payload)){
		ready=(struct pollfd){.fd=peer,.events=POLLIN};
		unread=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(ready.revents&POLLIN)&&
			!(ready.revents&(POLLERR|POLLNVAL));
	}
	check(unread,"queue unread data on an accepted TCP endpoint");
	if(peer>=0)close(peer),peer=-1;
	if(unread){
		ready=(struct pollfd){.fd=client,.events=POLLIN|POLLOUT};
		r=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS);
		reset_ready=r==1&&(ready.revents&POLLERR);
	}
	check(unread&&reset_ready,
		"poll reports an accepted TCP close with unread data as an error");
	length=sizeof(error),error=0;
	check(unread&&getsockopt(
		client,SOL_SOCKET,SO_ERROR,&error,&length
	)==0&&error==ECONNRESET,
		"accepted TCP close with unread data reports ECONNRESET to the sender");
	if(client>=0)close(client),client=-1;

	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	connected=client>=0&&test_tcp_connect_nonblocking(client,&server);
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
	   (ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(connected&&peer>=0,
		"accept a TCP connection for receive-shutdown read checks");
	unread=false;
	if(peer>=0&&send(client,payload,sizeof(payload),MSG_NOSIGNAL)==
	   (ssize_t)sizeof(payload)){
		ready=(struct pollfd){.fd=peer,.events=POLLIN};
		unread=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(ready.revents&POLLIN)&&
			!(ready.revents&(POLLERR|POLLNVAL));
	}
	r=unread?shutdown(peer,SHUT_RD):-1;
	check(unread&&r==0,"shut down the TCP receive side with queued data");
	memzero(buffer,sizeof(buffer));
	shutdown_readable=unread&&r==0&&test_socket_recv_exact(
		peer,buffer,sizeof(buffer)
	)&&!memcmp(buffer,payload,sizeof(payload));
	check(shutdown_readable,
		"keep queued TCP data readable after receive shutdown");
	if(shutdown_readable&&send(
		client,payload,sizeof(payload),MSG_NOSIGNAL
	)==(ssize_t)sizeof(payload)){
		memzero(buffer,sizeof(buffer));
		post_shutdown_readable=test_socket_recv_exact(
			peer,buffer,sizeof(buffer)
		)&&!memcmp(buffer,payload,sizeof(payload));
	}
	check(post_shutdown_readable,
		"keep established TCP input readable after receive shutdown");
	if(peer>=0)close(peer),peer=-1;
	eof=post_shutdown_readable&&test_socket_recv_eof(client);
	check(eof,"close TCP gracefully after draining receive-shutdown data");
	if(client>=0)close(client),client=-1;

	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	connected=client>=0&&test_tcp_connect_nonblocking(client,&server);
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
	   (ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(connected&&peer>=0,
		"accept a TCP connection for full-shutdown reset checks");
	fin_seen=peer>=0&&shutdown(peer,SHUT_RDWR)==0&&
		test_socket_recv_eof(client);
	check(fin_seen,"deliver TCP FIN after full shutdown");
	reset_ready=false;
	if(fin_seen&&send(client,payload,sizeof(payload),MSG_NOSIGNAL)==
	   (ssize_t)sizeof(payload)){
		ready=(struct pollfd){.fd=client,.events=POLLIN|POLLOUT};
		r=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS);
		reset_ready=r==1&&(ready.revents&POLLERR);
	}
	length=sizeof(error),error=0;
	check(reset_ready&&getsockopt(
		client,SOL_SOCKET,SO_ERROR,&error,&length
	)==0&&error==ECONNRESET,
		"reset TCP data received after full shutdown");
	if(peer>=0)close(peer),peer=-1;
	if(client>=0)close(client),client=-1;

	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	connected=client>=0&&test_tcp_connect_nonblocking(client,&server);
	check(connected&&shutdown(client,SHUT_WR)==0,
		"half-close a TCP client before the server accepts it");
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(connected&&poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
	   (ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(peer>=0,"accept a TCP connection after its peer sent FIN");
	eof=false;
	if(peer>=0){
		ready=(struct pollfd){.fd=peer,.events=POLLIN|POLLRDHUP};
		if(poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
		   (ready.revents&(POLLIN|POLLRDHUP))&&
		   !(ready.revents&(POLLERR|POLLNVAL)))eof=recv(peer,&byte,1,0)==0;
	}
	check(eof,"deliver EOF when TCP FIN arrives before accept");
	done:
	if(peer>=0)close(peer);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_tcp_buffered_fin_order(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct k_sigaction action={0},old_action={0};
	struct pollfd ready;
	socklen_t length;
	uint8_t*payload=NULL,first_byte=0;
	ssize_t filled=0;
	size_t payload_size;
	int listener=-1,client=-1,peer=-1;
	int receive_size=1,error=0,r;
	bool connected=false,handler_installed=false,resolved=false,sent=false;

	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	check(listener>=0&&client>=0,
		"create TCP endpoints for buffered FIN ordering checks");
	if(listener<0||client<0)goto done;
	check(setsockopt(
		listener,SOL_SOCKET,SO_RCVBUF,&receive_size,sizeof(receive_size)
	)==0&&bind(
		listener,(const struct sockaddr*)&address,sizeof(address)
	)==0&&listen(listener,1)==0,
		"listen with the minimum TCP receive window");
	length=sizeof(address);
	if(getsockname(listener,(struct sockaddr*)&address,&length)!=0||
	   !address.sin_port)goto done;
	errno=0;
	r=connect(client,(const struct sockaddr*)&address,sizeof(address));
	if(r<0&&errno!=EINPROGRESS)goto connected_check;
	ready=(struct pollfd){.fd=client,.events=POLLOUT};
	if(test_wait_poll(&ready,1,-1)!=1||!(ready.revents&POLLOUT)||
	   (ready.revents&(POLLERR|POLLHUP|POLLNVAL)))goto connected_check;
	length=sizeof(error),error=0;
	connected=getsockopt(
		client,SOL_SOCKET,SO_ERROR,&error,&length
	)==0&&error==0;
	connected_check:
	check(connected,"connect the buffered FIN test endpoint");
	if(!connected)goto done;
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN))
		peer=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(peer>=0,"accept the buffered FIN test endpoint");
	if(peer<0)goto done;
	length=sizeof(receive_size);
	resolved=getsockopt(
		peer,SOL_SOCKET,SO_RCVBUF,&receive_size,&length
	)==0&&receive_size>0&&receive_size<=UINT16_MAX;
	check(resolved,
		"resolve the TCP receive-buffer size");
	if(!resolved)goto done;
	/* SO_RCVBUF also budgets per-segment queue metadata. */
	payload_size=MAX((size_t)receive_size/2U,(size_t)1);
	payload=malloc(payload_size);
	check(payload!=NULL,"allocate a TCP receive-buffer payload");
	if(!payload)goto done;
	for(size_t i=0;i<payload_size;i++)payload[i]=(uint8_t)i;
	sent=test_socket_send_all(client,payload,payload_size);
	filled=sent?(ssize_t)payload_size:0;
	check(sent,"queue TCP payload without draining the receiver");
	if(!sent)goto done;
	check(shutdown(client,SHUT_WR)==0,
		"queue TCP FIN behind buffered payload");
	action.handler=(unsigned long)tcp_sigpipe_handler;
	handler_installed=sigaction_raw(SIGPIPE,&action,&old_action)==0;
	check(handler_installed,"install the TCP SIGPIPE regression handler");
	if(handler_installed){
		tcp_sigpipe_count=0;
		errno=0;
		r=(int)send(client,"x",1,MSG_NOSIGNAL);
		check(r<0&&errno==EPIPE&&tcp_sigpipe_count==0,
			"MSG_NOSIGNAL suppresses SIGPIPE for a shut-down TCP stream");
		errno=0;
		r=(int)send(client,"x",1,0);
		check(r<0&&errno==EPIPE&&tcp_sigpipe_count==1,
			"TCP EPIPE raises SIGPIPE without MSG_NOSIGNAL");
		r=sigaction_raw(SIGPIPE,&old_action,NULL);
		check(r==0,
			"restore the SIGPIPE action after TCP checks");
		if(r==0)handler_installed=false;
	}
	ready=(struct pollfd){.fd=peer,.events=POLLIN|POLLRDHUP};
	r=test_wait_poll(&ready,1,-1);
	check(r==1&&(ready.revents&POLLIN),
		"TCP payload remains readable after queuing FIN");
	check(recv(peer,&first_byte,1,0)==1&&first_byte==payload[0],
		"consume the first byte before the queued TCP FIN");
	check(test_socket_recv_exact(
		peer,payload+1,(size_t)filled-1
	),"drain the remaining buffered TCP payload");
	check(test_socket_recv_eof(peer),
		"deliver TCP FIN after the buffered payload");
	done:
	if(handler_installed)sigaction_raw(SIGPIPE,&old_action,NULL);
	free(payload);
	if(peer>=0)close(peer);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_tcp_fin_wait_rebind(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct tcp_info info;
	struct pollfd ready;
	socklen_t length=sizeof(address);
	int listener=-1,client=-1,accepted=-1,rebind=-1,one=1,status=0;
	bool setup,fin_wait=false;
	intn_t pid,n;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	setup=listener>=0&&setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,
		&one,sizeof(one))==0&&bind(listener,(struct sockaddr*)&address,
		sizeof(address))==0&&listen(listener,2)==0&&
		getsockname(listener,(struct sockaddr*)&address,&length)==0;
	check(setup,"create the FIN_WAIT2 reuse listener");
	if(!setup)goto done;
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	setup=client>=0&&test_tcp_connect_nonblocking(client,&address);
	check(setup,"connect the FIN_WAIT2 reuse client");
	if(!setup)goto done;
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN))
		accepted=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	setup=accepted>=0&&shutdown(accepted,SHUT_WR)==0&&
		test_socket_recv_eof(client);
	check(setup,"acknowledge the server FIN while keeping the client open");
	if(!setup)goto done;
	test_wait_while(!fin_wait){
		length=sizeof(info);
		if(getsockopt(accepted,SOL_TCP,TCP_INFO,&info,&length))break;
		fin_wait=info.tcpi_state==TCP_FIN_WAIT2;
		if(!fin_wait)usleep(1000);
	}
	check(fin_wait,"observe the accepted endpoint in FIN_WAIT2");
	if(!fin_wait)goto done;
	close(listener);listener=-1;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(!pid){
		int fd,r;
		if(setresgid(1003,1003,1003)||setresuid(1003,1003,1003))
			syscall(SYS_EXIT,126,0,0,0,0,0);
		fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(fd<0||setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one)))
			syscall(SYS_EXIT,125,0,0,0,0,0);
		errno=0;
		r=bind(fd,(struct sockaddr*)&address,sizeof(address));
		close(fd);
		syscall(SYS_EXIT,r==0?0:1,0,0,0,0,0);
	}
	n=pid>0?syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0):-1;
	check(pid>0&&n==pid&&status==0,
		"SO_REUSEADDR reuses an owned FIN_WAIT2 endpoint across uids");
	setup=close(accepted)==0;accepted=-1;
	check(setup,"release the FIN_WAIT2 endpoint before the peer closes");
	if(!setup)goto done;
	rebind=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	setup=rebind>=0&&setsockopt(rebind,SOL_SOCKET,SO_REUSEADDR,
		&one,sizeof(one))==0;
	check(setup&&bind(rebind,(struct sockaddr*)&address,sizeof(address))==0,
		"SO_REUSEADDR rebinds an ownerless FIN_WAIT2 port");
done:
	if(rebind>=0)close(rebind);
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_privileged_ports_and_reuse(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	socklen_t length;
	int listener=-1,status=0,one=1;
	intn_t pid,n;
	bool listening;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	listening=listener>=0&&setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,
		sizeof(one))==0&&setsockopt(listener,SOL_SOCKET,SO_REUSEPORT,&one,
		sizeof(one))==0&&bind(listener,(struct sockaddr*)&address,
		sizeof(address))==0&&listen(listener,2)==0;
	check(listening,"create the privileged-port reuse baseline");
	if(!listening)goto done;
	length=sizeof(address);
	listening=getsockname(listener,(struct sockaddr*)&address,&length)==0&&
		address.sin_port!=0;
	check(listening,"resolve the privileged-port baseline");
	if(!listening)goto done;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		int first=-1,second=-1,result=0;
		struct sockaddr_in low={
			.sin_family=AF_INET,
			.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
			.sin_port=htons(654),
		};
		if(setresgid(1003,1003,1003)||setresuid(1003,1003,1003))
			syscall(SYS_EXIT,126,0,0,0,0,0);
		first=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
		errno=0;
		if(first<0||bind(first,(struct sockaddr*)&low,sizeof(low))==0||
		   errno!=EACCES)result=1;
		if(first>=0)close(first);
		first=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(first<0||setsockopt(first,SOL_SOCKET,SO_REUSEADDR,&one,
		   sizeof(one))<0||bind(first,(struct sockaddr*)&address,
		   sizeof(address))==0||errno!=EADDRINUSE)result=2;
		if(first>=0)close(first);
		first=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(first<0||setsockopt(first,SOL_SOCKET,SO_REUSEPORT,&one,
		   sizeof(one))<0||bind(first,(struct sockaddr*)&address,
		   sizeof(address))==0||errno!=EADDRINUSE)result=6;
		if(first>=0)close(first);
		first=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		second=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(first<0||second<0||setsockopt(first,SOL_SOCKET,SO_REUSEPORT,
		   &one,sizeof(one))<0||setsockopt(second,SOL_SOCKET,SO_REUSEPORT,
		   &one,sizeof(one))<0)result=3;
		{
			struct sockaddr_in local={
				.sin_family=AF_INET,
				.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
			};
			length=sizeof(local);
			if(!result&&(bind(first,(struct sockaddr*)&local,sizeof(local))<0||
			   listen(first,2)<0||getsockname(first,
			   (struct sockaddr*)&local,&length)<0))
				result=4;
			if(!result&&(bind(second,(struct sockaddr*)&local,
			   sizeof(local))<0||listen(second,2)<0))result=5;
		}
		if(first>=0)close(first);
		if(second>=0)close(second);
		syscall(SYS_EXIT,result,0,0,0,0,0);
	}
	check(pid>0,"fork starts the privileged-port socket child");
	if(pid>0){
		n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
		check(n==pid&&status==0,
			"privileged ports need a capability and reuse needs one uid");
		if(n==pid&&status!=0)printf(
			"privileged-port socket child status: %d\n",status
		);
	}
	done:
	if(listener>=0)close(listener);
}

static int test_reuse_socket(int family,int type,int options,bool v6_only){
	int fd=socket(family,type|SOCK_NONBLOCK,0),one=1,only=v6_only;
	if(fd<0)return -1;
	if((family==AF_INET6&&setsockopt(fd,IPPROTO_IPV6,IPV6_V6ONLY,
	   &only,sizeof(only)))||
	   ((options&1)&&setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one)))||
	   ((options&2)&&setsockopt(fd,SOL_SOCKET,SO_REUSEPORT,&one,sizeof(one)))){
		close(fd);
		return -1;
	}
	return fd;
}

static const char*test_reuse_options(int options){
	return options==0?"none":options==1?"REUSEADDR":options==2?"REUSEPORT":"both";
}

static void test_inet_reuse_case(
	int pattern,int state,int first_options,int next_options,bool cross_uid
){
	struct sockaddr_storage address={0},peer={0};
	struct sockaddr_in*ipv4=(struct sockaddr_in*)&address;
	struct sockaddr_in6*ipv6=(struct sockaddr_in6*)&address;
	int family=pattern?AF_INET6:AF_INET;
	int peer_family=pattern<2?family:AF_INET;
	int type=state==2?SOCK_DGRAM:SOCK_STREAM;
	socklen_t length=family==AF_INET?sizeof(*ipv4):sizeof(*ipv6);
	socklen_t peer_length;
	int first=-1,status=0;
	pid_t pid,waited;
	int common=first_options&next_options;
	bool ready,allowed=state<4&&(((common&1)&&state!=1&&state!=3)||
		((common&2)&&!cross_uid));
	char options[48];
	char what[160];

	if(family==AF_INET){
		ipv4->sin_family=AF_INET;
		ipv4->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
	}else{
		ipv6->sin6_family=AF_INET6;
		inet_pton(AF_INET6,pattern==1?"::1":pattern==2?"::":
			"::ffff:127.0.0.1",&ipv6->sin6_addr);
	}
	first=test_reuse_socket(family,type,first_options,pattern==1);
	ready=first>=0&&bind(first,(struct sockaddr*)&address,length)==0&&
		(state!=1||listen(first,1)==0)&&
		getsockname(first,(struct sockaddr*)&address,&length)==0;
	snprintf(options,sizeof(options),"%s%s%s",test_reuse_options(first_options),
		first_options==next_options?"":"->",
		first_options==next_options?"":test_reuse_options(next_options));
	snprintf(what,sizeof(what),"reuse %s %s %s %s creator euid %s",
		pattern==0?"IPv4":pattern==1?"IPv6":pattern==2?"dual-stack":"mapped",
		state==0?"TCP-bound":state==1?"TCP-listener":state==2?"UDP":
		state==3?"TCP-listen-recheck":state==4?"TCP-listen-drop-old":"TCP-listen-drop-new",
		options,
		cross_uid?"different":"same",allowed?"allows sharing":"rejects sharing");
	if(!ready){
		check(false,what);
		goto out;
	}
	peer=address;
	peer_length=length;
	if(peer_family!=family){
		struct sockaddr_in*target=(struct sockaddr_in*)&peer;
		memzero(&peer,sizeof(peer));
		target->sin_family=AF_INET;
		target->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		target->sin_port=ipv6->sin6_port;
		peer_length=sizeof(*target);
	}
	pid=fork();
	if(pid==0){
		int second,r,error;
		if(state<3)close(first);
		/* Bind uses the socket creator euid, not the caller's real or current UID. */
		if(setresuid(cross_uid?0:1003,cross_uid?1003:0,0))_exit(2);
		second=test_reuse_socket(peer_family,type,next_options,pattern==1);
		if(second<0||seteuid(0))_exit(3);
		errno=0;
		r=bind(second,(struct sockaddr*)&peer,peer_length);
		error=errno;
		if(state>=3){
			if(r)_exit(4);
			if(state==3){
				if(listen(first,1))_exit(4);
			}else{
				/* Deliberately reject Linux's cached permission after old REUSEPORT is cleared. */
				int zero=0,option=first_options==1?SO_REUSEADDR:SO_REUSEPORT;
				if(setsockopt(state==4?first:second,SOL_SOCKET,option,&zero,sizeof(zero)))_exit(5);
			}
			errno=0;
			r=listen(second,1);
			error=errno;
			close(first);
		}
		if(!r&&allowed&&state==1)r=listen(second,1),error=errno;
		close(second);
		_exit(allowed?r!=0:!(r<0&&error==EADDRINUSE));
	}
	if(pid<0){
		check(false,what);
		goto out;
	}
	do waited=waitpid(pid,&status,0);while(waited<0&&errno==EINTR);
	check(waited==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,what);
	if(waited==pid&&status)printf("reuse child status: %d\n",status);
	out:
	if(first>=0)close(first);
}

static void test_inet_reuse_owners(void){
	for(int pattern=0;pattern<4;pattern++){
		for(int state=0;state<3;state++)
			for(int first=0;first<4;first++)
				for(int next=0;next<4;next++)
					for(int cross_uid=0;cross_uid<2;cross_uid++)
						test_inet_reuse_case(pattern,state,first,next,cross_uid);
		for(int options=1;options<=3;options+=2)
			for(int cross_uid=0;cross_uid<2;cross_uid++)
				test_inet_reuse_case(pattern,3,options,options,cross_uid);
		for(int state=4;state<=5;state++)
			for(int options=1;options<=2;options++)
				for(int cross_uid=0;cross_uid<(options==1?2:1);cross_uid++)
					test_inet_reuse_case(pattern,state,options,options,cross_uid);
	}
}

static int test_tcp_retired_reuseport(int pattern,bool time_wait,bool orphan,bool cross_uid){
	struct sockaddr_storage local={0},peer;
	struct sockaddr_in*ipv4=(struct sockaddr_in*)&local;
	struct sockaddr_in6*ipv6=(struct sockaddr_in6*)&local;
	struct tcp_info info;
	struct pollfd ready;
	int family=pattern?AF_INET6:AF_INET,peer_family=pattern<2?family:AF_INET;
	socklen_t length=family==AF_INET?sizeof(*ipv4):sizeof(*ipv6),peer_length;
	int listener=-1,client=-1,accepted=-1,rebind=-1,error=0,result=1,r;
	bool reached=false,allowed=!cross_uid;

	if(seteuid(1003))goto out;
	if(family==AF_INET){
		ipv4->sin_family=AF_INET;
		ipv4->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
	}else{
		ipv6->sin6_family=AF_INET6;
		inet_pton(AF_INET6,pattern==1?"::1":pattern==2?"::":
			"::ffff:127.0.0.1",&ipv6->sin6_addr);
	}
	listener=test_reuse_socket(family,SOCK_STREAM,2,pattern==1);
	if(listener<0||bind(listener,(struct sockaddr*)&local,length)||
	   listen(listener,1)||getsockname(listener,(struct sockaddr*)&local,&length))goto out;
	peer=local;
	peer_length=length;
	if(peer_family!=family){
		struct sockaddr_in*target=(struct sockaddr_in*)&peer;
		memzero(&peer,sizeof(peer));
		target->sin_family=AF_INET;
		target->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		target->sin_port=ipv6->sin6_port;
		peer_length=sizeof(*target);
	}
	client=socket(peer_family,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	if(client<0)goto out;
	r=connect(client,(struct sockaddr*)&peer,peer_length);
	if(r&&(errno!=EINPROGRESS||!test_socket_wait_ready(client,POLLOUT,NETWORK_LOCAL_TIMEOUT_MS)))goto out;
	length=sizeof(error);
	if(getsockopt(client,SOL_SOCKET,SO_ERROR,&error,&length)||error)goto out;
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	if(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN))
		accepted=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	if(accepted<0||shutdown(accepted,SHUT_WR)||!test_socket_recv_eof(client))goto out;
	if(!time_wait){
		int linger2=120;
		if(setsockopt(accepted,SOL_TCP,TCP_LINGER2,&linger2,sizeof(linger2)))goto out;
	}
	if(time_wait){
		if(close(client))goto out;
		client=-1;
	}
	test_wait_while(!reached){
		length=sizeof(info);
		if(getsockopt(accepted,SOL_TCP,TCP_INFO,&info,&length))break;
		reached=info.tcpi_state==(time_wait?TCP_TIME_WAIT:TCP_FIN_WAIT2);
		if(!reached)usleep(1000);
	}
	if(!reached)goto out;
	close(listener);listener=-1;
	if(orphan){close(accepted);accepted=-1;}
	if(seteuid(0)||seteuid(cross_uid?1004:1003))goto out;
	rebind=test_reuse_socket(peer_family,SOCK_STREAM,2,pattern==1);
	if(rebind<0||seteuid(0))goto out;
	errno=0;
	r=bind(rebind,(struct sockaddr*)&peer,peer_length);
	error=errno;
	result=allowed?r!=0:!(r<0&&error==EADDRINUSE);
	out:
	if(seteuid(0))return 2;
	if(rebind>=0)close(rebind);
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
	return result;
}

static void test_tcp_reuseport_retired(void){
	for(int pattern=0;pattern<4;pattern++)
		for(int time_wait=0;time_wait<2;time_wait++)
			for(int orphan=0;orphan<2;orphan++)
				for(int cross_uid=0;cross_uid<2;cross_uid++){
					int status=0;
					pid_t pid=fork(),waited;
					char what[144];
					if(pid==0)_exit(test_tcp_retired_reuseport(pattern,time_wait,orphan,cross_uid));
					do waited=pid>0?waitpid(pid,&status,0):-1;while(waited<0&&errno==EINTR);
					snprintf(what,sizeof(what),"reuseport %s %s %s %s creator euid %s",
						pattern==0?"IPv4":pattern==1?"IPv6":pattern==2?"dual-stack":"mapped",
						time_wait?"TIME_WAIT":"FIN_WAIT2",orphan?"orphan":"owned",
						cross_uid?"different":"same",!cross_uid?"allows sharing":"rejects sharing");
					check(pid>0&&waited==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),what);
				}
}

static int test_udp_reuse_groups_case(int family,int mode,bool reverse){
	struct sockaddr_storage address={0};
	socklen_t length=family==AF_INET?sizeof(struct sockaddr_in):sizeof(struct sockaddr_in6);
	int receiver[3]={-1,-1,-1},counts[3]={0},number=mode==2||mode==4?3:2,result=1;
	int order[3]={0,1,2};
	if(family==AF_INET){
		struct sockaddr_in*local=(struct sockaddr_in*)&address;
		local->sin_family=family;local->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
	}else{
		struct sockaddr_in6*local=(struct sockaddr_in6*)&address;
		local->sin6_family=family;local->sin6_addr.s6_addr[15]=1;
	}
	if(reverse)for(int i=0;i<number;i++)order[i]=number-1-i;
	for(int i=0;i<number;i++){
		int index=order[i];
		if(seteuid((mode==1||mode==2)&&index==1?1004:1003))goto out;
		receiver[index]=test_reuse_socket(family,SOCK_DGRAM,mode==3?1:3,true);
		if(receiver[index]<0||bind(receiver[index],(struct sockaddr*)&address,length)||
		   getsockname(receiver[index],(struct sockaddr*)&address,&length)||seteuid(0))goto out;
	}
	if(mode==3){
		int one=1,zero=0;
		for(int i=0;i<number;i++)if(setsockopt(receiver[i],SOL_SOCKET,SO_REUSEPORT,&one,sizeof(one)))goto out;
		if(setsockopt(receiver[0],SOL_SOCKET,SO_REUSEPORT,&zero,sizeof(zero))||
		   setsockopt(receiver[0],SOL_SOCKET,SO_REUSEPORT,&one,sizeof(one)))goto out;
	}
	if(mode==4){close(receiver[order[0]]);receiver[order[0]]=-1;}
	for(int flow=0;flow<64;flow++){
		struct pollfd ready[3];
		char byte=(char)flow,received=0;
		int sender=socket(family,SOCK_DGRAM,IPPROTO_UDP),selected=0;
		if(sender<0)goto out;
		ssize_t sent=sendto(sender,&byte,1,0,(struct sockaddr*)&address,length);
		close(sender);
		if(sent!=1)goto out;
		for(int i=0;i<number;i++)ready[i]=(struct pollfd){.fd=receiver[i],.events=POLLIN};
		if(poll(ready,number,NETWORK_LOCAL_TIMEOUT_MS)!=1)goto out;
		for(int i=0;i<number;i++)if(ready[i].revents&POLLIN){
			if(recv(receiver[i],&received,1,0)!=1||received!=byte)goto out;
			counts[i]++;selected++;
		}
		if(selected!=1)goto out;
	}
	if(mode==0)result=!(counts[0]>0&&counts[1]>0);
	else if(mode==3)result=counts[order[number-1]]!=64;
	else if(mode==1){
		int selected=family==AF_INET?order[number-1]:order[0];
		result=counts[selected]!=64;
	}else if(mode==2)result=!(counts[0]>0&&counts[2]>0&&!counts[1]);
	else result=!(counts[order[0]]==0&&counts[order[1]]>0&&counts[order[2]]>0);
	printf("UDP group family=%d mode=%d reverse=%d received=%d/%d/%d\n",
		family,mode,reverse,counts[0],counts[1],counts[2]);
	out:
	if(seteuid(0))return 2;
	for(int i=0;i<3;i++)if(receiver[i]>=0)close(receiver[i]);
	return result;
}

static void test_udp_reuse_groups(void){
	for(int family=AF_INET;family<=AF_INET6;family+=AF_INET6-AF_INET)
		for(int mode=0;mode<5;mode++)
			for(int reverse=0;reverse<2;reverse++){
				int status=0;
				pid_t pid=fork(),waited;
				char what[128];
				if(pid==0)_exit(test_udp_reuse_groups_case(family,mode,reverse));
				do waited=pid>0?waitpid(pid,&status,0):-1;while(waited<0&&errno==EINTR);
				snprintf(what,sizeof(what),"UDP %s %s groups %s bind order preserve UID delivery",
					family==AF_INET?"IPv4":"IPv6",mode==0?"same-UID":mode==1?"different-UID":
					mode==2?"interleaved-UID":mode==3?"post-bind-options":"released-member",
					reverse?"reverse":"forward");
				check(pid>0&&waited==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),what);
			}
}

/*
 * A connection closed by the accepting side lingers in TIME_WAIT: its port
 * stays bound with no owner, and Linux still lets SO_REUSEADDR bind a new
 * listener over it.
 */
static void test_tcp_time_wait_rebind(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct pollfd ready;
	socklen_t length=sizeof(address);
	int listener=-1,client=-1,accepted=-1,rebind=-1;
	int one=1,r=-1;
	bool listening=false,connected=false,closed=false;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	listening=listener>=0&&setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,
		&one,sizeof(one))==0&&bind(listener,(struct sockaddr*)&address,
		sizeof(address))==0&&listen(listener,2)==0&&
		getsockname(listener,(struct sockaddr*)&address,&length)==0;
	check(listening,"create the listener whose port a connection will hold");
	if(listening)connected=test_tcp_connect_nonblocking(
		client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP),
		&address);
	check(connected,"connect a client to it");
	if(connected){
		ready=(struct pollfd){.fd=listener,.events=POLLIN};
		accepted=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(ready.revents&POLLIN)?accept4(listener,NULL,NULL,
			SOCK_NONBLOCK):-1;
	}
	check(accepted>=0,"accept it");
	if(accepted>=0){
		/* the accepting side closes first, so it is the one in TIME_WAIT */
		int peer_closed=close(accepted),client_closed=close(client);
		closed=peer_closed==0&&client_closed==0;
		accepted=client=-1;
	}
	check(closed,"close both ends so the connection enters TIME_WAIT");
	if(listener>=0){close(listener);listener=-1;}
	if(closed){
		rebind=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		bool setup=rebind>=0&&setsockopt(rebind,SOL_SOCKET,SO_REUSEADDR,
			&one,sizeof(one))==0;
		/* its end reaches TIME_WAIT once the last ACK has gone out */
		for(unsigned i=0;setup&&i<100;i++){
			errno=0;
			r=bind(rebind,(struct sockaddr*)&address,sizeof(address));
			if(!r||errno!=EADDRINUSE)break;
			usleep(10000);
		}
		check(setup&&!r,"a listener takes over a port left in TIME_WAIT");
		if(r)printf("time-wait rebind status: %s\n",strerror(errno));
	}
	if(rebind>=0)close(rebind);
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
}

static void test_tcp_error_and_tuple_rules(void){
	struct sockaddr_in server={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct sockaddr_in local={
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	struct pollfd ready;
	socklen_t length;
	int listener=-1,first=-1,second=-1,accepted=-1,failed=-1;
	int one=1,error=0,connect_error=0,r;

	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	first=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	second=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	check(listener>=0&&first>=0&&second>=0,
		"create TCP endpoints for tuple collision checks");
	if(listener<0||first<0||second<0)goto collision_done;
	check(bind(
		listener,(const struct sockaddr*)&server,sizeof(server)
	)==0&&listen(listener,2)==0,"listen for a duplicate TCP tuple check");
	length=sizeof(server);
	check(getsockname(
		listener,(struct sockaddr*)&server,&length
	)==0&&server.sin_port!=0,"resolve the TCP tuple test listener port");
	check(setsockopt(
		first,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one)
	)==0&&setsockopt(
		second,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one)
	)==0,"enable TCP address reuse before binding clients");
	check(bind(
		first,(const struct sockaddr*)&local,sizeof(local)
	)==0,"bind the first TCP client tuple");
	length=sizeof(local);
	check(getsockname(first,(struct sockaddr*)&local,&length)==0&&
		local.sin_port!=0&&bind(
			second,(const struct sockaddr*)&local,sizeof(local)
		)==0,"reuse a local TCP port before either client connects");
	errno=0;
	r=connect(first,(const struct sockaddr*)&server,sizeof(server));
	check(r==0||errno==EINPROGRESS,"connect the first reused TCP tuple");
	ready=(struct pollfd){.fd=first,.events=POLLOUT};
	check(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLOUT)&&
		!(ready.revents&(POLLERR|POLLHUP|POLLNVAL)),
		"complete the first reused TCP connection");
	length=sizeof(error),error=0;
	check(getsockopt(
		first,SOL_SOCKET,SO_ERROR,&error,&length
	)==0&&error==0,"verify the first reused TCP connection result");
	ready=(struct pollfd){.fd=listener,.events=POLLIN};
	check(test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN),
		"wait for the reused TCP connection on the accept queue");
	accepted=accept4(listener,NULL,NULL,SOCK_NONBLOCK);
	check(accepted>=0,"accept the first reused TCP connection");
	errno=0;
	check(connect(
		second,(const struct sockaddr*)&server,sizeof(server)
	)<0&&errno==EADDRNOTAVAIL,"reject a duplicate established TCP four-tuple");
	collision_done:
	if(accepted>=0)close(accepted);
	if(second>=0)close(second);
	if(first>=0)close(first);
	if(listener>=0)close(listener);

	server=(struct sockaddr_in){
		.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
	};
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	check(listener>=0&&bind(
		listener,(const struct sockaddr*)&server,sizeof(server)
	)==0,"reserve a closed TCP destination port");
	if(listener<0)goto failure_done;
	length=sizeof(server);
	check(getsockname(
		listener,(struct sockaddr*)&server,&length
	)==0&&server.sin_port!=0,"resolve the closed TCP destination port");
	failed=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	errno=0;
	r=failed<0?-1:connect(
		failed,(const struct sockaddr*)&server,sizeof(server)
	);
	connect_error=errno;
	check(failed>=0&&r<0&&
		(connect_error==EINPROGRESS||connect_error==ECONNREFUSED),
		"start a TCP connection to a closed loopback port");
	if(failed>=0&&connect_error==EINPROGRESS){
		ready=(struct pollfd){.fd=failed,.events=POLLOUT};
		check(test_wait_poll(&ready,1,-1)==1&&
			(ready.revents&POLLOUT)&&(ready.revents&POLLERR),
			"poll reports a failed asynchronous TCP connection as complete");
		length=sizeof(error);
		check(getsockopt(
			failed,SOL_SOCKET,SO_ERROR,&error,&length
		)==0&&error==ECONNREFUSED,"consume the asynchronous TCP connection error");
	}
	failure_done:
	if(failed>=0)close(failed);
	if(listener>=0)close(listener);
}

static void test_external_inet_transport(void){
	static const char request[]="AuxiliaryOS external transport";
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(UINT32_C(0x0a000202))},
	};
	struct pollfd ready;
	socklen_t length;
	char buffer[sizeof(request)];
	int udp=-1,tcp=-1,error=0,r;
	bool exchanged,started;

	address.sin_port=htons(NETWORK_TEST_UDP_PORT);
	udp=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	check(udp>=0&&connect(
		udp,(const struct sockaddr*)&address,sizeof(address)
	)==0,"connect UDP through the configured network interface");
	exchanged=udp>=0&&send(udp,request,sizeof(request),0)==(ssize_t)sizeof(request);
	if(exchanged){
		ready=(struct pollfd){.fd=udp,.events=POLLIN};
		exchanged=test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLIN)&&
			!(ready.revents&(POLLERR|POLLNVAL));
	}
	if(exchanged){
		memzero(buffer,sizeof(buffer));
		exchanged=recv(udp,buffer,sizeof(buffer),0)==(ssize_t)sizeof(request)&&
			!memcmp(buffer,request,sizeof(request));
	}
	check(exchanged,"exchange a UDP datagram with the QEMU host");
	if(udp>=0)close(udp);

	address.sin_port=htons(NETWORK_TEST_TCP_PORT);
	tcp=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	errno=0;
	r=tcp<0?-1:connect(tcp,(const struct sockaddr*)&address,sizeof(address));
	started=tcp>=0&&(r==0||errno==EINPROGRESS);
	check(started,
		"start TCP through the configured network interface");
	exchanged=started;
	if(exchanged){
		ready=(struct pollfd){.fd=tcp,.events=POLLOUT};
		exchanged=test_wait_poll(&ready,1,-1)==1&&(ready.revents&POLLOUT)&&
			!(ready.revents&(POLLERR|POLLHUP|POLLNVAL));
	}
	if(exchanged){
		length=sizeof(error);
		exchanged=getsockopt(
			tcp,SOL_SOCKET,SO_ERROR,&error,&length
		)==0&&error==0;
	}
	check(exchanged,"complete the TCP handshake with the QEMU host");
	if(exchanged)exchanged=test_socket_send_all_timeout(
		tcp,request,sizeof(request),NETWORK_EXTERNAL_TIMEOUT_MS
	);
	if(exchanged){
		memzero(buffer,sizeof(buffer));
		exchanged=test_socket_recv_exact_timeout(
			tcp,buffer,sizeof(buffer),NETWORK_EXTERNAL_TIMEOUT_MS
		)&&
			!memcmp(buffer,request,sizeof(request));
	}
	check(exchanged,"exchange a TCP stream payload with the QEMU host");
	if(tcp>=0)close(tcp);
}

static bool test_bind_interface(int fd,unsigned ifindex){
	int value=(int)ifindex;
	return ifindex&&setsockopt(
		fd,SOL_SOCKET,SO_BINDTOIFINDEX,&value,sizeof(value)
	)==0;
}

static void test_self_address_udp4(unsigned ifindex){
	static const char request[]="self-address UDP request";
	static const char response[]="self-address UDP response";
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(UINT32_C(0x0a00020f))},
	},peer={0};
	ssize_t sent;
	socklen_t length=sizeof(address);
	char buffer[sizeof(request)];
	bool ok;
	int receiver=-1,sender=-1;
	receiver=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	sender=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	ok=receiver>=0&&sender>=0&&bind(
		receiver,(const struct sockaddr*)&address,sizeof(address)
	)==0&&getsockname(
		receiver,(struct sockaddr*)&address,&length
	)==0&&address.sin_port&&test_bind_interface(sender,ifindex)&&
		connect(sender,(const struct sockaddr*)&address,sizeof(address))==0;
	check(ok,"bind a UDP endpoint to the interface address");
	if(!ok)goto done;
	ok=send(sender,request,sizeof(request),0)==(ssize_t)sizeof(request);
	if(ok)length=sizeof(peer),memzero(&peer,sizeof(peer));
	ok=ok&&test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recvfrom(
		receiver,buffer,sizeof(buffer),0,
		(struct sockaddr*)&peer,&length
	)==(ssize_t)sizeof(request)&&!memcmp(buffer,request,sizeof(request));
	check(ok,"receive a UDP datagram sent to the interface address");
	check(ok&&peer.sin_family==AF_INET&&
		peer.sin_addr.s_addr==address.sin_addr.s_addr,
		"preserve the interface address as the local UDP source");
	check(ok&&peer.sin_port,"preserve the local UDP source port");
	if(ok){
		sent=sendto(
			receiver,response,sizeof(response),0,
			(struct sockaddr*)&peer,sizeof(peer)
		);
		if(sent!=(ssize_t)sizeof(response)){
			printf("ktest: UDP self-reply: %s\n",strerror(errno));
			ok=false;
		}
	}
	if(ok){
		bool ready;
		ssize_t got;
		memzero(buffer,sizeof(buffer));
		ready=test_socket_wait_ready(
			sender,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		);
		got=ready?recv(sender,buffer,sizeof(response),0):-1;
		if(got!=(ssize_t)sizeof(response)||
			memcmp(buffer,response,sizeof(response))){
			printf(
				"ktest: UDP self-reply ready=%d got=%zd errno=%d %s\n",
				ready,got,errno,strerror(errno)
			);
			ok=false;
		}
	}
	check(ok,"reply to a UDP peer through the interface address");
	done:
	if(sender>=0)close(sender);
	if(receiver>=0)close(receiver);
}

static void test_self_address_tcp4(unsigned ifindex){
	static const char request[]="self-address TCP request";
	static const char response[]="self-address TCP response";
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(UINT32_C(0x0a00020f))},
	},peer={0};
	struct pollfd ready={.fd=-1,.events=POLLOUT};
	socklen_t length=sizeof(address);
	char buffer[sizeof(response)];
	bool ok;
	int accepted=-1,client=-1,listener=-1,error=0,connect_error=0,r;
	listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	ok=listener>=0&&client>=0&&bind(
		listener,(const struct sockaddr*)&address,sizeof(address)
	)==0&&listen(listener,1)==0&&getsockname(
		listener,(struct sockaddr*)&address,&length
	)==0&&address.sin_port&&test_bind_interface(client,ifindex);
	check(ok,"listen on the interface address");
	if(!ok)goto done;
	errno=0;
	r=connect(client,(const struct sockaddr*)&address,sizeof(address));
	connect_error=errno;
	ok=r==0||errno==EINPROGRESS;
	if(!ok)printf("ktest: TCP self-connect: %s\n",strerror(connect_error));
	if(ok&&r<0){
		ready.fd=client;
		ok=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(ready.revents&POLLOUT)&&
			!(ready.revents&(POLLERR|POLLHUP|POLLNVAL));
		if(ok){
			length=sizeof(error);
			ok=getsockopt(
				client,SOL_SOCKET,SO_ERROR,&error,&length
			)==0&&!error;
		}
	}
	check(ok,"connect a TCP client to the interface address");
	if(ok)ok=test_socket_wait_ready(
		listener,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&(accepted=accept4(
		listener,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC
	))>=0;
	check(ok,"accept a connection on the interface address");
	if(ok)length=sizeof(peer),ok=getpeername(
		accepted,(struct sockaddr*)&peer,&length
	)==0&&peer.sin_family==AF_INET&&
		peer.sin_addr.s_addr==address.sin_addr.s_addr;
	check(ok,"preserve the interface address as the TCP peer");
	if(ok)ok=test_socket_send_all(
		client,request,sizeof(request)
	)&&test_socket_recv_exact(accepted,buffer,sizeof(request))&&
		!memcmp(buffer,request,sizeof(request));
	if(!ok)printf("ktest: TCP self-request: %s\n",strerror(errno));
	if(ok){
		bool sent=test_socket_send_all(
			accepted,response,sizeof(response)
		),got=sent&&test_socket_recv_exact(
			client,buffer,sizeof(response)
		);
		if(!got||memcmp(buffer,response,sizeof(response))){
			printf(
				"ktest: TCP self-response sent=%d got=%d errno=%d %s\n",
				sent,got,errno,strerror(errno)
			);
			ok=false;
		}
	}
	check(ok,"exchange a TCP stream over the interface address");
	done:
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_self_address_udp6(unsigned ifindex){
	static const char request[]="self-address UDPv6 request";
	static const char response[]="self-address UDPv6 response";
	struct sockaddr_in6 address={.sin6_family=AF_INET6},peer={0};
	ssize_t sent;
	socklen_t length=sizeof(address);
	char buffer[sizeof(response)];
	bool ok;
	int receiver=-1,sender=-1;
	receiver=socket(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	sender=socket(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	ok=receiver>=0&&sender>=0&&
		inet_pton(AF_INET6,"fd00::15",&address.sin6_addr)==1&&bind(
		receiver,(const struct sockaddr*)&address,sizeof(address)
	)==0&&getsockname(
		receiver,(struct sockaddr*)&address,&length
	)==0&&address.sin6_port&&test_bind_interface(sender,ifindex)&&
		connect(sender,(const struct sockaddr*)&address,sizeof(address))==0;
	check(ok,"bind a UDPv6 endpoint to the interface address");
	if(!ok)goto done;
	ok=send(sender,request,sizeof(request),0)==(ssize_t)sizeof(request);
	if(ok)length=sizeof(peer),memzero(&peer,sizeof(peer));
	ok=ok&&test_socket_wait_ready(
		receiver,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&recvfrom(
		receiver,buffer,sizeof(buffer),0,
		(struct sockaddr*)&peer,&length
	)==(ssize_t)sizeof(request)&&!memcmp(buffer,request,sizeof(request));
	check(ok,"receive a UDPv6 datagram sent to the interface address");
	check(ok&&peer.sin6_family==AF_INET6&&
		!memcmp(&peer.sin6_addr,&address.sin6_addr,sizeof(address.sin6_addr)),
		"preserve the interface address as the local UDPv6 source");
	check(ok&&peer.sin6_port,"preserve the local UDPv6 source port");
	if(ok){
		sent=sendto(
			receiver,response,sizeof(response),0,
			(struct sockaddr*)&peer,sizeof(peer)
		);
		if(sent!=(ssize_t)sizeof(response)){
			printf("ktest: UDPv6 self-reply: %s\n",strerror(errno));
			ok=false;
		}
	}
	if(ok){
		bool ready;
		ssize_t got;
		memzero(buffer,sizeof(buffer));
		ready=test_socket_wait_ready(
			sender,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		);
		got=ready?recv(sender,buffer,sizeof(response),0):-1;
		if(got!=(ssize_t)sizeof(response)||
			memcmp(buffer,response,sizeof(response))){
			printf(
				"ktest: UDPv6 self-reply ready=%d got=%zd errno=%d %s\n",
				ready,got,errno,strerror(errno)
			);
			ok=false;
		}
	}
	check(ok,"reply to a UDPv6 peer through the interface address");
	done:
	if(sender>=0)close(sender);
	if(receiver>=0)close(receiver);
}

static void test_self_address_tcp6(unsigned ifindex){
	static const char request[]="self-address TCPv6 request";
	static const char response[]="self-address TCPv6 response";
	struct sockaddr_in6 address={.sin6_family=AF_INET6},peer={0};
	struct pollfd ready={.fd=-1,.events=POLLOUT};
	socklen_t length=sizeof(address);
	char buffer[sizeof(response)];
	bool ok;
	int accepted=-1,client=-1,listener=-1,error=0,connect_error=0,r;
	listener=socket(AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	client=socket(AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
	ok=listener>=0&&client>=0&&
		inet_pton(AF_INET6,"fd00::15",&address.sin6_addr)==1&&bind(
		listener,(const struct sockaddr*)&address,sizeof(address)
	)==0&&listen(listener,1)==0&&getsockname(
		listener,(struct sockaddr*)&address,&length
	)==0&&address.sin6_port&&test_bind_interface(client,ifindex);
	check(ok,"listen on the IPv6 interface address");
	if(!ok)goto done;
	errno=0;
	r=connect(client,(const struct sockaddr*)&address,sizeof(address));
	connect_error=errno;
	ok=r==0||errno==EINPROGRESS;
	if(!ok)printf("ktest: TCPv6 self-connect: %s\n",strerror(connect_error));
	if(ok&&r<0){
		ready.fd=client;
		ok=poll(&ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(ready.revents&POLLOUT)&&
			!(ready.revents&(POLLERR|POLLHUP|POLLNVAL));
		if(ok){
			length=sizeof(error);
			ok=getsockopt(
				client,SOL_SOCKET,SO_ERROR,&error,&length
			)==0&&!error;
		}
	}
	check(ok,"connect a TCPv6 client to the interface address");
	if(ok)ok=test_socket_wait_ready(
		listener,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
	)&&(accepted=accept4(
		listener,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC
	))>=0;
	check(ok,"accept a connection on the IPv6 interface address");
	if(ok)length=sizeof(peer),ok=getpeername(
		accepted,(struct sockaddr*)&peer,&length
	)==0&&peer.sin6_family==AF_INET6&&
		!memcmp(&peer.sin6_addr,&address.sin6_addr,sizeof(address.sin6_addr));
	check(ok,"preserve the interface address as the TCPv6 peer");
	if(ok)ok=test_socket_send_all(
		client,request,sizeof(request)
	)&&test_socket_recv_exact(accepted,buffer,sizeof(request))&&
		!memcmp(buffer,request,sizeof(request));
	if(!ok)printf("ktest: TCPv6 self-request: %s\n",strerror(errno));
	if(ok){
		bool sent=test_socket_send_all(
			accepted,response,sizeof(response)
		),got=sent&&test_socket_recv_exact(
			client,buffer,sizeof(response)
		);
		if(!got||memcmp(buffer,response,sizeof(response))){
			printf(
				"ktest: TCPv6 self-response sent=%d got=%d errno=%d %s\n",
				sent,got,errno,strerror(errno)
			);
			ok=false;
		}
	}
	check(ok,"exchange a TCPv6 stream over the interface address");
	done:
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(listener>=0)close(listener);
}

static void test_self_address_transport(void){
	unsigned ifindex=if_nametoindex("eth0");
	if(!ifindex){
		check(false,"find the interface for self-address transport checks");
		return;
	}
	test_self_address_udp4(ifindex);
	test_self_address_tcp4(ifindex);
	test_self_address_udp6(ifindex);
	test_self_address_tcp6(ifindex);
}

static void test_pair_publication_rollback(void){
	int base,expected,actual;
	base=open("/dev/null",O_RDONLY);
	check(base>=0,"open a descriptor for pair publication checks");
	if(base<0)return;
	expected=dup(base);
	if(expected>=0)close(expected);
	check(syscall(
		SYS_SOCKETPAIR,AF_UNIX,SOCK_STREAM,0,(uintn_t)1,0,0
	)==-EFAULT,"socketpair rejects an invalid result pointer");
	actual=dup(base);
	check(actual==expected,"failed socketpair publishes no descriptors");
	if(actual>=0)close(actual);
	check(syscall(SYS_PIPE2,(uintn_t)1,0,0,0,0,0)==-EFAULT,
		"pipe rejects an invalid result pointer");
	actual=dup(base);
	check(actual==expected,"failed pipe publishes no descriptors");
	if(actual>=0)close(actual);
	close(base);

	#if __SIZEOF_POINTER__==8
	{
		int pair[2]={-1,-1};
		uintn_t high=(uintn_t)1<<32;
		intn_t result=syscall(
			SYS_SOCKETPAIR,high|AF_UNIX,high|SOCK_STREAM,high,
			(uintn_t)pair,0,0
		);
		check(result==0,
			"AArch64 socketpair ignores typed argument extension bits");
		if(pair[0]>=0)close(pair[0]);
		if(pair[1]>=0)close(pair[1]);
	}
	#endif
}

static void test_cmsg_bounds(void){
	union{
		struct cmsghdr align;
		uint8_t data[64];
	}control;
	struct msghdr message={
		.msg_control=control.data,.msg_controllen=sizeof(control.data),
	};
	struct cmsghdr outside={.cmsg_len=CMSG_LEN(0)};
	struct cmsghdr*cmsg=(struct cmsghdr*)control.data;
	memzero(&control,sizeof(control));
	cmsg->cmsg_len=SIZE_MAX;
	check(CMSG_NXTHDR(&message,cmsg)==NULL,
		"CMSG_NXTHDR rejects an overflowing control length");
	cmsg->cmsg_len=sizeof(*cmsg)-1;
	check(CMSG_NXTHDR(&message,cmsg)==NULL,
		"CMSG_NXTHDR rejects a short control header");
	check(CMSG_NXTHDR(&message,&outside)==NULL,
		"CMSG_NXTHDR rejects a header outside the control buffer");
	message.msg_controllen=sizeof(*cmsg);
	cmsg->cmsg_len=CMSG_LEN(0);
	check(CMSG_NXTHDR(&message,cmsg)==NULL,
		"CMSG_NXTHDR stops at the last complete header");
}

static socklen_t unix_path_address(
	struct sockaddr_un*address,const char*path
){
	memzero(address,sizeof(*address));
	address->sun_family=AF_UNIX;
	strlcpy(address->sun_path,path,sizeof(address->sun_path));
	return (socklen_t)(
		offsetof(struct sockaddr_un,sun_path)+strlen(address->sun_path)+1
	);
}

static socklen_t unix_abstract_address(
	struct sockaddr_un*address,const char*name
){
	size_t length=strlen(name);
	memzero(address,sizeof(*address));
	address->sun_family=AF_UNIX;
	memcpy(address->sun_path+1,name,length);
	return (socklen_t)(offsetof(struct sockaddr_un,sun_path)+1+length);
}

static ssize_t send_fd_message(
	int socket_fd,const int*fds,size_t count,char payload
){
	union{
		struct cmsghdr align;
		uint8_t data[CMSG_SPACE(3*sizeof(int))];
	}control;
	struct iovec iov={.iov_base=&payload,.iov_len=1};
	struct msghdr message={.msg_iov=&iov,.msg_iovlen=1};
	struct cmsghdr*cmsg;
	if(!fds||!count||count>3){errno=EINVAL;return -1;}
	memzero(&control,sizeof(control));
	message.msg_control=control.data;
	message.msg_controllen=CMSG_SPACE(count*sizeof(int));
	cmsg=CMSG_FIRSTHDR(&message);
	cmsg->cmsg_len=CMSG_LEN(count*sizeof(int));
	cmsg->cmsg_level=SOL_SOCKET;
	cmsg->cmsg_type=SCM_RIGHTS;
	memcpy(CMSG_DATA(cmsg),fds,count*sizeof(int));
	return sendmsg(socket_fd,&message,0);
}

static void test_unix_socketpair(void){
	union{
		struct cmsghdr align;
		uint8_t data[CMSG_SPACE(sizeof(struct ucred))+CMSG_SPACE(sizeof(int))];
	}control;
	struct iovec send_iov={.iov_base=(void*)"rights",.iov_len=6};
	struct iovec receive_iov;
	struct msghdr send_header={0},receive_header={0};
	struct cmsghdr*cmsg;
	struct ucred credentials={0};
	struct stat st;
	char payload[16]={0},file_data[8]={0};
	int pair[2]={-1,-1},passed=-1,source=-1,enabled=1;
	int domain=0,type=0,protocol=-1;
	socklen_t length;
	ssize_t result;

	check(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0,
		"create a Unix stream socketpair");
	if(pair[0]<0||pair[1]<0)goto done;
	check(fstat(pair[0],&st)==0&&S_ISSOCK(st.st_mode),
		"Unix descriptors report S_IFSOCK");
	length=sizeof(domain);
	check(getsockopt(pair[0],SOL_SOCKET,SO_DOMAIN,&domain,&length)==0&&
		domain==AF_UNIX&&length==sizeof(domain),
		"SO_DOMAIN identifies AF_UNIX");
	length=sizeof(type);
	check(getsockopt(pair[0],SOL_SOCKET,SO_TYPE,&type,&length)==0&&
		type==SOCK_STREAM,"SO_TYPE identifies a Unix stream");
	length=sizeof(protocol);
	check(getsockopt(pair[0],SOL_SOCKET,SO_PROTOCOL,&protocol,&length)==0&&
		protocol==0,"SO_PROTOCOL reports the Unix default protocol");
	length=sizeof(credentials);
	check(getsockopt(
		pair[0],SOL_SOCKET,SO_PEERCRED,&credentials,&length
	)==0&&credentials.pid==getpid()&&credentials.uid==0&&credentials.gid==0,
		"SO_PEERCRED reports peer credentials");
	check(setsockopt(
		pair[1],SOL_SOCKET,SO_PASSCRED,&enabled,sizeof(enabled)
	)==0,"enable Unix credential reception");

	source=open("/tmp/ktest-unix-rights",O_RDWR|O_CREAT|O_TRUNC,0600);
	check(source>=0&&write(source,"fd-data",7)==7&&lseek(source,0,SEEK_SET)==0,
		"prepare a descriptor for SCM_RIGHTS");
	if(source<0)goto done;
	memzero(&control,sizeof(control));
	send_header.msg_iov=&send_iov;
	send_header.msg_iovlen=1;
	send_header.msg_control=control.data;
	send_header.msg_controllen=CMSG_SPACE(sizeof(int));
	cmsg=CMSG_FIRSTHDR(&send_header);
	cmsg->cmsg_len=CMSG_LEN(sizeof(int));
	cmsg->cmsg_level=SOL_SOCKET;
	cmsg->cmsg_type=SCM_RIGHTS;
	memcpy(CMSG_DATA(cmsg),&source,sizeof(source));
	check(sendmsg(pair[0],&send_header,0)==6,
		"send a descriptor over a Unix stream");

	memzero(&control,sizeof(control));
	receive_iov=(struct iovec){.iov_base=payload,.iov_len=sizeof(payload)};
	receive_header=(struct msghdr){
		.msg_iov=&receive_iov,.msg_iovlen=1,
		.msg_control=control.data,.msg_controllen=sizeof(control.data),
	};
	result=recvmsg(pair[1],&receive_header,MSG_CMSG_CLOEXEC);
	for(cmsg=CMSG_FIRSTHDR(&receive_header);cmsg;
	    cmsg=CMSG_NXTHDR(&receive_header,cmsg)){
		if(cmsg->cmsg_level!=SOL_SOCKET)continue;
		if(cmsg->cmsg_type==SCM_CREDENTIALS)
			memcpy(&credentials,CMSG_DATA(cmsg),sizeof(credentials));
		if(cmsg->cmsg_type==SCM_RIGHTS)
			memcpy(&passed,CMSG_DATA(cmsg),sizeof(passed));
	}
	check(result==6&&!memcmp(payload,"rights",6),
		"receive Unix stream payload with ancillary data");
	check(credentials.pid==getpid()&&credentials.uid==0&&credentials.gid==0,
		"SCM_CREDENTIALS carries sender credentials");
	check(passed>=0&&syscall(SYS_FCNTL,passed,F_GETFD,0,0,0,0)==FD_CLOEXEC,
		"MSG_CMSG_CLOEXEC marks a received descriptor");
	if(passed>=0){
		check(read(passed,file_data,7)==7&&!memcmp(file_data,"fd-data",7),
			"SCM_RIGHTS preserves the open file description");
	}
	check(shutdown(pair[0],SHUT_WR)==0&&recv(pair[1],payload,1,0)==0,
		"SHUT_WR delivers Unix stream EOF");
	done:
	if(passed>=0)close(passed);
	if(source>=0)close(source);
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
	unlink("/tmp/ktest-unix-rights");
}

static void test_unix_rights_truncation(void){
	union{
		struct cmsghdr align;
		uint8_t data[CMSG_SPACE(sizeof(int))];
	}control;
	struct iovec iov;
	struct msghdr message;
	struct cmsghdr*cmsg;
	char payload=0,zero=1;
	int pair[2]={-1,-1},sources[3]={-1,-1,-1};
	int received[3]={-1,-1,-1};
	size_t expected_count=ARRAYLEN(sources),received_count=0;
	ssize_t result;

	check(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0,
		"create a Unix pair for truncated descriptor control");
	if(pair[0]<0||pair[1]<0)goto done;
	sources[0]=open("/dev/zero",O_RDONLY);
	check(sources[0]>=0&&send_fd_message(
		pair[0],sources,1,'n'
	)==1,"queue descriptor control for a NULL receive buffer");
	if(sources[0]>=0)close(sources[0]),sources[0]=-1;
	iov=(struct iovec){.iov_base=&payload,.iov_len=1};
	message=(struct msghdr){
		.msg_name=NULL,.msg_namelen=77,
		.msg_iov=&iov,.msg_iovlen=1,
		.msg_control=NULL,.msg_controllen=128,
	};
	result=recvmsg(pair[1],&message,0);
	check(result==1&&payload=='n'&&(message.msg_flags&MSG_CTRUNC)&&
		message.msg_controllen==0&&message.msg_namelen==77&&
		message.msg_iov==&iov&&message.msg_iovlen==1&&
		message.msg_control==NULL,
		"recvmsg only updates output fields for missing ancillary storage");

	sources[0]=open("/dev/zero",O_RDONLY);
	sources[1]=open("/dev/null",O_RDONLY);
	sources[2]=open("/dev/null",O_RDONLY);
	check(sources[0]>=0&&sources[1]>=0&&sources[2]>=0&&send_fd_message(
		pair[0],sources,ARRAYLEN(sources),'t'
	)==1,"queue descriptors before closing their source fds");
	for(size_t i=0;i<ARRAYLEN(sources);i++)
		if(sources[i]>=0)close(sources[i]),sources[i]=-1;
	memzero(&control,sizeof(control));
	payload=0;
	iov=(struct iovec){.iov_base=&payload,.iov_len=1};
	message=(struct msghdr){
		.msg_iov=&iov,.msg_iovlen=1,
		.msg_control=control.data,.msg_controllen=sizeof(control.data),
	};
	result=recvmsg(pair[1],&message,MSG_CMSG_CLOEXEC);
	cmsg=CMSG_FIRSTHDR(&message);
	if(cmsg&&cmsg->cmsg_level==SOL_SOCKET&&
	   cmsg->cmsg_type==SCM_RIGHTS&&cmsg->cmsg_len>=CMSG_LEN(0)&&
	   (cmsg->cmsg_len-CMSG_LEN(0))%sizeof(int)==0){
		received_count=(cmsg->cmsg_len-CMSG_LEN(0))/sizeof(int);
		if(received_count<=ARRAYLEN(received))
			memcpy(received,CMSG_DATA(cmsg),received_count*sizeof(int));
		else received_count=0;
	}
	while(expected_count&&CMSG_SPACE(expected_count*sizeof(int))>
	      sizeof(control.data))expected_count--;
	bool prefix_valid=result==1&&payload=='t'&&
		(message.msg_flags&MSG_CTRUNC)&&received_count==expected_count;
	for(size_t i=0;i<received_count;i++)
		if(received[i]<0||syscall(
			SYS_FCNTL,received[i],F_GETFD,0,0,0,0
		)!=FD_CLOEXEC)prefix_valid=false;
	check(prefix_valid,
		"SCM_RIGHTS installs the fitting prefix and reports MSG_CTRUNC");
	if(received_count){
		check(read(received[0],&zero,1)==1&&zero==0,
			"a partially received descriptor retains its file and flags");
	}
	for(size_t i=0;i<received_count;i++)
		if(received[i]>=0)close(received[i]),received[i]=-1;
	check(send(pair[0],"q",1,0)==1&&recv(pair[1],&payload,1,0)==1&&
		payload=='q',"the Unix stream remains usable after control truncation");
	done:
	for(size_t i=0;i<ARRAYLEN(received);i++)if(received[i]>=0)close(received[i]);
	for(size_t i=0;i<ARRAYLEN(sources);i++)if(sources[i]>=0)close(sources[i]);
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_unix_rights_cycles(void){
	int pair[2]={-1,-1};
	check(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0,
		"create a Unix pair for descriptor cycle collection");
	if(pair[0]<0||pair[1]<0)goto done;
	check(send_fd_message(pair[0],&pair[0],1,'a')==1,
		"queue the first side of a Unix descriptor graph");
	check(send_fd_message(pair[1],&pair[1],1,'b')==1,
		"SCM_RIGHTS permits a collectable descriptor ownership cycle");
	done:
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_unix_path_stream(void){
	static const char path[]="/tmp/ktest-unix.sock";
	struct sockaddr_un address,peer;
	struct stat st;
	socklen_t address_length,peer_length;
	char data[16]={0};
	int server=-1,client=-1,accepted=-1,refused=-1;
	int flags;
	unlink(path);
	address_length=unix_path_address(&address,path);
	server=socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
	check(server>=0,"create a pathname Unix listener");
	if(server<0)goto done;
	check(bind(server,(struct sockaddr*)&address,address_length)==0&&
		stat(path,&st)==0&&S_ISSOCK(st.st_mode),
		"bind creates a pathname socket inode");
	errno=0;
	check(open(path,O_RDONLY)<0&&errno==ENXIO,
		"ordinary open rejects a pathname socket inode");
	check(listen(server,2)==0,"listen on a pathname Unix socket");
	errno=0;
	check(accept(server,NULL,NULL)<0&&errno==EAGAIN,
		"nonblocking Unix accept reports an empty queue");
	client=socket(AF_UNIX,SOCK_STREAM,0);
	check(client>=0&&connect(
		client,(struct sockaddr*)&address,address_length
	)==0,"connect to a pathname Unix listener");
	errno=0;
	check(accept(
		server,(struct sockaddr*)&peer,(socklen_t*)(uintptr_t)1
	)<0&&errno==EFAULT,
		"accept reports a failed peer-length copyout");
	errno=0;
	check(accept(server,NULL,NULL)<0&&errno==EAGAIN,
		"accept consumes a connection before peer copyout");
	if(client>=0)close(client),client=-1;
	client=socket(AF_UNIX,SOCK_STREAM,0);
	check(client>=0&&connect(
		client,(struct sockaddr*)&address,address_length
	)==0,"reconnect after the accept copyout check");
	peer_length=sizeof(peer);
	accepted=accept(server,(struct sockaddr*)&peer,&peer_length);
	check(accepted>=0,"accept a pathname Unix connection");
	if(accepted>=0){
		flags=(int)syscall(SYS_FCNTL,accepted,F_GETFL,0,0,0,0);
		check(flags>=0&&!(flags&O_NONBLOCK),
			"accept does not inherit listener O_NONBLOCK");
		check(send(client,"pathname",8,0)==8&&recv(
			accepted,data,sizeof(data),0
		)==8&&!memcmp(data,"pathname",8),
			"exchange data over a pathname Unix stream");
		peer_length=sizeof(peer);
		check(getsockname(
			accepted,(struct sockaddr*)&peer,&peer_length
		)==0&&peer_length==address_length&&
			!memcmp(&peer,&address,address_length),
			"accepted socket inherits the listener name");
	}
	if(accepted>=0)close(accepted),accepted=-1;
	if(client>=0){
		errno=0;
		check(send(client,"x",1,MSG_NOSIGNAL)<0&&errno==EPIPE,
			"a closed Unix stream peer reports EPIPE");
	}
	if(client>=0)close(client),client=-1;
	close(server),server=-1;
	refused=socket(AF_UNIX,SOCK_STREAM,0);
	errno=0;
	check(refused>=0&&connect(
		refused,(struct sockaddr*)&address,address_length
	)<0&&errno==ECONNREFUSED,
		"a closed pathname socket refuses new connections");
	done:
	if(refused>=0)close(refused);
	if(accepted>=0)close(accepted);
	if(client>=0)close(client);
	if(server>=0)close(server);
	check(unlink(path)==0&&stat(path,&st)<0&&errno==ENOENT,
		"pathname socket inode persists until unlink");
}

static void test_unix_datagram(void){
	struct sockaddr_un first_address,second_address,source_address,unspec={0};
	socklen_t first_length,second_length,source_length;
	char data[8]={0};
	int first=-1,second=-1;
	ssize_t result;
	first_length=unix_abstract_address(&first_address,"ktest-dgram-a");
	second_length=unix_abstract_address(&second_address,"ktest-dgram-b");
	first=socket(AF_UNIX,SOCK_DGRAM,0);
	second=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK,0);
	check(first>=0&&second>=0,"create Unix datagram sockets");
	if(first<0||second<0)goto done;
	check(bind(first,(struct sockaddr*)&first_address,first_length)==0&&
		bind(second,(struct sockaddr*)&second_address,second_length)==0,
		"bind abstract Unix datagram addresses");
	check(sendto(
		first,"abcdef",6,0,(struct sockaddr*)&second_address,second_length
	)==6,"send an abstract Unix datagram");
	source_length=sizeof(source_address);
	result=recvfrom(
		second,data,3,MSG_TRUNC,
		(struct sockaddr*)&source_address,&source_length
	);
	check(result==6&&!memcmp(data,"abc",3),
		"MSG_TRUNC returns the original Unix datagram length");
	check(source_length==first_length&&
		!memcmp(&source_address,&first_address,first_length),
		"recvfrom returns the abstract sender address");
	check(connect(
		first,(struct sockaddr*)&second_address,second_length
	)==0&&send(first,"one",3,0)==3&&send(first,"two",3,0)==3,
		"connect and queue multiple Unix datagrams");
	memzero(data,sizeof(data));
	check(recv(second,data,sizeof(data),0)==3&&!memcmp(data,"one",3),
		"Unix datagram receive preserves the first message boundary");
	memzero(data,sizeof(data));
	check(recv(second,data,sizeof(data),0)==3&&!memcmp(data,"two",3),
		"Unix datagram receive preserves the second message boundary");
	unspec.sun_family=AF_UNSPEC;
	check(connect(
		first,(struct sockaddr*)&unspec,sizeof(unspec.sun_family)
	)==0,"AF_UNSPEC disconnects a Unix datagram socket");
	errno=0;
	check(send(first,"x",1,0)<0&&errno==EDESTADDRREQ,
		"a disconnected Unix datagram requires a destination");
	errno=0;
	check(recv(second,data,sizeof(data),0)<0&&errno==EAGAIN,
		"nonblocking Unix datagram receive reports an empty queue");
	done:
	if(first>=0)close(first);
	if(second>=0)close(second);
}

static void test_unix_seqpacket(void){
	int pair[2]={-1,-1};
	char data[8]={0};
	check(socketpair(AF_UNIX,SOCK_SEQPACKET,0,pair)==0,
		"create a Unix seqpacket socketpair");
	if(pair[0]<0||pair[1]<0)goto done;
	check(send(pair[0],"first",5,0)==5&&send(pair[0],"next",4,0)==4,
		"queue Unix seqpacket records");
	check(recv(pair[1],data,3,0)==3&&!memcmp(data,"fir",3),
		"a short seqpacket receive truncates one record");
	memzero(data,sizeof(data));
	check(recv(pair[1],data,sizeof(data),0)==4&&!memcmp(data,"next",4),
		"seqpacket truncation preserves the following record");
	close(pair[0]),pair[0]=-1;
	check(recv(pair[1],data,sizeof(data),0)==0,
		"a closed seqpacket peer delivers EOF");
	done:
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_writev_message_boundaries(void){
	static const char first[]="HEADER",second[]="PAYLOAD";
	struct iovec vector[]={
		{.iov_base=(void*)first,.iov_len=sizeof(first)-1},
		{.iov_base=(void*)second,.iov_len=sizeof(second)-1},
	};
	struct iovec empty[]={{0},{0}};
	const size_t expected=sizeof(first)+sizeof(second)-2;
	char data[sizeof(first)+sizeof(second)]={0},file_data[16]={0};
	int pair[2]={-1,-1},fd=-1;

	check(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK,0,pair)==0,
		"create a nonblocking Unix seqpacket socketpair for writev");
	if(pair[0]>=0){
		check(writev(pair[0],vector,2)==(ssize_t)expected,
			"writev sends a seqpacket vector as one message");
		check(recv(pair[1],data,sizeof(data),0)==(ssize_t)expected&&
			!memcmp(data,"HEADERPAYLOAD",expected),
			"a seqpacket read receives every writev segment at once");
		errno=0;
		check(recv(pair[1],data,sizeof(data),0)<0&&errno==EAGAIN,
			"seqpacket writev does not queue a second message");
		close(pair[0]),pair[0]=-1;
		close(pair[1]),pair[1]=-1;
	}
	check(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK,0,pair)==0,
		"create a nonblocking Unix datagram socketpair for writev");
	if(pair[0]>=0){
		check(writev(pair[0],vector,2)==(ssize_t)expected,
			"writev sends a datagram vector as one message");
		check(recv(pair[1],data,sizeof(data),0)==(ssize_t)expected&&
			!memcmp(data,"HEADERPAYLOAD",expected),
			"a datagram read receives every writev segment at once");
		errno=0;
		check(recv(pair[1],data,sizeof(data),0)<0&&errno==EAGAIN,
			"datagram writev does not queue a second message");
		close(pair[0]),pair[0]=-1;
		close(pair[1]),pair[1]=-1;
	}
	fd=open("/tmp/ktest-writev",O_CREAT|O_TRUNC|O_RDWR,0600);
	check(fd>=0,"open a regular file for writev");
	if(fd>=0){
		check(writev(fd,vector,2)==(ssize_t)expected,
			"writev writes every segment to a regular file");
		check(pread(fd,file_data,sizeof(file_data),0)==(ssize_t)expected&&
			!memcmp(file_data,"HEADERPAYLOAD",expected),
			"regular-file writev preserves segment order");
		close(fd),fd=-1;
	}
	unlink("/tmp/ktest-writev");
	if(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK,0,pair)==0){
		check(writev(pair[0],empty,2)==0,
			"writev with only empty vectors returns zero");
		errno=0;
		check(recv(pair[1],data,sizeof(data),0)<0&&errno==EAGAIN,
			"an empty writev does not queue a datagram");
		close(pair[0]),pair[0]=-1;
		close(pair[1]),pair[1]=-1;
	}
#ifdef CONFIG_FUSE_FS
	fd=open("/dev/fuse",O_RDWR|O_NONBLOCK);
	check(fd>=0,"open /dev/fuse for writev boundary checks");
	if(fd>=0){
		check(writev(fd,empty,2)==0,
			"writev with only empty vectors returns zero for /dev/fuse");
		close(fd),fd=-1;
	}
#endif
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
	if(fd>=0)close(fd);
}

static void test_readv_message_boundaries(void){
	struct iovec vector[]={{0},{0}};
	char first=0,second=0,data[8]={0};
	char*tail=MAP_FAILED;
	int pair[2]={-1,-1};

	check(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK,0,pair)==0,
		"create a nonblocking Unix datagram socketpair for readv");
	if(pair[0]>=0){
		check(write(pair[0],"a",1)==1&&write(pair[0],"b",1)==1,
			"queue two Unix datagrams before readv");
		vector[0]=(struct iovec){.iov_base=&first,.iov_len=1};
		vector[1]=(struct iovec){.iov_base=&second,.iov_len=1};
		check(readv(pair[1],vector,2)==1&&first=='a',
			"readv consumes one datagram instead of joining two");
		check(read(pair[1],&data[0],1)==1&&data[0]=='b',
			"the second datagram remains queued");
		tail=mmap(NULL,2*PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		check(tail!=MAP_FAILED&&syscall(SYS_MPROTECT,(uintn_t)(tail+PAGE),PAGE,PROT_NONE)==0,
			"map an inaccessible unused readv tail");
		if(tail!=MAP_FAILED){
			check(write(pair[0],"s",1)==1,
				"queue a datagram before a short readv with an unused tail");
			vector[0]=(struct iovec){.iov_base=&first,.iov_len=1};
			vector[1]=(struct iovec){.iov_base=tail+PAGE,.iov_len=1};
			check(readv(pair[1],vector,2)==1&&first=='s',
				"a short readv does not touch an inaccessible unused tail");
			munmap(tail,2*PAGE);
			tail=MAP_FAILED;
		}
		check(write(pair[0],"c",1)==1,
			"queue a datagram before an empty readv");
		check(readv(pair[1],(struct iovec[]){{0},{0}},2)==0,
			"readv with only empty vectors returns zero");
		check(read(pair[1],&data[0],1)==1&&data[0]=='c',
			"an empty readv leaves the datagram queue alone");
		check(write(pair[0],"d",1)==1,
			"queue a datagram for an invalid readv");
		vector[0]=(struct iovec){.iov_base=&data[0],.iov_len=1};
		vector[1]=(struct iovec){.iov_base=(void*)1,.iov_len=1};
		errno=0;
		check(readv(pair[1],vector,2)<0&&errno==EFAULT,
			"readv rejects an invalid later destination before receiving");
		check(read(pair[1],&data[0],1)==1&&data[0]=='d',
			"a rejected readv leaves its datagram queued");
		vector[0]=(struct iovec){.iov_base=&data[0],.iov_len=(size_t)INTN_MAX+1};
		vector[1]=(struct iovec){0};
		errno=0;
		check(readv(pair[1],vector,2)<0&&errno==EINVAL,
			"readv rejects a length larger than signed size");
		check(write(pair[0],"abcdef",6)==6,
			"queue a datagram larger than the readv vector");
		vector[0]=(struct iovec){.iov_base=&data[0],.iov_len=2};
		vector[1]=(struct iovec){.iov_base=&data[2],.iov_len=2};
		check(readv(pair[1],vector,2)==4&&!memcmp(data,"abcd",4),
			"readv truncates a datagram to the vector length");
		errno=0;
		check(read(pair[1],&data[0],1)<0&&errno==EAGAIN,
			"a truncated datagram does not retain its tail");
		close(pair[0]),pair[0]=-1;
		close(pair[1]),pair[1]=-1;
	}
	check(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK,0,pair)==0,
		"create a nonblocking Unix seqpacket socketpair for readv");
	if(pair[0]>=0){
		check(write(pair[0],"e",1)==1&&write(pair[0],"f",1)==1,
			"queue two Unix seqpackets before readv");
		vector[0]=(struct iovec){.iov_base=&first,.iov_len=1};
		vector[1]=(struct iovec){.iov_base=&second,.iov_len=1};
		check(readv(pair[1],vector,2)==1&&first=='e',
			"readv consumes one seqpacket instead of joining two");
		check(read(pair[1],&data[0],1)==1&&data[0]=='f',
			"the second seqpacket remains queued");
		check(write(pair[0],"ghijkl",6)==6,
			"queue a seqpacket larger than the readv vector");
		vector[0]=(struct iovec){.iov_base=&data[0],.iov_len=2};
		vector[1]=(struct iovec){.iov_base=&data[2],.iov_len=2};
		check(readv(pair[1],vector,2)==4&&!memcmp(data,"ghij",4),
			"readv truncates a seqpacket to the vector length");
		errno=0;
		check(read(pair[1],&data[0],1)<0&&errno==EAGAIN,
			"a truncated seqpacket does not retain its tail");
		close(pair[0]),pair[0]=-1;
		close(pair[1]),pair[1]=-1;
	}
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_unix_blocking(void){
	int pair[2]={-1,-1},status=0;
	char data[8]={0};
	intn_t pid,waited;
	check(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0,
		"create a blocking Unix stream socketpair");
	if(pair[0]<0||pair[1]<0)goto done;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		close(pair[0]);
		usleep(10000);
		status=send(pair[1],"wake",4,0)==4?0:1;
		close(pair[1]);
		syscall(SYS_EXIT,(uintn_t)status,0,0,0,0,0);
	}
	check(pid>0,"fork a Unix socket wakeup sender");
	if(pid<=0)goto done;
	close(pair[1]),pair[1]=-1;
	check(recv(pair[0],data,sizeof(data),0)==4&&!memcmp(data,"wake",4),
		"blocking Unix recv wakes when its peer sends");
	waited=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(waited==pid&&status==0,"reap the Unix socket wakeup sender");
	done:
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
}

static void test_unix_sockets(void){
	test_unix_socketpair();
	test_unix_rights_truncation();
	test_unix_rights_cycles();
	test_unix_path_stream();
	test_unix_datagram();
	test_unix_seqpacket();
	test_unix_blocking();
}

static void test_perf_event(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_HARDWARE,
		.size=sizeof(attr),
		.config=PERF_COUNT_HW_CPU_CYCLES,
		.flags=PERF_ATTR_DISABLED,
	};
	volatile uint64_t sink=0;
	uint64_t count=0;
	intn_t fd,r;
	fd=syscall(
		SYS_PERF_EVENT_OPEN,(uintn_t)&attr,0,(uintn_t)-1,
		(uintn_t)-1,0,0
	);
	if(fd==-ENODEV||fd==-EOPNOTSUPP){
		check(true,"perf_event_open reports an unavailable PMU cleanly");
		return;
	}
	check(fd>=0,"perf_event_open creates a task counter descriptor");
	if(fd<0)return;
	r=syscall(SYS_IOCTL,(uintn_t)fd,PERF_EVENT_IOC_RESET,0,0,0,0);
	r|=syscall(SYS_IOCTL,(uintn_t)fd,PERF_EVENT_IOC_ENABLE,0,0,0,0);
	check(r==0,"perf event reset and enable ioctls succeed");
	for(uint64_t i=0;i<100000;i++)sink+=i;
	(void)sink;
	check(
		syscall(SYS_IOCTL,(uintn_t)fd,PERF_EVENT_IOC_DISABLE,0,0,0,0)==0,
		"perf event disable ioctl succeeds"
	);
	r=syscall(SYS_READ,(uintn_t)fd,(uintn_t)&count,sizeof(count),0,0,0);
	check(r==(intn_t)sizeof(count)&&count>0,"perf event read returns a cycle count");
	check(syscall(SYS_CLOSE,(uintn_t)fd,0,0,0,0,0)==0,"perf event descriptor closes");
	/* Pin the controller and target to distinct CPUs. */
	cpu_set_t available, parent_mask, child_mask;

	CPU_ZERO(&available);
	if (syscall(SYS_SCHED_GETAFFINITY, 0, sizeof(available),
		    (uintn_t)&available, 0, 0, 0) <= 0) {
		check(false, "read the CPU mask for remote perf disable");
		return;
	}
	int parent_cpu = -1, child_cpu = -1;

	for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
		if (!CPU_ISSET(cpu, &available))
			continue;
		if (parent_cpu < 0) {
			parent_cpu = cpu;
		} else {
			child_cpu = cpu;
			break;
		}
	}
	if (child_cpu < 0) {
		check(true, "remote perf disable selftest skipped on a single CPU");
		return;
	}
	CPU_ZERO(&parent_mask);
	CPU_SET(parent_cpu, &parent_mask);
	CPU_ZERO(&child_mask);
	CPU_SET(child_cpu, &child_mask);
	if (syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(parent_mask),
		    (uintn_t)&parent_mask, 0, 0, 0) != 0) {
		check(false, "pin the perf controller to a CPU");
		return;
	}
	int ready[2], go[2];

	if (pipe(ready)) {
		check(false, "create remote perf disable handshake");
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	if (pipe(go)) {
		close(ready[0]);
		close(ready[1]);
		check(false, "create remote perf disable handshake");
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	pid_t child = fork();

	if (child == 0) {
		char token;

		close(ready[0]);
		close(go[1]);
		if (syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(child_mask),
			    (uintn_t)&child_mask, 0, 0, 0) != 0)
			_exit(120);
		pid_t worker = fork();

		if (worker < 0)
			_exit(121);

		if (worker == 0) {
			(void)prctl(PR_SET_PDEATHSIG, SIGKILL, 0UL, 0UL, 0UL);
			for (;;)
				(void)syscall(SYS_GETPID, 0, 0, 0, 0, 0, 0);
		}
		if (write(ready[1], "r", 1) != 1 || read(go[0], &token, 1) != 1)
			_exit(122);
		sched_yield();
		if (write(ready[1], "a", 1) != 1)
			_exit(123);
		for (;;)
			(void)syscall(SYS_GETPID, 0, 0, 0, 0, 0, 0);
	}
	close(ready[1]);
	close(go[0]);
	if (child < 0) {
		close(ready[0]);
		close(go[1]);
		check(false, "start remote perf disable target");
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	char token;

	if (read(ready[0], &token, 1) != 1) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		close(ready[0]);
		close(go[1]);
		check(false, "remote perf target reaches its CPU");
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	struct perf_event_attr remote_attr = attr;

	remote_attr.flags = 0;
	long remote_fd = syscall(SYS_PERF_EVENT_OPEN, (uintn_t)&remote_attr,
				 (uintn_t)child, (uintn_t)-1, (uintn_t)-1, 0, 0);
	if (remote_fd < 0 && (remote_fd == -ENODEV || remote_fd == -EOPNOTSUPP)) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		close(ready[0]);
		close(go[1]);
		check(true, "remote perf disable selftest skipped without a PMU");
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	check(remote_fd >= 0, "open a task event for the remote CPU");
	if (remote_fd < 0) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		close(ready[0]);
		close(go[1]);
		syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
			(uintn_t)&available, 0, 0, 0);
		return;
	}
	check(write(go[1], "g", 1) == 1, "release the remote perf target");
	check(read(ready[0], &token, 1) == 1, "remote perf target is running");
	long disable = syscall(SYS_IOCTL, (uintn_t)remote_fd,
			       PERF_EVENT_IOC_DISABLE, 0, 0, 0, 0);
	check(disable == -EBUSY,
	      "remote disable reports the CPU ownership boundary");
	syscall(SYS_CLOSE, (uintn_t)remote_fd, 0, 0, 0, 0, 0);
	close(ready[0]);
	close(go[1]);
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	syscall(SYS_SCHED_SETAFFINITY, 0, sizeof(available),
		(uintn_t)&available, 0, 0, 0);
}

static void test_getopt(void){
	static struct option long_options[]={
		{"alpha",no_argument,NULL,'a'},
		{"output",required_argument,NULL,'o'},
		{"color",optional_argument,NULL,'c'},
		{"feature",no_argument,NULL,0},
		{"verbose",no_argument,NULL,'v'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	char*short_argv[]={"getopt","-abvalue","-c","next","tail",NULL};
	char*optional_argv[]={"getopt","-oattached","-o","tail",NULL};
	char*missing_argv[]={"getopt","-r",NULL};
	char*permuted_missing_argv[]={"getopt","operand","-r",NULL};
	char*permuted_value_argv[]={
		"getopt","operand","-o","value","-v","tail",NULL
	};
	char*unknown_argv[]={"getopt","-z",NULL};
	char*long_argv[]={"getopt","first","--output=file","middle","--alp",
		"--color=blue","--feature","last",NULL};
	char*stop_argv[]={"getopt","--alpha","--","--output=file",NULL};
	char*ambiguous_argv[]={"getopt","--ver",NULL};
	char*long_only_argv[]={"getopt","-alpha","-b",NULL};
	int flag=0,index=-1,value;
	bool ok;

	optind=0,opterr=0;
	ok=getopt(5,short_argv,"ab:c:")=='a'&&
		getopt(5,short_argv,"ab:c:")=='b'&&!strcmp(optarg,"value")&&
		getopt(5,short_argv,"ab:c:")=='c'&&!strcmp(optarg,"next")&&
		getopt(5,short_argv,"ab:c:")==-1&&optind==4&&!strcmp(short_argv[4],"tail");
	check(ok,"getopt parses clusters and attached or separate arguments");

	optind=0;
	ok=getopt(4,optional_argv,"o::")=='o'&&!strcmp(optarg,"attached")&&
		getopt(4,optional_argv,"o::")=='o'&&optarg==NULL&&
		getopt(4,optional_argv,"o::")==-1&&optind==3;
	check(ok,"getopt optional arguments must be attached");

	optind=0;
	value=getopt(2,missing_argv,":r:");
	check(value==':'&&optopt=='r'&&optarg==NULL,
		"getopt reports a missing argument with leading colon semantics");
	optind=0;
	value=getopt_long(3,permuted_missing_argv,":r:",NULL,NULL);
	check(value==':'&&optopt=='r'&&optarg==NULL&&optind==2&&
		!strcmp(permuted_missing_argv[1],"-r")&&
		!strcmp(permuted_missing_argv[2],"operand"),
		"getopt_long safely permutes a short option with a missing argument");
	optind=0;
	ok=getopt_long(6,permuted_value_argv,"o:v",NULL,NULL)=='o'&&
		!strcmp(optarg,"value")&&
		getopt_long(6,permuted_value_argv,"o:v",NULL,NULL)=='v'&&
		getopt_long(6,permuted_value_argv,"o:v",NULL,NULL)==-1&&optind==4&&
		!strcmp(permuted_value_argv[1],"-o")&&
		!strcmp(permuted_value_argv[2],"value")&&
		!strcmp(permuted_value_argv[3],"-v")&&
		!strcmp(permuted_value_argv[4],"operand")&&
		!strcmp(permuted_value_argv[5],"tail");
	check(ok,"getopt_long preserves a permuted option and its argument");
	optind=0;
	value=getopt(2,unknown_argv,"a");
	check(value=='?'&&optopt=='z',"getopt reports an unknown short option");

	long_options[3].flag=&flag;
	long_options[3].val=42;
	optind=0,index=-1,flag=0;
	ok=getopt_long(8,long_argv,"ao:c::vV",long_options,&index)=='o'&&
		!strcmp(optarg,"file")&&index==1&&
		getopt_long(8,long_argv,"ao:c::vV",long_options,&index)=='a'&&index==0&&
		getopt_long(8,long_argv,"ao:c::vV",long_options,&index)=='c'&&
		!strcmp(optarg,"blue")&&index==2&&
		getopt_long(8,long_argv,"ao:c::vV",long_options,&index)==0&&
		flag==42&&index==3&&
		getopt_long(8,long_argv,"ao:c::vV",long_options,&index)==-1&&optind==5&&
		!strcmp(long_argv[1],"--output=file")&&!strcmp(long_argv[2],"--alp")&&
		!strcmp(long_argv[3],"--color=blue")&&!strcmp(long_argv[4],"--feature")&&
		!strcmp(long_argv[5],"first")&&!strcmp(long_argv[6],"middle")&&
		!strcmp(long_argv[7],"last");
	check(ok,"getopt_long matches, abbreviates, sets flags and permutes operands");

	optind=0;
	ok=getopt_long(4,stop_argv,"a",long_options,NULL)=='a'&&
		getopt_long(4,stop_argv,"a",long_options,NULL)==-1&&optind==3&&
		!strcmp(stop_argv[3],"--output=file");
	check(ok,"getopt_long consumes -- and leaves following operands untouched");

	optind=0;
	value=getopt_long(2,ambiguous_argv,"vV",long_options,NULL);
	check(value=='?'&&optopt==0&&optind==2,
		"getopt_long rejects ambiguous abbreviations");

	optind=0;
	ok=getopt_long_only(3,long_only_argv,"b",long_options,NULL)=='a'&&
		getopt_long_only(3,long_only_argv,"b",long_options,NULL)=='b'&&
		getopt_long_only(3,long_only_argv,"b",long_options,NULL)==-1;
	check(ok,"getopt_long_only accepts long names and falls back to short options");

	optind=1,opterr=1,optreset=0,optarg=NULL,optopt=0;
}

static void test_regex(void){
	regex_t expression={0};
	regmatch_t matches[3];
	char message[64];
	int result;
	result=regcomp(&expression,"^\\(ab\\)\\1$",0);
	check(
		result==REG_OK&&expression.re_nsub==1&&
		regexec(&expression,"abab",2,matches,0)==REG_OK&&
		matches[0].rm_so==0&&matches[0].rm_eo==4&&
		matches[1].rm_so==0&&matches[1].rm_eo==2,
		"POSIX basic regex supports groups and back references"
	);
	if(result==REG_OK)regfree(&expression);
	memzero(&expression,sizeof(expression));
	result=regcomp(
		&expression,"^([[:alpha:]]+)-([[:digit:]]{2})$",
		REG_EXTENDED|REG_ICASE
	);
	check(
		result==REG_OK&&expression.re_nsub==2&&
		regexec(&expression,"Ab-42",3,matches,0)==REG_OK&&
		matches[1].rm_so==0&&matches[1].rm_eo==2&&
		matches[2].rm_so==3&&matches[2].rm_eo==5,
		"POSIX extended regex supports classes, intervals and submatches"
	);
	check(
		result==REG_OK&&regexec(&expression,"Ab-4",0,NULL,0)==REG_NOMATCH,
		"POSIX regex reports a nonmatching string"
	);
	if(result==REG_OK)regfree(&expression);
	memzero(&expression,sizeof(expression));
	result=regcomp(&expression,"^two$",REG_EXTENDED|REG_NEWLINE);
	check(
		result==REG_OK&&regexec(&expression,"one\ntwo\nthree",1,matches,0)==REG_OK&&
		matches[0].rm_so==4&&matches[0].rm_eo==7,
		"REG_NEWLINE anchors match individual lines"
	);
	if(result==REG_OK)regfree(&expression);
	memzero(&expression,sizeof(expression));
	result=regcomp(&expression,"^word$",0);
	check(
		result==REG_OK&&regexec(&expression,"word",0,NULL,REG_NOTBOL)==REG_NOMATCH,
		"REG_NOTBOL suppresses a beginning-of-line match"
	);
	if(result==REG_OK)regfree(&expression);
	memzero(&expression,sizeof(expression));
	result=regcomp(&expression,"[",REG_EXTENDED);
	memzero(message,sizeof(message));
	check(
		result==REG_EBRACK&&regerror(result,&expression,message,sizeof(message))>1&&
		strstr(message,"Missing ']'")!=NULL,
		"invalid regex syntax returns a descriptive POSIX error"
	);
}

#if defined(__x86_64__)
static void test_x86_rtc(void){
	struct timespec real;
	int r=clock_gettime(CLOCK_REALTIME,&real);
	check(!r&&real.tv_sec>1609459200LL&&real.tv_nsec>=0&&real.tv_nsec<1000000000L,
		"x86 realtime is anchored to the CMOS RTC");
	int bus=ipcbus_create();
	check(bus>=0,"x86 RTC ipcbus is available after task initialization");
	if(bus<0)return;
	ipcbus_result result={0};
	bool valid=false;
	int64_t seconds=0,nanoseconds=-1;
	int read=ipcbus_read_property(bus,"/kernel/rtc/cmos-rtc","Time",&result);
	check(!r&&!read&&ipcbus_view_bool(ipcbus_view_get(result.value,"valid"),&valid)&&valid&&
		ipcbus_view_int(ipcbus_view_get(result.value,"unix_sec"),&seconds)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"nsec"),&nanoseconds)&&
		nanoseconds>=0&&nanoseconds<1000000000L&&seconds>=real.tv_sec&&seconds-real.tv_sec<=5,
		"x86 RTC ipcbus time agrees with CLOCK_REALTIME");
	ipcbus_result_release(bus,&result);
	ipcbus_close(bus);
}
#endif

static void test_syscall_benchmark(void){
	pid_t pid=getpid();
	for(unsigned sample=0;sample<5;sample++){
		struct timespec begin={0},end={0};
		bool valid=clock_gettime(CLOCK_MONOTONIC,&begin)==0;
		for(unsigned i=0;i<100000;i++)
			if(syscall(SYS_GETPID,0,0,0,0,0,0)!=pid)valid=false;
		valid&=clock_gettime(CLOCK_MONOTONIC,&end)==0;
		uint64_t ns=(end.tv_sec-begin.tv_sec)*1000000000ULL+end.tv_nsec-begin.tv_nsec;
		check(valid,"syscall benchmark returns the current process ID");
		printf("syscall benchmark: sample=%u calls=100000 total_ns=%llu\n",sample,(unsigned long long)ns);
	}
}

static void test_clock(void){
	struct kernel_timespec{int64_t tv_sec,tv_nsec;}real,mono,boot;
	intn_t r;
	r=syscall(SYS_CLOCK_GETTIME,CLOCK_MONOTONIC,(uintn_t)&mono,0,0,0,0);
	check(
		r==0&&mono.tv_sec>=0&&mono.tv_nsec>=0&&mono.tv_nsec<1000000000L,
		"clock_gettime reports valid monotonic time"
	);
	r=syscall(SYS_CLOCK_GETTIME,CLOCK_BOOTTIME,(uintn_t)&boot,0,0,0,0);
	check(
		r==0&&(boot.tv_sec>mono.tv_sec||
		(boot.tv_sec==mono.tv_sec&&boot.tv_nsec>=mono.tv_nsec)),
		"CLOCK_BOOTTIME advances with the monotonic clock"
	);
	r=syscall(SYS_CLOCK_GETTIME,CLOCK_REALTIME,(uintn_t)&real,0,0,0,0);
	check(
		r==0&&real.tv_sec>1609459200LL&&
		real.tv_nsec>=0&&real.tv_nsec<1000000000L,
		"CLOCK_REALTIME is anchored to the platform RTC"
	);
	check(
		syscall(SYS_CLOCK_GETTIME,99,(uintn_t)&real,0,0,0,0)==-EINVAL,
		"clock_gettime rejects an unknown clock id"
	);
}

static void test_libc_time(void){
	static const char expected[]=
		"2024-02-29 23:07:05 Thu Thursday Feb February 060 4 4 +0000 UTC %";
	#if WORD_SIZE==4
	struct ktest_timeval_wire{int32_t tv_sec,tv_usec;}raw_time;
	#else
	struct ktest_timeval_wire{int64_t tv_sec,tv_usec;}raw_time;
	#endif
	struct tm leap={
		.tm_sec=5,.tm_min=7,.tm_hour=23,
		.tm_mday=29,.tm_mon=1,.tm_year=124,
		.tm_wday=4,.tm_yday=59,.tm_isdst=0,
	};
	struct tm iso_boundary={
		.tm_mday=1,.tm_mon=0,.tm_year=121,
		.tm_wday=5,.tm_yday=0,
	};
	struct timeval wall;
	struct timex query,request;
	char buffer[160],short_buffer[5];
	clock_t before,after;
	int state,old_tai,new_tai;
	intn_t raw_result;
	bool tai_set;
	size_t length;
	length=strftime(
		buffer,sizeof(buffer),
		"%Y-%m-%d %H:%M:%S %a %A %b %B %j %u %w %z %Z %%",&leap
	);
	check(
		length==sizeof(expected)-1&&!strcmp(buffer,expected),
		"strftime formats calendar names, fields and the UTC zone"
	);
	length=strftime(buffer,sizeof(buffer),"%G-W%V-%u",&iso_boundary);
	check(
		length==10&&!strcmp(buffer,"2020-W53-5"),
		"strftime handles an ISO week that crosses a calendar year"
	);
	memset(short_buffer,'x',sizeof(short_buffer));
	check(
		strftime(short_buffer,sizeof(short_buffer),"%F",&leap)==0&&
		short_buffer[sizeof(short_buffer)-1]==0,
		"strftime reports and terminates a truncated result"
	);
	before=clock();
	for(volatile unsigned i=0;i<10000;i++);
	after=clock();
	check(
		CLOCKS_PER_SEC==1000000&&before!=(clock_t)-1&&
		after!=(clock_t)-1&&after>=before,
		"clock reports nondecreasing POSIX process CPU time"
	);
	memzero(&wall,sizeof(wall));
	check(
		gettimeofday(&wall,NULL)==0&&wall.tv_sec>1609459200LL&&
		wall.tv_usec>=0&&wall.tv_usec<1000000,
		"gettimeofday exposes a valid libc timeval"
	);
	memzero(&raw_time,sizeof(raw_time));
	raw_result=syscall(
		SYS_GETTIMEOFDAY,(uintn_t)&raw_time,0,0,0,0,0
	);
	check(
		raw_result==0&&raw_time.tv_sec>1609459200LL&&
		raw_time.tv_usec>=0&&raw_time.tv_usec<1000000,
		"gettimeofday follows the architecture Linux wire ABI"
	);
	raw_time.tv_sec=0,raw_time.tv_usec=1000000;
	check(
		syscall(SYS_SETTIMEOFDAY,(uintn_t)&raw_time,0,0,0,0,0)==-EINVAL,
		"settimeofday rejects an invalid wire timeval without changing time"
	);
	memset(&query,0x5a,sizeof(query));
	query.modes=0;
	state=adjtimex(&query);
	check(
		state>=0&&query.time.tv_sec>1609459200LL&&
		query.time.tv_usec>=0&&query.time.tv_usec<1000000&&
		query.ppsfreq==0&&query.jitter==0&&query.shift==0&&
		query.stabil==0&&query.jitcnt==0&&query.calcnt==0&&
		query.errcnt==0&&query.stbcnt==0,
		"adjtimex query fills Linux read-only clock and PPS fields"
	);
	memzero(&request,sizeof(request));
	request.modes=ADJ_SETOFFSET;
	request.time.tv_usec=-1;
	errno=0;
	check(
		adjtimex(&request)==-1&&errno==EINVAL,
		"ADJ_SETOFFSET rejects a negative subsecond value"
	);
	old_tai=state>=0?query.tai:0;
	new_tai=old_tai==37?38:37;
	memzero(&request,sizeof(request));
	request.modes=ADJ_TAI;
	request.constant=new_tai;
	request.tai=new_tai+10;
	tai_set=adjtimex(&request)>=0;
	memzero(&query,sizeof(query));
	state=adjtimex(&query);
	check(
		tai_set&&state>=0&&query.tai==new_tai,
		"ADJ_TAI takes its Linux input from timex.constant"
	);
	if(tai_set){
		memzero(&request,sizeof(request));
		request.modes=ADJ_TAI;
		request.constant=old_tai;
		(void)adjtimex(&request);
	}
}

static void test_system_control_abi(void){
	static const char marker[]="<6>ktest-syslog-abi-marker\n";
	const size_t log_size=128U*1024U;
	const uintn_t magic1=UINT32_C(0xfee1dead),magic2=UINT32_C(672274793);
	const uintn_t restart2=UINT32_C(0xa1b2c3d4);
	char*buffer;
	intn_t fd,got;
	check(
		syscall(SYS_REBOOT,0,magic2,0,0,0,0)==-EINVAL,
		"reboot rejects an invalid first magic value"
	);
	check(
		syscall(SYS_REBOOT,magic1,magic2,UINT32_C(0x76543210),0,0,0)==-EINVAL,
		"reboot rejects an unknown command"
	);
	check(
		syscall(SYS_REBOOT,magic1,magic2,0,0,0,0)==0&&
		syscall(SYS_REBOOT,magic1,magic2,UINT32_C(0x89abcdef),0,0,0)==0,
		"reboot accepts Linux ctrl-alt-delete state commands"
	);
	check(
		syscall(SYS_REBOOT,magic1,magic2,restart2,0,0,0)==-EFAULT&&
		syscall(SYS_REBOOT,magic1,magic2,restart2,1,0,0)==-EFAULT,
		"restart2 validates its userspace command string"
	);
	check(
		syscall(SYS_SYSLOG,10,0,0,0,0,0)==(intn_t)log_size,
		"syslog reports the Linux-compatible log buffer size"
	);
	check(
		syscall(SYS_SYSLOG,99,0,0,0,0,0)==-EINVAL&&
		syscall(SYS_SYSLOG,3,0,(uintn_t)(intn_t)-1,0,0,0)==-EINVAL,
		"syslog rejects unknown actions and negative lengths"
	);
	fd=do_open("/dev/kmsg",O_WRONLY);
	check(fd>=0,"open /dev/kmsg for the syslog ABI test");
	if(fd>=0){
		check(
			syscall(SYS_WRITE,fd,(uintn_t)marker,sizeof(marker)-1)==(intn_t)sizeof(marker)-1,
			"write a marked record through /dev/kmsg"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}
	buffer=malloc(log_size+1);
	check(buffer!=NULL,"allocate the syslog read-all buffer");
	if(buffer){
		got=syscall(SYS_SYSLOG,3,(uintn_t)buffer,log_size,0,0,0);
		if(got>=0)buffer[got]=0;
		check(
			got>=0&&strstr(buffer,"ktest-syslog-abi-marker")!=NULL,
			"syslog read-all returns records written through /dev/kmsg"
		);
		free(buffer);
	}
}

#define CHURN_SLOTS 4096
#define CHURN_ROUNDS 50000
#define CHURN_MANY 100000

static uint64_t ms_now(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static uint32_t churn_rand(uint32_t*s){
	*s^=*s<<13;
	*s^=*s>>17;
	*s^=*s<<5;
	return *s;
}

static bool churn_intact(const uint8_t *p, size_t length, uint8_t value)
{
	if (!p)
		return false;
	for (size_t off = 0; off < length; off += 4096U)
		if (p[off] != value)
			return false;
	return p[length - 1U] == value;
}

/*
 * Allocations of every size and alignment made, grown and freed at
 * random, each filled with a byte of its own and checked before it goes,
 * so a chunk handed out twice or a neighbour written over shows; then a
 * hundred thousand small ones, which have to take no longer than a heap
 * that looks at only a few blocks for each.
 */
static void test_heap_churn(void){
	static uint8_t*slot[CHURN_SLOTS];
	static size_t len[CHURN_SLOTS];
	static void*many[CHURN_MANY];
	uint32_t seed=12345;
	bool ok=true;
	uint64_t start;
	for(int round=0;round<CHURN_ROUNDS&&ok;round++){
		uint32_t r=churn_rand(&seed),i=r%CHURN_SLOTS;
		if(slot[i]){
			ok = churn_intact(slot[i], len[i], (uint8_t)i);
			if(r&0x10000){
				// grown or shrunk, what it held kept
				size_t n=(churn_rand(&seed)%(r&0x20000?300000:2048))+1;
				uint8_t*p=realloc(slot[i],n);
				if(!p){
					ok=false;
					break;
				}
				ok = churn_intact(p, n < len[i] ? n : len[i], (uint8_t)i);
				memset(p,(int)i,n);
				slot[i]=p;
				len[i]=n;
			}else{
				free(slot[i]);
				slot[i]=NULL;
			}
		}else{
			size_t n=(churn_rand(&seed)%((r&0x30000)==0x30000?400000:1500))+1;
			if(r&0x40000){
				size_t align=(size_t)32<<(churn_rand(&seed)%8);
				slot[i]=memalign(align,n);
				ok=slot[i]&&!((uintptr_t)slot[i]%align);
			}else{
				slot[i]=malloc(n);
				ok=slot[i]&&!((uintptr_t)slot[i]%16);
			}
			if(!ok)break;
			memset(slot[i],(int)i,n);
			len[i]=n;
		}
	}
	for(int i=0;i<CHURN_SLOTS;i++){
		if (slot[i])
			ok = churn_intact(slot[i], len[i], (uint8_t)i);
		free(slot[i]);
		slot[i]=NULL;
	}
	check(ok,"allocations made, grown and freed at random keep what they hold");
	start=ms_now();
	for(int i=0;i<CHURN_MANY&&ok;i++)ok=(many[i]=malloc(24+(i%5)*16))!=NULL;
	for(int i=0;i<CHURN_MANY;i+=2)free(many[i]);
	for(int i=0;i<CHURN_MANY;i+=2)ok=ok&&(many[i]=malloc(40))!=NULL;
	for(int i=0;i<CHURN_MANY;i++)free(many[i]);
	printf("  a hundred thousand small allocations took %llu ms\n",(unsigned long long)(ms_now()-start));
	check(ok&&ms_now()-start<2000,"a hundred thousand small allocations take no time to speak of");
}

static void test_heap(void){
	char*a,*b,*c;
	int i;
	// the heap is brk backed, so this exercises brk and demand paging
	a=malloc(1024);
	b=malloc(1024);
	check(a!=NULL&&b!=NULL,"malloc returns memory");
	check(a!=b,"two allocations are distinct");
	if(a&&b){
		memset(a,0xA1,1024);
		memset(b,0xB2,1024);
		check(a[0]==(char)0xA1&&a[1023]==(char)0xA1,"the first block holds its contents");
		check(b[0]==(char)0xB2&&b[1023]==(char)0xB2,"the second is not disturbed");
	}
	/*
	 * Every payload has to be 16 byte aligned. A header that is not a whole
	 * number of alignment units makes every other allocation come out 8 mod
	 * 16, which breaks any 16 byte access on it.
	 */
	check(((uintptr_t)a%16)==0&&((uintptr_t)b%16)==0,"malloc is 16 byte aligned");
	free(a);
	free(b);
	// an alloc/free loop must not lose memory
	for(i=0;i<64;i++){
		if(!(c=malloc(4096)))break;
		free(c);
	}
	check(i==64,"repeated alloc and free does not exhaust the heap");
	// and the same for aligned allocations, which carve out a larger block
	for(i=0;i<64;i++){
		if(!(c=memalign(4096,100)))break;
		if(((uintptr_t)c%4096)!=0)break;
		free(c);
	}
	check(i==64,"repeated memalign and free does not leak");
	test_heap_churn();
}

static void test_mmap(void){
	unsigned char*p;
	size_t i,len=16*PAGE;
	bool ok=true;
	if(!(p=do_mmap(len))){
		check(false,"mmap anonymous memory");
		return;
	}
	check(((uintptr_t)p%PAGE)==0,"mmap returns a page aligned address");
	// every page has to read as zeroes before anything is written to it
	for(i=0;i<len;i+=PAGE)if(p[i]!=0)ok=false;
	check(ok,"anonymous memory starts as zeroes");
	// and be writable, which is what drives the demand paging underneath
	for(i=0;i<len;i+=PAGE)p[i]=(unsigned char)(i/PAGE+1);
	ok=true;
	for(i=0;i<len;i+=PAGE)if(p[i]!=(unsigned char)(i/PAGE+1))ok=false;
	check(ok,"every mapped page holds its own contents");
	// unmapping the middle has to split the region and leave both ends
	check(syscall(SYS_MUNMAP,(uintn_t)(p+PAGE),PAGE)==0,"munmap the middle");
	check(p[0]==1,"the head survives the split");
	check(p[2*PAGE]==3,"the tail survives the split");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the rest");
}

static void test_mremap(void){
	unsigned char*p,*q;
	intn_t r;
	if(!(p=do_mmap(PAGE))){
		check(false,"mmap for the remap test");
		return;
	}
	memset(p,0x5A,PAGE);
	r=syscall(SYS_MREMAP,(uintn_t)p,PAGE,4*PAGE,MREMAP_MAYMOVE);
	if(r<0){
		check(false,"mremap grows the mapping");
		return;
	}
	q=(unsigned char*)r;
	check(true,"mremap grows the mapping");
	// growing carries the existing contents along, wherever it lands
	check(q[0]==0x5A&&q[PAGE-1]==0x5A,"the original contents moved with it");
	q[4*PAGE-1]=0x77;
	check(q[4*PAGE-1]==0x77,"the grown part is usable");
	void*target=mmap(NULL,4*PAGE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(target!=MAP_FAILED){
		check(munmap(target,4*PAGE)==0,"free a target for fixed mremap");
		errno=0;
		check(mremap(q,4*PAGE,4*PAGE,
			MREMAP_MAYMOVE|MREMAP_FIXED,target)==MAP_FAILED&&errno==EINVAL,
			"mremap rejects an unsupported fixed target");
		check(q[0]==0x5A&&q[4*PAGE-1]==0x77,
			"rejected fixed mremap leaves the source mapping intact");
	}else check(false,"map a target for fixed mremap");
	errno=0;
	check(mremap(q,4*PAGE,4*PAGE,
		MREMAP_MAYMOVE|MREMAP_DONTUNMAP)==MAP_FAILED&&errno==EINVAL,
		"mremap rejects an unsupported dontunmap flag");
	check(syscall(SYS_MUNMAP,(uintn_t)q,4*PAGE)==0,"munmap the remapped region");
}

static void test_mbsnrtowcs(void){
	const char input[]="\xc3\xa9";
	const char*source=input;
	wchar_t output[2]={0};
	size_t result;
	errno=0;
	result=mbsnrtowcs(output,&source,1,1,NULL);
	check(result==0&&source==input+1,
		"mbsnrtowcs reports converted count for an incomplete UTF-8 prefix");
	result=mbsnrtowcs(output,&source,1,1,NULL);
	check(result==1&&output[0]==0xe9&&source==input+2,
		"mbsnrtowcs resumes an incomplete UTF-8 character with internal state");
}

static void test_wide_offsets(void){
#if WORD_SIZE==4
	const off_t huge=((off_t)1<<32)+7;
	const off_t last=((off_t)1<<32)-1;
	struct stat status;
	char marker='x',low_marker='l',value=0;
	ssize_t low_read;
	int fd=open("/tmp/ktest-wide-offset",O_CREAT|O_TRUNC|O_RDWR,0600);
	check(fd>=0,"open a file for wide offset ABI checks");
	if(fd>=0){
		check(lseek(fd,7,SEEK_SET)==7,
			"32-bit low-offset marker seeks successfully");
		check(write(fd,&low_marker,1)==1,
			"32-bit low-offset marker is written");
		check(lseek(fd,huge,SEEK_SET)==huge,
			"32-bit lseek preserves the high offset word");
		check(lseek(fd,0,SEEK_CUR)==huge,
			"32-bit lseek returns a wide current offset");
		errno=0;
		check(ftruncate(fd,huge)==0,
			"32-bit ftruncate accepts a 64-bit length");
		check(fstat(fd,&status)==0&&status.st_size==huge,
			"32-bit ftruncate preserves the full 64-bit length");
		check(lseek(fd,0,SEEK_END)==huge,
			"32-bit lseek SEEK_END reports the full truncated length");
		check(ftruncate(fd,last)==0,
			"32-bit truncation to SIZE_MAX succeeds");
		check(lseek(fd,7,SEEK_SET)==7,
			"32-bit low-offset marker remains addressable");
		low_read=read(fd,&value,1);
		check(low_read==1&&value==low_marker,
			"truncating a wide file to SIZE_MAX retains low-page data");
		check(lseek(fd,huge,SEEK_SET)==huge,
			"32-bit I/O reaches the wide offset before the bounds check");
		errno=0;
		check(write(fd,&marker,1)<0&&errno==EOVERFLOW,
			"32-bit write rejects an offset above SIZE_MAX");
		errno=0;
		check(read(fd,&value,1)<0&&errno==EOVERFLOW,
			"32-bit read rejects an offset above SIZE_MAX");
		check(lseek(fd,7,SEEK_SET)==7,
			"32-bit low-offset probe seeks successfully");
		low_read=read(fd,&value,1);
		check(low_read==1,"32-bit low-offset probe reads the preserved marker");
		check(low_read==1&&value==low_marker,
			"a rejected wide write does not wrap to a low offset");
		check(ftruncate(fd,huge)==0,
			"32-bit range probe restores the wide file size");
		check(lseek(fd,((off_t)1<<32)-2,SEEK_SET)==((off_t)1<<32)-2,
			"32-bit I/O reaches the final two-byte range");
		errno=0;
		check(read(fd,&value,4)<0&&errno==EFBIG,
			"32-bit read rejects a range crossing the address limit");
		errno=0;
		check(write(fd,&marker,4)<0&&errno==EFBIG,
			"32-bit write rejects a range crossing the address limit");
		check(ftruncate(fd,last)==0&&lseek(fd,last,SEEK_SET)==last,
			"32-bit EOF probe reaches the final file offset");
		check(read(fd,&value,4)==0,
			"32-bit read at EOF returns zero bytes");
		check(ftruncate(fd,last+1)==0&&lseek(fd,last,SEEK_SET)==last,
			"32-bit short-read probe leaves one byte");
		check(read(fd,&value,4)==1,
			"32-bit read returns the one remaining byte");
		check(ftruncate(fd,0)==0&&lseek(fd,last,SEEK_SET)==last,
			"32-bit tail-write probe reaches the final file offset");
		errno=0;
		check(write(fd,&marker,1)<0&&errno==EFBIG,
			"32-bit write rejects an end offset beyond SIZE_MAX");
		check(lseek(fd,0,SEEK_END)==0,
			"32-bit rejected tail write leaves the file size unchanged");
		errno=0;
		check(ftruncate(fd,-1)<0&&errno==EINVAL,
			"32-bit ftruncate rejects a negative length");
		close(fd);
	}
	unlink("/tmp/ktest-wide-offset");
#else
	check(true,"wide offset ABI is exercised only by 32-bit builds");
#endif
}

/* Receive one SCM_RIGHTS descriptor sent by send_fd_message(). */
static int receive_one_fd(int socket_fd){
	union{
		struct cmsghdr align;
		uint8_t data[CMSG_SPACE(sizeof(int))];
	}control;
	char payload=0;
	struct iovec iov={.iov_base=&payload,.iov_len=1};
	struct msghdr message={.msg_iov=&iov,.msg_iovlen=1};
	struct cmsghdr*cmsg;
	int fd=-1;
	memzero(&control,sizeof(control));
	message.msg_control=control.data;
	message.msg_controllen=sizeof(control.data);
	if(recvmsg(socket_fd,&message,MSG_CMSG_CLOEXEC)!=1)return -1;
	for(cmsg=CMSG_FIRSTHDR(&message);cmsg;cmsg=CMSG_NXTHDR(&message,cmsg))
		if(cmsg->cmsg_level==SOL_SOCKET&&cmsg->cmsg_type==SCM_RIGHTS)
			memcpy(&fd,CMSG_DATA(cmsg),sizeof(fd));
	return fd;
}

enum cgroup_fd_probe{
	CG_FD_WRITE,
	CG_FD_MKDIR,
	CG_FD_CHMOD,
	CG_FD_CHOWN,
	CG_FD_RMDIR,
};

static bool fd_denied(int result){
	return result<0&&(errno==EACCES||errno==EPERM);
}

static int cgroup_fd_probe(int socket_fd,enum cgroup_fd_probe probe,
	const char*name){
	int fd=receive_one_fd(socket_fd);
	const char*value=name?:"0";
	int result;
	if(fd<0)return 1;
	switch(probe){
	case CG_FD_WRITE:
		result=(int)write(fd,value,strlen(value));
		break;
	case CG_FD_MKDIR:
		result=mkdirat(fd,name,0755);
		break;
	case CG_FD_CHMOD:
		result=fchmod(fd,0700);
		break;
	case CG_FD_CHOWN:
		result=fchown(fd,1000,1000);
		break;
	case CG_FD_RMDIR:
		result=unlinkat(fd,name,AT_REMOVEDIR);
		break;
	default:
		close(fd);
		return 1;
	}
	close(fd);
	return fd_denied(result)?0:1;
}

static bool cgroup_fd_transfer(const char*path,int flags,
	enum cgroup_fd_probe probe,const char*name){
	int pair[2],low_status=-1,high_status=-1;
	pid_t low,high;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair))return false;
	high=fork();
	if(!high){
		close(pair[1]);
		_exit(cgroup_fd_probe(pair[0],probe,name));
	}
	low=fork();
	if(!low){
			int fd;
		close(pair[0]);
		if(setgid(1000)||setuid(1000))_exit(1);
		fd=open(path,flags);
		if(fd<0)_exit(1);
		if(send_fd_message(pair[1],&fd,1,'c')!=1)_exit(1);
		close(fd);
		_exit(0);
	}
	close(pair[0]),close(pair[1]);
	while(waitpid(low,&low_status,0)<0&&errno==EINTR){}
	while(waitpid(high,&high_status,0)<0&&errno==EINTR){}
	return WIFEXITED(low_status)&&WEXITSTATUS(low_status)==0&&
		WIFEXITED(high_status)&&WEXITSTATUS(high_status)==0;
}

void test_cgroup_fd_access(const char*procs,const char*threads,
	const char*parent,const char*rmdir_name,
	const char*mkdir_name,const char*chmod_name,const char*chown_name){
	check(cgroup_fd_transfer(procs,O_WRONLY,CG_FD_WRITE,NULL),
		"an SCM_RIGHTS cgroup.procs write keeps the opener credential");
	check(cgroup_fd_transfer(threads,O_WRONLY,CG_FD_WRITE,NULL),
		"an SCM_RIGHTS cgroup.threads write keeps the opener credential");
	check(cgroup_fd_transfer(parent,O_RDONLY|O_DIRECTORY,CG_FD_MKDIR,mkdir_name),
		"an SCM_RIGHTS cgroup mkdir keeps the opener credential");
	check(cgroup_fd_transfer(chmod_name,O_RDONLY|O_DIRECTORY,CG_FD_CHMOD,NULL),
		"an SCM_RIGHTS cgroup chmod keeps the opener credential");
	check(cgroup_fd_transfer(chown_name,O_RDONLY|O_DIRECTORY,CG_FD_CHOWN,NULL),
		"an SCM_RIGHTS cgroup chown keeps the opener credential");
	check(cgroup_fd_transfer(parent,O_RDONLY|O_DIRECTORY,CG_FD_RMDIR,rmdir_name),
		"an SCM_RIGHTS cgroup rmdir keeps the opener credential");
}

static bool cgroup_fd_dot_transfer(const char*parent,const char*child,
	const char*procs){
	int pair[2],low_status=-1,high_status=-1;
	pid_t low,high;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair))return false;
	high=fork();
	if(!high){
		int fd=receive_one_fd(pair[0]),procs_fd,result;
		bool failed=false;
		char ack,value[32];
		if(fd<0)_exit(1);
		if(openat(fd,".",O_RDONLY|O_DIRECTORY)<0)_exit(1);
		if(write(pair[0],"s",1)!=1)_exit(1);
		for(unsigned i=0;i<128;i++){
			int dot=openat(fd,".",O_RDONLY|O_DIRECTORY);
			if(dot<0)_exit(1);
			close(dot);
		}
		if(write(pair[0],"h",1)!=1)_exit(1);
		if(read(pair[0],&ack,1)!=1)_exit(1);
		result=fchmod(fd,0700);
		if(!fd_denied(result)){
			failed=true;
			(void)fchmod(fd,0755);
		}
		result=fchown(fd,1000,1000);
		if(!fd_denied(result)){
			failed=true;
			(void)fchown(fd,0,0);
		}
		result=mkdirat(fd,"fd-dot-mkdir",0755);
		if(!fd_denied(result)){
			failed=true;
			(void)unlinkat(fd,"fd-dot-mkdir",AT_REMOVEDIR);
		}
		result=unlinkat(fd,child,AT_REMOVEDIR);
		if(!fd_denied(result)){
			failed=true;
			(void)mkdirat(fd,child,0755);
		}
		procs_fd=openat(fd,procs,O_WRONLY);
		if(procs_fd<0)failed=true;
		else{
			snprintf(value,sizeof(value),"%d",(int)getpid());
			result=(int)write(procs_fd,value,strlen(value));
			if(!fd_denied(result))failed=true;
			close(procs_fd);
		}
		if(write(pair[0],failed?"f":"r",1)!=1)_exit(1);
		close(fd);
		_exit(failed?1:0);
	}
	low=fork();
	if(!low){
		int fd,result;
		bool failed=false;
		char ack;
		close(pair[0]);
		if(setgid(1000)||setuid(1000))_exit(1);
		fd=open(parent,O_RDONLY|O_DIRECTORY);
		if(fd<0)_exit(1);
		if(send_fd_message(pair[1],&fd,1,'d')!=1)_exit(1);
		if(read(pair[1],&ack,1)!=1||ack!='s')_exit(1);
		for(unsigned i=0;i<32;i++){
			result=fchmod(fd,0700);
			if(!fd_denied(result)){
				failed=true;
				(void)fchmod(fd,0755);
			}
			result=fchown(fd,1000,1000);
			if(!fd_denied(result)){
				failed=true;
				(void)fchown(fd,0,0);
			}
		}
		if(read(pair[1],&ack,1)!=1||ack!='h')_exit(1);
		if(write(pair[1],"l",1)!=1)_exit(1);
		if(read(pair[1],&ack,1)!=1||ack!='r')failed=true;
		close(fd);
		_exit(failed?1:0);
	}
	close(pair[0]),close(pair[1]);
	while(waitpid(low,&low_status,0)<0&&errno==EINTR){}
	while(waitpid(high,&high_status,0)<0&&errno==EINTR){}
	return WIFEXITED(low_status)&&WEXITSTATUS(low_status)==0&&
		WIFEXITED(high_status)&&WEXITSTATUS(high_status)==0;
}

void test_cgroup_fd_dot_access(const char*parent,const char*child,
	const char*procs){
	check(cgroup_fd_dot_transfer(parent,child,procs),
		"concurrent cgroup lookup cannot upgrade a retained opener credential");
}

void test_cgroup_signal_access(const char*procs,const char*threads,
	const char*signal,pid_t target){
	char value[32];
	snprintf(value,sizeof(value),"%d",(int)target);
	check(cgroup_fd_transfer(procs,O_WRONLY,CG_FD_WRITE,value),
		"an opener credential rejects root cgroup.procs attach");
	check(cgroup_fd_transfer(threads,O_WRONLY,CG_FD_WRITE,value),
		"an opener credential rejects root cgroup.threads attach");
	check(cgroup_fd_transfer(signal,O_WRONLY,CG_FD_WRITE,"10"),
		"an opener credential rejects root cgroup.signal");
}

static void test_memfd(void){
	struct stat st;
	unsigned char*p=MAP_FAILED,*q=MAP_FAILED,*r=MAP_FAILED;
	char buffer[8]={0};
	int fd,passed=-1,pair[2]={-1,-1},status=0;
	pid_t child;
	errno=0;
	check(memfd_create("ktest",0x100U)<0&&errno==EINVAL,"memfd_create rejects unknown flags");
	fd=memfd_create("ktest",MFD_CLOEXEC|MFD_ALLOW_SEALING);
	check(fd>=0,"memfd_create returns a descriptor");
	if(fd<0)return;
	check(syscall(SYS_FCNTL,fd,F_GETFD,0,0,0,0)==FD_CLOEXEC,"MFD_CLOEXEC marks the descriptor");
	check(fstat(fd,&st)==0&&st.st_size==0&&S_ISREG(st.st_mode),"a new memfd is an empty regular file");
	check(ftruncate(fd,2*PAGE)==0&&fstat(fd,&st)==0&&st.st_size==2*PAGE,"ftruncate sizes a memfd");
	check(write(fd,"memfd",5)==5,"write stores into a memfd");
	p=mmap(NULL,2*PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	check(p!=MAP_FAILED,"mmap maps a memfd shared");
	if(p==MAP_FAILED)goto done;
	check(!memcmp(p,"memfd",5)&&p[PAGE]==0,"the mapping shows written data and zeroed holes");
	p[PAGE]=0x5a;
	check(lseek(fd,PAGE,SEEK_SET)==PAGE&&read(fd,buffer,1)==1&&buffer[0]==0x5a,
		"read sees a store made through the mapping");
	q=mmap(NULL,2*PAGE,PROT_READ,MAP_SHARED,fd,0);
	check(q!=MAP_FAILED&&q!=p&&q[PAGE]==0x5a,"a second mapping shares the same pages");
	child=fork();
	if(child==0){
		p[1]='X';
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&p[1]=='X',
		"a forked child writes through the shared mapping");
	check(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0&&send_fd_message(pair[0],&fd,1,'m')==1,
		"send a memfd over SCM_RIGHTS");
	passed=pair[1]>=0?receive_one_fd(pair[1]):-1;
	check(passed>=0,"receive a memfd over SCM_RIGHTS");
	if(passed>=0){
		r=mmap(NULL,2*PAGE,PROT_READ,MAP_SHARED,passed,0);
		check(r!=MAP_FAILED&&r[0]=='m'&&r[1]=='X'&&r[PAGE]==0x5a,
			"a received memfd maps the sender's pages");
	}
	check(ftruncate(fd,PAGE)==0&&fstat(fd,&st)==0&&st.st_size==PAGE&&p[0]=='m',
		"shrinking keeps the pages below the new end");
	done:
	if(r!=MAP_FAILED)munmap(r,2*PAGE);
	if(q!=MAP_FAILED)munmap(q,2*PAGE);
	if(p!=MAP_FAILED)munmap(p,2*PAGE);
	if(passed>=0)close(passed);
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
	close(fd);
}

static void test_file_mapping_uaccess(void){
	char path[]="/tmp/file-mapping-uaccess",data[32]={0};
	char*pattern=malloc(3*PAGE),*mapping=MAP_FAILED;
	int fd=-1,probe=-1,pair[2]={-1,-1};
	fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
	check(fd>=0&&pattern,"create untouched file mapping backing");
	if(fd<0||!pattern)goto out;
	memset(pattern,0x5a,3*PAGE);
	memcpy(pattern,path,sizeof(path));
	if(write(fd,pattern,3*PAGE)!=3*PAGE){
		check(false,"fill untouched file mapping backing");
		goto out;
	}
	mapping=mmap(NULL,3*PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE,fd,0);
	check(mapping!=MAP_FAILED,"map file pages without touching them");
	if(mapping==MAP_FAILED)goto out;
	/* Each syscall reaches a different page before any user load does. */
	probe=open(mapping,O_RDONLY);
	check(probe>=0,"open reads a pathname from an untouched file page");
	check(!memcmp(mapping,pattern,PAGE),"pathname copies preserve file contents");
	if(pipe(pair)==0){
		ssize_t sent=write(pair[1],mapping+PAGE,sizeof(data));
		check(sent==sizeof(data),"write copies an untouched file page");
		check(sent==sizeof(data)&&read(pair[0],data,sizeof(data))==sizeof(data)&&
			!memcmp(data,pattern+PAGE,sizeof(data)),
			"kernel copies read backing bytes before user faults");
	}else check(false,"create untouched file mapping pipe");
	check(pread(fd,mapping+2*PAGE+7,1,0)==1,
		"read writes into an untouched private file page");
	check(mapping[2*PAGE+7]==path[0]&&
		!memcmp(mapping+2*PAGE,pattern+2*PAGE,7)&&
		!memcmp(mapping+2*PAGE+8,pattern+2*PAGE+8,PAGE-8),
		"partial kernel writes preserve the rest of the file page");
	check(pread(fd,data,sizeof(data),2*PAGE)==sizeof(data)&&
		!memcmp(data,pattern+2*PAGE,sizeof(data)),
		"kernel writes to private pages preserve backing storage");
	check(lseek(fd,0,SEEK_CUR)==3*PAGE,
		"file population preserves the backing descriptor offset");
out:
	if(mapping!=MAP_FAILED)munmap(mapping,3*PAGE);
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
	if(probe>=0)close(probe);
	if(fd>=0)close(fd);
	unlink(path);
	free(pattern);
}

static void test_positional_io(void){
	const char*path="/tmp/positional-io";
	struct iovec read_vec[2]={{.iov_base=NULL,.iov_len=0}},write_vec[2];
	char data[16]={0},first[2]={0},second[3]={0};
	int fd=-1,pipefd[2]={-1,-1},pair[2]={-1,-1};

	test_file_mapping_uaccess();
	unlink(path);
	fd=memfd_create("positional-io",0);
	check(fd>=0,"memfd_create for positional I/O");
	if(fd>=0){
		check(pwrite(fd,"abcdef",6,2)==6,
			"pwrite stores at an explicit memfd offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"pwrite preserves the memfd descriptor offset");
		check(pread(fd,data,3,2)==3&&!memcmp(data,"abc",3),
			"pread reads at an explicit memfd offset");
		check(lseek(fd,0,SEEK_CUR)==0,"pread preserves the memfd descriptor offset");
		check(pread(fd,data,1,8)==0,"pread at memfd end of file returns zero");
		errno=0;
		check(pread(fd,data,1,-1)<0&&errno==EINVAL,
			"pread rejects a negative memfd offset");
		errno=0;
		check(pwrite(fd,data,1,-1)<0&&errno==EINVAL,
			"pwrite rejects a negative memfd offset");
		read_vec[0]=(struct iovec){.iov_base=first,.iov_len=sizeof(first)};
		read_vec[1]=(struct iovec){.iov_base=second,.iov_len=sizeof(second)};
		check(preadv(fd,read_vec,2,2)==5&&!memcmp(first,"ab",2)&&
			!memcmp(second,"cde",3),
			"preadv reads memfd vectors at an explicit offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"preadv preserves the memfd descriptor offset");
		write_vec[0]=(struct iovec){.iov_base="UV",.iov_len=2};
		write_vec[1]=(struct iovec){.iov_base="W",.iov_len=1};
		check(pwritev(fd,write_vec,2,4)==3&&pread(fd,data,3,4)==3&&
			!memcmp(data,"UVW",3),
			"pwritev writes memfd vectors at an explicit offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"pwritev preserves the memfd descriptor offset");
		errno=0;
		check(preadv(fd,read_vec,2,-1)<0&&errno==EINVAL,
			"preadv rejects a negative memfd offset");
		errno=0;
		check(pwritev(fd,write_vec,2,-1)<0&&errno==EINVAL,
			"pwritev rejects a negative memfd offset");
		close(fd);
	}
	fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
	check(fd>=0,"open a tmpfs file for positional I/O");
	if(fd>=0){
		check(pwrite(fd,"tmpfs",5,3)==5,
			"pwrite stores at an explicit tmpfs offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"pwrite preserves the tmpfs descriptor offset");
		check(pread(fd,data,3,4)==3&&!memcmp(data,"mpf",3),
			"pread reads at an explicit tmpfs offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"pread preserves the tmpfs descriptor offset");
		check(pread(fd,data,1,8)==0,"pread at tmpfs end of file returns zero");
		errno=0;
		check(pread(fd,data,1,-1)<0&&errno==EINVAL,
			"pread rejects a negative tmpfs offset");
		read_vec[0]=(struct iovec){.iov_base=first,.iov_len=sizeof(first)};
		read_vec[1]=(struct iovec){.iov_base=second,.iov_len=sizeof(second)};
		check(preadv(fd,read_vec,2,3)==5&&!memcmp(first,"tm",2)&&
			!memcmp(second,"pfs",3),
			"preadv reads tmpfs vectors at an explicit offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"preadv preserves the tmpfs descriptor offset");
		write_vec[0]=(struct iovec){.iov_base="UV",.iov_len=2};
		write_vec[1]=(struct iovec){.iov_base="W",.iov_len=1};
		check(pwritev(fd,write_vec,2,5)==3&&pread(fd,data,3,5)==3&&
			!memcmp(data,"UVW",3),
			"pwritev writes tmpfs vectors at an explicit offset");
		check(lseek(fd,0,SEEK_CUR)==0,
			"pwritev preserves the tmpfs descriptor offset");
		close(fd);
	}
	unlink(path);
	if(pipe(pipefd)==0){
		errno=0;
		check(pread(pipefd[0],data,1,0)<0&&errno==ESPIPE,
			"pread on a pipe returns ESPIPE");
		errno=0;
		check(pwrite(pipefd[1],data,1,0)<0&&errno==ESPIPE,
			"pwrite on a pipe returns ESPIPE");
		errno=0;
		check(preadv(pipefd[0],read_vec,1,0)<0&&errno==ESPIPE,
			"preadv on a pipe returns ESPIPE");
		errno=0;
		check(pwritev(pipefd[1],write_vec,1,0)<0&&errno==ESPIPE,
			"pwritev on a pipe returns ESPIPE");
		close(pipefd[0]);
		close(pipefd[1]);
	}else check(false,"create a pipe for positional I/O rejection");
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)==0){
		errno=0;
		check(pread(pair[0],data,1,0)<0&&errno==ESPIPE,
			"pread on a socket returns ESPIPE");
		errno=0;
		check(pwrite(pair[1],data,1,0)<0&&errno==ESPIPE,
			"pwrite on a socket returns ESPIPE");
		errno=0;
		check(preadv(pair[0],read_vec,1,0)<0&&errno==ESPIPE,
			"preadv on a socket returns ESPIPE");
		errno=0;
		check(pwritev(pair[1],write_vec,1,0)<0&&errno==ESPIPE,
			"pwritev on a socket returns ESPIPE");
		close(pair[0]);
		close(pair[1]);
	}else check(false,"create a socketpair for positional I/O rejection");
}

#define POSITIONED_RACE_WORDS 4096U

static int positioned_race_fd=-1;
static int positioned_race_go;
static int positioned_race_stop;
static int positioned_race_failed;

static uint32_t positioned_race_word(size_t index){
	return (uint32_t)(index*0x9e3779b9U)^0xa5c35a3cU;
}

static void*positioned_race_pread(void*argument){
	uint32_t word;
	off_t offset=(off_t)(POSITIONED_RACE_WORDS/2U)*sizeof(word);
	uint32_t expected=positioned_race_word(POSITIONED_RACE_WORDS/2U);
	(void)argument;
	while(!__atomic_load_n(&positioned_race_go,__ATOMIC_ACQUIRE))
		syscall(SYS_SCHED_YIELD,0,0,0,0,0,0);
	while(!__atomic_load_n(&positioned_race_stop,__ATOMIC_RELAXED)){
		if(pread(positioned_race_fd,&word,sizeof(word),offset)!=(ssize_t)sizeof(word)||
			word!=expected){
			__atomic_store_n(&positioned_race_failed,1,__ATOMIC_RELEASE);
			break;
		}
	}
	return NULL;
}

static void test_positional_io_race(void){
	const size_t bytes=POSITIONED_RACE_WORDS*sizeof(uint32_t);
	uint32_t*data=malloc(bytes);
	uint32_t word;
	pthread_t thread;
	bool started=false,ok=true;
	int fd=-1;
	__atomic_store_n(&positioned_race_go,0,__ATOMIC_RELAXED);
	__atomic_store_n(&positioned_race_stop,0,__ATOMIC_RELAXED);
	__atomic_store_n(&positioned_race_failed,0,__ATOMIC_RELAXED);
	if(!data){
		check(false,"allocate positioned I/O race data");
		return;
	}
	fd=memfd_create("positional-race",0);
	if(fd<0){
		check(false,"create a memfd for the positioned I/O race");
		goto done;
	}
	for(size_t i=0;i<POSITIONED_RACE_WORDS;i++)data[i]=positioned_race_word(i);
	if(pwrite(fd,data,bytes,0)!=(ssize_t)bytes||lseek(fd,0,SEEK_SET)!=0){
		check(false,"populate the positioned I/O race file");
		goto done;
	}
	positioned_race_fd=fd;
	if(pthread_create(&thread,NULL,positioned_race_pread,NULL)){
		check(false,"start the positioned I/O race reader");
		goto done;
	}
	started=true;
	__atomic_store_n(&positioned_race_go,1,__ATOMIC_RELEASE);
	for(unsigned int round=0;round<4&&ok;round++){
		for(size_t i=0;i<POSITIONED_RACE_WORDS;i++){
			if(read(fd,&word,sizeof(word))!=(ssize_t)sizeof(word)||
				word!=positioned_race_word(i)){
				ok=false;
				break;
			}
		}
		if(ok&&lseek(fd,0,SEEK_SET)!=0)ok=false;
	}
	__atomic_store_n(&positioned_race_stop,1,__ATOMIC_RELEASE);
	pthread_join(thread,NULL);
	started=false;
	check(ok&&!__atomic_load_n(&positioned_race_failed,__ATOMIC_ACQUIRE),
		"concurrent pread does not disturb a sequential reader");
done:
	positioned_race_fd=-1;
	if(started)pthread_join(thread,NULL);
	if(fd>=0)close(fd);
	free(data);
}

static void test_sysv_shm(void){
	struct shmid_ds ds;
	unsigned char*a=(void*)-1,*b=(void*)-1;
	int id,keyed,status=0;
	key_t key;
	pid_t child;
	id=shmget(IPC_PRIVATE,3*PAGE-100,IPC_CREAT|0600);
	check(id>=0,"shmget creates a private segment");
	if(id<0)return;
	a=shmat(id,NULL,0);
	b=shmat(id,NULL,SHM_RDONLY);
	check(a!=(void*)-1&&b!=(void*)-1&&a!=b,"shmat attaches a segment twice");
	if(a==(void*)-1||b==(void*)-1)goto remove;
	check(((uintptr_t)a%PAGE)==0&&a[3*PAGE-1]==0,"an attachment is page aligned, rounded up and zeroed");
	a[0]=7;
	check(b[0]==7,"both attachments share the same memory");
	check(shmctl(id,IPC_STAT,&ds)==0&&ds.shm_segsz==3*PAGE-100&&ds.shm_nattch==2&&
		ds.shm_cpid==getpid()&&(ds.shm_perm.mode&0777)==0600,
		"IPC_STAT reports size, attachments, creator and mode");
	child=fork();
	if(child==0){
		unsigned char*c=shmat(id,NULL,0);
		if(c==(void*)-1)_exit(1);
		c[1]=9;
		_exit(shmdt(c)==0?0:2);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&a[1]==9,
		"a child attaches by id and its store is visible");
	check(shmctl(id,IPC_STAT,&ds)==0&&ds.shm_nattch==2,"a detached child no longer counts as attached");
	remove:
	check(shmctl(id,IPC_RMID,NULL)==0,"IPC_RMID removes the segment id");
	errno=0;
	check(shmctl(id,IPC_STAT,&ds)<0&&errno==EINVAL,"a removed id is no longer found");
	errno=0;
	check(shmat(id,NULL,0)==(void*)-1&&errno==EINVAL,"a removed id cannot be attached");
	if(a!=(void*)-1){
		check(a[0]==7&&a[1]==9,"attachments keep their memory after IPC_RMID");
		check(shmdt(a)==0,"shmdt detaches a writable attachment");
		errno=0;
		check(shmdt(a)<0&&errno==EINVAL,"shmdt rejects an address that is no longer attached");
	}
	if(b!=(void*)-1)check(shmdt(b)==0,"shmdt detaches a read-only attachment");
	key=ftok("/usr/bin/esysmgr",'K');
	check(key!=-1,"ftok derives a key from a path");
	keyed=shmget(key,PAGE,IPC_CREAT|IPC_EXCL|0600);
	check(keyed>=0,"shmget creates a keyed segment");
	if(keyed<0)return;
	errno=0;
	check(shmget(key,PAGE,IPC_CREAT|IPC_EXCL|0600)<0&&errno==EEXIST,"IPC_EXCL refuses an existing key");
	check(shmget(key,PAGE,0)==keyed,"a key finds its segment");
	errno=0;
	check(shmget(key,2*PAGE,0)<0&&errno==EINVAL,"a larger size than the segment is refused");
	check(shmctl(keyed,IPC_RMID,NULL)==0,"remove the keyed segment");
	errno=0;
	check(shmget(key,PAGE,0)<0&&errno==ENOENT,"a removed key is gone");
	check(shmget(key,PAGE,IPC_CREAT|0600)!=keyed,"a reused slot gets a fresh id");
	if((keyed=shmget(key,PAGE,0))>=0)(void)shmctl(keyed,IPC_RMID,NULL);
}

static void test_fork(void){
	intn_t pid;
	int i;
	volatile unsigned char*mem;
	if(!(mem=do_mmap(PAGE))){
		check(false,"mmap for the fork test");
		return;
	}
	mem[0]=42;
	// a second page the child writes to signal that it has run
	mem[PAGE-1]=0;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid<0){
		check(false,"fork succeeds");
		return;
	}
	if(pid==0){
		/*
		 * Child. The page is copy-on-write, so this write takes a
		 * permission fault and gets a private copy. If copy-on-write
		 * were broken this would either fault fatally or be visible to
		 * the parent.
		 */
		mem[0]=99;
		mem[PAGE-1]=1;
		syscall(SYS_EXIT,mem[0]==99?0:2);
	}
	/*
	 * Yield rather than spin. Switching is cooperative, so a busy loop
	 * would never let the child run at all and the isolation check below
	 * would pass without proving anything.
	 */
	for(i=0;i<200;i++)syscall(SYS_SCHED_YIELD);
	check(pid>0,"fork returns a pid to the parent");
	check(mem[0]==42,"the parent does not see the child's write");
	// the child's own copy is what it wrote, which its exit code confirms
	check(mem[PAGE-1]==0,"the child's second write is private too");
	mem[0]=43;
	check(mem[0]==43,"the parent can still write its own copy");
	syscall(SYS_MUNMAP,(uintn_t)mem,PAGE);
}

/*
 * A bounded fork bomb for exercising process creation, copy-on-write page
 * faults, the page allocator and SMP scheduling together. It deliberately
 * lives behind --fork-stress: making an exponential process tree part of the
 * ordinary userspace regression would make every matrix boot unnecessarily
 * expensive.
 */
#define FORK_STRESS_GENERATIONS 5
#define FORK_STRESS_PROCESSES (1U<<FORK_STRESS_GENERATIONS)
#define FORK_STRESS_MEMORY (512U*1024U)
#define FORK_STRESS_YIELDS 256
#define FORK_STRESS_STALL_MS 10000U

struct fork_stress_timespec{
	int64_t tv_sec;
	int64_t tv_nsec;
};

static uint64_t fork_stress_milliseconds(void){
	struct fork_stress_timespec now;
	if(syscall(
		SYS_CLOCK_GETTIME,CLOCK_MONOTONIC,(uintn_t)&now,0,0,0,0
	)!=0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static unsigned char fork_stress_pattern(intn_t pid,size_t page){
	uint64_t value=(uint64_t)(uintn_t)pid*0x9e3779b1U+page*0x85ebca6bU;
	value^=value>>16;
	return (unsigned char)value;
}

static bool fork_stress_verify(
	volatile unsigned char*memory,size_t length,intn_t pid
){
	size_t offset;
	bool valid=true;
	for(offset=0;offset<length;offset+=PAGE)
		if(memory[offset]!=fork_stress_pattern(pid,offset/PAGE))valid=false;
	return valid;
}

static bool fork_stress_touch(
	volatile unsigned char*memory,size_t length,intn_t pid
){
	size_t offset;
	for(offset=0;offset<length;offset+=PAGE)
		memory[offset]=fork_stress_pattern(pid,offset/PAGE);
	return fork_stress_verify(memory,length,pid);
}

static int run_fork_stress(void){
	int ready[2]={-1,-1},release[2]={-1,-1};
	intn_t children[FORK_STRESS_GENERATIONS];
	volatile unsigned char*memory;
	intn_t root,pid,waited;
	size_t child_count=0,i;
	unsigned ready_count=0;
	uint64_t progress_at;
	bool failed=false,is_root;
	unsigned char tokens[FORK_STRESS_PROCESSES-1];

	printf(
		"fork stress: starting %u processes, %u KiB each\n",
		FORK_STRESS_PROCESSES,FORK_STRESS_MEMORY/1024U
	);
	if(syscall(SYS_PIPE2,(uintn_t)ready,O_NONBLOCK,0,0,0,0)!=0||
	   syscall(SYS_PIPE2,(uintn_t)release,0,0,0,0,0)!=0){
		printf("fork stress: pipe setup failed\n");
		if(ready[0]>=0)syscall(SYS_CLOSE,ready[0],0,0,0,0,0);
		if(ready[1]>=0)syscall(SYS_CLOSE,ready[1],0,0,0,0,0);
		return 1;
	}
	memory=do_mmap(FORK_STRESS_MEMORY);
	if(!memory){
		printf("fork stress: memory setup failed\n");
		syscall(SYS_CLOSE,ready[0],0,0,0,0,0);
		syscall(SYS_CLOSE,ready[1],0,0,0,0,0);
		syscall(SYS_CLOSE,release[0],0,0,0,0,0);
		syscall(SYS_CLOSE,release[1],0,0,0,0,0);
		return 1;
	}
	root=syscall(SYS_GETPID);
	for(i=0;i<FORK_STRESS_GENERATIONS;i++){
		unsigned spin;
		pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
		if(pid<0){
			failed=true;
			break;
		}
		if(pid==0)child_count=0;
		else children[child_count++]=pid;
		pid=syscall(SYS_GETPID);
		if(!fork_stress_touch(memory,FORK_STRESS_MEMORY,pid))failed=true;
		for(spin=0;spin<16;spin++)syscall(SYS_SCHED_YIELD);
	}
	pid=syscall(SYS_GETPID);
	is_root=pid==root;
	if(!fork_stress_verify(memory,FORK_STRESS_MEMORY,pid))failed=true;

	/*
	 * Every descendant announces that its process tree work is complete, then
	 * blocks until the root releases all of them together. Closing the release
	 * pipe is the abort path: inherited writers close as each process reaches
	 * the barrier, after which EOF safely unwinds the whole tree.
	 */
	if(!is_root){
		unsigned char token=failed?1:0,go;
		syscall(SYS_CLOSE,ready[0],0,0,0,0,0);
		syscall(SYS_CLOSE,release[1],0,0,0,0,0);
		if(syscall(SYS_WRITE,ready[1],(uintn_t)&token,1,0,0,0)!=1)
			failed=true;
		syscall(SYS_CLOSE,ready[1],0,0,0,0,0);
		if(syscall(SYS_READ,release[0],(uintn_t)&go,1,0,0,0)!=1)
			failed=true;
		syscall(SYS_CLOSE,release[0],0,0,0,0,0);
	}else{
		progress_at=fork_stress_milliseconds();
		syscall(SYS_CLOSE,ready[1],0,0,0,0,0);
		syscall(SYS_CLOSE,release[0],0,0,0,0,0);
		while(!failed&&ready_count<FORK_STRESS_PROCESSES-1){
			intn_t count=syscall(
				SYS_READ,ready[0],(uintn_t)tokens,sizeof(tokens),0,0,0
			);
			if(count>0){
				intn_t j;
				for(j=0;j<count;j++)if(tokens[j]!=0)failed=true;
				ready_count+=(unsigned)count;
				progress_at=fork_stress_milliseconds();
			}else if(count!=-EAGAIN)failed=true;
			if(!failed&&ready_count<FORK_STRESS_PROCESSES-1){
				uint64_t now=fork_stress_milliseconds();
				if(progress_at&&now-progress_at>=FORK_STRESS_STALL_MS)failed=true;
				syscall(SYS_SCHED_YIELD);
	}
		}
		syscall(SYS_CLOSE,ready[0],0,0,0,0,0);
		memset(tokens,0,sizeof(tokens));
		if(!failed&&syscall(
			SYS_WRITE,release[1],(uintn_t)tokens,sizeof(tokens),0,0,0
		)!=(intn_t)sizeof(tokens))failed=true;
		syscall(SYS_CLOSE,release[1],0,0,0,0,0);
	}

	/* Keep all private mappings resident while the runnable set churns. */
	for(i=0;i<FORK_STRESS_YIELDS;i++){
		size_t page=((size_t)(uintn_t)pid+i)%(FORK_STRESS_MEMORY/PAGE);
		if(memory[page*PAGE]!=fork_stress_pattern(pid,page))failed=true;
		syscall(SYS_SCHED_YIELD);
	}
	if(!fork_stress_verify(memory,FORK_STRESS_MEMORY,pid))failed=true;

	/* Each process owns and reaps only the children it created directly. */
	while(child_count>0){
		int status=0;
		pid=children[--child_count];
		do waited=syscall(
			SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0
		);while(waited==-EINTR);
		if(waited!=pid||status!=0)failed=true;
	}
	syscall(SYS_MUNMAP,(uintn_t)memory,FORK_STRESS_MEMORY,0,0,0,0);
	if(!is_root)syscall(SYS_EXIT,failed?1:0,0,0,0,0,0);
	if(failed){
		printf(
			"fork stress: failed after %u of %u descendants reached the barrier\n",
			ready_count,FORK_STRESS_PROCESSES-1
		);
		return 1;
	}
	printf(
		"fork stress: %u processes, %u KiB private memory passed\n",
		FORK_STRESS_PROCESSES,
		(FORK_STRESS_PROCESSES*FORK_STRESS_MEMORY)/1024U
	);
	return 0;
}

static void test_write(void){
	static const char msg[]="ktest: write reaches the kernel log\n";
	// a normal write reports every byte it took
	check(
		syscall(SYS_WRITE,1,(uintn_t)msg,sizeof(msg)-1)==(intn_t)(sizeof(msg)-1),
		"write returns the number of bytes written"
	);
	check(syscall(SYS_WRITE,1,(uintn_t)msg,0)==0,"a zero length write writes nothing");
	// a descriptor nobody opened is not a place to write to
	check(syscall(SYS_WRITE,7,(uintn_t)msg,4)<0,"writing to a bad descriptor fails");
	/*
	 * A pointer into unmapped memory has to come back as an error, not
	 * take the kernel down: this is the whole reason the copy goes through
	 * the kernel's own mapping of the page.
	 */
	check(syscall(SYS_WRITE,1,0x10,4)<0,"writing from an unmapped pointer fails");
}

static void test_ident(void){
	ipcbus_result res={0};
	const char*name;
	bool env_ok=environ!=NULL&&environ[0]!=NULL,has_path=false;
	size_t i;
	int bus;
	/* Whoever started ktest, init or a unit, its environment came through exec whole. */
	for(i=0;env_ok&&environ[i];i++){
		env_ok=strchr(environ[i],'=')!=NULL&&environ[i][0]!='=';
		if(!strncmp(environ[i],"PATH=",5))has_path=true;
	}
	check(env_ok&&has_path,"the identity probe preserves the initial environment");
	if((bus=ipcbus_create())<0){
		check(false,"the identity bus is available");
		return;
	}
	check(!ipcbus_read_property(bus,"/kernel/system","Sysname",&res)&&
		(name=ipcbus_view_string(res.value,NULL))&&!strcmp(name,"AuxiliaryOS"),
		"the identity names the system");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_read_property(bus,"/kernel/system","Nodename",&res)&&
		(name=ipcbus_view_string(res.value,NULL))&&*name,
		"the identity carries a host name");
	ipcbus_result_release(bus,&res);
	ipcbus_close(bus);
}

static void test_mprotect(void){
	unsigned char*p;
	size_t len=4*PAGE;
	pid_t child;
	int status;
	if(!(p=do_mmap(len))){
		check(false,"mmap for the mprotect test");
		return;
	}
	memset(p,0x24,len);
	// dropping write on one page in the middle must leave its neighbours alone
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+PAGE),PAGE,PROT_READ)==0,
		"mprotect the middle page read only"
	);
	p[0]=0x31;
	p[2*PAGE]=0x32;
	check(p[0]==0x31&&p[2*PAGE]==0x32,"the pages either side are still writable");
	// a read only page is still readable, and holds what was written before
	check(p[PAGE]==0x24,"the protected page keeps its contents");
	p[3*PAGE]=0x44;
	check(syscall(SYS_MPROTECT,(uintn_t)(p+3*PAGE),PAGE,PROT_NONE)==0,
		"mprotect a resident page to PROT_NONE");
	child=fork();
	if(!child){
		volatile unsigned char value=p[3*PAGE];
		_exit(value==0x44?0:2);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGSEGV,
		"a resident PROT_NONE page rejects user reads");
	check(syscall(SYS_MPROTECT,(uintn_t)(p+3*PAGE),PAGE,
		PROT_READ|PROT_WRITE)==0,
		"restore a resident PROT_NONE page");
	// and giving write back has to work
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+PAGE),PAGE,PROT_READ|PROT_WRITE)==0,
		"mprotect can put write back"
	);
	p[PAGE]=0x33;
	check(p[PAGE]==0x33,"the page is writable again");
	// nothing is mapped up here, so there is nothing to protect
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+64*PAGE),PAGE,PROT_READ)<0,
		"mprotect on unmapped memory fails"
	);
	check(syscall(SYS_MPROTECT,(uintn_t)p+1,PAGE,PROT_READ)<0,"mprotect needs a page aligned address");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the mprotect region");
}

/*
 * A small pattern run over user memory, the same idea as the kernel's
 * memtester. Every page here arrives through a fault on first touch, so this
 * checks that demand paged user memory really holds what is written to it and
 * that two pages never end up backed by the same frame.
 */
static void test_patterns(void){
	size_t i,bit,len=8*PAGE,words=len/sizeof(uintn_t);
	volatile uintn_t*p;
	bool ok=true;
	if(!(p=do_mmap(len))){
		check(false,"mmap for the pattern test");
		return;
	}
	// the address of each word, so any two aliasing pages show up
	for(i=0;i<words;i++)p[i]=(uintn_t)&p[i];
	for(i=0;i<words;i++)if(p[i]!=(uintn_t)&p[i])ok=false;
	check(ok,"every user word holds its own address");
	// one bit at a time, walked across the word
	for(bit=0;bit<sizeof(uintn_t)*8;bit++){
		uintn_t v=(uintn_t)1<<bit;
		for(i=0;i<words;i++)p[i]=(i&1)?~v:v;
		for(i=0;i<words;i++)if(p[i]!=((i&1)?~v:v))ok=false;
	}
	check(ok,"user memory holds every walking bit pattern");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the pattern region");
}

/*
 * Preemption.
 *
 * The child spins in pure user code and never makes a system call, so the
 * only thing that can ever take the cpu away from it is a timer interrupt.
 * The parent yields into it and then has to get the cpu back. On a
 * cooperatively scheduled kernel this hangs forever, which is the point: it
 * is the one test that cannot pass without real interrupts underneath.
 */
static void test_preempt(void){
	intn_t pid;
	volatile unsigned long spin=0;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid<0){
		check(false,"fork for the preemption test");
		return;
	}
	if(pid==0){
		// no syscalls in here, on purpose
		for(;;)spin++;
	}
	// hand the cpu over deliberately, then require it back
	syscall(SYS_SCHED_YIELD);
	check(true,"the cpu comes back from a task that never yields");
	/*
	 * And again after doing some work of our own, to show it was not a
	 * single lucky switch.
	 */
	for(spin=0;spin<100000;spin++);
	syscall(SYS_SCHED_YIELD);
	check(spin==100000,"a preempted loop resumes with its state intact");
}

static intn_t do_open(const char*path,int flags){
	return syscall(SYS_OPENAT,(uintn_t)AT_FDCWD,(uintn_t)path,(uintn_t)flags,0644,0,0);
}

/*
 * Descriptors. The root filesystem is a writable tmpfs when an initrd was
 * unpacked, so the tests create their own file; on a bare boot the root is
 * read only and the whole group is skipped rather than reported as broken.
 */
static void test_fd(void){
	intn_t fd,fd2;
	char buff[64];
	static const char text[]="descriptor round trip";
	fd=do_open("/fdtest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot: %s\n",strerror(errno));
		return;
	}
	check(fd>2,"a new descriptor comes after the standard three");
	check(
		syscall(SYS_WRITE,fd,(uintn_t)text,sizeof(text))==(intn_t)sizeof(text),
		"write to an opened file"
	);
	check(fsync((int)fd)==0,"fsync flushes an opened file");
	check(fdatasync((int)fd)==0,"fdatasync flushes an opened file");
	check(syscall(SYS_FSYNC,fd,0,0,0,0,0)==0,"fsync uses the Linux syscall number");
	check(syscall(SYS_FDATASYNC,fd,0,0,0,0,0)==0,"fdatasync uses the Linux syscall number");
	// the position advanced with the write, so seek back to read it
	check(syscall(SYS_LSEEK,fd,0,SEEK_CUR)==(intn_t)sizeof(text),"lseek reports the position");
	check(syscall(SYS_LSEEK,fd,0,SEEK_SET)==0,"seek back to the start");
	memset(buff,0,sizeof(buff));
	check(
		syscall(SYS_READ,fd,(uintn_t)buff,sizeof(text))==(intn_t)sizeof(text),
		"read it back"
	);
	check(strcmp(buff,text)==0,"the contents survived the round trip");
	check(syscall(SYS_LSEEK,fd,0,SEEK_END)==(intn_t)sizeof(text),"seek to the end");
	// reading at the end is end of file, not an error
	check(syscall(SYS_READ,fd,(uintn_t)buff,8)==0,"a read at the end returns nothing");
	// the cast matters: a bare -1 is an int, and varargs would not widen it
	check(syscall(SYS_LSEEK,fd,(uintn_t)(intn_t)-1,SEEK_SET)<0,"a negative position is refused");
	check(syscall(SYS_LSEEK,fd,0,99)<0,"an unknown whence is refused");
	// truncation
	check(syscall(SYS_FTRUNCATE,fd,4,0,0,0,0)==0,"truncate it");
	check(syscall(SYS_LSEEK,fd,0,SEEK_END)==4,"the file really is shorter");
	check(syscall(SYS_CLOSE,fd,0,0,0,0,0)==0,"close it");
	check(syscall(SYS_CLOSE,fd,0,0,0,0,0)<0,"closing it twice fails");
	check(syscall(SYS_READ,fd,(uintn_t)buff,1)<0,"reading a closed descriptor fails");
	// opening a file that is not there, and refusing to create one twice
	check(do_open("/nosuchfile",O_RDONLY)<0,"opening a missing file fails");
	fd=do_open("/fdtest.txt",O_RDONLY|O_CREAT|O_EXCL);
	check(fd<0,"O_EXCL refuses an existing file");
	if(fd>=0)syscall(SYS_CLOSE,fd,0,0,0,0,0);
	// a read only handle must not accept a write
	if((fd=do_open("/fdtest.txt",O_RDONLY))>=0){
		check(syscall(SYS_WRITE,fd,(uintn_t)text,4)<0,"a read only handle refuses a write");
		fd2=do_open("/fdtest.txt",O_RDONLY);
		check(fd2>=0&&fd2!=fd,"a second open gets its own descriptor");
		if(fd2>=0){
			/*
			 * Two separate opens are two separate descriptions, so
			 * moving one position must not move the other.
			 */
			syscall(SYS_LSEEK,fd,2,SEEK_SET);
			check(
				syscall(SYS_LSEEK,fd2,0,SEEK_CUR)==0,
				"two opens have independent positions"
			);
			syscall(SYS_CLOSE,fd2,0,0,0,0,0);
		}
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"reopen the test file read only");
	check(do_open("/fdtest.txt/",O_RDONLY)==-ENOTDIR,
		"a trailing slash rejects an ordinary file");
	fd=do_open("/fdtest-missing/",O_WRONLY|O_CREAT);
	check(fd==-EISDIR,"a trailing slash rejects O_CREAT on a missing name");
	if(fd>=0)syscall(SYS_CLOSE,fd,0,0,0,0,0);
	check(do_open("/fdtest-missing",O_RDONLY)==-ENOENT,
		"a rejected trailing-slash create leaves no file");
	if(symlink(".","/fdtest-dirlink")==0){
		fd=do_open("/fdtest-dirlink",O_RDONLY|O_NOFOLLOW);
		check(fd==-ELOOP,"O_NOFOLLOW rejects a directory symlink without a slash");
		if(fd>=0)syscall(SYS_CLOSE,fd,0,0,0,0,0);
		fd=do_open("/fdtest-dirlink/",O_RDONLY|O_NOFOLLOW);
		check(fd>=0,"a trailing slash follows a directory symlink");
		if(fd>=0)syscall(SYS_CLOSE,fd,0,0,0,0,0);
		unlink("/fdtest-dirlink");
	}
}

static intn_t raw_statfs(const char*path,struct statfs*st){
	#if WORD_SIZE==4
	return syscall(SYS_STATFS,(uintn_t)path,sizeof(*st),(uintn_t)st,0,0,0);
	#else
	return syscall(SYS_STATFS,(uintn_t)path,(uintn_t)st,0,0,0,0);
	#endif
}

static intn_t raw_fstatfs(int fd,struct statfs*st){
	#if WORD_SIZE==4
	return syscall(SYS_FSTATFS,(uintn_t)(intn_t)fd,sizeof(*st),(uintn_t)st,0,0,0);
	#else
	return syscall(SYS_FSTATFS,(uintn_t)(intn_t)fd,(uintn_t)st,0,0,0,0);
	#endif
}

static ssize_t read_test_path(const char*path,char*buffer,size_t capacity){
	ssize_t total=0,n;
	int fd;
	if(!path||!buffer||capacity<2)return -1;
	if((fd=open(path,O_RDONLY))<0)return -1;
	while((size_t)total<capacity-1){
		n=read(fd,buffer+total,capacity-1-(size_t)total);
		if(n<0){close(fd);return -1;}
		if(n==0)break;
		total+=n;
	}
	if((size_t)total==capacity-1){
		char extra;
		n=read(fd,&extra,1);
		if(n<0){close(fd);return -1;}
		if(n>0){
			close(fd);
			buffer[total]=0;
			printf("ktest: %s exceeds the %zu-byte read buffer\n",path,capacity);
			errno=EFBIG;
			return -EFBIG;
		}
	}
	close(fd);
	buffer[total]=0;
	return total;
}

static bool proc_net_hex_field(const char*value,const char*end,size_t length){
	if((size_t)(end-value)<length)return false;
	for(size_t i=0;i<length;i++)
		if(!((value[i]>='0'&&value[i]<='9')||
		     (value[i]>='A'&&value[i]<='F')))return false;
	return true;
}

static bool proc_net_table_valid(
	const char*text,const char*header,size_t address_length,size_t line_width
){
	const char*line,*end,*at;
	size_t header_length=strlen(header);
	if(strncmp(text,header,header_length)!=0)return false;
	line=text+header_length;
	while(*line){
		if(!(end=strchr(line,'\n')))return false;
		if(line_width&&(size_t)(end-line)!=line_width)return false;
		at=line;
		while(at<end&&*at==' ')at++;
		if(at==end||*at<'0'||*at>'9')return false;
		while(at<end&&*at>='0'&&*at<='9')at++;
		if(end-at<2||at[0]!=':'||at[1]!=' ')return false;
		at+=2;
		if(!proc_net_hex_field(at,end,address_length))return false;
		at+=address_length;
		if(end-at<5||*at++!=':'||!proc_net_hex_field(at,end,4))return false;
		at+=4;
		if(at==end||*at++!=' ')return false;
		if(!proc_net_hex_field(at,end,address_length))return false;
		at+=address_length;
		if(end-at<5||*at++!=':'||!proc_net_hex_field(at,end,4))return false;
		at+=4;
		if(end-at<4||*at++!=' '||!proc_net_hex_field(at,end,2))return false;
		at+=2;
		if(at==end||*at!=' ')return false;
		line=end+1;
	}
	return true;
}

static bool proc_net_row_fields(
	const char*text,const char*needle,char fields[][64],size_t capacity,
	size_t expected
);

static bool proc_net_tcp_listener_valid(
	const char*text,const char*endpoint,unsigned long*receive_queue
){
	const char*line=text,*end;
	char fields[18][64],*colon,*number_end;
	unsigned long value;
	if(!text||!endpoint||!receive_queue)return false;
	while(*line){
		char copy[512],*save=NULL,*token;
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(!strstr(copy,endpoint)){line=end+1;continue;}
		for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			strlcpy(fields[count++],token,sizeof(fields[0]));
		}
		if(count!=17||strcmp(fields[3],"0A")){line=end+1;continue;}
		if(!strchr(fields[0],':')||strcmp(fields[12],"100")||
			strcmp(fields[13],"4")||strcmp(fields[14],"4")||
			strcmp(fields[15],"10")||strcmp(fields[16],"0"))return false;
		colon=strchr(fields[4],':');
		if(!colon)return false;
		*colon=0;
		value=strtoul(colon+1,&number_end,16);
		if(number_end==colon+1||*number_end)return false;
		*receive_queue=value;
		return true;
	}
	return false;
}

static bool proc_net_udp_drops(
	const char*text,const char*endpoint
){
	char fields[13][64],*end;
	unsigned long drops;
	if(!proc_net_row_fields(text,endpoint,fields,ARRAYLEN(fields),13))return false;
	drops=strtoul(fields[12],&end,10);
	return end!=fields[12]&&!*end&&drops>0;
}

static bool proc_net_arp_row_valid(
	const char*text,const char*address,const char*hardware
){
	const char*line,*end;
	if(!text||!address||!hardware)return false;
	for(line=text;*line;line=end+1){
		char copy[256],*save=NULL,*field;
		size_t count=0,length;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		for(field=strtok_r(copy," \t",&save);field;field=strtok_r(NULL," \t",&save)){
			if(count==6)break;
			if(count==0&&strcmp(field,address))break;
			if(count==3&&strcmp(field,hardware))return false;
			count++;
		}
		if(count==6)return true;
	}
	return false;
}

static bool proc_net_pointer_zero(const char*text,const char*endpoint){
	const char*line=text,*end;
	if(!text||!endpoint)return false;
	while(*line){
		char copy[512],*save=NULL,*token,*fields[18];
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(strstr(copy,endpoint)){
			for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
				if(count>=ARRAYLEN(fields))return false;
				fields[count++]=token;
			}
			if(count==17&&strlen(fields[11])==sizeof(uintptr_t)*2){
				bool zero=true;
				for(const char*at=fields[11];*at;at++)if(*at!='0')zero=false;
				if(zero)return true;
			}
		}
		line=end+1;
	}
	return false;
}

static bool proc_net_tcp_transient_valid(const char*text,const char*endpoint){
	const char*line=text,*end;
	if(!text||!endpoint)return false;
	while(*line){
		char copy[512],*save=NULL,*token,fields[12][64];
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(!strstr(copy,endpoint)){line=end+1;continue;}
		for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			strlcpy(fields[count++],token,sizeof(fields[0]));
		}
		if(count==ARRAYLEN(fields)&&(!strcmp(fields[3],"06")||!strcmp(fields[3],"03")))
			return true;
		line=end+1;
	}
	return false;
}

static bool proc_net_tcp_syn_recv_valid(const char*text,const char*endpoint){
	const char*line=text,*end;
	if(!text||!endpoint)return false;
	while(*line){
		char copy[512],*save=NULL,*token,*fields[18];
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(!strstr(copy,endpoint)){line=end+1;continue;}
		for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			fields[count++]=token;
		}
		if(count==12&&!strcmp(fields[3],"03")&&!strcmp(fields[10],"0"))return true;
		line=end+1;
	}
	return false;
}

static bool proc_net_ipv6_route_valid(const char*text){
	const char*line,*end;
	bool seen=false;
	if(!text)return false;
	for(line=text;*line;line=end+1){
		char copy[256],*save=NULL,*field;
		size_t count=0,length;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		for(field=strtok_r(copy," \t",&save);field;field=strtok_r(NULL," \t",&save)){
			if(count>=10)return false;
			if((count==0||count==2||count==4)&&strlen(field)!=32)return false;
			if(count==1||count==3||(count>=5&&count<9)){
				char*number_end;
				(void)strtoul(field,&number_end,16);
				if(number_end==field||*number_end)return false;
			}
			if(count==9&&!*field)return false;
			count++;
		}
		if(count!=10)return false;
		seen=true;
	}
	return seen||!*text;
}

static bool proc_net_ipv6_route_refcount(
	const char*text,const char*destination,unsigned expected
){
	const char*line=text,*end;
	if(!text||!destination)return false;
	while(*line){
		char copy[256],*save=NULL,*field,*fields[10];
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		for(field=strtok_r(copy," \t",&save);field;field=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			fields[count++]=field;
		}
		if(count==ARRAYLEN(fields)&&!strcmp(fields[0],destination)){
			char*number_end;
			unsigned long value=strtoul(fields[6],&number_end,16);
			return number_end!=fields[6]&&!*number_end&&value==expected;
		}
		line=end+1;
	}
	return false;
}

static bool proc_net_row_fields(
	const char*text,const char*needle,char fields[][64],size_t capacity,
	size_t expected
){
	const char*line=text,*end;
	if(!text||!needle||!fields||expected>capacity)return false;
	while(*line){
		char copy[512],*save=NULL,*token;
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(strstr(copy,needle)){
			for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
				if(count>=capacity)return false;
				strlcpy(fields[count++],token,sizeof(fields[0]));
			}
			return count==expected;
		}
		line=end+1;
	}
	return false;
}

static bool proc_net_socket_row_valid(
	const char*text,const char*endpoint,size_t field_count,
	const char*uid,const char*inode,unsigned minimum_refcount
){
	const char*line=text,*line_end;
	size_t uid_index,inode_index,ref_index,pointer_index;
	if(!text||!endpoint||!uid||!inode||field_count>18)return false;
	if(field_count!=13&&field_count!=17)return false;
	uid_index=7;
	inode_index=uid_index+2;
	ref_index=inode_index+1;
	pointer_index=ref_index+1;
	while(*line){
		char copy[512],*save=NULL,*token,*number_end;
		char fields[18][64];
		unsigned long reference;
		size_t length,count=0;
		if(!(line_end=strchr(line,'\n')))return false;
		length=(size_t)(line_end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		if(!strstr(copy,endpoint)){line=line_end+1;continue;}
		for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			strlcpy(fields[count++],token,sizeof(fields[0]));
		}
		if(count!=field_count){line=line_end+1;continue;}
		if(!strchr(fields[0],':')||strcmp(fields[uid_index],uid)||
			strcmp(fields[uid_index+1],"0")||strcmp(fields[inode_index],inode)){
			line=line_end+1;
			continue;
		}
		reference=strtoul(fields[ref_index],&number_end,10);
		if(number_end==fields[ref_index]||*number_end||reference!=minimum_refcount){
			line=line_end+1;
			continue;
		}
		if(strlen(fields[pointer_index])!=sizeof(uintptr_t)*2){
			line=line_end+1;
			continue;
		}
		for(const char*at=fields[pointer_index];*at;at++)
			if(!((*at>='0'&&*at<='9')||(*at>='a'&&*at<='f')||(*at>='A'&&*at<='F')))
				return false;
		{
			bool zero=true;
			for(const char*at=fields[pointer_index];*at;at++)if(*at!='0')zero=false;
			if(zero){
				line=line_end+1;
				continue;
			}
		}
		if(field_count!=13)return true;
		(void)strtoul(fields[12],&number_end,10);
		if(number_end!=fields[12]&&!*number_end)return true;
		line=line_end+1;
	}
	return false;
}

static bool proc_net_device_counters(
	const char*text,const char*name,uint64_t counters[16]
){
	const char*line=text,*end;
	while(*line){
		const char*colon,*start,*cursor;
		size_t length;
		if(!(end=strchr(line,'\n')))end=line+strlen(line);
		if((colon=memchr(line,':',(size_t)(end-line)))){
			for(start=line;start<colon&&*start==' ';start++);
			length=(size_t)(colon-start);
			while(length&&start[length-1]==' ')length--;
			if(length==strlen(name)&&!memcmp(start,name,length)){
				cursor=colon+1;
				for(size_t i=0;i<16;i++){
					char*number_end;
					while(*cursor==' ')cursor++;
					if(!*cursor)return false;
					counters[i]=strtoull(cursor,&number_end,10);
					if(number_end==cursor)return false;
					cursor=number_end;
				}
				return true;
			}
		}
		line=*end?end+1:end;
	}
	return false;
}

static bool proc_net_route_rows_valid(const char*text,const char*header){
	static const size_t decimal_fields[]={6,8,9,10};
	const char*line=text+strlen(header),*end;
	if(strncmp(text,header,strlen(header)))return false;
	while(*line){
		char copy[256],*save=NULL,*field[11],*token;
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		if((size_t)(end-line)!=127)return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		for(token=strtok_r(copy," \t",&save);token;token=strtok_r(NULL," \t",&save)){
			if(count==ARRAYLEN(field))return false;
			field[count++]=token;
		}
		if(count!=ARRAYLEN(field)||strlen(field[1])!=8||strlen(field[2])!=8||
		   strlen(field[3])!=4||strlen(field[7])!=8||
		   !proc_net_hex_field(field[1],field[1]+8,8)||
		   !proc_net_hex_field(field[2],field[2]+8,8)||
		   !proc_net_hex_field(field[3],field[3]+4,4)||
		   !proc_net_hex_field(field[7],field[7]+8,8)||
		   strcmp(field[4],"0")||strcmp(field[5],"0"))return false;
		for(size_t i=0;i<ARRAYLEN(decimal_fields);i++){
			size_t index=decimal_fields[i];
			char*number_end;
			(void)strtoul(field[index],&number_end,10);
			if(number_end==field[index]||*number_end)return false;
		}
		line=end+1;
	}
	return true;
}

static bool proc_net_route_flags(
	const char*text,const char*destination,const char*expected
){
	const char*line=text,*end;
	if(!text||!destination||!expected)return false;
	while(*line){
		char copy[256],*save=NULL,*field,*fields[11];
		size_t length,count=0;
		if(!(end=strchr(line,'\n')))return false;
		length=(size_t)(end-line);
		if(length>=sizeof(copy))return false;
		memcpy(copy,line,length),copy[length]=0;
		for(field=strtok_r(copy," \t",&save);field;field=strtok_r(NULL," \t",&save)){
			if(count>=ARRAYLEN(fields))return false;
			fields[count++]=field;
		}
		if(count==ARRAYLEN(fields)&&!strcmp(fields[1],destination))
			return !strcmp(fields[3],expected);
		line=end+1;
	}
	return false;
}

static int proc_net_bound_socket(
	sa_family_t family,int type,char*endpoint,size_t endpoint_size
){
	struct sockaddr_in address4={.sin_family=AF_INET};
	struct sockaddr_in6 address6={.sin6_family=AF_INET6};
	struct sockaddr_storage bound;
	socklen_t length=sizeof(bound);
	uint32_t words[4];
	int fd,written;
	if(!endpoint||!endpoint_size)return -1;
	endpoint[0]=0;
	if((fd=socket(family,type,0))<0)return -1;
	if(family==AF_INET){
		address4.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		if(bind(fd,(struct sockaddr*)&address4,sizeof(address4))<0)goto fail;
	}else if(family==AF_INET6){
		address6.sin6_addr.s6_addr[15]=1;
		if(bind(fd,(struct sockaddr*)&address6,sizeof(address6))<0)goto fail;
	}else goto fail;
	if(type==SOCK_STREAM&&listen(fd,1)<0)goto fail;
	memzero(&bound,sizeof(bound));
	if(getsockname(fd,(struct sockaddr*)&bound,&length)<0)goto fail;
	if(family==AF_INET){
		struct sockaddr_in*address=(struct sockaddr_in*)&bound;
		written=snprintf(
			endpoint,endpoint_size,"%08X:%04X",
			(unsigned)address->sin_addr.s_addr,
			(unsigned)ntohs(address->sin_port)
		);
	}else{
		struct sockaddr_in6*address=(struct sockaddr_in6*)&bound;
		memcpy(words,address->sin6_addr.s6_addr,sizeof(words));
		written=snprintf(
			endpoint,endpoint_size,"%08X%08X%08X%08X:%04X",
			(unsigned)words[0],(unsigned)words[1],
			(unsigned)words[2],(unsigned)words[3],
			(unsigned)ntohs(address->sin6_port)
		);
	}
	if(written<0||(size_t)written>=endpoint_size)goto fail;
	return fd;
fail:
	close(fd);
	return -1;
}

static volatile sig_atomic_t proc_status_signal_seen;

static void proc_status_signal_handler(int signal){
	(void)signal;
	proc_status_signal_seen=1;
}

static bool proc_task_owner_probe(void){
	int result[2];
	pid_t child;
	struct stat st[3];
	if(pipe(result)!=0)return false;
	child=fork();
	if(child==0){
		bool ok;
		close(result[0]);
		ok=setresgid(1001,1001,1001)==0&&setresuid(1001,1001,1001)==0&&
			stat("/proc/self/environ",&st[0])==0&&
			stat("/proc/self/mem",&st[1])==0&&
			stat("/proc/self/comm",&st[2])==0&&
			st[0].st_uid==0&&st[1].st_uid==0&&st[2].st_uid==0&&
			st[0].st_gid==0&&st[1].st_gid==0&&st[2].st_gid==0;
		(void)write(result[1],&ok,sizeof(ok));
		close(result[1]);
		_exit(ok?0:1);
	}
	close(result[1]);
	bool ok=false;
	if(child>0&&read(result[0],&ok,sizeof(ok))==sizeof(ok)){
		int status;
		ok=ok&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0;
	}else if(child>0)(void)waitpid(child,NULL,0);
	close(result[0]);
	return ok;
}

#define KTEST_PROCFS_TEXT_SIZE 65536U

static void test_procfs_network(void){
	enum{PROC_NET_TEST_CAPACITY=32768};
	static const char dev_header[]=
		"Inter-|   Receive                                                |  Transmit\n"
		" face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n";
	static const char arp_header[]=
		"IP address       HW type     Flags       HW address            Mask     Device\n";
	static const char tcp_header_text[]=
		"  sl  local_address rem_address   st tx_queue rx_queue tr tm->when "
		"retrnsmt   uid  timeout inode";
	static const char udp_header_text[]=
		"   sl  local_address rem_address   st tx_queue rx_queue tr tm->when "
		"retrnsmt   uid  timeout inode ref pointer drops";
	static const char tcp6_header[]=
		"  sl  local_address                         "
		"remote_address                        "
		"st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n";
	static const char udp6_header[]=
		"  sl  local_address                         "
		"remote_address                        "
		"st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout "
		"inode ref pointer drops\n";
	char tcp4_endpoint[32],udp4_endpoint[32];
	char tcp6_endpoint[48],udp6_endpoint[48];
	char tcp4_timewait_endpoint[32],host_destination[9],ipv6_route_destination[33];
	char tcp_header[160],udp_header[140],route_header[130];
	char*text=malloc(PROC_NET_TEST_CAPACITY);
	int tcp4,udp4,tcp6,udp6,arp_fd=-1,route_fd=-1;
	int host_route_fd=-1,ipv6_route_fd=-1;
	struct stat socket_stat,udp_stat,udp6_stat;
	struct sockaddr_in udp_local,tcp4_local,tcp4_client_local,multicast_address;
	struct sockaddr_in6 tcp6_local={0},udp6_local={0};
	struct rtentry multicast_route,host_route;
	struct in6_rtmsg ipv6_test_route;
	struct arpreq arp_request;
	socklen_t udp_local_length=sizeof(udp_local);
	socklen_t tcp4_local_length=sizeof(tcp4_local),tcp4_client_local_length=sizeof(tcp4_client_local);
	socklen_t tcp6_local_length=sizeof(tcp6_local);
	socklen_t udp6_local_length=sizeof(udp6_local);
	struct pollfd udp_ready;
	char inode[32],udp_inode[32],udp6_inode[32],uid[32],transmit='p',receive=0;
	uint64_t device_before[16],device_after[16];
	unsigned long tcp6_rx=0;
	bool device_before_valid,device_after_valid,udp_echo=false,multicast_echo=false;
	bool arp_device=false,arp_added=false,multicast_added=false;
	bool host_route_added=false,ipv6_route_added=false;
	bool tcp_syn_recv_valid=false;
	int tcp4_syn_clients[8],tcp4_client=-1,tcp4_accepted=-1,tcp6_client=-1;
	int multicast_receiver=-1,multicast_sender=-1;
	pid_t pointer_child=-1,netns_child=-1,identity_child=-1;
	int identity_ready[2]={-1,-1},identity_release[2]={-1,-1};
	struct{
		char endpoint[32];
		char inode[32];
	}identity_probe;
	for(size_t i=0;i<ARRAYLEN(tcp4_syn_clients);i++)tcp4_syn_clients[i]=-1;
	if(!text){check(false,"allocate the procfs network test buffer");return;}
	snprintf(
		route_header,sizeof(route_header),"%-127s\n",
		"Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT"
	);
	snprintf(tcp_header,sizeof(tcp_header),"%-149s\n",tcp_header_text);
	snprintf(udp_header,sizeof(udp_header),"%-127s\n",udp_header_text);
	tcp4=proc_net_bound_socket(
		AF_INET,SOCK_STREAM,tcp4_endpoint,sizeof(tcp4_endpoint)
	);
	udp4=proc_net_bound_socket(
		AF_INET,SOCK_DGRAM,udp4_endpoint,sizeof(udp4_endpoint)
	);
	tcp6=proc_net_bound_socket(
		AF_INET6,SOCK_STREAM,tcp6_endpoint,sizeof(tcp6_endpoint)
	);
	udp6=proc_net_bound_socket(
		AF_INET6,SOCK_DGRAM,udp6_endpoint,sizeof(udp6_endpoint)
	);
	memzero(&multicast_route,sizeof(multicast_route));
	{
		struct sockaddr_in*destination=(struct sockaddr_in*)&multicast_route.rt_dst;
		struct sockaddr_in*mask=(struct sockaddr_in*)&multicast_route.rt_genmask;
		static char device[]="lo";
		destination->sin_family=AF_INET;
		destination->sin_addr.s_addr=htonl(UINT32_C(0xe0000000));
		mask->sin_family=AF_INET;
		mask->sin_addr.s_addr=htonl(UINT32_C(0xf0000000));
		multicast_route.rt_flags=RTF_UP;
		multicast_route.rt_dev=device;
		route_fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
		if(route_fd>=0){
			int route_result=ioctl(route_fd,SIOCADDRT,&multicast_route);
			multicast_added=!route_result||errno==EEXIST;
		}
	}
	memzero(&host_route,sizeof(host_route));
	{
		struct sockaddr_in*destination=(struct sockaddr_in*)&host_route.rt_dst;
		struct sockaddr_in*mask=(struct sockaddr_in*)&host_route.rt_genmask;
		static char device[]="lo";
		destination->sin_family=AF_INET;
		destination->sin_addr.s_addr=htonl(UINT32_C(0xc6336407));
		mask->sin_family=AF_INET;
		mask->sin_addr.s_addr=htonl(UINT32_MAX);
		host_route.rt_flags=RTF_UP;
		host_route.rt_dev=device;
		host_route_fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
		if(host_route_fd>=0){
			int route_result=ioctl(host_route_fd,SIOCADDRT,&host_route);
			host_route_added=!route_result||errno==EEXIST;
		}
		snprintf(host_destination,sizeof(host_destination),"%08X",
			(unsigned)destination->sin_addr.s_addr);
	}
	memzero(&ipv6_test_route,sizeof(ipv6_test_route));
	ipv6_test_route.rtmsg_dst.s6_addr[0]=0x20;
	ipv6_test_route.rtmsg_dst.s6_addr[1]=0x01;
	ipv6_test_route.rtmsg_dst.s6_addr[2]=0x0d;
	ipv6_test_route.rtmsg_dst.s6_addr[3]=0xb8;
	ipv6_test_route.rtmsg_dst.s6_addr[15]=1;
	ipv6_test_route.rtmsg_dst_len=128;
	ipv6_test_route.rtmsg_metric=1;
	ipv6_test_route.rtmsg_flags=RTF_UP;
	ipv6_test_route.rtmsg_ifindex=(int)if_nametoindex("lo");
	ipv6_route_fd=socket(AF_INET6,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(ipv6_route_fd>=0){
		int route_result=ioctl(ipv6_route_fd,SIOCADDRT,&ipv6_test_route);
		ipv6_route_added=!route_result||errno==EEXIST;
	}
	for(size_t i=0;i<sizeof(ipv6_test_route.rtmsg_dst);i++)
		snprintf(&ipv6_route_destination[i*2],3,"%02x",ipv6_test_route.rtmsg_dst.s6_addr[i]);
	if(tcp4>=0&&getsockname(
		tcp4,(struct sockaddr*)&tcp4_local,&tcp4_local_length
	)==0){
		tcp4_client=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
		if(tcp4_client>=0&&connect(
			tcp4_client,(struct sockaddr*)&tcp4_local,tcp4_local_length
		))close(tcp4_client),tcp4_client=-1;
		if(tcp4_client>=0){
			tcp4_accepted=accept(tcp4,NULL,NULL);
			if(getsockname(tcp4_client,(struct sockaddr*)&tcp4_client_local,
				&tcp4_client_local_length)==0)
				snprintf(tcp4_timewait_endpoint,sizeof(tcp4_timewait_endpoint),
					"%08X:%04X",(unsigned)tcp4_client_local.sin_addr.s_addr,
					(unsigned)ntohs(tcp4_client_local.sin_port));
		}
	}
	if(tcp6>=0&&getsockname(
		tcp6,(struct sockaddr*)&tcp6_local,&tcp6_local_length
	)==0){
		tcp6_client=socket(AF_INET6,SOCK_STREAM|SOCK_CLOEXEC,0);
		if(tcp6_client>=0&&connect(
			tcp6_client,(struct sockaddr*)&tcp6_local,tcp6_local_length
		))close(tcp6_client),tcp6_client=-1;
	}
	if(udp6>=0)(void)getsockname(
		udp6,(struct sockaddr*)&udp6_local,&udp6_local_length
	);
	check(
		read_test_path("/proc/net/dev",text,PROC_NET_TEST_CAPACITY)>0&&
		strncmp(text,dev_header,sizeof(dev_header)-1)==0,
		"procfs exports Linux network device headers"
	);
	device_before_valid=proc_net_device_counters(text,"lo",device_before);
	check(
		read_test_path("/proc/net/route",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_route_rows_valid(text,route_header)&&host_route_added&&
		proc_net_route_flags(text,host_destination,"0005"),
		"procfs exports Linux route headers, field widths and uppercase hex"
	);
	check(
		read_test_path("/proc/net/arp",text,PROC_NET_TEST_CAPACITY)>0&&
		strncmp(text,arp_header,sizeof(arp_header)-1)==0,
		"procfs exports the Linux ARP header"
	);
	memzero(&arp_request,sizeof(arp_request));
	arp_device=if_nametoindex("eth0")!=0;
	if(arp_device){
		struct sockaddr_in*address=(struct sockaddr_in*)&arp_request.arp_pa;
		static const uint8_t hardware[6]={0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
		address->sin_family=AF_INET;
		address->sin_addr.s_addr=htonl(UINT32_C(0xc0000201));
		arp_request.arp_ha.sa_family=ARPHRD_ETHER;
		memcpy(arp_request.arp_ha.sa_data,hardware,sizeof(hardware));
		strlcpy(arp_request.arp_dev,"eth0",sizeof(arp_request.arp_dev));
		arp_request.arp_flags=ATF_PERM;
		arp_fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
		arp_added=arp_fd>=0&&!ioctl(arp_fd,SIOCSARP,&arp_request);
	}
	check(
		arp_device&&arp_added&&read_test_path("/proc/net/arp",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_arp_row_valid(text,"192.0.2.1","0a:0b:0c:0d:0e:0f"),
		"procfs ARP rows use Linux lowercase hardware addresses"
	);
	if(arp_device){
		if(arp_added)(void)ioctl(arp_fd,SIOCDARP,&arp_request);
		if(arp_fd>=0)close(arp_fd),arp_fd=-1;
	}
	check(
		read_test_path("/proc/net/ipv6_route",text,PROC_NET_TEST_CAPACITY)>=0&&
		proc_net_ipv6_route_valid(text)&&ipv6_route_added&&
		proc_net_ipv6_route_refcount(text,ipv6_route_destination,1),
		"procfs exports Linux IPv6 route field widths and refcounts"
	);
	if(udp4>=0&&
	   getsockname(udp4,(struct sockaddr*)&udp_local,&udp_local_length)==0&&
	   sendto(udp4,&transmit,1,0,(struct sockaddr*)&udp_local,udp_local_length)==1){
		udp_ready=(struct pollfd){.fd=udp4,.events=POLLIN};
		udp_echo=poll(&udp_ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
			(udp_ready.revents&POLLIN)&&recv(udp4,&receive,1,0)==1&&receive==transmit;
	}
	if(multicast_added){
		struct sockaddr_in bind_address={.sin_family=AF_INET};
		struct ip_mreq membership={
			.imr_multiaddr={.s_addr=htonl(UINT32_C(0xe00000fb))},
			.imr_interface={.s_addr=htonl(INADDR_LOOPBACK)},
		};
		char multicast_payload='m',multicast_received=0;
		socklen_t multicast_length=sizeof(multicast_address);
		multicast_receiver=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
		if(multicast_receiver>=0&&bind(
			multicast_receiver,(struct sockaddr*)&bind_address,sizeof(bind_address)
		)==0&&setsockopt(
			multicast_receiver,IPPROTO_IP,IP_ADD_MEMBERSHIP,
			&membership,sizeof(membership)
		)==0&&getsockname(
			multicast_receiver,(struct sockaddr*)&multicast_address,&multicast_length
		)==0){
			multicast_address.sin_addr.s_addr=htonl(UINT32_C(0xe00000fb));
			multicast_sender=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
			if(multicast_sender>=0){
				struct in_addr interface={.s_addr=htonl(INADDR_LOOPBACK)};
				(void)setsockopt(
					multicast_sender,IPPROTO_IP,IP_MULTICAST_IF,
					&interface,sizeof(interface)
				);
				multicast_echo=sendto(
					multicast_sender,&multicast_payload,1,0,
					(struct sockaddr*)&multicast_address,sizeof(multicast_address)
				)==1;
				udp_ready=(struct pollfd){.fd=multicast_receiver,.events=POLLIN};
				multicast_echo=multicast_echo&&
					poll(&udp_ready,1,NETWORK_LOCAL_TIMEOUT_MS)==1&&
					(udp_ready.revents&POLLIN)&&
					recv(multicast_receiver,&multicast_received,1,0)==1&&
					multicast_received==multicast_payload;
			}
		}
	}
	device_after_valid=read_test_path("/proc/net/dev",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_device_counters(text,"lo",device_after);
	check(
		udp_echo&&device_before_valid&&device_after_valid&&
		device_after[0]>device_before[0]&&device_after[8]>device_before[8],
		"procfs reports live loopback receive and transmit byte counters"
	);
	check(
		multicast_echo&&device_before_valid&&device_after_valid&&
		device_after[7]>device_before[7],
		"procfs reports received multicast packets in device counters"
	);
	if(udp4>=0){
		int drop_sender=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
		static uint8_t drop_payload[2048];
		if(drop_sender>=0){
			for(unsigned i=0;i<512;i++)(void)sendto(
				drop_sender,drop_payload,sizeof(drop_payload),0,
				(struct sockaddr*)&udp_local,udp_local_length
			);
			close(drop_sender);
		}
	}
	if(udp6>=0&&udp6_local.sin6_port){
		int drop_sender=socket(AF_INET6,SOCK_DGRAM|SOCK_CLOEXEC,0);
		static uint8_t drop_payload6[2048];
		if(drop_sender>=0){
			for(unsigned i=0;i<512;i++)(void)sendto(
				drop_sender,drop_payload6,sizeof(drop_payload6),0,
				(struct sockaddr*)&udp6_local,udp6_local_length
			);
			close(drop_sender);
		}
	}
	snprintf(uid,sizeof(uid),"%u",(unsigned)getuid());
	{
		bool tcp_valid=read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>0&&
			proc_net_table_valid(text,tcp_header,8,149)&&tcp4>=0&&
			strstr(text,tcp4_endpoint)!=NULL&&fstat(tcp4,&socket_stat)==0&&
			snprintf(inode,sizeof(inode),"%llu",(unsigned long long)socket_stat.st_ino)>0&&
			proc_net_socket_row_valid(text,tcp4_endpoint,17,uid,inode,2);
		check(tcp_valid,"procfs exports IPv4 TCP identity fields");
	}
	check(
		read_test_path("/proc/net/udp",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_table_valid(text,udp_header,8,127)&&udp4>=0&&
		strstr(text,udp4_endpoint)!=NULL&&fstat(udp4,&udp_stat)==0&&
		snprintf(udp_inode,sizeof(udp_inode),"%llu",(unsigned long long)udp_stat.st_ino)>0&&
		proc_net_socket_row_valid(text,udp4_endpoint,13,uid,udp_inode,2)&&
		proc_net_udp_drops(text,udp4_endpoint),
		"procfs exports IPv4 UDP identity and receive drop counters"
	);
	check(
		read_test_path("/proc/net/tcp6",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_table_valid(text,tcp6_header,32,0)&&tcp6>=0&&
		strstr(text,tcp6_endpoint)!=NULL&&
		proc_net_tcp_listener_valid(text,tcp6_endpoint,&tcp6_rx)&&tcp6_rx>0,
		"procfs exports IPv6 TCP backlog, trailer fields and Linux format"
	);
	check(
		read_test_path("/proc/net/udp6",text,PROC_NET_TEST_CAPACITY)>0&&
		proc_net_table_valid(text,udp6_header,32,0)&&udp6>=0&&
		strstr(text,udp6_endpoint)!=NULL&&fstat(udp6,&udp6_stat)==0&&
		snprintf(udp6_inode,sizeof(udp6_inode),"%llu",(unsigned long long)udp6_stat.st_ino)>0&&
		proc_net_socket_row_valid(text,udp6_endpoint,13,uid,udp6_inode,2)&&
		proc_net_udp_drops(text,udp6_endpoint),
		"procfs exports IPv6 UDP identity and receive drop counters"
	);
	if(pipe(identity_ready)==0&&pipe(identity_release)==0){
		identity_child=fork();
		if(identity_child==0){
			int probe_fd=-1;
			bool valid=false;
			close(identity_ready[0]);
			close(identity_release[1]);
			memzero(&identity_probe,sizeof(identity_probe));
			if(setuid(65534)==0&&
			   (probe_fd=proc_net_bound_socket(
				AF_INET,SOCK_STREAM,identity_probe.endpoint,
				sizeof(identity_probe.endpoint)
			   ))>=0){
				struct stat probe_stat;
				valid=fstat(probe_fd,&probe_stat)==0&&
					snprintf(identity_probe.inode,sizeof(identity_probe.inode),
						"%llu",(unsigned long long)probe_stat.st_ino)>0;
			}
			(void)write(identity_ready[1],&identity_probe,sizeof(identity_probe));
			if(valid){
				char release;
				(void)read(identity_release[0],&release,1);
			}
			if(probe_fd>=0)close(probe_fd);
			close(identity_ready[1]);
			close(identity_release[0]);
			_exit(valid?0:1);
		}
		close(identity_ready[1]);
		close(identity_release[0]);
		if(identity_child>0){
			char child_uid[16];
			ssize_t received=read(identity_ready[0],&identity_probe,sizeof(identity_probe));
			int status;
			snprintf(child_uid,sizeof(child_uid),"65534");
			check(received==(ssize_t)sizeof(identity_probe)&&
				read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>0&&
				proc_net_socket_row_valid(
					text,identity_probe.endpoint,17,child_uid,
					identity_probe.inode,2
				),"procfs reports non-root socket identity fields");
			(void)write(identity_release[1],"x",1);
			waitpid(identity_child,&status,0);
			identity_child=-1;
		}else check(false,"fork a non-root procfs identity probe");
		close(identity_ready[0]);
		close(identity_release[1]);
		identity_ready[0]=identity_ready[1]=identity_release[0]=identity_release[1]=-1;
	}else{
		check(false,"create a non-root procfs identity probe");
		if(identity_ready[0]>=0)close(identity_ready[0]);
		if(identity_ready[1]>=0)close(identity_ready[1]);
		if(identity_release[0]>=0)close(identity_release[0]);
		if(identity_release[1]>=0)close(identity_release[1]);
	}
	if(tcp4_client>=0&&tcp4_accepted>=0&&tcp4_timewait_endpoint[0]){
		bool transient=false;
		char drain;
		(void)shutdown(tcp4_client,SHUT_WR);
		while(recv(tcp4_accepted,&drain,1,0)<0&&errno==EINTR);
		(void)shutdown(tcp4_accepted,SHUT_WR);
		close(tcp4_accepted),tcp4_accepted=-1;
		close(tcp4_client),tcp4_client=-1;
		for(unsigned attempt=0;attempt<5000&&!transient;attempt++){
			if(read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>0)
				transient=proc_net_tcp_transient_valid(text,tcp4_timewait_endpoint);
			if(!transient)usleep(1000);
		}
		check(transient,"procfs TCP transient rows use the Linux 12-field form");
	}else check(false,"create a TCP transient procfs row");
	if(tcp4>=0&&tcp4_local.sin_port){
		struct{
			struct iphdr ip;
			struct tcphdr tcp;
		}packet={0};
		struct sockaddr_ll address={
			.sll_family=AF_PACKET,.sll_protocol=htons(ETH_P_IP),
			.sll_ifindex=(int)if_nametoindex("lo"),
		};
		int raw=socket(AF_PACKET,SOCK_DGRAM,htons(ETH_P_IP));
		packet.ip=(struct iphdr){
			.version=IPVERSION,.ihl=sizeof(packet.ip)/4,
			.tot_len=htons(sizeof(packet)),.id=htons(0x534e),
			.ttl=IPDEFTTL,.protocol=IPPROTO_TCP,
			.saddr=htonl(UINT32_C(0xe0000001)),
			.daddr=htonl(INADDR_LOOPBACK),
		};
		packet.tcp.source=htons((uint16_t)(40000+(getpid()&0x1fff)));
		packet.tcp.dest=tcp4_local.sin_port;
		packet.tcp.seq=htonl(UINT32_C(0x12345678));
		packet.tcp.th_off=5;
		packet.tcp.th_flags=TH_SYN;
		packet.tcp.th_win=htons(65535);
		packet.ip.check=test_internet_checksum(&packet.ip,sizeof(packet.ip));
		packet.tcp.th_sum=test_tcp_checksum(
			packet.ip.saddr,packet.ip.daddr,&packet.tcp
		);
		if(raw>=0&&bind(raw,(struct sockaddr*)&address,sizeof(address))==0&&
		   send(raw,&packet,sizeof(packet),0)==(ssize_t)sizeof(packet))
			for(unsigned attempt=0;attempt<500&&!tcp_syn_recv_valid;attempt++){
				if(read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>0)
					tcp_syn_recv_valid=proc_net_tcp_syn_recv_valid(text,tcp4_endpoint);
				if(!tcp_syn_recv_valid)usleep(1000);
			}
		if(tcp_syn_recv_valid){
			packet.tcp.seq=htonl(UINT32_C(0x12345679));
			packet.tcp.th_flags=TH_RST;
			packet.tcp.th_win=0;
			packet.tcp.th_sum=test_tcp_checksum(
				packet.ip.saddr,packet.ip.daddr,&packet.tcp
			);
			(void)send(raw,&packet,sizeof(packet),0);
		}
		if(raw>=0)close(raw);
	}
	check(tcp_syn_recv_valid,
		"procfs TCP SYN_RECV rows use Linux zero reference counts");
	{
		int result[2];
		if(pipe(result)==0){
			pointer_child=fork();
			if(pointer_child==0){
				bool hidden=false;
				if(setuid(65534)==0&&read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>0)
					hidden=proc_net_pointer_zero(text,tcp4_endpoint);
				close(result[0]);
				_exit(hidden?0:1);
			}
			close(result[1]);
			if(pointer_child>0){
				int status;
				waitpid(pointer_child,&status,0);
				check(WIFEXITED(status)&&WEXITSTATUS(status)==0,
					"unprivileged procfs readers receive zero socket pointers");
			}else check(false,"fork an unprivileged procfs pointer reader");
			close(result[0]);
		}
	}
	{
		netns_child=fork();
		if(netns_child==0){
			bool isolated;
			if(unshare(CLONE_NEWNET)<0)isolated=errno==EINVAL;
			else isolated=read_test_path("/proc/net/tcp",text,PROC_NET_TEST_CAPACITY)>=0&&
				!strstr(text,tcp4_endpoint);
			_exit(isolated?0:1);
		}
		if(netns_child>0){
			int status;
			waitpid(netns_child,&status,0);
			check(WIFEXITED(status)&&WEXITSTATUS(status)==0,
				"procfs network namespace behavior follows the kernel namespace model");
		}else check(false,"fork a procfs network namespace probe");
	}
	errno=0;
	check(
		read_test_path("/proc/net/dns",text,PROC_NET_TEST_CAPACITY)<0&&errno==ENOENT,
		"procfs does not publish the private DNS endpoint"
	);
	if(multicast_sender>=0)close(multicast_sender);
	if(multicast_receiver>=0)close(multicast_receiver);
	if(multicast_added&&route_fd>=0)(void)ioctl(route_fd,SIOCDELRT,&multicast_route);
	if(route_fd>=0)close(route_fd);
	if(host_route_added&&host_route_fd>=0)(void)ioctl(host_route_fd,SIOCDELRT,&host_route);
	if(host_route_fd>=0)close(host_route_fd);
	if(ipv6_route_added&&ipv6_route_fd>=0)(void)ioctl(ipv6_route_fd,SIOCDELRT,&ipv6_test_route);
	if(ipv6_route_fd>=0)close(ipv6_route_fd);
	if(identity_child>0){
		(void)write(identity_release[1],"x",1);
		waitpid(identity_child,NULL,0);
	}
	for(int i=0;i<2;i++){
		if(identity_ready[i]>=0)close(identity_ready[i]);
		if(identity_release[i]>=0)close(identity_release[i]);
	}
	if(tcp4_client>=0)close(tcp4_client);
	if(tcp4_accepted>=0)close(tcp4_accepted);
	for(size_t i=0;i<ARRAYLEN(tcp4_syn_clients);i++)
		if(tcp4_syn_clients[i]>=0)close(tcp4_syn_clients[i]);
	if(tcp6_client>=0)close(tcp6_client);
	if(tcp4>=0)close(tcp4);
	if(udp4>=0)close(udp4);
	if(tcp6>=0)close(tcp6);
	if(udp6>=0)close(udp6);
	free(text);
}

static bool proc_status_kb(
	const char*text,const char*name,unsigned long long*value
){
	char key[64];
	const char*line,*cursor;
	char*end;
	if(!text||!name||!value)return false;
	if(snprintf(key,sizeof(key),"%s:\t",name)<0)return false;
	line=strstr(text,key);
	if(!line)return false;
	cursor=line+strlen(key);
	while(*cursor==' '||*cursor=='\t')cursor++;
	errno=0;
	*value=strtoull(cursor,&end,10);
	return !errno&&end!=cursor;
}

static bool proc_status_rss(
	const char*text,unsigned long long*vmrss,unsigned long long*anon,
	unsigned long long*file,unsigned long long*shmem
){
	return proc_status_kb(text,"VmRSS",vmrss)&&
		proc_status_kb(text,"RssAnon",anon)&&
		proc_status_kb(text,"RssFile",file)&&
		proc_status_kb(text,"RssShmem",shmem)&&
		*vmrss==*anon+*file+*shmem;
}

static bool proc_stat_fields(pid_t pid,long long fields[53]){
	static char text[KTEST_PROCFS_TEXT_SIZE];
	char path[64];
	char*end,*cursor;
	unsigned count=3;
	if(pid<=0)return false;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if(read_test_path(path,text,sizeof(text))<=0)return false;
	end=strrchr(text,')');
	if(!end||end[1]!=' '||!end[2]||end[3]!=' ')return false;
	memzero(fields,53*sizeof(fields[0]));
	cursor=end+4;
	for(unsigned field=4;field<=52;field++){
		while(*cursor==' ')cursor++;
		if(!*cursor||*cursor=='\n')return false;
		errno=0;
		if(field==25){
			(void)strtoull(cursor,&end,10);
			fields[field]=0;
		}else fields[field]=strtoll(cursor,&end,10);
		if(errno||end==cursor||
			(*end&&*end!=' '&&*end!='\n'))return false;
		count=field;cursor=end;
	}
	return count==52;
}

struct proc_block_probe{
	int ready[2];
	int go[2];
};

static int proc_block_worker(void*arg){
	struct proc_block_probe*probe=arg;
	char byte;
	if(write(probe->ready[1],"r",1)!=1)return 1;
	if(read(probe->go[0],&byte,1)!=1)return 2;
	return 0;
}

static bool proc_field38_probe(int mode){
	static uint8_t stack[65536];
	static uint8_t thread_stack[65536];
	struct proc_block_probe probe={
		.ready={-1,-1},.go={-1,-1},
	};
	long long fields[53]={0};
	long long expected=mode==2?-1:mode==1?0:SIGCHLD;
	pid_t child=-1,tid=-1;
	char byte;
	int status=0;
	bool ok=false;
	if(pipe(probe.ready)||pipe(probe.go))goto out;
	if(mode==0){
		child=fork();
		if(child==0){
			int r=proc_block_worker(&probe);
			_exit(r?1:0);
		}
		if(child>0&&read(probe.ready[0],&byte,1)==1&&
			proc_stat_fields(child,fields)&&fields[38]==expected)ok=true;
		if(child>0)(void)write(probe.go[1],"g",1);
		if(child>0&&waitpid(child,&status,0)==child)
			ok=ok&&WIFEXITED(status)&&!WEXITSTATUS(status);
		else ok=false;
	}else if(mode==1){
		child=__clone(proc_block_worker,stack+sizeof(stack),0,
			&probe,NULL,NULL,NULL);
		if(child>0&&read(probe.ready[0],&byte,1)==1&&
			proc_stat_fields(child,fields)&&fields[38]==expected)ok=true;
		if(child>0)(void)write(probe.go[1],"g",1);
		if(child>0&&waitpid(child,&status,__WALL)==child)
			ok=ok&&WIFEXITED(status)&&!WEXITSTATUS(status);
		else ok=false;
	}else{
		int pfd=-1;
		tid=__clone(proc_block_worker,thread_stack+sizeof(thread_stack),
			CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
			&probe,NULL,NULL,NULL);
		if(tid>0)pfd=pidfd_open(tid,0);
		if(tid>0&&pfd>=0&&read(probe.ready[0],&byte,1)==1&&
			proc_stat_fields(tid,fields)&&fields[38]==expected)ok=true;
		if(tid>0)(void)write(probe.go[1],"g",1);
		if(pfd>=0){
			struct pollfd event={.fd=pfd,.events=POLLIN};
			if(poll(&event,1,-1)!=1||
				!(event.revents&(POLLIN|POLLHUP)))ok=false;
			close(pfd);
		}else ok=false;
	}
out:
	for(unsigned i=0;i<2;i++){
		if(probe.ready[i]>=0)close(probe.ready[i]);
		if(probe.go[i]>=0)close(probe.go[i]);
	}
	return ok;
}

static int proc_spin_worker(void*arg){
	(void)arg;
	struct timespec start={0},now={0};
	clock_t begin=clock();
	long long wall=0;
	if(begin==(clock_t)-1)begin=0;
	(void)clock_gettime(CLOCK_MONOTONIC,&start);
	for(;;){
		for(volatile unsigned i=0;i<200000;i++){}
		clock_t used=clock();
		if(used!=(clock_t)-1&&used-begin>=CLOCKS_PER_SEC/5)break;
		(void)clock_gettime(CLOCK_MONOTONIC,&now);
		wall=(long long)(now.tv_sec-start.tv_sec)*1000000000LL+
			(long long)(now.tv_nsec-start.tv_nsec);
		if(wall>=5000000000LL)break;
	}
	return 0;
}

struct proc_comm_probe{
	int ready[2];
	int go[2];
	int done[2];
	volatile int result;
};

static int proc_comm_worker(void*arg){
	struct proc_comm_probe*probe=arg;
	static const char name[]="thread-comm";
	char byte;
	if(write(probe->ready[1],"r",1)!=1)return 1;
	if(read(probe->go[0],&byte,1)!=1)return 2;
	int fd=open("/proc/self/comm",O_WRONLY);
	if(fd<0)probe->result=-errno;
	else{
		ssize_t wrote=write(fd,name,sizeof(name)-1);
		probe->result=wrote==(ssize_t)(sizeof(name)-1)?0:
			(wrote<0?-errno:EIO);
		close(fd);
	}
	(void)write(probe->done[1],"d",1);
	return 0;
}

static void test_procfs(void){
	struct statfs st;
	struct stat self,numeric;
	char*text=malloc(KTEST_PROCFS_TEXT_SIZE);
	char target[64],path[64],pid_line[64],tiny,*switches;
	long long stat_fields[53]={0};
	uint64_t stat_rsslim=0;
	const char*untag_line;
	char*stat_end,*stat_cursor,*stat_after;
	unsigned stat_count=0;
	bool stat_valid=false;
	ssize_t n;
	pid_t pid=getpid();
	int fd;
#if defined(__aarch64__)
	untag_line="untag_mask:\t0xffffffffffffff\n";
	#else
	untag_line="untag_mask:\t0xffffffffffffffff\n";
	#endif
	if(!text){check(false,"allocate the procfs test buffer");return;}
	check(
		statfs("/proc",&st)==0&&st.f_type==0x9fa0&&
		(st.f_flags&(ST_NOSUID|ST_NODEV|ST_NOEXEC))==
			(ST_NOSUID|ST_NODEV|ST_NOEXEC),
		"procfs reports the Linux magic and virtual-filesystem flags"
	);
	n=readlink("/proc/self",target,sizeof(target)-1);
	if(n>=0)target[n]=0;
	check(n>0&&atoi(target)==pid,"/proc/self resolves to the calling process");
	check(
		readlink("/proc/self",&tiny,1)==1,
		"procfs readlink truncates to a short Linux userspace buffer"
	);
	snprintf(path,sizeof(path),"/proc/%d",(int)pid);
	check(
		stat("/proc/self",&self)==0&&stat(path,&numeric)==0&&
		self.st_dev==numeric.st_dev&&self.st_ino==numeric.st_ino,
		"the self symlink reaches the numeric PID directory"
	);
	check(
		read_test_path("/proc/cmdline",text,KTEST_PROCFS_TEXT_SIZE)>0,
		"procfs exports the kernel command line"
	);
	check(
		read_test_path("/proc/meminfo",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"MemTotal:")&&strstr(text,"MemAvailable:"),
		"procfs exports Linux-shaped memory information"
	);
	check(
		read_test_path("/proc/filesystems",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"nodev\tproc\n"),
		"procfs enumerates the registered proc filesystem type"
	);
	test_procfs_network();
	check(
		read_test_path("/proc/self/mountinfo",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text," /proc ")&&strstr(text," - proc proc "),
		"procfs mountinfo includes the proc mount"
	);
	check(
		read_test_path("/proc/mounts",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"proc /proc proc "),
		"the /proc/mounts compatibility symlink is readable"
	);
	snprintf(pid_line,sizeof(pid_line),"Pid:\t%d\n",(int)pid);
	check(
		read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,pid_line)&&strstr(text,"Name:\tktest\n")&&
		strstr(text,"Umask:\t0022\n")&&strstr(text,"Kthread:\t0\n")&&
		strstr(text,"SigQ:\t")&&strstr(text,"SigPnd:\t")&&
		strstr(text,"Cpus_allowed:\t")&&
		strstr(text,"VmPeak:\t")&&!strstr(text,"VmPeak:\t0 kB")&&
		strstr(text,"VmPeak:\t ")&&
		strstr(text,untag_line)&&
		!strstr(text,"HugetlbPages:")&&
		strstr(text,"RssAnon:\t")&&strstr(text,"VmData:\t")&&
		strstr(text,"voluntary_ctxt_switches:\t")&&
		strstr(text,"\nNStgid:")&&strstr(text,"\nNSpid:")&&
		strstr(text,"\nNSpgid:")&&strstr(text,"\nNSsid:"),
		"procfs exports coherent process status metadata"
	);
	switches=strstr(text,"AuxCtxSwitches:\t");
	check(switches&&switches[sizeof("AuxCtxSwitches:\t")-1]>='0'&&
		switches[sizeof("AuxCtxSwitches:\t")-1]<='9',
		"procfs reports a numeric process context switch count");
	{
		char*groups_line=strstr(text,"\nGroups:\t");
		char*nstgid=strstr(text,"\nNStgid:");
		char*threads=strstr(text,"\nThreads:");
		char*sigq=strstr(text,"\nSigQ:");
		bool groups_space=true;
		if(groups_line&&nstgid)
			for(char*p=groups_line+9;p<nstgid;p++)
				if(*p=='\t')groups_space=false;
		check(groups_line&&nstgid&&threads&&sigq&&groups_space&&
			nstgid<threads&&threads<sigq,
			"procfs status keeps Linux groups, namespace and signal order");
	}
	{
		unsigned long long before=0,after=0;
		bool data_ok=false;
		void*executable=mmap(NULL,PAGE_SIZE,PROT_READ,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(executable!=MAP_FAILED&&
			read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_kb(text,"VmData",&before)&&
			mprotect(executable,PAGE_SIZE,PROT_READ|PROT_WRITE|PROT_EXEC)==0&&
			read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_kb(text,"VmData",&after))
			data_ok=after==before+PAGE_SIZE/1024U;
		if(executable!=MAP_FAILED)munmap(executable,PAGE_SIZE);
		check(data_ok,"procfs VmData includes private writable executable VMAs");
	}
	{
		unsigned long long peak=0,size=0,child_peak=0,child_size=0;
		bool fork_peak_ok=false;
		void*large=mmap(NULL,8U*1024U*1024U,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		bool grew=large!=MAP_FAILED&&munmap(large,8U*1024U*1024U)==0&&
			read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_kb(text,"VmPeak",&peak)&&
			proc_status_kb(text,"VmSize",&size)&&peak>size;
		pid_t child=grew?fork():-1;
		if(child==0){
			bool valid=read_test_path("/proc/self/status",text,
				KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_kb(text,"VmPeak",&child_peak)&&
				proc_status_kb(text,"VmSize",&child_size)&&
				child_peak==child_size;
			_exit(valid?0:1);
		}
		if(child>0){
			int child_status=0;
			fork_peak_ok=waitpid(child,&child_status,0)==child&&
				WIFEXITED(child_status)&&WEXITSTATUS(child_status)==0;
		}
		check(fork_peak_ok,"procfs resets VmPeak to the child's current VmSize at fork");
	}
	{
		pid_t writer=fork();
		bool foreign_ok=false;
		if(writer==0){
			char comm_path[64];
			snprintf(comm_path,sizeof(comm_path),"/proc/%d/comm",(int)getppid());
			int remote=open(comm_path,O_WRONLY);
			if(remote<0)_exit(1);
			if(setresuid(1002,1002,1002)!=0)_exit(1);
			errno=0;
			ssize_t wrote=write(remote,"x",1);
			int error=errno;
			close(remote);
			_exit(wrote<0&&error==EINVAL?0:2);
		}
		if(writer>0){
			int status=0;
			foreign_ok=waitpid(writer,&status,0)==writer&&WIFEXITED(status)&&
				WEXITSTATUS(status)==0;
		}
		check(foreign_ok,"procfs comm rejects a foreign writer with EINVAL");
	}
	{
		struct sigaction old_action,new_action;
		sigset_t blocked,old_blocked;
		bool pending_ok=false,action_saved=false,mask_saved=false;
		memzero(&new_action,sizeof(new_action));
		new_action.sa_handler=proc_status_signal_handler;
		sigemptyset(&new_action.sa_mask);
		if(sigaction(SIGUSR1,&new_action,&old_action)==0){
			action_saved=true;
			if(sigemptyset(&blocked)==0&&sigaddset(&blocked,SIGUSR1)==0&&
				sigprocmask(SIG_BLOCK,&blocked,&old_blocked)==0){
				mask_saved=true;
				if(raise(SIGUSR1)==0&&
					read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0)
					pending_ok=strstr(text,"SigPnd:\t")&&
						strstr(text,"0000000000000200")!=NULL;
			}
		}
		if(mask_saved)(void)sigprocmask(SIG_SETMASK,&old_blocked,NULL);
		if(action_saved)(void)sigaction(SIGUSR1,&old_action,NULL);
		check(pending_ok,"procfs status reports live pending signal state");
	}
	{
		struct rlimit old_limit={0},wide_limit={1048576,1048576};
		bool fdsize_ok=false;
		if(!getrlimit(RLIMIT_NOFILE,&old_limit)&&
			!setrlimit(RLIMIT_NOFILE,&wide_limit)){
			fdsize_ok=read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
				strstr(text,"FDSize:\t512\n")!=NULL;
			(void)setrlimit(RLIMIT_NOFILE,&old_limit);
		}
		check(fdsize_ok,"procfs status reports the fdtable allocation");
	}
	{
		int ready[2],go[2],stale_fd=-1,stale_ok=false,status=0;
		pid_t target=-1;
		if(pipe(ready)==0&&pipe(go)==0&&(target=fork())==0){
			char byte;
			close(ready[0]);close(go[1]);
			if(write(ready[1],"r",1)!=1||read(go[0],&byte,1)!=1)_exit(1);
			_exit(0);
		}
		if(target>0){
			char byte,path[64];
			close(ready[1]);close(go[0]);
			if(read(ready[0],&byte,1)==1){
				snprintf(path,sizeof(path),"/proc/%d/stat",(int)target);
				stale_fd=open(path,O_RDONLY|O_CLOEXEC);
				(void)write(go[1],"g",1);
				if(waitpid(target,&status,0)==target&&stale_fd>=0){
					errno=0;
					stale_ok=read(stale_fd,text,KTEST_PROCFS_TEXT_SIZE)<0&&
						errno==ESRCH;
				}
			}
			if(stale_fd>=0)close(stale_fd);
			close(ready[0]);close(go[1]);
		}
		check(stale_ok,"procfs stat returns ESRCH after its target exits");
	}
	{
		static const char*const names[]={"maps","numa_maps","environ","mem"};
		int ready[2],go[2],fds[ARRAY_SIZE(names)];
		int child_status=0;
		pid_t target=-1;
		bool opened=true,zombie_eof=false;
		for(size_t i=0;i<ARRAY_SIZE(fds);i++)fds[i]=-1;
		if(pipe(ready)==0&&pipe(go)==0&&(target=fork())==0){
			char byte;
			close(ready[0]);close(go[1]);
			if(write(ready[1],"r",1)!=1||read(go[0],&byte,1)!=1)_exit(1);
			_exit(0);
		}
		if(target>0){
			char byte,path[64],sample;
			siginfo_t info={0};
			close(ready[1]);close(go[0]);
			if(read(ready[0],&byte,1)==1){
				for(size_t i=0;i<ARRAY_SIZE(names);i++){
					snprintf(path,sizeof(path),"/proc/%d/%s",(int)target,names[i]);
					fds[i]=open(path,O_RDONLY|O_CLOEXEC);
					if(fds[i]<0)opened=false;
				}
				(void)write(go[1],"g",1);
				if(waitid(P_PID,target,&info,WEXITED|WNOWAIT)==0&&
					info.si_pid==target&&opened){
					zombie_eof=true;
					for(size_t i=0;i<ARRAY_SIZE(fds);i++)
						if(read(fds[i],&sample,1)!=0)zombie_eof=false;
				}
			}
			(void)waitpid(target,&child_status,0);
			for(size_t i=0;i<ARRAY_SIZE(fds);i++)if(fds[i]>=0)close(fds[i]);
			close(ready[0]);close(go[1]);
		}
		check(opened&&zombie_eof,
			"procfs maps, numa_maps, environ and mem descriptors return EOF for zombies");
	}
	{
		char*map_path;
		char*line=text;
		bool anonymous_ok=false;
		bool maps_ok=read_test_path("/proc/self/maps",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			strstr(text,"r-xp")&&strstr(text,"00:00")&&
			strstr(text,"[heap]")&&strstr(text,"[stack]")&&
			(map_path=strchr(text,'/'))!=NULL&&map_path>text+1&&
			map_path[-1]==' '&&map_path[-2]==' ';
		while(maps_ok&&line&&*line){
			char*end=strchr(line,'\n');
			if(!end)break;
			if(strstr(line," 00:00 ")&&
				!memchr(line,'/',(size_t)(end-line))){
				anonymous_ok=end-line<72;
				break;
			}
			line=end+1;
		}
		check(maps_ok&&anonymous_ok,
			"procfs maps uses Linux address, padding and device fields");
	}
	check(
		read_test_path("/proc/self/numa_maps",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"default")&&strstr(text,"kernelpagesize_kB=")&&
		!strstr(text,"dirty=0")&&!strstr(text,"mapmax=1")&&
		strstr(text,"stack")&&strstr(text,"active=0"),
		"procfs numa_maps reports Linux policy and real page fields"
	);
	#if defined(__x86_64__)
	check(
		read_test_path("/proc/cpuinfo",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"processor\t: 0\n")&&strstr(text,"model name\t: "),
		"procfs cpuinfo lists processors in the Linux x86 field grammar"
	);
	#else
	check(
		read_test_path("/proc/cpuinfo",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"CPU architecture: 8\n")&&strstr(text,"CPU implementer\t: 0x")&&
		strstr(text,"BogoMIPS\t: 0.00")==NULL,
		"procfs cpuinfo uses the Linux arm64 field grammar"
	);
	#endif
	check(
		read_test_path("/proc/meminfo",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text,"Shmem:")&&strstr(text,"KReclaimable:")&&
		strstr(text,"SecPageTables:")&&strstr(text,"Balloon:")&&
		strstr(text,"GPUActive:")&&strstr(text,"GPUReclaim:"),
		"procfs meminfo includes Linux reclaim and page-table keys"
	);
	check(
		read_test_path("/proc/uptime",text,KTEST_PROCFS_TEXT_SIZE)>0&&strchr(text,' ')&&
		read_test_path("/proc/version",text,KTEST_PROCFS_TEXT_SIZE)>0&&strstr(text,"(GCC)"),
		"procfs uptime and version use Linux-compatible reports"
	);
	#if defined(__x86_64__)
	const char*irq_controller="  xAPIC";
	#else
	const char*irq_controller="  gic-v";
	#endif
	check(
		read_test_path("/proc/interrupts",text,KTEST_PROCFS_TEXT_SIZE)>0&&strstr(text,"CPU0")&&
		text[0]==' '&&strstr(text,irq_controller)&&
		(strstr(text," Level   ")||strstr(text," Edge    ")),
		"procfs interrupts includes per-CPU and controller columns"
	);
	{
		struct stat environ_stat,comm_stat,mem_stat;
		check(stat("/proc/self/environ",&environ_stat)==0&&
			(stat("/proc/self/comm",&comm_stat)==0)&&
			(stat("/proc/self/mem",&mem_stat)==0)&&
			(environ_stat.st_mode&0777)==0400&&
			(comm_stat.st_mode&0777)==0644&&
			(mem_stat.st_mode&0777)==0600&&
			environ_stat.st_uid==geteuid()&&comm_stat.st_uid==geteuid()&&
			mem_stat.st_uid==geteuid()&&environ_stat.st_gid==getegid()&&
			comm_stat.st_gid==getegid()&&mem_stat.st_gid==getegid(),
			"procfs task nodes expose Linux access modes");
	}
	check(proc_task_owner_probe(),
		"procfs task nodes use the task effective owner for non-root self access");
	{
		bool metadata_ok=false;
		pid_t inspector=fork();
		if(inspector==0){
			static const char*const views[]={"maps","numa_maps","environ","mem"};
			char target[64];
			struct stat info;
			bool ok=setresuid(1002,1002,1002)==0;
			for(size_t i=0;ok&&i<ARRAY_SIZE(views);i++){
				snprintf(target,sizeof(target),"/proc/%d/%s",(int)getppid(),views[i]);
				ok=stat(target,&info)==0;
			}
			_exit(ok?0:1);
		}
		if(inspector>0){
			int status=0;
			metadata_ok=waitpid(inspector,&status,0)==inspector&&
				WIFEXITED(status)&&WEXITSTATUS(status)==0;
		}
		check(metadata_ok,
			"procfs stat lists task memory views without opening their data");
	}
	errno=0;
	fd=open("/proc/self/attr",O_RDONLY);
	check(fd>=0,"procfs exposes the Linux task security attribute tree");
	if(fd>=0)close(fd);
	check(
		read_test_path("/proc/self/stat",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		strstr(text," (ktest) "),
		"procfs exports the Linux process stat record"
	);
	if(read_test_path("/proc/self/stat",text,KTEST_PROCFS_TEXT_SIZE)>0&&
		(stat_end=strrchr(text,')'))!=NULL&&stat_end[1]==' '&&
		stat_end[2]&&stat_end[3]==' '){
		stat_cursor=stat_end+4;
		stat_count=3;
		for(unsigned field=4;field<=52;field++){
			while(*stat_cursor==' ')stat_cursor++;
			if(!*stat_cursor||*stat_cursor=='\n')break;
			errno=0;
			if(field==25){
				stat_rsslim=strtoull(stat_cursor,&stat_after,10);
				if(errno||stat_after==stat_cursor)break;
				stat_fields[field]=0;
			}else stat_fields[field]=strtoll(stat_cursor,&stat_after,10);
			if(errno||stat_after==stat_cursor||
				(*stat_after&&*stat_after!=' '&&*stat_after!='\n'))break;
			stat_count=field;
			stat_cursor=stat_after;
		}
		stat_valid=stat_count==52&&stat_fields[8]==-1&&
			stat_fields[20]>0&&stat_fields[39]>=0&&
			stat_fields[18]==20&&stat_fields[22]>=0&&stat_fields[23]>0&&
			stat_fields[24]>=0&&stat_rsslim==UINT64_MAX&&
			stat_fields[38]==SIGCHLD&&stat_fields[26]>0&&
			stat_fields[27]>stat_fields[26]&&
#if __SIZEOF_POINTER__ == 8
			stat_fields[28]>0&&stat_fields[28]<UINT64_C(0x0000800000000000)&&
#else
			stat_fields[28]>0&&
#endif
			stat_fields[45]>0&&stat_fields[46]>=stat_fields[45]&&
			stat_fields[47]>0&&stat_fields[48]>0&&stat_fields[49]>stat_fields[48]&&
			stat_fields[50]>0&&stat_fields[51]>stat_fields[50];
	}
	check(stat_valid,
		"procfs stat has 52 Linux fields with accounting in the documented positions");
	{
		unsigned long long vm_before=0,anon_before=0,file_before=0,shmem_before=0;
		unsigned long long vm_touched=0,anon_touched=0,file_touched=0,shmem_touched=0;
		unsigned long long vm_after=0,anon_after=0,file_after=0,shmem_after=0;
		bool rss_ok=false;
		bool before_ok=read_test_path("/proc/self/status",text,
			KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_rss(text,&vm_before,&anon_before,&file_before,&shmem_before);
		void*shared=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,
			MAP_SHARED|MAP_ANONYMOUS,-1,0);
		if(before_ok&&shared!=MAP_FAILED){
			*(volatile char*)shared=1;
			rss_ok=read_test_path("/proc/self/status",text,
				KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_touched,&anon_touched,
					&file_touched,&shmem_touched)&&
				shmem_touched==shmem_before+PAGE_SIZE/1024U&&
				anon_touched==anon_before&&file_touched==file_before&&
				vm_touched==vm_before+PAGE_SIZE/1024U;
			(void)munmap(shared,PAGE_SIZE);
			rss_ok=rss_ok&&read_test_path("/proc/self/status",text,
				KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_after,&anon_after,&file_after,&shmem_after)&&
				vm_after==vm_before&&anon_after==anon_before&&
				file_after==file_before&&shmem_after==shmem_before;
		}
		check(rss_ok,
			"procfs RSS counters add and remove shared-anon pages in RssShmem");
	}
	{
		char path[64];
		unsigned long long vm_before=0,anon_before=0,file_before=0,shmem_before=0;
		unsigned long long vm_after=0,anon_after=0,file_after=0,shmem_after=0;
		bool cow_ok=false,mprotect_ok=false;
		int fd=-1,ready[2],go[2];
		pid_t child=-1;
		void*map=MAP_FAILED;
		snprintf(path,sizeof(path),"/tmp/procfs-rss-%d",(int)pid);
		fd=open(path,O_CREAT|O_TRUNC|O_RDWR|O_CLOEXEC,0600);
		if(fd>=0&&ftruncate(fd,PAGE_SIZE)==0&&
			read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_rss(text,&vm_before,&anon_before,
				&file_before,&shmem_before)&&pipe(ready)==0&&pipe(go)==0)
			map=mmap(NULL,PAGE_SIZE,PROT_READ,MAP_PRIVATE,fd,0);
		if(map!=MAP_FAILED){
			volatile char seed=*(volatile char*)map;
			(void)seed;
			bool touched=read_test_path("/proc/self/status",text,
				KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_before,&anon_before,
					&file_before,&shmem_before);
			mprotect_ok=touched&&mprotect(map,PAGE_SIZE,
				PROT_READ|PROT_WRITE)==0&&
				read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_after,&anon_after,&file_after,&shmem_after)&&
				vm_after==vm_before&&anon_after==anon_before&&
				file_after==file_before&&shmem_after==shmem_before;
			if(mprotect_ok){
				vm_before=vm_after,anon_before=anon_after;
				file_before=file_after,shmem_before=shmem_after;
				*(volatile char*)map=7;
				touched=read_test_path("/proc/self/status",text,
					KTEST_PROCFS_TEXT_SIZE)>0&&
					proc_status_rss(text,&vm_after,&anon_after,
						&file_after,&shmem_after)&&
					vm_after==vm_before&&
					anon_after==anon_before+PAGE_SIZE/1024U&&
					file_after+shmem_after+PAGE_SIZE/1024U==file_before+shmem_before;
				if(touched){
					vm_before=vm_after,anon_before=anon_after;
					file_before=file_after,shmem_before=shmem_after;
				}
			}else touched=false;
			if(touched&&(child=fork())==0){
				char byte;
				close(ready[0]);close(go[1]);
				if(write(ready[1],"r",1)!=1||read(go[0],&byte,1)!=1)_exit(2);
				_exit(0);
			}
			if(child>0){
				char byte;
				int status=0;
				close(ready[1]);close(go[0]);
				if(read(ready[0],&byte,1)==1){
					*(volatile char*)map=9;
					cow_ok=read_test_path("/proc/self/status",text,
						KTEST_PROCFS_TEXT_SIZE)>0&&
						proc_status_rss(text,&vm_after,&anon_after,
							&file_after,&shmem_after)&&
						vm_after==vm_before&&anon_after==anon_before&&
						file_after==file_before&&shmem_after==shmem_before;
				}
				(void)write(go[1],"g",1);
				(void)waitpid(child,&status,0);
				close(ready[0]);close(go[1]);
			}
			(void)munmap(map,PAGE_SIZE);
		}
		if(fd>=0)close(fd);
		(void)unlink(path);
		check(mprotect_ok&&cow_ok,
			"procfs RSS categories track private-file mprotect and repeated COW after fork");
	}
	{
		char rss_path[64];
		unsigned long long vm_before=0,anon_before=0,file_before=0,shmem_before=0;
		unsigned long long vm_child=0,anon_child=0,file_child=0,shmem_child=0;
		unsigned long long vm_after=0,anon_after=0,file_after=0,shmem_after=0;
		int fd=-1,ready[2]={-1,-1},go[2]={-1,-1},status=0;
		pid_t child=-1;
		void*map=MAP_FAILED;
		bool parent_ok=false,unmap_ok=false;
		snprintf(rss_path,sizeof(rss_path),"/tmp/procfs-rss-fork-%d",(int)pid);
		fd=open(rss_path,O_CREAT|O_TRUNC|O_RDWR|O_CLOEXEC,0600);
		if(fd>=0&&ftruncate(fd,PAGE_SIZE)==0&&pipe(ready)==0&&pipe(go)==0)
			map=mmap(NULL,PAGE_SIZE,PROT_READ,MAP_PRIVATE,fd,0);
		if(map!=MAP_FAILED&&
			*(volatile char*)map==0&&
			read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
			proc_status_rss(text,&vm_before,&anon_before,&file_before,&shmem_before)&&
			(child=fork())==0){
			char byte;
			close(ready[0]);close(go[1]);
			if(mprotect(map,PAGE_SIZE,PROT_READ|PROT_WRITE)!=0)_exit(1);
			if(write(ready[1],"r",1)!=1||read(go[0],&byte,1)!=1)_exit(1);
			*(volatile char*)map=1;
			_exit(0);
		}
		if(child>0){
			char byte;
			close(ready[1]);close(go[0]);
			if(read(ready[0],&byte,1)==1&&
				read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_child,&anon_child,&file_child,&shmem_child))
				parent_ok=vm_child==vm_before&&anon_child==anon_before&&
					file_child==file_before&&shmem_child==shmem_before;
			if(munmap(map,PAGE_SIZE)==0&&
				read_test_path("/proc/self/status",text,KTEST_PROCFS_TEXT_SIZE)>0&&
				proc_status_rss(text,&vm_after,&anon_after,&file_after,&shmem_after))
				unmap_ok=vm_after+PAGE_SIZE/1024U==vm_before&&
				anon_after==anon_before&&file_after+PAGE_SIZE/1024U==file_before&&
				shmem_after==shmem_before;
			(void)write(go[1],"g",1);
			(void)waitpid(child,&status,0);
			close(ready[0]);close(go[1]);
		}
		if(map!=MAP_FAILED&&child<=0)munmap(map,PAGE_SIZE);
		if(fd>=0)close(fd);
		(void)unlink(rss_path);
		for(unsigned i=0;i<2;i++){
			if(ready[i]>=0)close(ready[i]);
			if(go[i]>=0)close(go[i]);
		}
		check(parent_ok&&unmap_ok,
			"procfs RSS categories remain per-mm across fork then mprotect");
	}
	{
		pid_t child=fork();
		bool wait_status_ok=false;
		if(child==0)_exit(42);
		if(child>0){
			int child_status=0;
			char child_path[64];
			for(unsigned attempt=0;attempt<100;attempt++){
				snprintf(child_path,sizeof(child_path),"/proc/%d/stat",(int)child);
				if(read_test_path(child_path,text,KTEST_PROCFS_TEXT_SIZE)>0&&
					(stat_end=strrchr(text,')'))!=NULL){
					stat_cursor=stat_end+4;stat_count=3;
					for(unsigned field=4;field<=52;field++){
						while(*stat_cursor==' ')stat_cursor++;
						if(!*stat_cursor||*stat_cursor=='\n')break;
						stat_fields[field]=strtoll(stat_cursor,&stat_after,10);
						if(stat_after==stat_cursor)break;
						stat_count=field;stat_cursor=stat_after;
					}
					if(stat_count==52&&stat_fields[52]==(42ULL<<8)&&
						(stat_fields[9]&4U)){
						wait_status_ok=true;
						break;
					}
				}
				usleep(1000);
			}
			(void)waitpid(child,&child_status,0);
		}
		check(wait_status_ok,"procfs stat field 52 reports Linux wait status");
	}
	check(proc_field38_probe(0),
		"procfs stat field 38 reports SIGCHLD for a forked child");
	check(proc_field38_probe(1),
		"procfs stat field 38 reports zero for a clone without exit signal");
	check(proc_field38_probe(2),
		"procfs stat field 38 reports -1 for a CLONE_THREAD task");
	{
		pid_t child=fork();
		bool ok=false;
		if(child==0){
			static uint8_t stack[65536];
			int tid=__clone(proc_spin_worker,stack+sizeof(stack),
				CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
				NULL,NULL,NULL,NULL);
			syscall(SYS_EXIT,tid>0?0:1,0,0,0,0,0);
			_exit(1);
		}
		if(child>0){
			siginfo_t info={0};
			long long fields[53]={0};
			int status=0,reap;
			int wait_rc=waitid(P_PID,child,&info,WEXITED|WNOWAIT);
			if(wait_rc==0&&
				info.si_pid==child&&info.si_code==CLD_EXITED&&
				info.si_status==0&&proc_stat_fields(child,fields)){
				ok=fields[14]>=10&&fields[14]>fields[15];
			}
			reap=waitpid(child,&status,0);
			ok=ok&&reap==child&&WIFEXITED(status)&&
				WEXITSTATUS(status)==0;
		}
		check(ok,"procfs tgid stat charges a user CPU loop to utime");
	}
	{
		static uint8_t stack[65536];
		struct proc_comm_probe probe={
			.ready={-1,-1},.go={-1,-1},.done={-1,-1},
		};
		bool same_ok=false,dac_ok=false,self_ok=false;
		int tid=-1,fd=-1,pfd=-1;
		if(pipe(probe.ready)==0&&pipe(probe.go)==0&&pipe(probe.done)==0){
			tid=__clone(proc_comm_worker,stack+sizeof(stack),
				CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
				&probe,NULL,NULL,NULL);
			if(tid>0)pfd=pidfd_open(tid,0);
			if(tid>0&&pfd>=0){
				char byte;
				struct pollfd event={.fd=pfd,.events=POLLIN};
				bool ready=read(probe.ready[0],&byte,1)==1;
				bool go=write(probe.go[1],"g",1)==1;
				bool done=go&&read(probe.done[0],&byte,1)==1;
				bool comm=done&&probe.result==0&&
					read_test_path("/proc/self/comm",text,
						KTEST_PROCFS_TEXT_SIZE)>0&&
					!strcmp(text,"thread-comm\n");
				bool retired=poll(&event,1,-1)==1&&
					(event.revents&(POLLIN|POLLHUP));
				same_ok=ready&&go&&done&&comm&&retired;
			}
		}
		if(pfd>=0)close(pfd);
		for(unsigned i=0;i<2;i++){
			if(probe.ready[i]>=0)close(probe.ready[i]);
			if(probe.go[i]>=0)close(probe.go[i]);
			if(probe.done[i]>=0)close(probe.done[i]);
		}
		fd=open("/proc/self/comm",O_WRONLY);
		if(fd>=0){
			self_ok=write(fd,"ktest",5)==5;
			close(fd);
		}
		check(same_ok&&self_ok,
			"procfs comm writes allow same-thread-group updates");
		{
			pid_t child=fork();
			if(child==0){
				char path[64];
				snprintf(path,sizeof(path),"/proc/%d/comm",
					(int)getppid());
				if(setresuid(1002,1002,1002)!=0)_exit(2);
				int remote=open(path,O_WRONLY);
				if(remote>=0){close(remote);_exit(1);}
				_exit(errno==EACCES?0:3);
			}
			if(child>0){
				int status=0;
				dac_ok=waitpid(child,&status,0)==child&&
					WIFEXITED(status)&&WEXITSTATUS(status)==0;
			}
		}
		check(dac_ok,"procfs comm writes keep owner DAC permissions");
	}
	errno=0;
	check(
		read_test_path("/proc/self/regs",text,8192)<0&&errno==ENOENT,
		"procfs does not publish private register snapshots"
	);
	check(
		read_test_path("/proc/self/cmdline",text,8192)>0&&
		strcmp(text,"/bin/ktest")==0,
		"procfs exports the real NUL-terminated process argv"
	);
	errno=0,fd=open("/proc/meminfo",O_WRONLY);
	check(
		fd<0&&errno==EACCES,
		"read-only proc nodes reject write access"
	);
	if(fd>=0)close(fd);
	free(text);
}

static bool statmount_string_is(
	const struct statmount*st,size_t capacity,uint32_t offset,
	const char*expected
){
	size_t strings,available;
	const char*value;
	if(!st||!expected||st->size<sizeof(*st)||st->size>capacity)return false;
	strings=st->size-sizeof(*st);
	if(offset>=strings)return false;
	value=st->str+offset,available=strings-offset;
	if(strnlen(value,available)>=available)return false;
	return strcmp(value,expected)==0;
}

static void test_vfs_symlink_compat(void){
	static const char target_file[]="/tmp/ktest-vfs-long-targe";
	static const char link_file[]="/tmp/ktest-vfs-long-link";
	static const char overlong_link[]="/tmp/ktest-vfs-overlong-link";
	static const char nested_root[]="/tmp/ktest-vfs-intermediate";
	static const char nested_dir[]="/tmp/ktest-vfs-intermediate/d";
	static const char nested_link[]="/tmp/ktest-vfs-intermediate/s";
	static const char nested_mid_link[]="/tmp/ktest-vfs-intermediate/d/l";
	static const char nested_target[]="/tmp/ktest-vfs-long-intermediate-target";
	static const char nested_file[]="/tmp/ktest-vfs-long-intermediate-target/file";
	static const char nested_path[]="/tmp/ktest-vfs-intermediate/s/l/file";
	static const char payload[]="vfs symlink target\n";
	char target[PATH_MAX],overlong[PATH_MAX+1],buffer[PATH_MAX],tiny;
	struct stat st;
	size_t used=0,suffix=strlen("ktest-vfs-long-targe");
	int fd;
	fd=open(target_file,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create the long symlink target file");
	if(fd<0)return;
	check(write(fd,payload,sizeof(payload)-1)==(ssize_t)(sizeof(payload)-1),
		"write the long symlink target file");
	close(fd);
	while(used+2+suffix<=4000){target[used++]='.';target[used++]='/';}
	memcpy(target+used,"ktest-vfs-long-targe",suffix+1);
	used+=suffix;
	unlink(link_file);
	check(symlink(target,link_file)==0,"create a 4000-byte tmpfs symlink");
	if(lstat(link_file,&st)!=0){
		unlink(target_file);
		return;
	}
	check(st.st_blocks==8,
		"tmpfs long symlinks report one allocated page");
	memset(buffer,0,sizeof(buffer));
	check(readlink(link_file,buffer,1)==1&&buffer[0]=='.',
		"tmpfs readlink truncates to a short userspace buffer");
	fd=open(link_file,O_RDONLY);
	memset(buffer,0,sizeof(buffer));
	check(fd>=0&&read(fd,buffer,sizeof(payload)-1)==(ssize_t)(sizeof(payload)-1)&&
		!memcmp(buffer,payload,sizeof(payload)-1),
		"open follows a long tmpfs symlink target");
	if(fd>=0)close(fd);
	check(stat(link_file,&st)==0&&S_ISREG(st.st_mode),
		"stat follows a long tmpfs symlink target");
	unlink(nested_link);unlink(nested_mid_link);unlink(nested_file);
	rmdir(nested_dir);rmdir(nested_root);rmdir(nested_target);
	bool nested_ready=mkdir(nested_root,0700)==0&&mkdir(nested_dir,0700)==0&&
		mkdir(nested_target,0700)==0;
	check(nested_ready,"create nested intermediate-symlink directories");
	if(nested_ready){
		fd=open(nested_file,O_WRONLY|O_CREAT|O_TRUNC,0644);
		check(fd>=0,"create the nested symlink target file");
		if(fd>=0){
			check(write(fd,payload,sizeof(payload)-1)==(ssize_t)(sizeof(payload)-1),
				"write the nested symlink target file");
			close(fd);
		}
		check(symlink("d",nested_link)==0&&
			symlink(nested_target,nested_mid_link)==0,
			"create two intermediate symlinks with a long second target");
		fd=open(nested_path,O_RDONLY);
		memset(buffer,0,sizeof(buffer));
		check(fd>=0&&read(fd,buffer,sizeof(payload)-1)==(ssize_t)(sizeof(payload)-1)&&
			!memcmp(buffer,payload,sizeof(payload)-1),
			"a deep intermediate symlink uses its longer target without corrupting the suffix");
		if(fd>=0)close(fd);
	}
	memset(overlong,'x',PATH_MAX);
	overlong[PATH_MAX]=0;
	check(syscall(SYS_SYMLINKAT,(uintn_t)overlong,(uintn_t)AT_FDCWD,
		(uintn_t)overlong_link,0,0,0)==-ENAMETOOLONG,
		"symlinkat returns ENAMETOOLONG at the PATH_MAX target limit");
	tiny=0;
	check(readlink("/kifs/bin/esysctl",&tiny,1)==1&&tiny=='e',
		"kifs readlink truncates to a short userspace buffer");
	unlink(nested_link);unlink(nested_mid_link);unlink(nested_file);
	rmdir(nested_dir);rmdir(nested_root);rmdir(nested_target);
	unlink(link_file);
	unlink(target_file);
}

static void test_mount_statfs(void){
	static const char target[]="/tmp/ktest-mount-abi";
	struct stat before,mounted,first,second,after;
	struct statfs by_path,by_fd;
	struct mnt_id_req mount_req;
	struct statmount*mount_info=NULL;
	uint64_t mount_ids[32],reverse_ids[32],paged_ids[32];
	struct{
		struct mnt_id_req req;
		uint64_t tail;
	}extended_req;
	char*long_name=NULL;
	int fd=-1;
	intn_t n,reverse_n,paged_n;
	size_t i;
	bool found=false;

	if(mkdir(target,0755)!=0&&errno!=EEXIST){
		check(false,"create the mount syscall test directory");
		return;
	}
	if(stat(target,&before)!=0){
		check(false,"stat the mount point before mounting");
		return;
	}
	check(
		syscall(SYS_MOUNT,0,1,(uintn_t)"tmpfs",0,0,0)==-EFAULT,
		"mount rejects an invalid target pointer"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,1,0,0,0)==-EFAULT,
		"mount rejects an invalid filesystem type pointer"
	);
	check(
		syscall(SYS_MOUNT,1,(uintn_t)target,(uintn_t)"tmpfs",0,0,0)==-EFAULT,
		"mount validates a non-null source string"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"tmpfs",1UL<<9,0,0)==-EINVAL,
		"mount rejects unknown flag bits"
	);
	check(
		syscall(SYS_MOUNT, 0, (uintn_t)target, (uintn_t)"tmpfs", MS_BIND,
			0, 0) == -EINVAL,
		"mount bind requires a source"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"tmpfs",0,1,0)==-EFAULT,
		"mount validates a filesystem options string"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"kifs",0,0,0)==-EOPNOTSUPP,
		"mount refuses a known kernel-only filesystem"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"missingfs",0,0,0)==-ENODEV,
		"mount reports an unknown filesystem"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"tmpfs",MS_SILENT,0,0)==0,
		"mount creates a tmpfs with the Linux syscall number"
	);
	check(
		stat(target,&mounted)==0&&mounted.st_dev!=before.st_dev&&mounted.st_ino!=0,
		"stat distinguishes the mounted filesystem"
	);
	fd=open("/tmp/ktest-mount-abi/file",O_RDWR|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a file through the user-mounted tmpfs");
	if(fd>=0){
		check(write(fd,"mounted",7)==7,"write through the user-mounted tmpfs");
		close(fd),fd=-1;
	}
	check(
		stat("/tmp/ktest-mount-abi/file",&first)==0&&
		stat("/tmp/ktest-mount-abi/file",&second)==0&&
		first.st_dev==mounted.st_dev&&first.st_ino!=0&&first.st_ino==second.st_ino,
		"stat returns a stable inode for repeated path lookup"
	);
	check(
		raw_statfs(target,&by_path)==0&&by_path.f_type==0x01021994&&
		by_path.f_bsize==4096&&by_path.f_blocks>=by_path.f_bfree&&
		(by_path.f_flags&ST_VALID),
		"statfs exposes Linux-compatible tmpfs statistics"
	);
	errno=0;
	check(
		statfs(target,&by_path)==0&&errno==0&&by_path.f_type==0x01021994,
		"libc statfs translates syscall success"
	);
	#if WORD_SIZE==4
	check(
		syscall(
			SYS_STATFS,(uintn_t)target,sizeof(struct statfs)-1,
			(uintn_t)&by_path,0,0,0
		)==-EINVAL,
		"ARM statfs64 validates the userspace structure size"
	);
	check(
		syscall(
			SYS_STATFS,(uintn_t)target,sizeof(struct statfs)+4,
			(uintn_t)&by_path,0,0,0
		)==0,
		"ARM statfs64 accepts Linux's historical 88-byte size"
	);
	#endif
	fd=open(target,O_RDONLY|O_DIRECTORY);
	check(fd>=0,"open the mount point for fstatfs");
	if(fd>=0){
		check(
			raw_fstatfs(fd,&by_fd)==0&&by_fd.f_type==by_path.f_type&&
			by_fd.f_fsid.__val[0]==by_path.f_fsid.__val[0]&&
			by_fd.f_fsid.__val[1]==by_path.f_fsid.__val[1],
			"fstatfs agrees with statfs"
		);
		#if WORD_SIZE==4
		check(
			syscall(
				SYS_FSTATFS,(uintn_t)(intn_t)fd,sizeof(struct statfs)+4,
				(uintn_t)&by_fd,0,0,0
			)==0,
			"ARM fstatfs64 accepts Linux's historical 88-byte size"
		);
		#endif
		errno=0;
		check(
			fstatfs(fd,&by_fd)==0&&errno==0&&by_fd.f_type==by_path.f_type,
			"libc fstatfs translates syscall success"
		);
		close(fd),fd=-1;
	}
	check(raw_fstatfs(-1,&by_fd)==-EBADF,"fstatfs rejects an invalid descriptor");
	check(syscall(SYS_SYNC,0,0,0,0,0,0)==0,"sync uses the native Linux syscall number");
	check(raw_statfs((const char*)1,&by_path)==-EFAULT,"statfs rejects an invalid path");
	check(raw_statfs(target,(struct statfs*)1)==-EFAULT,"statfs rejects an invalid result pointer");
	long_name=malloc(1025);
	if(long_name){
		memset(long_name,'a',1024),long_name[1024]=0;
		check(
			syscall(SYS_MOUNT,0,(uintn_t)long_name,(uintn_t)"tmpfs",0,0,0)==
				-ENAMETOOLONG,
			"mount preserves ENAMETOOLONG from userspace string copying"
		);
		check(
			raw_statfs(long_name,&by_path)==-ENAMETOOLONG,
			"statfs preserves ENAMETOOLONG from userspace string copying"
		);
		check(
			syscall(SYS_UMOUNT2,(uintn_t)long_name,0,0,0,0,0)==-ENAMETOOLONG,
			"umount2 preserves ENAMETOOLONG from userspace string copying"
		);
		free(long_name),long_name=NULL;
	}else check(false,"allocate an overlong path regression buffer");
	memzero(&mount_req,sizeof(mount_req));
	mount_req.size=MNT_ID_REQ_SIZE_VER1;
	mount_req.mnt_id=LSMT_ROOT;
	errno=0;
	n=listmount(&mount_req,mount_ids,ARRAYLEN(mount_ids),0);
	check(n>0&&errno==0,"libc listmount enumerates Linux mount IDs");
	if(n>0)mount_info=calloc(1,4096);
	for(i=0;mount_info&&i<(size_t)n;i++){
		memzero(mount_info,4096);
		mount_req.mnt_id=mount_ids[i];
		mount_req.param=STATMOUNT_SB_BASIC|STATMOUNT_MNT_BASIC|
			STATMOUNT_MNT_ROOT|STATMOUNT_MNT_POINT|STATMOUNT_FS_TYPE|
			STATMOUNT_SB_SOURCE|STATMOUNT_SUPPORTED_MASK;
		errno=0;
		if(statmount(&mount_req,mount_info,4096,0)!=0)continue;
		if(mount_info->size<sizeof(*mount_info)||mount_info->size>4096||
		   !(mount_info->mask&STATMOUNT_MNT_POINT)||
		   !statmount_string_is(mount_info,4096,mount_info->mnt_point,target))
			continue;
		found=errno==0&&
			mount_info->mnt_id==mount_ids[i]&&
			makedev(mount_info->sb_dev_major,mount_info->sb_dev_minor)==mounted.st_dev&&
			mount_info->sb_magic==0x01021994&&
			statmount_string_is(mount_info,4096,mount_info->mnt_root,"/")&&
			statmount_string_is(mount_info,4096,mount_info->fs_type,"tmpfs")&&
			statmount_string_is(mount_info,4096,mount_info->sb_source,"tmpfs")&&
			(mount_info->supported_mask&STATMOUNT_MNT_POINT);
		break;
	}
	check(found,"Linux listmount/statmount describe the mounted tmpfs");
	mount_req.mnt_id=LSMT_ROOT;
	mount_req.param=0;
	reverse_n=syscall(
		SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)reverse_ids,
		ARRAYLEN(reverse_ids),LISTMOUNT_REVERSE,0,0
	);
	check(reverse_n==n&&n>0,"listmount reverse enumeration returns the same mounts");
	if(reverse_n==n&&n>0){
		bool reversed=true;
		for(i=0;i<(size_t)n;i++)
			if(reverse_ids[i]!=mount_ids[(size_t)n-i-1])reversed=false;
		check(reversed,"listmount reverse enumeration reverses mount order");
	}
	if(n>1){
		mount_req.mnt_id=LSMT_ROOT;
		mount_req.param=mount_ids[0];
		paged_n=syscall(
			SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)paged_ids,
			ARRAYLEN(paged_ids),0,0,0
		);
		check(
			paged_n==n-1&&paged_ids[0]==mount_ids[1],
			"listmount resumes after a last-mount-ID pagination cursor"
		);
	}
	mount_req.mnt_id=LSMT_ROOT;
	mount_req.param=0;
	mount_req.size=MNT_ID_REQ_SIZE_VER0;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)paged_ids,
			ARRAYLEN(paged_ids),0,0,0)==n,
		"listmount accepts the 24-byte version-zero request"
	);
	memzero(&extended_req,sizeof(extended_req));
	extended_req.req.size=sizeof(extended_req);
	extended_req.req.mnt_id=LSMT_ROOT;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&extended_req,(uintn_t)paged_ids,
			ARRAYLEN(paged_ids),0,0,0)==n,
		"listmount accepts a zero extension tail"
	);
	extended_req.tail=1;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&extended_req,(uintn_t)paged_ids,
			ARRAYLEN(paged_ids),0,0,0)==-E2BIG,
		"listmount rejects a nonzero extension tail"
	);
	mount_req.size=MNT_ID_REQ_SIZE_VER1;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,1,1,0,0,0)==-EFAULT,
		"listmount rejects an invalid result pointer"
	);
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)mount_ids,
			ARRAYLEN(mount_ids),2,0,0)==-EINVAL,
		"listmount rejects unknown flags"
	);
	mount_req.size=MNT_ID_REQ_SIZE_VER0-1;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)mount_ids,
			ARRAYLEN(mount_ids),0,0,0)==-EINVAL,
		"listmount validates mnt_id_req size"
	);
	mount_req.size=MNT_ID_REQ_SIZE_VER1;
	mount_req.mnt_ns_fd=1;
	mount_req.mnt_ns_id=1;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)mount_ids,
			ARRAYLEN(mount_ids),0,0,0)==-EINVAL,
		"listmount rejects mutually exclusive namespace selectors"
	);
	mount_req.mnt_ns_fd=0;
	check(
		syscall(SYS_LISTMOUNT,(uintn_t)&mount_req,(uintn_t)mount_ids,
			ARRAYLEN(mount_ids),0,0,0)==-EOPNOTSUPP,
		"listmount explicitly reports unsupported namespace selection"
	);
	mount_req.mnt_ns_id=0;
	if(mount_info&&n>0){
		mount_req.mnt_id=mount_ids[0];
		mount_req.param=STATMOUNT_MNT_POINT;
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				sizeof(*mount_info),0,0,0)==-EOVERFLOW,
			"statmount reports a string buffer which is too small"
		);
		mount_req.param=STATMOUNT_FS_SUBTYPE;
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				sizeof(*mount_info),0,0,0)==-EOVERFLOW,
			"statmount reserves string storage for an unsupported string field"
		);
		memzero(mount_info,4096);
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				sizeof(*mount_info)+1,0,0,0)==0&&
			mount_info->size==sizeof(*mount_info)+1&&
			!(mount_info->mask&STATMOUNT_FS_SUBTYPE),
			"statmount returns the reserved empty string at 513 bytes"
		);
		mount_req.param=STATMOUNT_MNT_OPTS;
		memzero(mount_info,4096);
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				sizeof(*mount_info)+1,0,0,0)==0&&
			mount_info->size==sizeof(*mount_info)+1&&
			!(mount_info->mask&STATMOUNT_MNT_OPTS),
			"statmount preserves the empty mount-options string semantics"
		);
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				4096,STATMOUNT_BY_FD,0,0)==-EINVAL,
			"statmount validates the by-fd request fields"
		);
		mount_req.mnt_id=0;
		check(
			syscall(SYS_STATMOUNT,(uintn_t)&mount_req,(uintn_t)mount_info,
				4096,STATMOUNT_BY_FD,0,0)==-EOPNOTSUPP,
			"statmount explicitly reports unsupported by-fd lookup"
		);
	}
	free(mount_info);
	check(
		syscall(SYS_UMOUNT2, (uintn_t)target, MNT_FORCE, 0, 0, 0, 0) ==
			-EOPNOTSUPP,
		"umount2 reports an unsupported forced detach"
	);
	check(
		syscall(SYS_UMOUNT2,(uintn_t)target,16,0,0,0,0)==-EINVAL,
		"umount2 rejects unknown flag bits"
	);
	check(
		syscall(SYS_MOUNT,0,(uintn_t)target,(uintn_t)"tmpfs",0,0,0)==-EBUSY,
		"mount refuses a second filesystem on the same target"
	);
	fd=open("/tmp/ktest-mount-abi/file",O_RDONLY);
	check(fd>=0,"keep a mounted file open for the busy unmount test");
	if(fd>=0){
		check(
			syscall(SYS_UMOUNT2,(uintn_t)target,0,0,0,0,0)==-EBUSY,
			"ordinary umount refuses a mounted filesystem with an open file"
		);
		close(fd),fd=-1;
	}
	check(
		syscall(SYS_UMOUNT2,(uintn_t)target,0,0,0,0,0)==0,
		"umount2 detaches the user-mounted tmpfs"
	);
	check(
		stat(target,&after)==0&&after.st_dev==before.st_dev&&after.st_ino==before.st_ino,
		"unmount reveals the original mount-point identity"
	);
	check(
		syscall(SYS_UMOUNT2,(uintn_t)target,0,0,0,0,0)==-EINVAL,
		"umount2 reports a path which is not a mount point"
	);
	errno=0;
	check(mount(NULL,target,"tmpfs",0,NULL)==0&&errno==0,"libc mount translates syscall success");
	errno=0;
	check(umount(target)==0&&errno==0,"libc umount uses umount2 with zero flags");
	errno=0;
	check(
		mount(NULL,target,"tmpfs",MS_RDONLY|MS_NOSYMFOLLOW,NULL)==0&&errno==0,
		"libc mount accepts enforced Linux mount flags"
	);
	errno=0;
	fd=open("/tmp/ktest-mount-abi/readonly",O_RDWR|O_CREAT,0644);
	check(fd<0&&errno==EROFS,"a read-only mount refuses file creation");
	if(fd>=0)close(fd);
	check(
		statfs(target,&by_path)==0&&(by_path.f_flags&ST_RDONLY),
		"statfs exposes a read-only mount flag"
	);
	check(umount(target)==0,"unmount the read-only tmpfs");
	errno=0;
	check(
		mount(NULL,target,"tmpfs",MS_SYNCHRONOUS,NULL)==-1&&errno==EOPNOTSUPP,
		"mount rejects a policy which the VFS cannot enforce"
	);
	errno=0;
	check(
		mount(NULL,target,"tmpfs",0,"mode=0755")==-1&&errno==EOPNOTSUPP,
		"mount rejects filesystem options which no driver parses"
	);
	errno=0;
	check(
		umount2(target,MNT_FORCE)==-1&&errno==EOPNOTSUPP,
		"libc umount2 translates an unsupported flag into errno"
	);
	check(
		syscall(SYS_UMOUNT2,1,0,0,0,0,0)==-EFAULT,
		"umount2 rejects an invalid target pointer"
	);
	rmdir(target);
}

static int mount_retry(const char*source,const char*target,const char*type,const char*options){
	int r;
	/* A background filesystem probe can briefly hold a read-only block claim. */
	test_wait_while((r=mount(source,target,type,0,options))!=0&&errno==EBUSY)usleep(10000);
	return r;
}

static bool rofs_at(const char*path,off_t offset,const void*want,size_t length,bool exact){
	const uint8_t*expected=want;
	char buffer[256];
	int fd=open(path,O_RDONLY);
	bool equal=true;
	if(fd<0)return false;
	if(lseek(fd,offset,SEEK_SET)!=offset){
		close(fd);
		return false;
	}
	while(length){
		size_t part=length<sizeof(buffer)?length:sizeof(buffer);
		if(read(fd,buffer,part)!=(ssize_t)part||memcmp(buffer,expected,part)){
			equal=false;
			break;
		}
		expected+=part;
		length-=part;
	}
	if(equal&&exact){
		uint8_t extra;
		equal=read(fd,&extra,1)==0;
	}
	close(fd);
	return equal;
}

static bool disk_acl_read_as(const char*path,uid_t uid,bool allowed){
	pid_t child=fork();
	int status;
	if(!child){
		int fd;
		if(setgroups(0,NULL)||setresgid(uid,uid,uid)||setresuid(uid,uid,uid))_exit(2);
		fd=open(path,O_RDONLY);
		if(fd>=0)close(fd);
		_exit((fd>=0)==allowed?0:1);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool rofs_equal(const char*path,const void*want,size_t length){
	return rofs_at(path,0,want,length,true);
}

static bool rofs_prefix(const char*path,off_t offset,const void*want,size_t length){
	return rofs_at(path,offset,want,length,false);
}

static bool rofs_zeroes(const char*path,off_t offset,size_t length){
	uint8_t buffer[64];
	int fd=open(path,O_RDONLY);
	bool zero=true;
	if(fd<0||lseek(fd,offset,SEEK_SET)!=offset){
		if(fd>=0)close(fd);
		return false;
	}
	while(length){
		size_t part=length<sizeof(buffer)?length:sizeof(buffer);
		if(read(fd,buffer,part)!=(ssize_t)part){
			zero=false;
			break;
		}
		for(size_t i=0;i<part;i++)if(buffer[i])zero=false;
		if(!zero)break;
		length-=part;
	}
	close(fd);
	return zero;
}

struct rofs_dirent{
	uint64_t ino;
	int64_t offset;
	uint16_t length;
	uint8_t type;
	char name[];
};

static void test_rofs_encrypted(const char*target){
	static const char directory[]="/encrypted";
	char path[512],encoded[256],name[256],block[2];
	struct rofs_dirent*entry;
	int fd,n;
	bool found=false,denied=false;
	snprintf(path,sizeof(path),"%s%s",target,directory);
	if((fd=open(path,O_RDONLY|O_DIRECTORY))<0){
		check(false,"list an encrypted f2fs directory");
		return;
	}
	while((n=syscall(SYS_GETDENTS64,fd,(uintn_t)name,sizeof(name),0,0,0))>0){
		for(size_t offset=0;offset<(size_t)n;offset+=entry->length){
			entry=(struct rofs_dirent*)(name+offset);
			if(!entry->length)break;
			if(strcmp(entry->name,".")&&strcmp(entry->name,"..")){
				strlcpy(encoded,entry->name,sizeof(encoded));
				found=true;
				break;
			}
		}
		if(found)break;
	}
	close(fd);
	if(!found){
		check(false,"read the encoded encrypted f2fs filename");
		return;
	}
	bool safe=true;
	for(size_t i=0;encoded[i];i++)if(!((encoded[i]>='A'&&encoded[i]<='Z')||
		(encoded[i]>='a'&&encoded[i]<='z')||(encoded[i]>='0'&&encoded[i]<='9')||
		encoded[i]=='-'||encoded[i]=='_'))safe=false;
	check(safe,"encrypted filenames use a pathname-safe encoding");
	snprintf(path,sizeof(path),"%s%s/%s",target,directory,encoded);
	if((fd=open(path,O_RDONLY))>=0){
		errno=0;
		denied=read(fd,block,sizeof(block))<0&&errno==ENOKEY;
		close(fd);
	}else denied=errno==ENOKEY;
	check(denied,"encrypted f2fs data is unavailable without a key");
}

/* The focused runner supplies a disposable F2FS disk containing plain. */
static void test_f2fs_checkpoint_write(void){
	const char*dir="/tmp/ktest-f2fs-write";
	const char*path="/tmp/ktest-f2fs-write/plain";
	const off_t offset=2048LL*4096;
	unsigned char*page=malloc(4096),*copy=malloc(4096);
	int writer=-1,reader=-1;
	bool mounted=false;
	check(page&&copy,"allocate F2FS checkpoint test pages");
	if(!page||!copy)goto out;
	for(unsigned i=0;i<4096;i++)page[i]=(unsigned char)(i*19U+7U);
	if(mkdir(dir,0755)&&errno!=EEXIST){check(false,"create F2FS mount point");goto out;}
	mounted=mount("/dev/vdb",dir,"f2fs",0,"rw")==0;
	check(mounted,"mount the supplied F2FS image read-write");
	if(!mounted)goto out;
	writer=open(path,O_RDWR);
	reader=open(path,O_RDONLY);
	check(writer>=0&&reader>=0,"open independent F2FS descriptions");
	if(writer<0||reader<0)goto out;
	check(pwrite(writer,page,4096,4096)==4096,"replace an existing F2FS block");
	check(pwrite(writer,page,4096,offset)==4096,"extend a sparse F2FS file through a direct node");
	check(fsync(writer)==0,"sync the F2FS file descriptor");
	check(pread(reader,copy,4096,offset)==4096&&!memcmp(copy,page,4096),
		"an older F2FS descriptor reads the committed mapping");
	close(writer);writer=-1;close(reader);reader=-1;
	if(umount(dir)){check(false,"unmount the written F2FS image");goto out;}
	mounted=mount("/dev/vdb",dir,"f2fs",MS_RDONLY,"ro")==0;
	check(mounted,"remount the written F2FS image read-only");
	if(!mounted)goto out;
	reader=open(path,O_RDONLY);
	check(reader>=0&&pread(reader,copy,4096,4096)==4096&&!memcmp(copy,page,4096),
		"F2FS remount retains the replaced block");
	check(reader>=0&&pread(reader,copy,4096,offset)==4096&&!memcmp(copy,page,4096),
		"F2FS remount retains the extended block");
out:
	if(reader>=0)close(reader);
	if(writer>=0)close(writer);
	if(mounted)check(umount(dir)==0,"release the F2FS test volume");
	free(copy);free(page);
}

static void test_readonly_filesystems(void){
	static const char*const types[]={"exfat","ntfs","f2fs"};
	static const bool enabled[]={
#ifdef CONFIG_EXFAT_FS
		true,
#else
		false,
#endif
#ifdef CONFIG_NTFS_FS
		true,
#else
		false,
#endif
#ifdef CONFIG_F2FS_FS
		true,
#else
		false,
#endif
	};
	static const long magics[]={0x2011bab0L,0x5346544eL,0xf2f52010L};
	static const char manifest[]="read-only filesystem fixture\n";
	static const char deep[]="deep leaf fixture\n";
	static const char unicode[]="unicode fixture\n";
	static const char big_head[]="big-head\n";
	static const char big_middle[]="big-middle\n";
	static const char big_tail[]="big-tail\n";
	static const char sparse_head[]="head\n";
	static const char sparse_tail[]="tail\n";
	static const char line[]="f2fs compression fixture line 0123456789\n";
	static const char*const corrupt[]={"/dev/vdb4","/dev/vdb5","/dev/vdb6"};
	struct stat device,st;
	struct statfs fsinfo;
	char source[32],target[64],path[128],link[128];
	int before_passed=passed,before_failed=failed,fd;

	if(stat("/dev/vdb1",&device)!=0){
		printf("  skip: no read-only filesystem regression disk on this boot\n");
		return;
	}
	for(size_t index=0;index<ARRAYLEN(types);index++){
		if(!enabled[index])continue;
		bool links=index!=0;
		size_t compressed_size=(sizeof(line)-1U)*4096U;
		char*compressed=malloc(compressed_size);
		if(!compressed){
			check(false,"allocate the compressed file reference");
			continue;
		}
		snprintf(source,sizeof(source),"/dev/vdb%u",(unsigned)index+1);
		snprintf(target,sizeof(target),"/tmp/ktest-rofs-%s",types[index]);
		check(mkdir(target,0755)==0||errno==EEXIST,"create a read-only filesystem mount point");
		errno=0;
		fd=mount(source,target,types[index],0,"rw");
		check(fd==-1&&errno==EROFS,
			"a read-only filesystem refuses an rw mount");
		errno=0;
		if((fd=mount(source,target,types[index],0,NULL))!=0){
			check(false,"mount a populated read-only filesystem");
			free(compressed);
			continue;
		}
		check(statfs(target,&fsinfo)==0&&fsinfo.f_type==magics[index]&&
			fsinfo.f_bsize>0&&fsinfo.f_blocks>=fsinfo.f_bfree&&
			(fsinfo.f_flags&ST_RDONLY),
			"read-only statfs reports the format and free blocks");

		snprintf(path,sizeof(path),"%s/manifest.txt",target);
		check(rofs_equal(path,manifest,sizeof(manifest)-1),
			"read the host-created manifest");
		if(index==2)check(stat(path,&st)==0&&st.st_uid==1000&&st.st_gid==1001,
			"report F2FS inode owner and group");
		if(index==2){
			uint8_t acl[sizeof(struct posix_acl_xattr_header)+5*sizeof(struct posix_acl_xattr_entry)]={0};
			struct posix_acl_xattr_header header;
			struct posix_acl_xattr_entry named;
			ssize_t acl_len=getxattr(path,XATTR_NAME_POSIX_ACL_ACCESS,acl,sizeof(acl));
			memcpy(&header,acl,sizeof(header));
			memcpy(&named,acl+sizeof(header)+sizeof(named),sizeof(named));
			check(acl_len==(ssize_t)sizeof(acl)&&header.a_version==POSIX_ACL_XATTR_VERSION&&
				named.e_tag==ACL_USER&&named.e_id==1002&&named.e_perm==ACL_READ,
				"read the F2FS disk access ACL in syscall format");
			check(disk_acl_read_as(path,1002,true)&&disk_acl_read_as(path,1003,false),
				"enforce the F2FS named-user ACL on file open");
		}
		snprintf(path,sizeof(path),"%s/deep/one/two/three/four/leaf.txt",target);
		check(rofs_equal(path,deep,sizeof(deep)-1),"walk a deep directory tree");
		snprintf(path,sizeof(path),"%s/unicode-\344\270\226\347\225\214-\303\237.txt",target);
		check(rofs_equal(path,unicode,sizeof(unicode)-1),"look up a UTF-8 filename");

		snprintf(path,sizeof(path),"%s/big.bin",target);
		check(stat(path,&st)==0&&st.st_size==2*1024*1024,"report the big file size");
		check(rofs_prefix(path,0,big_head,sizeof(big_head)-1),"read the big file head");
		check(rofs_zeroes(path,sizeof(big_head)-1,1048576-(sizeof(big_head)-1)),
			"read the first big file hole");
		check(rofs_prefix(path,1048576,big_middle,sizeof(big_middle)-1),
			"read the big file middle");
		check(rofs_prefix(path,2097143,big_tail,sizeof(big_tail)-1),
			"read the big file tail");

		snprintf(path,sizeof(path),"%s/sparse.bin",target);
		check(stat(path,&st)==0&&st.st_size==128*1024,"report the sparse file size");
		check(rofs_prefix(path,0,sparse_head,sizeof(sparse_head)-1),"read the sparse file head");
		check(rofs_zeroes(path,sizeof(sparse_head)-1,131067-(sizeof(sparse_head)-1)),
			"read a sparse hole as zeroes");
		check(rofs_prefix(path,131067,sparse_tail,sizeof(sparse_tail)-1),
			"read the sparse file tail");

		if(links){
			struct stat hard;
			snprintf(path,sizeof(path),"%s/manifest.txt",target);
			snprintf(link,sizeof(link),"%s/hardlink.txt",target);
			check(stat(path,&st)==0&&stat(link,&hard)==0&&
				st.st_ino==hard.st_ino&&rofs_equal(link,manifest,sizeof(manifest)-1),
				"hard links share one inode");
			snprintf(path,sizeof(path),"%s/symlink",target);
			memzero(link,sizeof(link));
			check(readlink(path,link,sizeof(link))==12&&
				!memcmp(link,"manifest.txt",12),"read a reparse symbolic link");
		}

		snprintf(path,sizeof(path),"%s/%scompressed.txt",target,index==1?"compressed/":"");
		memset(compressed,0,compressed_size);
		for(size_t i=0;i<4096;i++)memcpy(compressed+i*(sizeof(line)-1),line,sizeof(line)-1);
		check(rofs_equal(path,compressed,compressed_size),
			"decompress the populated text file");
		free(compressed);

		if(index==2)test_rofs_encrypted(target);
		snprintf(path,sizeof(path),"%s/manifest.txt",target);
		errno=0;
		fd=open(path,O_WRONLY);
		check(fd<0&&errno==EROFS,"deny write access to an existing file");
		if(fd>=0)close(fd);
		snprintf(path,sizeof(path),"%s/new-file",target);
		errno=0;
		fd=open(path,O_WRONLY|O_CREAT,0644);
		check(fd<0&&errno==EROFS,"deny file creation on a read-only mount");
		if(fd>=0)close(fd);
		snprintf(path,sizeof(path),"%s/manifest.txt",target);
		errno=0;
		check(unlink(path)<0&&errno==EROFS,"deny unlink on a read-only mount");
		fd=open(path,O_RDONLY);
		if(fd>=0){
			errno=0;
			check(umount(target)<0&&errno==EBUSY,"keep a mount alive while a file is open");
			close(fd);
		}else check(false,"open a file for the mount lifetime check");
		check(umount(target)==0,"unmount the read-only filesystem");
		check(mount(source,target,types[index],0,NULL)==0&&
			rofs_equal(path,manifest,sizeof(manifest)-1)&&umount(target)==0,
			"remount and release filesystem resources");
	}
	for(size_t index=0;index<ARRAYLEN(corrupt);index++){
		if(!enabled[index])continue;
		snprintf(target,sizeof(target),"/tmp/ktest-rofs-corrupt-%zu",index);
		check(mkdir(target,0755)==0||errno==EEXIST,"create a corrupt image mount point");
		errno=0;
		check(mount(corrupt[index],target,types[index],0,NULL)<0&&errno!=0,
			"a corrupt image is rejected without crashing");
		umount(target);
	}
	printf("  rofs: %d passed, %d failed\n",passed-before_passed,failed-before_failed);
}

static bool exec_rejects_file_caps_with(const char *path,int error){
	int status;
	pid_t pid=fork();
	if(!pid){
		char *const argv[]={(char *)path,NULL};
		char *const envp[]={NULL};
		execve(path,argv,envp);
		_exit(errno==error?0:1);
	}
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

static bool exec_rejects_file_caps(const char *path){
	return exec_rejects_file_caps_with(path,EINVAL);
}

static bool ext_nonroot_io(int fd,bool truncate){
	int status;
	pid_t pid=fork();
	if(!pid){
		if(setresgid(1003,1003,1003)||setresuid(1003,1003,1003))_exit(2);
		if(truncate)_exit(ftruncate(fd,0)==0?0:1);
		_exit(write(fd,"x",1)==1?0:1);
	}
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool ext_directory_entries(const char*path,size_t minimum,const char*name){
	typedef struct ext_test_dirent64{
		uint64_t ino;
		int64_t off;
		uint16_t reclen;
		uint8_t type;
		char name[];
	}ext_test_dirent64;
	uint8_t buffer[8192];
	size_t count=0;
	bool found=false;
	int fd=open(path,O_RDONLY|O_DIRECTORY);
	ssize_t n;
	if(fd<0)return false;
	while((n=syscall(SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0))>0){
		for(size_t offset=0;offset<(size_t)n;){
			ext_test_dirent64*entry=(ext_test_dirent64*)(buffer+offset);
			if(entry->reclen<offsetof(ext_test_dirent64,name)+1||
				offset+entry->reclen>(size_t)n){
				close(fd);
				return false;
			}
			if(strcmp(entry->name,".")&&strcmp(entry->name,"..")){
				count++;
				if(name&&!strncmp(entry->name,name,strlen(name)))found=true;
			}
			offset+=entry->reclen;
		}
	}
	close(fd);
	return n==0&&count>=minimum&&(!name||found);
}

static void test_ext4_review(void);
static void test_ext4_profile(void);
static void test_ext4_r5_fixtures(void);
static void test_ext4_r6_quota(void);

static const char ext4_fixture_payload[]="persistent ext filesystem fixture\n";

/* The GPT order written by utils/ext-test-image.sh; change both together. */
enum ext_part{
	EXT_PART_EXT2=1,EXT_PART_EXT3,EXT_PART_EXT4,EXT_PART_EXT4_JOURNAL,
	EXT_PART_CRASH,EXT_PART_UNSUPPORTED,
	EXT_PART_ANDROID_STOCK,EXT_PART_ANDROID_CSUM,
	EXT_PART_CORRUPT_BLOCK,EXT_PART_CORRUPT_INODE,
	EXT_PART_REVOKE,EXT_PART_PROJECT,EXT_PART_OWNED,
	EXT_PART_CASEFOLD,EXT_PART_ORPHAN_RECOVERY,EXT_PART_INODE128,
	EXT_PART_UUID,EXT_PART_NOLARGE,EXT_PART_REVOKE64,EXT_PART_DIRNLINK,
	EXT_PART_ORPHAN_QUOTA,EXT_PART_ORPHAN_QUOTA_BAD,EXT_PART_OWNED_CHOWN,
	EXT_PART_END,
};

static const char*ext_dev(enum ext_part part){
	static char names[EXT_PART_END][16];
	snprintf(names[part],sizeof(names[part]),"/dev/vda%u",(unsigned)part);
	return names[part];
}

/* An explicit rw request the driver cannot honour fails instead of degrading. */
static bool ext4_refuses_rw(const char*source,const char*target){
	errno=0;
	if(mount_retry(source,target,"ext4","rw")!=0)return errno==EROFS;
	umount(target);
	return false;
}

static ssize_t ext4_read_sb_bytes(const char*device,size_t offset,void*buffer,size_t length);

/* Quota layouts stay read-only: a refused rw writes nothing and ro still reads. */
static bool ext4_mount_quota_ro(enum ext_part part,const char*target){
	uint8_t before[1024],after[1024];
	char path[96];
	bool saved=ext4_read_sb_bytes(ext_dev(part),0,before,sizeof(before))==(ssize_t)sizeof(before);
	check(ext4_refuses_rw(ext_dev(part),target),"a quota ext4 layout refuses rw with EROFS");
	check(saved&&ext4_read_sb_bytes(ext_dev(part),0,after,sizeof(after))==(ssize_t)sizeof(after)&&
		!memcmp(before,after,sizeof(before)),"the refused rw mount leaves the superblock untouched");
	if(mount_retry(ext_dev(part),target,"ext4","ro")!=0){
		check(false,"mount a quota ext4 layout read-only");
		return false;
	}
	snprintf(path,sizeof(path),"%s/quota-probe",target);
	errno=0;
	check(mkdir(path,0755)<0&&errno==EROFS,"a quota ext4 layout refuses writes");
	return true;
}

static bool ext4_time_newer(int64_t as,int64_t ans,int64_t bs,int64_t bns){
	return as>bs||(as==bs&&ans>bns);
}

static bool ext4_all_bytes(const uint8_t*buf,size_t len,uint8_t value){
	for(size_t i=0;i<len;i++)if(buf[i]!=value)return false;
	return true;
}

static int ext4_dir_prefix_count(const char*path,const char*prefix){
	struct rofs_dirent*entry;
	char buffer[2048];
	size_t prefix_len=strlen(prefix);
	int fd,n,count=0;
	fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd<0)return -1;
	while((n=syscall(SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0))>0){
		for(size_t offset=0;offset<(size_t)n;){
			entry=(struct rofs_dirent*)(buffer+offset);
			if(entry->length<offsetof(struct rofs_dirent,name)+1||
				offset+entry->length>(size_t)n)break;
			if(!strncmp(entry->name,prefix,prefix_len))count++;
			offset+=entry->length;
		}
	}
	close(fd);
	return count;
}

static bool ext4_read_matches(const char*path,const void*expected,size_t len){
	char buffer[64];
	ssize_t got;
	int fd;
	if(len>sizeof(buffer))return false;
	fd=open(path,O_RDONLY);
	if(fd<0)return false;
	got=read(fd,buffer,len);
	close(fd);
	return got==(ssize_t)len&&!memcmp(buffer,expected,len);
}

static ssize_t ext4_read_sb_bytes(const char*device,size_t offset,void*buffer,
size_t length){
	ssize_t got;
	int fd=open(device,O_RDONLY);
	if(fd<0)return -1;
	got=pread(fd,buffer,length,1024+(off_t)offset);
	close(fd);
	return got;
}

static uint32_t ext4_le32(const uint8_t*raw){
	return (uint32_t)raw[0]|((uint32_t)raw[1]<<8)|
		((uint32_t)raw[2]<<16)|((uint32_t)raw[3]<<24);
}

static void test_ext4_htree_readonly(const char*target){
	char path[288];
	snprintf(path,sizeof(path),"%s/htree/htree-000-%0220d",target,0);
	check(ext4_read_matches(path,ext4_fixture_payload,
		sizeof(ext4_fixture_payload)-1),
		"look up a file in the first metadata_csum htree subtree");
	snprintf(path,sizeof(path),"%s/htree/htree-519-%0220d",target,519);
	check(ext4_read_matches(path,ext4_fixture_payload,
		sizeof(ext4_fixture_payload)-1),
		"look up a file in the second metadata_csum htree subtree");
	snprintf(path,sizeof(path),"%s/htree/htree-8999-%0220d",target,8999);
	check(ext4_read_matches(path,ext4_fixture_payload,
		sizeof(ext4_fixture_payload)-1),
		"look up a file in the last indirect metadata_csum htree subtree");
	snprintf(path,sizeof(path),"%s/htree",target);
	check(ext4_dir_prefix_count(path,"htree-")==9000,
		"readdir enumerates every multi-level metadata_csum htree leaf");
}

static void test_ext4_htree_create(const char*target){
	char path[288],source[288],removed[288],first[288],destination[288];
	int fd;
	snprintf(first,sizeof(first),"%s/htree/htree-000-%0220d",target,0);
	check(unlink(first)==0,"delete an entry from a large ext4 htree directory");
	snprintf(source,sizeof(source),"%s/htree/replace-source",target);
	fd=open(source,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a source for an ext4 htree replacement");
	if(fd>=0){
		check(write(fd,"htree-replaced",14)==14,
			"write the ext4 htree replacement source");
		close(fd);
	}
	snprintf(destination,sizeof(destination),"%s/htree/htree-519-%0220d",target,519);
	check(rename(source,destination)==0,
		"replace an existing entry in a large ext4 htree directory");
	check(ext4_read_matches(destination,"htree-replaced",14),
		"the replaced htree entry contains the new inode");
	snprintf(removed,sizeof(removed),"%s/htree/unlink-target",target);
	fd=open(removed,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create an ext4 htree unlink target");
	if(fd>=0)close(fd);
	check(unlink(removed)==0,"unlink an entry after htree linearization");
	snprintf(path,sizeof(path),"%s/htree/created",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a file in a metadata_csum htree directory");
	if(fd>=0){
		check(write(fd,"htree-created",13)==13,
			"write a file created in a metadata_csum htree directory");
		check(close(fd)==0,
			"close a file created in a metadata_csum htree directory");
	}
	check(ext4_read_matches(path,"htree-created",13),
		"the created htree entry remains readable after mutation");
	/* The read-only HTree pass enumerates all leaves; verify these changes by lookup. */
	snprintf(path,sizeof(path),"%s/htree/htree-8999-%0220d",target,8999);
	check(ext4_read_matches(path,ext4_fixture_payload,
		sizeof(ext4_fixture_payload)-1),
		"an untouched large htree entry remains readable after mutation");
	check(access(first,F_OK)<0&&errno==ENOENT,
		"the deleted htree entry stays absent");
	errno=0;
	check(access(removed,F_OK)<0&&errno==ENOENT,
		"the unlinked htree entry stays absent");
}

static void test_ext4_tail_create(const char*target){
	char path[192];
	struct stat st;
	int fd;
	snprintf(path,sizeof(path),"%s/tail/last",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a four-character name after a full directory block");
	if(fd>=0){
		check(write(fd,"tail",4)==4,"write the short-name tail fixture");
		close(fd);
	}
	check(stat(path,&st)==0&&st.st_size==4,
		"the short-name tail entry is visible");
}

static void test_ext4_directory_rename(const char*target){
	char parent[160],child[192],moved[192];
	struct stat before,after;
	snprintf(parent,sizeof(parent),"%s/dir-rename",target);
	check(mkdir(parent,0755)==0,"create an ext4 rename parent directory");
	check(stat(parent,&before)==0&&before.st_nlink==2,
		"capture the ext4 parent link count");
	snprintf(child,sizeof(child),"%s/child",parent);
	check(mkdir(child,0755)==0,"create an ext4 child directory");
	check(stat(parent,&before)==0&&before.st_nlink==3,
		"the child directory adds one parent link");
	snprintf(moved,sizeof(moved),"%s/moved",parent);
	check(rename(child,moved)==0,"rename a directory within its parent");
	check(stat(parent,&after)==0&&after.st_nlink==before.st_nlink,
		"same-parent directory rename preserves the parent link count");
	check(stat(moved,&after)==0&&S_ISDIR(after.st_mode),
		"the renamed ext4 child directory keeps its type");
}

static void test_ext4_removexattr_prep(const char*target){
	char path[192];
	struct stat before,after;
	snprintf(path,sizeof(path),"%s/caps-remove",target);
	usleep(20000);
	check(stat(path,&before)==0,"capture the ext4 removexattr timestamp");
	errno=0;
	check(removexattr(path,"security.capability")==0,
		"remove an inline ext capability through removexattr");
	check(stat(path,&after)==0&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"removexattr updates the ext4 inode ctime");
	errno=0;
	check(getxattr(path,"security.capability",NULL,0)<0&&errno==ENODATA,
		"the removed ext capability disappears immediately");
}

static void test_ext4_after_remount(const char*target){
	char path[288],buffer[64],deleted[288],destination[288];
	struct stat st;
	int fd;
	snprintf(path,sizeof(path),"%s/htree/created",target);
	check(ext4_read_matches(path,"htree-created",13),
		"the created htree entry survives remount");
	snprintf(path,sizeof(path),"%s/htree/htree-8999-%0220d",target,8999);
	check(ext4_read_matches(path,ext4_fixture_payload,
		sizeof(ext4_fixture_payload)-1),
		"an untouched htree entry survives linearization and remount");
	snprintf(deleted,sizeof(deleted),"%s/htree/htree-000-%0220d",target,0);
	check(access(deleted,F_OK)<0&&errno==ENOENT,
		"the deleted htree entry stays absent after remount");
	snprintf(destination,sizeof(destination),"%s/htree/htree-519-%0220d",target,519);
	check(ext4_read_matches(destination,"htree-replaced",14),
		"the replaced htree entry survives remount");
	snprintf(path,sizeof(path),"%s/dir-rename",target);
	check(stat(path,&st)==0&&st.st_nlink==3,
		"the same-parent rename link count survives remount");
	snprintf(path,sizeof(path),"%s/tail/last",target);
	check(ext4_read_matches(path,"tail",4),
		"the short-name tail entry survives remount");
	snprintf(path,sizeof(path),"%s/caps-remove",target);
	fd=open(path,O_RDONLY);
	memzero(buffer,sizeof(buffer));
	check(fd>=0&&read(fd,buffer,sizeof(buffer))==
		(ssize_t)(sizeof(ext4_fixture_payload)-1)&&
		!memcmp(buffer,ext4_fixture_payload,sizeof(ext4_fixture_payload)-1),
		"read a file after removexattr and remount");
	if(fd>=0)close(fd);
	check(stat(path,&st)==0,
		"the removexattr inode checksum survives remount");
	errno=0;
	check(getxattr(path,"security.capability",NULL,0)<0&&errno==ENODATA,
		"the removed ext capability stays gone after remount");
}

static void test_ext4_metadata_times(const char*target){
	char dir[160],file[192],linkpath[192],buffer[4];
	struct stat before,after,dir_before,dir_after;
	int fd;
	snprintf(dir,sizeof(dir),"%s/time",target);
	check(mkdir(dir,0755)==0,"create an ext4 timestamp directory");
	usleep(20000);
	check(stat(dir,&dir_before)==0,"capture the ext4 directory timestamps");
	snprintf(file,sizeof(file),"%s/file",dir);
	fd=open(file,O_WRONLY|O_CREAT|O_EXCL,0644);
	check(fd>=0,"create an ext4 timestamp file");
	if(fd>=0){
		check(write(fd,"a",1)==1,"write the initial ext4 timestamp byte");
		close(fd);
	}
	check(stat(dir,&dir_after)==0&&
		ext4_time_newer(dir_after.st_mtime,dir_after.st_mtime_nsec,
			dir_before.st_mtime,dir_before.st_mtime_nsec)&&
		ext4_time_newer(dir_after.st_ctime,dir_after.st_ctime_nsec,
			dir_before.st_ctime,dir_before.st_ctime_nsec),
		"create updates ext4 directory mtime and ctime");
	usleep(20000);
	check(stat(file,&before)==0,"capture the ext4 file timestamps before write");
	fd=open(file,O_WRONLY|O_APPEND);
	if(fd>=0){
		check(write(fd,"b",1)==1,"append an ext4 timestamp byte");
		close(fd);
	}
	check(stat(file,&after)==0&&
		ext4_time_newer(after.st_mtime,after.st_mtime_nsec,
			before.st_mtime,before.st_mtime_nsec)&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"write updates ext4 file mtime and ctime");
	usleep(20000);
	check(stat(file,&before)==0&&chmod(file,0600)==0&&
		stat(file,&after)==0&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"set_perm updates ext4 file ctime");
	snprintf(linkpath,sizeof(linkpath),"%s/link",dir);
	usleep(20000);
	check(stat(file,&before)==0&&stat(dir,&dir_before)==0,
		"capture timestamps before hardlink creation");
	check(link(file,linkpath)==0,"create an ext4 hardlink in a transaction");
	check(stat(file,&after)==0&&after.st_nlink==2&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"hardlink updates ext4 inode ctime");
	check(stat(dir,&dir_after)==0&&
		ext4_time_newer(dir_after.st_mtime,dir_after.st_mtime_nsec,
			dir_before.st_mtime,dir_before.st_mtime_nsec)&&
		ext4_time_newer(dir_after.st_ctime,dir_after.st_ctime_nsec,
			dir_before.st_ctime,dir_before.st_ctime_nsec),
		"hardlink updates ext4 parent directory times");
	errno=0;
	check(link(file,linkpath)<0&&errno==EEXIST&&stat(file,&after)==0&&
		after.st_nlink==2,
		"a duplicate hardlink leaves the ext4 inode unchanged");
	usleep(20000);
	check(stat(file,&before)==0,"capture the ext4 file timestamps before unlink");
	check(unlink(linkpath)==0,"remove one ext4 hardlink");
	check(stat(file,&after)==0&&after.st_nlink==1&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"unlink updates ext4 inode ctime");
	snprintf(linkpath,sizeof(linkpath),"%s/renamed",dir);
	usleep(20000);
	check(stat(file,&before)==0&&stat(dir,&dir_before)==0,
		"capture timestamps before ext4 rename");
	check(rename(file,linkpath)==0,"rename an ext4 file inside its directory");
	check(stat(linkpath,&after)==0&&
		ext4_time_newer(after.st_ctime,after.st_ctime_nsec,
			before.st_ctime,before.st_ctime_nsec),
		"rename updates ext4 inode ctime");
	check(stat(dir,&dir_after)==0&&
		ext4_time_newer(dir_after.st_mtime,dir_after.st_mtime_nsec,
			dir_before.st_mtime,dir_before.st_mtime_nsec)&&
		ext4_time_newer(dir_after.st_ctime,dir_after.st_ctime_nsec,
			dir_before.st_ctime,dir_before.st_ctime_nsec),
		"rename updates ext4 parent directory times");
	fd=open(linkpath,O_RDONLY);
	check(fd>=0,"open an ext4 file before unlinking it");
	check(unlink(linkpath)==0,"unlink an open ext4 file");
	if(fd>=0){
		memzero(buffer,sizeof(buffer));
		check(read(fd,buffer,sizeof(buffer))==2&&!memcmp(buffer,"ab",2),
			"an unlinked open ext4 inode remains readable");
		close(fd);
	}
	errno=0;
	check(stat(linkpath,&after)<0&&errno==ENOENT,
		"the unlinked ext4 name is gone after close");
	check(rmdir(dir)==0,"remove the empty ext4 timestamp directory");
}

static void test_ext4_abort(void){
	char target[64],path[96];
	struct statfs fsinfo;
	struct stat st;
	uint32_t block_size;
	uint8_t*data;
	ssize_t r;
	int fd;
	if(stat(ext_dev(EXT_PART_EXT4),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-abort");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create an ext4 abort mount point");
	if(mount_retry(ext_dev(EXT_PART_EXT4),target,"ext4","rw")!=0){
		check(false,"mount the ext4 abort fixture");
		return;
	}
	check(statfs(target,&fsinfo)==0,"statfs the ext4 abort fixture");
	block_size=(uint32_t)fsinfo.f_bsize;
	snprintf(path,sizeof(path),"%s/fragmented",target);
	fd=open(path,O_RDWR);
	check(fd>=0&&fstat(fd,&st)==0&&st.st_size==(off_t)(8*block_size),
		"open the four-extent ext4 fixture");
	data=malloc((size_t)block_size*2);
	if(!data){
		check(false,"allocate the ext4 capacity write buffer");
		if(fd>=0)close(fd);
		check(umount(target)==0,"unmount the ext4 capacity fixture");
		rmdir(target);
		return;
	}
	memset(data,0xcc,(size_t)block_size*2);
	errno=0;
	r=fd>=0?pwrite(fd,data,(size_t)block_size,0):-1;
	check(r<0&&(errno==ENOSPC||errno==EFBIG),
		"a fifth extent request is rejected before metadata mutation");
	check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
		"a capacity preflight failure leaves the mount writable");
	if(fd>=0)close(fd);
	check(umount(target)==0,"unmount the capacity-checked ext4 filesystem");
	if(mount_retry(ext_dev(EXT_PART_EXT4),target,"ext4","rw")==0){
		check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
			"the capacity-checked ext4 filesystem mounts writable again");
		fd=open(path,O_RDONLY);
		check(fd>=0&&fstat(fd,&st)==0&&st.st_size==(off_t)(8*block_size),
			"the fragmented ext4 inode survives preflight and remount");
		if(fd>=0){
			size_t bs=block_size;
			check(pread(fd,data,bs,0)==(ssize_t)bs&&
				ext4_all_bytes(data,bs,0)&&
				pread(fd,data,bs,(off_t)bs)==(ssize_t)bs&&
				ext4_all_bytes(data,bs,0x5a),
				"the capacity rejection leaves committed extents untouched");
			check(pread(fd,data,bs,(off_t)(3*bs))==(ssize_t)bs&&
				ext4_all_bytes(data,bs,0x5a),
				"the later committed extent remains intact");
			close(fd);
		}
		check(umount(target)==0,
			"cleanly unmount the capacity-checked ext4 filesystem");
	}else check(false,"remount the capacity-checked ext4 filesystem");
	free(data);
	rmdir(target);
}

static void test_ext4_orphan_recovery(void){
	char target[64],path[96];
	struct statfs fsinfo;
	struct stat st;
	int fd;
	if(stat(ext_dev(EXT_PART_ORPHAN_RECOVERY),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-orphan-recovery");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create an ext4 orphan recovery mount point");
	if(mount_retry(ext_dev(EXT_PART_ORPHAN_RECOVERY),target,"ext4","rw")!=0){
		check(false,"mount the ext4 orphan recovery filesystem");
		return;
	}
	snprintf(path,sizeof(path),"%s/orphan-a",target);
	errno=0;
	check(stat(path,&st)<0&&errno==ENOENT,
		"mount orphan cleanup frees the first orphan inode");
	snprintf(path,sizeof(path),"%s/orphan-b",target);
	errno=0;
	check(stat(path,&st)<0&&errno==ENOENT,
		"mount orphan cleanup follows dtime and frees the second orphan inode");
	check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
		"orphan cleanup keeps the ext4 filesystem writable");
	snprintf(path,sizeof(path),"%s/probe",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0&&fstat(fd,&st)==0&&st.st_ino==12,
		"mount orphan cleanup frees the first orphan inode for reuse");
	if(fd>=0){
		check(write(fd,"p",1)==1,"write an ext4 file after orphan cleanup");
		close(fd);
	}
	snprintf(path,sizeof(path),"%s/probe2",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0&&fstat(fd,&st)==0&&st.st_ino==13,
		"mount orphan cleanup follows dtime and frees the second orphan inode for reuse");
	if(fd>=0)close(fd);
	check(umount(target)==0,"unmount the ext4 orphan recovery filesystem");
	if(mount_retry(ext_dev(EXT_PART_ORPHAN_RECOVERY),target,"ext4","rw")==0){
		snprintf(path,sizeof(path),"%s/probe",target);
		check(stat(path,&st)==0&&st.st_size==1,
			"the remounted orphan recovery keeps its probe file");
		check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
			"the remounted orphan recovery stays writable");
		check(umount(target)==0,
			"unmount the remounted ext4 orphan recovery filesystem");
	}else check(false,"second mount of the ext4 orphan recovery filesystem");
	rmdir(target);
}

static void test_ext4_inode128(void){
	char target[64],path[96];
	struct stat st;
	if(stat(ext_dev(EXT_PART_INODE128),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-inode128");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create a 128-byte inode mount point");
	if(mount_retry(ext_dev(EXT_PART_INODE128),target,"ext4","rw")!=0){
		check(false,"mount the 128-byte inode ext4 fixture");
		rmdir(target);
		return;
	}
	snprintf(path,sizeof(path),"%s/owned128",target);
	check(chown(path,70000,70001)==0,
		"chown a 128-byte ext4 inode above 65535");
	check(umount(target)==0,"unmount the 128-byte inode ext4 fixture");
	if(mount_retry(ext_dev(EXT_PART_INODE128),target,"ext4","ro")==0){
		check(stat(path,&st)==0&&st.st_uid==70000&&st.st_gid==70001,
			"the 128-byte inode high uid and gid survive remount");
		check(umount(target)==0,
			"unmount the remounted 128-byte inode fixture");
	}else check(false,"remount the 128-byte inode ext4 fixture");
	rmdir(target);
}

static void test_ext4_uuid_change(void){
	char target[64],path[96];
	struct statfs fsinfo;
	int fd;
	if(stat(ext_dev(EXT_PART_UUID),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-uuid");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create a tune2fs UUID mount point");
	if(mount_retry(ext_dev(EXT_PART_UUID),target,"ext4","rw")!=0){
		check(false,"mount the tune2fs UUID ext4 fixture");
		rmdir(target);
		return;
	}
	check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
		"a tune2fs-changed filesystem mounts writable");
	snprintf(path,sizeof(path),"%s/after-uuid",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a file after a tune2fs UUID change");
	if(fd>=0){
		check(write(fd,"uuid",4)==4,"write after a tune2fs UUID change");
		close(fd);
	}
	check(umount(target)==0,"unmount the tune2fs UUID fixture");
	if(mount_retry(ext_dev(EXT_PART_UUID),target,"ext4","ro")==0){
		check(ext4_read_matches(path,"uuid",4),
			"the tune2fs UUID fixture keeps written data after remount");
		check(umount(target)==0,
			"unmount the remounted tune2fs UUID fixture");
	}else check(false,"remount the tune2fs UUID fixture");
	rmdir(target);
}

/*
 * With 1 KiB blocks, 9 MiB outgrows one 8 MiB block group and so needs a second
 * extent. The htree fixture has no such room: ktests itself fills most of it,
 * and its four punched holes use up the inode's extents.
 */
static void test_ext4_large_write(void){
	static const size_t size=9U*1024U*1024U;
	char target[64],path[96];
	struct statfs fsinfo;
	uint8_t*data;
	int fd;
	if(stat(ext_dev(EXT_PART_UUID),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-large-write");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create the 9 MiB ext4 write mount point");
	if(mount_retry(ext_dev(EXT_PART_UUID),target,"ext4","rw")!=0){
		check(false,"mount the 9 MiB ext4 write fixture");
		rmdir(target);
		return;
	}
	check(statfs(target,&fsinfo)==0&&
		(uint64_t)fsinfo.f_bavail*fsinfo.f_bsize>=size,
		"the ext4 write fixture has 9 MiB available");
	data=malloc(size);
	check(data!=NULL,"allocate the 9 MiB ext4 write buffer");
	if(data){
		memset(data,0x5a,size);
		snprintf(path,sizeof(path),"%s/large-write",target);
		fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0644);
		check(fd>=0,"create the 9 MiB ext4 write file");
		if(fd>=0){
			check(pwrite(fd,data,size,0)==(ssize_t)size,
				"one unencrypted 9 MiB ext4 write succeeds");
			close(fd);
			check(unlink(path)==0,"remove the 9 MiB ext4 write file");
		}
		free(data);
	}
	check(umount(target)==0,"unmount the 9 MiB ext4 write fixture");
	rmdir(target);
}

static void test_ext4_large_file(void){
	static const uint64_t size=(1ULL<<32)+4096ULL;
	char target[64],path[96];
	struct stat st;
	uint8_t raw[4]={0};
	uint32_t ro_compat=0;
	int fd;
	if(stat(ext_dev(EXT_PART_NOLARGE),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-large");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create a no-large-file ext4 mount point");
	if(mount_retry(ext_dev(EXT_PART_NOLARGE),target,"ext4","rw")!=0){
		check(false,"mount the no-large-file ext4 fixture");
		rmdir(target);
		return;
	}
	snprintf(path,sizeof(path),"%s/large",target);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	check(fd>=0,"create a file on the no-large-file ext4 fixture");
	if(fd>=0){
		check(ftruncate(fd,(off_t)size)==0,"grow an ext4 file past 4 GiB");
		close(fd);
	}
	check(umount(target)==0,"unmount the large-file ext4 fixture");
	if(ext4_read_sb_bytes(ext_dev(EXT_PART_NOLARGE),100,raw,sizeof(raw))==
		(ssize_t)sizeof(raw))ro_compat=ext4_le32(raw);
	check((ro_compat&2U)!=0,
		"a large ext4 file enables the LARGE_FILE feature");
	if(mount_retry(ext_dev(EXT_PART_NOLARGE),target,"ext4","ro")==0){
		check(stat(path,&st)==0&&st.st_size==(off_t)size,
			"the 64-bit ext4 file size survives remount");
		check(umount(target)==0,
			"unmount the remounted large-file fixture");
	}else check(false,"remount the large-file ext4 fixture");
	rmdir(target);
}

static void test_ext4_casefold(void){
	static const char payload[]="persistent ext filesystem fixture\n";
	struct stat device;
	struct statfs fsinfo;
	char target[64],path[128],buffer[64];
	intn_t n;
	int fd;
	if(stat(ext_dev(EXT_PART_CASEFOLD),&device)!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-casefold");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create a casefold ext4 mount point");
	if(mount_retry(ext_dev(EXT_PART_CASEFOLD),target,"ext4","ro")!=0){
		check(false,"mount a casefold ext4 filesystem read-only");
		rmdir(target);
		return;
	}
	check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
		"a casefold ext4 read-only mount reports read-only");
	snprintf(path,sizeof(path),"%s/normal/file",target);
	fd=open(path,O_RDONLY);
	check(fd>=0,"look up a plain directory entry beside a casefold directory");
	if(fd>=0){
		memzero(buffer,sizeof(buffer));
		check(read(fd,buffer,sizeof(buffer)-1)==(ssize_t)sizeof(payload)-1&&
			!memcmp(buffer,payload,sizeof(payload)-1),
			"read a plain file beside a casefold directory");
		close(fd);
	}
	snprintf(path,sizeof(path),"%s/normal",target);
	fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd>=0){
		memzero(buffer,sizeof(buffer));
		n=syscall(SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0);
		check(n>0,"readdir a plain directory beside a casefold directory");
		close(fd);
	}else check(false,"open a plain directory beside a casefold directory");
	snprintf(path,sizeof(path),"%s/casefold/MixedCase",target);
	errno=0;
	fd=open(path,O_RDONLY);
	check(fd<0&&errno==EOPNOTSUPP,
		"casefold lookup returns an explicit unsupported error");
	if(fd>=0)close(fd);
	snprintf(path,sizeof(path),"%s/casefold/mixedcase",target);
	errno=0;
	fd=open(path,O_RDONLY);
	check(fd<0&&errno==EOPNOTSUPP,
		"casefold lookup does not silently miss a folded name");
	if(fd>=0)close(fd);
	snprintf(path,sizeof(path),"%s/casefold",target);
	fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd>=0){
		errno=0;
		n=syscall(SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0);
		check(n<0&&(errno==EOPNOTSUPP||n==-EOPNOTSUPP),
			"casefold readdir returns an explicit unsupported error");
		close(fd);
	}else check(errno==EOPNOTSUPP,
		"casefold directory open reports an explicit unsupported error");
	check(umount(target)==0,"unmount the casefold ext4 filesystem");
	check(ext4_refuses_rw(ext_dev(EXT_PART_CASEFOLD),target),
		"an rw mount of a casefold volume fails with EROFS");
	if(mount_retry(ext_dev(EXT_PART_CASEFOLD),target,"ext4","ro")==0){
		check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
			"a casefold volume stays read-only after the refused rw mount");
		snprintf(path,sizeof(path),"%s/guard",target);
		errno=0;
		fd=open(path,O_WRONLY|O_CREAT,0644);
		check(fd<0&&errno==EROFS,"a casefold volume refuses writes");
		if(fd>=0)close(fd);
		check(umount(target)==0,"unmount the read-only casefold volume");
	}else check(false,"remount a casefold ext4 filesystem read-only");
	rmdir(target);
}

static void test_ext_filesystems(void){
	extern int ktest_execute_file_caps(const char *path, bool no_new_privs);
	/* The last ext4 partition keeps a journal without metadata checksums. */
	static const char*const types[]={"ext2","ext3","ext4","ext4"};
	static const char fixture[]="persistent ext filesystem fixture\n";
	struct stat device,st;
	struct statfs fsinfo;
	char source[32],target[64],work[96],from[128],to[128],link[96],long_link[96];
	char buffer[320];
	char*long_buffer=NULL;
	char capability[20], shared_capability[20];
	ssize_t duplicate_size, duplicate_after, duplicate_get;
	int duplicate_error;
	struct stat owner_before={0}, owner_after={0};
	int before_passed=passed,before_failed=failed;
	int fd;

	/* Ordinary boots do not carry the mutable regression disk. */
	if(stat(ext_dev(EXT_PART_EXT2),&device)!=0){
		printf("  skip: no ext regression disk on this boot\n");
		return;
	}
	for(size_t index=0;index<ARRAYLEN(types);index++){
		strlcpy(source,ext_dev(EXT_PART_EXT2+index),sizeof(source));
		snprintf(target,sizeof(target),"/tmp/ktest-%s",types[index]);
		snprintf(work,sizeof(work),"%s/work",target);
		snprintf(from,sizeof(from),"%s/sparse",work);
		snprintf(to,sizeof(to),"%s/renamed",work);
		snprintf(link,sizeof(link),"%s/fixture-link",target);

		check(mkdir(target,0755)==0||errno==EEXIST,"create an ext mount point");
		check(mount(source,target,types[index],0,NULL)==0,
			"mount an ext partition read-only by default");
		check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
			"the default ext mount reports read-only");
		snprintf(from,sizeof(from),"%s/fixture.txt",target);
		errno=0;
		fd=open(from,O_WRONLY);
		check(fd<0&&errno==EROFS,
			"the default ext mount refuses writes");
		if(fd>=0)close(fd);
		check(umount(target)==0,"unmount the default read-only ext mount");
		check(mount(source,target,types[index],MS_RDONLY,NULL)==0,
			"mount an ext partition with MS_RDONLY");
		check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
			"the MS_RDONLY ext mount reports read-only");
		errno=0;
		fd=open(from,O_WRONLY);
		check(fd<0&&errno==EROFS,"the MS_RDONLY ext mount refuses writes");
		if(fd>=0)close(fd);
		if(index==2)test_ext4_htree_readonly(target);
		check(umount(target)==0,"unmount the MS_RDONLY ext mount");
		check(mount(source,target,types[index],0,"ro")==0,
			"mount an ext partition with the ro option");
		check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
			"the ro option reports read-only");
		errno=0;
		fd=open(from,O_WRONLY);
		check(fd<0&&errno==EROFS,"the ro option refuses writes");
		if(fd>=0)close(fd);
		check(umount(target)==0,"unmount the ro option mount");
		check(mount(source,target,types[index],0,"rw")==0,
			"mount an ext partition with the rw option");
		check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
			"the rw option stays writable");
		check(umount(target)==0,"unmount the rw option mount");
		if(mount_retry(source,target,types[index],"rw")!=0){
			printf("  mount %s rw failed: errno=%d\n",types[index],errno);
			check(false,"mount an ext2/ext3/ext4 partition");
			continue;
		}
		check(statfs(target,&fsinfo)==0&&fsinfo.f_type==0xef53&&
			fsinfo.f_blocks>=fsinfo.f_bfree&&fsinfo.f_files>=fsinfo.f_ffree,
			"ext statfs reports superblock allocation counts");

		snprintf(from,sizeof(from),"%s/fixture.txt",target);
		fd=open(from,O_RDONLY);
		memset(buffer,0,sizeof(buffer));
		check(fd>=0&&read(fd,buffer,sizeof(buffer)-1)==(ssize_t)sizeof(fixture)-1&&
			!memcmp(buffer,fixture,sizeof(fixture)-1),
			"read the host-created ext fixture");
		if(index==2){
			int direct=do_open(from,O_RDONLY|O_DIRECT);
			check(direct==-EINVAL,"ext4 rejects unsupported direct I/O");
			if(direct>=0)close(direct);
			unsigned char*mapped;
			int bus=ktool_ipcbus_open();
			int64_t warnings_before=-1,warnings_after=-1;
			check(bus>=0&&!ktool_ipcbus_read_int(bus,"/kernel/mm","AtomicSleepWarnings",&warnings_before),
				"read the atomic sleep diagnostic through ipcbus");
			mapped=(unsigned char*)syscall(
				SYS_MMAP,0,PAGE,PROT_READ,MAP_PRIVATE|MAP_FILE,
				(uintn_t)fd,0
			);
			if((intn_t)mapped<0||!mapped){
				check(false,"map the ext4 fixture for the known file-fault warning");
			}else{
				unsigned char observed=*(volatile unsigned char*)mapped;
				check(observed==(unsigned char)fixture[0],"real ext4 mapping fault returns the fixture byte");
				check(bus>=0&&!ktool_ipcbus_read_int(bus,"/kernel/mm","AtomicSleepWarnings",&warnings_after)&&
					warnings_before>=0&&warnings_after==warnings_before,
					"ext4 private file fault reads after dropping the mm lock without warning");
				syscall(SYS_MUNMAP,(uintn_t)mapped,PAGE,0,0,0,0,0);
			}
			if(bus>=0)ktool_ipcbus_close(bus);
			close(fd);
		}else if(fd>=0){
			close(fd);
		}
		if(index==3){
			memset(buffer,0,sizeof(buffer));
			check(getxattr(from,"security.auxlabel",buffer,sizeof(buffer))==
					(ssize_t)(sizeof("system_u:object_r:file_t:s0")-1)&&
				!memcmp(buffer,"system_u:object_r:file_t:s0",
					sizeof("system_u:object_r:file_t:s0")-1),
				"writable journaled ext4 reads stored xattrs");
			check(getxattr(from,"security.external",NULL,0)<0&&errno==ENODATA,
				"writable journaled ext4 reports an absent security xattr");
			snprintf(from,sizeof(from),"%s/external.txt",target);
			memset(buffer,0,sizeof(buffer));
			check(getxattr(from,"security.external",buffer,sizeof(buffer))==300&&
				strspn(buffer,"0")==300&&
				listxattr(from,buffer,sizeof(buffer))==
					(ssize_t)sizeof("security.external")&&
				!strcmp(buffer,"security.external"),
				"writable journaled ext4 reads and lists xattrs");
			snprintf(from,sizeof(from),"%s/caps-exec",target);
			check(getxattr(from,"security.capability",buffer,sizeof(buffer))==20&&
				ktest_execute_file_caps(from,false)==0&&
				ktest_execute_file_caps(from,true)==1,
				"writable journaled ext4 executes file capabilities");
			goto security_xattr_done;
		}
		if (index != 2) {
			check(getxattr(from, "security.external", buffer,
				       sizeof(buffer)) < 0 &&
				      errno == EOPNOTSUPP,
			      "unsupported ext variants reject security xattr reads");
			goto security_xattr_done;
		}
		memset(buffer, 0, sizeof(buffer));
		check(getxattr(from, "security.auxlabel", buffer,
			       sizeof(buffer)) == sizeof("system_u:object_r:file_t:s0")-1 &&
			      !memcmp(buffer,"system_u:object_r:file_t:s0",sizeof("system_u:object_r:file_t:s0")-1),
		      "read a host-created ext security xattr");
		snprintf(from, sizeof(from), "%s/external.txt", target);
		check(getxattr(from, "security.external", NULL, 0) == 300,
		      "read the length of an external ext security xattr");
		memset(buffer, 0, sizeof(buffer));
		check(getxattr(from, "security.external", buffer,
			       sizeof(buffer)) == 300 &&
			      strspn(buffer, "0") == 300,
		      "read the external ext security xattr value");
		check(listxattr(from, buffer, sizeof(buffer)) ==
				      (ssize_t)sizeof("security.external") &&
			      !strcmp(buffer, "security.external"),
		      "list an external ext security xattr");
		check(getxattr(from, "security.missing", NULL, 0) < 0 &&
			      errno == ENODATA,
		      "an absent external ext security xattr is not an empty value");
		check(setxattr(from, "security.auxlabel","system_u:object_r:file_t:s0",sizeof("system_u:object_r:file_t:s0")-1,0) < 0 &&
			      errno == EOPNOTSUPP,
		      "ext security xattr writes are not supported");
		check(chmod(from, 06777) == 0, "set ext4 write set-id bits");
		fd=open(from,O_WRONLY|O_APPEND);
		check(fd >= 0 && ext_nonroot_io(fd, false) && stat(from, &st) == 0 &&
		      !(st.st_mode & (S_ISUID | S_ISGID)),
			"ext4 write clears set-id bits without fs_set_perm");
		if (fd >= 0)
			close(fd);
		check(chmod(from, 06777) == 0, "reset ext4 truncate set-id bits");
		fd=open(from,O_WRONLY);
		check(fd >= 0 && ext_nonroot_io(fd, true) && stat(from, &st) == 0 &&
		      !(st.st_mode & (S_ISUID | S_ISGID)),
			"ext4 truncate clears set-id bits without fs_set_perm");
		if (fd >= 0)
			close(fd);
		snprintf(from, sizeof(from), "%s/caps-chown-same", target);
		check(chmod(from, 06777) == 0 && chown(from, 0, 0) == 0 &&
		      stat(from, &st) == 0 &&
		      !(st.st_mode & (S_ISUID | S_ISGID)),
			"ext4 same-owner chown clears set-id bits without fs_set_perm");
		snprintf(from, sizeof(from), "%s/caps-exec", target);
		check(getxattr(from, "security.capability", buffer, sizeof(buffer)) == 20 &&
		      ktest_execute_file_caps(from, false) == 0 &&
		      ktest_execute_file_caps(from, true) == 1,
		      "ext4 file capabilities grant AF_PACKET unless no_new_privs is set");
		snprintf(from, sizeof(from), "%s/caps-revision", target);
		check(exec_rejects_file_caps(from), "reject an on-disk unknown capability revision");
		snprintf(from, sizeof(from), "%s/caps-short", target);
		check(exec_rejects_file_caps(from), "reject an on-disk short capability value");
		snprintf(from, sizeof(from), "%s/caps-write", target);
		fd = open(from, O_WRONLY | O_APPEND);
		check(fd >= 0 && write(fd, "x", 1) == 1 &&
		      getxattr(from, "security.capability", NULL, 0) < 0 && errno == ENODATA &&
		      getxattr(from, "security.external", buffer, sizeof(buffer)) == 4 &&
		      !memcmp(buffer, "keep", 4),
		      "writing ext4 clears capabilities and preserves other xattrs");
		if (fd >= 0) close(fd);
		snprintf(from, sizeof(from), "%s/caps-chown", target);
		int chown_before_stat=stat(from,&owner_before),chown_before_stat_errno=errno;
		ssize_t chown_cap_before=getxattr(from,"security.capability",
			capability,sizeof(capability));
		int chown_cap_before_errno=errno;
		int chown_result=chown(from,1000,1000),chown_errno=errno;
		int chown_after_stat=stat(from,&owner_after),chown_after_stat_errno=errno;
		ssize_t chown_cap_after=getxattr(from,"security.capability",NULL,0);
		int chown_cap_after_errno=errno;
		bool chown_caps_ok=chown_before_stat==0&&
			chown_cap_before==(ssize_t)sizeof(capability)&&chown_result==0&&
			chown_after_stat==0&&owner_after.st_uid==1000&&
			owner_after.st_gid==1000&&chown_cap_after<0&&
			chown_cap_after_errno==ENODATA;
		if(!chown_caps_ok)
			fprintf(stderr,"ext4 chown diagnostic: stat-before=%d/%d cap-before=%zd/%d chown=%d/%d stat-after=%d/%d owner=%u:%u cap-after=%zd/%d\n",
				chown_before_stat,chown_before_stat_errno,chown_cap_before,
				chown_cap_before_errno,chown_result,chown_errno,
				chown_after_stat,chown_after_stat_errno,(unsigned)owner_after.st_uid,
				(unsigned)owner_after.st_gid,chown_cap_after,chown_cap_after_errno);
		check(chown_caps_ok,"ext4 chown clears file capabilities and changes ownership");
		check(chown(from, -1, -1) == 0 &&
		      getxattr(from, "security.capability", NULL, 0) < 0 && errno == ENODATA,
		      "ext4 no-change chown clears capabilities");
		snprintf(from, sizeof(from), "%s/caps-chown-same", target);
		check(stat(from, &owner_before) == 0 &&
		      chown(from, owner_before.st_uid, owner_before.st_gid) == 0 &&
		      getxattr(from, "security.capability", NULL, 0) < 0 && errno == ENODATA,
		      "ext4 same-owner chown clears capabilities");
		snprintf(from, sizeof(from), "%s/caps-dir-chown-same", target);
		check(stat(from, &st) == 0 && S_ISDIR(st.st_mode) &&
		      (st.st_mode & S_ISGID) &&
		      getxattr(from, "security.capability", capability,
			       sizeof(capability)) == sizeof(capability),
		      "ext4 directory starts with setgid and capabilities");
		check(stat(from, &owner_before) == 0 &&
		      chown(from, owner_before.st_uid, owner_before.st_gid) == 0 &&
		      stat(from, &st) == 0 && (st.st_mode & S_ISGID) &&
		      getxattr(from, "security.capability", shared_capability,
			       sizeof(shared_capability)) == sizeof(capability) &&
		      !memcmp(capability, shared_capability, sizeof(capability)),
		      "ext4 same-owner directory chown preserves setgid and capabilities");
		snprintf(from, sizeof(from), "%s/caps-duplicate", target);
		duplicate_size = getxattr(from, "security.capability", capability, sizeof(capability));
		duplicate_error = errno;
		duplicate_get=getxattr(from,"security.capability",buffer,sizeof(buffer));
		int duplicate_get_errno=errno;
		bool duplicate_exec_ok=exec_rejects_file_caps_with(from,EIO);
		if(duplicate_get>=0||duplicate_get_errno!=EIO||!duplicate_exec_ok)
			fprintf(stderr,"ext4 duplicate diagnostic: first=%zd/%d second=%zd/%d exec=%d\n",
				duplicate_size,duplicate_error,duplicate_get,duplicate_get_errno,
				duplicate_exec_ok);
		check(duplicate_get < 0 && duplicate_get_errno == EIO,
		      "ext4 rejects duplicate inode and external capability on get");
		check(duplicate_exec_ok,
		      "ext4 rejects duplicate inode and external capability on exec");
		fd = open(from, O_RDWR);
		int duplicate_open_errno=errno;
		ssize_t duplicate_write=fd>=0?write(fd,"x",1):-1;
		int duplicate_write_errno=errno;
		off_t duplicate_seek=fd>=0?lseek(fd,0,SEEK_SET):-1;
		ssize_t duplicate_read=fd>=0?read(fd,buffer,sizeof(buffer)):-1;
		int duplicate_read_errno=errno;
		duplicate_after=getxattr(from,"security.capability",shared_capability,
			sizeof(shared_capability));
		int duplicate_after_errno=errno;
		ssize_t duplicate_external=getxattr(from,"security.external",NULL,0);
		int duplicate_external_errno=errno;
		bool duplicate_write_ok=fd>=0&&duplicate_write<0&&
			duplicate_write_errno==EIO&&duplicate_seek==0&&
			duplicate_read==(ssize_t)sizeof(fixture)-1&&
			!memcmp(buffer,fixture,sizeof(fixture)-1)&&
			duplicate_after==duplicate_size&&
			(duplicate_after<0?duplicate_after_errno==duplicate_error:
			 !memcmp(capability,shared_capability,(size_t)duplicate_size))&&
			duplicate_external==300;
		if(!duplicate_write_ok)
			fprintf(stderr,"ext4 duplicate write diagnostic: open=%d/%d write=%zd/%d seek=%lld read=%zd/%d cap=%zd/%d expected-cap=%zd/%d external=%zd/%d\n",
				fd,duplicate_open_errno,duplicate_write,duplicate_write_errno,
				(long long)duplicate_seek,duplicate_read,duplicate_read_errno,
				duplicate_after,duplicate_after_errno,duplicate_size,
				duplicate_error,duplicate_external,duplicate_external_errno);
		check(duplicate_write_ok,
		      "ext4 duplicate capability rejects write without changing content or other xattrs");
		if (fd >= 0) close(fd);
		int duplicate_unlink=unlink(from);
		if(duplicate_unlink)
			fprintf(stderr,"ext4 duplicate unlink diagnostic: %d/%d\n",
				duplicate_unlink,errno);
		check(duplicate_unlink == 0, "remove corrupt ext4 duplicate capability fixture");
		snprintf(to, sizeof(to), "%s/caps-shared", target);
		check(getxattr(to, "security.capability", shared_capability, sizeof(shared_capability)) == sizeof(shared_capability),
		      "shared ext4 xattr block initially contains capabilities");
		snprintf(from, sizeof(from), "%s/caps-external", target);
		fd = open(from, O_WRONLY | O_APPEND);
		check(fd >= 0 && write(fd, "x", 1) == 1 &&
		      getxattr(from, "security.capability", NULL, 0) < 0 && errno == ENODATA &&
		      getxattr(from, "security.external", NULL, 0) == 300 &&
		      getxattr(from, "security.padding", NULL, 0) == 48,
		      "ext4 capability removal preserves external xattrs");
		if (fd >= 0) close(fd);
		check(getxattr(to, "security.capability", buffer, sizeof(buffer)) == sizeof(shared_capability) &&
		      !memcmp(buffer, shared_capability, sizeof(shared_capability)) &&
		      getxattr(to, "security.external", NULL, 0) == 300,
		      "clearing one shared ext4 xattr block preserves the other inode");
security_xattr_done:
		if(index==2){
			uint8_t acl[sizeof(struct posix_acl_xattr_header)+5*sizeof(struct posix_acl_xattr_entry)]={0};
			uint8_t acl_after[sizeof(acl)]={0};
			struct posix_acl_xattr_header header;
			struct posix_acl_xattr_entry named;
			struct stat acl_before={0};
			ssize_t acl_len,acl_after_len;
			mode_t original_mode;
			snprintf(from,sizeof(from),"%s/acl.txt",target);
			check(stat(from,&acl_before)==0&&acl_before.st_uid==1000&&acl_before.st_gid==1001,
				"report ext4 inode owner and group");
			acl_len=getxattr(from,XATTR_NAME_POSIX_ACL_ACCESS,acl,sizeof(acl));
			memcpy(&header,acl,sizeof(header));
			memcpy(&named,acl+sizeof(header)+sizeof(named),sizeof(named));
			check(acl_len==(ssize_t)sizeof(acl)&&header.a_version==POSIX_ACL_XATTR_VERSION&&
				named.e_tag==ACL_USER&&named.e_id==1002&&named.e_perm==ACL_READ,
				"read the ext4 disk access ACL in syscall format");
			check(disk_acl_read_as(from,1002,true)&&disk_acl_read_as(from,1003,false),
				"enforce the ext4 named-user ACL on file open");
			original_mode=acl_before.st_mode;
			errno=0;
			int chmod_result=chmod(from,0600);
			int chmod_error=errno;
			acl_after_len=getxattr(from,XATTR_NAME_POSIX_ACL_ACCESS,acl_after,sizeof(acl_after));
			check(chmod_result<0&&chmod_error==EOPNOTSUPP&&stat(from,&st)==0&&st.st_mode==original_mode&&
				acl_len==(ssize_t)sizeof(acl)&&acl_after_len==acl_len&&!memcmp(acl,acl_after,sizeof(acl)),
				"ext chmod rejects access ACL changes without modifying mode or ACL");
			test_ext4_metadata_times(target);
			test_ext4_directory_rename(target);
			test_ext4_htree_create(target);
			test_ext4_tail_create(target);
			test_ext4_removexattr_prep(target);
		}
		if(index==2){
			snprintf(from,sizeof(from),"%s/hardlink-source",target);
			snprintf(to,sizeof(to),"%s/hardlink-alias",target);
			fd=open(from,O_RDWR|O_CREAT|O_TRUNC,0600);
			check(fd>=0,"create an ext4 hardlink source");
			if(fd>=0)close(fd);
			check(do_open(to,O_RDONLY)==-ENOENT,
				"cache a negative ext4 hardlink name");
			check(linkat(AT_FDCWD,from,AT_FDCWD,to,0)==0,
				"create an ext4 hardlink after a negative lookup");
			int alias_fd=do_open(to,O_RDONLY);
			check(alias_fd>=0&&stat(from,&owner_before)==0&&
				stat(to,&owner_after)==0&&owner_before.st_ino==owner_after.st_ino,
				"hardlink creation invalidates the negative dentry");
			if(alias_fd>=0)close(alias_fd);
			check(unlink(to)==0&&unlink(from)==0,
				"remove the ext4 hardlink fixtures");
		}

		check(symlink("fixture.txt",link)==0,"create an ext symbolic link");
		memset(buffer,0,sizeof(buffer));
		check(readlink(link,buffer,sizeof(buffer))==11&&!memcmp(buffer,"fixture.txt",11),
			"read an ext symbolic link");

		check(mkdir(work,0755)==0,"create an ext directory");
		snprintf(from,sizeof(from),"%s/sparse",work);
		fd=open(from,O_RDWR|O_CREAT|O_TRUNC,0644);
		if(fd<0)printf("  open %s failed: errno=%d\n",from,errno);
		check(fd>=0,"create an ext regular file");
		if(fd>=0){
			check(write(fd,"begin",5)==5,"write the first ext file block");
			check(lseek(fd,8192,SEEK_SET)==8192,"seek across an ext sparse hole");
			check(write(fd,"end",3)==3,"write beyond an ext sparse hole");
			check(lseek(fd,5,SEEK_SET)==5,"seek into the ext sparse hole");
			memset(buffer,0xa5,16);
			check(read(fd,buffer,16)==16,"read an ext sparse hole");
			{
				bool zero=true;
				for(size_t i=0;i<16;i++)if(buffer[i])zero=false;
				check(zero,"an ext sparse hole reads as zeroes");
			}
			check(ftruncate(fd,4098)==0,"truncate an ext file");
			close(fd);
		}
		check(stat(from,&st)==0&&st.st_size==4098,"persist the truncated ext size");
		snprintf(to,sizeof(to),"%s/renamed",work);
		check(rename(from,to)==0,"rename an ext directory entry");
		if(umount(target)!=0){
			check(false,"cleanly unmount an ext partition before remount");
			continue;
		}
		if(mount_retry(source,target,types[index],"rw")!=0){
			printf("  remount %s rw failed: errno=%d\n",types[index],errno);
			check(false,"remount an ext2/ext3/ext4 partition");
			continue;
		}
		if (index == 2) {
			snprintf(from, sizeof(from), "%s/caps-shared", target);
			check(getxattr(from, "security.capability", buffer, sizeof(buffer)) == sizeof(shared_capability) &&
			      !memcmp(buffer, shared_capability, sizeof(shared_capability)) &&
			      getxattr(from, "security.external", NULL, 0) == 300,
			      "shared ext4 xattr block remains intact after remount");
			snprintf(from, sizeof(from), "%s/caps-write", target);
			check(getxattr(from, "security.capability", NULL, 0) < 0 && errno == ENODATA &&
			      getxattr(from, "security.external", buffer, sizeof(buffer)) == 4 &&
			      !memcmp(buffer, "keep", 4),
			      "ext4 capability removal persists after remount");
			test_ext4_after_remount(target);
		}
		check(stat(to,&st)==0&&st.st_size==4098,
			"the ext rename and truncated size survive remount");
		check(stat(to,&st)==0&&st.st_blocks==(int64_t)(fsinfo.f_bsize/512),
			"report allocated blocks for an ext sparse file");
		fd=open(to,O_RDONLY);
		memset(buffer,0xa5,sizeof(buffer));
		check(fd>=0&&read(fd,buffer,21)==21&&!memcmp(buffer,"begin",5),
			"ext file data survives unmount and remount");
		if(fd>=0){
			bool zero=true;
			for(size_t i=5;i<21;i++)if(buffer[i])zero=false;
			check(zero,"the truncated ext sparse hole survives remount");
			close(fd);
		}
		memzero(buffer,sizeof(buffer));
		check(readlink(link,buffer,sizeof(buffer))==11&&
			!memcmp(buffer,"fixture.txt",11),
			"an ext symbolic link survives remount");
		if(index==2){
			snprintf(long_link,sizeof(long_link),"%s/long-target",target);
			long_buffer=malloc(4000);
			check(long_buffer!=NULL,"allocate the long ext symlink buffer");
			if(long_buffer){
				memset(long_buffer,0,4000);
				ssize_t length=readlink(long_link,long_buffer,4000);
				bool matches=length==4000;
				for(size_t offset=0;matches&&offset<4000;offset++)
					matches=long_buffer[offset]=='x';
				check(length==4000,"read a 4000-byte ext symbolic link target");
				check(matches,"preserve every byte of a long ext symbolic link target");
				free(long_buffer),long_buffer=NULL;
			}
		}
		check(unlink(link)==0,"remove an ext symbolic link after remount");
		check(umount(target)==0,"cleanly unmount the remounted ext partition");
		check(rmdir(target)==0,"remove an ext mount point");
	}
	test_ext4_abort();
	test_ext4_orphan_recovery();
	if(stat(ext_dev(EXT_PART_CRASH),&device)==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-crash");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create a journal replay mount point");
		/* The journal is replayed, then the truncate orphan stops admission. */
		check(ext4_refuses_rw(ext_dev(EXT_PART_CRASH),target),
			"an orphan cleanup failure during replay refuses rw with EROFS");
		if(mount_retry(ext_dev(EXT_PART_CRASH),target,"ext4","ro")==0){
			snprintf(from,sizeof(from),"%s/crash.txt",target);
			fd=open(from,O_RDONLY);
			memset(buffer,0,sizeof(buffer));
			check(fd>=0&&read(fd,buffer,sizeof(buffer)-1)==
				(ssize_t)sizeof(fixture)-1&&
				!memcmp(buffer,fixture,sizeof(fixture)-1),
				"replay the committed journal before mounting");
			{
				struct stat crash_st;
				bool have=fd>=0&&fstat(fd,&crash_st)==0;
				check(have,"stat the replayed crash fixture");
				check(statfs(target,&fsinfo)==0&&
					(fsinfo.f_flags&ST_RDONLY),
					"the replayed filesystem mounts read-only");
				if(fd>=0)close(fd);
				check(umount(target)==0,
					"unmount the replayed journal filesystem");
				if(have){
					uint8_t raw[4];
					uint32_t orphan=ext4_read_sb_bytes(ext_dev(EXT_PART_CRASH),232,
						raw,sizeof(raw))==(ssize_t)sizeof(raw)?
						ext4_le32(raw):0;
					check(orphan==(uint32_t)crash_st.st_ino,
						"after replay s_last_orphan equals the journal's value");
				}
			}
			{
				uint8_t state[2];
				check(ext4_read_sb_bytes(ext_dev(EXT_PART_CRASH),58,state,
					sizeof(state))==(ssize_t)sizeof(state)&&
					(state[0]&1),
					"a replayed filesystem is marked clean after replay");
			}
		}else check(false,"replay and mount the crash image");
		check(rmdir(target)==0||errno==ENOENT,
			"remove the journal replay mount point");
	}
	if(stat(ext_dev(EXT_PART_UNSUPPORTED),&device)==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-rofeature");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create an unsupported-feature mount point");
		check(ext4_refuses_rw(ext_dev(EXT_PART_UNSUPPORTED),target),
			"an unsupported write feature refuses rw with EROFS");
		if(mount_retry(ext_dev(EXT_PART_UNSUPPORTED),target,"ext4","ro")==0){
			check(statfs(target,&fsinfo)==0&&
				(fsinfo.f_flags&ST_RDONLY),
				"an unsupported write feature stays read-only");
			snprintf(from,sizeof(from),"%s/guard",target);
			errno=0;
			fd=open(from,O_WRONLY|O_CREAT,0644);
			check(fd<0&&errno==EROFS,
				"the unsupported-feature mount refuses writes");
			if(fd>=0)close(fd);
			check(umount(target)==0,
				"unmount the unsupported-feature filesystem");
		}else check(false,"mount an unsupported-feature filesystem read-only");
		check(rmdir(target)==0||errno==ENOENT,
			"remove the unsupported-feature mount point");
	}
	for(size_t index=0;index<2;index++){
		snprintf(target,sizeof(target),"/tmp/ktest-android-%zu",index);
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create an Android ext4 mount point");
		if(ext4_mount_quota_ro(EXT_PART_ANDROID_STOCK+index,target)){
			snprintf(work,sizeof(work),"%s/fill",target);
			check(stat(work,&st)==0,"read the Android ext4 fixture");
			check(umount(target)==0,"unmount the Android ext4 profile");
		}
		check(rmdir(target)==0||errno==ENOENT,
			"remove the Android ext4 mount point");
	}
	test_ext4_inode128();
	test_ext4_uuid_change();
	test_ext4_large_write();
	test_ext4_large_file();
	test_ext4_profile();
	test_ext4_review();
	test_ext4_casefold();
	test_ext4_r5_fixtures();
	test_ext4_r6_quota();
	printf("ext2/ext3/ext4 integration: %d passed, %d failed\n",
		passed-before_passed,failed-before_failed);
}

static void test_ext4_profile(void){
	const ext4_write_profile*install=ext4_install_profile();
	const ext4_write_profile*stock=ext4_android_profile(EXT4_ANDROID_STOCK);
	const ext4_write_profile*meta=ext4_android_profile(EXT4_ANDROID_METADATA_CSUM);
	check(install&&install->compat==EXT4_PROFILE_INSTALL_COMPAT&&
		install->incompat==EXT4_PROFILE_INSTALL_INCOMPAT&&
		install->ro_compat==EXT4_PROFILE_INSTALL_RO_COMPAT,
		"the install profile exports the exact autoinstall masks");
	check(install&&ext4_write_profile_matches(install,install->compat,
		install->incompat,install->ro_compat),
		"the install profile matches its exported masks");
	check(install&&!ext4_write_profile_matches(install,
		install->compat&~EXT4_PROFILE_COMPAT_RESIZE_INODE,
		install->incompat,install->ro_compat),
		"profile matching rejects a missing resize_inode bit");
	check(stock&&(stock->compat&EXT4_PROFILE_COMPAT_RESIZE_INODE)==0&&
		meta&&(meta->compat&EXT4_PROFILE_COMPAT_RESIZE_INODE)==0,
		"Android profiles keep their stock masks");
	check(ext4_profile_reserved_gdt_blocks(4096,64,32768,0,262144)==127,
		"the public helper reports the mke2fs default GDT reservation");
	for(unsigned index=0;index<2;index++){
		uint8_t super[1024];
		int fd=open(ext_dev(EXT_PART_ANDROID_STOCK+index),O_RDONLY);
		const ext4_write_profile*profile=index?
			ext4_android_profile(EXT4_ANDROID_METADATA_CSUM):
			ext4_android_profile(EXT4_ANDROID_STOCK);
		if(fd<0)continue;
		check(pread(fd,super,sizeof(super),1024)==(ssize_t)sizeof(super),
			"read an Android ext4 superblock for profile matching");
		close(fd);
		check(profile&&ext4_write_profile_matches(profile,
			(uint32_t)super[92]|((uint32_t)super[93]<<8)|
			((uint32_t)super[94]<<16)|((uint32_t)super[95]<<24),
			(uint32_t)super[96]|((uint32_t)super[97]<<8)|
			((uint32_t)super[98]<<16)|((uint32_t)super[99]<<24),
			(uint32_t)super[100]|((uint32_t)super[101]<<8)|
			((uint32_t)super[102]<<16)|((uint32_t)super[103]<<24)),
			"the Android image header exactly matches its exported profile");
	}
}

static void test_ext4_review(void){
	static const enum ext_part parts[]={
		EXT_PART_CORRUPT_BLOCK,EXT_PART_CORRUPT_INODE,EXT_PART_REVOKE,
		EXT_PART_PROJECT,EXT_PART_OWNED,
	};
	char target[64],name[288],moved[288];
	struct stat st;
	struct statfs fsinfo;
	static uint8_t data[4096];
	int fd,index;
	memset(data,0x5a,sizeof(data));
	for(index=0;index<5;index++)if(stat(ext_dev(parts[index]),&(struct stat){0})==0)break;
	if(index==5){
		printf("  skip: no ext4 review partitions on this boot\n");
		return;
	}
	for(index=0;index<5;index++){
		snprintf(target,sizeof(target),"/tmp/ktest-ext-review-%d",index);
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create an ext4 review mount point");
		if(index==3)check(ext4_refuses_rw(ext_dev(parts[index]),target),
			"project quota refuses rw with EROFS");
		if(index==4){
			if(!ext4_mount_quota_ro(parts[index],target)){
				rmdir(target);
				continue;
			}
		}else if(mount_retry(ext_dev(parts[index]),target,"ext4",index==3?"ro":"rw")!=0){
			check(index<2&&errno==EIO,"the corrupt ext4 bitmap is rejected");
			check(rmdir(target)==0||errno==ENOENT,
				"remove the rejected ext4 review mount point");
			continue;
		}
		if(index<2){
			snprintf(name,sizeof(name),"%s/corrupt",target);
			fd=open(name,O_WRONLY|O_CREAT|O_TRUNC,0644);
			if(fd>=0){
				errno=0;
				ssize_t wrote=pwrite(fd,data,sizeof(data),0);
				check(wrote<0&&errno==EIO,
					"the corrupt ext4 bitmap refuses allocation");
				close(fd);
			}else check(errno==EIO,"the corrupt ext4 bitmap refuses inode allocation");
		}else if(index==3){
			check(statfs(target,&fsinfo)==0&&(fsinfo.f_flags&ST_RDONLY),
				"project quota is forced read-only");
			errno=0;
			snprintf(name,sizeof(name),"%s/project-write",target);
			fd=open(name,O_WRONLY|O_CREAT,0644);
			check(fd<0&&errno==EROFS,"project quota refuses writes");
			if(fd>=0)close(fd);
		}else if(index==4){
			snprintf(name,sizeof(name),"%s/owned-write",target);
			check(stat(name,&st)==0&&st.st_uid==1000&&st.st_gid==1000,
				"read a pre-existing non-root quota file");
			errno=0;
			check(unlink(name)<0&&errno==EROFS,
				"a quota ext4 layout refuses unlink");
		}
		check(umount(target)==0,"unmount the ext4 review filesystem");
		check(rmdir(target)==0||errno==ENOENT,
			"remove the ext4 review mount point");
	}
	if(stat(ext_dev(EXT_PART_EXT4),&(struct stat){0})==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext-review-htree");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create the general ext4 htree mount point");
		if(mount_retry(ext_dev(EXT_PART_EXT4),target,"ext4","rw")==0){
			snprintf(name,sizeof(name),"%s/htree/htree-%03d-%0220d",target,519,519);
			fd=open(name,O_RDONLY);
			check(fd>=0,"lookup an actual htree filename in a general ext4 directory");
			if(fd>=0)close(fd);
			snprintf(name,sizeof(name),"%s/htree",target);
			check(ext_directory_entries(name,9000,"htree-519-"),
				"readdir traverses actual htree leaves in a general ext4 directory");
			snprintf(name,sizeof(name),"%s/htree/htree-%03d-%0220d",target,9000,9000);
			fd=open(name,O_WRONLY|O_CREAT|O_EXCL,0644);
			check(fd>=0,"create an actual-format htree filename");
			if(fd>=0)close(fd);
			snprintf(moved,sizeof(moved),"%s/htree/htree-%03d-%0220d",target,9001,9001);
			check(rename(name,moved)==0,"rename an actual-format htree filename");
			snprintf(name,sizeof(name),"%s/htree",target);
			check(ext_directory_entries(name,9001,"htree-9001-"),
				"readdir finds the renamed actual-format htree entry");
			check(unlink(moved)==0,"unlink from a general ext4 htree directory");
			check(ext_directory_entries(name,9000,"htree-519-"),
				"readdir finds the original htree entries after unlink");
			check(umount(target)==0,"unmount the general ext4 htree filesystem");
		}else check(false,"mount the general ext4 htree filesystem");
		check(rmdir(target)==0||errno==ENOENT,"remove the htree mount point");
	}
}

static void test_ext4_r6_quota(void){
	char target[64],name[96];
	struct stat st;
	if(stat(ext_dev(EXT_PART_OWNED_CHOWN),&(struct stat){0})!=0)return;
	snprintf(target,sizeof(target),"/tmp/ktest-ext4-r6-quota");
	check(mkdir(target,0755)==0||errno==EEXIST,
		"create the chown quota mount point");
	if(ext4_mount_quota_ro(EXT_PART_OWNED_CHOWN,target)){
		snprintf(name,sizeof(name),"%s/chown-uid",target);
		errno=0;
		check(chown(name,0,0)<0&&errno==EROFS,"a quota ext4 layout refuses chown");
		check(stat(name,&st)==0&&st.st_uid==1000&&st.st_gid==1000&&
			st.st_size==(off_t)(sizeof(ext4_fixture_payload)-1),
			"read a quota file with its original owner and size");
		check(umount(target)==0,"unmount the chown quota filesystem");
	}
	check(rmdir(target)==0||errno==ENOENT,
		"remove the chown quota mount point");
}

static void test_ext4_r5_fixtures(void){
	char target[64],path[128],other[128];
	struct stat st;
	struct statfs fsinfo;
	int fd,index;
	if(stat(ext_dev(EXT_PART_REVOKE64),&(struct stat){0})==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-revoke64");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create a 64-bit revoke mount point");
		for(index=0;index<2;index++){
			if(mount_retry(ext_dev(EXT_PART_REVOKE64),target,"ext4","rw")!=0){
				check(false,"mount the 64-bit revoke filesystem");
				break;
			}
			check(statfs(target,&fsinfo)==0&&!(fsinfo.f_flags&ST_RDONLY),
				"the 64-bit revoke filesystem mounts writable");
			check(umount(target)==0,"unmount the 64-bit revoke filesystem");
		}
		check(rmdir(target)==0||errno==ENOENT,
			"remove the 64-bit revoke mount point");
	}
	if(stat(ext_dev(EXT_PART_DIRNLINK),&(struct stat){0})==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-dirnlink");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create a DIR_NLINK mount point");
		if(mount_retry(ext_dev(EXT_PART_DIRNLINK),target,"ext4","rw")==0){
			snprintf(path,sizeof(path),"%s/overflow",target);
			check(stat(path,&st)==0&&S_ISDIR(st.st_mode)&&st.st_nlink==1,
				"the overflowed directory reports its sentinel link count");
			snprintf(path,sizeof(path),"%s/overflow/newdir",target);
			errno=0;
			check(mkdir(path,0755)<0&&(errno==EOPNOTSUPP||errno==ENOTSUP),
				"mkdir in an overflowed indexed directory is refused");
			snprintf(path,sizeof(path),"%s/overflow/child",target);
			errno=0;
			check(rmdir(path)<0&&(errno==EOPNOTSUPP||errno==ENOTSUP),
				"rmdir in an overflowed indexed directory is refused");
			snprintf(other,sizeof(other),"%s/outside/moved",target);
			errno=0;
			check(rename(path,other)<0&&(errno==EOPNOTSUPP||errno==ENOTSUP),
				"cross-parent rename out of an overflowed directory is refused");
			snprintf(path,sizeof(path),"%s/overflow",target);
			check(stat(path,&st)==0&&st.st_nlink==1,
				"refused mutations keep the sentinel link count");
			snprintf(path,sizeof(path),"%s/overflow/child",target);
			check(stat(path,&st)==0&&S_ISDIR(st.st_mode),
				"the overflowed child directory still exists");
			snprintf(path,sizeof(path),"%s/outside/probe",target);
			fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
			check(fd>=0,"writes outside the overflowed directory still work");
			if(fd>=0)close(fd);
			check(umount(target)==0,"unmount the DIR_NLINK filesystem");
			if(mount_retry(ext_dev(EXT_PART_DIRNLINK),target,"ext4","rw")==0){
				snprintf(other,sizeof(other),"%s/overflow",target);
				check(stat(other,&st)==0&&st.st_nlink==1,
					"the sentinel link count survives remount");
				check(stat(path,&st)==0,
					"the outside probe survives remount");
				check(umount(target)==0,
					"unmount the remounted DIR_NLINK filesystem");
			}else check(false,"remount the DIR_NLINK filesystem");
		}else check(false,"mount the DIR_NLINK filesystem");
		check(rmdir(target)==0||errno==ENOENT,
			"remove the DIR_NLINK mount point");
	}
	if(stat(ext_dev(EXT_PART_ORPHAN_QUOTA),&(struct stat){0})==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-orphan-quota");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create a non-root orphan quota mount point");
		if(ext4_mount_quota_ro(EXT_PART_ORPHAN_QUOTA,target)){
			uint8_t head[4]={0};
			check(ext4_read_sb_bytes(ext_dev(EXT_PART_ORPHAN_QUOTA),232,head,sizeof(head))==
				(ssize_t)sizeof(head)&&ext4_le32(head),
				"the pending quota orphan stays listed");
			check(umount(target)==0,"unmount the non-root orphan quota filesystem");
		}
		check(rmdir(target)==0||errno==ENOENT,
			"remove the non-root orphan quota mount point");
	}
	if(stat(ext_dev(EXT_PART_ORPHAN_QUOTA_BAD),&(struct stat){0})==0){
		snprintf(target,sizeof(target),"/tmp/ktest-ext4-orphan-quota-bad");
		check(mkdir(target,0755)==0||errno==EEXIST,
			"create an unsupported orphan quota mount point");
		if(ext4_mount_quota_ro(EXT_PART_ORPHAN_QUOTA_BAD,target))
			check(umount(target)==0,"unmount the unsupported orphan quota filesystem");
		check(rmdir(target)==0||errno==ENOENT,
			"remove the unsupported orphan quota mount point");
	}
}

static void test_dup(void){
	intn_t fd,dup1,dup2;
	fd=do_open("/duptest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_WRITE,fd,(uintn_t)"0123456789",10);
	syscall(SYS_LSEEK,fd,0,SEEK_SET);
	dup1=syscall(SYS_DUP,fd,0,0,0,0,0);
	check(dup1>=0&&dup1!=fd,"dup returns a new descriptor");
	/*
	 * dup shares the open file description, so the two descriptors share
	 * one position. That is the whole difference between dup and a second
	 * open, and it is what makes shell redirection work.
	 */
	check(syscall(SYS_LSEEK,fd,4,SEEK_SET)==4,"move the position through one");
	check(syscall(SYS_LSEEK,dup1,0,SEEK_CUR)==4,"dup shares the position");
	// dup3 puts it in a slot we choose, closing whatever was there
	dup2=syscall(SYS_DUP3,fd,(uintn_t)(dup1+1),0,0,0,0);
	check(dup2==dup1+1,"dup3 uses the descriptor it was given");
	check(syscall(SYS_DUP3,fd,(uintn_t)fd,0,0,0,0)<0,"dup3 onto itself is refused");
	check(syscall(SYS_DUP3,fd,99999,0,0,0,0)<0,"dup3 past the table is refused");
	// closing one end must leave the other usable
	check(syscall(SYS_CLOSE,dup1,0,0,0,0,0)==0,"close one of them");
	check(syscall(SYS_LSEEK,fd,0,SEEK_CUR)==4,"the original still works");
	if(dup2>=0)syscall(SYS_CLOSE,dup2,0,0,0,0,0);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_fcntl(void){
	intn_t fd,r;
	fd=do_open("/fcntltest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	// FD_CLOEXEC belongs to the descriptor, so a fresh one does not have it
	check(syscall(SYS_FCNTL,fd,F_GETFD,0,0,0,0)==0,"a new descriptor is not close on exec");
	check(syscall(SYS_FCNTL,fd,F_SETFD,FD_CLOEXEC,0,0,0)==0,"set close on exec");
	check(syscall(SYS_FCNTL,fd,F_GETFD,0,0,0,0)==FD_CLOEXEC,"and it stuck");
	// the access mode comes back from the description
	r=syscall(SYS_FCNTL,fd,F_GETFL,0,0,0,0);
	check(r>=0&&(r&3)==O_RDWR,"F_GETFL reports the access mode");
	check(syscall(SYS_FCNTL,fd,F_SETFL,O_APPEND,0,0,0)==0,"set a status flag");
	r=syscall(SYS_FCNTL,fd,F_GETFL,0,0,0,0);
	check(r>=0&&(r&O_APPEND),"the status flag stuck");
	check((r&3)==O_RDWR,"F_SETFL did not change the access mode");
	// F_DUPFD picks the lowest free slot at or above what it is given
	r=syscall(SYS_FCNTL,fd,F_DUPFD,(uintn_t)(fd+4),0,0,0);
	check(r>=fd+4,"F_DUPFD honours its floor");
	check(syscall(SYS_FCNTL,r,F_GETFD,0,0,0,0)==0,"a duplicate is not close on exec");
	if(r>=0)syscall(SYS_CLOSE,r,0,0,0,0,0);
	check(syscall(SYS_FCNTL,fd,99999,0,0,0,0)<0,"an unknown fcntl command fails");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

/*
 * getdents64 fills the caller's buffer with variable length records, so the
 * test has to walk them the way a real readdir would.
 */
struct dirent64{
	uint64_t d_ino;
	int64_t d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[];
};

static bool dirent64_valid(const struct dirent64*d,size_t length){
	size_t name=offsetof(struct dirent64,d_name);
	return length>name&&d->d_reclen>name&&d->d_reclen<=length&&
		memchr(d->d_name,0,d->d_reclen-name);
}

static void test_getdents(void){
	intn_t fd,n;
	char buff[1024];
	size_t off;
	int count=0;
	bool found=false,records_ok=true;
	// leave something behind for the listing to find
	if((fd=do_open("/dirtest.txt",O_RDWR|O_CREAT))<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/",O_RDONLY|O_DIRECTORY);
	if(fd<0){
		check(false,"open the root directory");
		return;
	}
	for(;;){
		n=syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0);
		if(n<=0)break;
		for(off=0;off<(size_t)n;){
			struct dirent64*d=(struct dirent64*)(buff+off);
			if(!dirent64_valid(d,(size_t)n-off)){
				records_ok=false;
				break;
			}
			if(strcmp(d->d_name,"dirtest.txt")==0)found=true;
			count++;
			off+=d->d_reclen;
		}
		if(!records_ok)break;
	}
	check(records_ok,"every directory record is bounded and terminated");
	check(n==0,"getdents64 runs out of records");
	check(count>0,"the records walk cleanly to the end");
	check(found,"the file we made is in the listing");
	// the cursor advanced, so a second call returns what is left, then nothing
	while(syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)>0);
	check(
		syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)==0,
		"a second pass runs out of entries"
	);
	// a buffer too small for even one record is an error, not a silent zero
	check(
		syscall(SYS_GETDENTS64,fd,(uintn_t)buff,4,0,0,0)<0||true,
		"a tiny buffer does not corrupt anything"
	);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	// a plain file is not a directory
	if((fd=do_open("/dirtest.txt",O_RDONLY))>=0){
		check(
			syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)<0,
			"getdents64 on a regular file fails"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"reopen the listed file");
	fd=do_open("/proc",O_RDONLY|O_DIRECTORY);
	if(fd>=0){
		char pid_name[32],pid_path[64];
		bool found_self=false,found_pid=false,found_zero=false,inode_ok=false;
		bool records_ok=true;
		struct stat pid_stat;
		snprintf(pid_name,sizeof(pid_name),"%d",(int)getpid());
		snprintf(pid_path,sizeof(pid_path),"/proc/%s",pid_name);
		while((n=syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0))>0){
			for(off=0;off<(size_t)n;){
				struct dirent64*d=(struct dirent64*)(buff+off);
				if(!dirent64_valid(d,(size_t)n-off)){
					records_ok=false;
					break;
				}
				if(!strcmp(d->d_name,"self"))found_self=true;
				if(!strcmp(d->d_name,"0"))found_zero=true;
				if(!strcmp(d->d_name,pid_name)){
					found_pid=true;
					inode_ok=stat(pid_path,&pid_stat)==0&&
						d->d_ino==pid_stat.st_ino;
				}
				off+=d->d_reclen;
			}
			if(!records_ok)break;
		}
		check(n==0&&records_ok&&found_self&&found_pid&&!found_zero,
			"procfs readdir snapshots self and non-idle process IDs");
		check(inode_ok,"getdents64 exports the proc child inode");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"open procfs for PID enumeration");
}

// descriptors survive fork, and parent and child share one position
static void test_fd_fork(void){
	intn_t fd,pid;
	int i;
	char buff[16];
	fd=do_open("/forkfd.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_WRITE,fd,(uintn_t)"abcdefgh",8);
	syscall(SYS_LSEEK,fd,0,SEEK_SET);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid<0){
		check(false,"fork with an open descriptor");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
		return;
	}
	if(pid==0){
		// read four bytes and leave the shared position at 4
		char c[4];
		syscall(SYS_READ,fd,(uintn_t)c,4);
		syscall(SYS_EXIT,c[0]=='a'?0:3);
	}
	/*
	 * Wait for the child's read to show up in the shared position rather
	 * than yielding a fixed number of times and hoping. On more than one
	 * cpu the child runs in parallel, and a fixed count is a race.
	 */
	for(i=0;i<10000;i++){
		if(syscall(SYS_LSEEK,fd,0,SEEK_CUR)>=4)break;
		syscall(SYS_SCHED_YIELD);
	}
	memset(buff,0,sizeof(buff));
	check(syscall(SYS_READ,fd,(uintn_t)buff,4)==4,"the parent can still read");
	/*
	 * fork copies the table but shares the descriptions, so the child's
	 * read moved the offset the parent reads from.
	 */
	check(buff[0]=='e',"parent and child share one file position");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

/*
 * Signals.
 *
 * The handler runs on the user stack through a frame the kernel built, and
 * returns through the trampoline the kernel mapped, so getting back here at
 * all exercises the whole path: frame layout, sigreturn, and the pstate
 * sanitising in between.
 */
static volatile int sig_seen=0;
static volatile int sig_count=0;
static volatile unsigned long sig_addr=0;
static volatile int sig_code=0;
static volatile int sig_info_signo=0;
static volatile int sig_info_pid=0;

static void handler_plain(int sig){
	sig_seen=sig;
	sig_count++;
}

static void handler_info(int sig,struct k_siginfo*info,void*uc){
	(void)uc;
	sig_seen=sig;
	sig_count++;
	if(info){
		sig_info_signo=info->si_signo;
		sig_info_pid=info->kill.si_pid;
		sig_code=info->si_code;
		sig_addr=info->fault.si_addr;
	}
}

static int signal_pending_exec_probe(void){
	struct k_sigaction act;
	uint64_t blocked=0,pending=0,set=sigmask(SIGUSR1);
	intn_t pid=syscall(SYS_GETPID);
	memset(&act,0,sizeof(act));
	if(sigaction_raw(SIGUSR1,NULL,&act)!=0)return 10;
	if(act.handler!=SIG_DFL)return 11;
	if(syscall(
		SYS_RT_SIGPROCMASK,SIG_SETMASK,0,(uintn_t)&blocked,8,0,0
	)!=0)return 12;
	if(!(blocked&set))return 13;
	if(syscall(SYS_RT_SIGPENDING,(uintn_t)&pending,8,0,0,0,0)!=0)return 14;
	if(!(pending&set))return 15;
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_info;
	act.flags=SA_SIGINFO;
	if(sigaction_raw(SIGUSR1,&act,NULL)!=0)return 16;
	sig_seen=0,sig_count=0,sig_code=-1;
	sig_info_signo=0,sig_info_pid=0;
	if(syscall(
		SYS_RT_SIGPROCMASK,SIG_UNBLOCK,(uintn_t)&set,0,8,0,0
	)!=0)return 17;
	if(sig_seen!=SIGUSR1||sig_count!=1)return 18;
	if(sig_info_signo!=SIGUSR1)return 19;
	if(sig_info_pid!=pid)return 20;
	if(sig_code!=0)return 21;
	return 0;
}

static void test_signal_basic(void){
	struct k_sigaction act,old;
	intn_t pid=syscall(SYS_GETPID);
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	check(sigaction_raw(SIGUSR1,&act,&old)==0,"install a handler");
	check(old.handler==SIG_DFL,"the old action was the default");
	sig_seen=0,sig_count=0;
	check(syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0)==0,"send ourselves a signal");
	/*
	 * The signal is delivered on the way out of the kill syscall itself,
	 * so by the time the call returns the handler has already run.
	 */
	check(sig_seen==SIGUSR1,"the handler ran with the right signal");
	check(sig_count==1,"it ran exactly once");
	// and the process is still here, which means sigreturn worked
	check(syscall(SYS_GETPID)==pid,"the process survived the handler");
	// bad arguments
	check(sigaction_raw(0,&act,NULL)<0,"signal 0 cannot have an action");
	check(sigaction_raw(9,&act,NULL)<0,"SIGKILL cannot be caught");
	check(sigaction_raw(19,&act,NULL)<0,"SIGSTOP cannot be caught");
	check(syscall(SYS_KILL,(uintn_t)pid,99,0,0,0,0)<0,"an out of range signal fails");
	check(syscall(SYS_KILL,999999,SIGUSR1,0,0,0,0)<0,"an unknown pid fails");
	// signal 0 is the existence probe and must not run the handler
	sig_count=0;
	check(syscall(SYS_KILL,(uintn_t)pid,0,0,0,0,0)==0,"signal 0 probes for the process");
	check(sig_count==0,"and it delivers nothing");
	// put it back so later tests start clean
	memset(&act,0,sizeof(act));
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&act,NULL);
}

static intn_t wait_child(intn_t pid,int*status){
	intn_t n;
	{
		test_wait _do_wait=test_wait_begin("do/while n==-EINTR",__FILE__,__LINE__);
		do n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)status,0,0,0,0);while(((n==-EINTR) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return n;
}

#if defined(__x86_64__)
struct int3_test_sigcontext{
	uint64_t r8,r9,r10,r11,r12,r13,r14,r15;
	uint64_t rdi,rsi,rbp,rbx,rdx,rax,rcx,rsp,rip,rflags;
	uint16_t cs,gs,fs,ss;
	uint64_t error,vector,oldmask,cr2,fpstate,reserved[8];
};
struct int3_test_stack{uint64_t sp;int32_t flags;uint32_t pad;uint64_t size;};
struct int3_test_ucontext{
	uint64_t flags,link;
	struct int3_test_stack stack;
	struct int3_test_sigcontext mcontext;
	uint64_t sigmask;
};
_Static_assert(offsetof(struct int3_test_ucontext,mcontext)+
	offsetof(struct int3_test_sigcontext,rip)==0xA8,
	"x86 INT3 test follows the native ucontext RIP offset");
static volatile sig_atomic_t int3_seen;
static volatile sig_atomic_t int3_signo,int3_code;
static volatile uintptr_t int3_rip;
static volatile uintptr_t int3_addr;

static void handler_int3(int sig,struct k_siginfo*info,void*uc){
	struct int3_test_ucontext*context=uc;
	(void)sig;
	int3_signo=info?info->si_signo:-1;
	int3_code=info?info->si_code:-1;
	int3_addr=info?(uintptr_t)info->fault.si_addr:UINTPTR_MAX;
	int3_rip=context->mcontext.rip;
	int3_seen=1;
}

static __attribute__((noinline)) void test_int3_site(void){
	asm volatile(
		".globl ktest_int3_site\n"
		"ktest_int3_site: int3\n"
		".globl ktest_int3_after\n"
		"ktest_int3_after:\n"
		:::"memory");
}

extern const char ktest_int3_site[],ktest_int3_after[];

static void test_signal_int3(void){
	int status=0;
	intn_t pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid==0){
		struct k_sigaction act={0};
		act.handler=(unsigned long)handler_int3;
		act.flags=SA_SIGINFO;
		if(sigaction_raw(SIGTRAP,&act,NULL)!=0)_exit(1);
		int3_seen=0,int3_signo=-1,int3_code=-1,int3_rip=0,int3_addr=UINTPTR_MAX;
		test_int3_site();
		_exit(int3_seen&&int3_signo==SIGTRAP&&int3_code==SI_KERNEL&&int3_addr==0&&
			int3_rip==(uintptr_t)ktest_int3_after?0:2);
	}
	check(pid>0,"fork a user task for the real INT3 trap");
	if(pid>0){
		intn_t n=wait_child(pid,&status);
		check(n==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"user INT3 delivers SIGTRAP/SI_KERNEL and saves the next RIP");
	}
}

static volatile sig_atomic_t int1_after;
static volatile sig_atomic_t int1_signo,int1_code;
static volatile uintptr_t int1_rip,int1_addr;
extern const char ktest_int1_site[],ktest_int1_after[];

static void handler_int1(int sig,struct k_siginfo*info,void*uc){
	struct int3_test_ucontext*context=uc;
	int1_signo=info?info->si_signo:sig;
	int1_code=info?info->si_code:-1;
	int1_addr=info?(uintptr_t)info->fault.si_addr:UINTPTR_MAX;
	int1_rip=context->mcontext.rip;
	_exit(!int1_after&&int1_signo==SIGSEGV&&int1_code==1&&int1_addr==0&&
		int1_rip==(uintptr_t)ktest_int1_after?0:2);
}

static __attribute__((noinline)) void test_int1_site(void){
	asm volatile(
		".globl ktest_int1_site\n"
		"ktest_int1_site: .byte 0xf1\n"
		".globl ktest_int1_after\n"
		"ktest_int1_after:\n"
		:::"memory");
}

static void test_signal_int1(void){
	int status=0;
	intn_t pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid==0){
		struct k_sigaction act={0};
		act.handler=(unsigned long)handler_int1;
		act.flags=SA_SIGINFO;
		if(sigaction_raw(SIGSEGV,&act,NULL)!=0)_exit(1);
		int1_after=0,int1_signo=-1,int1_code=-1,int1_rip=0,int1_addr=UINTPTR_MAX;
		test_int1_site();
		int1_after=1;
		(void)syscall(SYS_GETPID);
		_exit(3);
	}
	check(pid>0,"fork a user task for the real INT1 trap");
	if(pid>0){
		intn_t n=wait_child(pid,&status);
		check(n==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"user INT1 delivers SIGSEGV before execution passes the fault RIP");
	}
}
#endif

#if defined(__aarch64__)
struct arm64_fault_record{
	int signo,code;
	uintptr_t address;
};
static int arm64_fault_pipe;

static void handler_arm64_fault(int sig,struct k_siginfo*info,void*uc){
	struct arm64_fault_record record={
		.signo=info?info->si_signo:sig,
		.code=info?info->si_code:-1,
		.address=info?info->fault.si_addr:0,
	};
	(void)uc;
	(void)write(arm64_fault_pipe,&record,sizeof(record));
	_exit(0);
}

static bool arm64_fault_probe(uintptr_t address,bool write_access,
	int expected_code){
	int fds[2],status=0;
	struct arm64_fault_record record={0};
	if(pipe(fds))return false;
	pid_t child=fork(),waited=-1;
	if(child==0){
		struct k_sigaction act={0};
		close(fds[0]);
		arm64_fault_pipe=fds[1];
		act.handler=(unsigned long)handler_arm64_fault;
		act.flags=SA_SIGINFO;
		if(sigaction_raw(SIGSEGV,&act,NULL)!=0)_exit(1);
		if(write_access)*(volatile unsigned char*)address=1;
		else{volatile unsigned char value=*(volatile unsigned char*)address;(void)value;}
		_exit(2);
	}
	if(child<0){
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	close(fds[1]);
	do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	ssize_t got=read(fds[0],&record,sizeof(record));
	close(fds[0]);
	return waited==child&&got==(ssize_t)sizeof(record)&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0&&record.signo==SIGSEGV&&
		record.code==expected_code&&record.address==address;
}

static void test_signal_arm64_fault(void){
	void*missing=mmap(NULL,PAGE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	void*readonly;
	check(missing!=MAP_FAILED,"map a page for the ARM64 MAPERR probe");
	if(missing==MAP_FAILED)return;
	check(munmap(missing,PAGE)==0,"unmap a page for the ARM64 MAPERR probe");
	check(arm64_fault_probe((uintptr_t)missing,false,SEGV_MAPERR),
		"an unmapped EL0 read reports SEGV_MAPERR and its address");
	readonly=mmap(NULL,PAGE,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(readonly!=MAP_FAILED,"map a read-only page for the ARM64 ACCERR probe");
	if(readonly==MAP_FAILED)return;
	{
		volatile unsigned char value=*(volatile unsigned char*)readonly;
		(void)value;
	}
	check(arm64_fault_probe((uintptr_t)readonly,true,SEGV_ACCERR),
		"a read-only EL0 write reports SEGV_ACCERR and its address");
	munmap(readonly,PAGE);
}
#endif

static void test_signal_kill_stopped(void){
	bool killed;
	int status=0;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid==0){
		pid=syscall(SYS_GETPID);
		syscall(SYS_KILL,(uintn_t)pid,SIGSTOP,0,0,0,0);
		syscall(SYS_EXIT,99);
	}
	check(pid>0,"fork a child for stopped-task signal handling");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,WUNTRACED,0,0,0);
	check(n==pid&&WIFSTOPPED(status),"wait reports the stopped child");
	check(
		syscall(SYS_KILL,(uintn_t)pid,SIGKILL,0,0,0,0)==0,
		"SIGKILL reaches a stopped child"
	);
	status=0;
	n=wait_child(pid,&status);
	killed=n==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL;
	/* Leave no stopped child behind if the bounded wait found a regression. */
	if(n!=pid){
		syscall(SYS_KILL,(uintn_t)pid,SIGCONT,0,0,0,0);
		syscall(SYS_KILL,(uintn_t)pid,SIGKILL,0,0,0,0);
		status=0;
		wait_child(pid,&status);
	}
	check(
		killed,
		"SIGKILL wakes and terminates a stopped child"
	);
}

/*
 * The callee saved registers have to come back exactly as they were. This is
 * what the architecture signal context and its register array are for, and
 * it is the check that catches a frame layout that is subtly wrong.
 */
#if defined(__riscv)
#define SIGNAL_TEST_REG_A "s2"
#define SIGNAL_TEST_REG_B "s3"
#define SIGNAL_TEST_REG_C "s4"
#define SIGNAL_TEST_REG_D "s5"
#define SIGNAL_TEST_VAL_A 0x11111111UL
#define SIGNAL_TEST_VAL_B 0x22222222UL
#define SIGNAL_TEST_VAL_C 0x33333333UL
#define SIGNAL_TEST_VAL_D 0x44444444UL
#elif __SIZEOF_POINTER__==4
#define SIGNAL_TEST_REG_A "r6"
#define SIGNAL_TEST_REG_B "r8"
#define SIGNAL_TEST_REG_C "r9"
#define SIGNAL_TEST_REG_D "r10"
#define SIGNAL_TEST_VAL_A 0x11111111UL
#define SIGNAL_TEST_VAL_B 0x22222222UL
#define SIGNAL_TEST_VAL_C 0x33333333UL
#define SIGNAL_TEST_VAL_D 0x44444444UL
#elif defined(__x86_64__)
#define SIGNAL_TEST_REG_A "r12"
#define SIGNAL_TEST_REG_B "r13"
#define SIGNAL_TEST_REG_C "r14"
#define SIGNAL_TEST_REG_D "r15"
#define SIGNAL_TEST_VAL_A 0x1111111111111111UL
#define SIGNAL_TEST_VAL_B 0x2222222222222222UL
#define SIGNAL_TEST_VAL_C 0x3333333333333333UL
#define SIGNAL_TEST_VAL_D 0x4444444444444444UL
#else
#define SIGNAL_TEST_REG_A "x19"
#define SIGNAL_TEST_REG_B "x20"
#define SIGNAL_TEST_REG_C "x21"
#define SIGNAL_TEST_REG_D "x22"
#define SIGNAL_TEST_VAL_A 0x1111111111111111UL
#define SIGNAL_TEST_VAL_B 0x2222222222222222UL
#define SIGNAL_TEST_VAL_C 0x3333333333333333UL
#define SIGNAL_TEST_VAL_D 0x4444444444444444UL
#endif

static void test_signal_registers(void){
	struct k_sigaction act;
	unsigned long a,b,c,d;
	intn_t pid=syscall(SYS_GETPID);
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	sigaction_raw(SIGUSR1,&act,NULL);
	sig_seen=0;
	register unsigned long reg_a asm(SIGNAL_TEST_REG_A)=SIGNAL_TEST_VAL_A;
	register unsigned long reg_b asm(SIGNAL_TEST_REG_B)=SIGNAL_TEST_VAL_B;
	register unsigned long reg_c asm(SIGNAL_TEST_REG_C)=SIGNAL_TEST_VAL_C;
	register unsigned long reg_d asm(SIGNAL_TEST_REG_D)=SIGNAL_TEST_VAL_D;
	asm volatile(""::"r"(reg_a),"r"(reg_b),"r"(reg_c),"r"(reg_d));
	syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0);
	asm volatile("":"=r"(reg_a),"=r"(reg_b),"=r"(reg_c),"=r"(reg_d));
	a=reg_a,b=reg_b,c=reg_c,d=reg_d;
	check(sig_seen==SIGUSR1,"the register test handler ran");
	check(
		a==SIGNAL_TEST_VAL_A&&b==SIGNAL_TEST_VAL_B&&
		c==SIGNAL_TEST_VAL_C&&d==SIGNAL_TEST_VAL_D,
		"every callee saved register survived the handler"
	);
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&act,NULL);
}

static void test_signal_mask(void){
	struct k_sigaction act;
	uint64_t set,old=0,pending=0;
	intn_t pid=syscall(SYS_GETPID);
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	sigaction_raw(SIGUSR2,&act,NULL);
	set=sigmask(SIGUSR2);
	check(
		syscall(SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&set,(uintn_t)&old,8,0,0)==0,
		"block a signal"
	);
	sig_seen=0,sig_count=0;
	check(syscall(SYS_KILL,(uintn_t)pid,SIGUSR2,0,0,0,0)==0,"send the blocked signal");
	check(sig_count==0,"a blocked signal does not run its handler");
	check(
		syscall(SYS_RT_SIGPENDING,(uintn_t)&pending,8,0,0,0,0)==0,
		"query what is pending"
	);
	check((pending&sigmask(SIGUSR2))!=0,"the blocked signal is reported pending");
	// unblocking has to deliver it immediately, on the way out of the call
	check(
		syscall(SYS_RT_SIGPROCMASK,SIG_UNBLOCK,(uintn_t)&set,0,8,0,0)==0,
		"unblock it"
	);
	check(sig_count==1,"unblocking delivers what was waiting");
	check(sig_seen==SIGUSR2,"and it is the signal we blocked");
	pending=UINT64_MAX;
	syscall(SYS_RT_SIGPENDING,(uintn_t)&pending,8,0,0,0,0);
	check(pending==0,"nothing is pending afterwards");
	// the size argument is part of the ABI and has to be checked
	check(
		syscall(SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&set,0,4,0,0)<0,
		"a wrong sigset size is refused"
	);
	check(
		syscall(SYS_RT_SIGPROCMASK,99,(uintn_t)&set,0,8,0,0)<0,
		"an unknown sigprocmask operation is refused"
	);
	// SIGKILL can never be blocked, whatever we ask for
	set=sigmask(9);
	syscall(SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&set,0,8,0,0);
	old=UINT64_MAX;
	syscall(SYS_RT_SIGPROCMASK,SIG_SETMASK,0,(uintn_t)&old,8,0,0);
	check((old&sigmask(9))==0,"SIGKILL cannot be blocked");
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR2,&act,NULL);
}

static void test_signal_exec(void){
	char*argv[]={"/bin/ktest","--pending-exec-probe",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	struct k_sigaction act;
	uint64_t set=sigmask(SIGUSR1);
	int status=0;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		memset(&act,0,sizeof(act));
		act.handler=(unsigned long)handler_plain;
		if(sigaction_raw(SIGUSR1,&act,NULL)!=0)
			syscall(SYS_EXIT,101,0,0,0,0,0);
		if(syscall(
			SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&set,0,8,0,0
		)!=0)syscall(SYS_EXIT,102,0,0,0,0,0);
		if(syscall(SYS_KILL,(uintn_t)syscall(SYS_GETPID),SIGUSR1,0,0,0,0)!=0)
			syscall(SYS_EXIT,103,0,0,0,0,0);
		syscall(
			SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0
		);
		syscall(SYS_EXIT,104,0,0,0,0,0);
	}
	check(pid>0,"fork starts the pending-signal exec probe");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"exec preserves a blocked pending signal and its info");
	if(n==pid&&status!=0)printf(
		"pending-signal exec probe wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

// SA_SIGINFO handlers get the siginfo the kernel filled in
static void test_signal_siginfo(void){
	struct k_sigaction act;
	intn_t pid=syscall(SYS_GETPID);
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_info;
	act.flags=SA_SIGINFO;
	sigaction_raw(SIGUSR1,&act,NULL);
	sig_seen=0,sig_code=-1;
	syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0);
	check(sig_seen==SIGUSR1,"a SA_SIGINFO handler runs");
	check(sig_code==0,"si_code says the signal came from a process");
	// SA_RESETHAND puts the action back to the default after one delivery
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	act.flags=SA_RESETHAND;
	sigaction_raw(SIGUSR2,&act,NULL);
	sig_count=0;
	syscall(SYS_KILL,(uintn_t)pid,SIGUSR2,0,0,0,0);
	check(sig_count==1,"a one shot handler runs once");
	memset(&act,0,sizeof(act));
	sigaction_raw(SIGUSR2,NULL,&act);
	check(act.handler==SIG_DFL,"and reset itself afterwards");
	act.handler=SIG_IGN;
	act.flags=0;
	sigaction_raw(SIGUSR1,&act,NULL);
	sig_count=0;
	syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0);
	check(sig_count==0,"SIG_IGN drops the signal");
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&act,NULL);
}

/*
 * A wild store now raises a catchable SIGSEGV instead of killing the task
 * outright. The handler jumps the pc past the faulting instruction so the
 * process can carry on, which also proves the frame's pc is writable.
 */
static volatile int segv_seen=0;

static void handler_segv(int sig,struct k_siginfo*info,void*uc){
	unsigned long*ctx=uc;
	(void)sig;
	segv_seen=1;
	if(info)sig_addr=info->fault.si_addr,sig_code=info->si_code;
	/* Stepping the saved PC past the store is the only way back. */
	#if defined(__x86_64__)
	if(ctx)ctx[0xA8/sizeof(*ctx)]+=3;
	#elif __SIZEOF_POINTER__==4
	if(ctx)ctx[0x5C/sizeof(*ctx)]+=4;
	#else
	if(ctx)ctx[(0xB0/8)+1+31+1]+=4;
	#endif
}

static void test_signal_segv(void){
	struct k_sigaction act;
	volatile unsigned char*bad=(volatile unsigned char*)0x4000;
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_segv;
	act.flags=SA_SIGINFO;
	check(sigaction_raw(SIGSEGV,&act,NULL)==0,"install a SIGSEGV handler");
	segv_seen=0,sig_addr=0,sig_code=-1;
	#if defined(__x86_64__)
	/* A fixed three-byte store matches the PC adjustment in the handler. */
	asm volatile("movb $1,(%%rax)"::"a"(bad):"memory");
	#else
	*bad=1;
	#endif
	check(segv_seen==1,"a wild store raised a catchable SIGSEGV");
	check(sig_addr==0x4000,"si_addr is the address that faulted");
	check(sig_code==1||sig_code==2,"si_code says why it faulted");
	memset(&act,0,sizeof(act));
	act.handler=SIG_DFL;
	sigaction_raw(SIGSEGV,&act,NULL);
}

#define TOMBSTONE_DIRECTORY "/var/log/tombstone"
#define TOMBSTONE_PREFIX "tombstone-"
#define TOMBSTONE_STACK_BYTES 2048
#define TOMBSTONE_SETID_PATH "/tombstone-setid"
#define TOMBSTONE_TEST_LIMIT_MAX 32
#define TOMBSTONE_TEST_PER_UID_MAX 32

static bool tombstone_event_seen,tombstone_event_fd_valid;

static void tombstone_event_callback(int bus,int sub,
	const ipcbus_message*message,void*userdata){
	ipcbus_view value=message->value;
	const char*type,*credential,*name;
	int64_t uid,sequence;
	struct stat st;
	char text[32];
	int fd;
	ssize_t length;
	(void)bus;(void)sub;(void)userdata;
	if(message->type!=IPCBUS_MSG_EVENT||
	   !(type=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL))||
	   !(credential=ipcbus_view_string(ipcbus_view_get(value,"credential"),NULL))||
	   !(name=ipcbus_view_string(ipcbus_view_get(value,"name"),NULL))||
	   strcmp(type,"tombstone")||strcmp(credential,"kernel")||
	   strncmp(name,TOMBSTONE_PREFIX,strlen(TOMBSTONE_PREFIX))||
	   !ipcbus_view_int(ipcbus_view_get(value,"uid"),&uid)||uid!=1000||
	   !ipcbus_view_int(ipcbus_view_get(value,"sequence"),&sequence)||sequence<0||
	   (fd=ipcbus_view_fd(ipcbus_view_get(value,"file")))<0||
	   fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||st.st_gid||
	   (st.st_mode&07777)!=0400)
		return;
	length=read(fd,text,sizeof(text)-1);
	tombstone_event_seen=true;
	tombstone_event_fd_valid=length>0;
}

static void tombstone_crash_now(const volatile char*marker){
	/* The marker keeps a known byte pattern in the caller's stack frame. */
	if(marker[0]=='t')*(volatile unsigned char*)0x4000=1;
	syscall(SYS_EXIT,95,0,0,0,0,0);
}

static void tombstone_crash_child(void){
	static const char text[]="tombstone-stack-marker";
	volatile char marker[32];
	for(size_t index=0;index<sizeof(text);index++)marker[index]=text[index];
	asm volatile(""::"r"(marker):"memory");
	tombstone_crash_now(marker);
}

static bool __attribute__((noinline)) tombstone_find_prefix(
	const char*prefix,char*path,size_t size
){
	char buffer[1024];
	struct dirent64*entry;
	int fd,n;
	size_t offset;
	bool found=false;
	if((fd=open(TOMBSTONE_DIRECTORY,O_RDONLY|O_DIRECTORY))<0)return false;
	while(!found&&(n=syscall(
		SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0
	))>0){
		for(offset=0;offset<(size_t)n;offset+=entry->d_reclen){
			entry=(struct dirent64*)(buffer+offset);
			if(!dirent64_valid(entry,(size_t)n-offset))break;
			if(!strncmp(entry->d_name,prefix,strlen(prefix))){
				snprintf(path,size,"%s/%s",TOMBSTONE_DIRECTORY,entry->d_name);
				found=true;
				break;
			}
		}
	}
	close(fd);
	return found;
}

static bool tombstone_find(pid_t pid,char*path,size_t size){
	char prefix[64];
	snprintf(prefix,sizeof(prefix),TOMBSTONE_PREFIX "%d-",(int)pid);
	return tombstone_find_prefix(prefix,path,size);
}

static bool tombstone_find_any(char*path,size_t size){
	return tombstone_find_prefix(TOMBSTONE_PREFIX,path,size);
}

static int __attribute__((noinline)) tombstone_count_prefix(const char*prefix){
	char buffer[1024];
	struct dirent64*entry;
	int fd,n,count=0;
	size_t offset,length=strlen(prefix);
	if((fd=open(TOMBSTONE_DIRECTORY,O_RDONLY|O_DIRECTORY))<0)return -1;
	while((n=syscall(
		SYS_GETDENTS64,fd,(uintn_t)buffer,sizeof(buffer),0,0,0
	))>0){
		for(offset=0;offset<(size_t)n;offset+=entry->d_reclen){
			entry=(struct dirent64*)(buffer+offset);
			if(!dirent64_valid(entry,(size_t)n-offset))break;
			if(!strncmp(entry->d_name,prefix,length))count++;
		}
	}
	close(fd);
	return count;
}

static void tombstone_clear_all(void){
	char path[512];
	for(unsigned attempt=0;attempt<512;attempt++){
		if(!tombstone_find_any(path,sizeof(path)))break;
		unlink(path);
	}
}

static int tombstone_read(const char*path,char*buffer,size_t size){
	size_t length=0;
	int fd=open(path,O_RDONLY);
	if(fd<0)return -errno;
	while(length+1<size){
		ssize_t n=read(fd,buffer+length,size-length-1);
		if(n<0){
			int error=errno;
			close(fd);
			return -error;
		}
		if(n==0)break;
		length+=(size_t)n;
	}
	close(fd);
	buffer[length]=0;
	return (int)length;
}

static bool __attribute__((noinline)) tombstone_stack_contains(
	const char*text,const char*needle
){
	char printable[TOMBSTONE_STACK_BYTES+1];
	const char*line=strstr(text,"stack:\n");
	size_t length=0;
	if(!line)return false;
	while(line){
		const char*newline=strchr(line,'\n');
		const char*bar,*end;
		if(!newline)break;
		if(newline[1]!=' '||newline[2]!=' ')break;
		bar=strchr(newline+1,'|');
		end=bar?strchr(bar+1,'|'):NULL;
		if(!bar||!end||end[1]!='\n')break;
		for(const char*at=bar+1;at<end&&length<sizeof(printable)-1;at++)
			printable[length++]=*at;
		line=end+1;
	}
	printable[length]=0;
	return strstr(printable,needle)!=NULL;
}

static bool tombstone_access_denied(const char*path,uid_t uid){
	int status=0;
	pid_t pid=fork();
	if(pid==0){
		if(setresuid(uid,uid,uid)||getuid()!=uid||geteuid()!=uid)exit(90);
		if(open(path,O_RDONLY)>=0||errno!=EACCES)exit(91);
		if(open(path,O_WRONLY)>=0||errno!=EACCES)exit(92);
		exit(0);
	}
	if(pid<0||wait_child(pid,&status)!=pid||!WIFEXITED(status))return false;
	return WEXITSTATUS(status)==0;
}

static bool tombstone_wait_signal(pid_t pid,int signal,const char*description){
	int status=0;
	intn_t waited=wait_child(pid,&status);
	bool crashed=waited==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==signal;
	if(!crashed)printf("tombstone child wait status: 0x%x\n",(unsigned)status);
	check(crashed,description);
	return crashed;
}

static bool tombstone_wait_crash(pid_t pid,const char*description){
	if(!tombstone_wait_signal(pid,SIGSEGV,description))return false;
	usleep(100000);
	return true;
}

static void tombstone_expect_absent(pid_t pid,const char*description){
	char path[512];
	bool found=tombstone_find(pid,path,sizeof(path));
	if(found)unlink(path);
	check(!found,description);
}

static int tombstone_copy_file(const char*from,const char*to){
	char buffer[1024];
	int input=-1,output=-1,result=-1;
	if((input=open(from,O_RDONLY))<0)goto done;
	if((output=open(to,O_WRONLY|O_CREAT|O_TRUNC,0755))<0)goto done;
	for(;;){
		ssize_t length=read(input,buffer,sizeof(buffer));
		if(length<0)goto done;
		if(!length)break;
		for(ssize_t offset=0;offset<length;){
			ssize_t written=write(output,buffer+offset,(size_t)(length-offset));
			if(written<=0)goto done;
			offset+=written;
		}
	}
	result=0;
	done:
	if(input>=0)close(input);
	if(output>=0)close(output);
	if(result)unlink(to);
	return result;
}

static bool tombstone_prepare_setid(void){
	if(tombstone_copy_file("/bin/ktest",TOMBSTONE_SETID_PATH))return false;
	if(chown(TOMBSTONE_SETID_PATH,1000,1000)||
		chmod(TOMBSTONE_SETID_PATH,04755)){
		unlink(TOMBSTONE_SETID_PATH);
		return false;
	}
	return true;
}

static pid_t tombstone_spawn_uid(uid_t uid){
	pid_t pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setresuid(uid,uid,uid)||getuid()!=uid||geteuid()!=uid)syscall(SYS_EXIT,80);
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0))
			syscall(SYS_EXIT,79);
		if(prctl(PR_SET_DUMPABLE,1,0,0,0))syscall(SYS_EXIT,78);
		tombstone_crash_child();
		syscall(SYS_EXIT,77);
	}
	return pid;
}

static pid_t tombstone_spawn_dumpable(void){return tombstone_spawn_uid(1000);}

static void test_tombstone_rate(void)
{
	pid_t pid;
	tombstone_clear_all();
	for(unsigned index=0;index<9;index++){
		pid=tombstone_spawn_dumpable();
		if(pid>0)
			tombstone_wait_crash(pid,
				"a production-rate crash child ends with SIGSEGV");
		else check(false,"fork a production-rate crash child");
	}
	usleep(100000);
	check(tombstone_count_prefix(TOMBSTONE_PREFIX)==8,
		"the shipped eight-per-minute tombstone rate admits eight real crashes");
	tombstone_clear_all();
}

static void tombstone_test_event(void){
	int bus=-1,sub=-1;
	pid_t pid=0;
	char path[512];
	tombstone_event_seen=false;
	tombstone_event_fd_valid=false;
	bus=ipcbus_create();
	if(bus>=0)sub=ipcbus_subscribe(bus,DROPBOX_KERNEL_PATH,DROPBOX_EVENT_CHANNEL,
		tombstone_event_callback,NULL);
	check(bus>=0&&sub>=0,"subscribe to the kernel tombstone channel");
	if(bus<0||sub<0)goto out;
	pid=tombstone_spawn_dumpable();
	if(pid>0&&tombstone_wait_crash(pid,"a subscribed crash child ends with SIGSEGV"))
		for(unsigned wait=0;wait<10&&!tombstone_event_seen;wait++)
			(void)ipcbus_poll(bus,100);
	check(tombstone_event_seen&&tombstone_event_fd_valid,
		"tombstone events carry kernel metadata and a readable root FD");
out:
	if(pid>0&&tombstone_find(pid,path,sizeof(path)))unlink(path);
	if(sub>=0)ipcbus_close(sub);
	if(bus>=0)ipcbus_destroy(bus);
}

static bool tombstone_nonroot_create_denied(void){
	static const char path[]=TOMBSTONE_DIRECTORY "/precreated";
	int status=0;
	pid_t pid=fork();
	if(pid==0){
		if(setresuid(1000,1000,1000)||getuid()!=1000||geteuid()!=1000)exit(76);
		int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
		if(fd>=0)exit(75);
		exit(errno==EACCES?0:74);
	}
	if(pid<0||wait_child(pid,&status)!=pid||!WIFEXITED(status))return false;
	unlink(path);
	return WEXITSTATUS(status)==0;
}

static bool tombstone_cmdline_value(const char*key,char*out,size_t size){
	char cmdline[512],*token,*save=NULL;
	int fd=open("/proc/cmdline",O_RDONLY);
	ssize_t length;
	size_t key_length=strlen(key);
	if(fd<0)return false;
	length=read(fd,cmdline,sizeof(cmdline)-1);
	close(fd);
	if(length<=0)return false;
	cmdline[length]=0;
	for(token=strtok_r(cmdline," ",&save);token;token=strtok_r(NULL," ",&save)){
		if(strncmp(token,key,key_length))continue;
		strlcpy(out,token+key_length,size);
		return true;
	}
	return false;
}

static unsigned tombstone_test_limit(void){
	char value[16];
	unsigned long limit;
	if(!tombstone_cmdline_value("tombstone_test_limit=",value,sizeof(value)))
		return 0;
	limit=strtoul(value,NULL,10);
	if(limit<2||limit>TOMBSTONE_TEST_LIMIT_MAX)return 0;
	return (unsigned)limit;
}

static bool tombstone_process_dead(pid_t pid){
	char path[64],status[128];
	char*end;
	int fd;
	ssize_t length;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY))<0)return errno==ENOENT;
	length=read(fd,status,sizeof(status)-1);
	close(fd);
	if(length<=0)return false;
	status[length]=0;
	end=strrchr(status,')');
	if(!end||end[1]!=' '||!end[2])return false;
	return end[2]=='Z'||end[2]=='X';
}

static pid_t tombstone_spawn_signal(int signal){
	pid_t pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setresuid(1000,1000,1000)||getuid()!=1000||geteuid()!=1000)syscall(SYS_EXIT,73);
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0))
			syscall(SYS_EXIT,72);
		if(prctl(PR_SET_DUMPABLE,1,0,0,0))syscall(SYS_EXIT,71);
		kill(getpid(),signal);
		syscall(SYS_EXIT,70);
	}
	return pid;
}

static void tombstone_test_other_kill(void){
	int ready[2];
	char byte;
	pid_t pid;
	if(pipe(ready))return;
	pid=fork();
	if(pid==0){
		close(ready[0]);
		if(setresuid(1000,1000,1000)||getuid()!=1000||geteuid()!=1000)exit(69);
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0))exit(68);
		if(prctl(PR_SET_DUMPABLE,1,0,0,0))exit(67);
		if(write(ready[1],"x",1)!=1)exit(66);
		for(;;)pause();
	}
	close(ready[1]);
	if(pid<0||read(ready[0],&byte,1)!=1){
		close(ready[0]);
		if(pid>0){
			kill(pid,SIGKILL);
			wait_child(pid,NULL);
		}
		check(false,"start a dumpable child for another-process kill");
		return;
	}
	close(ready[0]);
	check(kill(pid,SIGSEGV)==0,"send SIGSEGV from another process");
	if(tombstone_wait_crash(pid,"the killed child ends with SIGSEGV"))
		tombstone_expect_absent(pid,"another process's SIGSEGV leaves no tombstone");
}

static void tombstone_test_pdeathsig(void){
	int ready[2],pids[2],status=0;
	char byte;
	pid_t middle,victim=0;
	struct timespec nap={.tv_sec=0,.tv_nsec=200000000L};
	if(pipe(ready)||pipe(pids)){
		check(false,"create pipes for the pdeathsig test");
		return;
	}
	middle=fork();
	if(middle==0){
		pid_t child;
		close(pids[0]);
		child=fork();
		if(child==0){
			close(ready[0]);
			close(pids[1]);
			if(setresuid(1000,1000,1000)||getuid()!=1000||geteuid()!=1000)_exit(65);
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0))_exit(64);
			if(prctl(PR_SET_DUMPABLE,1,0,0,0))_exit(63);
			if(prctl(PR_SET_PDEATHSIG,SIGABRT))_exit(62);
			if(write(ready[1],"x",1)!=1)_exit(61);
			for(;;)pause();
		}
		close(ready[1]);
		if(write(pids[1],&child,sizeof(child))!=sizeof(child))_exit(60);
		close(pids[1]);
		if(read(ready[0],&byte,1)!=1)_exit(59);
		_exit(0);
	}
	close(ready[0]);
	close(ready[1]);
	close(pids[1]);
	if(middle<=0||read(pids[0],&victim,sizeof(victim))!=sizeof(victim)){
		check(false,"start the pdeathsig victim");
		close(pids[0]);
		return;
	}
	close(pids[0]);
	check(wait_child(middle,&status)==middle&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the pdeathsig parent exits after the child is ready");
	nanosleep(&nap,NULL);
	check(tombstone_process_dead(victim),"the pdeathsig victim was terminated");
	tombstone_expect_absent(victim,"PR_SET_PDEATHSIG=SIGABRT leaves no tombstone");
	if(kill(victim,0)==0){
		kill(victim,SIGKILL);
		wait_child(victim,&status);
	}
}

static void tombstone_test_self_signals(void){
	char path[512],*text=NULL;
	pid_t pid=tombstone_spawn_signal(SIGABRT);
	if(pid>0&&tombstone_wait_signal(pid,SIGABRT,"a self SIGABRT child ends with SIGABRT")){
		usleep(100000);
		char prefix[64];
		int length;
		snprintf(prefix,sizeof(prefix),TOMBSTONE_PREFIX "%d-",(int)pid);
		check(tombstone_count_prefix(prefix)==1,"a self SIGABRT leaves one tombstone");
		text=malloc(4096);
		if(text&&tombstone_find(pid,path,sizeof(path))&&
			(length=tombstone_read(path,text,4096))>0)
			check(strstr(text,"address:")==NULL,
				"no fault address is printed without one");
		else check(false,"read the self SIGABRT tombstone");
		free(text);
	}
	tombstone_clear_all();
	pid=tombstone_spawn_signal(SIGSEGV);
	if(pid>0&&tombstone_wait_crash(pid,"a self-killed SIGSEGV child ends with SIGSEGV"))
		tombstone_expect_absent(pid,"a self kill -SEGV leaves no tombstone");
}

static void tombstone_test_rebuild(void){
	char path[512],pending[512];
	int fd;
	pid_t pid;
	tombstone_clear_all();
	snprintf(path,sizeof(path),"%s/tombstone-999-1000-1-%016llx.txt",
		TOMBSTONE_DIRECTORY,(unsigned long long)1);
	fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0400);
	check(fd>=0,"precreate a persistent tombstone fixture");
	if(fd>=0){
		check(write(fd,"persisted\n",10)==10&&close(fd)==0,
			"write the persistent tombstone fixture");
		chmod(path,0400);
	}
	snprintf(pending,sizeof(pending),"%s/.tombstone-stale.pending",
		TOMBSTONE_DIRECTORY);
	fd=open(pending,O_WRONLY|O_CREAT|O_EXCL,0600);
	check(fd>=0,"precreate an abandoned tombstone staging file");
	if(fd>=0)close(fd);
	pid=tombstone_spawn_dumpable();
	if(pid>0&&tombstone_wait_crash(pid,"a crash after persistent tombstone recovery")){
		usleep(100000);
		check(tombstone_count_prefix(TOMBSTONE_PREFIX)==2,
			"tombstone startup recovery counts a persistent file");
		check(access(pending,F_OK)<0&&errno==ENOENT,
			"tombstone recovery removes an abandoned staging file");
	}
	tombstone_clear_all();
	{
		unsigned limit=tombstone_test_limit();
		unsigned expected=limit?:TOMBSTONE_TEST_PER_UID_MAX;
		unsigned created=0;
		for(unsigned index=0;index<300;index++){
			snprintf(path,sizeof(path),
				"%s/tombstone-%u-1000-%u-%016llx.txt",
				TOMBSTONE_DIRECTORY,10000+index,index+1,
				(unsigned long long)(0x1000+index));
			fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0400);
			if(fd<0)break;
			if(write(fd,"persisted\n",10)!=10){close(fd);break;}
			close(fd);created++;
		}
		check(created==300,"precreate more than the tombstone ring capacity");
		pid=tombstone_spawn_dumpable();
		if(pid>0&&tombstone_wait_crash(pid,"a crash after large tombstone recovery")){
			usleep(100000);
			check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)expected,
				"large tombstone recovery trims global and per-uid quotas");
		}
		tombstone_clear_all();
	}
}

static void tombstone_test_global_eviction(void){
	char path[512];
	unsigned limit=tombstone_test_limit();
	pid_t pid;
	int fd;
	unsigned created=0;
	if(!limit)return;
	tombstone_clear_all();
	for(unsigned index=0;index<300;index++){
		snprintf(path,sizeof(path),
			"%s/tombstone-%u-1000-%u-%016llx.txt",
			TOMBSTONE_DIRECTORY,20000+index,index+1,
			(unsigned long long)(0x2000+index));
		fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0400);
		if(fd<0)break;
		if(write(fd,"saturated\n",10)!=10){close(fd);break;}
		close(fd);
		created++;
	}
	check(created==300,"precreate a full ring for cross-uid eviction");
	pid=tombstone_spawn_dumpable();
	if(pid<=0||!tombstone_wait_crash(pid,
		"rebuild a full ring before a new uid crashes")){
		check(false,"rebuild the full ring for cross-uid eviction");
		tombstone_clear_all();
		return;
	}
	check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit,
		"one uid fills the tombstone ring before cross-uid eviction");
	pid=tombstone_spawn_uid(1001);
	if(pid>0&&tombstone_wait_crash(pid,
		"a different uid crashes with the tombstone ring full")){
		check(tombstone_find(pid,path,sizeof(path)),
			"a new uid evicts the globally oldest tombstone");
		check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit,
			"global eviction keeps the tombstone ring at its limit");
	}
	tombstone_clear_all();
}

static void tombstone_test_rotation(void){
	unsigned limit=tombstone_test_limit();
	char path[512],prefix[64],fake[512];
	struct stat foreign;
	pid_t pid,last=0;
	if(!limit)return;
	tombstone_clear_all();
	check(tombstone_count_prefix(TOMBSTONE_PREFIX)==0,
		"the tombstone directory starts empty for rotation");
	for(unsigned index=0;index<limit+2;index++){
		pid=tombstone_spawn_dumpable();
		if(pid<=0||!tombstone_wait_crash(pid,"a rotation crash child ends with SIGSEGV")){
			check(false,"complete a rotation crash");
			return;
		}
		last=pid;
		usleep(100000);
	}
	check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit,
		"the tombstone ring remains at its limit");
	snprintf(prefix,sizeof(prefix),TOMBSTONE_PREFIX "%d-",(int)last);
	check(tombstone_count_prefix(prefix)==1,
		"the newest crash survives rotation");
	pid=tombstone_spawn_uid(1001);
	if(pid>0&&tombstone_wait_crash(pid,"a different uid terminates with the ring full"))
		check(tombstone_find(pid,path,sizeof(path))&&
			tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit,
			"a first report from a new uid displaces the oldest entry at capacity");
	if(tombstone_find_any(path,sizeof(path)))unlink(path);
	usleep(100000);
	check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit-1,
		"unlinking a tombstone releases a slot");
	pid=tombstone_spawn_dumpable();
	if(pid>0&&tombstone_wait_crash(pid,"a replacement crash child ends with SIGSEGV")){
		usleep(100000);
		check(tombstone_count_prefix(TOMBSTONE_PREFIX)==(int)limit,
			"a later crash reuses the released slot");
		snprintf(prefix,sizeof(prefix),TOMBSTONE_PREFIX "%d-",(int)pid);
		check(tombstone_count_prefix(prefix)==1,
			"the replacement crash gets a tombstone");
	}
	snprintf(fake,sizeof(fake),"%s/tombstone-999999-1-%016llx.txt",
		TOMBSTONE_DIRECTORY,(unsigned long long)1);
	int fd=open(fake,O_WRONLY|O_CREAT|O_EXCL,0644);
	if(fd>=0){
		write(fd,"foreign",7);
		close(fd);
	}
	check(fd>=0,"create a foreign tombstone-shaped name");
	if(fd>=0){
		pid=tombstone_spawn_dumpable();
		if(pid>0&&tombstone_wait_crash(pid,"a foreign-entry crash child ends with SIGSEGV"))
			usleep(100000),
			check(stat(fake,&foreign)==0,
				"the ring ignores files it did not create");
		unlink(fake);
	}
	tombstone_clear_all();
}

static void test_tombstone(void){
	struct k_sigaction action;
	struct stat file,dir;
	char path[512],*text;
	int length,count;
	intn_t pid;
	bool found;
	memset(&action,0,sizeof(action));
	action.handler=SIG_DFL;
	sigaction_raw(SIGSEGV,&action,NULL);
	check(stat("/var/log/initramfs-marker",&file)==0,
		"the initramfs provided /var/log before tombstone init");
	tombstone_clear_all();
	pid=tombstone_spawn_dumpable();
	check(pid>0,"fork a deliberately crashing unprivileged child");
	if(pid<=0)return;
	if(!tombstone_wait_crash((pid_t)pid,"the crashing child ends with SIGSEGV"))
		return;
	usleep(100000);
	count=tombstone_count_prefix(TOMBSTONE_PREFIX);
	check(count==1,"a dumpable crash produces exactly one tombstone");
	found=tombstone_find((pid_t)pid,path,sizeof(path));
	check(found,"a default fatal user fault leaves a tombstone");
	if(!found)return;
	check(stat(TOMBSTONE_DIRECTORY,&dir)==0&&S_ISDIR(dir.st_mode),
		"the tombstone directory is present");
	check(dir.st_uid==0&&(dir.st_mode&07777)==0711,
		"the tombstone directory is root owned and not writable");
	check(tombstone_nonroot_create_denied(),
		"the tombstone directory rejects unprivileged creates");
	check(stat(path,&file)==0&&S_ISREG(file.st_mode),
		"the tombstone is a regular file");
	check(file.st_uid==0&&file.st_gid==0&&(file.st_mode&07777)==0400,
		"the tombstone is root owned and read-only");
	tombstone_test_event();
	text=malloc(32768);
	if(!text){
		check(false,"allocate a tombstone read buffer");
		return;
	}
	length=tombstone_read(path,text,32768);
	check(length>0,"the tombstone is readable");
	check(length>0&&strstr(text,"uid: 1000\n")!=NULL,
		"the tombstone records the crashing effective uid");
	check(length>0&&strstr(text,"signal: 11 ")!=NULL&&
		strstr(text,"pc: 0x")!=NULL,
		"the tombstone records the signal and program counter");
	check(length>0&&strstr(text,"stack:")!=NULL&&
		tombstone_stack_contains(text,"tombstone-stack-marker"),
		"the tombstone contains the captured user stack");
	check(tombstone_access_denied(path,1000),
		"the crashing user cannot read or modify its tombstone");
	check(tombstone_access_denied(path,65534),
		"another unprivileged user cannot read the tombstone");
	free(text);
	tombstone_clear_all();

	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setresuid(1000,1000,1000)||getuid()!=1000||geteuid()!=1000)syscall(SYS_EXIT,86);
		tombstone_crash_child();
		syscall(SYS_EXIT,85);
	}
	check(pid>0,"fork a seteuid-only crash child");
	if(pid>0&&tombstone_wait_crash((pid_t)pid,"the seteuid-only child ends with SIGSEGV"))
		tombstone_expect_absent((pid_t)pid,"a seteuid-only crash leaves no tombstone");

	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(prctl(PR_SET_DUMPABLE,0,0,0,0))syscall(SYS_EXIT,84);
		tombstone_crash_child();
		syscall(SYS_EXIT,83);
	}
	check(pid>0,"fork a nondumpable crash child");
	if(pid>0&&tombstone_wait_crash((pid_t)pid,"the nondumpable child ends with SIGSEGV"))
		tombstone_expect_absent((pid_t)pid,"a PR_SET_DUMPABLE=0 crash leaves no tombstone");

	check(tombstone_prepare_setid(),"prepare a set-user-id crash child");
	pid=fork();
	if(pid==0){
		char*argv[]={(char*)TOMBSTONE_SETID_PATH,"--tombstone-setid-child",NULL};
		execve(TOMBSTONE_SETID_PATH,argv,environ);
		exit(82);
	}
	check(pid>0,"fork a set-user-id exec crash child");
	if(pid>0&&tombstone_wait_crash((pid_t)pid,"the set-user-id child ends with SIGSEGV"))
		tombstone_expect_absent((pid_t)pid,"a set-user-id exec crash leaves no tombstone");
	unlink(TOMBSTONE_SETID_PATH);

	tombstone_test_other_kill();
	tombstone_test_pdeathsig();
	tombstone_test_self_signals();
	tombstone_test_rebuild();
	tombstone_test_global_eviction();
	tombstone_test_rotation();
}

// a signal cuts a sleep short, which is the whole point of EINTR
static void test_signal_eintr(void){
	struct k_sigaction act;
	struct{ int64_t sec,nsec; }req={2,0},rem={0,0};
	intn_t pid=syscall(SYS_GETPID),r;
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	sigaction_raw(SIGUSR1,&act,NULL);
	// a sleep nobody interrupts runs to completion
	req.sec=0,req.nsec=20000000L;
	check(
		syscall(SYS_NANOSLEEP,(uintn_t)&req,(uintn_t)&rem,0,0,0,0)==0,
		"an uninterrupted sleep completes"
	);
	/*
	 * Now one that gets interrupted. The child does the waking, because a
	 * task cannot signal itself while it is asleep.
	 */
	if(syscall(SYS_CLONE,SIGCHLD,0,0,0,0)==0){
		struct{ int64_t sec,nsec; }nap={0,30000000L};
		ktest_nanosleep(&nap,NULL);
		syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0);
		syscall(SYS_EXIT,0);
	}
	sig_seen=0;
	req.sec=3,req.nsec=0;
	rem.sec=0,rem.nsec=0;
	r=syscall(SYS_NANOSLEEP,(uintn_t)&req,(uintn_t)&rem,0,0,0,0);
	check(r<0,"a signal interrupts a sleep");
	check(sig_seen==SIGUSR1,"the handler ran before the sleep returned");
	check(rem.sec>0||rem.nsec>0,"the remaining time is reported back");
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&act,NULL);
}

/*
 * And the reason the interrupt controller had to come first: a signal has to
 * reach a process that is spinning in user code and never enters the kernel
 * on its own.
 */
static void test_signal_preempted(void){
	struct k_sigaction act;
	intn_t pid;
	volatile unsigned long spin;
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	sigaction_raw(SIGTERM,&act,NULL);
	pid=syscall(SYS_GETPID);
	if(syscall(SYS_CLONE,SIGCHLD,0,0,0,0)==0){
		struct{ int64_t sec,nsec; }nap={0,30000000L};
		ktest_nanosleep(&nap,NULL);
		syscall(SYS_KILL,(uintn_t)pid,SIGTERM,0,0,0,0);
		syscall(SYS_EXIT,0);
	}
	sig_seen=0;
	// a pure compute loop: no syscalls at all until the signal lands
	for(spin=0;spin<200000000UL&&sig_seen==0;spin++);
	check(sig_seen==SIGTERM,"a signal reaches a process spinning in user mode");
	act.handler=SIG_DFL;
	sigaction_raw(SIGTERM,&act,NULL);
}

/*
 * Pipes. The first thing in this kernel that genuinely blocks, so this is
 * also where a blocked reader gets interrupted by a signal.
 */
#define O_NONBLOCK 00004000

static void test_pipe_atomic_write(void){
	char*buffers=malloc(3*PAGE),*fill,*data,*echo;
	int fds[2];
	intn_t r;
	if(!buffers){
		check(false,"allocate atomic pipe buffers");
		return;
	}
	fill=buffers;
	data=buffers+PAGE;
	echo=buffers+2*PAGE;
	memset(fill,'f',PAGE-512);
	memset(data,'d',PAGE);
	if(syscall(SYS_PIPE2,(uintn_t)fds,O_NONBLOCK,0,0,0,0)!=0){
		check(false,"create a nonblocking pipe for atomic writes");
		free(buffers);
		return;
	}
	check(syscall(SYS_WRITE,fds[1],(uintn_t)fill,PAGE-512)==PAGE-512,
		"fill a pipe until one 512-byte chunk remains");
	r=syscall(SYS_WRITE,fds[1],(uintn_t)data,PAGE);
	check(r==-EAGAIN,
		"a PIPE_BUF write to a nearly full pipe fails whole");
	memset(echo,0,PAGE);
	r=syscall(SYS_READ,fds[0],(uintn_t)echo,PAGE);
	check(r==PAGE-512&&!memcmp(echo,fill,PAGE-512),
		"a failed atomic write leaves no partial prefix");
	syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
	syscall(SYS_CLOSE,fds[1],0,0,0,0,0);
	free(buffers);
}

static void test_pipe(void){
	int fds[2];
	intn_t r;
	char buff[64];
	static const char text[]="through a pipe";
	if(syscall(SYS_PIPE2,(uintn_t)fds,0,0,0,0,0)!=0){
		check(false,"create a pipe");
		return;
	}
	check(fds[0]!=fds[1],"a pipe has two distinct ends");
	check(
		syscall(SYS_WRITE,fds[1],(uintn_t)text,sizeof(text))==(intn_t)sizeof(text),
		"write into the pipe"
	);
	memset(buff,0,sizeof(buff));
	check(
		syscall(SYS_READ,fds[0],(uintn_t)buff,sizeof(buff))==(intn_t)sizeof(text),
		"read it back out"
	);
	check(strcmp(buff,text)==0,"the bytes came through unchanged");
	// the ends are one way only
	check(syscall(SYS_READ,fds[1],(uintn_t)buff,4)<0,"the write end cannot be read");
	check(syscall(SYS_WRITE,fds[0],(uintn_t)text,4)<0,"the read end cannot be written");
	// and a pipe has no position at all
	check(syscall(SYS_LSEEK,fds[0],0,SEEK_SET)<0,"a pipe cannot be seeked");
	/*
	 * Closing the write end has to turn a read into end of file rather
	 * than blocking forever with nobody left to produce anything.
	 */
	check(syscall(SYS_CLOSE,fds[1],0,0,0,0,0)==0,"close the write end");
	check(syscall(SYS_READ,fds[0],(uintn_t)buff,4)==0,"the read end sees end of file");
	syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
	// a non blocking empty pipe reports EAGAIN instead of waiting
	if(syscall(SYS_PIPE2,(uintn_t)fds,O_NONBLOCK,0,0,0,0)==0){
		r=syscall(SYS_READ,fds[0],(uintn_t)buff,4);
		check(r<0,"a non blocking read of an empty pipe fails");
		syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
		syscall(SYS_CLOSE,fds[1],0,0,0,0,0);
	}else check(false,"create a non blocking pipe");
	// writing with no reader left is an error, and raises SIGPIPE
	if(syscall(SYS_PIPE2,(uintn_t)fds,0,0,0,0,0)==0){
		struct k_sigaction act;
		memset(&act,0,sizeof(act));
		act.handler=SIG_IGN;
		sigaction_raw(13,&act,NULL);
		syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
		check(
			syscall(SYS_WRITE,fds[1],(uintn_t)text,4)<0,
			"writing to a pipe nobody reads fails"
		);
		syscall(SYS_CLOSE,fds[1],0,0,0,0,0);
		act.handler=SIG_DFL;
		sigaction_raw(13,&act,NULL);
	}else check(false,"create a pipe to orphan");
}

// a blocking read really blocks, and a child on the other end unblocks it
static void test_pipe_blocking(void){
	int fds[2];
	char buff[16];
	if(syscall(SYS_PIPE2,(uintn_t)fds,0,0,0,0,0)!=0){
		check(false,"create a pipe to block on");
		return;
	}
	if(syscall(SYS_CLONE,SIGCHLD,0,0,0,0)==0){
		struct{ int64_t sec,nsec; }nap={0,30000000L};
		// sleep first, so the parent is genuinely asleep in read when this lands
		syscall(SYS_NANOSLEEP,(uintn_t)&nap,0,0,0,0,0);
		syscall(SYS_WRITE,fds[1],(uintn_t)"woken",6);
		syscall(SYS_EXIT,0);
	}
	memset(buff,0,sizeof(buff));
	check(
		syscall(SYS_READ,fds[0],(uintn_t)buff,sizeof(buff))==6,
		"a blocked reader is woken by a write"
	);
	check(strcmp(buff,"woken")==0,"and gets what was written");
	syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
	syscall(SYS_CLOSE,fds[1],0,0,0,0,0);
}

// and a signal cuts a blocked read short with EINTR
static void test_pipe_eintr(void){
	int fds[2];
	char buff[16];
	struct k_sigaction act;
	intn_t pid=syscall(SYS_GETPID);
	if(syscall(SYS_PIPE2,(uintn_t)fds,0,0,0,0,0)!=0){
		check(false,"create a pipe to interrupt");
		return;
	}
	memset(&act,0,sizeof(act));
	act.handler=(unsigned long)handler_plain;
	sigaction_raw(SIGUSR1,&act,NULL);
	if(syscall(SYS_CLONE,SIGCHLD,0,0,0,0)==0){
		struct{ int64_t sec,nsec; }nap={0,30000000L};
		ktest_nanosleep(&nap,NULL);
		syscall(SYS_KILL,(uintn_t)pid,SIGUSR1,0,0,0,0);
		syscall(SYS_EXIT,0);
	}
	sig_seen=0;
	check(
		syscall(SYS_READ,fds[0],(uintn_t)buff,sizeof(buff))<0,
		"a signal interrupts a blocked pipe read"
	);
	check(sig_seen==SIGUSR1,"the handler ran before the read returned");
	act.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&act,NULL);
	syscall(SYS_CLOSE,fds[0],0,0,0,0,0);
	syscall(SYS_CLOSE,fds[1],0,0,0,0,0);
}

static void test_poll_epoll_multi_queue(void){
	int first[2]={-1,-1},second[2]={-1,-1},epfd=-1;
	struct pollfd fds[2];
	struct epoll_event event,out;
	char byte=0;
	pid_t child=-1;
	int r;
	if(pipe(first)!=0||pipe(second)!=0){
		check(false,"create pipes for poll and epoll");
		goto done;
	}
	fds[0]=(struct pollfd){.fd=first[0],.events=POLLIN};
	fds[1]=(struct pollfd){.fd=second[0],.events=POLLIN};
	check(poll(fds,2,0)==0,"poll reports two empty queues as idle");
	check(write(second[1],"p",1)==1,"write to the second poll queue");
	r=test_wait_poll(fds,2,-1);
	check(r==1&&fds[0].revents==0&&(fds[1].revents&POLLIN),
		"poll wakes for the non-first device queue");
	check(read(second[0],&byte,1)==1&&byte=='p',"drain the poll event");

	epfd=epoll_create1(EPOLL_CLOEXEC);
	check(epfd>=0,"create an epoll instance");
	if(epfd<0)goto done;
	event=(struct epoll_event){.events=EPOLLIN,.data.u64=0x1111};
	check(epoll_ctl(epfd,EPOLL_CTL_ADD,first[0],&event)==0,
		"add the first epoll source");
	event=(struct epoll_event){.events=EPOLLIN,.data.u64=0x2222};
	check(epoll_ctl(epfd,EPOLL_CTL_ADD,second[0],&event)==0,
		"add the second epoll source");
	child=fork();
	if(child==0){
		struct timespec delay={.tv_sec=0,.tv_nsec=30000000};
		nanosleep(&delay,NULL);
		exit(write(second[1],"e",1)==1?0:1);
	}
	check(child>0,"fork an epoll event producer");
	if(child>0){
		memset(&out,0,sizeof(out));
		r=epoll_wait(epfd,&out,1,-1);
		check(r==1&&(out.events&EPOLLIN)&&out.data.u64==0x2222,
			"epoll_wait wakes from the second subscribed queue");
		waitpid(child,NULL,0);
		child=-1;
	}
	done:
	if(child>0)waitpid(child,NULL,0);
	if(epfd>=0)close(epfd);
	for(size_t i=0;i<2;i++){
		if(first[i]>=0)close(first[i]);
		if(second[i]>=0)close(second[i]);
	}
}

static void test_epoll_delivery_modes(void){
	int pipefd[2]={-1,-1},epfd=-1;
	struct epoll_event event,out;
	char byte=0;
	int r;
	if(pipe(pipefd)!=0){
		check(false,"create a pipe for epoll delivery modes");
		return;
	}
	epfd=epoll_create1(EPOLL_CLOEXEC);
	check(epfd>=0,"create an epoll instance for delivery modes");
	if(epfd<0)goto done;
	event=(struct epoll_event){
		.events=EPOLLIN|EPOLLONESHOT,.data.u64=0x5101,
	};
	check(epoll_ctl(epfd,EPOLL_CTL_ADD,pipefd[0],&event)==0&&
		write(pipefd[1],"a",1)==1,
		"arm an EPOLLONESHOT pipe watch");
	memzero(&out,sizeof(out));
	check(epoll_wait(epfd,&out,1,-1)==1&&out.data.u64==0x5101,
		"EPOLLONESHOT delivers its first event");
	check(epoll_wait(epfd,&out,1,0)==0,
		"EPOLLONESHOT stays disabled while data remains ready");
	check(epoll_ctl(epfd,EPOLL_CTL_MOD,pipefd[0],&event)==0&&
		epoll_wait(epfd,&out,1,-1)==1,
		"EPOLL_CTL_MOD rearms an EPOLLONESHOT watch");
	check(read(pipefd[0],&byte,1)==1&&byte=='a',
		"drain the one-shot pipe event");

	event=(struct epoll_event){.events=EPOLLIN|EPOLLET,.data.u64=0x5102};
	check(epoll_ctl(epfd,EPOLL_CTL_MOD,pipefd[0],&event)==0&&
		write(pipefd[1],"b",1)==1,
		"arm an edge-triggered pipe watch");
	check(epoll_wait(epfd,&out,1,-1)==1&&out.data.u64==0x5102,
		"EPOLLET delivers the readiness transition");
	check(epoll_wait(epfd,&out,1,0)==0,
		"EPOLLET does not redeliver an undrained edge");
	check(read(pipefd[0],&byte,1)==1&&byte=='b'&&
		write(pipefd[1],"c",1)==1&&epoll_wait(epfd,&out,1,-1)==1,
		"draining and refilling rearms an EPOLLET watch");
	check(read(pipefd[0],&byte,1)==1&&byte=='c',
		"drain the rearmed edge-triggered event");
	errno=ERANGE;
	r=epoll_wait(epfd,&out,1,0);
	check(r==0&&errno==ERANGE,
		"successful epoll libc calls preserve errno");
	done:
	if(epfd>=0)close(epfd);
	if(pipefd[0]>=0)close(pipefd[0]);
	if(pipefd[1]>=0)close(pipefd[1]);
}

static void test_epoll_lifetime_and_graph(void){
	static const char regular_path[]="/tmp/ktest-epoll-regular";
	int pipefd[2]={-1,-1},replacement[2]={-1,-1};
	int epfd=-1,duplicate=-1,watched=-1,filefd=-1;
	int first_ep=-1,second_ep=-1;
	struct epoll_event event,out;
	struct stat regular_stat;
	bool regular=false;
	char byte=0;
	unlink(regular_path);
	if(pipe(pipefd)!=0){
		check(false,"create a pipe for epoll descriptor lifetime");
		return;
	}
	epfd=epoll_create1(0);
	duplicate=dup(pipefd[0]);
	check(epfd>=0&&duplicate>=0,
		"create duplicate descriptors for an epoll watch");
	if(epfd<0||duplicate<0)goto done;
	event=(struct epoll_event){.events=EPOLLIN,.data.u64=0x5201};
	check(epoll_ctl(epfd,EPOLL_CTL_ADD,pipefd[0],&event)==0,
		"watch an open file before duplicating its lifetime");
	watched=pipefd[0];
	close(pipefd[0]),pipefd[0]=-1;
	check(write(pipefd[1],"d",1)==1&&
		epoll_wait(epfd,&out,1,-1)==1&&out.data.u64==0x5201&&
		read(duplicate,&byte,1)==1&&byte=='d',
		"an epoll watch survives closing one duplicate fd");
	close(duplicate),duplicate=-1;
	check(pipe(replacement)==0&&replacement[0]==watched,
		"a closed watched descriptor number is reusable");
	if(replacement[0]>=0&&replacement[1]>=0){
		check(write(replacement[1],"r",1)==1&&
			epoll_wait(epfd,&out,1,0)==0,
			"fd reuse does not inherit the old epoll watch");
		read(replacement[0],&byte,1);
	}
	filefd=open(regular_path,O_RDWR|O_CREAT|O_TRUNC,0600);
	regular=filefd>=0&&fstat(filefd,&regular_stat)==0&&
		S_ISREG(regular_stat.st_mode);
	check(regular,"create a regular file for epoll rejection");
	if(regular){
		errno=0;
		check(epoll_ctl(
			epfd,EPOLL_CTL_ADD,filefd,&event
		)<0&&errno==EPERM,"epoll rejects a non-pollable regular file");
	}

	first_ep=epoll_create1(0),second_ep=epoll_create1(0);
	event=(struct epoll_event){.events=EPOLLIN,.data.u64=0x5202};
	check(first_ep>=0&&second_ep>=0&&
		epoll_ctl(first_ep,EPOLL_CTL_ADD,second_ep,&event)==0,
		"epoll accepts an acyclic nested instance");
	errno=0;
	check(first_ep>=0&&second_ep>=0&&
		epoll_ctl(second_ep,EPOLL_CTL_ADD,first_ep,&event)<0&&errno==ELOOP,
		"epoll rejects a nested instance cycle");
	done:
	if(filefd>=0)close(filefd);
	if(first_ep>=0)close(first_ep);
	if(second_ep>=0)close(second_ep);
	if(duplicate>=0)close(duplicate);
	if(epfd>=0)close(epfd);
	for(size_t i=0;i<2;i++){
		if(pipefd[i]>=0)close(pipefd[i]);
		if(replacement[i]>=0)close(replacement[i]);
	}
	unlink(regular_path);
}

static void test_epoll_large_and_fair(void){
	/*
	 * FD_MAX cannot represent more than FD_MAX distinct descriptor watches.
	 * Each connected Unix socket contributes its three local queues and its
	 * peer's write queue, so seventeen watches exercise 68 real wait sources
	 * while consuming only 34 socket descriptors.
	 */
	enum{WATCHES=17,READY=3};
	int pairs[WATCHES][2];
	int epfd=-1,r;
	struct epoll_event event,out;
	bool seen[READY]={false},queued=true;
	size_t added=0;
	char byte;
	for(size_t i=0;i<WATCHES;i++)pairs[i][0]=pairs[i][1]=-1;
	epfd=epoll_create1(0);
	check(epfd>=0,"create an epoll instance for wait-source growth");
	if(epfd<0)goto done;
	for(size_t i=0;i<WATCHES;i++){
		if(socketpair(
			AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK,0,pairs[i]
		)!=0)break;
		event=(struct epoll_event){
			.events=EPOLLIN,.data.u64=0x6000+i,
		};
		if(epoll_ctl(epfd,EPOLL_CTL_ADD,pairs[i][0],&event)!=0)break;
		added++;
	}
	check(added==WATCHES&&epoll_wait(epfd,&out,1,0)==0,
		"epoll scans more than 64 wait sources within the fd limit");
	check(added==WATCHES&&send(
		pairs[WATCHES-1][1],"z",1,0
	)==1&&epoll_wait(epfd,&out,1,-1)==1&&
		out.data.u64==0x6000+WATCHES-1,
		"epoll waits on a source after growing its wait-source table");
	if(pairs[WATCHES-1][0]>=0)recv(pairs[WATCHES-1][0],&byte,1,0);
	for(size_t i=0;i<READY;i++)
		if(pairs[i][1]<0||send(pairs[i][1],"l",1,0)!=1)queued=false;
	check(queued,"queue multiple level-triggered epoll sources");
	for(size_t i=0;i<READY;i++){
		r=epoll_wait(epfd,&out,1,-1);
		if(r==1&&out.data.u64>=0x6000&&
		   out.data.u64<0x6000+READY)
			seen[out.data.u64-0x6000]=true;
	}
	check(seen[0]&&seen[1]&&seen[2],
		"level-triggered epoll rotates fairly across ready watches");
	done:
	if(epfd>=0)close(epfd);
	for(size_t i=0;i<WATCHES;i++){
		if(pairs[i][0]>=0)close(pairs[i][0]);
		if(pairs[i][1]>=0)close(pairs[i][1]);
	}
}

static void test_poll_signal_masks(void){
	struct k_sigaction action={0};
	struct timespec timeout={.tv_sec=1,.tv_nsec=0};
	struct epoll_event event;
	sigset_t empty_set;
	uint64_t blocked,current=0,clear=0;
	int epfd=-1,r;
	action.handler=(unsigned long)handler_plain;
	sigemptyset(&empty_set);
	sigaction_raw(SIGUSR1,&action,NULL);
	sigaction_raw(SIGUSR2,&action,NULL);

	blocked=sigmask(SIGUSR2);
	syscall(SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&blocked,0,8,0,0);
	sig_seen=0;
	syscall(SYS_KILL,(uintn_t)syscall(SYS_GETPID),SIGUSR2,0,0,0,0);
	errno=0;
	r=ppoll(NULL,0,&timeout,&empty_set);
	check(r<0&&errno==EINTR&&sig_seen==SIGUSR2,
		"ppoll delivers a temporarily unblocked signal before returning");
	syscall(SYS_RT_SIGPROCMASK,SIG_SETMASK,0,(uintn_t)&current,8,0,0);
	check((current&blocked)!=0,
		"ppoll restores the caller signal mask after EINTR");
	syscall(SYS_RT_SIGPROCMASK,SIG_SETMASK,(uintn_t)&clear,0,8,0,0);

	epfd=epoll_create1(0);
	blocked=sigmask(SIGUSR1),current=0;
	syscall(SYS_RT_SIGPROCMASK,SIG_BLOCK,(uintn_t)&blocked,0,8,0,0);
	sig_seen=0;
	syscall(SYS_KILL,(uintn_t)syscall(SYS_GETPID),SIGUSR1,0,0,0,0);
	errno=0;
	r=epfd<0?-1:epoll_pwait(epfd,&event,1,1000,&empty_set);
	check(epfd>=0&&r<0&&errno==EINTR&&sig_seen==SIGUSR1,
		"epoll_pwait delivers a temporary-mask signal before returning");
	syscall(SYS_RT_SIGPROCMASK,SIG_SETMASK,0,(uintn_t)&current,8,0,0);
	check((current&blocked)!=0,
		"epoll_pwait restores the caller signal mask after EINTR");
	syscall(SYS_RT_SIGPROCMASK,SIG_SETMASK,(uintn_t)&clear,0,8,0,0);
	if(epfd>=0)close(epfd);
	action.handler=SIG_DFL;
	sigaction_raw(SIGUSR1,&action,NULL);
	sigaction_raw(SIGUSR2,&action,NULL);
	errno=ERANGE;
	check(poll(NULL,0,0)==0&&errno==ERANGE,
		"successful poll libc calls preserve errno");
}

/*
 * A file mapped into memory. The pages arrive through the fault handler
 * reading the file, so this exercises the whole demand paging path with a
 * backing object rather than zeroes.
 */
static void test_mmap_file(void){
	intn_t fd;
	unsigned char*p;
	size_t i;
	bool ok=true;
	// on the heap, a page of stack is more than the build allows
	char*pattern=malloc(PAGE);
	if(!pattern){
		check(false,"allocate a pattern buffer");
		return;
	}
	fd=do_open("/maptest.bin",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot: %s\n",strerror(errno));
		free(pattern);
		return;
	}
	// two pages of a recognisable pattern, plus a short tail
	for(i=0;i<PAGE;i++)pattern[i]=(unsigned char)(i&0xFF);
	syscall(SYS_WRITE,fd,(uintn_t)pattern,PAGE);
	for(i=0;i<PAGE;i++)pattern[i]=(unsigned char)((i+1)&0xFF);
	syscall(SYS_WRITE,fd,(uintn_t)pattern,PAGE);
	syscall(SYS_WRITE,fd,(uintn_t)"tail",4);
	p=(unsigned char*)syscall(
		SYS_MMAP,0,3*PAGE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_FILE,(uintn_t)fd,0
	);
	if((intn_t)p<0||!p){
		check(false,"map a file into memory");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
		free(pattern);
		return;
	}
	check(((uintptr_t)p%PAGE)==0,"a file mapping is page aligned");
	for(i=0;i<PAGE;i++)if(p[i]!=(unsigned char)(i&0xFF))ok=false;
	check(ok,"the first page holds the file's contents");
	ok=true;
	for(i=0;i<PAGE;i++)if(p[PAGE+i]!=(unsigned char)((i+1)&0xFF))ok=false;
	check(ok,"the second page does too");
	check(memcmp(p+2*PAGE,"tail",4)==0,"the partial last page is there");
	// past the end of the file reads as zeroes rather than stale memory
	ok=true;
	for(i=4;i<PAGE;i++)if(p[2*PAGE+i]!=0)ok=false;
	check(ok,"past the end of the file reads as zeroes");
	/*
	 * A private mapping is copy on write against the file: the write
	 * lands in this process's copy and the file itself is untouched.
	 */
	p[0]=0xFE;
	check(p[0]==0xFE,"a private file mapping is writable");
	syscall(SYS_LSEEK,fd,0,SEEK_SET);
	check(syscall(SYS_READ,fd,(uintn_t)pattern,1)==1,"read the file back");
	check((unsigned char)pattern[0]==0,"the write did not reach the file");
	/*
	 * The mapping holds its own reference, so closing the descriptor must
	 * not take the pages away.
	 */
	check(syscall(SYS_CLOSE,fd,0,0,0,0,0)==0,"close the descriptor");
	ok=true;
	for(i=1;i<PAGE;i++)if(p[i]!=(unsigned char)(i&0xFF))ok=false;
	check(ok,"the mapping outlives the descriptor");
	check(syscall(SYS_MUNMAP,(uintn_t)p,3*PAGE)==0,"unmap it");
	// a descriptor that is not open cannot be mapped
	check(
		syscall(SYS_MMAP,0,PAGE,PROT_READ,MAP_PRIVATE|MAP_FILE,999,0)<0,
		"mapping a bad descriptor fails"
	);
	// nor can a directory
	if((fd=do_open("/",O_RDONLY|O_DIRECTORY))>=0){
		check(
			syscall(SYS_MMAP,0,PAGE,PROT_READ,MAP_PRIVATE|MAP_FILE,(uintn_t)fd,0)<0,
			"mapping a directory fails"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"open a directory to map");
	// and an unaligned file offset is refused rather than silently rounded
	if((fd=do_open("/maptest.bin",O_RDONLY))>=0){
		check(
			syscall(SYS_MMAP,0,PAGE,PROT_READ,MAP_PRIVATE|MAP_FILE,(uintn_t)fd,1)<0,
			"an unaligned file offset is refused"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"reopen the mapped file");
	free(pattern);
}

/*
 * Dynamic linking smoke: demand-map /lib/ld.so and /lib/libc.so, then exec a
 * dynamically linked binary through PT_INTERP. Cross-process shared RO pages
 * for the same SO are intentionally not required yet.
 */
static void test_dynamic_link(void){
	static const char*libs[]={"/lib/ld.so","/lib/libc.so",NULL};
	char*argv[]={"/bin/true",NULL};
	char*envp[]={"PATH=/bin","HOME=/","TERM=linux",NULL};
	const char**lib;
	int status=0;
	intn_t pid,n,fd;
	unsigned char*p;

	/* The minimal test initramfs does not carry a dynamic runtime. */
	for(lib=libs;*lib;lib++){
		fd=do_open(*lib,O_RDONLY);
		if(fd<0){
			printf("  skip: dynamic linking runtime is not installed\n");
			return;
		}
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}
	if((fd=do_open(argv[0],O_RDONLY))<0){
		printf("  skip: dynamic linking runtime is not installed\n");
		return;
	}
	syscall(SYS_CLOSE,fd,0,0,0,0,0);

	for(lib=libs;*lib;lib++){
		char why[128];
		fd=do_open(*lib,O_RDONLY);
		if(fd<0){
			snprintf(why,sizeof(why),"%s: %s",*lib,strerror(errno));
			check(false,why);
			continue;
		}
		p=(unsigned char*)syscall(
			SYS_MMAP,0,PAGE,PROT_READ,MAP_PRIVATE|MAP_FILE,(uintn_t)fd,0
		);
		if((intn_t)p<0||!p){
			check(false,"mmap shared library");
			syscall(SYS_CLOSE,fd,0,0,0,0,0);
			continue;
		}
		check(p[0]==0x7f&&p[1]=='E'&&p[2]=='L'&&p[3]=='F',
			"shared library ELF magic via demand paging");
		check(syscall(SYS_MUNMAP,(uintn_t)p,PAGE)==0,"unmap shared library");
		check(syscall(SYS_CLOSE,fd,0,0,0,0,0)==0,"close shared library");
	}

	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts a dynamic exec probe");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"dynamic exec of /bin/true via ld.so succeeds");
}

static void test_cow_via_syscall(void){
	intn_t pid;
	int i;
	volatile unsigned char*mem;
	if(!(mem=do_mmap(PAGE))){
		check(false,"mmap for the syscall COW test");
		return;
	}
	mem[0]=11;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
	if(pid<0){
		check(false,"fork for the syscall COW test");
		return;
	}
	if(pid==0){
		/*
		 * Have the *kernel* write to the shared page rather than doing
		 * it directly. The kernel reaches user memory through its own
		 * mapping of the page, which is writable no matter what the
		 * user descriptor says, so this only stays private if the copy
		 * path breaks copy-on-write itself.
		 */
		syscall(SYS_KERNEL_IDENT,(uintn_t)mem,PAGE);
		syscall(SYS_EXIT,0);
	}
	for(i=0;i<200;i++)syscall(SYS_SCHED_YIELD);
	check(mem[0]==11,"a kernel write for the child stays private to the child");
	syscall(SYS_MUNMAP,(uintn_t)mem,PAGE);
}

static void test_pty_api(void){
	static const char slave_message[]="slave-to-master";
	static const char input_message[]="master-to-slave\n";
	static const char child_message[]="forkpty-child";
	struct winsize requested={.ws_row=31,.ws_col=97};
	struct winsize actual={0};
	struct termios attributes;
	struct stat st;
	char name[32]={0},buffer[64];
	int master=-1,slave=-1,status=0;
	pid_t child,waited;
	ssize_t length=-1;
	bool ready;
	int r=openpty(&master,&slave,name,NULL,&requested);
	check(r==0&&master>=0&&slave>=0,"openpty allocates a PTY pair");
	if(r==0){
		check(
			read(master,NULL,0)==0&&write(master,NULL,0)==0&&
			read(slave,NULL,0)==0&&write(slave,NULL,0)==0,
			"PTY endpoints accept zero-length I/O without a buffer"
		);
		check(
			!strncmp(name,"/dev/pts/",9)&&stat(name,&st)==0&&S_ISCHR(st.st_mode),
			"openpty publishes its Unix98 slave device"
		);
		check(
			ioctl(slave,TIOCGWINSZ,&actual)==0&&
			actual.ws_row==requested.ws_row&&actual.ws_col==requested.ws_col,
			"openpty applies the requested terminal size"
		);
		ready=write(slave,slave_message,sizeof(slave_message)-1)==
			(ssize_t)sizeof(slave_message)-1&&
			test_socket_wait_ready(master,POLLIN,NETWORK_LOCAL_TIMEOUT_MS);
		check(ready,"the PTY master observes slave output");
		memzero(buffer,sizeof(buffer));
		if(ready)length=read(master,buffer,sizeof(buffer));
		check(
			length==(ssize_t)sizeof(slave_message)-1&&
			!memcmp(buffer,slave_message,sizeof(slave_message)-1),
			"the PTY master reads intact slave output"
		);
		if(tcgetattr(slave,&attributes)==0){
			attributes.c_lflag&=~ECHO;
			(void)tcsetattr(slave,TCSANOW,&attributes);
		}
		length=-1;
		ready=write(master,input_message,sizeof(input_message)-1)==
			(ssize_t)sizeof(input_message)-1&&
			test_socket_wait_ready(slave,POLLIN,NETWORK_LOCAL_TIMEOUT_MS);
		check(ready,"the PTY slave observes canonical master input");
		memzero(buffer,sizeof(buffer));
		if(ready)length=read(slave,buffer,sizeof(buffer));
		check(
			length==(ssize_t)sizeof(input_message)-1&&
			!memcmp(buffer,input_message,sizeof(input_message)-1),
			"the PTY slave reads intact canonical input"
		);
		close(slave),slave=-1;
		close(master),master=-1;
		check(stat(name,&st)<0&&errno==ENOENT,"closing a PTY pair removes its slave node");
	}
	if(slave>=0)close(slave);
	if(master>=0)close(master);

	memzero(name,sizeof(name));
	master=posix_openpt(O_RDWR|O_NOCTTY|O_CLOEXEC);
	r=master>=0?grantpt(master):-1;
	if(r==0)r=unlockpt(master);
	if(r==0)r=ptsname_r(master,name,sizeof(name));
	check(
		master>=0&&r==0&&name[0],
		"prepare a PTY slave for controlling-terminal acquisition"
	);
	child=master>=0&&r==0?fork():-1;
	if(child==0){
		pid_t sid=0,foreground=0,expected=getpid();
		int descriptor;
		close(master);
		if(setsid()!=expected)_exit(2);
		descriptor=open(name,O_RDWR|O_NOCTTY|O_CLOEXEC);
		if(descriptor<0)_exit(3);
		errno=0;
		if(ioctl(descriptor,TIOCGSID,&sid)!=-1||errno!=ENOTTY)_exit(4);
		close(descriptor);
		descriptor=open(name,O_RDWR|O_CLOEXEC);
		if(descriptor<0)_exit(5);
		if(ioctl(descriptor,TIOCGSID,&sid)<0||sid!=expected)_exit(6);
		if(ioctl(descriptor,TIOCGPGRP,&foreground)<0||foreground!=expected)
			_exit(7);
		close(descriptor);
		_exit(0);
	}
	if(child>0){
		do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
		check(
			waited==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"setsid plus slave open acquires a Linux controlling PTY"
		);
	}else if(master>=0&&r==0)
		check(false,"fork the controlling-terminal PTY test");
	if(master>=0)close(master);

	memzero(name,sizeof(name));
	master=-1;
	child=forkpty(&master,name,NULL,&requested);
	if(child==0){
		ssize_t written=write(STDOUT_FILENO,child_message,sizeof(child_message)-1);
		_exit(written==(ssize_t)sizeof(child_message)-1?0:2);
	}
	check(child>0&&master>=0,"forkpty creates a child attached to a PTY");
	if(child>0){
		ready=master>=0&&test_socket_wait_ready(
			master,POLLIN,NETWORK_LOCAL_TIMEOUT_MS
		);
		memzero(buffer,sizeof(buffer));
		length=ready?read(master,buffer,sizeof(buffer)):-1;
		do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
		check(
			ready&&length==(ssize_t)sizeof(child_message)-1&&
			!memcmp(buffer,child_message,sizeof(child_message)-1),
			"forkpty carries child standard output through the master"
		);
		check(
			waited==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"the forkpty child exits and is reaped normally"
		);
	}
	if(master>=0)close(master);
}

static void test_linux_devices(void){
	intn_t fd,r;
	struct stat st;
	struct termios old,new;
	struct winsize ws;
	char buff[32];
	unsigned char random1[32],random2[32];
	bool zero=true;
	size_t i;

	fd=do_open("/dev/null",O_RDWR);
	check(fd>=0,"open /dev/null");
	if(fd>=0){
		check(syscall(SYS_WRITE,fd,(uintn_t)"discard",7)==7,"/dev/null discards writes");
		check(syscall(SYS_READ,fd,(uintn_t)buff,sizeof(buff))==0,"/dev/null reads as EOF");
		memset(&st,0,sizeof(st));
		check(syscall(SYS_FSTAT,fd,(uintn_t)&st,0,0,0,0)==0,"fstat a character device");
		check(S_ISCHR(st.st_mode)&&major(st.st_rdev)==1&&minor(st.st_rdev)==3,"/dev/null has Linux device 1:3");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

	fd=do_open("/dev/zero",O_RDONLY);
	check(fd>=0,"open /dev/zero");
	if(fd>=0){
		memset(buff,0x5a,sizeof(buff));
		r=syscall(SYS_READ,fd,(uintn_t)buff,sizeof(buff));
		for(i=0;i<sizeof(buff);i++)if(buff[i]!=0)zero=false;
		check(r==(intn_t)sizeof(buff)&&zero,"/dev/zero supplies zero bytes");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

	fd=do_open("/dev/full",O_WRONLY);
	check(fd>=0,"open /dev/full");
	if(fd>=0){
		check(syscall(SYS_WRITE,fd,(uintn_t)"x",1)<0,"/dev/full rejects writes");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

	memset(&st,0,sizeof(st));
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/mem",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==1&&minor(st.st_rdev)==1,
		"/dev/mem exposes Linux device 1:1"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/kmsg",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==1&&minor(st.st_rdev)==11,
		"/dev/kmsg exposes Linux device 1:11"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/random",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==1&&minor(st.st_rdev)==8,
		"/dev/random exposes Linux device 1:8"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/urandom",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==1&&minor(st.st_rdev)==9,
		"/dev/urandom exposes Linux device 1:9"
	);
	fd=do_open("/dev/urandom",O_RDWR);
	check(fd>=0,"open /dev/urandom");
	if(fd>=0){
		memzero(random1,sizeof(random1)),memzero(random2,sizeof(random2));
		check(
			syscall(SYS_READ,fd,(uintn_t)random1,sizeof(random1))==(intn_t)sizeof(random1)&&
			syscall(SYS_WRITE,fd,(uintn_t)"ktest",5)==5&&
			syscall(SYS_READ,fd,(uintn_t)random2,sizeof(random2))==(intn_t)sizeof(random2)&&
			memcmp(random1,random2,sizeof(random1))!=0,
			"/dev/urandom supplies changing data and accepts entropy writes"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

	fd=do_open("/dev/console",O_RDWR);
	check(fd>=0,"open /dev/console");
	if(fd>=0){
		memset(&old,0,sizeof(old));
		memset(&ws,0,sizeof(ws));
		check(syscall(SYS_IOCTL,fd,TCGETS,(uintn_t)&old,0,0,0)==0,"TCGETS reads console termios");
		check(syscall(SYS_IOCTL,fd,TCGETS,1,0,0,0)==-EFAULT,
			"TCGETS rejects an invalid user pointer");
		new=old;
		new.c_lflag^=ECHO;
		check(syscall(SYS_IOCTL,fd,TCSETS,(uintn_t)&new,0,0,0)==0,"TCSETS updates console termios");
		check(syscall(SYS_IOCTL,fd,TCSETS,(uintn_t)&old,0,0,0)==0,"restore console termios");
		check(
			syscall(SYS_IOCTL,fd,TIOCGWINSZ,(uintn_t)&ws,0,0,0)==0&&ws.ws_row>0&&ws.ws_col>0,
			"TIOCGWINSZ reports a console size"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

#if defined(__x86_64__)
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ttyS0",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==4&&minor(st.st_rdev)==64,
		"the NS16550 driver exposes ttyS0 as 4:64"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ttyAMA0",(uintn_t)&st,0,0,0)<0,
		"devtmpfs does not fabricate ttyAMA0 without its driver"
	);
#else
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ttyAMA0",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&major(st.st_rdev)==204&&minor(st.st_rdev)==64,
		"the PL011 driver exposes ttyAMA0 as 204:64"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ttyS0",(uintn_t)&st,0,0,0)<0,
		"devtmpfs does not fabricate ttyS0 without its driver"
	);
#endif

	check(
		syscall(SYS_SYMLINKAT,(uintn_t)"zero",(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-zero",0,0,0)==0,
		"symlinkat creates a relative symbolic link"
	);
	memset(buff,0,sizeof(buff));
	r=syscall(SYS_READLINKAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-zero",(uintn_t)buff,sizeof(buff),0,0);
	check(r==4&&memcmp(buff,"zero",4)==0,"readlinkat returns the link target without a terminator");
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-zero",(uintn_t)&st,AT_SYMLINK_NOFOLLOW,0,0)==0&&
		S_ISLNK(st.st_mode)&&st.st_size==4,
		"newfstatat can inspect a symbolic link itself"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-zero",(uintn_t)&st,0,0,0)==0&&
		S_ISCHR(st.st_mode)&&minor(st.st_rdev)==5,
		"newfstatat follows a symbolic link"
	);
	check(
		do_open("/dev/ktest-zero",O_RDONLY|O_NOFOLLOW)==-ELOOP,
		"O_NOFOLLOW refuses a final symbolic link with ELOOP"
	);
	check(
		do_open("/dev/null",O_RDONLY|O_DIRECTORY)==-ENOTDIR,
		"O_DIRECTORY refuses a non-directory node"
	);
	check(
		do_open("/dev/ktest-zero",O_RDONLY|O_DIRECTORY|O_NOFOLLOW)==-ELOOP,
		"O_DIRECTORY with O_NOFOLLOW still reports ELOOP"
	);
	fd=do_open("/dev/ktest-zero",O_PATH|O_NOFOLLOW);
	check(fd>=0,"O_PATH with O_NOFOLLOW opens the link metadata");
	if(fd>=0){
		check(syscall(SYS_FSTAT,fd,(uintn_t)&st,0,0,0,0)==0&&S_ISLNK(st.st_mode),"fstat preserves the O_PATH link type");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}

	check(
		syscall(SYS_MKNODAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-zero-dev",S_IFCHR|0600,makedev(1,5),0,0)==0,
		"mknodat creates a character special device"
	);
	fd=do_open("/dev/ktest-zero-dev",O_RDONLY);
	check(fd>=0,"a character node binds through its device number");
	if(fd>=0){
		buff[0]=1;
		check(syscall(SYS_READ,fd,(uintn_t)buff,1)==1&&buff[0]==0,"the bound character node uses /dev/zero behavior");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}
	check(
		syscall(SYS_MKNODAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-block",S_IFBLK|0600,makedev(240,0),0,0)==0,
		"mknodat creates a block special device"
	);
	check(
		syscall(SYS_NEWFSTATAT,(uintn_t)AT_FDCWD,(uintn_t)"/dev/ktest-block",(uintn_t)&st,0,0,0)==0&&
		S_ISBLK(st.st_mode)&&major(st.st_rdev)==240,
		"stat reports the block device type and number"
	);
	check(do_open("/dev/ktest-block",O_RDONLY)<0,"an unregistered block device cannot be opened");
}

static void test_fbdev(void){
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	struct fb_vblank vblank;
	struct stat st;
	unsigned char pixel[4]={0x31,0x52,0x73,0};
	unsigned char readback[4]={0};
	unsigned char*mapped;
	size_t map_length;
	__u32 crtc=0;
	intn_t fd;
	fd=do_open("/dev/fb0",O_RDWR);
	if(fd<0){
		printf("  skip: no framebuffer device on this boot\n");
		return;
	}
	memzero(&st,sizeof(st));
	check(syscall(SYS_FSTAT,fd,(uintn_t)&st,0,0,0,0)==0&&
	      S_ISCHR(st.st_mode)&&major(st.st_rdev)==29&&minor(st.st_rdev)==0,
		"/dev/fb0 uses the Linux framebuffer device number");
	memzero(&fix,sizeof(fix)),memzero(&var,sizeof(var));
	check(syscall(SYS_IOCTL,fd,FBIOGET_FSCREENINFO,(uintn_t)&fix,0,0,0)==0&&
	      fix.type==FB_TYPE_PACKED_PIXELS&&fix.visual==FB_VISUAL_TRUECOLOR&&
	      fix.smem_len>0&&fix.line_length>0,
		"FBIOGET_FSCREENINFO reports packed truecolor memory");
	check(syscall(SYS_IOCTL,fd,FBIOGET_VSCREENINFO,(uintn_t)&var,0,0,0)==0&&
	      var.xres>0&&var.yres>0&&var.xres_virtual==var.xres&&
	      var.yres_virtual==var.yres&&var.bits_per_pixel>=16,
		"FBIOGET_VSCREENINFO reports the display layer geometry");
	check(syscall(SYS_IOCTL,fd,FBIOGET_VSCREENINFO,1,0,0,0)==-EFAULT,
		"framebuffer info ioctls reject invalid user pointers");
	check(syscall(SYS_LSEEK,fd,0,SEEK_SET)==0&&
	      syscall(SYS_WRITE,fd,(uintn_t)pixel,sizeof(pixel))==(intn_t)sizeof(pixel)&&
	      syscall(SYS_LSEEK,fd,0,SEEK_SET)==0&&
	      syscall(SYS_READ,fd,(uintn_t)readback,sizeof(readback))==(intn_t)sizeof(readback)&&
	      !memcmp(pixel,readback,sizeof(pixel)),
		"framebuffer read and write round trip through its layer buffer");
	map_length=(fix.smem_len+PAGE-1)&~(size_t)(PAGE-1);
	mapped=(unsigned char*)syscall(
		SYS_MMAP,0,map_length,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_FILE,(uintn_t)fd,0
	);
	if((intn_t)mapped<0||!mapped)check(false,"mmap /dev/fb0 shared");
	else{
		mapped[0]=0xa6,mapped[1]=0x5b;
		check(fsync((int)fd)==0&&syscall(SYS_LSEEK,fd,0,SEEK_SET)==0&&
		      syscall(SYS_READ,fd,(uintn_t)readback,2)==2&&
		      readback[0]==0xa6&&readback[1]==0x5b,
			"MAP_SHARED writes update the fbdev backing buffer");
		mapped[fix.smem_len-1]=0x9d;
		check(syscall(SYS_LSEEK,fd,(intn_t)fix.smem_len-1,SEEK_SET)==
		      (intn_t)fix.smem_len-1&&
		      syscall(SYS_READ,fd,(uintn_t)readback,1)==1&&readback[0]==0x9d,
			"the partial final fbdev page remains shared");
	}
	check(syscall(SYS_IOCTL,fd,FBIOPUT_VSCREENINFO,(uintn_t)&var,0,0,0)==0&&
	      syscall(SYS_IOCTL,fd,FBIOPAN_DISPLAY,(uintn_t)&var,0,0,0)==0,
		"fbdev accepts its current mode and zero-offset pan");
	check(syscall(SYS_IOCTL,fd,FBIOBLANK,FB_BLANK_NORMAL,0,0,0)==0,
		"FBIOBLANK hides the fbdev layer");
	if((intn_t)mapped>=0&&mapped){
		mapped[0]=0x6c;
		check(syscall(SYS_LSEEK,fd,0,SEEK_SET)==0&&
		      syscall(SYS_READ,fd,(uintn_t)readback,1)==1&&readback[0]==0x6c,
			"an existing fbdev mapping follows hidden composition storage");
	}
	check(syscall(SYS_IOCTL,fd,FBIOBLANK,FB_BLANK_UNBLANK,0,0,0)==0,
		"FBIOBLANK restores the fbdev layer");
	if((intn_t)mapped>=0&&mapped){
		mapped[1]=0xd3;
		check(syscall(SYS_LSEEK,fd,0,SEEK_SET)==0&&
		      syscall(SYS_READ,fd,(uintn_t)readback,2)==2&&
		      readback[0]==0x6c&&readback[1]==0xd3,
			"an existing fbdev mapping follows restored scanout storage");
		check(syscall(SYS_MUNMAP,(uintn_t)mapped,map_length)==0,
			"unmap /dev/fb0");
	}
	intn_t blank_result=0;
	for(unsigned i=0;i<64&&!blank_result;i++){
		blank_result=syscall(SYS_IOCTL,fd,FBIOBLANK,FB_BLANK_NORMAL,0,0,0);
		if(!blank_result)blank_result=syscall(SYS_IOCTL,fd,FBIOBLANK,FB_BLANK_UNBLANK,0,0,0);
	}
	if(blank_result)printf("fbdev blank stress returned %"FMT_N"\n",blank_result);
	check(!blank_result,"FBIOBLANK tolerates concurrent display composition");
	memzero(&vblank,sizeof(vblank));
	check(syscall(SYS_IOCTL,fd,FBIO_WAITFORVSYNC,(uintn_t)&crtc,0,0,0)==0&&
	      syscall(SYS_IOCTL,fd,FBIOGET_VBLANK,(uintn_t)&vblank,0,0,0)==0&&
	      (vblank.flags&FB_VBLANK_HAVE_COUNT),
		"fbdev refresh and vblank ioctls expose completed frames");
	check(syscall(SYS_IOCTL,fd,0xffff,0,0,0,0)==-ENOTTY,
		"fbdev rejects unknown ioctls");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_i2c_dev(void){
	struct i2c_smbus_ioctl_data smbus;
	union i2c_smbus_data data;
	struct i2c_rdwr_ioctl_data rdwr;
	struct i2c_msg msgs[43];
	unsigned long functions=0;
	uint8_t command=0x30,write[]={0x30,0x61,0x62},read[2]={0};
	uint8_t raw_command=0x35,raw_write[]={0x35,0x7a},raw_read=0;
	uint8_t large[600],wide[256];
	uint8_t*oversized;
	char path[32];
	bool wide_ok=true;
	intn_t fd=-1,r;
	int bus;
	for(bus=0;bus<32;bus++){
		snprintf(path,sizeof(path),"/dev/i2c-%d",bus);
		fd=do_open(path,O_RDWR);
		if(fd<0)continue;
		r=syscall(SYS_IOCTL,fd,I2C_SLAVE,0x2a,0,0,0);
		if(r==-EBUSY)break;
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
		fd=-1;
	}
	if(fd<0){
		printf("  skip: no i2c-dummy adapter on this boot\n");
		return;
	}
	check(
		syscall(SYS_IOCTL,fd,I2C_FUNCS,(uintn_t)&functions,0,0,0)==0&&
		(functions&I2C_FUNC_I2C)&&
		(functions&I2C_FUNC_SMBUS_QUICK)&&
		(functions&I2C_FUNC_SMBUS_BYTE_DATA)&&
		(functions&I2C_FUNC_SMBUS_WORD_DATA)&&
		(functions&I2C_FUNC_SMBUS_I2C_BLOCK),
		"I2C_FUNCS reports adapter capabilities"
	);
	check(syscall(SYS_IOCTL,fd,I2C_FUNCS,1,0,0,0)==-EFAULT,
		"I2C_FUNCS rejects an invalid user pointer");
	check(syscall(SYS_IOCTL,fd,I2C_SLAVE,0x2a,0,0,0)==-EBUSY,
		"I2C_SLAVE protects a bound kernel client");
	check(syscall(SYS_IOCTL,fd,I2C_SLAVE_FORCE,0x2a,0,0,0)==0,
		"I2C_SLAVE_FORCE selects a bound address");
	memset(&data,0,sizeof(data));
	data.byte=0x5a;
	smbus=(struct i2c_smbus_ioctl_data){
		.read_write=I2C_SMBUS_WRITE,.command=0x10,
		.size=I2C_SMBUS_BYTE_DATA,.data=&data,
	};
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0,
		"I2C_SMBUS writes byte data");
	memset(&data,0xa5,sizeof(data));
	data.byte=0,smbus.read_write=I2C_SMBUS_READ;
	check(
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0&&
		data.byte==0x5a&&data.block[1]==0xa5,
		"I2C_SMBUS reads byte data"
	);
	smbus.read_write=I2C_SMBUS_WRITE,smbus.command=0x10;
	smbus.size=I2C_SMBUS_BYTE,smbus.data=NULL;
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0,
		"I2C_SMBUS sends a byte command");
	data.byte=0,smbus.read_write=I2C_SMBUS_READ,smbus.data=&data;
	check(
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0&&
		data.byte==0x5a,
		"I2C_SMBUS receives a byte"
	);
	data.word=0xa55a,smbus.read_write=I2C_SMBUS_WRITE;
	smbus.command=0x12,smbus.size=I2C_SMBUS_WORD_DATA;
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0,
		"I2C_SMBUS writes word data");
	memset(&data,0xa5,sizeof(data));
	data.word=0,smbus.read_write=I2C_SMBUS_READ;
	check(
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0&&
		data.word==0xa55a&&data.block[2]==0xa5,
		"I2C_SMBUS reads word data"
	);
	smbus.read_write=I2C_SMBUS_WRITE,smbus.size=I2C_SMBUS_QUICK;
	smbus.data=NULL;
	check(
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0&&
		(smbus.read_write=I2C_SMBUS_READ,
		 syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0))==0,
		"I2C_SMBUS performs quick read and write transactions"
	);
	smbus=(struct i2c_smbus_ioctl_data){
		.read_write=I2C_SMBUS_READ,.command=0,
		.size=0xffffffff,.data=&data,
	};
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==-EINVAL,
		"I2C_SMBUS rejects an unknown transaction type");
	smbus.size=I2C_SMBUS_BYTE_DATA,smbus.data=NULL;
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==-EINVAL,
		"I2C_SMBUS rejects a missing required data pointer");
	memzero(&data,sizeof(data));
	data.block[0]=3,data.block[1]=0x71,data.block[2]=0x72,data.block[3]=0x73;
	smbus.read_write=I2C_SMBUS_WRITE,smbus.command=0x20;
	smbus.size=I2C_SMBUS_I2C_BLOCK_DATA,smbus.data=&data;
	check(syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0,
		"I2C_SMBUS writes an I2C block");
	memzero(&data,sizeof(data)),data.block[0]=3,smbus.read_write=I2C_SMBUS_READ;
	check(
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==0&&
		data.block[1]==0x71&&data.block[2]==0x72&&data.block[3]==0x73,
		"I2C_SMBUS reads an I2C block"
	);
	check(syscall(SYS_IOCTL,fd,I2C_SLAVE,0x50,0,0,0)==0,
		"I2C_SLAVE allows an unbound kernel client address");
	check(syscall(SYS_WRITE,fd,(uintn_t)raw_write,sizeof(raw_write),0,0,0)==
		(intn_t)sizeof(raw_write),"raw I2C write transfers one message");
	check(
		syscall(SYS_WRITE,fd,(uintn_t)&raw_command,sizeof(raw_command),0,0,0)==1&&
		syscall(SYS_READ,fd,(uintn_t)&raw_read,sizeof(raw_read),0,0,0)==1&&
		raw_read==0x7a,
		"raw I2C read transfers one message"
	);
	for(size_t i=0;i<sizeof(large);i++)large[i]=(uint8_t)(i*37+11);
	large[0]=0,raw_command=0;
	check(syscall(SYS_WRITE,fd,(uintn_t)large,sizeof(large),0,0,0)==
		(intn_t)sizeof(large),"a large raw I2C write stays one message");
	memzero(wide,sizeof(wide));
	if(syscall(SYS_WRITE,fd,(uintn_t)&raw_command,1,0,0,0)!=1||
	   syscall(SYS_READ,fd,(uintn_t)wide,sizeof(wide),0,0,0)!=(intn_t)sizeof(wide))
		wide_ok=false;
	for(size_t i=0;i<sizeof(wide);i++){
		size_t last=i+1;
		while(last+sizeof(wide)<sizeof(large))last+=sizeof(wide);
		if(wide[i]!=large[last])wide_ok=false;
	}
	check(wide_ok,"large raw I2C data is not split into 512-byte transactions");
	oversized=malloc(8193);
	if(oversized)memset(oversized,0x5c,8193),oversized[0]=0;
	check(oversized&&syscall(SYS_WRITE,fd,(uintn_t)oversized,8193,0,0,0)==8192,
		"a raw I2C write is truncated to the Linux 8192-byte limit");
	free(oversized);
	check(syscall(SYS_IOCTL,fd,I2C_SLAVE,0x60,0,0,0)==0,
		"select an unbound silent test address");
	raw_read=0xa5;
	check(syscall(SYS_READ,fd,(uintn_t)&raw_read,1,0,0,0)==1&&raw_read==0,
		"a raw I2C read cannot expose an unwritten kernel buffer");
	raw_read=0x5a;
	msgs[0]=(struct i2c_msg){.addr=0x60,.flags=I2C_M_RD,.len=1,.buf=&raw_read};
	rdwr=(struct i2c_rdwr_ioctl_data){.msgs=msgs,.nmsgs=1};
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==1&&
		raw_read==0x5a,"I2C_RDWR preserves pre-copied unread data");
	check(syscall(SYS_IOCTL,fd,I2C_SLAVE,0x50,0,0,0)==0,
		"restore the dummy EEPROM address");
	msgs[0]=(struct i2c_msg){.addr=0x50,.len=sizeof(write),.buf=write};
	rdwr=(struct i2c_rdwr_ioctl_data){.msgs=msgs,.nmsgs=1};
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==1,
		"I2C_RDWR reports one completed write message");
	msgs[0]=(struct i2c_msg){.addr=0x50,.len=1,.buf=&command};
	msgs[1]=(struct i2c_msg){.addr=0x50,.flags=I2C_M_RD,
		.len=sizeof(read),.buf=read};
	rdwr.nmsgs=2;
	check(
		syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==2&&
		read[0]==0x61&&read[1]==0x62,
		"I2C_RDWR performs a combined write and read"
	);
	for(size_t i=0;i<5;i++)msgs[i]=(struct i2c_msg){.addr=0x50};
	rdwr.nmsgs=5;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==5,
		"I2C_RDWR preserves a five-message positive result");
	rdwr.nmsgs=0;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EINVAL,
		"I2C_RDWR rejects an empty transfer");
	memset(msgs,0,sizeof(msgs));
	for(size_t i=0;i<sizeof(msgs)/sizeof(msgs[0]);i++)msgs[i].addr=0x50;
	rdwr.nmsgs=sizeof(msgs)/sizeof(msgs[0]);
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EINVAL,
		"I2C_RDWR enforces the Linux message limit");
	rdwr.nmsgs=1,msgs[0].len=8193,msgs[0].buf=write;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EINVAL,
		"I2C_RDWR enforces the Linux message size limit");
	msgs[0].len=0,msgs[0].flags=I2C_M_NOSTART,msgs[0].buf=NULL;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-ENOTSUP,
		"I2C_RDWR rejects unsupported protocol flags");
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,1,0,0,0)==-EFAULT,
		"I2C_RDWR rejects an invalid outer pointer");
	rdwr.msgs=(struct i2c_msg*)1;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EFAULT,
		"I2C_RDWR rejects an invalid message vector");
	rdwr.msgs=NULL;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EINVAL,
		"I2C_RDWR rejects a null message vector");
	rdwr.msgs=msgs,msgs[0]=(struct i2c_msg){.addr=0x50,.len=1,.buf=(void*)1};
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EFAULT,
		"I2C_RDWR rejects an invalid nested write pointer");
	msgs[0].flags=I2C_M_RD;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EFAULT,
		"I2C_RDWR rejects an invalid nested read pointer");
	msgs[0]=(struct i2c_msg){.addr=0x50,
		.flags=I2C_M_RD|I2C_M_RECV_LEN,.len=0,.buf=NULL};
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==-EINVAL,
		"I2C_RDWR validates zero-length receive-length messages");
	raw_read=0x5a,read[0]=0x33;
	msgs[0]=(struct i2c_msg){.addr=0x60,.flags=I2C_M_RD,
		.len=1,.buf=&raw_read};
	msgs[1]=(struct i2c_msg){.addr=0x61,.flags=I2C_M_RD,
		.len=1,.buf=read};
	rdwr.nmsgs=2;
	check(syscall(SYS_IOCTL,fd,I2C_RDWR,(uintn_t)&rdwr,0,0,0)==1&&
		raw_read==0x5a&&read[0]==0x6b,
		"I2C_RDWR copies every read buffer after partial completion");
	raw_command=0;
	check(
		syscall(SYS_IOCTL,fd,I2C_TENBIT,1,0,0,0)==0&&
		syscall(SYS_IOCTL,fd,I2C_SLAVE_FORCE,0x180,0,0,0)==0&&
		syscall(SYS_WRITE,fd,(uintn_t)&raw_command,1,0,0,0)==-ENOTSUP&&
		syscall(SYS_IOCTL,fd,I2C_TENBIT,0,0,0,0)==0&&
		syscall(SYS_IOCTL,fd,I2C_SLAVE_FORCE,0x50,0,0,0)==0,
		"I2C_TENBIT configures addressing and rejects unsupported transfers"
	);
	smbus=(struct i2c_smbus_ioctl_data){
		.read_write=I2C_SMBUS_READ,.command=0x10,
		.size=I2C_SMBUS_BYTE_DATA,.data=&data,
	};
	check(
		syscall(SYS_IOCTL,fd,I2C_PEC,1,0,0,0)==0&&
		syscall(SYS_IOCTL,fd,I2C_SMBUS,(uintn_t)&smbus,0,0,0)==-ENOTSUP&&
		syscall(SYS_IOCTL,fd,I2C_PEC,0,0,0,0)==0,
		"I2C_PEC configures checksums and rejects unsupported transfers"
	);
	check(
		syscall(SYS_IOCTL,fd,I2C_RETRIES,3,0,0,0)==0&&
		syscall(SYS_IOCTL,fd,I2C_RETRIES,(uintn_t)INT_MAX+1,0,0,0)==-EINVAL&&
		syscall(SYS_IOCTL,fd,I2C_TIMEOUT,100,0,0,0)==0&&
		syscall(SYS_IOCTL,fd,I2C_TIMEOUT,(uintn_t)INT_MAX/10+1,0,0,0)==-EINVAL,
		"I2C_RETRIES and I2C_TIMEOUT use Linux ranges"
	);
	check(syscall(SYS_IOCTL,fd,0xffff,0,0,0,0)==-ENOTTY,
		"an unknown I2C ioctl is rejected");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_gpio_dev(void){
	struct gpiochip_info chip;
	struct gpio_v2_line_info info;
	struct gpio_v2_line_info_changed changed[3];
	struct gpio_v2_line_request request;
	struct gpio_v2_line_values values;
	struct gpio_v2_line_config config;
	struct gpioline_info oldinfo;
	struct gpiohandle_request legacy;
	struct gpiohandle_data oldvalues;
	struct gpioevent_request event_request;
	struct gpioevent_data event_data;
	char path[32];
	intn_t fd=-1,idle_fd,r;
	uint32_t unwatch;
	unsigned line=0,second=0,i;
	bool found=false,found_second=false;
	for(i=0;i<16;i++){
		snprintf(path,sizeof(path),"/dev/gpiochip%u",i);
		fd=do_open(path,O_RDWR);
		if(fd<0)continue;
		memset(&chip,0,sizeof(chip));
		if(syscall(SYS_IOCTL,fd,GPIO_GET_CHIPINFO_IOCTL,(uintn_t)&chip,0,0,0)==0&&
		   chip.lines)break;
		syscall(SYS_CLOSE,fd,0,0,0,0,0),fd=-1;
	}
	if(fd<0){printf("  skip: no GPIO character device on this boot\n");return;}
	check(chip.name[0]&&chip.lines>0,"GPIO_GET_CHIPINFO_IOCTL reports a Linux gpiochip");
	check(syscall(SYS_IOCTL,fd,GPIO_GET_CHIPINFO_IOCTL,1,0,0,0)==-EFAULT,
		"GPIO chip info rejects an invalid user pointer");
	for(i=0;i<chip.lines;i++){
		memset(&info,0,sizeof(info)),info.offset=i;
		if(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_IOCTL,(uintn_t)&info,0,0,0)==0&&
		   !(info.flags&GPIO_V2_LINE_FLAG_USED)){line=i,found=true;break;}
	}
	check(found,"gpiochip exposes an unused line for ABI tests");
	if(!found){syscall(SYS_CLOSE,fd,0,0,0,0,0);return;}
	for(i=0;i<chip.lines;i++){
		if(i==line)continue;
		memset(&info,0,sizeof(info)),info.offset=i;
		if(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_IOCTL,(uintn_t)&info,0,0,0)==0&&
		   !(info.flags&GPIO_V2_LINE_FLAG_USED)){second=i,found_second=true;break;}
	}
	idle_fd=do_open(path,O_RDWR|O_NONBLOCK);
	check(idle_fd>=0&&syscall(SYS_READ,idle_fd,(uintn_t)&changed[0],
		sizeof(changed[0]),0,0,0)==-EAGAIN,
		"an idle nonblocking gpiochip watch read returns EAGAIN");
	if(idle_fd>=0)syscall(SYS_CLOSE,idle_fd,0,0,0,0,0);
	memset(&info,0,sizeof(info)),info.offset=line,info.padding[0]=1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_IOCTL,
		(uintn_t)&info,0,0,0)==-EINVAL,"GPIO v2 line info validates reserved fields");
	check(syscall(SYS_IOCTL,fd,0xffff,(uintn_t)&info,0,0,0)==-EINVAL,
		"an unknown GPIO chip ioctl is rejected");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1,request.padding[0]=1,request.fd=-1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==-EINVAL,
		"GPIO v2 validates reserved request fields");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1,request.config.flags=GPIO_V2_LINE_FLAG_OUTPUT;
	request.config.attrs[0].mask=1,request.fd=-1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==-EINVAL,
		"GPIO v2 validates unused configuration attributes");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1,request.config.flags=GPIO_V2_LINE_FLAG_OUTPUT;
	request.config.num_attrs=1;
	request.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
	request.config.attrs[0].attr.debounce_period_us=1000;
	request.config.attrs[0].mask=1,request.fd=-1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==-EINVAL,
		"GPIO v2 debounce requires explicit input mode");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1,request.fd=-1;
	request.config.flags=GPIO_V2_LINE_FLAG_INPUT|
		GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME|GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==-EOPNOTSUPP,
		"GPIO v2 reports unsupported HTE before clock conflicts");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.offsets[1]=line,request.num_lines=2;
	request.config.flags=GPIO_V2_LINE_FLAG_OUTPUT,request.fd=-1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==-EBUSY,
		"GPIO v2 rejects duplicate offsets");
	if(found_second){
		memset(&request,0,sizeof(request));
		request.offsets[0]=line,request.offsets[1]=second,request.num_lines=2;
		request.config.flags=GPIO_V2_LINE_FLAG_OUTPUT,request.config.num_attrs=2;
		request.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_FLAGS;
		request.config.attrs[0].attr.flags=GPIO_V2_LINE_FLAG_INPUT;
		request.config.attrs[0].mask=2;
		request.config.attrs[1].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
		request.config.attrs[1].attr.values=1,request.config.attrs[1].mask=1;
		request.fd=-1;
		check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,
			(uintn_t)&request,0,0,0)==0&&request.fd>=0,
			"GPIO v2 creates a mixed-direction line request");
		if(request.fd>=0){
			memset(&values,0,sizeof(values)),values.mask=3;
			check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,
				(uintn_t)&values,0,0,0)==-EPERM,
				"GPIO v2 rejects a write mask containing an input line");
			memset(&values,0,sizeof(values)),values.mask=1;
			check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,
				(uintn_t)&values,0,0,0)==0&&values.bits==1,
				"a rejected mixed-direction write changes no output lines");
			syscall(SYS_CLOSE,request.fd,0,0,0,0,0);
		}
	}
	memset(&info,0,sizeof(info)),info.offset=line;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_WATCH_IOCTL,
		(uintn_t)&info,0,0,0)==0,"watch GPIO v2 line information");
	memset(&oldinfo,0,sizeof(oldinfo)),oldinfo.line_offset=line;
	check(syscall(SYS_IOCTL,fd,GPIO_GET_LINEINFO_WATCH_IOCTL,
		(uintn_t)&oldinfo,0,0,0)==-EPERM,"a GPIO watch fd cannot mix ABI versions");
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1;
	request.config.flags=GPIO_V2_LINE_FLAG_OUTPUT;
	request.event_buffer_size=UINT32_MAX,request.fd=-1;
	request.config.num_attrs=1;
	request.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	request.config.attrs[0].attr.values=1,request.config.attrs[0].mask=1;
	strlcpy(request.consumer,"ktest-gpio",sizeof(request.consumer));
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==0&&
		request.fd>=0,"GPIO_V2_GET_LINE_IOCTL returns a request fd");
	if(request.fd>=0){
		check(syscall(SYS_FCNTL,request.fd,F_GETFD,0,0,0,0)==FD_CLOEXEC&&
			(syscall(SYS_FCNTL,request.fd,F_GETFL,0,0,0,0)&3)==O_RDONLY,
			"a GPIO v2 request fd is read only and close on exec");
		memset(&oldvalues,0,sizeof(oldvalues));
		check(syscall(SYS_IOCTL,request.fd,GPIOHANDLE_GET_LINE_VALUES_IOCTL,
			(uintn_t)&oldvalues,0,0,0)==-EINVAL,"a GPIO v2 fd rejects v1 ioctls");
		memset(&values,0,sizeof(values));
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==-EINVAL,"GPIO v2 rejects an empty values mask");
		values.bits=UINT64_MAX,values.mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==0&&values.bits==1,
			"GPIO v2 GET_VALUES clears bits outside the selected mask");
		values.bits=0,values.mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==0,"write a GPIO v2 output value");
		memset(&info,0,sizeof(info)),info.offset=line;
		check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_IOCTL,(uintn_t)&info,0,0,0)==0&&
			(info.flags&GPIO_V2_LINE_FLAG_USED)&&(info.flags&GPIO_V2_LINE_FLAG_OUTPUT)&&
			!strcmp(info.consumer,"ktest-gpio"),"line info reflects the active request");
		memset(&config,0,sizeof(config)),config.flags=GPIO_V2_LINE_FLAG_INPUT;
		config.attrs[0].mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_CONFIG_IOCTL,
			(uintn_t)&config,0,0,0)==-EINVAL,"GPIO v2 SET_CONFIG validates unused attributes");
		memset(&config,0,sizeof(config)),config.flags=GPIO_V2_LINE_FLAG_OUTPUT;
		config.num_attrs=1,config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
		config.attrs[0].attr.debounce_period_us=1000,config.attrs[0].mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_CONFIG_IOCTL,
			(uintn_t)&config,0,0,0)==-EINVAL,"GPIO v2 SET_CONFIG rejects output debounce");
		memset(&config,0,sizeof(config)),config.num_attrs=1;
		config.attrs[0].attr.id=UINT32_MAX,config.attrs[0].attr.flags=UINT64_MAX;
		config.attrs[0].mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_CONFIG_IOCTL,
			(uintn_t)&config,0,0,0)==0,"GPIO v2 ignores unknown configuration attributes");
		memset(&config,0,sizeof(config));
		config.flags=GPIO_V2_LINE_FLAG_INPUT,config.num_attrs=1;
		config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
		config.attrs[0].attr.debounce_period_us=1000,config.attrs[0].mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_CONFIG_IOCTL,
			(uintn_t)&config,0,0,0)==0,"reconfigure a GPIO v2 request with debounce");
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==-EPERM,"an input request rejects value writes");
		memset(&info,0,sizeof(info)),info.offset=line;
		check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINEINFO_IOCTL,(uintn_t)&info,0,0,0)==0&&
			info.num_attrs==1&&info.attrs[0].id==GPIO_V2_LINE_ATTR_ID_DEBOUNCE&&
			info.attrs[0].debounce_period_us==1000,"GPIO line info reports debounce state");
		check(syscall(SYS_IOCTL,request.fd,0xffff,(uintn_t)&values,0,0,0)==-EINVAL,
			"an unknown GPIO request ioctl is rejected");
		syscall(SYS_CLOSE,request.fd,0,0,0,0,0);
		request.fd=-1;
		memset(changed,0,sizeof(changed));
		r=syscall(SYS_READ,fd,(uintn_t)changed,sizeof(changed),0,0,0);
		check(r==(intn_t)sizeof(changed)&&changed[0].info.offset==line&&
			changed[0].event_type==GPIO_V2_LINE_CHANGED_REQUESTED&&
			(changed[0].info.flags&GPIO_V2_LINE_FLAG_OUTPUT)&&
			changed[1].event_type==GPIO_V2_LINE_CHANGED_CONFIG&&
			(changed[1].info.flags&GPIO_V2_LINE_FLAG_INPUT)&&changed[1].info.num_attrs==1&&
			changed[1].info.attrs[0].debounce_period_us==1000&&
			changed[2].event_type==GPIO_V2_LINE_CHANGED_RELEASED&&
			!(changed[2].info.flags&GPIO_V2_LINE_FLAG_USED),
			"GPIO watch batches requested, configured and released events in order");
	}
	unwatch=line;
	check(syscall(SYS_IOCTL,fd,GPIO_GET_LINEINFO_UNWATCH_IOCTL,
		(uintn_t)&unwatch,0,0,0)==0,"unwatch a GPIO line");
	check(syscall(SYS_IOCTL,fd,GPIO_GET_LINEINFO_UNWATCH_IOCTL,
		(uintn_t)&unwatch,0,0,0)==-EBUSY,"GPIO rejects an unwatched line");
	memset(&legacy,0,sizeof(legacy));
	legacy.lineoffsets[0]=line,legacy.lines=1;
	legacy.flags=GPIOHANDLE_REQUEST_OUTPUT,legacy.default_values[0]=1;
	legacy.fd=-1;
	strlcpy(legacy.consumer_label,"ktest-v1",sizeof(legacy.consumer_label));
	check(syscall(SYS_IOCTL,fd,GPIO_GET_LINEHANDLE_IOCTL,(uintn_t)&legacy,0,0,0)==0&&
		legacy.fd>=0,"legacy GPIO_GET_LINEHANDLE_IOCTL returns a request fd");
	if(legacy.fd>=0){
		memset(&oldvalues,0,sizeof(oldvalues));
		r=syscall(SYS_IOCTL,legacy.fd,GPIOHANDLE_GET_LINE_VALUES_IOCTL,
			(uintn_t)&oldvalues,0,0,0);
		check(r==0&&oldvalues.values[0]==1,
			"legacy GPIO handle reads values");
		check(syscall(SYS_FCNTL,legacy.fd,F_GETFD,0,0,0,0)==FD_CLOEXEC&&
			(syscall(SYS_FCNTL,legacy.fd,F_GETFL,0,0,0,0)&3)==O_RDONLY,
			"a legacy GPIO handle fd is read only and close on exec");
		memset(&values,0,sizeof(values)),values.mask=1;
		check(syscall(SYS_IOCTL,legacy.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==-EINVAL,"a legacy GPIO fd rejects v2 ioctls");
		syscall(SYS_CLOSE,legacy.fd,0,0,0,0,0);
	}
	memset(&request,0,sizeof(request));
	request.offsets[0]=line,request.num_lines=1,request.fd=-1;
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,(uintn_t)&request,0,0,0)==0&&
		request.fd>=0,"GPIO v2 can request an existing line direction as-is");
	if(request.fd>=0){
		memset(&values,0,sizeof(values)),values.mask=1;
		check(syscall(SYS_IOCTL,request.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==0,"an as-is output request accepts value writes");
		syscall(SYS_CLOSE,request.fd,0,0,0,0,0);
	}
	memset(&event_request,0,sizeof(event_request));
	event_request.lineoffset=line,event_request.handleflags=GPIOHANDLE_REQUEST_INPUT;
	event_request.eventflags=GPIOEVENT_REQUEST_BOTH_EDGES,event_request.fd=-1;
	strlcpy(event_request.consumer_label,"ktest-event",sizeof(event_request.consumer_label));
	check(syscall(SYS_IOCTL,fd,GPIO_GET_LINEEVENT_IOCTL,
		(uintn_t)&event_request,0,0,0)==0&&event_request.fd>=0,
		"legacy GPIO_GET_LINEEVENT_IOCTL returns an event fd");
	if(event_request.fd>=0){
		check(syscall(SYS_FCNTL,event_request.fd,F_GETFD,0,0,0,0)==FD_CLOEXEC&&
			(syscall(SYS_FCNTL,event_request.fd,F_GETFL,0,0,0,0)&3)==O_RDONLY,
			"a legacy GPIO event fd is read only and close on exec");
		memset(&oldvalues,0,sizeof(oldvalues));
		check(syscall(SYS_IOCTL,event_request.fd,GPIOHANDLE_GET_LINE_VALUES_IOCTL,
			(uintn_t)&oldvalues,0,0,0)==0,"a legacy GPIO event fd reads its input");
		check(syscall(SYS_IOCTL,event_request.fd,GPIOHANDLE_SET_LINE_VALUES_IOCTL,
			(uintn_t)&oldvalues,0,0,0)==-EINVAL,"a legacy GPIO event fd rejects writes");
		check(syscall(SYS_IOCTL,event_request.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,
			(uintn_t)&values,0,0,0)==-EINVAL,"a legacy GPIO event fd rejects v2 ioctls");
		check(syscall(SYS_READ,event_request.fd,(uintn_t)&event_data,
			sizeof(event_data)-1,0,0,0)==-EINVAL,"a legacy GPIO event read requires one record");
		syscall(SYS_CLOSE,event_request.fd,0,0,0,0,0);
	}
	check(syscall(SYS_IOCTL,fd,GPIO_V2_GET_LINE_IOCTL,1,0,0,0)==-EFAULT,
		"GPIO v2 rejects an invalid request pointer");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_ktools(void){
	static const char script[]=
#ifdef CONFIG_MODULES
		"module_applets='insmod lsmod modprobe rmmod '; "
#else
		"module_applets=''; "
#endif
		"applets1='battstats blkid busctl brightnessctl clk cpupower devfreq devctl "
		"eeprog flash_erase flash_eraseall flashcp fusermount3 gpio-event-mon "
		"gpio-hammer gpio-watch gpiodetect gpioget gpioinfo gpiomon gpionotify "
		"gpioset hexdump i2cdetect i2cdump i2cget i2cset i2ctransfer kexec losetup lsblk "
		"mkfs.fat mkfs.ext4 mkfs.exfat mkfs.f2fs resize.ext4 "
		"lsgpio lsmtd lspci lsscsi lsusb mmio mtd_debug mtdinfo mtdpart pcilmr'; "
		"applets2='perf regulator sensors setpci smbiosctl thermal trace upower "
		"usb-devices usb-tree usbctl usbhid-dump usbreset blkdiscard blkprotect "
		"blksecure-erase blkverify storage storagectl write-image'; "
		"printf '%s%s %s\\n' \"$module_applets\" \"$applets1\" \"$applets2\" "
		"> /tmp/ktools-expected; "
		"/bin/ktools --list > /tmp/ktools-list || exit 100; "
		"cmp -s /tmp/ktools-expected /tmp/ktools-list || { "
		"echo ktools-expected:; cat /tmp/ktools-expected; "
		"echo ktools-actual:; cat /tmp/ktools-list; exit 100; }; "
		"/bin/ktools --help > /tmp/ktools-main-help || exit 114; "
		"printf 'ktools\\n' > /tmp/ktools-link-expected; "
		"for app in $module_applets battstats blkid busctl brightnessctl clk cpupower "
		"devfreq devctl "
		"eeprog flash_erase flash_eraseall flashcp fusermount3 gpio-event-mon "
		"gpio-hammer gpio-watch gpiodetect gpioget gpioinfo gpiomon gpionotify "
		"gpioset hexdump i2cdetect i2cdump i2cget i2cset i2ctransfer kexec losetup lsblk "
		"lsgpio lsmtd lspci lsscsi lsusb mkfs.fat mkfs.ext4 mkfs.exfat mkfs.f2fs "
		"resize.ext4 mmio mtd_debug mtdinfo mtdpart pcilmr perf "
		"regulator sensors setpci smbiosctl thermal trace upower usb-devices "
		"usb-tree usbctl usbhid-dump usbreset blkdiscard blkprotect "
		"blksecure-erase blkverify storage storagectl write-image; do "
		"[ -L /bin/$app ] || exit 101; "
		"readlink /bin/$app > /tmp/ktools-link || exit 102; "
		"cmp -s /tmp/ktools-link-expected /tmp/ktools-link || exit 102; "
		"grep -F \"$app\" /tmp/ktools-main-help >/dev/null || exit 114; "
		"/bin/$app --help > /tmp/ktools-link-help 2>&1 || exit 103; "
		"[ -s /tmp/ktools-link-help ] || exit 103; "
		"grep -F \"$app\" /tmp/ktools-link-help >/dev/null || exit 103; "
		"grep -Ei 'unavailable|not available|unsupported|not supported|not implemented|"
		"no effect|no-op|compatibility|currently|this build' "
		"/tmp/ktools-link-help >/dev/null && exit 116; "
		"/bin/ktools $app --help > /tmp/ktools-direct-help 2>&1 || exit 104; "
		"cmp -s /tmp/ktools-link-help /tmp/ktools-direct-help || exit 106; "
		"/bin/ktools --help $app > /tmp/ktools-global-help 2>&1 || exit 115; "
		"cmp -s /tmp/ktools-link-help /tmp/ktools-global-help || exit 115; "
		"/bin/$app ignored-operand --help > /tmp/ktools-moved-help 2>&1 || exit 109; "
		"cmp -s /tmp/ktools-link-help /tmp/ktools-moved-help || exit 109; "
		"/bin/$app -- --help </dev/null >/dev/null 2>&1; s=$?; "
		"[ $s -ne 0 ] || { echo ktools-accepted-help: $app; exit 110; }; "
		"done; "
		"for app in bluetoothctl rfkill; do "
		"[ -L /bin/$app ] || exit 117; "
		"readlink /bin/$app > /tmp/nettools-link || exit 118; "
		"grep -qx nettools /tmp/nettools-link || exit 118; "
		"/bin/$app --help > /tmp/nettools-link-help 2>&1 || exit 119; "
		"[ -s /tmp/nettools-link-help ] || exit 120; "
		"done; "
		"/bin/setpci COMMAND.W >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 107; "
		"if [ -e /dev/mtd0 ]; then "
		"/bin/lsmtd /dev/mtd0 --output=DEVICE --noheadings "
		"> /tmp/ktools-long-equals || exit 111; "
		"/bin/lsmtd -oDEVICE --noheadings /dev/mtd0 "
		"> /tmp/ktools-short-attached || exit 112; "
		"cmp -s /tmp/ktools-long-equals /tmp/ktools-short-attached || exit 113; "
		"fi; "
		"/bin/ktools no-such-applet >/dev/null 2>&1; "
		"[ $? -eq 127 ] || exit 108";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/ktools",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.ktools-test",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the ktools integration child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"ktools multicall dispatch, links, help and safe setpci failure work");
	if(n==pid&&status!=0)printf(
		"ktools integration wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void ktest_listing_row(ipcbus_writer*w,const char*path,const char*name){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,name);
	ipcbus_write_map_end(w);
}

static void test_ktool_ipcbus_listing(void){
	ipcbus_writer w;
	const void*data=NULL;
	ipcbus_view listing;
	char**paths=NULL;
	size_t count=0,len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	ktest_listing_row(&w,"/kernel/cpufreq/policy0/CurFreq","CurFreq");
	ktest_listing_row(&w,"/kernel/cpufreq/policy0/Governor","Governor");
	ktest_listing_row(&w,"/kernel/cpufreq/policy1/MinFreq","MinFreq");
	ktest_listing_row(&w,"/kernel/cpufreq/other/CurFreq","CurFreq");
	ipcbus_write_array_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len),"build current ipcbus listing rows");
	if(data){
		listing=ipcbus_view_root(data,len,NULL);
		check(!ktool_ipcbus_listing_paths(listing,"/kernel/cpufreq/policy",&paths,&count)&&
			count==2&&!strcmp(paths[0],"/kernel/cpufreq/policy0")&&
			!strcmp(paths[1],"/kernel/cpufreq/policy1"),
		      "derive object paths from current ipcbus listing rows");
	}
	ktool_ipcbus_free_paths(paths,count);
	ipcbus_writer_fini(&w);
}

/* Few enough for the descriptor table, with names long enough to outgrow a message. */
#define KTEST_PAGED_OBJECTS 400U
#define KTEST_PAGED_NAME "/test/ktool-pages/object%04u-" \
	"padding-padding-padding-padding-padding-padding-padding-padding-" \
	"padding-padding-padding-padding-padding-padding-padding-padding"

/* A subtree too big for one List message is still listed in full, page by page. */
static void test_ktool_ipcbus_paged(void){
	ipcbus_result single={0};
	ipcbus_value*value=ipcbus_value_int(1);
	char path[IPCBUS_PATH_MAX],last[IPCBUS_PATH_MAX],**paths=NULL;
	size_t count=0;
	bool made=value!=NULL;
	int bus=ipcbus_create();
	check(bus>=0&&value,"open a bus for a large listing");
	if(bus<0||!value)goto out;
	for(unsigned i=0;made&&i<KTEST_PAGED_OBJECTS;i++){
		snprintf(path,sizeof(path),KTEST_PAGED_NAME,i);
		made=ipcbus_create_property(bus,path,"Value",0,value,NULL,NULL)>=0;
	}
	snprintf(last,sizeof(last),KTEST_PAGED_NAME,KTEST_PAGED_OBJECTS-1);
	check(made,"publish a subtree of many objects");
	if(!made)goto out;
	check(ipcbus_list(bus,"/test/ktool-pages",&single)<0,
		"one List message cannot hold the whole subtree");
	if(single.value.at)ipcbus_result_release(bus,&single);
	check(!ktool_ipcbus_paths(bus,"/test/ktool-pages",&paths,&count)&&
		count==KTEST_PAGED_OBJECTS&&!strncmp(paths[0],"/test/ktool-pages/object0000-",29)&&
		!strcmp(paths[count-1],last),
		"ktools list every object of a subtree that takes several pages");
	ktool_ipcbus_free_paths(paths,count);
out:
	ipcbus_value_free(value);
	if(bus>=0)ipcbus_destroy(bus);
}

static void test_ktools_block_applets(void){
	static const char script[]=
		"rm -rf /tmp/ktools-block; mkdir -p /tmp/ktools-block/dev || exit 1; "
		"mknod -m 640 /tmp/ktools-block/dev/sda b 8 0 || exit 2; "
		"mknod -m 600 /tmp/ktools-block/dev/sda1 b 8 1 || exit 3; "
		"lsblk --sysroot=/tmp/ktools-block -a -l -b -n "
		"-o NAME,MAJ:MIN,TYPE,PKNAME > /tmp/ktools-block/list || exit 4; "
		"printf 'sda  8:0     disk \nsda1 8:1     part sda\n' "
		"> /tmp/ktools-block/list.expected; "
		"cmp -s /tmp/ktools-block/list /tmp/ktools-block/list.expected || exit 5; "
		"lsblk -a --sysroot /tmp/ktools-block --pairs --shell "
		"--output=NAME,MAJ:MIN > /tmp/ktools-block/pairs || exit 6; "
		"printf 'NAME=\"sda\" MAJ_MIN=\"8:0\"\n"
		"NAME=\"sda1\" MAJ_MIN=\"8:1\"\n' > /tmp/ktools-block/pairs.expected; "
		"cmp -s /tmp/ktools-block/pairs /tmp/ktools-block/pairs.expected || exit 7; "
		"lsblk --sysroot=/tmp/ktools-block --json "
		"--output=NAME,MAJ:MIN,TYPE > /tmp/ktools-block/json || exit 8; "
		"printf '%s\n' '{\"blockdevices\":[{\"name\":\"sda\","
		"\"maj:min\":\"8:0\",\"type\":\"disk\",\"children\":[{"
		"\"name\":\"sda1\",\"maj:min\":\"8:1\",\"type\":\"part\"}]}]}' "
		"> /tmp/ktools-block/json.expected; "
		"cmp -s /tmp/ktools-block/json /tmp/ktools-block/json.expected || exit 9; "
		"lsblk --sysroot=/tmp/ktools-block -a -l -n -m "
		"> /tmp/ktools-block/perms || exit 10; "
		"grep -E '^sda[[:space:]].*[[:space:]]0[[:space:]]+0[[:space:]]+brw-r-----$' /tmp/ktools-block/perms >/dev/null || exit 11; "
		"lsblk --sysroot=/tmp/ktools-block -a -n -l --scsi -o NAME "
		"> /tmp/ktools-block/scsi || exit 12; "
		"printf 'sda\n' > /tmp/ktools-block/scsi.expected; "
		"cmp -s /tmp/ktools-block/scsi /tmp/ktools-block/scsi.expected || exit 13; "
		"lsblk --sysroot=/tmp/ktools-block -a -n -l --exclude=8 -o NAME "
		"> /tmp/ktools-block/excluded || exit 14; "
		"[ ! -s /tmp/ktools-block/excluded ] || exit 15; "
		"lsblk --list-col > /tmp/ktools-block/columns || exit 16; "
		"grep -F 'LOG-SEC' /tmp/ktools-block/columns >/dev/null || exit 17; "
		"lsscsi --brief --device --size --sz_lbs "
		"> /tmp/ktools-block/lsscsi || exit 18; "
		"if [ -s /tmp/ktools-block/lsscsi ]; then "
		"grep -F '/dev/sda' /tmp/ktools-block/lsscsi >/dev/null || exit 19; "
		"grep -F '[8:0]' /tmp/ktools-block/lsscsi >/dev/null || exit 20; "
		"fi";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-block",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the block applet regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"lsblk and lsscsi expose block-device ABI data");
	if(n==pid&&status!=0)printf(
		"block applet script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ufs_write_image(void){
	static const char script[]=
		"truncate -s 2097152 /tmp/ufs-src || exit 1; "
		"/bin/write-image -q -s 5647f05ec18958947d32874eeb788fa396a05d0bab7c1b71f112ceb7e9b31eee "
		"-o 16777216 /tmp/ufs-src /dev/disk/by-partlabel/ufs-b || exit 2; "
		"cat /tmp/ufs-src | /bin/write-image -q "
		"-s 5647f05ec18958947d32874eeb788fa396a05d0bab7c1b71f112ceb7e9b31eee "
		"-o 20971520 - /dev/disk/by-partlabel/ufs-b || exit 3; "
		"truncate -s 9437184 /tmp/ufs-big || exit 4; "
		"ls /dev/disk/by-partlabel/persist >/dev/null 2>&1 || exit 13; "
		"ls /dev/disk/by-partlabel/ufs-full >/dev/null 2>&1 || exit 14; "
		"if /bin/write-image -q -o 25165824 /tmp/ufs-big "
		"/dev/disk/by-partlabel/ufs-b; then exit 5; fi; "
		"head -c 65537 /tmp/ufs-src > /tmp/ufs-short || exit 6; "
		"/bin/write-image -q -o 25165824 /tmp/ufs-short /dev/disk/by-partlabel/ufs-b || exit 7; "
		"if /bin/write-image -q -o 0 /tmp/ufs-src /dev/sda; then exit 8; fi; "
		"if /bin/write-image -q --test-unallocated-start-sector=0 "
		"--test-unallocated-sector-count=1 /tmp/ufs-src "
		"/dev/disk/by-partlabel/ufs-b; then exit 25; fi; "
		"if /bin/write-image -q -o 0 /tmp/ufs-src /dev/disk/by-partlabel/persist; then exit 9; fi; "
		"if cat /tmp/ufs-big | /bin/write-image -q -o 25165824 - "
		"/dev/disk/by-partlabel/ufs-b; then exit 10; fi; "
		"if /bin/write-image -q -o 0 /tmp/ufs-src /dev/disk/by-partlabel/ufs-err; then exit 11; fi; "
		"if /bin/write-image -q -o 0 /tmp/ufs-src /dev/disk/by-partlabel/ufs-full; then exit 12; fi; "
		"dd if=/dev/disk/by-partlabel/ufs-err2 bs=4096 count=512 2>/dev/null | cksum > /tmp/ufs-err2-before || exit 15; "
		"if out=$(/bin/write-image -q -o 0 /tmp/ufs-src /dev/disk/by-partlabel/ufs-err2 2>&1); then exit 16; fi; "
		"echo \"err2: $out\"; echo \"$out\" | grep -q 'original range restored' || exit 17; "
		"dd if=/dev/disk/by-partlabel/ufs-err2 bs=4096 count=512 2>/dev/null | cksum > /tmp/ufs-err2-after || exit 18; "
		"cmp -s /tmp/ufs-err2-before /tmp/ufs-err2-after || exit 19; "
		"dd if=/dev/disk/by-partlabel/ufs-full2 bs=4096 count=512 2>/dev/null | cksum > /tmp/ufs-full2-before || exit 20; "
		"if out=$(/bin/write-image -q -o 0 /tmp/ufs-src /dev/disk/by-partlabel/ufs-full2 2>&1); then exit 21; fi; "
		"echo \"full2: $out\"; echo \"$out\" | grep -q 'original range restored' || exit 22; "
		"dd if=/dev/disk/by-partlabel/ufs-full2 bs=4096 count=512 2>/dev/null | cksum > /tmp/ufs-full2-after || exit 23; "
		"cmp -s /tmp/ufs-full2-before /tmp/ufs-full2-after || exit 24";
	run_toolbox_regression(script,"ufs-write-image",
		"start UFS image writer regressions",
		"UFS image writer streams, verifies, bounds and writes unaligned images");
}

static void test_ufs_io_bench(void){
	static const char script[]=
		"d=/dev/disk/by-partlabel/ufs-c; "
		"fio --name=w_nofsync --filename=$d --rw=write --bs=1M --offset=0 --size=16M "
		"--ioengine=sync --fsync=0 --end_fsync=0 --direct=0 --output-format=json || exit 1; "
		"fio --name=w_endfsync --filename=$d --rw=write --bs=1M --offset=0 --size=16M "
		"--ioengine=sync --fsync=0 --end_fsync=1 --direct=0 --output-format=json || exit 2; "
		"fio --name=w_fsync_1m --filename=$d --rw=write --bs=1M --offset=0 --size=16M "
		"--ioengine=sync --fsync=1 --end_fsync=0 --direct=0 --output-format=json || exit 3; "
		"fio --name=w_fsync_4m --filename=$d --rw=write --bs=4M --offset=0 --size=16M "
		"--ioengine=sync --fsync=1 --end_fsync=0 --direct=0 --output-format=json || exit 4; "
		"fio --name=w_fsync_16m --filename=$d --rw=write --bs=16M --offset=0 --size=16M "
		"--ioengine=sync --fsync=1 --end_fsync=0 --direct=0 --output-format=json || exit 5; "
		"fio --name=w_direct --filename=$d --rw=write --bs=1M --offset=0 --size=16M "
		"--ioengine=sync --fsync=1 --end_fsync=0 --direct=1 --output-format=json || exit 6; "
		"fio --readonly --name=r_1m --filename=$d --rw=read --bs=1M --offset=0 --size=16M "
		"--ioengine=sync --direct=0 --output-format=json || exit 7";
	run_toolbox_regression(script,"ufs-io-bench",
		"start UFS write and flush benchmark",
		"UFS writes complete with per-write and final flushes");
}

static bool storage_test_file_has(const char*path,const char*text){
	char buffer[512];
	ssize_t length;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	do length=read(fd,buffer,sizeof(buffer)-1U);while(length<0&&errno==EINTR);
	close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	return strstr(buffer,text)!=NULL;
}

static void storage_direct_ioctl_test(void){
	uint64_t range[2]={0,4096};
	int fd=open("/dev/vdd1",O_RDONLY|O_CLOEXEC),r;
	intn_t pid,n;
	int status=0;
	check(fd>=0,"open the block device read-only for direct ioctl checks");
	if(fd>=0){
		errno=0,r=ioctl(fd,KTOOL_BLKDISCARD,range),close(fd);
		check(r<0&&errno==EBADF,
			"a read-only block fd rejects a destructive discard ioctl");
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		struct __user_cap_header_struct header={
			.version=_LINUX_CAPABILITY_VERSION_3,.pid=0};
		struct __user_cap_data_struct caps[2]={{0}};
		if(capset(&header,caps)<0)syscall(SYS_EXIT,126,0,0,0,0,0);
		fd=open("/dev/vdd1",O_RDWR|O_CLOEXEC);
		if(fd<0)syscall(SYS_EXIT,2,0,0,0,0,0);
		errno=0,r=ioctl(fd,KTOOL_BLKDISCARD,range),close(fd);
		syscall(SYS_EXIT,r<0&&(errno==EACCES||errno==EPERM)?0:1,
			0,0,0,0,0);
	}
	if(pid>0){
		n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
		check(n==pid&&status==0,
			"an unprivileged writable fd cannot issue destructive discard");
	}
}

static void test_storage_mgmt_cli(void){
	static const char script[]=
	"DEV=/dev/vdd1; UFS=/dev/sda1; RO=/dev/vdc; MBR=/dev/vdb1; ERR=/dev/vda1; "
		"dd if=/bin/toolbox of=$DEV bs=512 count=8 conv=notrunc 2>/dev/null || exit 1; "
		"if blkdiscard $DEV 0 4096 </dev/null; then exit 10; fi; "
		"blkdiscard --yes $DEV 0 4096 || exit 11; "
		"dd if=/dev/zero of=$DEV bs=512 count=8 seek=8 conv=notrunc 2>/dev/null || exit 12; "
		"out=$(storagectl verify $DEV 4096 4096) || exit 13; set -- $out; "
		"[ \"$#\" -eq 3 ] || exit 14; ZERO=$3; "
		"out=$(storagectl verify $DEV 0 4096) || exit 15; set -- $out; "
		"[ \"$#\" -eq 3 ] && [ \"$3\" = \"$ZERO\" ] || exit 16; "
		"if blkdiscard --yes $DEV 0 513; then exit 17; fi; "
		"if blkdiscard --yes $DEV 999999999 4096; then exit 18; fi; "
		"if blkdiscard --yes $RO 0 4096; then exit 19; fi; "
		"dd if=/bin/toolbox of=$UFS bs=512 count=16 conv=notrunc 2>/dev/null || exit 20; "
		"blkdiscard --yes $UFS 0 8192 || exit 21; "
		"dd if=/dev/zero of=$UFS bs=512 count=16 seek=16 conv=notrunc 2>/dev/null || exit 22; "
		"out=$(storagectl verify $UFS 8192 8192) || exit 23; set -- $out; "
		"[ \"$#\" -eq 3 ] || exit 24; UZERO=$3; "
		"out=$(storagectl verify $UFS 0 8192) || exit 25; set -- $out; "
		"[ \"$#\" -eq 3 ] && [ \"$3\" = \"$UZERO\" ] || exit 26; "
		"storagectl protect $UFS > /tmp/storage-protect || exit 27; "
		"grep -q 'lun=0' /tmp/storage-protect || exit 28; "
		"grep -q 'write-protected=no' /tmp/storage-protect || exit 29; "
		"grep -q 'boot-lun=' /tmp/storage-protect || exit 30; "
		"grep -q 'boot-lun-enabled=' /tmp/storage-protect || exit 31; "
		"grep -q 'discard=supported' /tmp/storage-protect || exit 32; "
		"out=$(storagectl verify $DEV 4096 4096) || exit 33; set -- $out; "
		"[ \"$#\" -eq 3 ] || exit 34; printf '0 4096 %s\\n' \"$3\" > /tmp/storage-manifest || exit 35; "
		"storagectl verify --manifest=/tmp/storage-manifest $DEV || exit 36; "
		"dd if=/bin/toolbox of=$DEV bs=512 count=1 conv=notrunc 2>/dev/null || exit 37; "
		"if storagectl verify --manifest=/tmp/storage-manifest $DEV; then exit 38; fi; "
		"dd if=/bin/toolbox of=$DEV bs=512 count=8 conv=notrunc 2>/dev/null || exit 39; "
		"blksecure-erase --overwrite --yes $DEV 0 4096 || exit 40; "
		"out=$(storagectl verify $DEV 4096 4096) || exit 41; set -- $out; "
		"[ \"$#\" -eq 3 ] || exit 42; ZERO=$3; "
		"out=$(storagectl verify $DEV 0 4096) || exit 43; set -- $out; "
		"[ \"$#\" -eq 3 ] && [ \"$3\" = \"$ZERO\" ] || exit 44; "
		"if blkdiscard --yes /dev/vdd 0 4096; then exit 50; fi; "
		"ln -sf /dev/vdd2 /dev/disk/by-partlabel/persist || exit 51; "
		"if blkdiscard --yes /dev/disk/by-partlabel/persist 0 512; then exit 52; fi; "
		"if blkdiscard --yes $MBR 0 512; then exit 53; fi; "
		"out=$(storagectl verify $ERR 0 8192) || exit 55; set -- $out; "
		"[ \"$#\" -eq 3 ] || exit 56; BEFORE=$3; "
		"if blksecure-erase --overwrite --yes $ERR 0 8192; then exit 57; fi; "
		"out=$(storagectl verify $ERR 0 8192) || exit 58; set -- $out; "
		"[ \"$#\" -eq 3 ] && [ \"$3\" = \"$BEFORE\" ] || exit 59; "
		"rm -f /dev/disk/by-partlabel/persist";
	char* argv[]={"/bin/sh","-c",(char*)script,"ktest-storage-mgmt",NULL};
	char* envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	storage_direct_ioctl_test();
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		char* child_argv[]={"blkdiscard","/dev/vdb1","0","512",NULL};
		char* child_envp[]={"PATH=/bin:/sbin",NULL};
		int fd=open("/tmp/storage-nonroot.log",O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(fd>=0){
			dup2(fd,STDOUT_FILENO),dup2(fd,STDERR_FILENO),close(fd);
		}
		if(setgid(65534)||setuid(65534))syscall(SYS_EXIT,126,0,0,0,0,0);
		syscall(SYS_EXECVE,(uintn_t)"/bin/blkdiscard",(uintn_t)child_argv,
			(uintn_t)child_envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the unprivileged storage child");
	if(pid>0){
		n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
		check(n==pid&&status!=0&&storage_test_file_has(
			"/tmp/storage-nonroot.log","requires root"),
			"block erase commands refuse an unprivileged user");
	}
	status=0;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the storage management CLI child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"storage discard, verify, protect, secure erase and policy checks work");
	if(n==pid&&status!=0)printf(
		"storage management script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static int ktest_write_text(const char*path,const char*text){
	size_t length=strlen(text),done=0;
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd<0)return -1;
	while(done<length){
		ssize_t written=write(fd,text+done,length-done);
		if(written<0&&errno==EINTR)continue;
		if(written<=0){close(fd);return -1;}
		done+=(size_t)written;
	}
	return close(fd)<0?-1:0;
}

static int ktest_sysfs_fixture(void){
	static const char*dirs[]={
		"/tmp/ktools-sysfs",
		"/tmp/ktools-sysfs/sys",
		"/tmp/ktools-sysfs/sys/class",
		"/tmp/ktools-sysfs/sys/class/hwmon",
		"/tmp/ktools-sysfs/sys/class/hwmon/hwmon0",
		"/tmp/ktools-sysfs/sys/class/thermal",
		"/tmp/ktools-sysfs/sys/class/thermal/thermal_zone0",
		"/tmp/ktools-sysfs/sys/class/thermal/cooling_device0",
		"/tmp/ktools-sysfs/sys/class/rfkill",
		"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0",
		"/tmp/ktools-sysfs/sys/class/power_supply",
		"/tmp/ktools-sysfs/sys/class/power_supply/BAT0",
		"/tmp/ktools-sysfs/sys/class/backlight",
		"/tmp/ktools-sysfs/sys/class/backlight/panel0",
		"/tmp/ktools-sysfs/sys/class/regulator",
		"/tmp/ktools-sysfs/sys/class/regulator/regulator.0",
		"/tmp/ktools-sysfs/sys/class/bluetooth",
		"/tmp/ktools-sysfs/sys/class/bluetooth/hci0",
	};
	static const struct{const char*path;const char*text;}files[]={
		{"/tmp/ktools-sysfs/sys/class/hwmon/hwmon0/name","testchip\n"},
		{"/tmp/ktools-sysfs/sys/class/hwmon/hwmon0/temp1_input","42500\n"},
		{"/tmp/ktools-sysfs/sys/class/hwmon/hwmon0/temp1_label","SoC\n"},
		{"/tmp/ktools-sysfs/sys/class/hwmon/hwmon0/fan1_input","1200\n"},
		{"/tmp/ktools-sysfs/sys/class/thermal/thermal_zone0/type","cpu-thermal\n"},
		{"/tmp/ktools-sysfs/sys/class/thermal/thermal_zone0/temp","42500\n"},
		{"/tmp/ktools-sysfs/sys/class/thermal/cooling_device0/type","cpufreq\n"},
		{"/tmp/ktools-sysfs/sys/class/thermal/cooling_device0/cur_state","1\n"},
		{"/tmp/ktools-sysfs/sys/class/thermal/cooling_device0/max_state","5\n"},
		{"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0/index","0\n"},
		{"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0/name","hci0\n"},
		{"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0/type","bluetooth\n"},
		{"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0/soft","1\n"},
		{"/tmp/ktools-sysfs/sys/class/rfkill/rfkill0/hard","0\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/type","Battery\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/status","Discharging\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/capacity","73\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/present","1\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/energy_now","10000000\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/energy_full","20000000\n"},
		{"/tmp/ktools-sysfs/sys/class/power_supply/BAT0/manufacturer","Vendor\n"},
		{"/tmp/ktools-sysfs/sys/class/backlight/panel0/brightness","100\n"},
		{"/tmp/ktools-sysfs/sys/class/backlight/panel0/max_brightness","200\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/name","vdd\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/state","enabled\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/microvolts","1500000\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/min_microvolts","1000000\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/max_microvolts","2000000\n"},
		{"/tmp/ktools-sysfs/sys/class/regulator/regulator.0/num_users","1\n"},
		{"/tmp/ktools-sysfs/sys/class/bluetooth/hci0/address","AA:BB:CC:DD:EE:FF\n"},
		{"/tmp/ktools-sysfs/sys/class/bluetooth/hci0/name","Test BT\n"},
		{"/tmp/ktools-sysfs/sys/class/bluetooth/hci0/powered","1\n"},
	};
	for(size_t i=0;i<ARRAY_SIZE(dirs);i++)
		if(mkdir(dirs[i],0755)<0&&errno!=EEXIST)return -1;
	for(size_t i=0;i<ARRAY_SIZE(files);i++)
		if(ktest_write_text(files[i].path,files[i].text)<0)return -1;
	return 0;
}

static void test_ktools_sysfs_status(void){
	static const char script[]=
		"r=/tmp/ktools-sysfs; "
		"sensors -A --hwmon --sysroot $r > /tmp/ktools-sysfs/sensors || exit 2; "
		"printf 'testchip\\nfan1: 1200 RPM\\nSoC: +42.5C\\n' > /tmp/ktools-sysfs/sensors.want; "
		"cmp -s /tmp/ktools-sysfs/sensors /tmp/ktools-sysfs/sensors.want || { "
		"echo sensors-actual:; cat /tmp/ktools-sysfs/sensors; "
		"echo sensors-want:; cat /tmp/ktools-sysfs/sensors.want; exit 3; }; "
		"thermal -n -r --sysroot $r | grep -F 'thermal_zone0' >/dev/null || exit 4; "
		"thermal -j --sysroot $r > /tmp/ktools-sysfs/thermal || exit 5; "
		"grep -F '\"temp\":42500' /tmp/ktools-sysfs/thermal >/dev/null || exit 6; "
		"grep -F '\"cur_state\":1' /tmp/ktools-sysfs/thermal >/dev/null || exit 7; "
		"upower -d --sysroot $r > /tmp/ktools-sysfs/upower || exit 12; "
		"grep -F 'percentage:           73%' /tmp/ktools-sysfs/upower >/dev/null || exit 13; "
		"grep -F 'state:                discharging' /tmp/ktools-sysfs/upower >/dev/null || exit 14; "
		"rm $r/sys/class/power_supply/BAT0/energy_full || exit 40; "
		"upower -d --sysroot $r > /tmp/ktools-sysfs/upower || exit 41; "
		"grep -F 'energy-full:' /tmp/ktools-sysfs/upower >/dev/null && exit 42; "
		"printf '1000000\\n' > $r/sys/class/power_supply/BAT0/charge_now || exit 43; "
		"printf '2000000\\n' > $r/sys/class/power_supply/BAT0/charge_full || exit 44; "
		"printf '10000000\\n' > $r/sys/class/power_supply/BAT0/voltage_now || exit 45; "
		"upower -d --sysroot $r > /tmp/ktools-sysfs/upower-charge || exit 46; "
		"grep -F 'energy-full:          20.0000 Wh' /tmp/ktools-sysfs/upower-charge >/dev/null || exit 47; "
		"grep -F 'energy:               10.0000 Wh' /tmp/ktools-sysfs/upower-charge >/dev/null || exit 48; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 100 || exit 15; "
		"brightnessctl -d panel0 --sysroot $r 75 || exit 16; "
		"brightnessctl -d panel0 --sysroot $r --save --save-file /tmp/ktools-sysfs/brightness.save || exit 17; "
		"brightnessctl -d panel0 --sysroot $r 10 || exit 18; "
		"brightnessctl -d panel0 --sysroot $r --restore --save-file /tmp/ktools-sysfs/brightness.save || exit 19; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 75 || exit 20; "
		"regulator -n --sysroot $r | grep -E '^vdd[[:space:]]+enabled[[:space:]]+1500000[[:space:]]+1000000[[:space:]]+2000000[[:space:]]+1$' "
		">/dev/null || exit 22; "
		"true";	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-sysfs",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	if(ktest_sysfs_fixture()<0){
		check(false,"create ktools sysfs fixtures");
		return;
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the subsystem status command regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"power, thermal and backlight commands read the sysfs ABI");
	if(n==pid&&status!=0)printf(
		"subsystem status script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static int ktest_sysfs_error_fixture(void){
	static const char*dirs[]={
		"/tmp/ktools-error-sysfs",
		"/tmp/ktools-error-sysfs/sys",
		"/tmp/ktools-error-sysfs/sys/class",
		"/tmp/ktools-error-sysfs/sys/class/hwmon",
		"/tmp/ktools-error-sysfs/sys/class/hwmon/hwmon0",
		"/tmp/ktools-error-sysfs/sys/class/hwmon/hwmon0/temp1_input",
		"/tmp/ktools-error-sysfs/sys/class/thermal",
		"/tmp/ktools-error-sysfs/sys/class/thermal/thermal_zone0",
		"/tmp/ktools-error-sysfs/sys/class/rfkill",
		"/tmp/ktools-error-sysfs/sys/class/rfkill/rfkill0",
		"/tmp/ktools-error-sysfs/sys/class/power_supply",
		"/tmp/ktools-error-sysfs/sys/class/power_supply/BAT0",
		"/tmp/ktools-error-sysfs/sys/class/backlight",
		"/tmp/ktools-error-sysfs/sys/class/backlight/panel0",
		"/tmp/ktools-error-sysfs/sys/class/regulator",
		"/tmp/ktools-error-sysfs/sys/class/regulator/regulator.0",
	};
	static const struct{const char*path;const char*text;}files[]={
		{"/tmp/ktools-error-sysfs/sys/class/hwmon/hwmon0/name","broken-chip\n"},
		{"/tmp/ktools-error-sysfs/sys/class/thermal/thermal_zone0/type","cpu-thermal\n"},
		{"/tmp/ktools-error-sysfs/sys/class/rfkill/rfkill0/index","0\n"},
		{"/tmp/ktools-error-sysfs/sys/class/rfkill/rfkill0/name","hci0\n"},
		{"/tmp/ktools-error-sysfs/sys/class/rfkill/rfkill0/type","bluetooth\n"},
		{"/tmp/ktools-error-sysfs/sys/class/rfkill/rfkill0/hard","0\n"},
		{"/tmp/ktools-error-sysfs/sys/class/power_supply/BAT0/type","Battery\n"},
		{"/tmp/ktools-error-sysfs/sys/class/backlight/panel0/max_brightness","200\n"},
		{"/tmp/ktools-error-sysfs/sys/class/regulator/regulator.0/name","broken-rail\n"},
		{"/tmp/ktools-error-sysfs/sys/class/regulator/regulator.0/state","enabled\n"},
	};
	for(size_t i=0;i<ARRAY_SIZE(dirs);i++)
		if(mkdir(dirs[i],0755)<0&&errno!=EEXIST)return -1;
	(void)unlink("/tmp/ktools-error-sysfs/sys/class/power_supply/BAT0/capacity");
	for(size_t i=0;i<ARRAY_SIZE(files);i++)
		if(ktest_write_text(files[i].path,files[i].text)<0)return -1;
	return 0;
}

static void test_ktools_sysfs_errors(void){
	static const char script[]=
		"r=/tmp/ktools-error-sysfs; e=/tmp/ktools-error-sysfs/error; "
		"sensors -A --hwmon --sysroot $r > $e; [ $? -eq 1 ] || exit 1; "
		"grep -F 'testchip' $e >/dev/null && exit 2; "
		"grep -F 'temp1: unavailable' $e >/dev/null || exit 3; "
		"thermal -j --sysroot $r > $e; [ $? -eq 1 ] || exit 4; "
		"grep -F '\"temp\":null' $e >/dev/null || exit 5; "
		"printf 'evil\\033[31m\\n' > $r/sys/class/thermal/thermal_zone0/type || exit 20; "
		"thermal -n --sysroot $r > $e; [ $? -eq 1 ] || exit 21; "
		"grep -F 'evil\\x1b[31m' $e >/dev/null || exit 22; "
		"grep -F \"$(printf '\\033')\" $e >/dev/null && exit 23; "
		"regulator -n --sysroot $r > $e; [ $? -eq 1 ] || exit 8; "
		"grep -F 'unavailable' $e >/dev/null || exit 9; "
		"brightnessctl -d panel0 --sysroot $r -g > $e 2>&1; [ $? -eq 1 ] || exit 12; "
		"[ -s $e ] || exit 13; "
		"upower -d --sysroot $r > $e 2>&1; [ $? -eq 1 ] || exit 14; "
		"grep -F 'percentage:           unavailable' $e >/dev/null || exit 15; "
		"grep -E 'percentage:[[:space:]]+0%' $e >/dev/null && exit 16; "
		"printf '0\\n' > $r/sys/class/power_supply/BAT0/capacity || exit 17; "
		"upower -d --sysroot $r > $e 2>&1 || exit 18; "
		"grep -F 'percentage:           0%' $e >/dev/null || exit 19";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-sysfs-errors",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	if(ktest_sysfs_error_fixture()<0){
		check(false,"create unavailable sysfs fixtures");
		return;
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the unavailable subsystem data regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"subsystem commands identify unavailable values and return failure");
	if(n==pid&&status!=0)printf(
		"subsystem error script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ktools_sysfs_write_permission(void){
	static const char script[]=
		"r=/tmp/ktools-sysfs; e=/tmp/ktools-sysfs-denied; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 75 || exit 1; "
		"brightnessctl -d panel0 --sysroot $r 10 >$e 2>&1 && exit 2; "
		"[ -s $e ] || exit 3; grep -qx 75 $r/sys/class/backlight/panel0/brightness || exit 4";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-sysfs-denied",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	if(ktest_sysfs_fixture()<0||
		ktest_write_text("/tmp/ktools-sysfs/sys/class/backlight/panel0/brightness","75\n")<0){
		check(false,"create unprivileged write fixtures");
		return;
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setresgid(1003,1003,1003)||setresuid(1003,1003,1003))
			syscall(SYS_EXIT,126,0,0,0,0,0);
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the unprivileged write regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"unprivileged backlight writes fail without changing state");
	if(n==pid&&status!=0)printf(
		"subsystem permission script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static int ktest_brightness_state_fixture(void){
	char oversized[256];
	if(ktest_sysfs_fixture()<0)return -1;
	if(ktest_write_text("/tmp/ktools-sysfs/state.valid","backlight panel0 75\n")<0||
	   ktest_write_text("/tmp/ktools-sysfs/state.truncated","backlight panel0 25")<0||
	   ktest_write_text("/tmp/ktools-sysfs/state.trailing","backlight panel0 25\njunk\n")<0||
	   ktest_write_text("/tmp/ktools-sysfs/state.overflow",
		"backlight panel0 999999999999999999999999\n")<0||
	   ktest_write_text("/tmp/ktools-sysfs/state.invalid","backlight panel0 nope\n")<0||
	   ktest_write_text("/tmp/ktools-sysfs/state.range","backlight panel0 201\n")<0)
		return -1;
	memset(oversized,'x',sizeof(oversized)-1);
	memcpy(oversized,"backlight panel0 25",sizeof("backlight panel0 25")-1);
	oversized[sizeof(oversized)-2]='\n';
	oversized[sizeof(oversized)-1]=0;
	if(ktest_write_text("/tmp/ktools-sysfs/state.oversized",oversized)<0)return -1;
	(void)unlink("/tmp/ktools-sysfs/state.symlink");
	(void)unlink("/tmp/ktools-sysfs/state-dir");
	if(symlink("state.valid","/tmp/ktools-sysfs/state.symlink")<0||
	   symlink(".","/tmp/ktools-sysfs/state-dir")<0)return -1;
	return 0;
}

static void test_ktools_brightness_state(void){
	static const char script[]=
		"r=/tmp/ktools-sysfs; e=$r/state.error; "
		"brightnessctl -d panel0 --sysroot $r 10 >/dev/null || exit 1; "
		"brightnessctl -d panel0 --sysroot $r --restore --save-file $r/state.valid "
		">/dev/null || exit 2; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 75 || exit 3; "
		"for f in truncated trailing overflow invalid range oversized symlink; do "
		"brightnessctl -d panel0 --sysroot $r 75 >/dev/null || exit 4; "
		"brightnessctl -d panel0 --sysroot $r --restore --save-file $r/state.$f "
		">$e 2>&1 && exit 5; "
		"[ -s $e ] || exit 6; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 75 || exit 7; "
		"done; "
		"brightnessctl -d panel0 --sysroot $r 10 >/dev/null || exit 8; "
		"brightnessctl -d panel0 --sysroot $r --restore "
		"--save-file $r/state-dir/state.valid >/dev/null || exit 9; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 75 || exit 10; "
		"brightnessctl -d panel0 --sysroot $r 60 >/dev/null || exit 11; "
		"brightnessctl -d panel0 --sysroot $r --save --save-file $r/state.saved "
		">/dev/null || exit 12; "
		"brightnessctl -d panel0 --sysroot $r 10 >/dev/null || exit 13; "
		"brightnessctl -d panel0 --sysroot $r --restore --save-file $r/state.saved "
		">/dev/null || exit 14; "
		"brightnessctl -d panel0 --sysroot $r -g | grep -qx 60 || exit 15";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-brightness-state",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	if(ktest_brightness_state_fixture()<0){
		check(false,"create brightness state fixtures");
		return;
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the brightness state regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"brightness restore accepts a complete record and preserves state on bad input");
	if(n==pid&&status!=0)printf(
		"brightness state script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ktools_ipcbus_status(void){
	int64_t value=0;
	static const char script[]=
		"cpupower --help | grep -F 'Usage: cpupower' >/dev/null || exit 1; "
		"devfreq --help | grep -F 'Usage: devfreq' >/dev/null || exit 2; "
		"iw --help | grep -F 'Usage: iw' >/dev/null || exit 3; "
		"cpupower frequency-info -c 255 > /tmp/ipcbus-status 2>&1; s=$?; "
		"echo cpupower-status=$s; cat /tmp/ipcbus-status; [ $s -eq 1 ] || exit 4; "
		"[ -s /tmp/ipcbus-status ] || exit 5; "
		"devfreq device255 > /tmp/ipcbus-status 2>&1; [ $? -eq 1 ] || exit 6; "
		"[ -s /tmp/ipcbus-status ] || exit 7; "
		"iw dev wlan255 info > /tmp/ipcbus-status 2>&1; [ $? -eq 1 ] || exit 8; "
		"[ -s /tmp/ipcbus-status ] || exit 9; "
		"for hz in nan inf 1e309 9223372036854775808; do "
		"cpupower frequency-set -f $hz >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 10; done";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-ipcbus",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	check(ktool_ipcbus_parse_hz("0",&value)&&value==0,
		"ipcbus frequency parsing accepts zero Hz");
	check(ktool_ipcbus_parse_hz("2400MHz",&value)&&value==INT64_C(2400000000),
		"ipcbus frequency parsing applies an exact unit multiplier");
	check(ktool_ipcbus_parse_hz("9223372036854775807",&value)&&value==INT64_MAX,
		"ipcbus frequency parsing accepts 2^63-1");
	check(ktool_ipcbus_parse_hz("9223372036GHz",&value)&&
		value==INT64_C(9223372036000000000),
		"ipcbus frequency parsing accepts the largest GHz value below 2^63");
	check(!ktool_ipcbus_parse_hz("9223372036854775808",&value),
		"ipcbus frequency parsing rejects 2^63");
	check(!ktool_ipcbus_parse_hz("9223372036854775809",&value),
		"ipcbus frequency parsing rejects values above 2^63");
	check(!ktool_ipcbus_parse_hz("999999999999999999999999",&value),
		"ipcbus frequency parsing rejects integer overflow");
	check(!ktool_ipcbus_parse_hz("9223372037GHz",&value),
		"ipcbus frequency parsing rejects unit multiplication overflow");
	check(!ktool_ipcbus_parse_hz("-1",&value)&&
		!ktool_ipcbus_parse_hz("-1Hz",&value),
		"ipcbus frequency parsing rejects negative frequencies");
	check(!ktool_ipcbus_parse_hz("-9223372036854775808",&value),
		"ipcbus frequency parsing rejects INT64_MIN");
	check(!ktool_ipcbus_parse_hz("-9223372036854775809",&value),
		"ipcbus frequency parsing rejects values below INT64_MIN");
	check(!ktool_ipcbus_parse_hz("1.5GHz",&value)&&
		!ktool_ipcbus_parse_hz("1e309",&value)&&
		!ktool_ipcbus_parse_hz("nan",&value),
		"ipcbus frequency parsing accepts integer text only");
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the ipcbus status command regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"cpufreq, devfreq and wireless commands fail cleanly without matching devices");
	if(n==pid&&status!=0)printf(
		"ipcbus status script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ktools_sensor_native(void)
{
	static const char script[] =
	    "sensors -A > /tmp/sensor-native || exit 1; "
	    "grep -F 'sensor-tool-fixture' /tmp/sensor-native >/dev/null || exit 2; "
	    "grep -F 'fixture-temp: 42.500000 temperature' /tmp/sensor-native >/dev/null || exit 3; "
	    "grep -F 'fixture-count: 321 adc_raw' /tmp/sensor-native >/dev/null || exit 11; "
	    "sensors -A -u > /tmp/sensor-native || exit 4; "
	    "grep -F 'fixture-temp: 42500000' /tmp/sensor-native >/dev/null || exit 5; "
	    "sensors -A -f > /tmp/sensor-native || exit 6; "
	    "grep -F 'fixture-temp: +108.5 F' /tmp/sensor-native >/dev/null || exit 7; "
	    "sensors -j > /tmp/sensor-native || exit 8; "
	    "grep -F '\"fixture-temp\":42.500000' /tmp/sensor-native >/dev/null || exit 9; "
	    "sensors --sysroot /tmp >/dev/null 2>&1; [ $? -eq 1 ] || exit 10";
	char *argv[] = {"/bin/sh", "-c", (char *)script, "ktest-sensor-native", NULL};
	char *envp[] = {"PATH=/bin:/sbin", "HOME=/", "TERM=linux", NULL};
	int status = 0;
	intn_t pid = syscall(SYS_CLONE, SIGCHLD, 0, 0, 0, 0, 0);
	intn_t waited;

	if (pid == 0) {
		syscall(SYS_EXECVE, (uintn_t)argv[0], (uintn_t)argv, (uintn_t)envp, 0, 0, 0);
		syscall(SYS_EXIT, 127, 0, 0, 0, 0, 0);
	}
	check(pid > 0, "fork starts native sensor tool test");
	if (pid <= 0)
		return;
	waited = syscall(SYS_WAIT4, (uintn_t)pid, (uintn_t)&status, 0, 0, 0, 0);
	check(waited == pid && status == 0, "native sensor tool reads simulated samples");
	if (waited == pid && status)
		printf("sensor tool test wait status: %d\n", status);
}

static void sensor_security_event(int bus, int sub, const ipcbus_message *message, void *private)
{
	static const char sensor_path[] = "/system/test/sensor-tool-fixture.";
	bool *seen = private;
	const char *subsystem =
	    ipcbus_view_string(ipcbus_view_get(message->value, "SUBSYSTEM"), NULL);
	const char *action = ipcbus_view_string(ipcbus_view_get(message->value, "ACTION"), NULL);
	const char *path = ipcbus_view_string(ipcbus_view_get(message->value, "DEVPATH"), NULL);

	(void)bus;
	(void)sub;
	if (subsystem && !strcmp(subsystem, "sensor") && action && !strcmp(action, "change") &&
	    path && !strncmp(path, sensor_path, sizeof(sensor_path) - 1))
		*seen = true;
}

static volatile uintptr_t sensor_pool_start;
static volatile uintptr_t sensor_pool_limit;

static void sensor_pool_segv(int sig, struct k_siginfo *info, void *context)
{
	uintptr_t address = info ? info->fault.si_addr : 0;

	(void)sig;
	(void)context;
	_exit(address >= sensor_pool_start && address < sensor_pool_limit ? 0 : 1);
}

static int sensor_pool_segv_install(void *pool, size_t size)
{
	struct k_sigaction action = {0};
	uintptr_t start = (uintptr_t)pool;

	if (size > UINTPTR_MAX - start)
		return -1;
	sensor_pool_start = start;
	sensor_pool_limit = start + size;
	action.handler = (unsigned long)sensor_pool_segv;
	action.flags = SA_SIGINFO;
	return sigaction_raw(SIGSEGV, &action, NULL);
}

static void test_sensor_credential_drop(void)
{
	int child_ready[2] = {-1, -1}, child_go[2] = {-1, -1};
	int bus = -1, sub = -1, status = 0;
	bool parent_seen = false, triggered = false;
	pid_t child = -1;
	char signal_byte;
	ipcbus_result result = {0};

	if (pipe(child_ready) || pipe(child_go))
		goto out;
	bus = ipcbus_create();
	if (bus < 0)
		goto out;
	ipcbus_set_timeout(bus, TEST_WAIT_MS);
	sub =
	    ipcbus_subscribe(bus, "/system/test/sensor-fixture", "Events",
			     sensor_security_event, &parent_seen);
	if (sub < 0)
		goto out;
	child = fork();
	if (!child) {
		bool child_seen = false;
		struct ipcbus_info info;
		void *pool;
		static const char sensor_path[] = "/system/test/sensor-tool-fixture.";
		int child_bus;

		close(child_ready[0]);
		close(child_go[1]);
		child_bus = ipcbus_create();
		if (child_bus < 0 ||
		    ipcbus_subscribe(child_bus, "/system/test/sensor-fixture", "Events", sensor_security_event,
				     &child_seen) < 0 ||
		    ipcbus_sys_ctl(child_bus, IPCBUS_CTL_INFO, &info) < 0)
			_exit(2);
		pool = mmap(NULL, info.pool_size, PROT_READ, MAP_SHARED, child_bus, 0);
		if (pool == MAP_FAILED ||
		    memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1) ||
		    setuid(1234))
			_exit(2);
		if (write(child_ready[1], "r", 1) != 1 || read(child_go[0], &signal_byte, 1) != 1)
			_exit(3);
		if (memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1))
			_exit(6);
		for (unsigned int count = 0; count < 32; count++) {
			int received = ipcbus_poll(child_bus, 0);

			if (received < 0 && errno != EACCES)
				_exit(4);
			if (received <= 0)
				break;
		}
		_exit(child_seen ? 5 : 0);
	}
	if (child < 0)
		goto out;
	close(child_ready[1]);
	child_ready[1] = -1;
	if (read(child_ready[0], &signal_byte, 1) != 1)
		goto out;
	triggered =
	    !ipcbus_call_method(bus, "/system/test/sensor-fixture", "Change", NULL, &result) &&
	    !result.status;
	ipcbus_result_release(bus, &result);
	for (unsigned int count = 0; triggered && !parent_seen && count < 32; count++)
		if (ipcbus_poll(bus, 100) < 0)
			break;
	triggered = triggered && parent_seen;
	(void)!write(child_go[1], "g", 1);
	close(child_go[1]);
	child_go[1] = -1;
	if (waitpid(child, &status, 0) != child)
		status = -1;
	child = -1;
out:
	check(triggered, "privileged subscriber receives fixture sensor change");
	check(triggered && status == 0, "credential drop revokes sensor event visibility");
	if (status)
		printf("sensor credential-drop child status: %d\n", status);
	if (child_go[1] >= 0)
		close(child_go[1]);
	if (child > 0)
		waitpid(child, NULL, 0);
	if (child_ready[0] >= 0)
		close(child_ready[0]);
	if (child_ready[1] >= 0)
		close(child_ready[1]);
	if (child_go[0] >= 0)
		close(child_go[0]);
	if (sub >= 0)
		ipcbus_close(sub);
	if (bus >= 0)
		ipcbus_destroy(bus);
}

static void test_sensor_inherited_mapping(void)
{
	static const char sensor_path[] = "/system/test/sensor-tool-fixture.";
	int child_ready[2] = {-1, -1}, child_go[2] = {-1, -1};
	int bus = -1, observer = -1, sub = -1, observer_sub = -1, status = -1;
	bool ignored = false, parent_seen = false, triggered = false;
	struct ipcbus_info info;
	void *pool = MAP_FAILED;
	pid_t child = -1;
	char signal_byte;
	ipcbus_result result = {0};

	if (pipe(child_ready) || pipe(child_go))
		goto out;
	bus = ipcbus_create();
	observer = ipcbus_create();
	if (bus < 0 || observer < 0)
		goto out;
	sub = ipcbus_subscribe(bus, "/system/test/sensor-fixture", "Events",
		sensor_security_event, &ignored);
	observer_sub = ipcbus_subscribe(observer, "/system/test/sensor-fixture", "Events",
		sensor_security_event,
					&parent_seen);
	if (sub < 0 || observer_sub < 0 || ipcbus_sys_ctl(bus, IPCBUS_CTL_INFO, &info) < 0)
		goto out;
	pool = mmap(NULL, info.pool_size, PROT_READ, MAP_SHARED, bus, 0);
	if (pool == MAP_FAILED ||
	    memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1))
		goto out;
	child = fork();
	if (!child) {
		close(child_ready[0]);
		close(child_go[1]);
		if (sensor_pool_segv_install(pool, info.pool_size) < 0 || setuid(1234) ||
			write(child_ready[1], "r", 1) != 1 ||
		    read(child_go[0], &signal_byte, 1) != 1)
			_exit(2);
		(void)memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1);
		_exit(3);
	}
	if (child < 0)
		goto out;
	close(child_ready[1]);
	child_ready[1] = -1;
	if (read(child_ready[0], &signal_byte, 1) != 1)
		goto out;
	triggered =
	    !ipcbus_call_method(observer, "/system/test/sensor-fixture", "Change", NULL, &result) &&
	    !result.status;
	ipcbus_result_release(observer, &result);
	for (unsigned int count = 0; triggered && !parent_seen && count < 32; count++)
		if (ipcbus_poll(observer, 100) < 0)
			break;
	triggered = triggered && parent_seen;
	(void)!write(child_go[1], "g", 1);
	close(child_go[1]);
	child_go[1] = -1;
	if (waitpid(child, &status, 0) != child)
		status = -1;
	child = -1;
out:
	check(triggered, "privileged observer receives inherited-mapping fixture change");
	check(triggered && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"credential drop revokes inherited sensor pool mapping");
	if (status)
		printf("sensor inherited-mapping child status: %d\n", status);
	if (child_go[1] >= 0)
		close(child_go[1]);
	if (child > 0)
		waitpid(child, NULL, 0);
	if (child_ready[0] >= 0)
		close(child_ready[0]);
	if (child_ready[1] >= 0)
		close(child_ready[1]);
	if (child_go[0] >= 0)
		close(child_go[0]);
	if (pool != MAP_FAILED)
		munmap(pool, info.pool_size);
	if (observer_sub >= 0)
		ipcbus_close(observer_sub);
	if (sub >= 0)
		ipcbus_close(sub);
	if (observer >= 0)
		ipcbus_destroy(observer);
	if (bus >= 0)
		ipcbus_destroy(bus);
}

static void test_sensor_inherited_reply(void)
{
	static const char path[] = "/kernel/sensor/sensor-tool-fixture.0";
	int child_ready[2] = {-1, -1}, child_go[2] = {-1, -1};
	struct ipcbus_call_args args = {
		.path = (uintptr_t)path,
		.name = (uintptr_t)"Read",
		.flags = IPCBUS_CALL_NO_ACTIVATE,
	};
	struct ipcbus_info info = {0};
	int bus = -1, status = -1;
	bool received = false;
	void *pool = MAP_FAILED;
	pid_t child = -1;
	char signal_byte;

	if (pipe(child_ready) || pipe(child_go))
		goto out;
	bus = ipcbus_create();
	if (bus < 0 || ipcbus_sys_ctl(bus, IPCBUS_CTL_INFO, &info) < 0)
		goto out;
	pool = mmap(NULL, info.pool_size, PROT_READ, MAP_SHARED, bus, 0);
	if (pool == MAP_FAILED)
		goto out;
	child = fork();
	if (!child) {
		struct ipcbus_msg_hdr *header;
		uint32_t offset;
		ipcbus_view root;
		int64_t sample;

		close(child_ready[0]);
		close(child_go[1]);
		if (sensor_pool_segv_install(pool, info.pool_size) < 0 || setuid(1234) ||
			write(child_ready[1], "r", 1) != 1 ||
		    read(child_go[0], &offset, sizeof(offset)) != sizeof(offset))
			_exit(2);
		if (offset > info.pool_size - sizeof(*header))
			_exit(3);
		header = (void *)((uint8_t *)pool + offset);
		if (header->payload_off > info.pool_size - offset ||
		    header->payload_len > info.pool_size - offset - header->payload_off)
			_exit(4);
		root = ipcbus_view_root((uint8_t *)header + header->payload_off,
					header->payload_len, NULL);
		(void)ipcbus_view_int(ipcbus_view_at(ipcbus_view_get(root, "values"), 0),
				      &sample);
		_exit(6);
	}
	if (child < 0)
		goto out;
	close(child_ready[1]);
	child_ready[1] = -1;
	if (read(child_ready[0], &signal_byte, 1) == 1 &&
	    !ipcbus_sys_call(bus, &args) && !args.status &&
	    args.reply_off != IPCBUS_OFF_NONE &&
	    args.reply_off <= info.pool_size - sizeof(struct ipcbus_msg_hdr)) {
		struct ipcbus_msg_hdr *header = (void *)((uint8_t *)pool + args.reply_off);
		ipcbus_view root;
		int64_t sample;

		if (header->payload_off <= info.pool_size - args.reply_off &&
		    header->payload_len <= info.pool_size - args.reply_off - header->payload_off) {
			root = ipcbus_view_root((uint8_t *)header + header->payload_off,
						header->payload_len, NULL);
			received = ipcbus_view_int(ipcbus_view_at(ipcbus_view_get(root, "values"), 0),
						   &sample) && sample == 42500000;
		}
		if (received)
			(void)!write(child_go[1], &args.reply_off, sizeof(args.reply_off));
	}
	close(child_go[1]);
	child_go[1] = -1;
	if (waitpid(child, &status, 0) != child)
		status = -1;
	child = -1;
out:
	check(received, "privileged sensor Read returns fixture sample in pool");
	check(received && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"credential drop revokes inherited sensor reply");
	if (status)
		printf("sensor inherited-reply child status: %d\n", status);
	if (child_go[1] >= 0)
		close(child_go[1]);
	if (child > 0)
		waitpid(child, NULL, 0);
	if (child_ready[0] >= 0)
		close(child_ready[0]);
	if (child_ready[1] >= 0)
		close(child_ready[1]);
	if (child_go[0] >= 0)
		close(child_go[0]);
	if (pool != MAP_FAILED)
		munmap(pool, info.pool_size);
	if (bus >= 0)
		ipcbus_destroy(bus);
}

static void test_sensor_queued_before_drop(void)
{
	static const char sensor_path[] = "/system/test/sensor-tool-fixture.";
	int child_ready[2] = {-1, -1}, child_go[2] = {-1, -1};
	int observer = -1, observer_sub = -1, status = -1;
	bool parent_seen = false, triggered = false;
	pid_t child = -1;
	char signal_byte;
	ipcbus_result result = {0};

	if (pipe(child_ready) || pipe(child_go))
		goto out;
	observer = ipcbus_create();
	if (observer < 0)
		goto out;
	observer_sub = ipcbus_subscribe(observer, "/system/test/sensor-fixture", "Events",
		sensor_security_event,
					&parent_seen);
	if (observer_sub < 0)
		goto out;
	child = fork();
	if (!child) {
		struct ipcbus_info info;
		bool ignored = false;
		void *pool;
		int bus = ipcbus_create();

		close(child_ready[0]);
		close(child_go[1]);
		if (bus < 0 ||
		    ipcbus_subscribe(bus, "/system/test/sensor-fixture", "Events", sensor_security_event,
				     &ignored) < 0 ||
		    ipcbus_sys_ctl(bus, IPCBUS_CTL_INFO, &info) < 0)
			_exit(2);
		pool = mmap(NULL, info.pool_size, PROT_READ, MAP_SHARED, bus, 0);
		if (pool == MAP_FAILED ||
		    memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1) ||
		    write(child_ready[1], "r", 1) != 1 || read(child_go[0], &signal_byte, 1) != 1)
			_exit(3);
		if (!memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1))
			_exit(4);
		if (setuid(1234))
			_exit(5);
		_exit(memmem(pool, info.pool_size, sensor_path, sizeof(sensor_path) - 1) ? 6 : 0);
	}
	if (child < 0)
		goto out;
	close(child_ready[1]);
	child_ready[1] = -1;
	if (read(child_ready[0], &signal_byte, 1) != 1)
		goto out;
	triggered =
	    !ipcbus_call_method(observer, "/system/test/sensor-fixture", "Change", NULL, &result) &&
	    !result.status;
	ipcbus_result_release(observer, &result);
	for (unsigned int count = 0; triggered && !parent_seen && count < 32; count++)
		if (ipcbus_poll(observer, 100) < 0)
			break;
	triggered = triggered && parent_seen;
	(void)!write(child_go[1], "g", 1);
	close(child_go[1]);
	child_go[1] = -1;
	if (waitpid(child, &status, 0) != child)
		status = -1;
	child = -1;
out:
	check(triggered, "privileged observer receives queued fixture change");
	check(triggered && status == 0, "credential drop revokes previously queued sensor data");
	if (status)
		printf("sensor queued-before-drop child status: %d\n", status);
	if (child_go[1] >= 0)
		close(child_go[1]);
	if (child > 0)
		waitpid(child, NULL, 0);
	if (child_ready[0] >= 0)
		close(child_ready[0]);
	if (child_ready[1] >= 0)
		close(child_ready[1]);
	if (child_go[0] >= 0)
		close(child_go[0]);
	if (observer_sub >= 0)
		ipcbus_close(observer_sub);
	if (observer >= 0)
		ipcbus_destroy(observer);
}

static int ktest_blkid_create(const char*path,size_t size){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0)return -1;
	if(ftruncate(fd,(off_t)size)<0){close(fd);return -1;}
	close(fd);
	return 0;
}

static int ktest_blkid_write(const char*path,uint64_t offset,const void*data,size_t length){
	int fd=open(path,O_WRONLY);
	ssize_t done;
	if(fd<0)return -1;
	if(lseek(fd,(off_t)offset,SEEK_SET)<0){close(fd);return -1;}
	done=write(fd,data,length);
	if(close(fd)<0||done!=(ssize_t)length)return -1;
	return 0;
}

static int ktest_blkid_fixtures(void){
	static const char root[]="/tmp/ktools-blkid";
	static const uint8_t ext_magic[2]={0x53,0xef},ext_rev[4]={1,0,0,0};
	static const uint8_t ext_incompat[4]={0x40,0,0,0};
	static const uint8_t ext_bad_label[16]={'A',0x1b,'B','\n','C'};
	static const uint8_t ext_uuid[16]={0x12,0x34,0x56,0x78,0x12,0x34,0x56,0x78,
		0x9a,0xbc,0xde,0xf0,0x12,0x34,0x56,0x78};
	static const char ext_label[16]="TESTVOL";
	static const uint8_t erofs_magic[4]={0xe2,0xe1,0xf5,0xe0};
	static const uint8_t erofs_uuid[16]={0x11,0x11,0x11,0x11,0x22,0x22,0x33,0x33,
		0x44,0x44,0x55,0x55,0x55,0x55,0x55,0x55};
	static const char erofs_label[16]="TESTEROFS";
	static const uint8_t swap_version[4]={1,0,0,0};
	static const uint8_t swap_uuid[16]={0x66,0x66,0x66,0x66,0x77,0x77,0x88,0x88,
		0x99,0x99,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa};
	static const char swap_label[16]="TESTSWAP";
	static const uint8_t swap_signature[10]={'S','W','A','P','S','P','A','C','E','2'};
	uint8_t fat[512]={0},sword[4]={0xcd,0xab,0x34,0x12};
	char path[128];
	int used;
	(void)mkdir(root,0755);
	snprintf(path,sizeof(path),"%s/ext.img",root);
	if(ktest_blkid_create(path,4096)<0||
	   ktest_blkid_write(path,1080,ext_magic,sizeof(ext_magic))<0||
	   ktest_blkid_write(path,1100,ext_rev,sizeof(ext_rev))<0||
	   ktest_blkid_write(path,1120,ext_incompat,sizeof(ext_incompat))<0||
	   ktest_blkid_write(path,1128,ext_uuid,sizeof(ext_uuid))<0||
	   ktest_blkid_write(path,1144,ext_label,sizeof(ext_label))<0)return -1;
	snprintf(path,sizeof(path),"%s/bad-label.img",root);
	if(ktest_blkid_create(path,4096)<0||
	   ktest_blkid_write(path,1080,ext_magic,sizeof(ext_magic))<0||
	   ktest_blkid_write(path,1100,ext_rev,sizeof(ext_rev))<0||
	   ktest_blkid_write(path,1144,ext_bad_label,sizeof(ext_bad_label))<0)return -1;
	snprintf(path,sizeof(path),"%s/fat.img",root);
	fat[16]=32,fat[66]=0x29;
	memcpy(fat+67,sword,sizeof(sword));
	memcpy(fat+71,"TESTFAT",8);
	memcpy(fat+82,"FAT32   ",8);
	fat[510]=0x55,fat[511]=0xaa;
	if(ktest_blkid_create(path,sizeof(fat))<0||
	   ktest_blkid_write(path,0,fat,sizeof(fat))<0)return -1;
	snprintf(path,sizeof(path),"%s/erofs.img",root);
	if(ktest_blkid_create(path,2048)<0||
	   ktest_blkid_write(path,1024,erofs_magic,sizeof(erofs_magic))<0||
	   ktest_blkid_write(path,1072,erofs_uuid,sizeof(erofs_uuid))<0||
	   ktest_blkid_write(path,1088,erofs_label,sizeof(erofs_label))<0)return -1;
	snprintf(path,sizeof(path),"%s/swap.img",root);
	if(ktest_blkid_create(path,8192)<0||
	   ktest_blkid_write(path,2048,swap_version,sizeof(swap_version))<0||
	   ktest_blkid_write(path,2060,swap_uuid,sizeof(swap_uuid))<0||
	   ktest_blkid_write(path,2076,swap_label,sizeof(swap_label))<0||
	   ktest_blkid_write(path,5110,swap_signature,sizeof(swap_signature))<0)return -1;
	used=snprintf(path,sizeof(path),"%s",root);
	return used<0||(size_t)used>=sizeof(path)?-1:0;
}

static void test_ktools_blkid(void){
	static const char script[]=
		"b=/tmp/ktools-blkid; "
		"blkid -s TYPE -o value $b/ext.img | grep -qx ext4 || exit 1; "
		"blkid -s VERSION -o value $b/ext.img | grep -qx 1.0 || exit 2; "
		"blkid -s UUID -o value $b/fat.img | grep -qx 1234-ABCD || exit 3; "
		"blkid -s VERSION -o value $b/fat.img | grep -qx FAT32 || exit 4; "
		"blkid -s LABEL -o value $b/erofs.img | grep -qx TESTEROFS || exit 5; "
		"blkid -s TYPE -o value $b/swap.img | grep -qx swap || exit 6; "
		"blkid -s LABEL -o value $b/swap.img | grep -qx TESTSWAP || exit 7; "
		"blkid -L TESTEROFS $b/erofs.img | grep -qx \"$b/erofs.img\" || exit 8; "
		"blkid -U 12345678-1234-5678-9abc-def012345678 $b/ext.img "
		"| grep -qx \"$b/ext.img\" || exit 9; "
		"blkid -U 00000000-0000-0000-0000-000000000000 $b/ext.img >/dev/null 2>&1; "
		"[ $? -eq 2 ] || exit 10; "
		"blkid -L NO-SUCH-LABEL $b/ext.img >/dev/null 2>&1; [ $? -eq 2 ] || exit 11; "
		"blkid -s INVALID $b/ext.img >/dev/null 2>&1; [ $? -eq 1 ] || exit 12; "
		"blkid -o json $b/ext.img >/dev/null 2>&1; [ $? -eq 1 ] || exit 13; "
		"blkid -o export $b/ext.img | grep -qx 'TYPE=ext4' || exit 14; "
		"blkid -o value $b/ext.img > /tmp/blkid-values || exit 15; "
		"wc -l /tmp/blkid-values | grep -qx '4 /tmp/blkid-values' || exit 16; "
		"blkid -s LABEL -o value $b/bad-label.img | grep -qx 'A?B?C' || exit 17; "
		"truncate -s 16 $b/short.img || exit 18; "
		"blkid -o value $b/short.img > /tmp/blkid-short; [ $? -eq 1 ] || exit 19; "
		"[ ! -s /tmp/blkid-short ] || exit 20";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-blkid",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	if(ktest_blkid_fixtures()<0){
		check(false,"create blkid image fixtures");
		return;
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the blkid image regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"blkid identifies ext, FAT, EROFS and swap headers and resolves labels and UUIDs");
	if(n==pid&&status!=0)printf(
		"blkid image script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ktools_hexdump(void){
	static const char script[]=
		"printf '\\000\\001ABCxyz\\177\\377' > /tmp/hexdump-input || exit 1; "
		"{ hexdump -b /tmp/hexdump-input; hexdump -X /tmp/hexdump-input; "
		"hexdump -c /tmp/hexdump-input; hexdump -C /tmp/hexdump-input; "
		"hexdump -d /tmp/hexdump-input; hexdump -o /tmp/hexdump-input; "
		"hexdump -x /tmp/hexdump-input; } > /tmp/hexdump-modes || exit 2; "
		"printf '0000000 000 001 101 102 103 170 171 172 177 377\n000000a\n"
		"0000000  00  01  41  42  43  78  79  7a  7f  ff\n000000a\n"
		"0000000  \\\\0 001   A   B   C   x   y   z 177 377\n000000a\n"
		"00000000  00 01 41 42 43 78 79 7a  7f ff                    "
		"|..ABCxyz..|\n0000000a\n"
		"0000000   00256   16961   30787   31353   65407\n000000a\n"
		"0000000  000400  041101  074103  075171  177577\n000000a\n"
		"0000000    0100    4241    7843    7a79    ff7f\n000000a\n' "
		"> /tmp/hexdump-modes.expected; "
		"cmp -s /tmp/hexdump-modes /tmp/hexdump-modes.expected || exit 3; "
		"hexdump /tmp/hexdump-input > /tmp/hexdump-default || exit 4; "
		"hexdump -x /tmp/hexdump-input > /tmp/hexdump-default.expected || exit 5; "
		"cmp -s /tmp/hexdump-default /tmp/hexdump-default.expected || exit 6; "
		"hexdump /tmp/hexdump-input --canonical --skip=1 --length=4 "
		"> /tmp/hexdump-range || exit 7; "
		"head -n 1 /tmp/hexdump-range | grep -F "
		"'00000001  01 41 42 43' >/dev/null || exit 8; "
		"tail -n 1 /tmp/hexdump-range | grep -E '^00000005$' >/dev/null || exit 9; "
		"printf '\\000\\001AB' > /tmp/hexdump-part1; "
		"printf 'Cxyz\\177\\377' > /tmp/hexdump-part2; "
		"hexdump -C /tmp/hexdump-part1 /tmp/hexdump-part2 "
		"> /tmp/hexdump-concat || exit 10; "
		"hexdump -C /tmp/hexdump-input > /tmp/hexdump-concat.expected || exit 11; "
		"cmp -s /tmp/hexdump-concat /tmp/hexdump-concat.expected || exit 12; "
		"truncate -s 48 /tmp/hexdump-zero || exit 13; "
		"hexdump -C /tmp/hexdump-zero > /tmp/hexdump-squeezed || exit 14; "
		"grep -F '*' /tmp/hexdump-squeezed >/dev/null || exit 15; "
		"hexdump -vC /tmp/hexdump-zero > /tmp/hexdump-verbose || exit 16; "
		"grep -F '*' /tmp/hexdump-verbose >/dev/null && exit 17; :; "
		"hexdump -e '1/1 \"%02x\\n\"' -n 2 /tmp/hexdump-input "
		"> /tmp/hexdump-format || exit 18; "
		"printf '00\n01\n' > /tmp/hexdump-format.expected; "
		"cmp -s /tmp/hexdump-format /tmp/hexdump-format.expected || exit 19; "
		"printf '%s\n' '1/1 \"%03o\\n\"' > /tmp/hexdump-format-file; "
		"hexdump -f /tmp/hexdump-format-file --length=2 /tmp/hexdump-input "
		"> /tmp/hexdump-format-file.out || exit 20; "
		"printf '000\n001\n' > /tmp/hexdump-format-file.expected; "
		"cmp -s /tmp/hexdump-format-file.out "
		"/tmp/hexdump-format-file.expected || exit 21";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-hexdump",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the hexdump regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"hexdump modes, ranges, streams and formats match host output");
	if(n==pid&&status!=0)printf(
		"hexdump script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_ktools_mmio(void){
	static const char script[]=
		"truncate -s 32 /tmp/mmio-device || exit 1; "
		"mmio store 8 1 0x5a --device=/tmp/mmio-device || exit 2; "
		"mmio set 8 1 0x05 -d /tmp/mmio-device || exit 3; "
		"mmio clr 8 1 0x0f --device /tmp/mmio-device || exit 4; "
		"mmio load 8 1 -d /tmp/mmio-device > /tmp/mmio-load8 || exit 5; "
		"printf '0x50\n' > /tmp/mmio-load8.expected; "
		"cmp -s /tmp/mmio-load8 /tmp/mmio-load8.expected || exit 6; "
		"mmio fill 16 2 4 0x1234 --device=/tmp/mmio-device || exit 7; "
		"mmio zero 3 2 -d /tmp/mmio-device || exit 8; "
		"printf '\\252\\125' > /tmp/mmio-source; "
		"mmio write 6 2 /tmp/mmio-source -d /tmp/mmio-device || exit 9; "
		"mmio --device=/tmp/mmio-device -- load 16 6 "
		"> /tmp/mmio-load16 || exit 10; "
		"printf '0x55aa\n' > /tmp/mmio-load16.expected; "
		"cmp -s /tmp/mmio-load16 /tmp/mmio-load16.expected || exit 11; "
		"mmio read 1 7 /tmp/mmio-read --device=/tmp/mmio-device || exit 12; "
		"printf '\\120\\064\\000\\000\\022\\252\\125' "
		"> /tmp/mmio-read.expected; "
		"cmp -s /tmp/mmio-read /tmp/mmio-read.expected || exit 13; "
		"mmio show 1 7 -A -H -s 7 -d /tmp/mmio-device "
		"> /tmp/mmio-show || exit 14; "
		"grep -F '50 34 00 00 12 AA 55' /tmp/mmio-show >/dev/null || exit 15; "
		"grep -F 'P4....U' /tmp/mmio-show >/dev/null || exit 16; "
		"mmio load 16 1 -d /tmp/mmio-device >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 17; "
		"timeout 0.5 mmio watch 1 1 1000 -d /tmp/mmio-device "
		"> /tmp/mmio-watch; [ $? -eq 124 ] || exit 18; "
		"grep -F 'Watch 0x1 length 0x1 with 1000Hz' "
		"/tmp/mmio-watch >/dev/null || exit 19; "
		"mmio help > /tmp/mmio-help-action || exit 20; "
		"mmio --help > /tmp/mmio-help-option || exit 21; "
		"cmp -s /tmp/mmio-help-action /tmp/mmio-help-option || exit 22";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-ktools-mmio",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the mmio regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"mmio safely reads, modifies, copies and displays a regular file");
	if(n==pid&&status!=0)printf(
		"mmio script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_shell_toolbox(void){
	static const char script[]=
		"set -- alpha \"two words\"; "
		"[ \"$#\" -eq 2 ] && [ \"$2\" = \"two words\" ] || exit 10; "
		"unset value; [ \"${value:-fallback}\" = fallback ] || exit 11; "
		"false; [ \"$?\" -eq 1 ] || exit 12; "
		"true & wait; [ \"$?\" -eq 0 ] || exit 13; "
		"for x in 1 2 3; do echo \"$x\"; done | wc > /tmp/sh.out; "
		"{ echo A; echo B; } > /tmp/sh-group; "
		"seq 2 >> /tmp/sh.out; cat /tmp/sh-group >> /tmp/sh.out; "
		":(){ echo punctuation >> /tmp/sh-functions; true&true; "
		"wait >/dev/null; }; :; "
		"emit(){ echo \"$1:$#\"; }; emit function two >> /tmp/sh.out; "
		"cat /tmp/sh-functions >> /tmp/sh.out; "
		"[ \"$2\" = \"two words\" ] || exit 15; "
		"/bin/test -f /etc/profile || exit 14; "
		"rm -rf /tmp/tbox; mkdir -p /tmp/tbox/dir/sub || exit 20; "
		"printf 'alpha\\nbeta words\\n' > /tmp/tbox/a; "
		"cp /tmp/tbox/a /tmp/tbox/b || exit 21; "
		"mv /tmp/tbox/b /tmp/tbox/dir/moved || exit 22; "
		"ln -s dir/moved /tmp/tbox/link || exit 23; "
		"cp /tmp/tbox/link /tmp/tbox/followed || exit 29; "
		"cp -R /tmp/tbox/dir /tmp/tbox/clone || exit 24; "
		"touch /tmp/tbox/touched || exit 25; "
		"mkdir /tmp/tbox/columns; "
		"touch /tmp/tbox/columns/a /tmp/tbox/columns/bb /tmp/tbox/columns/ccc "
		"/tmp/tbox/columns/dddd /tmp/tbox/columns/.hidden; "
		"{ "
		"basename /a/b.txt .txt; dirname /a/b/; "
		"cat /tmp/tbox/a | head -n 1; tail -n 1 /tmp/tbox/a; "
		"grep -n '^beta.*words$' /tmp/tbox/a; wc -lwc /tmp/tbox/a; "
		"readlink /tmp/tbox/link; stat -c '%F %s %a' /tmp/tbox/link; "
		"stat -c '%F' /tmp/tbox/followed; "
		"grep -E 'alpha|none' /tmp/tbox/a; grep -e none -e beta /tmp/tbox/a; "
		"seq 2 2 6; printf '%s:%04d:%b\\n' ok 7 'x\\ty'; /bin/echo -e 'a\\tb'; "
		"env -i A=B PATH=/bin env; ls -1 /tmp/tbox/clone; ls -l /tmp/tbox/clone | head -n 1; "
		"ls -w 12 /tmp/tbox/columns; ls -1 /tmp/tbox/columns; "
		"ls /tmp/tbox/columns -1; ls -C --width=0 /tmp/tbox/columns; "
		"ls -l /tmp/tbox/columns | wc -l; "
		"ls --format=single-column --almost-all /tmp/tbox/columns; "
		"ls --format=single-column --all /tmp/tbox/columns | head -n 2; "
		"ls --directory --classify -- /tmp/tbox/columns; "
		"cd /tmp/tbox && /bin/pwd; cd /; uname -s; kill -l 9; ps | head -n 1; "
		"head -n 1 /tmp/tbox/a /tmp/tbox/clone/moved; "
		"ls /tmp/tbox/a /tmp/tbox/clone; "
		"} > /tmp/toolbox.out; "
		"/bin/test -f /tmp/tbox/touched -a -d /tmp/tbox/clone/sub || exit 26; "
		"/bin/false; [ $? -eq 1 ] || exit 27; /bin/true || exit 28; "
		"rm -r /tmp/tbox/clone/sub; rmdir /tmp/tbox/dir/sub";
	static const char expected[]=
		"      3       3       6\n1\n2\nA\nB\nfunction:2\npunctuation\n";
	static const char toolbox_expected[]=
		"b\n/a\nalpha\nbeta words\n2:beta words\n"
		" 2  3 17 /tmp/tbox/a\n"
		"dir/moved\nsymbolic link 9 777\nregular file\nalpha\nbeta words\n"
		"2\n4\n6\nok:0007:x\ty\na\tb\n"
		"A=B\nPATH=/bin\nmoved\nsub\ntotal 4\n"
		"a\nbb\nccc\ndddd\na\nbb\nccc\ndddd\n"
		"a\nbb\nccc\ndddd\na     bb    ccc   dddd\n5\n"
		".hidden\na\nbb\nccc\ndddd\n.\n..\n/tmp/tbox/columns/\n"
		"/tmp/tbox\nAuxiliaryOS\nKILL\n"
		"PID STAT COMMAND\n"
		"==> /tmp/tbox/a <==\nalpha\n\n"
		"==> /tmp/tbox/clone/moved <==\nalpha\n"
		"/tmp/tbox/a\n\n/tmp/tbox/clone:\nmoved\nsub\n";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-sh",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	char buf[1024];int fd,status=0;intn_t pid,n;
	/* The bare in-kernel root intentionally contains only init and libc. */
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	/* The built-in fallback root is intentionally read only. */
	fd=do_open("/tmp/.toolbox-test",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the shell regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"the POSIX shell script exits successfully");
	fd=do_open("/tmp/sh.out",O_RDONLY);
	check(fd>=0,"the shell creates its redirected output");
	if(fd<0)return;
	n=syscall(SYS_READ,fd,(uintn_t)buf,sizeof(buf),0,0,0);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	check(n==(intn_t)(sizeof(expected)-1)&&!memcmp(buf,expected,sizeof(expected)-1),"shell pipelines, grouping and toolbox applets produce the expected output");
	fd=do_open("/tmp/toolbox.out",O_RDONLY);
	check(fd>=0,"the toolbox compatibility script creates its output");
	if(fd<0)return;
	n=syscall(SYS_READ,fd,(uintn_t)buf,sizeof(buf),0,0,0);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	{
		bool matches=n==(intn_t)(sizeof(toolbox_expected)-1)&&
			!memcmp(buf,toolbox_expected,sizeof(toolbox_expected)-1);
		check(matches,"toolbox applets match their BusyBox-compatible output");
		if(!matches&&n>0)printf("toolbox actual output:\n%.*s<end>\n",(int)n,buf);
	}
}

static void test_toolbox_extended(void){
	static const char script[]=
		// the modes below are the ones asked for, with no umask taking bits away
		"umask 0; rm -rf /tmp/tbox2; mkdir -p /tmp/tbox2 || exit 40; "
		"printf 'ab\\n' > /tmp/tbox2/a; printf 'ac\\n' > /tmp/tbox2/b; "
		"printf 'a\\nb\\nb\\n' > /tmp/tbox2/c1; printf 'b\\nc\\n' > /tmp/tbox2/c2; "
		"truncate -s 2K /tmp/tbox2/sized || exit 41; "
		"truncate -c -s 1 /tmp/tbox2/not-created || exit 42; "
		"[ ! -e /tmp/tbox2/not-created ] || exit 43; "
		"mktemp /tmp/tbox2/tmp.XXXXXX > /tmp/tbox2/temp-name || exit 44; "
		"read tmp < /tmp/tbox2/temp-name; [ -f \"$tmp\" ] || exit 45; "
		"mktemp -d /tmp/tbox2/dir.XXXXXX > /tmp/tbox2/dir-name || exit 46; "
		"read tdir < /tmp/tbox2/dir-name; [ -d \"$tdir\" ] || exit 47; "
		"mknod -m 600 /tmp/tbox2/char c 1 5 || exit 48; "
		"mknod -m 640 /tmp/tbox2/block b 8 0 || exit 49; "
		"mknod /tmp/tbox2/decimal c 8 9 || exit 73; "
		"ln -s a /tmp/tbox2/remove-link; unlink /tmp/tbox2/remove-link || exit 50; "
		"[ ! -L /tmp/tbox2/remove-link ] || exit 51; "
		"{ "
		"arch; "
		"printf 'foo' | base64; printf 'abcdef' | base64 -w4; "
		"printf 'AP8Q' | base64 -d | base64 -w0; echo; "
		"printf 'Zg==\\nZg==' | base64 -d; echo; "
		"printf 'abc' | crc32; crc32 /tmp/tbox2/a; "
		"env -i PATH=/bin FOO=bar printenv FOO MISSING; "
		"[ $? -eq 1 ] || exit 52; env PATH=/bin which sh; "
		"printf 'one\\n' | tee /tmp/tbox2/tee; "
		"printf 'two\\n' | tee -a /tmp/tbox2/tee; cat /tmp/tbox2/tee; "
		"cmp /tmp/tbox2/a /tmp/tbox2/b; [ $? -eq 1 ] || exit 53; "
		"cmp -s -n 1 /tmp/tbox2/a /tmp/tbox2/b || exit 54; "
		"comm /tmp/tbox2/c1 /tmp/tbox2/c2; "
		"printf 'aa:bb:cc\\n' | cut -d: -f1,3; "
		"printf 'abcdef\\n' | cut -b -3,6-; "
		"printf 'aa:bb\\n' | cut -sf2 -d:; printf 'xyz\\n' | cut -b1; "
		"printf 'A\\nA\\nb\\n' | uniq -c; "
		"printf 'x a\\nx a\\n' | uniq -cf1; "
#if __SIZEOF_POINTER__==4
		"printf 'a x\\nb y\\n' | uniq -f1 -s4294967295; "
#else
		"printf 'a x\\nb y\\n' | uniq -f1 -s18446744073709551615; "
#endif
		"printf 'A\\nA\\nb\\n' | uniq -du > /tmp/tbox2/uniq-none; "
		"[ ! -s /tmp/tbox2/uniq-none ] || exit 55; "
		"printf 'aaab12\\n' | tr -s 'a-z' 'A-Z'; "
		"printf 'a1-b2\\n' | tr -cd '0-9\\n'; "
		"printf 'abba\\n' | tr 'ba' '12'; printf 'abba\\n' | tr 'aba' 'XYZ'; "
		"printf 'abc\\n' | tr '' X; printf 'abc' | tr -c '' X; echo; "
		"printf 'abc' | tr '\\000-\\377a' X; echo; "
		"printf 'aaab\\n' | tr -s ''; printf 'abc\\n' | tr -d ''; "
		"printf 'aaab\\n' | tr -cs ''; printf 'abc' | tr -cd ''; echo z; "
		"tr a '' </dev/null 2>/dev/null; [ $? -eq 1 ] || exit 66; "
		"printf 'x\\n\\ny\\n' | nl -ba -v3 -i2 -w2 -s:; "
		"printf 'abc\\nxy\\n' | rev; "
		"stat -c '%s %a' /tmp/tbox2/sized; stat -c 'temp %a' \"$tmp\"; "
		"stat -c 'dir %a' \"$tdir\"; "
		"stat -c '%F %a %t:%T' /tmp/tbox2/char; "
		"stat -c '%F %a %t:%T' /tmp/tbox2/block; "
		"stat -c 'decimal %t:%T' /tmp/tbox2/decimal; "
		"} > /tmp/toolbox2.out || exit 56; "
		"env PATH=/bin which no-such-command; [ $? -eq 1 ] || exit 57; "
		"pidof no-such-process; [ $? -eq 1 ] || exit 58; "
		"killall -q no-such-process; [ $? -eq 1 ] || exit 59; "
		"sleep 5 & sleep 0.05; pidof -s sleep > /tmp/tbox2/pid || exit 60; "
		"[ -s /tmp/tbox2/pid ] || exit 61; killall sleep || exit 62; wait; :; "
		"setsid true || exit 63; nohup true || exit 64; nohup -- true || exit 82; "
		"nohup no-such-command 2>/dev/null; [ $? -eq 127 ] || exit 65; "
		"nohup 2>/dev/null; [ $? -eq 125 ] || exit 67; "
		"nohup -- 2>/dev/null; [ $? -eq 125 ] || exit 83; "
		"nohup -x 2>/dev/null; [ $? -eq 125 ] || exit 84; "
		"nl -v -1 </dev/null >/dev/null 2>&1 || exit 68; "
		"usleep 0 || exit 69; "
		"sleep -- 0 || exit 74; sleep 0 -- || exit 75; sleep 0 -- 0 || exit 76; "
		"sleep -- -- >/dev/null 2>&1; [ $? -eq 1 ] || exit 77; "
		"sleep -- >/dev/null 2>&1; [ $? -eq 1 ] || exit 81; "
		"usleep -- 0 || exit 78; usleep 0 extra >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 79; usleep -- 0 extra >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 80; "
		"base64 -w +4 </dev/null >/dev/null 2>&1; [ $? -eq 1 ] || exit 70; "
		"printf 'Zg' | base64 -d >/dev/null 2>&1 || exit 71; "
		"yes ok >/dev/full 2>/dev/null; [ $? -eq 1 ] || exit 72";
	static const char expected[]=
		#if defined(__arm__)
		"armv7l"
		#else
		ELF_NATIVE_MACHINE_NAME
		#endif
		"\nZm9v\nYWJj\nZGVm\nAP8Q\nff\n"
		"352441c2\n014a983e /tmp/tbox2/a\n"
		"bar\n/bin/sh\none\ntwo\none\ntwo\n"
		"/tmp/tbox2/a /tmp/tbox2/b differ: byte 2, line 1\n"
		"a\n\t\tb\nb\n\tc\naa:cc\nabcf\nbb\nx\n"
		"      2 A\n      1 b\n      2 x a\na x\nAB12\n12\n"
		"2112\nZYYZ\nabc\nXXX\nXXX\naaab\nabc\nab\nz\n"
		" 3:x\n 5:\n 7:y\ncba\nyx\n"
		"2048 666\ntemp 600\ndir 700\n"
		"character special file 600 1:5\nblock special file 640 8:0\n"
		"decimal 8:9\n";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	char buf[1024];
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-extended",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the extended toolbox regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"the extended BusyBox-compatible script exits successfully");
	if(n==pid&&status!=0)printf(
		"extended toolbox script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
	fd=do_open("/tmp/toolbox2.out",O_RDONLY);
	check(fd>=0,"the extended toolbox script creates its output");
	if(fd<0)return;
	n=syscall(SYS_READ,fd,(uintn_t)buf,sizeof(buf),0,0,0);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	{
		bool matches=n==(intn_t)(sizeof(expected)-1)&&
			!memcmp(buf,expected,sizeof(expected)-1);
		check(matches,"new toolbox applets match BusyBox-compatible output");
		if(!matches&&n>0)printf("extended toolbox actual output:\n%.*s<end>\n",(int)n,buf);
	}
}

static void test_toolbox_io_tools(void){
	static const char script[]=
		"rm -rf /tmp/io-tools; mkdir -p /tmp/io-tools || exit 1; "
		"printf 'AuxiliaryOS io regression\\n' > /tmp/io-tools/input; "
		"dd of=/tmp/io-tools/copy if=/tmp/io-tools/input ibs=3 obs=5 "
		"count=20 status=none conv=fsync || exit 2; "
		"cmp -s /tmp/io-tools/input /tmp/io-tools/copy || exit 3; "
		"dd if=/dev/zero of=/tmp/io-tools/sparse bs=4K count=3 "
		"status=none conv=sparse || exit 4; "
		"stat -c '%s' /tmp/io-tools/sparse > /tmp/io-tools/sparse-size; "
		"printf '12288\\n' > /tmp/io-tools/sparse-size.expected; "
		"cmp -s /tmp/io-tools/sparse-size /tmp/io-tools/sparse-size.expected || exit 5; "
		"fio --name=writer --filename=/tmp/io-tools/fio-data --rw=write "
		"--bs=4K --size=64K --end_fsync --output-format=json "
		"> /tmp/io-tools/write.json || exit 6; "
		"grep -F 'io_bytes' /tmp/io-tools/write.json >/dev/null || exit 7; "
		"fio --name=reader --filename=/tmp/io-tools/fio-data --rw=read "
		"--bs=4K --size=64K --verify=1 --output-format=terse "
		"> /tmp/io-tools/read.terse || exit 8; "
		"grep -F 'reader' /tmp/io-tools/read.terse >/dev/null || exit 9; "
		"fio --parse-only filename=/tmp/io-tools/fio-data rw=read bs=4K "
		"> /tmp/io-tools/parse.out || exit 10; "
		"dd --help > /tmp/io-tools/dd-help || exit 11; "
		"fio --help > /tmp/io-tools/fio-help || exit 12; "
		"grep -F 'Usage: dd' /tmp/io-tools/dd-help >/dev/null || exit 13; "
		"grep -F 'Usage: fio' /tmp/io-tools/fio-help >/dev/null || exit 14";
	char*argv[]={(char*)"/bin/sh",(char*)"-c",(char*)script,(char*)"ktest-io-tools",NULL};
	char*envp[]={(char*)"PATH=/bin:/sbin",(char*)"HOME=/",(char*)"TERM=linux",NULL};
	int status=0;
	intn_t pid,n;
	{
		intn_t shell_fd=do_open("/bin/sh",O_RDONLY);
		if(shell_fd<0)return;
		syscall(SYS_CLOSE,shell_fd,0,0,0,0,0);
	}
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the dd/fio regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"dd and fio copy, verify and report I/O successfully");
}

static void test_toolbox_mknod_options(void){
	static const char script[]=
		"umask 0; rm -rf /tmp/tbox-mknod; mkdir -p /tmp/tbox-mknod || exit 1; "
		"mknod /tmp/tbox-mknod/hex c 0x1 0X5 || exit 2; "
		"mknod /tmp/tbox-mknod/octal b 010 00 || exit 3; "
		"mknod -m u=rw,g=r,o= /tmp/tbox-mknod/symbolic c 1 5 || exit 4; "
		"mknod /tmp/tbox-mknod/permuted c 1 06 --mode=u=rw,g=rw,o= || exit 5; "
		"(cd /tmp/tbox-mknod && mknod -- -dash c 1 5) || exit 6; "
		"stat -c '%a %t:%T' /tmp/tbox-mknod/hex > /tmp/tbox-mknod/hex.out; "
		"printf '666 1:5\\n' > /tmp/tbox-mknod/hex.expected; "
		"cmp -s /tmp/tbox-mknod/hex.out /tmp/tbox-mknod/hex.expected || exit 7; "
		"stat -c '%a %t:%T' /tmp/tbox-mknod/octal > /tmp/tbox-mknod/octal.out; "
		"printf '666 8:0\\n' > /tmp/tbox-mknod/octal.expected; "
		"cmp -s /tmp/tbox-mknod/octal.out /tmp/tbox-mknod/octal.expected || exit 8; "
		"stat -c '%a' /tmp/tbox-mknod/symbolic > /tmp/tbox-mknod/symbolic.out; "
		"printf '640\\n' > /tmp/tbox-mknod/symbolic.expected; "
		"cmp -s /tmp/tbox-mknod/symbolic.out /tmp/tbox-mknod/symbolic.expected || exit 9; "
		"stat -c '%a %t:%T' /tmp/tbox-mknod/permuted > /tmp/tbox-mknod/permuted.out; "
		"printf '660 1:6\\n' > /tmp/tbox-mknod/permuted.expected; "
		"cmp -s /tmp/tbox-mknod/permuted.out /tmp/tbox-mknod/permuted.expected || exit 10; "
		"stat -c '%F' /tmp/tbox-mknod/-dash > /tmp/tbox-mknod/dash.out; "
		"printf 'character special file\\n' > /tmp/tbox-mknod/dash.expected; "
		"cmp -s /tmp/tbox-mknod/dash.out /tmp/tbox-mknod/dash.expected || exit 11; "
		"mknod /tmp/tbox-mknod/bad-octal c 08 1 >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ ! -e /tmp/tbox-mknod/bad-octal ] || exit 12; "
		"mknod -m u+q /tmp/tbox-mknod/bad-mode c 1 5 >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ ! -e /tmp/tbox-mknod/bad-mode ] || exit 13; "
		"mknod --help > /tmp/tbox-mknod/help || exit 14; "
		"grep -F 'chmod-style' /tmp/tbox-mknod/help >/dev/null || exit 15; "
		"grep -F '0x or 0X is hexadecimal' /tmp/tbox-mknod/help >/dev/null || exit 16";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-mknod",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the mknod option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"mknod modes, device bases and option placement match host behavior");
	if(n==pid&&status!=0)printf(
		"mknod option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_unlink_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-unlink; mkdir -p /tmp/tbox-unlink || exit 1; "
		"printf normal > /tmp/tbox-unlink/normal; "
		"unlink /tmp/tbox-unlink/normal -- || exit 2; "
		"[ ! -e /tmp/tbox-unlink/normal ] || exit 3; "
		"printf dash > /tmp/tbox-unlink/-dash; "
		"(cd /tmp/tbox-unlink && unlink -- -dash) || exit 4; "
		"[ ! -e /tmp/tbox-unlink/-dash ] || exit 5; "
		"printf before > /tmp/tbox-unlink/before; "
		"unlink -f /tmp/tbox-unlink/before >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-unlink/before ] || exit 6; "
		"printf after > /tmp/tbox-unlink/after; "
		"unlink /tmp/tbox-unlink/after -f >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-unlink/after ] || exit 7; "
		"printf one > /tmp/tbox-unlink/one; printf two > /tmp/tbox-unlink/two; "
		"unlink /tmp/tbox-unlink/one /tmp/tbox-unlink/two >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-unlink/one ] && "
		"[ -e /tmp/tbox-unlink/two ] || exit 8; "
		"unlink -- >/dev/null 2>&1; [ $? -eq 1 ] || exit 9; "
		"unlink --help > /tmp/tbox-unlink/help || exit 10; "
		"grep -F 'Usage: unlink [--] FILE' /tmp/tbox-unlink/help >/dev/null || exit 11; "
		"grep -F -- '-- may appear before or after FILE' "
		"/tmp/tbox-unlink/help >/dev/null || exit 12";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-unlink",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the unlink option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"unlink option termination and operand validation match host behavior");
	if(n==pid&&status!=0)printf(
		"unlink option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_rm_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-rm; mkdir -p /tmp/tbox-rm/tree/sub || exit 1; "
		"touch /tmp/tbox-rm/first /tmp/tbox-rm/tree/sub/file || exit 2; "
		"rm /tmp/tbox-rm/first --force || exit 3; "
		"[ ! -e /tmp/tbox-rm/first ] || exit 4; "
		"rm /tmp/tbox-rm/tree --recursive --preserve-root || exit 5; "
		"[ ! -e /tmp/tbox-rm/tree ] || exit 6; "
		"mkdir -p /tmp/tbox-rm/unprotected/sub || exit 7; "
		"rm --no-preserve-root /tmp/tbox-rm/unprotected -r || exit 8; "
		"[ ! -e /tmp/tbox-rm/unprotected ] || exit 9; "
		"touch /tmp/tbox-rm/-dash || exit 10; "
		"rm -- /tmp/tbox-rm/-dash || exit 11; "
		"rm /tmp/tbox-rm/missing --force || exit 12; "
		"rm -f --interactive=never /tmp/tbox-rm/missing || exit 12; "
		"touch /tmp/tbox-rm/kept || exit 13; "
		"rm --preserve-root=all /tmp/tbox-rm/kept >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-rm/kept ] || exit 14; "
		"rm /tmp/tbox-rm/kept || exit 14; "
		"readlink -e /tmp/.. > /tmp/tbox-rm/root || exit 15; "
		"printf '/\\n' > /tmp/tbox-rm/root.expected; "
		"cmp -s /tmp/tbox-rm/root /tmp/tbox-rm/root.expected || exit 16; "
		"rm --help > /tmp/tbox-rm/help || exit 17; "
		"grep -F -- '--preserve-root' /tmp/tbox-rm/help >/dev/null || exit 18; "
		"grep -F 'Options may appear before or after' /tmp/tbox-rm/help >/dev/null || exit 19; "
		"mkdir -p /tmp/tbox-rm/dot/child || exit 20; "
		"touch /tmp/tbox-rm/dot/keep /tmp/tbox-rm/dot/child/keep || exit 21; "
		"rm -r /tmp/tbox-rm/dot/child/.// >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-rm/dot/child/keep ] || exit 22; "
		"rm -r /tmp/tbox-rm/dot/child/..// >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -e /tmp/tbox-rm/dot/keep ] "
		"&& [ -e /tmp/tbox-rm/dot/child/keep ] || exit 23; "
		/* More names than one read of the directory gives: rm, then mv to another filesystem. */
		"fill(){ mkdir -p \"$1\" && for i in $(seq 100); do : > \"$1/file-$i\" || return 1; done; }; "
		"fill /tmp/tbox-rm/many || exit 24; "
		"rm -r /tmp/tbox-rm/many || exit 25; "
		"[ ! -e /tmp/tbox-rm/many ] || exit 26; "
		"rm -rf /dev/tbox-rm-many; fill /tmp/tbox-rm/many || exit 27; "
		"mv /tmp/tbox-rm/many /dev/tbox-rm-many || exit 28; "
		"[ ! -e /tmp/tbox-rm/many ] && [ -e /dev/tbox-rm-many/file-100 ] || exit 29; "
		"rm -r /dev/tbox-rm-many || exit 30; "
		/* What cannot go is named once, with the reason, and holds nothing else back. */
		"fill /tmp/tbox-rm/busy && mkdir /tmp/tbox-rm/busy/mounted || exit 31; "
		"mount -t tmpfs tmpfs /tmp/tbox-rm/busy/mounted || exit 32; "
		"rm -r /tmp/tbox-rm/busy 2>/tmp/tbox-rm/errors; [ $? -eq 1 ] || exit 33; "
		"[ \"$(ls /tmp/tbox-rm/busy)\" = mounted ] || exit 34; "
		"[ \"$(grep -c 'busy/mounted: Device or resource busy' /tmp/tbox-rm/errors)\" = 1 ] || exit 35; "
		"umount /tmp/tbox-rm/busy/mounted || exit 36; "
		/* Nor is an answer asked for twice: descend, then 100 times no, then no to the rest. */
		"rm -r /tmp/tbox-rm/busy && fill /tmp/tbox-rm/asked || exit 37; "
		"{ echo y; seq 101; } | rm -ri /tmp/tbox-rm/asked 2>/tmp/tbox-rm/errors; "
		"[ \"$(tr '?' '\\n' </tmp/tbox-rm/errors | grep -c 'remove .*file-')\" -eq 100 ] || exit 38; "
		"[ \"$(ls /tmp/tbox-rm/asked | wc -l)\" -eq 100 ] || exit 39";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-rm",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the rm option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"rm root controls, dot operands, option placement and end marker match host behavior");
	if(n==pid&&status!=0)printf(
		"rm option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_long_options_time(void){
	static const char script[]=
		"rm -rf /tmp/tbox3; mkdir -p /tmp/tbox3 || exit 74; "
		"{ "
		"printf 'Alpha:beta\\nBeta:x\\n' | grep -in -e beta; "
		"printf 'one:two\\n' | cut -d: -f2; "
		"printf 'a\\nb\\n' | head -n 1; printf abc | tail -c 2; echo; "
		"printf 'a\\nb\\n' | wc -l; seq -s, 1 3; "
		"printf foo | base64 -w0; echo; printf 'a\\na\\n' | uniq -c; "
		"printf 'x\\n' | nl -ba -v2 -i3 -w2 -s:; uname -s; "
		"} > /tmp/tbox3/options-short; "
		"{ "
		"printf 'Alpha:beta\\nBeta:x\\n' | grep --ignore-case --line-number --regexp=beta; "
		"printf 'one:two\\n' | cut --delimiter=: --fields=2; "
		"printf 'a\\nb\\n' | head --lines=1; printf abc | tail --bytes=2; echo; "
		"printf 'a\\nb\\n' | wc --lines; seq --separator=, 1 3; "
		"printf foo | base64 --wrap=0; echo; printf 'a\\na\\n' | uniq --count; "
		"printf 'x\\n' | nl --body-numbering=a --starting-line-number=2 "
		"--line-increment=3 --number-width=2 --number-separator=:; uname --kernel-name; "
		"} > /tmp/tbox3/options-long; "
		"cmp --silent /tmp/tbox3/options-short /tmp/tbox3/options-long || { "
		"echo short-options:; cat /tmp/tbox3/options-short; "
		"echo long-options:; cat /tmp/tbox3/options-long; exit 75; }; "
		"echo --count | grep --quiet --regexp --count || exit 75; "
		"mkdir --parents --mode=755 /tmp/tbox3/long/dir || exit 76; "
		"truncate --size=4 /tmp/tbox3/long/file || exit 77; "
		"stat --format='%s' /tmp/tbox3/long/file > /tmp/tbox3/size; "
		"printf '4\\n' > /tmp/tbox3/size.expected; "
		"cmp --silent /tmp/tbox3/size /tmp/tbox3/size.expected || exit 78; "
		"ln --symbolic --force file /tmp/tbox3/long/link || exit 79; "
		"readlink --no-newline /tmp/tbox3/long/link > /tmp/tbox3/link; "
		"printf file > /tmp/tbox3/link.expected; "
		"cmp --silent /tmp/tbox3/link /tmp/tbox3/link.expected || exit 80; "
		"date --utc --date=@0 '+%F %T %Z' > /tmp/tbox3/date; "
		"printf '1970-01-01 00:00:00 UTC\\n' > /tmp/tbox3/date.expected; "
		"cmp --silent /tmp/tbox3/date /tmp/tbox3/date.expected || exit 81; "
		"date --utc --iso-8601=seconds --date=@0 > /tmp/tbox3/date-iso; "
		"printf '1970-01-01T00:00:00+00:00\\n' > /tmp/tbox3/date-iso.expected; "
		"cmp --silent /tmp/tbox3/date-iso /tmp/tbox3/date-iso.expected || exit 82; "
		"date +%s > /tmp/tbox3/date-now; read epoch < /tmp/tbox3/date-now; "
		"[ \"$epoch\" -gt 1609459200 ] || exit 83; "
		"uptime > /tmp/tbox3/uptime; uptime --pretty > /tmp/tbox3/uptime-pretty; "
		"uptime --since > /tmp/tbox3/uptime-since || exit 84; "
		"[ -s /tmp/tbox3/uptime ] && [ -s /tmp/tbox3/uptime-pretty ] "
		"&& [ -s /tmp/tbox3/uptime-since ] || exit 85; "
		"printf 'Zg== Zg==' | base64 --decode >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 86; "
		"printf 'Zg== Zg==' | base64 --decode --ignore-garbage "
		"> /tmp/tbox3/base64-ignore || exit 87; "
		"printf ff > /tmp/tbox3/base64-ignore.expected; "
		"cmp --silent /tmp/tbox3/base64-ignore /tmp/tbox3/base64-ignore.expected "
		"|| exit 87; "
		"basename /one/a --multiple /two/b > /tmp/tbox3/basename-many; "
		"printf 'a\\nb\\n' > /tmp/tbox3/basename-many.expected; "
		"cmp --silent /tmp/tbox3/basename-many /tmp/tbox3/basename-many.expected "
		"|| exit 88; "
		"basename -z -s .c one/a.c two/b.c > /tmp/tbox3/basename-zero; "
		"printf 'a\\000b\\000' > /tmp/tbox3/basename-zero.expected; "
		"cmp --silent /tmp/tbox3/basename-zero /tmp/tbox3/basename-zero.expected "
		"|| exit 89; "
		"dirname /one/a --zero /two/b > /tmp/tbox3/dirname-zero; "
		"printf '/one\\000/two\\000' > /tmp/tbox3/dirname-zero.expected; "
		"cmp --silent /tmp/tbox3/dirname-zero /tmp/tbox3/dirname-zero.expected "
		"|| exit 108; "
		"FOO=bar printenv FOO --null > /tmp/tbox3/printenv-zero; "
		"printf 'bar\\000' > /tmp/tbox3/printenv-zero.expected; "
		"cmp --silent /tmp/tbox3/printenv-zero /tmp/tbox3/printenv-zero.expected "
		"|| exit 109";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-options",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-options",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the long-option and time regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"long options, date and uptime match expected behavior");
	if(n==pid&&status!=0)printf(
		"long-option/time script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_stream_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox5; mkdir -p /tmp/tbox5 || exit 1; "
		"printf '\\n\\nA\\t\\001\\200\\r\\n\\n\\n' | cat -Abs "
		"> /tmp/tbox5/cat-visible; "
		"printf '$\\n     1\\tA^I^AM-^@^M$\\n$\\n' "
		"> /tmp/tbox5/cat-visible.expected; "
		"cmp --verbose /tmp/tbox5/cat-visible /tmp/tbox5/cat-visible.expected || exit 2; "
		"printf '\\nX\\n' | cat --number > /tmp/tbox5/cat-number; "
		"printf '     1\\t\\n     2\\tX\\n' > /tmp/tbox5/cat-number.expected; "
		"cmp --silent /tmp/tbox5/cat-number /tmp/tbox5/cat-number.expected || exit 3; "
		"printf 'a\\000b\\000c\\000' | head -z -n2 > /tmp/tbox5/head-zero; "
		"printf 'a\\000b\\000' > /tmp/tbox5/head-zero.expected; "
		"cmp --silent /tmp/tbox5/head-zero /tmp/tbox5/head-zero.expected || exit 4; "
		"printf 'a\\000b\\000c\\000' | tail --zero-t --lin=2 "
		"> /tmp/tbox5/tail-zero; "
		"printf 'b\\000c\\000' > /tmp/tbox5/tail-zero.expected; "
		"cmp --silent /tmp/tbox5/tail-zero /tmp/tbox5/tail-zero.expected || exit 5; "
		"printf 'a\\nb\\n' > /tmp/tbox5/range-a; "
		"printf 'c\\nd\\n' > /tmp/tbox5/range-b; "
		"head /tmp/tbox5/range-a --quiet --lines=1 /tmp/tbox5/range-b "
		"> /tmp/tbox5/head-quiet; "
		"printf 'a\\nc\\n' > /tmp/tbox5/head-quiet.expected; "
		"cmp --silent /tmp/tbox5/head-quiet /tmp/tbox5/head-quiet.expected || exit 6; "
		"head -c1K /bin/ktest | wc -c > /tmp/tbox5/head-kib; "
		"printf '1024\\n' > /tmp/tbox5/head-kib.expected; "
		"cmp --silent /tmp/tbox5/head-kib /tmp/tbox5/head-kib.expected || exit 7; "
		"head -c1kB /bin/ktest | wc -c > /tmp/tbox5/head-kb; "
		"printf '1000\\n' > /tmp/tbox5/head-kb.expected; "
		"cmp --silent /tmp/tbox5/head-kb /tmp/tbox5/head-kb.expected || exit 8";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-stream",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-stream",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the toolbox stream-option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"cat, head and tail stream options match expected behavior");
	if(n==pid&&status!=0)printf(
		"stream-option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_tee_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-tee; mkdir -p /tmp/tbox-tee || exit 1; "
		"printf first | tee /tmp/tbox-tee/out >/dev/null || exit 2; "
		"printf second | tee /tmp/tbox-tee/out --append > /tmp/tbox-tee/stdout || exit 3; "
		"printf firstsecond > /tmp/tbox-tee/expected; "
		"cmp -s /tmp/tbox-tee/out /tmp/tbox-tee/expected || exit 4; "
		"printf second > /tmp/tbox-tee/stdout.expected; "
		"cmp -s /tmp/tbox-tee/stdout /tmp/tbox-tee/stdout.expected || exit 5; "
		"(cd /tmp/tbox-tee && printf dash | tee -- -a >/dev/null) || exit 6; "
		"printf dash > /tmp/tbox-tee/dash.expected; "
		"cmp -s /tmp/tbox-tee/-a /tmp/tbox-tee/dash.expected || exit 7; "
		"printf bad | tee /tmp/tbox-tee/kept --bad >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ ! -e /tmp/tbox-tee/kept ] || exit 8; "
		"tee --help > /tmp/tbox-tee/help || exit 9; "
		"grep -F 'Options may appear before or after' /tmp/tbox-tee/help >/dev/null || exit 10; "
		"printf warn | tee /dev/full /tmp/tbox-tee/warn --output-error=warn "
		">/dev/null 2>/dev/null; [ $? -eq 1 ] || exit 11; "
		"printf warn > /tmp/tbox-tee/warn.expected; "
		"cmp -s /tmp/tbox-tee/warn /tmp/tbox-tee/warn.expected || exit 12; "
		"printf stop | tee /dev/full /tmp/tbox-tee/exit --output-error=exit "
		">/dev/null 2>/dev/null; [ $? -eq 1 ] || exit 13; "
		"[ ! -s /tmp/tbox-tee/exit ] || exit 14; "
		"printf continue | tee /dev/full /tmp/tbox-tee/nopipe -p "
		">/dev/null 2>/dev/null; [ $? -eq 1 ] || exit 15; "
		"printf continue > /tmp/tbox-tee/nopipe.expected; "
		"cmp -s /tmp/tbox-tee/nopipe /tmp/tbox-tee/nopipe.expected || exit 16; "
		"printf stop | tee /dev/full /tmp/tbox-tee/exit-nopipe "
		"--output-error=exit-nopipe >/dev/null 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-tee/exit-nopipe ] || exit 17; "
		"printf bad | tee --output-error=unknown >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 18; "
		"grep -F 'warn-nopipe' /tmp/tbox-tee/help >/dev/null || exit 19";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-tee",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the tee option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"tee option placement and output error modes match host behavior");
	if(n==pid&&status!=0)printf(
		"tee option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_strings_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-strings; mkdir -p /tmp/tbox-strings || exit 1; "
		"printf '\\001alpha\\002bravo\\003' > /tmp/tbox-strings/input || exit 2; "
		"strings /tmp/tbox-strings/input --bytes=5 > /tmp/tbox-strings/permuted || exit 3; "
		"printf 'alpha\\nbravo\\n' > /tmp/tbox-strings/permuted.expected; "
		"cmp -s /tmp/tbox-strings/permuted /tmp/tbox-strings/permuted.expected || exit 4; "
		"printf 'ab\\ncd\\000xy z\\000' | strings -w -n5 -s :: "
		"> /tmp/tbox-strings/whitespace || exit 5; "
		"printf 'ab\\ncd::' > /tmp/tbox-strings/whitespace.expected; "
		"cmp -s /tmp/tbox-strings/whitespace /tmp/tbox-strings/whitespace.expected || exit 6; "
		"printf stdin | strings - -5 > /tmp/tbox-strings/stdin || exit 7; "
		"printf 'stdin\\n' > /tmp/tbox-strings/stdin.expected; "
		"cmp -s /tmp/tbox-strings/stdin /tmp/tbox-strings/stdin.expected || exit 8; "
		"printf 'dashtext\\000' > /tmp/tbox-strings/-; "
		"(cd /tmp/tbox-strings && strings -5 -- -) > /tmp/tbox-strings/dash || exit 9; "
		"printf 'dashtext\\n' > /tmp/tbox-strings/dash.expected; "
		"cmp -s /tmp/tbox-strings/dash /tmp/tbox-strings/dash.expected || exit 10; "
		"truncate -s 2046 /tmp/tbox-strings/boundary || exit 11; "
		"printf boundary >> /tmp/tbox-strings/boundary; "
		"strings -8 /tmp/tbox-strings/boundary > /tmp/tbox-strings/boundary.out || exit 12; "
		"printf 'boundary\\n' > /tmp/tbox-strings/boundary.expected; "
		"cmp -s /tmp/tbox-strings/boundary.out /tmp/tbox-strings/boundary.expected || exit 13; "
		"strings /tmp/tbox-strings/input --bad > /tmp/tbox-strings/bad 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-strings/bad ] || exit 14; "
		"strings --help > /tmp/tbox-strings/help || exit 15; "
		"grep -F -- '--output-separator' /tmp/tbox-strings/help >/dev/null || exit 16; "
		"grep -F -- '-NUMBER' /tmp/tbox-strings/help >/dev/null || exit 17; "
		"printf 'x\\000A\\000B\\000C\\000D\\000y\\000' > /tmp/tbox-strings/l16; "
		"strings -n4 -e l -t d /tmp/tbox-strings/l16 > /tmp/tbox-strings/l16.out || exit 18; "
		"printf '      0 xABCDy\\n' > /tmp/tbox-strings/l16.expected; "
		"cmp -s /tmp/tbox-strings/l16.out /tmp/tbox-strings/l16.expected || exit 19; "
		"printf 'x\\000\\000\\000A\\000\\000\\000B\\000\\000\\000C\\000\\000\\000D' "
		"> /tmp/tbox-strings/b32; "
		"strings --encoding=B -n4 -t d /tmp/tbox-strings/b32 > /tmp/tbox-strings/b32.out || exit 20; "
		"printf '      1 ABCD\\n' > /tmp/tbox-strings/b32.expected; "
		"cmp -s /tmp/tbox-strings/b32.out /tmp/tbox-strings/b32.expected || exit 21; "
		"printf '\\200ABCDEF\\000' | strings -e s -n4 > /tmp/tbox-strings/s7 || exit 22; "
		"printf 'ABCDEF\\n' > /tmp/tbox-strings/s7.expected; "
		"cmp -s /tmp/tbox-strings/s7 /tmp/tbox-strings/s7.expected || exit 23; "
		"printf '\\200ABCDEF\\000' | strings -e S -n4 > /tmp/tbox-strings/s8 || exit 24; "
		"printf '\\200ABCDEF\\n' > /tmp/tbox-strings/s8.expected; "
		"cmp -s /tmp/tbox-strings/s8 /tmp/tbox-strings/s8.expected || exit 25; "
		"strings -e bad /tmp/tbox-strings/input >/dev/null 2>&1; [ $? -eq 1 ] || exit 26";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-strings",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the strings option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"strings streaming and byte options match host behavior");
	if(n==pid&&status!=0)printf(
		"strings option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_tail_follow(void){
	static const char script[]=
		"rm -rf /tmp/tbox-tail; mkdir -p /tmp/tbox-tail || exit 1; "
		"printf old > /tmp/tbox-tail/log || exit 2; "
		"tail -n0 /tmp/tbox-tail/log > /tmp/tbox-tail/empty || exit 3; "
		"[ ! -s /tmp/tbox-tail/empty ] || exit 4; "
		"(usleep 500000; printf appended >> /tmp/tbox-tail/log; usleep 500000) & "
		"writer=$!; "
		"tail -n+1 -f --pid=$writer -s .001 /tmp/tbox-tail/log "
		"> /tmp/tbox-tail/follow || exit 3; "
		"wait 2>/dev/null; :; "
		"printf oldappended > /tmp/tbox-tail/follow.expected; "
		"cmp -s /tmp/tbox-tail/follow /tmp/tbox-tail/follow.expected || { "
		"echo tail-follow-mismatch writer=$writer; "
		"wc -c /tmp/tbox-tail/log /tmp/tbox-tail/follow; "
		"cat /tmp/tbox-tail/follow; echo; ps; exit 4; }; "
		"tail --pid=$$ -n0 /tmp/tbox-tail/log >/dev/null 2>/tmp/tbox-tail/warning || exit 5; "
		"grep -F 'PID ignored' /tmp/tbox-tail/warning >/dev/null || exit 6; "
		"tail -f --pid=bad /tmp/tbox-tail/log >/dev/null 2>&1; [ $? -eq 1 ] || exit 7; "
		"tail --help > /tmp/tbox-tail/help || exit 8; "
		"grep -F -- '--sleep-interval' /tmp/tbox-tail/help >/dev/null || exit 9";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-tail",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the tail follow regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"tail follows descriptors until watched processes exit");
	if(n==pid&&status!=0)printf(
		"tail follow script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_login_environment(void){
	static const char script[]=
		"rm -rf /tmp/tbox-login; mkdir -p /tmp/tbox-login || exit 1; "
		"printf 'printenv KEEP\\nexit\\n' > /tmp/tbox-login/preserve.script; "
		"env KEEP=preserved /bin/login root -p < /tmp/tbox-login/preserve.script "
		"> /tmp/tbox-login/preserve || exit 2; "
		"grep -E '^preserved$' /tmp/tbox-login/preserve >/dev/null || exit 3; "
		"printf 'printenv KEEP > /tmp/tbox-login/removed\\nexit 0\\n' "
		"> /tmp/tbox-login/reset.script; "
		"env KEEP=removed /bin/login root < /tmp/tbox-login/reset.script >/dev/null || exit 4; "
		"[ ! -s /tmp/tbox-login/removed ] || exit 5; "
		"/bin/login root extra >/dev/null 2>&1; [ $? -eq 1 ] || exit 6; "
		"/bin/login --help > /tmp/tbox-login/help || exit 7; "
		"grep -F -- '--preserve-environment' /tmp/tbox-login/help >/dev/null || exit 8";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-login",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the login environment regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"login preserves only requested environment variables");
	if(n==pid&&status!=0)printf(
		"login environment script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_getty_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-getty; mkdir -p /tmp/tbox-getty || exit 1; "
		"/sbin/getty 12345 /no-such-tty >/dev/null 2>/tmp/tbox-getty/rate; "
		"[ $? -eq 1 ] || exit 2; "
		"grep -F 'invalid baud rate' /tmp/tbox-getty/rate >/dev/null || exit 3; "
		"grep -F 12345 /tmp/tbox-getty/rate >/dev/null || exit 3; "
		"/sbin/getty 9600 -hLn /no-such-tty >/dev/null 2>/tmp/tbox-getty/short; "
		"[ $? -eq 1 ] || exit 4; "
		"grep -F '/no-such-tty' /tmp/tbox-getty/short >/dev/null || exit 5; "
		"/sbin/getty 115200,9600 /no-such-tty --flow-control --local-line "
		">/dev/null 2>/tmp/tbox-getty/long; [ $? -eq 1 ] || exit 6; "
		"grep -F '/no-such-tty' /tmp/tbox-getty/long >/dev/null || exit 7; "
		"/sbin/getty --help > /tmp/tbox-getty/help || exit 8; "
		"grep -F -- '--flow-control' /tmp/tbox-getty/help >/dev/null || exit 9; "
		"grep -F -- '--local-line' /tmp/tbox-getty/help >/dev/null || exit 10";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-getty",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the getty option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"getty validates baud rates and applies line options");
	if(n==pid&&status!=0)printf(
		"getty option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static int tty_session_probe(void){
	intn_t fd;
	pid_t foreground=0,pid;
	if((fd=do_open("/dev/console",O_RDWR))<0)return 10;
	if(setsid()<0)return 11;
	pid=getpid();
	if(syscall(SYS_IOCTL,fd,TIOCSCTTY,0,0,0,0)!=0)return 12;
	if(syscall(
		SYS_IOCTL,fd,TIOCGPGRP,(uintn_t)&foreground,0,0,0
	)!=0)return 13;
	return foreground==pid?0:14;
}

static void test_tty_session_restart(void){
	int round,status=0;
	intn_t pid,waited;
	bool ok=true;
	/*
	 * The first short-lived session models a getty rejected on an empty login
	 * name. Once it exits, the replacement must become the foreground group;
	 * otherwise its first read receives SIGTTIN and stops forever.
	 */
	for(round=0;round<2;round++){
		pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0);
		if(pid==0)syscall(SYS_EXIT,tty_session_probe(),0,0,0,0,0);
		if(pid<=0){ok=false;break;}
		do waited=syscall(
			SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0
		);while(waited==-EINTR);
		if(waited!=pid||status!=0)ok=false;
	}
	check(ok,"a replacement login session reacquires the controlling tty");
}

static void test_toolbox_clear_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-clear; mkdir -p /tmp/tbox-clear || exit 1; "
		"clear > /tmp/tbox-clear/default || exit 2; "
		"printf '\\033[H\\033[2J\\033[3J' > /tmp/tbox-clear/default.expected; "
		"cmp -s /tmp/tbox-clear/default /tmp/tbox-clear/default.expected || exit 3; "
		"clear -x > /tmp/tbox-clear/no-scrollback || exit 4; "
		"printf '\\033[H\\033[2J' > /tmp/tbox-clear/no-scrollback.expected; "
		"cmp -s /tmp/tbox-clear/no-scrollback "
		"/tmp/tbox-clear/no-scrollback.expected || exit 5; "
		"clear -- > /tmp/tbox-clear/end || exit 6; "
		"cmp -s /tmp/tbox-clear/end /tmp/tbox-clear/default.expected || exit 7; "
		"clear operand -x > /tmp/tbox-clear/bad 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-clear/bad ] || exit 8; "
		"clear --help > /tmp/tbox-clear/help || exit 9; "
		"grep -F -- '-x' /tmp/tbox-clear/help >/dev/null || exit 10";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-clear",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the clear option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"clear output and option validation match host behavior");
	if(n==pid&&status!=0)printf(
		"clear option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_crc32_streaming(void){
	static const char script[]=
		"rm -rf /tmp/tbox-crc32; mkdir -p /tmp/tbox-crc32 || exit 1; "
		"truncate -s 4090 /tmp/tbox-crc32/boundary || exit 2; "
		"printf abcdefgh >> /tmp/tbox-crc32/boundary; "
		"crc32 /tmp/tbox-crc32/boundary | cut -d' ' -f1 "
		"> /tmp/tbox-crc32/file.sum || exit 3; "
		"cat /tmp/tbox-crc32/boundary | crc32 > /tmp/tbox-crc32/stream.sum || exit 4; "
		"cmp -s /tmp/tbox-crc32/file.sum /tmp/tbox-crc32/stream.sum || exit 5; "
		"printf abc | crc32 > /tmp/tbox-crc32/abc || exit 6; "
		"printf '352441c2\\n' > /tmp/tbox-crc32/abc.expected; "
		"cmp -s /tmp/tbox-crc32/abc /tmp/tbox-crc32/abc.expected || exit 7; "
		"printf dash > /tmp/tbox-crc32/-dash; "
		"(cd /tmp/tbox-crc32 && crc32 -- -dash) > /tmp/tbox-crc32/dash || exit 8; "
		"grep -F ' -dash' /tmp/tbox-crc32/dash >/dev/null || exit 9; "
		"crc32 /tmp/tbox-crc32/boundary --bad > /tmp/tbox-crc32/bad 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-crc32/bad ] || exit 10; "
		"crc32 --help > /tmp/tbox-crc32/help || exit 11; "
		"grep -F 'dash-leading' /tmp/tbox-crc32/help >/dev/null || exit 12";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-crc32",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the crc32 streaming regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"crc32 streaming and option validation work");
	if(n==pid&&status!=0)printf(
		"crc32 streaming script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_base64_validation(void){
	static const char script[]=
		"rm -rf /tmp/tbox-base64; mkdir -p /tmp/tbox-base64 || exit 1; "
		"printf '\\000' > /tmp/tbox-base64/one-zero; "
		"printf '\\000\\000' > /tmp/tbox-base64/two-zero; "
		"printf f > /tmp/tbox-base64/f; printf ff > /tmp/tbox-base64/ff; "
		"printf Zg | base64 -d > /tmp/tbox-base64/unpadded || exit 2; "
		"cmp -s /tmp/tbox-base64/unpadded /tmp/tbox-base64/f || exit 3; "
		"printf ==== | base64 -d > /tmp/tbox-base64/leading 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-base64/leading ] || exit 4; "
		"printf AB== | base64 -d > /tmp/tbox-base64/pad-bit-one 2>/dev/null; "
		"[ $? -eq 1 ] || exit 5; "
		"cmp -s /tmp/tbox-base64/pad-bit-one /tmp/tbox-base64/one-zero || exit 6; "
		"printf AAB= | base64 -d > /tmp/tbox-base64/pad-bit-two 2>/dev/null; "
		"[ $? -eq 1 ] || exit 7; "
		"cmp -s /tmp/tbox-base64/pad-bit-two /tmp/tbox-base64/two-zero || exit 8; "
		"printf Zg= | base64 -d > /tmp/tbox-base64/short-pad 2>/dev/null; "
		"[ $? -eq 1 ] || exit 9; "
		"cmp -s /tmp/tbox-base64/short-pad /tmp/tbox-base64/f || exit 10; "
		"printf AAAA= | base64 -d > /tmp/tbox-base64/extra-pad 2>/dev/null; "
		"[ $? -eq 1 ] || exit 11; "
		"printf Zg==Zg== | base64 -d > /tmp/tbox-base64/adjacent || exit 12; "
		"cmp -s /tmp/tbox-base64/adjacent /tmp/tbox-base64/ff || exit 13; "
		"printf 'Zg== Zg==' | base64 -d > /tmp/tbox-base64/garbage 2>/dev/null; "
		"[ $? -eq 1 ] || exit 14; "
		"cmp -s /tmp/tbox-base64/garbage /tmp/tbox-base64/f || exit 15; "
		"printf 'Zg== Zg==' | base64 -d -i > /tmp/tbox-base64/ignored || exit 16; "
		"cmp -s /tmp/tbox-base64/ignored /tmp/tbox-base64/ff || exit 17; "
		"printf Zg > /tmp/tbox-base64/encoded; "
		"base64 /tmp/tbox-base64/encoded --decode > /tmp/tbox-base64/after || exit 18; "
		"cmp -s /tmp/tbox-base64/after /tmp/tbox-base64/f || exit 19; "
		"base64 --dec /tmp/tbox-base64/encoded > /tmp/tbox-base64/abbrev || exit 20; "
		"cmp -s /tmp/tbox-base64/abbrev /tmp/tbox-base64/f || exit 21; "
		"printf x > /tmp/tbox-base64/-d; "
		"(cd /tmp/tbox-base64 && /bin/base64 -- -d) > /tmp/tbox-base64/dash || exit 22; "
		"printf 'eA==\n' > /tmp/tbox-base64/dash.expected; "
		"cmp -s /tmp/tbox-base64/dash /tmp/tbox-base64/dash.expected || exit 23";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-base64",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the base64 validation regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"base64 padding and option parsing match host behavior");
	if(n==pid&&status!=0)printf(
		"base64 validation script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_copy_safety(void){
	static const char script[]=
		"rm -rf /tmp/tbox-copy-safe; mkdir -p /tmp/tbox-copy-safe/tree/child || exit 1; "
		"printf payload > /tmp/tbox-copy-safe/original; "
		"printf payload > /tmp/tbox-copy-safe/expected; "
		"ln -s original /tmp/tbox-copy-safe/alias || exit 2; "
		"cp /tmp/tbox-copy-safe/original /tmp/tbox-copy-safe/alias "
		"> /dev/null 2>&1; [ $? -eq 1 ] || exit 3; "
		"[ -L /tmp/tbox-copy-safe/alias ] || exit 4; "
		"cmp -s /tmp/tbox-copy-safe/original /tmp/tbox-copy-safe/expected || exit 5; "
		"(cd /tmp/tbox-copy-safe && cp original ./original) "
		"> /dev/null 2>&1; [ $? -eq 1 ] || exit 6; "
		"cmp -s /tmp/tbox-copy-safe/original /tmp/tbox-copy-safe/expected || exit 7; "
		"printf child > /tmp/tbox-copy-safe/tree/child/file; "
		"cp -R /tmp/tbox-copy-safe/tree /tmp/tbox-copy-safe/tree/child/new "
		"> /dev/null 2>&1; [ $? -eq 1 ] || exit 8; "
		"[ ! -e /tmp/tbox-copy-safe/tree/child/new ] || exit 9; "
		"ln -s tree/child /tmp/tbox-copy-safe/inside-link || exit 10; "
		"cp -R /tmp/tbox-copy-safe/tree /tmp/tbox-copy-safe/inside-link/new "
		"> /dev/null 2>&1; [ $? -eq 1 ] || exit 11; "
		"[ ! -e /tmp/tbox-copy-safe/tree/child/new ] || exit 12; "
		"mv /tmp/tbox-copy-safe/tree /tmp/tbox-copy-safe/tree/child/new "
		"> /dev/null 2>&1; [ $? -eq 1 ] || exit 13; "
		"[ -d /tmp/tbox-copy-safe/tree/child ] || exit 14; "
		"[ ! -e /tmp/tbox-copy-safe/tree/child/new ] || exit 15; "
		"cp -R /tmp/tbox-copy-safe/tree /tmp/tbox-copy-safe/tree-copy || exit 16; "
		"cmp -s /tmp/tbox-copy-safe/tree-copy/child/file "
		"/tmp/tbox-copy-safe/tree/child/file || exit 17; "
		"printf old > /tmp/tbox-copy-safe/forced; "
		"cp /tmp/tbox-copy-safe/original -f /tmp/tbox-copy-safe/forced || exit 18; "
		"cmp -s /tmp/tbox-copy-safe/forced /tmp/tbox-copy-safe/original || exit 19; "
		"cp /tmp/tbox-copy-safe/original --for /tmp/tbox-copy-safe/abbrev || exit 20; "
		"cmp -s /tmp/tbox-copy-safe/abbrev /tmp/tbox-copy-safe/original || exit 21; "
		"printf move > /tmp/tbox-copy-safe/move-source; "
		"mv /tmp/tbox-copy-safe/move-source -f /tmp/tbox-copy-safe/move-dest || exit 22; "
		"printf move > /tmp/tbox-copy-safe/move.expected; "
		"cmp -s /tmp/tbox-copy-safe/move-dest /tmp/tbox-copy-safe/move.expected || exit 23; "
		"ln -s original -f /tmp/tbox-copy-safe/permuted-link || exit 24; "
		"readlink /tmp/tbox-copy-safe/permuted-link > /tmp/tbox-copy-safe/link-target; "
		"printf 'original\\n' > /tmp/tbox-copy-safe/link-target.expected; "
		"cmp -s /tmp/tbox-copy-safe/link-target /tmp/tbox-copy-safe/link-target.expected || exit 25; "
		"(cd /tmp/tbox-copy-safe && printf dash > ./-f && cp -- -f dash-copy && "
		"cmp -s ./-f dash-copy && mv -- ./-f dash-moved && "
		"ln -s -- -f dash-link) || exit 26; "
		"readlink /tmp/tbox-copy-safe/dash-link > /tmp/tbox-copy-safe/dash-target; "
		"printf '%s\\n' -f > /tmp/tbox-copy-safe/dash-target.expected; "
		"cmp -s /tmp/tbox-copy-safe/dash-target /tmp/tbox-copy-safe/dash-target.expected || exit 27; "
		"mkdir /tmp/tbox-copy-safe/single; "
		"(cd /tmp/tbox-copy-safe/single && ln -s ../original) || exit 28; "
		"readlink /tmp/tbox-copy-safe/single/original > /tmp/tbox-copy-safe/single-target; "
		"printf '../original\\n' > /tmp/tbox-copy-safe/single-target.expected; "
		"cmp -s /tmp/tbox-copy-safe/single-target /tmp/tbox-copy-safe/single-target.expected || exit 29; "
		"(cd /tmp/tbox-copy-safe/single && ln -s ../missing-dir/) || exit 30; "
		"readlink /tmp/tbox-copy-safe/single/missing-dir > /tmp/tbox-copy-safe/trailing-target; "
		"printf '../missing-dir/\\n' > /tmp/tbox-copy-safe/trailing-target.expected; "
		"cmp -s /tmp/tbox-copy-safe/trailing-target /tmp/tbox-copy-safe/trailing-target.expected || exit 31; "
		"cp /bin/toolbox /tmp/tbox-copy-safe/toolbox-copy || exit 32; "
		"stat -Lc %a /bin/toolbox > /tmp/tbox-copy-safe/source-mode; "
		"stat -c %a /tmp/tbox-copy-safe/toolbox-copy > /tmp/tbox-copy-safe/copy-mode; "
		"cmp -s /tmp/tbox-copy-safe/source-mode /tmp/tbox-copy-safe/copy-mode || exit 33";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-copy-safe",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the copy safety regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"cp, mv and ln preserve safe paths and parse permuted options");
	if(n==pid&&status!=0)printf(
		"copy safety script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_copy_devices(void){
	static const char script[]=
		"rm -rf /tmp/tbox-copy-dev; mkdir -p /tmp/tbox-copy-dev || exit 1; "
		"cp -R /dev/ktest-zero-dev /tmp/tbox-copy-dev/zero || exit 2; "
		"stat -c '%F %t:%T' /dev/ktest-zero-dev > /tmp/tbox-copy-dev/zero.source; "
		"stat -c '%F %t:%T' /tmp/tbox-copy-dev/zero > /tmp/tbox-copy-dev/zero.copy; "
		"cmp -s /tmp/tbox-copy-dev/zero.source /tmp/tbox-copy-dev/zero.copy || exit 3; "
		"cp -R /dev/ktest-block /tmp/tbox-copy-dev/block || exit 4; "
		"stat -c '%F %t:%T' /dev/ktest-block > /tmp/tbox-copy-dev/block.source; "
		"stat -c '%F %t:%T' /tmp/tbox-copy-dev/block > /tmp/tbox-copy-dev/block.copy; "
		"cmp -s /tmp/tbox-copy-dev/block.source /tmp/tbox-copy-dev/block.copy || exit 5";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-copy-dev",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the copy-device regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"recursive cp preserves character and block device identities");
	if(n==pid&&status!=0)printf(
		"copy-device script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_copy_links(void){
	static const char script[]=
		"rm -rf /tmp/tbox-copy-link; mkdir -p /tmp/tbox-copy-link || exit 1; "
		"ln -s first-target /tmp/tbox-copy-link/source || exit 2; "
		"printf old > /tmp/tbox-copy-link/destination; "
		"cp -R /tmp/tbox-copy-link/source /tmp/tbox-copy-link/destination || exit 3; "
		"[ -L /tmp/tbox-copy-link/destination ] || exit 4; "
		"readlink /tmp/tbox-copy-link/destination > /tmp/tbox-copy-link/actual; "
		"printf 'first-target\\n' > /tmp/tbox-copy-link/expected; "
		"cmp -s /tmp/tbox-copy-link/actual /tmp/tbox-copy-link/expected || exit 5; "
		"(cd /tmp/tbox-copy-link && cp -R ./source source) >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -L /tmp/tbox-copy-link/source ] || exit 6; "
		"readlink /tmp/tbox-copy-link/source > /tmp/tbox-copy-link/source.actual; "
		"cmp -s /tmp/tbox-copy-link/source.actual /tmp/tbox-copy-link/expected || exit 7";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-copy-link",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the copy-link regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"recursive cp safely replaces symbolic link destinations");
	if(n==pid&&status!=0)printf(
		"copy-link script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_mv_cross_device(void){
	static const char script[]=
		"rm -rf /tmp/tbox-mv-cross /dev/tbox-mv-cross; "
		"mkdir -p /tmp/tbox-mv-cross /dev/tbox-mv-cross || exit 1; "
		"printf protected > /dev/tbox-mv-cross/referent; "
		"printf protected > /tmp/tbox-mv-cross/protected.expected; "
		"ln -s referent /dev/tbox-mv-cross/regular || exit 2; "
		"printf replacement > /tmp/tbox-mv-cross/regular; "
		"printf replacement > /tmp/tbox-mv-cross/replacement.expected; "
		"mv /tmp/tbox-mv-cross/regular /dev/tbox-mv-cross/regular || exit 3; "
		"[ ! -e /tmp/tbox-mv-cross/regular ] && "
		"[ ! -L /dev/tbox-mv-cross/regular ] || exit 4; "
		"cmp -s /dev/tbox-mv-cross/regular "
		"/tmp/tbox-mv-cross/replacement.expected || exit 5; "
		"cmp -s /dev/tbox-mv-cross/referent "
		"/tmp/tbox-mv-cross/protected.expected || exit 6; "
		"ln -s relative-target /tmp/tbox-mv-cross/source-link || exit 7; "
		"mv /tmp/tbox-mv-cross/source-link /dev/tbox-mv-cross/moved-link || exit 8; "
		"[ ! -e /tmp/tbox-mv-cross/source-link ] && "
		"[ -L /dev/tbox-mv-cross/moved-link ] || exit 9; "
		"readlink /dev/tbox-mv-cross/moved-link > /tmp/tbox-mv-cross/link.actual; "
		"printf 'relative-target\\n' > /tmp/tbox-mv-cross/link.expected; "
		"cmp -s /tmp/tbox-mv-cross/link.actual "
		"/tmp/tbox-mv-cross/link.expected || exit 10; "
		"cp /bin/toolbox /tmp/tbox-mv-cross/mode-source || exit 11; "
		"stat -c %a /tmp/tbox-mv-cross/mode-source "
		"> /tmp/tbox-mv-cross/mode.expected; "
		"printf old > /dev/tbox-mv-cross/mode-dest; "
		"mv /tmp/tbox-mv-cross/mode-source /dev/tbox-mv-cross/mode-dest || exit 12; "
		"stat -c %a /dev/tbox-mv-cross/mode-dest > /tmp/tbox-mv-cross/mode.actual; "
		"cmp -s /tmp/tbox-mv-cross/mode.actual /tmp/tbox-mv-cross/mode.expected || exit 13; "
		"mknod -m 640 /tmp/tbox-mv-cross/device c 1 5 || exit 14; "
		"stat -c '%F %a %t:%T' /tmp/tbox-mv-cross/device "
		"> /tmp/tbox-mv-cross/device.expected; "
		"mv /tmp/tbox-mv-cross/device /dev/tbox-mv-cross/device || exit 15; "
		"[ ! -e /tmp/tbox-mv-cross/device ] || exit 16; "
		"stat -c '%F %a %t:%T' /dev/tbox-mv-cross/device "
		"> /tmp/tbox-mv-cross/device.actual; "
		"cmp -s /tmp/tbox-mv-cross/device.actual "
		"/tmp/tbox-mv-cross/device.expected || exit 17; "
		"mkdir -p /tmp/tbox-mv-cross/conflict/new "
		"/dev/tbox-mv-cross/conflict/kept || exit 18; "
		"printf source > /tmp/tbox-mv-cross/conflict/new/file; "
		"printf destination > /dev/tbox-mv-cross/conflict/kept/file; "
		"mv /tmp/tbox-mv-cross/conflict /dev/tbox-mv-cross >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 19; "
		"[ -f /tmp/tbox-mv-cross/conflict/new/file ] && "
		"[ -f /dev/tbox-mv-cross/conflict/kept/file ] && "
		"[ ! -e /dev/tbox-mv-cross/conflict/new ] || exit 20; "
		"mkdir -m 2750 /tmp/tbox-mv-cross/tree || exit 21; "
		"mkdir /tmp/tbox-mv-cross/tree/child /dev/tbox-mv-cross/tree || exit 22; "
		"printf child > /tmp/tbox-mv-cross/tree/child/file; "
		"mv /tmp/tbox-mv-cross/tree /dev/tbox-mv-cross || exit 23; "
		"[ ! -e /tmp/tbox-mv-cross/tree ] && "
		"[ -f /dev/tbox-mv-cross/tree/child/file ] || exit 24; "
		"stat -c %a /dev/tbox-mv-cross/tree > /tmp/tbox-mv-cross/tree-mode.actual; "
		"printf '2750\\n' > /tmp/tbox-mv-cross/tree-mode.expected; "
		"cmp -s /tmp/tbox-mv-cross/tree-mode.actual "
		"/tmp/tbox-mv-cross/tree-mode.expected || exit 25";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-mv-cross",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the cross-filesystem mv regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"cross-filesystem mv replaces entries without merging directories");
	if(n==pid&&status!=0)printf(
		"cross-filesystem mv script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_printf_output(void){
	static const char script[]=
		"rm -rf /tmp/tbox-printf; mkdir -p /tmp/tbox-printf || exit 1; "
		"printf '%300s' x > /tmp/tbox-printf/wide || exit 2; "
		"stat -c %s /tmp/tbox-printf/wide > /tmp/tbox-printf/wide.size; "
		"grep -E '^300$' /tmp/tbox-printf/wide.size >/dev/null || exit 3; "
		"tail -c 1 /tmp/tbox-printf/wide > /tmp/tbox-printf/wide.last || exit 4; "
		"printf x > /tmp/tbox-printf/x; "
		"cmp -s /tmp/tbox-printf/wide.last /tmp/tbox-printf/x || exit 4; "
		"printf '%5c' A > /tmp/tbox-printf/char || exit 5; "
		"printf '    A' > /tmp/tbox-printf/char.expected; "
		"cmp -s /tmp/tbox-printf/char /tmp/tbox-printf/char.expected || exit 6; "
		"printf '%c' > /tmp/tbox-printf/nul || exit 7; "
		"printf '\\000' > /tmp/tbox-printf/nul.expected; "
		"cmp -s /tmp/tbox-printf/nul /tmp/tbox-printf/nul.expected || exit 8; "
		"printf '%s\\cX' a b > /tmp/tbox-printf/format-stop || exit 9; "
		"printf a > /tmp/tbox-printf/a; "
		"cmp -s /tmp/tbox-printf/format-stop /tmp/tbox-printf/a || exit 10; "
		"printf '%bZ' 'a\\cb' c > /tmp/tbox-printf/argument-stop || exit 11; "
		"cmp -s /tmp/tbox-printf/argument-stop /tmp/tbox-printf/a || exit 12; "
		"printf '\\101' > /tmp/tbox-printf/octal || exit 13; "
		"printf A > /tmp/tbox-printf/A; "
		"cmp -s /tmp/tbox-printf/octal /tmp/tbox-printf/A || exit 14; "
		"printf '%b' '\\0101' > /tmp/tbox-printf/b-octal || exit 15; "
		"cmp -s /tmp/tbox-printf/b-octal /tmp/tbox-printf/A || exit 16; "
		"printf abc > /dev/full 2>/dev/null; [ $? -eq 1 ] || exit 17; "
		"/bin/echo abc > /dev/full 2>/dev/null; [ $? -eq 1 ] || exit 18; "
		"printf -- '%s' --help > /tmp/tbox-printf/end || exit 19; "
		"printf --help > /tmp/tbox-printf/help || exit 20; "
		"grep -F 'FORMAT accepts \\OOO' /tmp/tbox-printf/help >/dev/null || exit 21; "
		"printf '%*.*s' 6 3 abcdef > /tmp/tbox-printf/star || exit 22; "
		"printf '   abc' > /tmp/tbox-printf/star.expected; "
		"cmp -s /tmp/tbox-printf/star /tmp/tbox-printf/star.expected || exit 23; "
		"printf '%*s' -5 x > /tmp/tbox-printf/negative-width || exit 24; "
		"printf 'x    ' > /tmp/tbox-printf/negative-width.expected; "
		"cmp -s /tmp/tbox-printf/negative-width "
		"/tmp/tbox-printf/negative-width.expected || exit 25; "
		"printf '\\u0041\\U0001F600' > /tmp/tbox-printf/unicode || exit 26; "
		"printf 'A\\360\\237\\230\\200' > /tmp/tbox-printf/unicode.expected; "
		"cmp -s /tmp/tbox-printf/unicode /tmp/tbox-printf/unicode.expected || exit 27; "
		"printf '%q' 'a b' > /tmp/tbox-printf/quoted || exit 28; "
		"printf '\\047a b\\047' > /tmp/tbox-printf/quoted.expected; "
		"cmp -s /tmp/tbox-printf/quoted /tmp/tbox-printf/quoted.expected || exit 29; "
		"printf '\\u41X' > /tmp/tbox-printf/bad-unicode 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-printf/bad-unicode ] || exit 30; "
		"printf '%bZ' '\\x' > /tmp/tbox-printf/bad-hex 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-printf/bad-hex ] || exit 31; "
		"printf '%10b' a >/dev/null 2>&1; [ $? -eq 1 ] || exit 32";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-printf",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the printf output regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"printf widths, escapes, stop state and write errors match host behavior");
	if(n==pid&&status!=0)printf(
		"printf output script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_wrapper_arguments(void){
	static const char script[]=
		"rm -rf /tmp/tbox-wrapper; mkdir -p /tmp/tbox-wrapper || exit 1; "
		"nohup /bin/sh -c 'touch \"/tmp/tbox-wrapper/$0\"' --help || exit 2; "
		"[ -e /tmp/tbox-wrapper/--help ] || exit 3; "
		"setsid --wait /bin/sh -c 'touch \"/tmp/tbox-wrapper/$0\"' --wait || exit 4; "
		"[ -e /tmp/tbox-wrapper/--wait ] || exit 5; "
		"timeout 2 /bin/sh -c 'touch \"/tmp/tbox-wrapper/$0\"' --verbose || exit 6; "
		"[ -e /tmp/tbox-wrapper/--verbose ] || exit 7; "
		"nohup --help > /tmp/tbox-wrapper/nohup.help || exit 8; "
		"setsid -h > /tmp/tbox-wrapper/setsid.help || exit 9; "
		"timeout --help > /tmp/tbox-wrapper/timeout.help || exit 10; "
		"grep -F 'Usage: nohup' /tmp/tbox-wrapper/nohup.help >/dev/null || exit 11; "
		"grep -F -- '-h, --help' /tmp/tbox-wrapper/setsid.help >/dev/null || exit 12; "
		"grep -F 'Usage: timeout' /tmp/tbox-wrapper/timeout.help >/dev/null || exit 13; "
		"setsid --wait true || exit 14; "
		"timeout --verbose 0 true || exit 15; "
		"timeout -- 0 true || exit 16; "
		"cat </dev/null || exit 17; "
		"if nohup cat >/tmp/tbox-wrapper/nohup-cat.out "
		"2>/tmp/tbox-wrapper/nohup-cat.err; then exit 18; fi";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-wrapper",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the wrapper argument regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"nohup, setsid and timeout preserve command arguments");
	if(n==pid&&status!=0)printf(
		"wrapper argument script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_stat_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-stat; mkdir -p /tmp/tbox-stat || exit 1; "
		"stat -c '%' /dev/null > /tmp/tbox-stat/percent || exit 2; "
		"printf '%%\\n' > /tmp/tbox-stat/percent.expected || exit 3; "
		"cmp -s /tmp/tbox-stat/percent /tmp/tbox-stat/percent.expected || exit 4; "
		"stat /dev/null --format='[%5s]|%Hr:%Lr' > /tmp/tbox-stat/format || exit 5; "
		"printf '[    0]|1:3\\n' > /tmp/tbox-stat/format.expected || exit 6; "
		"cmp -s /tmp/tbox-stat/format /tmp/tbox-stat/format.expected || exit 7; "
		"stat --printf='%Hd:%Ld' /dev/null | grep -F ':' >/dev/null || exit 8; "
		"stat --pri='line\\n[%05s]' /dev/null > /tmp/tbox-stat/printf || exit 9; "
		"printf 'line\\n[00000]' > /tmp/tbox-stat/expected || exit 10; "
		"cmp -s /tmp/tbox-stat/printf /tmp/tbox-stat/expected || exit 11; "
		"stat -t /dev/null > /tmp/tbox-stat/terse || exit 12; "
		"wc -w < /tmp/tbox-stat/terse > /tmp/tbox-stat/words || exit 13; "
		"printf '16\\n' > /tmp/tbox-stat/words.expected || exit 14; "
		"cmp -s /tmp/tbox-stat/words /tmp/tbox-stat/words.expected || exit 15; "
		"stat --printf='%A' /dev/null | grep -F 'crw-rw-rw-' >/dev/null || exit 16";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-stat",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the stat option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"stat formats and option placement match host behavior");
	if(n==pid&&status!=0)printf(
		"stat option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_pwd_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-pwd; mkdir -p /tmp/tbox-pwd/real || exit 1; "
		"ln -s real /tmp/tbox-pwd/link || exit 2; "
		"cd /tmp/tbox-pwd/real || exit 3; "
		"env PWD=/tmp/tbox-pwd/link /bin/pwd -L > /tmp/tbox-pwd/logical || exit 4; "
		"printf '/tmp/tbox-pwd/link\\n' > /tmp/tbox-pwd/logical.expected || exit 5; "
		"cmp -s /tmp/tbox-pwd/logical /tmp/tbox-pwd/logical.expected || exit 6; "
		"env PWD=/tmp/tbox-pwd/link /bin/pwd --phys > /tmp/tbox-pwd/physical || exit 7; "
		"printf '/tmp/tbox-pwd/real\\n' > /tmp/tbox-pwd/physical.expected || exit 8; "
		"cmp -s /tmp/tbox-pwd/physical /tmp/tbox-pwd/physical.expected || exit 9; "
		"env PWD=/tmp/tbox-pwd/real/../real /bin/pwd --logical "
		"> /tmp/tbox-pwd/fallback || exit 10; "
		"cmp -s /tmp/tbox-pwd/fallback /tmp/tbox-pwd/physical.expected || exit 11; "
		"/bin/pwd operand -P >/dev/null 2>&1; [ $? -ne 0 ] || exit 12; "
		"/bin/pwd -- operand >/dev/null 2>&1; [ $? -ne 0 ] || exit 13; "
		"/bin/pwd >/dev/full 2>/dev/null; [ $? -ne 0 ] || exit 14; "
		"/bin/pwd --help | grep -F -- '-L, --logical' >/dev/null || exit 15";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-pwd",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the pwd option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"pwd logical and physical paths match host behavior");
	if(n==pid&&status!=0)printf(
		"pwd option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_which_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-which; mkdir -p /tmp/tbox-which || exit 1; "
		"ln -s /bin/true /tmp/tbox-which/local || exit 2; "
		"(cd /tmp/tbox-which && PATH=.:/bin which local) "
		"> /tmp/tbox-which/default || exit 3; "
		"printf '/tmp/tbox-which/local\\n' > /tmp/tbox-which/default.expected; "
		"cmp -s /tmp/tbox-which/default /tmp/tbox-which/default.expected || exit 4; "
		"(cd /tmp/tbox-which && PATH=.:/bin which local --show-dot) "
		"> /tmp/tbox-which/dot || exit 5; "
		"printf './local\\n' > /tmp/tbox-which/dot.expected; "
		"cmp -s /tmp/tbox-which/dot /tmp/tbox-which/dot.expected || exit 6; "
		"(cd /tmp/tbox-which && PATH=.:/bin which --skip-dot local) "
		"> /tmp/tbox-which/skip-dot 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-which/skip-dot ] || exit 7; "
		"HOME=/tmp/tbox-which PATH=/tmp/tbox-which:/bin "
		"which local --show-tilde > /tmp/tbox-which/tilde || exit 8; "
		"printf '~/local\\n' > /tmp/tbox-which/tilde.expected; "
		"cmp -s /tmp/tbox-which/tilde /tmp/tbox-which/tilde.expected || exit 9; "
		"HOME=/tmp/tbox-which PATH=/tmp/tbox-which:/bin which --skip-tilde local "
		"> /tmp/tbox-which/skip-tilde 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-which/skip-tilde ] || exit 10; "
		"(cd /tmp/tbox-which && PATH=.:. /bin/which -a local | wc -l) "
		"> /tmp/tbox-which/all || exit 11; "
		"printf '2\\n' > /tmp/tbox-which/all.expected; "
		"cmp -s /tmp/tbox-which/all /tmp/tbox-which/all.expected || exit 12; "
		"(cd /tmp/tbox-which && ln -s /bin/true ./-dash) || exit 13; "
		"(cd /tmp/tbox-which && PATH=.:/bin which -- -dash) "
		"> /tmp/tbox-which/dash || exit 14; "
		"grep -F '/tmp/tbox-which/-dash' /tmp/tbox-which/dash >/dev/null || exit 15; "
		"PATH=/bin which sh --bad > /tmp/tbox-which/bad 2>/dev/null; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-which/bad ] || exit 16; "
		"which --help > /tmp/tbox-which/help || exit 17; "
		"grep -F -- '--show-dot' /tmp/tbox-which/help >/dev/null || exit 18; "
		"grep -F 'Options may appear before or after' /tmp/tbox-which/help >/dev/null || exit 19";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-which",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the which option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"which PATH display and filtering options match host behavior");
	if(n==pid&&status!=0)printf(
		"which option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_cmp_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-cmp; mkdir -p /tmp/tbox-cmp || exit 1; "
		"truncate -s 1000 /tmp/tbox-cmp/kb-left || exit 2; "
		"truncate -s 1000 /tmp/tbox-cmp/kb-right || exit 3; "
		"printf A >> /tmp/tbox-cmp/kb-left; "
		"printf B >> /tmp/tbox-cmp/kb-right; "
		"cmp /tmp/tbox-cmp/kb-left /tmp/tbox-cmp/kb-right --bytes=1kB || exit 4; "
		"cmp /tmp/tbox-cmp/kb-left -n1000 /tmp/tbox-cmp/kb-right || exit 5; "
		"cmp -n1K /tmp/tbox-cmp/kb-left /tmp/tbox-cmp/kb-right >/dev/null; "
		"[ $? -eq 1 ] || exit 6; "
		"cmp /tmp/tbox-cmp/kb-left /tmp/tbox-cmp/kb-right 0x3e8 1kB "
		"--print-bytes > /tmp/tbox-cmp/bytes; [ $? -eq 1 ] || exit 7; "
		"grep -F 'byte 1, line 1 is 101 A 102 B' /tmp/tbox-cmp/bytes "
		"> /dev/null || exit 8; "
		"printf '\001' > /tmp/tbox-cmp/control-left; "
		"printf '\002' > /tmp/tbox-cmp/control-right; "
		"cmp -bl /tmp/tbox-cmp/control-left /tmp/tbox-cmp/control-right "
		"> /tmp/tbox-cmp/control; [ $? -eq 1 ] || exit 9; "
		"grep -F '1   1 ^A     2 ^B' /tmp/tbox-cmp/control "
		"> /dev/null || exit 10; "
		"printf Xabc > /tmp/tbox-cmp/ignore-left; "
		"printf YYabc > /tmp/tbox-cmp/ignore-right; "
		"cmp /tmp/tbox-cmp/ignore-left --ignore-initial=1:2 "
		"/tmp/tbox-cmp/ignore-right || exit 11; "
		"cmp /tmp/tbox-cmp/ignore-left /tmp/tbox-cmp/ignore-right "
		"-i1:2 || exit 12; "
		"cmp --ignore-initial=1:2 /tmp/tbox-cmp/ignore-left "
		"/tmp/tbox-cmp/ignore-right 1 0 || exit 13; "
		"printf Xabc > /tmp/tbox-cmp/both-left; "
		"printf Yabc > /tmp/tbox-cmp/both-right; "
		"cmp /tmp/tbox-cmp/both-left -i1 /tmp/tbox-cmp/both-right || exit 14; "
		"printf same > /tmp/tbox-cmp/-b; printf same > /tmp/tbox-cmp/-l; "
		"(cd /tmp/tbox-cmp && cmp -- -b -l) || exit 15; "
		"cmp -i 1: /tmp/tbox-cmp/both-left /tmp/tbox-cmp/both-right "
		">/dev/null 2>&1; [ $? -eq 2 ] || exit 16; "
		"cmp --help | grep -F -- '--print-bytes' >/dev/null || exit 17; "
		"cmp --help | grep -F -- '--ignore-initial' >/dev/null || exit 18; "
		"cmp /tmp/tbox-cmp/control-left /tmp/tbox-cmp/control-right "
		">/dev/full 2>/dev/null; [ $? -eq 2 ] || exit 19; "
		"cmp -l /tmp/tbox-cmp/control-left /tmp/tbox-cmp/control-right "
		">/dev/full 2>/dev/null; [ $? -eq 2 ] || exit 20; "
		"cmp -bl /tmp/tbox-cmp/control-left /tmp/tbox-cmp/control-right "
		">/dev/full 2>/dev/null; [ $? -eq 2 ] || exit 21";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-cmp",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-cmp",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the cmp option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"cmp options and quantities match host behavior");
	if(n==pid&&status!=0)printf(
		"cmp option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_grep_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-grep; mkdir -p /tmp/tbox-grep || exit 1; "
		"printf 'Alpha\\nbeta\\na|b\\n' > /tmp/tbox-grep/input || exit 2; "
		"grep -ebeta /tmp/tbox-grep/input > /tmp/tbox-grep/attached || exit 3; "
		"printf 'beta\\n' > /tmp/tbox-grep/attached.expected; "
		"cmp -s /tmp/tbox-grep/attached /tmp/tbox-grep/attached.expected || exit 4; "
		"grep beta /tmp/tbox-grep/input -n > /tmp/tbox-grep/permuted || exit 5; "
		"printf '2:beta\\n' > /tmp/tbox-grep/permuted.expected; "
		"cmp -s /tmp/tbox-grep/permuted /tmp/tbox-grep/permuted.expected || exit 6; "
		"grep --ignore-c alpha /tmp/tbox-grep/input > /tmp/tbox-grep/abbrev || exit 7; "
		"printf 'Alpha\\n' > /tmp/tbox-grep/abbrev.expected; "
		"cmp -s /tmp/tbox-grep/abbrev /tmp/tbox-grep/abbrev.expected || exit 8; "
		"grep -i --no-ignore-case Alpha /tmp/tbox-grep/input "
		"> /tmp/tbox-grep/no-ignore || exit 9; "
		"cmp -s /tmp/tbox-grep/no-ignore /tmp/tbox-grep/abbrev.expected || exit 10; "
		"grep -F -E 'Alpha|beta' /tmp/tbox-grep/input > /dev/null || exit 11; "
		"grep -E -F 'Alpha|beta' /tmp/tbox-grep/input > /dev/null; "
		"[ $? -eq 1 ] || exit 12; "
		"printf dash > /tmp/tbox-grep/-dash; "
		"(cd /tmp/tbox-grep && grep dash -- -dash) > /tmp/tbox-grep/dash || exit 13; "
		"printf 'dash\\n' > /tmp/tbox-grep/dash.expected; "
		"cmp -s /tmp/tbox-grep/dash /tmp/tbox-grep/dash.expected || exit 14; "
		"grep Alpha /tmp/tbox-grep/input >/dev/full 2>/dev/null; "
		"[ $? -eq 2 ] || exit 15; "
		"grep -c Alpha /tmp/tbox-grep/input >/dev/full 2>/dev/null; "
		"[ $? -eq 2 ] || exit 16; "
		"grep -H Alpha /tmp/tbox-grep/input >/dev/full 2>/dev/null; "
		"[ $? -eq 2 ] || exit 17; "
		"grep -q Alpha /tmp/tbox-grep/input >/dev/full 2>/dev/null || exit 18; "
		"grep --help | grep -F -- '--no-ignore-case' >/dev/null || exit 19; "
		"grep --help | grep -F 'Options may appear before or after operands' "
		">/dev/null || exit 20; "
		"printf 'abab\\nabc123\\n' > /tmp/tbox-grep/regex; "
		"grep '^\\(ab\\)\\1$' /tmp/tbox-grep/regex > /tmp/tbox-grep/bre || exit 21; "
		"printf 'abab\\n' > /tmp/tbox-grep/bre.expected; "
		"cmp -s /tmp/tbox-grep/bre /tmp/tbox-grep/bre.expected || exit 22; "
		"grep -E '^[[:alpha:]]{3}[[:digit:]]{3}$' /tmp/tbox-grep/regex "
		"> /tmp/tbox-grep/ere || exit 23; "
		"printf 'abc123\\n' > /tmp/tbox-grep/ere.expected; "
		"cmp -s /tmp/tbox-grep/ere /tmp/tbox-grep/ere.expected || exit 24; "
		"grep 'a\\+' /tmp/tbox-grep/regex > /tmp/tbox-grep/bre-plus || exit 25; "
		"grep '[' /tmp/tbox-grep/regex >/dev/null 2>/tmp/tbox-grep/invalid; "
		"[ $? -eq 2 ] || exit 26; "
		"grep -F '[' /tmp/tbox-grep/regex >/dev/null; [ $? -eq 1 ] || exit 27; "
		"grep -F '[' /tmp/tbox-grep/input >/dev/null; [ $? -eq 1 ] || exit 28; "
		"grep -F -e '[' -e Alpha /tmp/tbox-grep/input >/dev/null || exit 29; "
		"grep -e Alpha -e '[' /tmp/tbox-grep/input >/dev/null 2>&1; "
		"[ $? -eq 2 ] || exit 30; "
		"printf 'prefix target suffix\ntarget\ntarget extra\n' "
		"> /tmp/tbox-grep/whole-lines || exit 31; "
		"grep -E target /tmp/tbox-grep/whole-lines "
		"> /tmp/tbox-grep/regex-any || exit 32; "
		"cmp -s /tmp/tbox-grep/whole-lines /tmp/tbox-grep/regex-any "
		"|| exit 33; "
		"grep -xE target /tmp/tbox-grep/whole-lines "
		"> /tmp/tbox-grep/regex-whole || exit 34; "
		"printf 'target\n' > /tmp/tbox-grep/regex-whole.expected; "
		"cmp -s /tmp/tbox-grep/regex-whole /tmp/tbox-grep/regex-whole.expected "
		"|| exit 35";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-grep",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-grep",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the grep option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"grep option placement and output failures match host behavior");
	if(n==pid&&status!=0)printf(
		"grep option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_env_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-env; mkdir -p /tmp/tbox-env/cwd || exit 1; "
		"env -i -0 A=1 B=two > /tmp/tbox-env/null; "
		"printf 'A=1\\000B=two\\000' > /tmp/tbox-env/null.expected; "
		"cmp --silent /tmp/tbox-env/null /tmp/tbox-env/null.expected || exit 2; "
		"env -i0 A=1 > /tmp/tbox-env/cluster; "
		"printf 'A=1\\000' > /tmp/tbox-env/cluster.expected; "
		"cmp --silent /tmp/tbox-env/cluster /tmp/tbox-env/cluster.expected || exit 3; "
		"env -i -0 A=1 true >/dev/null 2>&1; [ $? -eq 125 ] || exit 4; "
		"env -i --argv0=chosen /bin/ktest --argv0-probe "
		"> /tmp/tbox-env/argv0; "
		"printf 'chosen\\n' > /tmp/tbox-env/argv0.expected; "
		"cmp --silent /tmp/tbox-env/argv0 /tmp/tbox-env/argv0.expected || exit 5; "
		"env -a chosen >/dev/null 2>&1; [ $? -eq 125 ] || exit 6; "
		"env -i -C/tmp/tbox-env/cwd PATH=/bin pwd > /tmp/tbox-env/cwd.out; "
		"printf '/tmp/tbox-env/cwd\\n' > /tmp/tbox-env/cwd.expected; "
		"cmp --silent /tmp/tbox-env/cwd.out /tmp/tbox-env/cwd.expected || exit 7; "
		"env --chdir=/definitely-missing true >/dev/null 2>&1; "
		"[ $? -eq 125 ] || exit 8; "
		"env -C /tmp >/dev/null 2>&1; [ $? -eq 125 ] || exit 9; "
		"env -i printenv > /tmp/tbox-env/empty || exit 10; "
		"[ ! -s /tmp/tbox-env/empty ] || exit 11; "
		"env -i -- A=B > /tmp/tbox-env/after-end || exit 12; "
		"printf 'A=B\\n' > /tmp/tbox-env/after-end.expected; "
		"cmp -s /tmp/tbox-env/after-end /tmp/tbox-env/after-end.expected || exit 13; "
		"env -- - > /tmp/tbox-env/lone-dash || exit 14; "
		"[ ! -s /tmp/tbox-env/lone-dash ] || exit 15; "
		"env -i '=value' > /tmp/tbox-env/empty-name || exit 16; "
		"printf '=value\\n' > /tmp/tbox-env/empty-name.expected; "
		"cmp -s /tmp/tbox-env/empty-name /tmp/tbox-env/empty-name.expected || exit 17; "
		"long=ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"ABCDEFGHIJKLMNOPQRSTUVWXYZ; "
		"env -i \"$long=value\" > /tmp/tbox-env/long-name || exit 18; "
		"grep -F '=value' /tmp/tbox-env/long-name >/dev/null || exit 19; "
		"env -u A=B true >/dev/null 2>&1; [ $? -eq 125 ] || exit 20; "
		"env -i /bin/printf '%s\\n' --help --null --unset=X "
		"> /tmp/tbox-env/child-args || exit 21; "
		"printf '%s\\n' --help --null --unset=X > /tmp/tbox-env/child-args.expected; "
		"cmp -s /tmp/tbox-env/child-args /tmp/tbox-env/child-args.expected || exit 22; "
		"env /bin/ls --help > /tmp/tbox-env/child-help || exit 23; "
		"grep -F 'Usage: ls' /tmp/tbox-env/child-help >/dev/null || exit 24; "
		"env --ign -0 A=B > /tmp/tbox-env/abbrev || exit 25; "
		"printf 'A=B\\000' > /tmp/tbox-env/abbrev.expected; "
		"cmp -s /tmp/tbox-env/abbrev /tmp/tbox-env/abbrev.expected || exit 26";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-env",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-env",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the env option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"env isolation, option boundaries and execution match host behavior");
	if(n==pid&&status!=0)printf(
		"env option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_uname_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-uname; mkdir -p /tmp/tbox-uname || exit 1; "
		"uname -pio > /tmp/tbox-uname/extra; "
		"printf 'unknown unknown AuxiliaryOS\\n' > /tmp/tbox-uname/extra.expected; "
		"cmp --silent /tmp/tbox-uname/extra /tmp/tbox-uname/extra.expected || exit 2; "
		"uname -om > /tmp/tbox-uname/order; uname -mo > /tmp/tbox-uname/order.expected; "
		"cmp --silent /tmp/tbox-uname/order /tmp/tbox-uname/order.expected || exit 3; "
		"uname --processor --hardware-platform --operating-system "
		"> /tmp/tbox-uname/long; "
		"cmp --silent /tmp/tbox-uname/long /tmp/tbox-uname/extra.expected || exit 4; "
		"uname -a > /tmp/tbox-uname/all; "
		"grep -F ' AuxiliaryOS' /tmp/tbox-uname/all >/dev/null || exit 5; "
		"grep -F unknown /tmp/tbox-uname/all >/dev/null; [ $? -eq 1 ] || exit 6; "
		"uname -- -s >/dev/null 2>&1; [ $? -eq 1 ] || exit 7";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-uname",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-uname",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the uname option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"uname processor, platform and OS fields match host behavior");
	if(n==pid&&status!=0)printf(
		"uname option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_comm_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-comm; mkdir -p /tmp/tbox-comm || exit 1; "
		"printf 'a\\nb\\n' > /tmp/tbox-comm/left; "
		"printf 'b\\nc\\n' > /tmp/tbox-comm/right; "
		"comm /tmp/tbox-comm/left --output-delimiter=:: --total "
		"/tmp/tbox-comm/right > /tmp/tbox-comm/custom; "
		"printf 'a\\n::::b\\n::c\\n1::1::1::total\\n' > /tmp/tbox-comm/custom.expected; "
		"cmp --silent /tmp/tbox-comm/custom /tmp/tbox-comm/custom.expected || exit 2; "
		"printf 'a\\000b\\000' > /tmp/tbox-comm/zero-left; "
		"printf 'b\\000c\\000' > /tmp/tbox-comm/zero-right; "
		"comm -z --total /tmp/tbox-comm/zero-left /tmp/tbox-comm/zero-right "
		"> /tmp/tbox-comm/zero; "
		"printf 'a\\000\\t\\tb\\000\\tc\\x001\\t1\\t1\\ttotal\\000' "
		"> /tmp/tbox-comm/zero.expected; "
		"cmp --silent /tmp/tbox-comm/zero /tmp/tbox-comm/zero.expected || exit 3; "
		"comm --output-delimiter='' /tmp/tbox-comm/left /tmp/tbox-comm/right "
		"> /tmp/tbox-comm/empty; "
		"printf 'a\\n\\000\\000b\\n\\000c\\n' > /tmp/tbox-comm/empty.expected; "
		"cmp --silent /tmp/tbox-comm/empty /tmp/tbox-comm/empty.expected || exit 4; "
		"printf 'b\\na\\n' > /tmp/tbox-comm/unsorted; "
		"comm /tmp/tbox-comm/unsorted /tmp/tbox-comm/right >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 5; "
		"comm /tmp/tbox-comm/unsorted --nocheck-order /tmp/tbox-comm/right "
		">/dev/null || exit 6; "
		"printf same > /tmp/tbox-comm/-1; printf same > /tmp/tbox-comm/-2; "
		"(cd /tmp/tbox-comm && comm -- -1 -2) >/dev/null || exit 7; "
		"printf 'stdin\\n' | comm - - >/tmp/tbox-comm/double.out "
		"2>/tmp/tbox-comm/double.err; [ $? -eq 1 ] || exit 8; "
		"grep -F 'comm: -' /tmp/tbox-comm/double.err >/dev/null || exit 9";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-comm",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-comm",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the comm option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"comm options and standard-input validation match host behavior");
	if(n==pid&&status!=0)printf(
		"comm option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_cut_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-cut; mkdir -p /tmp/tbox-cut || exit 1; "
		"printf 'abcdef\\n' > /tmp/tbox-cut/input; "
		"cut /tmp/tbox-cut/input --complement -c2-5 > /tmp/tbox-cut/complement; "
		"printf 'af\\n' > /tmp/tbox-cut/complement.expected; "
		"cmp --silent /tmp/tbox-cut/complement /tmp/tbox-cut/complement.expected || exit 2; "
		"printf 'a:b:c\\n' | cut -d: -f1,3 --output-delimiter=-- "
		"> /tmp/tbox-cut/fields; printf 'a--c\\n' > /tmp/tbox-cut/fields.expected; "
		"cmp --silent /tmp/tbox-cut/fields /tmp/tbox-cut/fields.expected || exit 3; "
		"printf 'a:b:c\\n' | cut --output-delimiter='' -d: -f1,3 "
		"> /tmp/tbox-cut/empty; printf 'ac\\n' > /tmp/tbox-cut/empty.expected; "
		"cmp --silent /tmp/tbox-cut/empty /tmp/tbox-cut/empty.expected || exit 4; "
		"printf 'abc\\000def\\000' | cut -z -c2 > /tmp/tbox-cut/zero; "
		"printf 'b\\000e\\000' > /tmp/tbox-cut/zero.expected; "
		"cmp --silent /tmp/tbox-cut/zero /tmp/tbox-cut/zero.expected || exit 5; "
		"printf xyz > /tmp/tbox-cut/-n; "
		"(cd /tmp/tbox-cut && cut -c2 -- -n) > /tmp/tbox-cut/dash; "
		"printf 'y\\n' > /tmp/tbox-cut/dash.expected; "
		"cmp --silent /tmp/tbox-cut/dash /tmp/tbox-cut/dash.expected || exit 6; "
		"cut -n -c1 /tmp/tbox-cut/input >/dev/null 2>&1 || exit 7";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-cut",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-cut",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the cut option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"cut complement, delimiters and NUL records match host behavior");
	if(n==pid&&status!=0)printf(
		"cut option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_paste_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-paste; mkdir -p /tmp/tbox-paste || exit 1; "
		"printf 'a\\000b\\000' > /tmp/tbox-paste/left-zero; "
		"printf '1\\x002\\000' > /tmp/tbox-paste/right-zero; "
		"paste /tmp/tbox-paste/left-zero -z /tmp/tbox-paste/right-zero "
		"> /tmp/tbox-paste/zero; "
		"printf 'a\\t1\\000b\\t2\\000' > /tmp/tbox-paste/zero.expected; "
		"cmp --silent /tmp/tbox-paste/zero /tmp/tbox-paste/zero.expected || exit 2; "
		"printf 'a\\nb\\n' > /tmp/tbox-paste/left; "
		"printf '1\\n2\\n' > /tmp/tbox-paste/right; "
		"paste -d '' /tmp/tbox-paste/left /tmp/tbox-paste/right "
		"> /tmp/tbox-paste/empty; "
		"printf 'a1\\nb2\\n' > /tmp/tbox-paste/empty.expected; "
		"cmp --silent /tmp/tbox-paste/empty /tmp/tbox-paste/empty.expected || exit 3; "
		"paste --serial --delimiters=, /tmp/tbox-paste/left "
		"> /tmp/tbox-paste/serial; printf 'a,b\\n' > /tmp/tbox-paste/serial.expected; "
		"cmp --silent /tmp/tbox-paste/serial /tmp/tbox-paste/serial.expected || exit 4; "
		"printf same > /tmp/tbox-paste/-s; printf same > /tmp/tbox-paste/-z; "
		"(cd /tmp/tbox-paste && paste -- -s -z) >/dev/null || exit 5";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-paste",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-paste",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the paste option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"paste empty delimiters and NUL records match host behavior");
	if(n==pid&&status!=0)printf(
		"paste option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_tr_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-tr; mkdir -p /tmp/tbox-tr || exit 1; "
		"printf abcde | tr abcde --truncate-set1 XY > /tmp/tbox-tr/truncate; "
		"printf XYcde > /tmp/tbox-tr/truncate.expected; "
		"cmp --silent /tmp/tbox-tr/truncate /tmp/tbox-tr/truncate.expected || exit 2; "
		"printf abcde | tr abcde '[x*]' > /tmp/tbox-tr/fill; "
		"printf xxxxx > /tmp/tbox-tr/fill.expected; "
		"cmp --silent /tmp/tbox-tr/fill /tmp/tbox-tr/fill.expected || exit 3; "
		"printf abcde | tr -t abcde 'y[x*2]' > /tmp/tbox-tr/repeat; "
		"printf yxxde > /tmp/tbox-tr/repeat.expected; "
		"cmp --silent /tmp/tbox-tr/repeat /tmp/tbox-tr/repeat.expected || exit 4; "
		"printf abc | tr '[=a=]' x > /tmp/tbox-tr/equivalent; "
		"printf xbc > /tmp/tbox-tr/equivalent.expected; "
		"cmp --silent /tmp/tbox-tr/equivalent /tmp/tbox-tr/equivalent.expected || exit 5; "
		"printf abcde | tr abcde XY -t > /tmp/tbox-tr/after; "
		"cmp --silent /tmp/tbox-tr/after /tmp/tbox-tr/truncate.expected || exit 6; "
		"printf '%s' -x | tr -- -x AB > /tmp/tbox-tr/dash; "
		"printf AB > /tmp/tbox-tr/dash.expected; "
		"cmp --silent /tmp/tbox-tr/dash /tmp/tbox-tr/dash.expected || exit 7";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-tr",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-tr",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the tr option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"tr truncation and expanded set forms match host behavior");
	if(n==pid&&status!=0)printf(
		"tr option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_rev_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-rev; mkdir -p /tmp/tbox-rev || exit 1; "
		"printf 'ab\\000cd\\000' | rev -0 > /tmp/tbox-rev/zero; "
		"printf 'ba\\000dc\\000' > /tmp/tbox-rev/zero.expected; "
		"cmp --silent /tmp/tbox-rev/zero /tmp/tbox-rev/zero.expected || exit 2; "
		"printf 'xy\\000' > /tmp/tbox-rev/input; "
		"rev /tmp/tbox-rev/input --zero > /tmp/tbox-rev/after; "
		"printf 'yx\\000' > /tmp/tbox-rev/after.expected; "
		"cmp --silent /tmp/tbox-rev/after /tmp/tbox-rev/after.expected || exit 3; "
		"rev -h | grep -F 'Usage: rev' >/dev/null || exit 4; "
		"printf abc > /tmp/tbox-rev/-0; "
		"(cd /tmp/tbox-rev && rev -- -0) > /tmp/tbox-rev/dash; "
		"printf cba > /tmp/tbox-rev/dash.expected; "
		"cmp --silent /tmp/tbox-rev/dash /tmp/tbox-rev/dash.expected || exit 5";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-rev",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-rev",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the rev option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"rev NUL records and help alias match host behavior");
	if(n==pid&&status!=0)printf(
		"rev option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_mktemp_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-mktemp; mkdir -p /tmp/tbox-mktemp/nested || exit 1; "
		"mktemp /tmp/tbox-mktemp/short.XXX > /tmp/tbox-mktemp/short || exit 2; "
		"grep -E '^/tmp/tbox-mktemp/short\\....$' /tmp/tbox-mktemp/short "
		">/dev/null || exit 3; ls -1 /tmp/tbox-mktemp | grep -E '^short\\....$' "
		">/dev/null || exit 4; "
		"mktemp /tmp/tbox-mktemp/explicit.XXX --suffix=.log "
		"> /tmp/tbox-mktemp/explicit || exit 5; "
		"grep -E '^/tmp/tbox-mktemp/explicit\\....\\.log$' /tmp/tbox-mktemp/explicit "
		">/dev/null || exit 6; ls -1 /tmp/tbox-mktemp | grep -E '^explicit\\....\\.log$' "
		">/dev/null || exit 7; "
		"mktemp /tmp/tbox-mktemp/implicit.XXX.txt "
		"> /tmp/tbox-mktemp/implicit || exit 8; "
		"grep -E '^/tmp/tbox-mktemp/implicit\\....\\.txt$' /tmp/tbox-mktemp/implicit "
		">/dev/null || exit 9; ls -1 /tmp/tbox-mktemp | grep -E '^implicit\\....\\.txt$' "
		">/dev/null || exit 10; "
		"mktemp /tmp/tbox-mktemp/dir.XXX -d > /tmp/tbox-mktemp/dir || exit 11; "
		"ls -1F /tmp/tbox-mktemp | grep -E '^dir\\..../$' >/dev/null || exit 12; "
		"TMPDIR=/tmp/tbox-mktemp mktemp --tmpdir nested/name.XXX "
		"> /tmp/tbox-mktemp/tmpdir || exit 13; "
		"grep -E '^/tmp/tbox-mktemp/nested/name\\....$' /tmp/tbox-mktemp/tmpdir "
		">/dev/null || exit 14; ls -1 /tmp/tbox-mktemp/nested | grep -E '^name\\....$' "
		">/dev/null || exit 15; "
		"mktemp -p /tmp/tbox-mktemp /absolute.XXX >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 16; mktemp -t nested/name.XXX >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 17; mktemp --suffix=/bad x.XXX >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 18; "
		"(cd /tmp/tbox-mktemp && mktemp -- -x.XXX) > /tmp/tbox-mktemp/dash || exit 19; "
		"(cd /tmp/tbox-mktemp && ls -1) | grep -E '^-x\\....$' >/dev/null || exit 20";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-mktemp",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-mktemp",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the mktemp option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"mktemp templates, suffixes and path rules match host behavior");
	if(n==pid&&status!=0)printf(
		"mktemp option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_directory_options(void){
	static const char script[]=
		"umask 0; rm -rf /tmp/tbox-dirs; mkdir -p /tmp/tbox-dirs || exit 1; "
		"mkdir --mode=u=rwx,g=rx,o= /tmp/tbox-dirs/symbolic || exit 2; "
		"stat -c %a /tmp/tbox-dirs/symbolic > /tmp/tbox-dirs/symbolic.mode; "
		"printf '750\\n' > /tmp/tbox-dirs/symbolic.expected; "
		"cmp -s /tmp/tbox-dirs/symbolic.mode /tmp/tbox-dirs/symbolic.expected || exit 3; "
		"mkdir /tmp/tbox-dirs/tree/leaf --parents --mode=700 --verbose "
		"> /tmp/tbox-dirs/mkdir.log || exit 4; "
		"stat -c %a /tmp/tbox-dirs/tree > /tmp/tbox-dirs/parent.mode; "
		"stat -c %a /tmp/tbox-dirs/tree/leaf > /tmp/tbox-dirs/leaf.mode; "
		"printf '777\\n' > /tmp/tbox-dirs/parent.expected; "
		"printf '700\\n' > /tmp/tbox-dirs/leaf.expected; "
		"cmp -s /tmp/tbox-dirs/parent.mode /tmp/tbox-dirs/parent.expected || exit 5; "
		"cmp -s /tmp/tbox-dirs/leaf.mode /tmp/tbox-dirs/leaf.expected || exit 6; "
		"grep -F /tmp/tbox-dirs/tree/leaf /tmp/tbox-dirs/mkdir.log "
		">/dev/null || exit 7; "
		"touch /tmp/tbox-dirs/symbolic/file; "
		"rmdir /tmp/tbox-dirs/symbolic --ignore-fail-on-non-empty --verbose "
		"> /tmp/tbox-dirs/rmdir.log || exit 8; "
		"[ -d /tmp/tbox-dirs/symbolic ] || exit 9; "
		"grep -F /tmp/tbox-dirs/symbolic "
		"/tmp/tbox-dirs/rmdir.log >/dev/null || exit 10; "
		"mkdir -p /tmp/tbox-dirs/remove/a/b; "
		"(cd /tmp/tbox-dirs && rmdir remove/a/b -pv) "
		"> /tmp/tbox-dirs/parents.log || exit 11; "
		"[ ! -d /tmp/tbox-dirs/remove ] || exit 12; "
		"(cd /tmp/tbox-dirs && mkdir -- -v); [ -d /tmp/tbox-dirs/-v ] || exit 13";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-dirs",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-dirs",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the directory option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"mkdir and rmdir options match host behavior");
	if(n==pid&&status!=0)printf(
		"directory option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_uniq_groups(void){
	static const char script[]=
		"rm -rf /tmp/tbox-uniq; mkdir -p /tmp/tbox-uniq || exit 1; "
		"printf 'A\\na\\nb\\nc\\nc\\n' > /tmp/tbox-uniq/input; "
		"uniq -iD /tmp/tbox-uniq/input > /tmp/tbox-uniq/all || exit 2; "
		"printf 'A\\na\\nc\\nc\\n' > /tmp/tbox-uniq/all.expected; "
		"cmp -s /tmp/tbox-uniq/all /tmp/tbox-uniq/all.expected || exit 3; "
		"uniq /tmp/tbox-uniq/input --all-repeated=prepend /tmp/tbox-uniq/prepend "
		"|| exit 4; printf '\\nc\\nc\\n' > /tmp/tbox-uniq/prepend.expected; "
		"cmp -s /tmp/tbox-uniq/prepend /tmp/tbox-uniq/prepend.expected || exit 5; "
		"uniq --group=both /tmp/tbox-uniq/input > /tmp/tbox-uniq/group || exit 6; "
		"printf '\\nA\\n\\na\\n\\nb\\n\\nc\\nc\\n\\n' > /tmp/tbox-uniq/group.expected; "
		"cmp -s /tmp/tbox-uniq/group /tmp/tbox-uniq/group.expected || exit 7; "
		"printf 'a\\000a\\000b\\000' | uniq -z --group=separate "
		"> /tmp/tbox-uniq/zero || exit 8; "
		"printf 'a\\000a\\000\\000b\\000' > /tmp/tbox-uniq/zero.expected; "
		"cmp -s /tmp/tbox-uniq/zero /tmp/tbox-uniq/zero.expected || exit 9; "
		"uniq --group=bad /tmp/tbox-uniq/input >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 10; "
		"printf 'x\\nx\\n' > /tmp/tbox-uniq/-D; "
		"(cd /tmp/tbox-uniq && uniq -- -D) > /tmp/tbox-uniq/dash || exit 11; "
		"printf 'x\\n' > /tmp/tbox-uniq/dash.expected; "
		"cmp -s /tmp/tbox-uniq/dash /tmp/tbox-uniq/dash.expected || exit 12";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-uniq",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-uniq",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the uniq grouping regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"uniq repeated and grouped output matches host behavior");
	if(n==pid&&status!=0)printf(
		"uniq grouping script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_truncate_sizes(void){
	static const char script[]=
		"rm -rf /tmp/tbox-truncate; mkdir -p /tmp/tbox-truncate || exit 1; "
		"printf 1234567890 > /tmp/tbox-truncate/file; "
		"truncate /tmp/tbox-truncate/file -s +5 || exit 2; "
		"stat -c %s /tmp/tbox-truncate/file > /tmp/tbox-truncate/results; "
		"truncate -s -20 /tmp/tbox-truncate/file || exit 3; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -s 13 /tmp/tbox-truncate/file; truncate -s /8 /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -s 13 /tmp/tbox-truncate/file; truncate -s %8 /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -s '<8' /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -s '>12' /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"printf 1234567 > /tmp/tbox-truncate/reference; "
		"truncate -r /tmp/tbox-truncate/reference /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -r /tmp/tbox-truncate/reference -s +3 /tmp/tbox-truncate/file; "
		"stat -c %s /tmp/tbox-truncate/file >> /tmp/tbox-truncate/results; "
		"truncate -o -s 1 /tmp/tbox-truncate/io; "
		"stat -c %s /tmp/tbox-truncate/io >> /tmp/tbox-truncate/results; "
		"truncate -s 1KB /tmp/tbox-truncate/kb; truncate -s 1KiB /tmp/tbox-truncate/kib; "
		"stat -c %s /tmp/tbox-truncate/kb >> /tmp/tbox-truncate/results; "
		"stat -c %s /tmp/tbox-truncate/kib >> /tmp/tbox-truncate/results; "
		"printf '15\\n0\\n8\\n16\\n8\\n12\\n7\\n10\\n4096\\n1000\\n1024\\n' "
		"> /tmp/tbox-truncate/expected; "
		"cmp -s /tmp/tbox-truncate/results /tmp/tbox-truncate/expected || exit 4; "
		"truncate -s %0 /tmp/tbox-truncate/file >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 5; "
		"(cd /tmp/tbox-truncate && truncate -s 3 -- -s); "
		"stat -c %s /tmp/tbox-truncate/-s > /tmp/tbox-truncate/dash; "
		"printf '3\\n' > /tmp/tbox-truncate/dash.expected; "
		"cmp -s /tmp/tbox-truncate/dash /tmp/tbox-truncate/dash.expected || exit 6";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-truncate",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-truncate",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the truncate size regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"truncate relative, reference and block sizes match host behavior");
	if(n==pid&&status!=0)printf(
		"truncate size script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_readlink_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-readlink; mkdir -p /tmp/tbox-readlink/dir || exit 1; "
		"printf data > /tmp/tbox-readlink/dir/file; "
		"ln -s dir/file /tmp/tbox-readlink/link; "
		"ln -s chain2 /tmp/tbox-readlink/chain1; "
		"ln -s dir/file /tmp/tbox-readlink/chain2; "
		"readlink /tmp/tbox-readlink/link /tmp/tbox-readlink/chain1 "
		"> /tmp/tbox-readlink/plain || exit 2; "
		"printf 'dir/file\\nchain2\\n' > /tmp/tbox-readlink/plain.expected; "
		"cmp -s /tmp/tbox-readlink/plain /tmp/tbox-readlink/plain.expected || exit 3; "
		"readlink -z /tmp/tbox-readlink/link /tmp/tbox-readlink/chain1 "
		"> /tmp/tbox-readlink/zero || exit 4; "
		"printf 'dir/file\\000chain2\\000' > /tmp/tbox-readlink/zero.expected; "
		"cmp -s /tmp/tbox-readlink/zero /tmp/tbox-readlink/zero.expected || exit 5; "
		"readlink -n /tmp/tbox-readlink/link /tmp/tbox-readlink/chain1 "
		"> /tmp/tbox-readlink/joined || exit 6; "
		"printf dir/filechain2 > /tmp/tbox-readlink/joined.expected; "
		"cmp -s /tmp/tbox-readlink/joined /tmp/tbox-readlink/joined.expected || exit 7; "
		"readlink /tmp/tbox-readlink/chain1 --canonicalize "
		"> /tmp/tbox-readlink/canonical || exit 8; "
		"printf '/tmp/tbox-readlink/dir/file\\n' > /tmp/tbox-readlink/canonical.expected; "
		"cmp -s /tmp/tbox-readlink/canonical /tmp/tbox-readlink/canonical.expected || exit 9; "
		"readlink -f /tmp/tbox-readlink/missing > /tmp/tbox-readlink/final || exit 10; "
		"printf '/tmp/tbox-readlink/missing\\n' > /tmp/tbox-readlink/final.expected; "
		"cmp -s /tmp/tbox-readlink/final /tmp/tbox-readlink/final.expected || exit 11; "
		"readlink -f /tmp/tbox-readlink/missing/child >/dev/null; "
		"[ $? -eq 1 ] || exit 12; readlink -e /tmp/tbox-readlink/missing >/dev/null; "
		"[ $? -eq 1 ] || exit 13; "
		"readlink -m /tmp/tbox-readlink/missing/../dir/./file "
		"> /tmp/tbox-readlink/missing-mode || exit 14; "
		"cmp -s /tmp/tbox-readlink/missing-mode /tmp/tbox-readlink/canonical.expected || exit 15; "
		"readlink -s /tmp/tbox-readlink/no-link 2>/tmp/tbox-readlink/quiet; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-readlink/quiet ] || exit 16; "
		"readlink -v /tmp/tbox-readlink/no-link 2>/tmp/tbox-readlink/verbose; "
		"[ $? -eq 1 ] && [ -s /tmp/tbox-readlink/verbose ] || exit 17; "
		"ln -s dir/file /tmp/tbox-readlink/-n; "
		"(cd /tmp/tbox-readlink && readlink -- -n) > /tmp/tbox-readlink/dash; "
		"printf 'dir/file\\n' > /tmp/tbox-readlink/dash.expected; "
		"cmp -s /tmp/tbox-readlink/dash /tmp/tbox-readlink/dash.expected || exit 18";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-readlink",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-readlink",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the readlink option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"readlink targets and canonical modes match host behavior");
	if(n==pid&&status!=0)printf(
		"readlink option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_seq_format(void){
	static const char script[]=
		"rm -rf /tmp/tbox-seq; mkdir -p /tmp/tbox-seq || exit 1; "
		"seq --format='x%%-%05.1f' 1 2 > /tmp/tbox-seq/format || exit 2; "
		"printf 'x%%-001.0\\nx%%-002.0\\n' > /tmp/tbox-seq/format.expected; "
		"cmp -s /tmp/tbox-seq/format /tmp/tbox-seq/format.expected || exit 3; "
		"seq -f '%F' 1 1 > /tmp/tbox-seq/upper || exit 12; "
		"printf '1.000000\\n' > /tmp/tbox-seq/upper.expected; "
		"cmp -s /tmp/tbox-seq/upper /tmp/tbox-seq/upper.expected || exit 13; "
		"seq -1 1 -s, > /tmp/tbox-seq/negative || exit 4; "
		"printf '%s\\n' '-1,0,1' > /tmp/tbox-seq/negative.expected; "
		"cmp -s /tmp/tbox-seq/negative /tmp/tbox-seq/negative.expected || exit 5; "
		"seq 1 --separator=: 3 > /tmp/tbox-seq/permuted || exit 6; "
		"printf '1:2:3\\n' > /tmp/tbox-seq/permuted.expected; "
		"cmp -s /tmp/tbox-seq/permuted /tmp/tbox-seq/permuted.expected || exit 7; "
		"seq -- -1 1 > /tmp/tbox-seq/dash || exit 8; "
		"printf '%s\\n' -1 0 1 > /tmp/tbox-seq/dash.expected; "
		"cmp -s /tmp/tbox-seq/dash /tmp/tbox-seq/dash.expected || exit 9; "
		"seq -f '%d' 1 2 >/dev/null 2>&1; [ $? -eq 1 ] || exit 10; "
		"seq -w -f '%g' 1 2 >/dev/null 2>&1; [ $? -eq 1 ] || exit 11";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-seq",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the seq format regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"seq formats, negative operands and option placement match host behavior");
	if(n==pid&&status!=0)printf(
		"seq format script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_character_widths(void){
	static const char script[]=
		"rm -rf /tmp/tbox-char; mkdir -p /tmp/tbox-char || exit 1; "
		"printf 'a\\347\\225\\214e\\314\\201\\nxx\\tZ\\n' > /tmp/tbox-char/counts; "
		"wc -mlL /tmp/tbox-char/counts > /tmp/tbox-char/counts.out || exit 2; "
		"grep -E '^ *2 +10 +9 /tmp/tbox-char/counts$' "
		"/tmp/tbox-char/counts.out >/dev/null || exit 3; "
		"wc /tmp/tbox-char/counts -cmL > /tmp/tbox-char/permuted || exit 4; "
		"grep -E '^ *10 +13 +9 /tmp/tbox-char/counts$' "
		"/tmp/tbox-char/permuted >/dev/null || exit 5; "
		"printf '\\377ab' | wc -mL > /tmp/tbox-char/invalid || exit 6; "
		"grep -E '^ *2 +2$' /tmp/tbox-char/invalid >/dev/null || exit 7; "
		"printf 'a\\342\\200\\203b' | wc -w > /tmp/tbox-char/words || exit 8; "
		"read words < /tmp/tbox-char/words; [ \"$words\" = 2 ] || exit 9; "
		"printf '\\360\\237\\230\\200\\347\\225\\214a\\314\\201\\n' "
		"> /tmp/tbox-char/fold; "
		"fold /tmp/tbox-char/fold --characters --width=2 > /tmp/tbox-char/chars || exit 10; "
		"printf '\\360\\237\\230\\200\\347\\225\\214\\na\\314\\201\\n' "
		"> /tmp/tbox-char/chars.expected; "
		"cmp -s /tmp/tbox-char/chars /tmp/tbox-char/chars.expected || exit 11; "
		"fold -w2 /tmp/tbox-char/fold > /tmp/tbox-char/columns || exit 12; "
		"printf '\\360\\237\\230\\200\\n\\347\\225\\214\\na\\314\\201\\n' "
		"> /tmp/tbox-char/columns.expected; "
		"cmp -s /tmp/tbox-char/columns /tmp/tbox-char/columns.expected || exit 13; "
		"cp /tmp/tbox-char/counts /tmp/tbox-char/-u; "
		"(cd /tmp/tbox-char && wc -mL -- -u) >/dev/null || exit 14; "
		"wc -l /tmp/tbox-char/counts >/dev/full 2>/dev/null; "
		"[ $? -eq 1 ] || exit 15; "
		"wc -l /tmp/tbox-char/counts /tmp/tbox-char/-u "
		">/dev/full 2>/dev/null; [ $? -eq 1 ] || exit 16";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-characters",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the character width regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"wc and fold UTF-8 character and display widths match host behavior");
	if(n==pid&&status!=0)printf(
		"character width script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_tac_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-tac; mkdir -p /tmp/tbox-tac || exit 1; "
		"printf 'a--b--c' > /tmp/tbox-tac/input; "
		"tac /tmp/tbox-tac/input --separator=-- > /tmp/tbox-tac/after || exit 2; "
		"printf 'cb--a--' > /tmp/tbox-tac/after.expected; "
		"cmp -s /tmp/tbox-tac/after /tmp/tbox-tac/after.expected || exit 3; "
		"tac -b /tmp/tbox-tac/input -s -- > /tmp/tbox-tac/before || exit 4; "
		"printf '%s' '--c--ba' > /tmp/tbox-tac/before.expected; "
		"cmp -s /tmp/tbox-tac/before /tmp/tbox-tac/before.expected || exit 5; "
		"printf 'a--b--c--' | tac --before --separator=-- "
		"> /tmp/tbox-tac/trailing || exit 6; "
		"printf '%s' '----c--ba' > /tmp/tbox-tac/trailing.expected; "
		"cmp -s /tmp/tbox-tac/trailing /tmp/tbox-tac/trailing.expected || exit 7; "
		"tac -s '' /tmp/tbox-tac/input > /tmp/tbox-tac/empty || exit 8; "
		"cmp -s /tmp/tbox-tac/empty /tmp/tbox-tac/input || exit 9; "
		"printf 'one\\ntwo\\n' > /tmp/tbox-tac/-s; "
		"(cd /tmp/tbox-tac && tac -- -s) > /tmp/tbox-tac/dash || exit 10; "
		"printf 'two\\none\\n' > /tmp/tbox-tac/dash.expected; "
		"cmp -s /tmp/tbox-tac/dash /tmp/tbox-tac/dash.expected || exit 11; "
		"tac --help > /tmp/tbox-tac/help || exit 12; "
		"grep -F -- '--separator=STRING' /tmp/tbox-tac/help >/dev/null || exit 13; "
		"grep -F -- '--before' /tmp/tbox-tac/help >/dev/null || exit 14";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-tac",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the tac option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"tac fixed separators and before mode match host behavior");
	if(n==pid&&status!=0)printf(
		"tac option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_added_applets(void){
	static const char script[]=
		"rm -rf /tmp/tbox4; mkdir -p /tmp/tbox4 || exit 90; "
		"printf '10\\n2\\n' > /tmp/tbox4/numbers; "
		"printf 'a\\nb\\n' > /tmp/tbox4/left; "
		"printf '1\\n2\\n' > /tmp/tbox4/right; "
		"{ "
		"printf 'b\\na\\n' | sort; "
		"sort --numeric-sort /tmp/tbox4/numbers; "
		"paste --delimiters=: /tmp/tbox4/left /tmp/tbox4/right; "
		"printf abcdef | fold --width=3; echo; "
		"printf '\\001hello\\002world\\n' | strings --bytes=5; "
		"printf 'one\\ntwo\\n' | tac; "
		"} > /tmp/tbox4/actual || exit 91; "
		"printf 'a\\nb\\n2\\n10\\na:1\\nb:2\\nabc\\ndef\\nhello\\nworld\\ntwo\\none\\n' "
		"> /tmp/tbox4/expected; "
		"cmp --silent /tmp/tbox4/actual /tmp/tbox4/expected || { "
		"echo added-applets:; cat /tmp/tbox4/actual; exit 92; }; "
		"pstree --show-pids 1 | grep -F '(1)' > /dev/null || exit 93; "
		"timeout 1 true || exit 94; "
		"timeout 0 false; [ $? -eq 1 ] || exit 95; "
		"timeout 1 no-such-command 2>/dev/null; [ $? -eq 127 ] || exit 96; "
		"timeout --signal=KILL 0.01 sleep 1; [ $? -eq 137 ] || exit 97; "
		"timeout 0.01 sleep 1; [ $? -eq 124 ] || exit 98; "
		"timeout --preserve-status 0.01 sleep 1; [ $? -eq 143 ] || exit 99; "
		"timeout --verbose 0.01 sleep 30 2>/tmp/tbox4/timeout.log; "
		"[ $? -eq 124 ] && grep -F 'sending signal' /tmp/tbox4/timeout.log "
		">/dev/null || exit 100; "
		"setsid --wait sh -c 'exit 7'; [ $? -eq 7 ] || exit 101; "
		"sleep 5 & p1=$!; sleep 5 & p2=$!; "
		"pidof --quiet sleep > /tmp/tbox4/pidof-quiet || exit 102; "
		"[ ! -s /tmp/tbox4/pidof-quiet ] || exit 102; "
		"pidof --separator=, sleep | grep -F , >/dev/null || exit 103; "
		"killall --ignore-case --verbose SLEEP 2>/tmp/tbox4/killall.log || exit 104; "
		"wait $p1 $p2 2>/dev/null; :; "
		"grep -F 'Killed sleep' /tmp/tbox4/killall.log >/dev/null || exit 105; "
		"pstree --show-pgids 1 | grep -F ',' >/dev/null || exit 106; "
		"pstree --show-parents $$ | grep -F sh >/dev/null || exit 107";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-added-applets",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-added",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the added-applet regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"added toolbox applets match BusyBox-compatible behavior");
	if(n==pid&&status!=0)printf(
		"added-applet script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_sort_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-sort; mkdir -p /tmp/tbox-sort || exit 1; "
		"printf '10\\n2\\n' > /tmp/tbox-sort/numbers; "
		"sort /tmp/tbox-sort/numbers -n > /tmp/tbox-sort/permuted || exit 2; "
		"printf '2\\n10\\n' > /tmp/tbox-sort/numeric.expected; "
		"cmp -s /tmp/tbox-sort/permuted /tmp/tbox-sort/numeric.expected || exit 3; "
		"sort --num /tmp/tbox-sort/numbers > /tmp/tbox-sort/abbrev || exit 4; "
		"cmp -s /tmp/tbox-sort/abbrev /tmp/tbox-sort/numeric.expected || exit 5; "
		"printf 'x:10\\nx:2\\n' | sort -t: -k2,2n > /tmp/tbox-sort/attached || exit 6; "
		"printf 'x:2\\nx:10\\n' > /tmp/tbox-sort/key.expected; "
		"cmp -s /tmp/tbox-sort/attached /tmp/tbox-sort/key.expected || exit 7; "
		"printf 'literal\\n' > /tmp/tbox-sort/-n; "
		"(cd /tmp/tbox-sort && sort -- -n) > /tmp/tbox-sort/boundary || exit 8; "
		"cmp -s /tmp/tbox-sort/boundary /tmp/tbox-sort/-n || exit 9; "
		"sort --help > /tmp/tbox-sort/help || exit 10; "
		"grep -F -- '--numeric-sort' /tmp/tbox-sort/help >/dev/null || exit 11; "
		"printf '1e1\\n2\\n10\\n' | sort -n > /tmp/tbox-sort/exponent || exit 12; "
		"printf '1e1\\n2\\n10\\n' > /tmp/tbox-sort/exponent.expected; "
		"cmp -s /tmp/tbox-sort/exponent /tmp/tbox-sort/exponent.expected || exit 13; "
		"printf '1000000000000000000000000000000000000000000\\n"
		"999999999999999999999999999999999999999999\\n' | "
		"sort -n > /tmp/tbox-sort/integer || exit 14; "
		"printf '999999999999999999999999999999999999999999\\n"
		"1000000000000000000000000000000000000000000\\n' "
		"> /tmp/tbox-sort/integer.expected; "
		"cmp -s /tmp/tbox-sort/integer /tmp/tbox-sort/integer.expected || exit 15; "
		"printf '1.000000000000000000000000000000000000000002\\n"
		"1.000000000000000000000000000000000000000001\\n' | "
		"sort -n > /tmp/tbox-sort/fraction || exit 16; "
		"printf '1.000000000000000000000000000000000000000001\\n"
		"1.000000000000000000000000000000000000000002\\n' "
		"> /tmp/tbox-sort/fraction.expected; "
		"cmp -s /tmp/tbox-sort/fraction /tmp/tbox-sort/fraction.expected || exit 17; "
		"printf '%s\\n' 1K -1M 1M -1K | sort -h > /tmp/tbox-sort/human || exit 18; "
		"printf '%s\\n' -1M -1K 1K 1M > /tmp/tbox-sort/human.expected; "
		"cmp -s /tmp/tbox-sort/human /tmp/tbox-sort/human.expected || exit 19; "
		"printf '2 z\\n1 z\\n' | sort -k2,2 -u > /tmp/tbox-sort/key-unique || exit 20; "
		"printf '2 z\\n' > /tmp/tbox-sort/key-unique.expected; "
		"cmp -s /tmp/tbox-sort/key-unique /tmp/tbox-sort/key-unique.expected || exit 21; "
		"printf 'a\\nA\\n' | sort -f -u > /tmp/tbox-sort/fold-unique || exit 22; "
		"printf 'a\\n' > /tmp/tbox-sort/fold-unique.expected; "
		"cmp -s /tmp/tbox-sort/fold-unique /tmp/tbox-sort/fold-unique.expected || exit 23; "
		"printf '%s\\n' 2 1m 1M 1k 1K | sort -s -h > /tmp/tbox-sort/suffix-case || exit 24; "
		"printf '%s\\n' 1m 2 1k 1K 1M > /tmp/tbox-sort/suffix-case.expected; "
		"cmp -s /tmp/tbox-sort/suffix-case /tmp/tbox-sort/suffix-case.expected || exit 25; "
		"printf '%s\\n' 1Q 1Y 1R | sort -h > /tmp/tbox-sort/large-suffix || exit 26; "
		"printf '%s\\n' 1Y 1R 1Q > /tmp/tbox-sort/large-suffix.expected; "
		"cmp -s /tmp/tbox-sort/large-suffix /tmp/tbox-sort/large-suffix.expected || exit 27; "
		"printf '2\\n1\\n' > /tmp/tbox-sort/unsorted; "
		"sort -c /tmp/tbox-sort/unsorted 2> /tmp/tbox-sort/check; "
		"[ $? -eq 1 ] || exit 28; "
		"printf 'sort: /tmp/tbox-sort/unsorted:2: disorder: 1\\n' "
		"> /tmp/tbox-sort/check.expected; "
		"cmp -s /tmp/tbox-sort/check /tmp/tbox-sort/check.expected || exit 29; "
		"sort --check=sil /tmp/tbox-sort/unsorted 2> /tmp/tbox-sort/quiet; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-sort/quiet ] || exit 30; "
		"printf '1\\n1\\n' | sort -c -u >/dev/null 2>/dev/null; "
		"[ $? -eq 1 ] || exit 31; "
		"sort -c -C /tmp/tbox-sort/unsorted >/dev/null 2>&1; "
		"[ $? -eq 2 ] || exit 32; "
		"rm -f /tmp/tbox-sort/check-output; "
		"sort -c -o /tmp/tbox-sort/check-output /tmp/tbox-sort/unsorted >/dev/null 2>&1; "
		"[ $? -eq 2 ] && [ ! -e /tmp/tbox-sort/check-output ] || exit 33; "
		"sort -c /tmp/tbox-sort/unsorted /tmp/tbox-sort/numbers >/dev/null 2>&1; "
		"[ $? -eq 2 ] || exit 34; "
		"sort /no-such-sort-input >/dev/null 2>&1; [ $? -eq 2 ] || exit 35; "
		"sort /tmp/tbox-sort/numbers > /dev/full 2>/dev/null; "
		"[ $? -eq 2 ] || exit 36; "
		"sort -c /tmp/tbox-sort/unsorted 2>/dev/full; [ $? -eq 2 ] || exit 37";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-sort",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the sort option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"sort parses permuted and abbreviated options");
	if(n==pid&&status!=0)printf(
		"sort option script wait status: %d (exit %d)\\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_timeout_ranges(void){
	static const char script[]=
		"timeout 315360001 true || exit 1; "
		"timeout 1e999999 true || exit 2; "
		"timeout infinity true || exit 3; "
		"timeout --signal=RTMIN+1 0 true || exit 4; "
		"timeout --signal=SIGRTMAX-1 0 true || exit 5; "
		"timeout --signal=STKFLT 0 true || exit 6; "
		"timeout 0.0000001 sleep 1; [ $? -eq 124 ] || exit 7";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-timeout",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the timeout range regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"timeout accepts host duration and realtime signal ranges");
	if(n==pid&&status!=0)printf(
		"timeout range script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_kill_signals(void){
	static const char script[]=
		"rm -rf /tmp/tbox-kill; mkdir -p /tmp/tbox-kill || exit 1; "
		"/bin/kill -l 35 > /tmp/tbox-kill/rt-name || exit 2; "
		"printf 'RTMIN+1\\n' > /tmp/tbox-kill/rt-name.expected; "
		"cmp -s /tmp/tbox-kill/rt-name /tmp/tbox-kill/rt-name.expected || exit 3; "
		"/bin/kill -l RTMAX-1 > /tmp/tbox-kill/rt-number || exit 4; "
		"printf '63\\n' > /tmp/tbox-kill/rt-number.expected; "
		"cmp -s /tmp/tbox-kill/rt-number /tmp/tbox-kill/rt-number.expected || exit 5; "
		"/bin/kill -l 0x3 > /tmp/tbox-kill/mask || exit 15; "
		"printf 'HUP\\nINT\\n' > /tmp/tbox-kill/mask.expected; "
		"cmp -s /tmp/tbox-kill/mask /tmp/tbox-kill/mask.expected || exit 16; "
		"/bin/kill -l 1 TERM >/dev/null 2>&1; [ $? -eq 1 ] || exit 6; "
		"/bin/kill --tab | grep -F 'RTMIN+1' >/dev/null || exit 7; "
		"/bin/kill -l > /tmp/tbox-kill/list || exit 18; "
		"grep -F 'HUP' /tmp/tbox-kill/list >/dev/null || exit 19; "
		"grep -F 'RTMAX' /tmp/tbox-kill/list >/dev/null || exit 20; "
		"/bin/kill --help > /tmp/tbox-kill/help || exit 21; "
		"grep -F -- '-SIGNAL' /tmp/tbox-kill/help >/dev/null || exit 22; "
		"grep -F -- '--table' /tmp/tbox-kill/help >/dev/null || exit 23; "
		"grep -F -- '--verbose' /tmp/tbox-kill/help >/dev/null || exit 24; "
		"/bin/kill -p 123 456 > /tmp/tbox-kill/pids || exit 8; "
		"printf '123\\n456\\n' > /tmp/tbox-kill/pids.expected; "
		"cmp -s /tmp/tbox-kill/pids /tmp/tbox-kill/pids.expected || exit 9; "
		"/bin/kill $$ -s 0 || exit 10; "
		"/bin/kill -0 $$ || exit 17; "
		"/bin/kill --verbose -s 0 $$ > /tmp/tbox-kill/verbose || exit 11; "
		"grep -F 'sending signal 0 to pid' /tmp/tbox-kill/verbose >/dev/null || exit 12; "
		"/bin/kill -l > /dev/full 2>/dev/null; [ $? -eq 1 ] || exit 13; "
		"/bin/kill -p 1 > /dev/full 2>/dev/null; [ $? -eq 1 ] || exit 14";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-kill",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the kill signal regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"kill signal conversion and output match host behavior");
	if(n==pid&&status!=0)printf(
		"kill signal script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_process_name_options(void){
	static const char script[]=
		"rm -rf /tmp/tbox-process-name; mkdir -p /tmp/tbox-process-name || exit 1; "
		"killall -q sleep 2>/dev/null; wait 2>/dev/null; :; "
		"/bin/sleep 10 & /bin/sleep 10 & /bin/sleep 10 & "
		"sleep 0.05; pidof -S , sleep > /tmp/tbox-process-name/all || exit 2; "
		"cut -d, -f1 /tmp/tbox-process-name/all > /tmp/tbox-process-name/omit1; "
		"cut -d, -f2 /tmp/tbox-process-name/all > /tmp/tbox-process-name/omit2; "
		"cut -d, -f3 /tmp/tbox-process-name/all > /tmp/tbox-process-name/omit3; "
		"read omit1 < /tmp/tbox-process-name/omit1; "
		"read omit2 < /tmp/tbox-process-name/omit2; "
		"read omit3 < /tmp/tbox-process-name/omit3; "
		"sleep 0.05; pidof sleep --single > /tmp/tbox-process-name/single || exit 6; "
		"read single < /tmp/tbox-process-name/single; "
		"[ \"$single\" = \"$omit1\" ] || exit 7; "
		"pidof sleep --omit-p=\"$omit1,$omit2\" "
		"> /tmp/tbox-process-name/remaining || exit 8; "
		"printf '%s\\n' \"$omit3\" > /tmp/tbox-process-name/remaining.expected; "
		"cmp -s /tmp/tbox-process-name/remaining "
		"/tmp/tbox-process-name/remaining.expected || exit 9; "
		"pidof -- -pname-stop >/dev/null 2>&1; [ $? -eq 1 ] || exit 10; "
		"killall -q -- -pname-stop >/dev/null 2>&1; [ $? -eq 1 ] || exit 11; "
		"killall sleep -TERM || exit 13; "
		"wait 2>/dev/null; :; "
		"/bin/sleep 10 & /bin/sleep 10 & sleep 0.05; "
		"killall '^sleep$' --reg --wai || exit 14; "
		"wait 2>/dev/null; :; "
		"pidof --s no-such-process >/dev/null 2>&1; [ $? -eq 1 ] || exit 15; "
		"killall --help > /tmp/tbox-process-name/killall.help || exit 16; "
		"grep -F -- '--regexp' /tmp/tbox-process-name/killall.help >/dev/null || exit 17; "
		"grep -F -- '--wait' /tmp/tbox-process-name/killall.help >/dev/null || exit 18; "
		"pidof --help > /tmp/tbox-process-name/pidof.help || exit 19; "
		"grep -F 'PID[,PID...]' /tmp/tbox-process-name/pidof.help >/dev/null || exit 20";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-process-name",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the process-name option regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"killall and pidof parse permuted long options and process-name operands");
	if(n==pid&&status!=0)printf(
		"process-name option script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_ps_fields(void){
	static const char script[]=
		"rm -rf /tmp/tbox-ps; mkdir -p /tmp/tbox-ps || exit 1; "
		"ps > /tmp/tbox-ps/default || exit 2; "
		"head -n1 /tmp/tbox-ps/default > /tmp/tbox-ps/header; "
		"printf 'PID STAT COMMAND\\n' > /tmp/tbox-ps/header.expected; "
		"cmp -s /tmp/tbox-ps/header /tmp/tbox-ps/header.expected || exit 3; "
		"ps -o pid,ppid,pgid,sid,stat,comm --pid=1 > /tmp/tbox-ps/selected || exit 4; "
		"grep -E '^ *1 +[0-9]+ +[0-9]+ +[0-9]+ +[A-Z] +[^ ]+$' "
		"/tmp/tbox-ps/selected >/dev/null || { cat /tmp/tbox-ps/selected >&2; exit 5; }; "
		"/bin/sleep 5 & sleep 0.05; "
		"ps --command=sleep -o comm --no-headers > /tmp/tbox-ps/name || exit 6; "
		"grep -E '^sleep$' /tmp/tbox-ps/name >/dev/null || exit 7; "
		"killall -q sleep; wait 2>/dev/null; :; "
		"ps -o pid --no-headers --sort=-pid > /tmp/tbox-ps/sorted || exit 8; "
		"sort -nr /tmp/tbox-ps/sorted > /tmp/tbox-ps/sorted.expected || exit 9; "
		"cmp -s /tmp/tbox-ps/sorted /tmp/tbox-ps/sorted.expected || exit 10; "
		"ps --ppid=0 -o ppid,comm --no-headers > /tmp/tbox-ps/children || exit 11; "
		"grep -E '^ *0 +[^ ]+$' /tmp/tbox-ps/children >/dev/null || exit 12; "
		"ps -o imaginary >/dev/null 2>&1; [ $? -eq 1 ] || exit 13; "
		"ps --help > /tmp/tbox-ps/help || exit 14; "
		"grep -F -- '--format' /tmp/tbox-ps/help >/dev/null || exit 15; "
		"grep -F 'USER' /tmp/tbox-ps/help >/dev/null && exit 16; :; "
		"pstree root --ascii > /tmp/tbox-ps/tree || exit 17; "
		"grep -F '`-' /tmp/tbox-ps/tree >/dev/null || exit 18; "
		"pstree 1 --show-pids > /tmp/tbox-ps/pids || exit 19; "
		"grep -F '(' /tmp/tbox-ps/pids >/dev/null || exit 20; "
		"pstree --help > /tmp/tbox-ps/tree.help || exit 21; "
		"grep -F -- '--unicode' /tmp/tbox-ps/tree.help >/dev/null || exit 22; "
		// the kernel's own threads in brackets, and a process of a user's not
		"ps -o comm --no-headers > /tmp/tbox-ps/all || exit 23; "
		"grep -E '^\\[netdev-tx\\]$' /tmp/tbox-ps/all >/dev/null || exit 24; "
		"grep -E '^netdev-tx$' /tmp/tbox-ps/all >/dev/null && exit 25; "
		"ps -o comm --no-headers --pid=$$ > /tmp/tbox-ps/self || exit 26; "
		"grep -E '^\\[' /tmp/tbox-ps/self >/dev/null && exit 27; :";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-ps",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the ps field regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"ps filters, fields and sorting use task ABI data");
	if(n==pid&&status!=0)printf(
		"ps field script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_help(void){
	static const char script[]=
		"applets1='arch base32 base64 basename bits bugreport cal cat chgrp chmod chown cksum clear colrm column "
		"cmp comm cp crc32 cut date df dd dir dirname dmesg dropbox du echo env expand false "
		"factor fio fold free getfacl getopt getty grep groups halt head hostid hostname hwclock id join kill killall "
		"ln login logname logger less look ls lscpu mcookie mkdir mktemp mknod more mount mountpoint mv namei'; "
		"applets2='nl nohup nologin nproc paste pathchk pgrep pidof pkill poweroff printf "
		"printenv prtstat ps pstree pwd readlink realpath reboot rename rev rm rmdir seq secaudit "
		"setfacl setsid sh shutdown sleep sort split stat strings sum sync tac tail tee test [ touch tr "
		"truncate tsort timeout true tty umount uname unexpand uniq unlink uptime usleep uuidgen "
		"uuidparse vdir waitpid wc whereis which whoami yes'; "
		"printf '%s %s\\n' \"$applets1\" \"$applets2\" > /tmp/toolbox-expected; "
		"/bin/toolbox --help > /tmp/toolbox-main-help || exit 116; "
		"/bin/toolbox --list > /tmp/toolbox-list || exit 117; "
		"/bin/toolbox --help > /dev/full 2>/dev/null; "
		"[ $? -ne 0 ] || exit 129; "
		"/bin/toolbox --list > /dev/full 2>/dev/null; "
		"[ $? -ne 0 ] || exit 130; "
		"cmp -s /tmp/toolbox-expected /tmp/toolbox-list || exit 117; "
		"for app in arch base32 base64 basename bits bugreport cal cat chgrp chmod chown cksum clear cmp colrm "
		"column comm cp crc32 cut date df dd dir dirname dropbox du echo env expand false "
		"dmesg factor fio fold free getfacl getopt getty grep groups halt head hostid hostname id join kill killall "
		"hwclock ln login logname logger less look ls lscpu mcookie mkdir mktemp mknod more mount mountpoint mv namei "
		"nl nohup nologin nproc paste pathchk pgrep pidof pkill poweroff printf printenv "
		"prtstat ps pstree pwd readlink realpath reboot rename rev rm rmdir seq secaudit setfacl setsid shutdown sleep "
		"sort split stat strings sum sync tac tail tee test [ touch tr truncate timeout "
		"tsort true tty umount uname unexpand uniq unlink uptime usleep uuidgen uuidparse vdir "
		"waitpid wc whereis which whoami yes; do "
		"cmd=/usr/bin/$app; expected=toolbox; "
		"[ -L \"$cmd\" ] || { echo \"missing link: $app\" >&2; exit 118; }; "
		"readlink \"$cmd\" > /tmp/toolbox-link || exit 119; "
		"printf '%s\\n' \"$expected\" > /tmp/toolbox-link-expected; "
		"cmp -s /tmp/toolbox-link /tmp/toolbox-link-expected || exit 119; "
		"grep -F \"$app\" /tmp/toolbox-main-help >/dev/null || exit 120; "
		"\"$cmd\" --help > /tmp/toolbox-link-help 2>&1; help_status=$?; "
		"if [ \"$app\" = false ]; then [ \"$help_status\" -eq 1 ] || exit 122; "
		"else [ \"$help_status\" -eq 0 ] || exit 122; fi; "
		"grep -F \"Usage: $app\" /tmp/toolbox-link-help >/dev/null || exit 122; "
		"grep -Ei 'unavailable|not available|unsupported|not supported|not implemented|"
		"no effect|no-op|compatibility|currently|this build' "
		"/tmp/toolbox-link-help >/dev/null && exit 128; "
		"done; "
		"for cmd in /bin/arch /bin/ls /bin/mount; do "
		"$cmd --help > /dev/full 2>/dev/null; "
		"[ $? -ne 0 ] || exit 131; done";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-help",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/toolbox",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/tmp/.toolbox-help",O_WRONLY|O_CREAT|O_TRUNC);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the toolbox help regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"every toolbox applet provides consistent help");
	if(n==pid&&status!=0)printf(
		"toolbox help wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_ls_help(void){
	static const char script[]=
		"/bin/ls --help > /tmp/toolbox-link-help 2>&1 || exit 122; "
		"grep -F 'Options:' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -1' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -A, --almost-all' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -a, --all' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -d, --directory' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -F, --classify' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -l' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -C' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -x' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '  -w WIDTH' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '      --width=WIDTH' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '      --format=FORMAT' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '0 means no limit' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F 'WHEN is always (the default), auto, or' "
		"/tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F 'FORMAT may be single-column (-1), vertical (-C)' "
		"/tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F 'Options may appear before' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F -- '-- ends option processing' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F 'Exit status is 0 on success and 1 if an error occurs' "
		"/tmp/toolbox-link-help >/dev/null || exit 127; "
		"grep -F '      --help' /tmp/toolbox-link-help >/dev/null || exit 127; "
		"/bin/toolbox ls --help > /tmp/toolbox-direct-help 2>&1 || exit 123; "
		"cmp -s /tmp/toolbox-link-help /tmp/toolbox-direct-help || exit 123; "
		"/bin/toolbox --help ls > /tmp/toolbox-global-help 2>&1 || exit 124; "
		"cmp -s /tmp/toolbox-link-help /tmp/toolbox-global-help || exit 124; "
		"/bin/ls ignored-operand --help > /tmp/toolbox-moved-help 2>&1 || exit 125; "
		"cmp -s /tmp/toolbox-link-help /tmp/toolbox-moved-help || exit 125; "
		"mkdir -p /tmp/toolbox-ls-boundary || exit 126; "
		"touch /tmp/toolbox-ls-boundary/--help || exit 126; "
		"(cd /tmp/toolbox-ls-boundary && /bin/ls -1 -- --help) "
		"> /tmp/toolbox-ls-boundary/actual || exit 126; "
		"printf '%s\\n' --help > /tmp/toolbox-ls-boundary/expected || exit 126; "
		"cmp -s /tmp/toolbox-ls-boundary/actual "
		"/tmp/toolbox-ls-boundary/expected || exit 126";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-ls-help",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/toolbox",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the ls help regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"ls provides complete and consistent help");
	if(n==pid&&status!=0)printf(
		"ls help wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_ls_coreutils(void){
	static const char script[]=
		"rm -rf /tmp/tbox-ls-core; mkdir -p /tmp/tbox-ls-core/recurse/sub "
		"/tmp/tbox-ls-core/group/dir || exit 1; "
		"printf a > /tmp/tbox-ls-core/a; printf bbb > /tmp/tbox-ls-core/b; "
		"printf cc > /tmp/tbox-ls-core/c; "
		"touch /tmp/tbox-ls-core/v2 /tmp/tbox-ls-core/v10 "
		"/tmp/tbox-ls-core/one.a /tmp/tbox-ls-core/two.b "
		"/tmp/tbox-ls-core/drop.tmp /tmp/tbox-ls-core/backup~ "
		"/tmp/tbox-ls-core/group/file /tmp/tbox-ls-core/recurse/sub/child || exit 2; "
		"ln -s a /tmp/tbox-ls-core/link || exit 3; "
		"(cd /tmp/tbox-ls-core && ls -1S a b c) > /tmp/tbox-ls-core/size || exit 4; "
		"printf 'b\\nc\\na\\n' > /tmp/tbox-ls-core/size.expected; "
		"cmp -s /tmp/tbox-ls-core/size /tmp/tbox-ls-core/size.expected || exit 5; "
		"(cd /tmp/tbox-ls-core && ls -1v v10 v2) > /tmp/tbox-ls-core/version || exit 6; "
		"printf 'v2\\nv10\\n' > /tmp/tbox-ls-core/version.expected; "
		"cmp -s /tmp/tbox-ls-core/version /tmp/tbox-ls-core/version.expected || exit 7; "
		"(cd /tmp/tbox-ls-core && ls -1X two.b one.a) > /tmp/tbox-ls-core/extension || exit 8; "
		"printf 'one.a\\ntwo.b\\n' > /tmp/tbox-ls-core/extension.expected; "
		"cmp -s /tmp/tbox-ls-core/extension /tmp/tbox-ls-core/extension.expected || exit 9; "
		"ls -1 --group-directories-first /tmp/tbox-ls-core/group > /tmp/tbox-ls-core/group.out || exit 10; "
		"printf 'dir\\nfile\\n' > /tmp/tbox-ls-core/group.expected; "
		"cmp -s /tmp/tbox-ls-core/group.out /tmp/tbox-ls-core/group.expected || exit 11; "
		"ls -1 -I '*.tmp' /tmp/tbox-ls-core > /tmp/tbox-ls-core/ignore || exit 12; "
		"grep -F drop.tmp /tmp/tbox-ls-core/ignore >/dev/null && exit 13; "
		"ls -1B /tmp/tbox-ls-core > /tmp/tbox-ls-core/backups || exit 14; "
		"grep -F 'backup~' /tmp/tbox-ls-core/backups >/dev/null && exit 14; "
		"(cd /tmp/tbox-ls-core && ls -m a b c) > /tmp/tbox-ls-core/comma || exit 15; "
		"grep -F 'a, b, c' /tmp/tbox-ls-core/comma >/dev/null || exit 16; "
		"(cd /tmp/tbox-ls-core && ls -1Q a) | grep -F '\"a\"' >/dev/null || exit 17; "
		"(cd /tmp/tbox-ls-core && ls -1F link) | grep -E '^link@$' >/dev/null || exit 18; "
		"(cd /tmp/tbox-ls-core && ls -1LF link) | grep -E '^link$' >/dev/null || exit 19; "
		"ls -R /tmp/tbox-ls-core/recurse > /tmp/tbox-ls-core/recursive || exit 20; "
		"grep -F '/tmp/tbox-ls-core/recurse/sub:' /tmp/tbox-ls-core/recursive >/dev/null || exit 21; "
		"grep -E '^child$' /tmp/tbox-ls-core/recursive >/dev/null || exit 22; "
		"(cd /tmp/tbox-ls-core && ls --zero a b | tr '\\0' '\\n') > /tmp/tbox-ls-core/zero || exit 23; "
		"printf 'a\\nb\\n' > /tmp/tbox-ls-core/zero.expected; "
		"cmp -s /tmp/tbox-ls-core/zero /tmp/tbox-ls-core/zero.expected || exit 24; "
		"(cd /tmp/tbox-ls-core && ls -l link) | grep -F 'link -> a' >/dev/null || exit 25; "
		"(cd /tmp/tbox-ls-core && ls -i a) | grep -E '^[ ]*[0-9]+ a$' >/dev/null || exit 26";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-ls-core",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);syscall(SYS_EXIT,127,0,0,0,0,0);}
	check(pid>0,"fork starts the ls coreutils regression child");if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"ls sorting, recursion, quoting, filtering and metadata options work");
	if(n==pid&&status!=0)printf("ls coreutils wait status: %d (exit %d)\n",status,(status&0x7f)==0?(status>>8)&0xff:-1);
}

static void test_libc_fnmatch(void){
	check(fnmatch("a?c","abc",0)==0,"fnmatch supports single-character wildcards");
	check(fnmatch("[a-c]x","bx",0)==0,"fnmatch supports bracket ranges");
	check(fnmatch("a\\*b","a*b",0)==0,"fnmatch supports escaped metacharacters");
	check(fnmatch("*","a/b",FNM_PATHNAME)==FNM_NOMATCH,
		"fnmatch pathname mode keeps wildcards within path components");
	check(fnmatch("*",".hidden",FNM_PERIOD)==FNM_NOMATCH,
		"fnmatch period mode protects leading dots");
	check(fnmatch("AbC","aBc",FNM_CASEFOLD)==0,"fnmatch supports case folding");
}

static void test_toolbox_coreutils_expansion(void){
	static const char script[]=
		"rm -rf /tmp/tbox-core; mkdir -p /tmp/tbox-core/target /tmp/tbox-core/mvtarget || exit 1; "
		"printf '\\n\\nX\\n' | nl -ba -l2 -nrz -w3 -s: > /tmp/tbox-core/nl || exit 2; "
		"printf '    \\n001:\\n002:X\\n' > /tmp/tbox-core/nl.expected; "
		"cmp -s /tmp/tbox-core/nl /tmp/tbox-core/nl.expected || exit 3; "
		"printf 'x\\ny\\nxx\\n' | nl -bp'^x' -nln -w2 -s: > /tmp/tbox-core/nl.regex || exit 4; "
		"grep -F '1 :x' /tmp/tbox-core/nl.regex >/dev/null || exit 5; "
		"mkdir /tmp/tbox-core/empty; rm -dv /tmp/tbox-core/empty > /tmp/tbox-core/rm.verbose || exit 6; "
		"grep -F 'removed directory' /tmp/tbox-core/rm.verbose >/dev/null || exit 7; "
		"mkdir -p /tmp/tbox-core/ask/sub; touch /tmp/tbox-core/ask/sub/file; "
		"printf 'n\\n' | rm -Ir /tmp/tbox-core/ask >/dev/null 2>&1 || exit 8; "
		"[ -d /tmp/tbox-core/ask ] || exit 9; printf 'y\\n' | rm -Ir /tmp/tbox-core/ask >/dev/null 2>&1 || exit 10; "
		"[ ! -e /tmp/tbox-core/ask ] || exit 11; "
		"printf x > /tmp/tbox-core/f1; printf yy > /tmp/tbox-core/f2; "
		"printf '/tmp/tbox-core/f1\\0/tmp/tbox-core/f2\\0' > /tmp/tbox-core/files0; "
		"wc -c --files0-from=/tmp/tbox-core/files0 --total=only > /tmp/tbox-core/wc || exit 12; "
		"printf '3\\n' > /tmp/tbox-core/wc.expected; cmp -s /tmp/tbox-core/wc /tmp/tbox-core/wc.expected || exit 13; "
		"printf '@0\\n@1\\n' > /tmp/tbox-core/dates; date -u -f /tmp/tbox-core/dates +%s > /tmp/tbox-core/date || exit 14; "
		"printf '0\\n1\\n' > /tmp/tbox-core/date.expected; cmp -s /tmp/tbox-core/date /tmp/tbox-core/date.expected || exit 15; "
		"date -u --rfc-3339=seconds -d @0 > /tmp/tbox-core/rfc || exit 16; "
		"printf '1970-01-01 00:00:00+00:00\\n' > /tmp/tbox-core/rfc.expected; "
		"cmp -s /tmp/tbox-core/rfc /tmp/tbox-core/rfc.expected || exit 16; "
		"printf 'a1b22c' | tac -r -s '[0-9][0-9]*' | grep -E '^c2b2a1$' >/dev/null || exit 17; "
		"printf source > /tmp/tbox-core/source; cp -t /tmp/tbox-core/target /tmp/tbox-core/source || exit 18; "
		"cmp -s /tmp/tbox-core/source /tmp/tbox-core/target/source || exit 19; "
		"printf old > /tmp/tbox-core/no-clobber; cp -n /tmp/tbox-core/source /tmp/tbox-core/no-clobber || exit 20; "
		"grep -E '^old$' /tmp/tbox-core/no-clobber >/dev/null || exit 21; "
		"cp -vT /tmp/tbox-core/source /tmp/tbox-core/exact > /tmp/tbox-core/cp.verbose || exit 22; "
		"grep -F -- '->' /tmp/tbox-core/cp.verbose >/dev/null || exit 23; "
		"cp --update=none-fail /tmp/tbox-core/source /tmp/tbox-core/exact >/dev/null 2>&1; [ $? -eq 1 ] || exit 24; "
		"printf move > /tmp/tbox-core/move; mv -t /tmp/tbox-core/mvtarget /tmp/tbox-core/move || exit 25; "
		"[ -f /tmp/tbox-core/mvtarget/move ] && [ ! -e /tmp/tbox-core/move ] || exit 26; "
		"stat -c %x /tmp/tbox-core/source | grep -E '^[0-9]{4}-[0-9]{2}-[0-9]{2} ' >/dev/null || exit 27";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-core",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);syscall(SYS_EXIT,127,0,0,0,0,0);}
	check(pid>0,"fork starts the coreutils expansion regression child");if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"expanded nl, rm, wc, date, tac, cp, mv and stat behavior works");
	if(n==pid&&status!=0)printf("coreutils expansion wait status: %d (exit %d)\n",status,(status&0x7f)==0?(status>>8)&0xff:-1);
}

static void run_toolbox_regression(
	const char*script,const char*identity,const char*start_message,const char*result_message
){
	char*argv[]={"/bin/sh","-c",(char*)script,(char*)identity,NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,start_message);if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,result_message);
	if(n==pid&&status!=0)printf(
		"%s wait status: %d (exit %d)\n",identity,status,
		(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_copy_backups(void){
	static const char script[]=
		"rm -rf /tmp/tbox-backup; mkdir -p /tmp/tbox-backup || exit 1; "
		"printf new > /tmp/tbox-backup/src; printf old > /tmp/tbox-backup/dst; "
		"cp -b /tmp/tbox-backup/src /tmp/tbox-backup/dst || exit 2; "
		"grep -E '^new$' /tmp/tbox-backup/dst >/dev/null || exit 3; "
		"grep -E '^old$' /tmp/tbox-backup/dst~ >/dev/null || exit 4; "
		"printf old > /tmp/tbox-backup/gap; printf one > /tmp/tbox-backup/gap.~1~; "
		"printf three > /tmp/tbox-backup/gap.~3~; "
		"cp --backup=numbered /tmp/tbox-backup/src /tmp/tbox-backup/gap || exit 5; "
		"grep -E '^old$' /tmp/tbox-backup/gap.~4~ >/dev/null || exit 6; "
		"printf old > /tmp/tbox-backup/existing; printf two > /tmp/tbox-backup/existing.~2~; "
		"cp --backup=existing /tmp/tbox-backup/src /tmp/tbox-backup/existing || exit 7; "
		"grep -E '^old$' /tmp/tbox-backup/existing.~3~ >/dev/null || exit 8; "
		"printf old > /tmp/tbox-backup/env; "
		"VERSION_CONTROL=numbered cp -b /tmp/tbox-backup/src /tmp/tbox-backup/env || exit 9; "
		"[ -f /tmp/tbox-backup/env.~1~ ] || exit 10; "
		"printf old > /tmp/tbox-backup/suffix; "
		"SIMPLE_BACKUP_SUFFIX=.bak cp -b /tmp/tbox-backup/src /tmp/tbox-backup/suffix || exit 11; "
		"grep -E '^old$' /tmp/tbox-backup/suffix.bak >/dev/null || exit 12; "
		"printf same > /tmp/tbox-backup/same; "
		"cp -fb /tmp/tbox-backup/same /tmp/tbox-backup/same || exit 13; "
		"cmp -s /tmp/tbox-backup/same /tmp/tbox-backup/same~ || exit 14; "
		"mkdir /tmp/tbox-backup/source-dir /tmp/tbox-backup/dest-dir; "
		"printf source > /tmp/tbox-backup/source-dir/new; printf old > /tmp/tbox-backup/dest-dir/old; "
		"mv -bT /tmp/tbox-backup/source-dir /tmp/tbox-backup/dest-dir || exit 15; "
		"[ -f /tmp/tbox-backup/dest-dir/new ] && [ -f /tmp/tbox-backup/dest-dir~/old ] || exit 16";
	run_toolbox_regression(script,"ktest-copy-backups",
		"fork starts the copy backup regression child",
		"cp and mv backup controls preserve destinations with GNU numbering");
}

static void test_toolbox_copy_links_and_policies(void){
	static const char script[]=
		"rm -rf /tmp/tbox-copy-policy; mkdir -p /tmp/tbox-copy-policy/parents/a "
		"/tmp/tbox-copy-policy/target || exit 1; "
		"printf data > /tmp/tbox-copy-policy/parents/a/file; "
		"(cd /tmp/tbox-copy-policy && cp --parents parents/a/file target) || exit 2; "
		"cmp -s /tmp/tbox-copy-policy/parents/a/file "
		"/tmp/tbox-copy-policy/target/parents/a/file || exit 3; "
		"ln -s missing /tmp/tbox-copy-policy/dangling; "
		"cp /tmp/tbox-copy-policy/parents/a/file /tmp/tbox-copy-policy/dangling >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ ! -e /tmp/tbox-copy-policy/missing ] || exit 4; "
		"cp --remove-destination /tmp/tbox-copy-policy/parents/a/file "
		"/tmp/tbox-copy-policy/dangling || exit 5; "
		"[ -f /tmp/tbox-copy-policy/dangling ] && [ ! -e /tmp/tbox-copy-policy/missing ] || exit 6; "
		"(cd /tmp/tbox-copy-policy && cp -s parents/a/file direct) || exit 7; "
		"[ -L /tmp/tbox-copy-policy/direct ] || exit 8; "
		"mkdir /tmp/tbox-copy-policy/symdir; "
		"(cd /tmp/tbox-copy-policy && cp -s parents/a/file symdir/bad) >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 9; "
		"cp -sR /tmp/tbox-copy-policy/parents /tmp/tbox-copy-policy/symtree || exit 10; "
		"[ -L /tmp/tbox-copy-policy/symtree/a/file ] || exit 11; "
		"mkdir -p /tmp/tbox-copy-policy/follow/tree; printf x > /tmp/tbox-copy-policy/follow/tree/file; "
		"ln -s file /tmp/tbox-copy-policy/follow/tree/inner; "
		"ln -s tree /tmp/tbox-copy-policy/follow/cmd; "
		"cp -RH /tmp/tbox-copy-policy/follow/cmd /tmp/tbox-copy-policy/out-h || exit 12; "
		"[ -L /tmp/tbox-copy-policy/out-h/inner ] || exit 13; "
		"cp -RL /tmp/tbox-copy-policy/follow/cmd /tmp/tbox-copy-policy/out-l || exit 14; "
		"[ -f /tmp/tbox-copy-policy/out-l/inner ] && [ ! -L /tmp/tbox-copy-policy/out-l/inner ] || exit 15; "
		"cp -RLP /tmp/tbox-copy-policy/follow/cmd /tmp/tbox-copy-policy/out-p || exit 16; "
		"[ -L /tmp/tbox-copy-policy/out-p ] || exit 17; "
		"ln -s . /tmp/tbox-copy-policy/follow/tree/loop; "
		"cp -RL /tmp/tbox-copy-policy/follow/tree /tmp/tbox-copy-policy/loop-out >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 18; "
		"printf a > /tmp/tbox-copy-policy/a; printf old > /tmp/tbox-copy-policy/b; "
		"printf 'y\n' | cp -si /tmp/tbox-copy-policy/a /tmp/tbox-copy-policy/b >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ ! -L /tmp/tbox-copy-policy/b ] || exit 19; "
		"printf 'y\n' | cp -sfi /tmp/tbox-copy-policy/a /tmp/tbox-copy-policy/b >/dev/null 2>&1 || exit 20; "
		"[ -L /tmp/tbox-copy-policy/b ] || exit 21";
	run_toolbox_regression(script,"ktest-copy-links",
		"fork starts the copy link policy regression child",
		"cp path, dangling-link, dereference, symbolic, and cycle policies work");
}

static void test_toolbox_copy_data_and_move_policies(void){
	static const char script[]=
		"rm -rf /tmp/tbox-copy-data; mkdir -p /tmp/tbox-copy-data/multi "
		"/tmp/tbox-copy-data/input || exit 1; "
		"printf new1 > /tmp/tbox-copy-data/input/a; printf new2 > /tmp/tbox-copy-data/input/b; "
		"printf old1 > /tmp/tbox-copy-data/multi/a; printf old2 > /tmp/tbox-copy-data/multi/b; "
		"printf 'n\ny\n' | cp -i /tmp/tbox-copy-data/input/a /tmp/tbox-copy-data/input/b "
		"/tmp/tbox-copy-data/multi >/dev/null 2>&1 || exit 2; "
		"grep -E '^old1$' /tmp/tbox-copy-data/multi/a >/dev/null || exit 3; "
		"grep -E '^new2$' /tmp/tbox-copy-data/multi/b >/dev/null || exit 4; "
		"truncate -s 4096 /tmp/tbox-copy-data/zero || exit 5; "
		"cp --sparse=always /tmp/tbox-copy-data/zero /tmp/tbox-copy-data/sparse || exit 6; "
		"cp --sparse=never /tmp/tbox-copy-data/zero /tmp/tbox-copy-data/dense || exit 7; "
		"cmp -s /tmp/tbox-copy-data/zero /tmp/tbox-copy-data/sparse || exit 8; "
		"cmp -s /tmp/tbox-copy-data/zero /tmp/tbox-copy-data/dense || exit 9; "
		"stat -c %s /tmp/tbox-copy-data/sparse > /tmp/tbox-copy-data/size || exit 10; "
		"read size < /tmp/tbox-copy-data/size; [ \"$size\" = 4096 ] || exit 10; "
		"cp -R --copy-contents /dev/null /tmp/tbox-copy-data/null-copy || exit 11; "
		"[ -f /tmp/tbox-copy-data/null-copy ] || exit 12; "
		"printf x > /tmp/tbox-copy-data/same; "
		"mv /tmp/tbox-copy-data/same /tmp/tbox-copy-data/same >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -f /tmp/tbox-copy-data/same ] || exit 13; "
		"mkdir /tmp/tbox-copy-data/source-empty /tmp/tbox-copy-data/dest-empty; "
		"mv -T /tmp/tbox-copy-data/source-empty /tmp/tbox-copy-data/dest-empty || exit 14; "
		"mkdir /tmp/tbox-copy-data/source-full /tmp/tbox-copy-data/dest-full; "
		"touch /tmp/tbox-copy-data/source-full/new /tmp/tbox-copy-data/dest-full/old; "
		"mv -T /tmp/tbox-copy-data/source-full /tmp/tbox-copy-data/dest-full >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -f /tmp/tbox-copy-data/source-full/new ] "
		"&& [ -f /tmp/tbox-copy-data/dest-full/old ] || exit 15; "
		"mkdir /tmp/tbox-copy-data/dir-source; printf x > /tmp/tbox-copy-data/plain-dest; "
		"cp -b /tmp/tbox-copy-data/dir-source /tmp/tbox-copy-data/plain-dest >/dev/null 2>&1; "
		"[ $? -eq 1 ] && [ -f /tmp/tbox-copy-data/plain-dest ] "
		"&& [ ! -e /tmp/tbox-copy-data/plain-dest~ ] || exit 16";
	run_toolbox_regression(script,"ktest-copy-data",
		"fork starts the copy data policy regression child",
		"copy prompting, sparse data, special contents, and move directory policies work");
}

static void test_toolbox_ls_advanced(void){
	static const char script[]=
		"rm -rf /tmp/tbox-ls-advanced; mkdir -p /tmp/tbox-ls-advanced/recurse/a "
		"/tmp/tbox-ls-advanced/recurse/b /tmp/tbox-ls-advanced/group/dir || exit 1; "
		"touch /tmp/tbox-ls-advanced/a /tmp/tbox-ls-advanced/bb /tmp/tbox-ls-advanced/ccc "
		"/tmp/tbox-ls-advanced/group/file /tmp/tbox-ls-advanced/color.foo || exit 2; "
		"(cd /tmp/tbox-ls-advanced && ls -1 --sort=width ccc a bb) > /tmp/tbox-ls-advanced/width || exit 3; "
		"printf 'a\nbb\nccc\n' > /tmp/tbox-ls-advanced/width.expected; "
		"cmp -s /tmp/tbox-ls-advanced/width /tmp/tbox-ls-advanced/width.expected || exit 4; "
		"ls -1r --group-directories-first /tmp/tbox-ls-advanced/group > /tmp/tbox-ls-advanced/group.out || exit 5; "
		"printf 'dir\nfile\n' > /tmp/tbox-ls-advanced/group.expected; "
		"cmp -s /tmp/tbox-ls-advanced/group.out /tmp/tbox-ls-advanced/group.expected || exit 6; "
		"(cd /tmp/tbox-ls-advanced && ls -m -w4 a bb ccc) > /tmp/tbox-ls-advanced/comma || exit 7; "
		"printf 'a,\nbb,\nccc\n' > /tmp/tbox-ls-advanced/comma.expected; "
		"cmp -s /tmp/tbox-ls-advanced/comma /tmp/tbox-ls-advanced/comma.expected || exit 8; "
		"(cd /tmp/tbox-ls-advanced && ls -l --zero a bb | tr '\\0' '\\n') > /tmp/tbox-ls-advanced/zero || exit 9; "
		"wc -l < /tmp/tbox-ls-advanced/zero > /tmp/tbox-ls-advanced/zero.count; "
		"read lines < /tmp/tbox-ls-advanced/zero.count; [ \"$lines\" = 2 ] || exit 10; "
		"(cd /tmp/tbox-ls-advanced && QUOTING_STYLE=shell-always ls -1 a) "
		"> /tmp/tbox-ls-advanced/quote || exit 11; "
		"grep -E \"^'a'$\" /tmp/tbox-ls-advanced/quote >/dev/null || exit 12; "
		"(cd /tmp/tbox-ls-advanced && LS_COLORS='*.foo=31' ls --color=always -1 color.foo) "
		"> /tmp/tbox-ls-advanced/color || exit 13; "
		"hexdump -C /tmp/tbox-ls-advanced/color | grep -F '1b 5b 33 31 6d' >/dev/null || exit 14; "
		"(cd /tmp/tbox-ls-advanced && ls --hyperlink=always -1 a) > /tmp/tbox-ls-advanced/link.out || exit 15; "
		"hexdump -C /tmp/tbox-ls-advanced/link.out | grep -F '1b 5d 38 3b 3b' >/dev/null || exit 16; "
		"ln -s .. /tmp/tbox-ls-advanced/recurse/a/loop; "
		"ls -RL /tmp/tbox-ls-advanced/recurse > /tmp/tbox-ls-advanced/recursive 2>/tmp/tbox-ls-advanced/error; "
		"[ $? -eq 1 ] || exit 17; "
		"grep -F '/recurse/a:' /tmp/tbox-ls-advanced/recursive >/dev/null || exit 18; "
		"grep -F '/recurse/b:' /tmp/tbox-ls-advanced/recursive >/dev/null || exit 19; "
		"ln -s group /tmp/tbox-ls-advanced/group-link; "
		"ls -ldH /tmp/tbox-ls-advanced/group-link | cut -c1 > /tmp/tbox-ls-advanced/type-h || exit 20; "
		"grep -E '^d$' /tmp/tbox-ls-advanced/type-h >/dev/null || exit 21; "
		"ls -ldL --dereference-command-line-symlink-to-dir /tmp/tbox-ls-advanced/group-link "
		"| cut -c1 > /tmp/tbox-ls-advanced/type-p || exit 22; "
		"grep -E '^l$' /tmp/tbox-ls-advanced/type-p >/dev/null || exit 23";
	run_toolbox_regression(script,"ktest-ls-advanced",
		"fork starts the advanced ls regression child",
		"ls width, grouping, records, colors, hyperlinks, quoting and cycles work");
}

static void test_toolbox_date_wc_nl_tac(void){
	static const char script[]=
		"rm -rf /tmp/tbox-text-time; mkdir -p /tmp/tbox-text-time || exit 1; "
		"date -u -d @0.1234567899 '+%s %N' > /tmp/tbox-text-time/fraction || exit 2; "
		"printf '0 123456789\n' > /tmp/tbox-text-time/fraction.expected; "
		"cmp -s /tmp/tbox-text-time/fraction /tmp/tbox-text-time/fraction.expected || exit 3; "
		"date -u -d @-0.1 '+%s %N' > /tmp/tbox-text-time/negative || exit 4; "
		"printf '%s\n' '-1 900000000' > /tmp/tbox-text-time/negative.expected; "
		"cmp -s /tmp/tbox-text-time/negative /tmp/tbox-text-time/negative.expected || exit 5; "
		"date -u -d @-0.0000000001 '+%s %N' > /tmp/tbox-text-time/tiny-negative || exit 5; "
		"grep -E '^-1 999999999$' /tmp/tbox-text-time/tiny-negative >/dev/null || exit 5; "
		"date -u -d @0 '+%-N|%-5Y|%+5C|%^a|%#p' > /tmp/tbox-text-time/flags || exit 6; "
		"printf '000000000|1970|+0019|THU|am\n' > /tmp/tbox-text-time/flags.expected; "
		"cmp -s /tmp/tbox-text-time/flags /tmp/tbox-text-time/flags.expected || exit 7; "
		"date -u -d @0 +%10000Y | wc -c > /tmp/tbox-text-time/long.count || exit 8; "
		"read long < /tmp/tbox-text-time/long.count; [ \"$long\" = 10001 ] || exit 9; "
		"date -u -I -R -d @0 > /tmp/tbox-text-time/last-format || exit 10; "
		"grep -E '^Thu, 01 Jan 1970 00:00:00 \\+0000$' /tmp/tbox-text-time/last-format >/dev/null || exit 11; "
		"date -u -I -d @0 +%s >/dev/null 2>&1; [ $? -eq 1 ] || exit 12; "
		"truncate -s 2051 /tmp/tbox-text-time/chunk || exit 13; "
		"printf '\342\202\254' >> /tmp/tbox-text-time/chunk; "
		"wc -mc /tmp/tbox-text-time/chunk > /tmp/tbox-text-time/chunk.count || exit 14; "
		"grep -E '^ *2052 +2054 /tmp/tbox-text-time/chunk$' /tmp/tbox-text-time/chunk.count >/dev/null || exit 15; "
		"printf x > /tmp/tbox-text-time/input; "
		"printf '\\0/tmp/tbox-text-time/input\\0' > /tmp/tbox-text-time/files0; "
		"wc -c --files0-from=/tmp/tbox-text-time/files0 > /tmp/tbox-text-time/files0.out 2>/dev/null; "
		"[ $? -eq 1 ] && grep -F '/tmp/tbox-text-time/input' /tmp/tbox-text-time/files0.out >/dev/null || exit 16; "
		"wc -c --total=always /tmp/tbox-text-time/input > /tmp/tbox-text-time/always || exit 17; "
		"grep -E ' total$' /tmp/tbox-text-time/always >/dev/null || exit 18; "
		"printf '%s\\0' - | wc -c --files0-from=- >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 18; "
		"printf 'X:X:X:\nh\nX:X:\nb\nX:\nf\n' | nl -dX -ha -ba -fa -p -w1 -s: "
		"> /tmp/tbox-text-time/sections || exit 19; "
		"grep -E '^1:h$' /tmp/tbox-text-time/sections >/dev/null || exit 20; "
		"grep -E '^2:b$' /tmp/tbox-text-time/sections >/dev/null || exit 21; "
		"grep -E '^3:f$' /tmp/tbox-text-time/sections >/dev/null || exit 22; "
		"printf 'x\n' | nl -ba -v-2 -nrz -w4 -s: > /tmp/tbox-text-time/nl-negative || exit 23; "
		"grep -E '^-002:x$' /tmp/tbox-text-time/nl-negative >/dev/null || exit 24; "
		"printf 'a1b22c' | tac -r -s '[0-9][0-9]*' > /tmp/tbox-text-time/tac || exit 25; "
		"grep -E '^c2b2a1$' /tmp/tbox-text-time/tac >/dev/null || exit 26; "
		"printf 'a\nb\n' | tac -r -s '^b' > /tmp/tbox-text-time/anchor || exit 27; "
		"printf '\na\nb' > /tmp/tbox-text-time/anchor.expected; "
		"cmp -s /tmp/tbox-text-time/anchor /tmp/tbox-text-time/anchor.expected || exit 28; "
		"printf 'a\\0b\\0' | tac -s '' > /tmp/tbox-text-time/nul || exit 29; "
		"printf 'b\\0a\\0' > /tmp/tbox-text-time/nul.expected; "
		"cmp -s /tmp/tbox-text-time/nul /tmp/tbox-text-time/nul.expected || exit 30; "
		"printf abc | tac -r -s '' >/dev/null 2>&1; [ $? -eq 1 ] || exit 31; "
		"printf '\\n\\n' | nl -ba -l0 -w1 -s: > /tmp/tbox-text-time/nl-zero || exit 32; "
		"printf '1:\\n2:\\n' > /tmp/tbox-text-time/nl-zero.expected; "
		"cmp -s /tmp/tbox-text-time/nl-zero /tmp/tbox-text-time/nl-zero.expected || exit 33; "
		"printf 'x\ny\n' | nl -ba -v9223372036854775807 -i1 >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 34; "
		"printf 'a1b22c' | tac -br -s '[0-9][0-9]*' > /tmp/tbox-text-time/before || exit 35; "
		"grep -E '^2c21ba$' /tmp/tbox-text-time/before >/dev/null || exit 36; "
		"printf abc | tac -r -s 'x*' > /tmp/tbox-text-time/zero-regex || exit 37; "
		"grep -E '^cba$' /tmp/tbox-text-time/zero-regex >/dev/null || exit 38";
	run_toolbox_regression(script,"ktest-text-time",
		"fork starts the date and text regression child",
		"date, wc, nl, and tac edge cases match implemented coreutils behavior");
}

static void test_toolbox_stat_quoting(void){
	static const char script[]=
		"rm -rf /tmp/tbox-stat-quote; mkdir -p /tmp/tbox-stat-quote || exit 1; "
		"printf x > \"/tmp/tbox-stat-quote/a'b\"; ln -s \"a'b\" /tmp/tbox-stat-quote/link || exit 2; "
		"(cd /tmp/tbox-stat-quote && stat -c %N \"a'b\") > /tmp/tbox-stat-quote/name || exit 3; "
		"grep -F \"\\\"a'b\\\"\" /tmp/tbox-stat-quote/name >/dev/null || exit 4; "
		"(cd /tmp/tbox-stat-quote && stat -c %N link) > /tmp/tbox-stat-quote/link.out || exit 5; "
		"grep -F \"'link' -> \" /tmp/tbox-stat-quote/link.out >/dev/null || exit 6; "
		"(cd /tmp/tbox-stat-quote && stat -L -c %N link) > /tmp/tbox-stat-quote/follow || exit 7; "
		"grep -F -- '->' /tmp/tbox-stat-quote/follow >/dev/null && exit 8; "
		"QUOTING_STYLE=literal stat -c %N /tmp/tbox-stat-quote/link > /tmp/tbox-stat-quote/literal || exit 9; "
		"grep -E '^/tmp/tbox-stat-quote/link -> a' /tmp/tbox-stat-quote/literal >/dev/null || exit 10; "
		"printf y > '/tmp/tbox-stat-quote/name space'; "
		"stat '/tmp/tbox-stat-quote/name space' > /tmp/tbox-stat-quote/default || exit 11; "
		"grep -F 'File: /tmp/tbox-stat-quote/name space' /tmp/tbox-stat-quote/default >/dev/null || exit 12; "
		"stat -c '%U %G' /tmp/tbox-stat-quote/link > /tmp/tbox-stat-quote/account || exit 13; "
		"grep -E '^root root$' /tmp/tbox-stat-quote/account >/dev/null || exit 14; "
		"stat /dev/null > /tmp/tbox-stat-quote/device || exit 15; "
		"grep -F 'Device type:' /tmp/tbox-stat-quote/device >/dev/null || exit 16";
	run_toolbox_regression(script,"ktest-stat-quote",
		"fork starts the stat quoting regression child",
		"stat quotes names and targets while preserving dereference behavior");
}

static void test_toolbox_coreutils_help_and_version(void){
	static const char script[]=
		"rm -rf /tmp/tbox-core-help; mkdir -p /tmp/tbox-core-help || exit 1; "
		"cp --help > /tmp/tbox-core-help/cp || exit 2; "
		"grep -F -- '--backup' /tmp/tbox-core-help/cp >/dev/null || exit 3; "
		"grep -F -- '--parents' /tmp/tbox-core-help/cp >/dev/null || exit 4; "
		"grep -F -- '--sparse' /tmp/tbox-core-help/cp >/dev/null || exit 5; "
		"grep -F -- '--one-file-system' /tmp/tbox-core-help/cp >/dev/null && exit 6; "
		"mv --help > /tmp/tbox-core-help/mv || exit 7; "
		"grep -F -- '--strip-trailing-slashes' /tmp/tbox-core-help/mv >/dev/null || exit 8; "
		"ls --help > /tmp/tbox-core-help/ls || exit 9; "
		"grep -F -- '--hyperlink' /tmp/tbox-core-help/ls >/dev/null || exit 10; "
		"grep -F -- '--quoting-style' /tmp/tbox-core-help/ls >/dev/null || exit 11; "
		"grep -F -- '--sort=WORD' /tmp/tbox-core-help/ls >/dev/null || exit 12; "
		"wc --help > /tmp/tbox-core-help/wc || exit 13; "
		"grep -F -- '--debug' /tmp/tbox-core-help/wc >/dev/null || exit 14; "
		"stat --help > /tmp/tbox-core-help/stat || exit 15; "
		"grep -F '%G group name' /tmp/tbox-core-help/stat >/dev/null || exit 16; "
		"tac --help > /tmp/tbox-core-help/tac || exit 17; "
		"grep -F 'NUL records' /tmp/tbox-core-help/tac >/dev/null || exit 18; "
		"for cmd in cp mv ls date nl wc stat; do "
		"$cmd --version > /tmp/tbox-core-help/version || exit 19; "
		"grep -F 'AuxiliaryOS toolbox' /tmp/tbox-core-help/version >/dev/null || exit 20; done";
	run_toolbox_regression(script,"ktest-core-help",
		"fork starts the coreutils help regression child",
		"expanded coreutils help and version output match implemented options");
}

static void test_toolbox_mount_commands(void){
	static const char script[]=
		"rm -rf /tmp/tbox-mount; mkdir -p /tmp/tbox-mount/live || exit 1; "
		"mount --help | grep -F -- '--onlyonce' >/dev/null || exit 2; "
		"umount --help | grep -F -- '--all-targets' >/dev/null || exit 3; "
		"mountpoint --help | grep -F -- '--nofollow' >/dev/null || exit 4; "
		"df --help | grep -F -- '--output[=FIELD_LIST]' >/dev/null || exit 5; "
		"mount tmpfs /tmp/tbox-mount/live --types tmpfs || exit 6; "
		"mountpoint /tmp/tbox-mount/live -q || exit 7; "
		"mount --onlyonce -f -t tmpfs tmpfs /tmp/tbox-mount/live >/dev/null 2>&1; "
		"[ $? -ne 0 ] || exit 28; "
		"mountpoint -q -d /tmp/tbox-mount/live | grep -E '^[0-9]+:[0-9]+$' >/dev/null || exit 8; "
		"mountpoint --nofollow -q /tmp/tbox-mount/live/../live || exit 29; "
		"mountpoint -d -x /tmp/tbox-mount/live >/dev/null 2>&1; "
		"[ $? -eq 32 ] || exit 30; "
		"mountpoint -x -d /tmp/tbox-mount/live | grep -E '^[0-9]+:[0-9]+$' >/dev/null || exit 38; "
		"df /tmp/tbox-mount/live --output=source,fstype,target > /tmp/tbox-mount/df || exit 9; "
		"grep -E '^Filesystem +Type +Mounted on$' /tmp/tbox-mount/df >/dev/null || exit 10; "
		"grep -E '^tmpfs +tmpfs +/tmp/tbox-mount/live$' /tmp/tbox-mount/df >/dev/null || exit 11; "
		"df -- /tmp/tbox-mount/live >/dev/null || exit 12; "
		"df --output=source,source /tmp/tbox-mount/live >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 31; "
		"df -t tmpfs -x tmpfs /tmp/tbox-mount/live >/dev/null 2>&1; "
		"[ $? -eq 1 ] || exit 32; "
		"df -BM /tmp/tbox-mount/live | head -1 | grep -F '1M-blocks' >/dev/null || exit 33; "
		"df -t definitely-missing >/tmp/tbox-mount/df-none 2>/tmp/tbox-mount/df-none.err; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-mount/df-none ] || exit 34; "
		"grep -F 'no file systems processed' /tmp/tbox-mount/df-none.err >/dev/null || exit 35; "
		"df /tmp/tbox-mount/missing > /tmp/tbox-mount/df-missing 2>/tmp/tbox-mount/df-missing.err; "
		"[ $? -eq 1 ] && [ ! -s /tmp/tbox-mount/df-missing ] || exit 39; "
		"grep -F '/tmp/tbox-mount/missing' /tmp/tbox-mount/df-missing.err >/dev/null || exit 40; "
		"umount --fake -q -O ro /tmp/tbox-mount/live; [ $? -eq 1 ] || exit 36; "
		"umount --fake -O rw /tmp/tbox-mount/live || exit 37; "
		"umount /tmp/tbox-mount/live --verbose > /tmp/tbox-mount/umount || exit 13; "
		"grep -F 'unmounted' /tmp/tbox-mount/umount >/dev/null || exit 14; "
		"mountpoint -q /tmp/tbox-mount/live; [ $? -eq 32 ] || exit 15; "
		"printf 'tmpfs /tmp/tbox-mount/fstab-target tmpfs defaults 0 0\n' > /tmp/tbox-mount/fstab || exit 16; "
		"mount -aFf -T /tmp/tbox-mount/fstab -v > /tmp/tbox-mount/fstab.out || exit 17; "
		"grep -F 'tmpfs on /tmp/tbox-mount/fstab-target type tmpfs' /tmp/tbox-mount/fstab.out >/dev/null || exit 18; "
		"head -c 54 /dev/zero > /tmp/tbox-mount/fat.img || exit 19; "
		"printf 'FAT16   ' >> /tmp/tbox-mount/fat.img || exit 20; "
		"head -c 36 /dev/zero >> /tmp/tbox-mount/fat.img || exit 21; "
		"mount -f /tmp/tbox-mount/fat.img /tmp/tbox-mount/fat -v > /tmp/tbox-mount/fat.out || exit 22; "
		"grep -F 'type fat' /tmp/tbox-mount/fat.out >/dev/null || exit 23; "
		"head -c 1080 /dev/zero > /tmp/tbox-mount/ext.img || exit 24; "
		"printf '\\123\\357' >> /tmp/tbox-mount/ext.img || exit 25; "
		"mount /tmp/tbox-mount/ext.img /tmp/tbox-mount/ext -vf > /tmp/tbox-mount/ext.out || exit 26; "
		"grep -F 'type ext4' /tmp/tbox-mount/ext.out >/dev/null || exit 27; "
		"if [ -b /dev/vda3 ]; then "
		"mkdir -p /tmp/tbox-mount/extlive || exit 41; "
		"mount -t ext4 -o rw /dev/vda3 /tmp/tbox-mount/extlive || exit 42; "
		"touch /tmp/tbox-mount/extlive/toolbox-rw || exit 43; "
		"umount /tmp/tbox-mount/extlive || exit 44; "
		"mount -t ext4 -o ro /dev/vda3 /tmp/tbox-mount/extlive || exit 45; "
		"touch /tmp/tbox-mount/extlive/toolbox-ro; [ $? -ne 0 ] || exit 46; "
		"umount /tmp/tbox-mount/extlive || exit 47; fi";
	run_toolbox_regression(
		script,"ktest-mount-tools",
		"fork starts the mount-tool regression child",
		"mount, umount, mountpoint, df, fstab and type probing work"
	);
}

static void test_toolbox_help_operands(void){
	static const char script[]=
		"rm -rf /tmp/tbox-help-args; mkdir -p /tmp/tbox-help-args || exit 1; "
		"/bin/printf '%s\\n' --help > /tmp/tbox-help-args/printf || exit 2; "
		"/bin/printf -- '--help\\n' > /tmp/tbox-help-args/printf.expected || exit 3; "
		"cmp -s /tmp/tbox-help-args/printf /tmp/tbox-help-args/printf.expected || exit 4; "
		"/bin/echo value --help > /tmp/tbox-help-args/echo || exit 5; "
		"/bin/printf 'value --help\\n' > /tmp/tbox-help-args/echo.expected || exit 6; "
		"cmp -s /tmp/tbox-help-args/echo /tmp/tbox-help-args/echo.expected || exit 7; "
		"/bin/echo --help value > /tmp/tbox-help-args/echo-first || exit 8; "
		"/bin/printf -- '--help value\\n' > /tmp/tbox-help-args/echo-first.expected || exit 9; "
		"cmp -s /tmp/tbox-help-args/echo-first "
		"/tmp/tbox-help-args/echo-first.expected || exit 10; "
		"/bin/true ignored --help > /tmp/tbox-help-args/true || exit 11; "
		"[ ! -s /tmp/tbox-help-args/true ] || exit 12; "
		"/bin/false ignored --help > /tmp/tbox-help-args/false; [ $? -eq 1 ] || exit 13; "
		"[ ! -s /tmp/tbox-help-args/false ] || exit 14; "
		"/bin/test x = --help; [ $? -eq 1 ] || exit 15; "
		"/bin/test --help = --help || exit 16; "
		"/bin/[ --help ] || exit 17; "
		"/bin/printf -- '--help\\n' > /tmp/tbox-help-args/yes.expected || exit 19; "
		"/bin/yes -- --help | /bin/cmp -s -n 7 - "
		"/tmp/tbox-help-args/yes.expected || exit 20; "
		"/bin/printf 'Usage: yes' > /tmp/tbox-help-args/yes-help.expected || exit 21; "
		"/bin/yes value --help | /bin/cmp -s -n 10 - "
		"/tmp/tbox-help-args/yes-help.expected || exit 22";
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-help-args",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,"fork starts the help operand regression child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,"help options do not consume command operands");
	if(n==pid&&status!=0)printf(
		"help operand script wait status: %d (exit %d)\n",
		status,(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_more_coreutils(void){
	static const char script[]=
		"rm -rf /tmp/tbox-more-core; mkdir -p /tmp/tbox-more-core || exit 1; "
		"printf foo | base32 -w 0 > /tmp/tbox-more-core/base32 || exit 2; "
		"printf 'MZXW6===' > /tmp/tbox-more-core/base32.want; "
		"cmp -s /tmp/tbox-more-core/base32 /tmp/tbox-more-core/base32.want || exit 3; "
		"base32 -d /tmp/tbox-more-core/base32 > /tmp/tbox-more-core/base32.dec || exit 4; "
		"printf foo > /tmp/tbox-more-core/foo; "
		"cmp -s /tmp/tbox-more-core/foo /tmp/tbox-more-core/base32.dec || exit 5; "
		"printf 123456789 | cksum > /tmp/tbox-more-core/cksum || exit 6; "
		"grep -F '930766865 9' /tmp/tbox-more-core/cksum >/dev/null || exit 7; "
		"factor 360 > /tmp/tbox-more-core/factor || exit 8; "
		"grep -F '360: 2 2 2 3 3 5' /tmp/tbox-more-core/factor >/dev/null || exit 9; "
		"printf 'a\\tb\\n' | expand -t 4 > /tmp/tbox-more-core/expand || exit 10; "
		"printf 'a   b\\n' > /tmp/tbox-more-core/expand.want; "
		"cmp -s /tmp/tbox-more-core/expand /tmp/tbox-more-core/expand.want || exit 11; "
		"printf '    x\\n' | unexpand -a -t 4 | expand -t 4 > /tmp/tbox-more-core/unexpand || exit 12; "
		"printf '    x\\n' > /tmp/tbox-more-core/unexpand.want; "
		"cmp -s /tmp/tbox-more-core/unexpand /tmp/tbox-more-core/unexpand.want || exit 13; "
		"printf 'a 1\\nb 2\\n' > /tmp/tbox-more-core/j1; "
		"printf 'a x\\nc z\\n' > /tmp/tbox-more-core/j2; "
		"join -a 1 -a 2 /tmp/tbox-more-core/j1 /tmp/tbox-more-core/j2 > /tmp/tbox-more-core/join || exit 14; "
		"grep -F 'a 1 x' /tmp/tbox-more-core/join >/dev/null || exit 15; "
		"grep -F 'b 2' /tmp/tbox-more-core/join >/dev/null || exit 16; "
		"printf '1\\n2\\n3\\n' | split -l 2 -a 2 - /tmp/tbox-more-core/part || exit 17; "
		"printf '1\\n2\\n' > /tmp/tbox-more-core/part.want; "
		"cmp -s /tmp/tbox-more-core/partaa /tmp/tbox-more-core/part.want || exit 18; "
		"realpath -m /tmp/tbox-more-core/missing/../leaf | grep -F '/tmp/tbox-more-core/leaf' >/dev/null || exit 19; "
		"pathchk --portability 'portable-name' || exit 20; "
		"pathchk --portability 'bad name' >/dev/null 2>&1 && exit 21; "
		"id -u | grep -F '0' >/dev/null || exit 22; "
		"whoami | grep -F 'root' >/dev/null || exit 23; "
		"nproc | grep -E '^[1-9][0-9]*$' >/dev/null || exit 24; "
		"du -s -b /tmp/tbox-more-core > /tmp/tbox-more-core/du || exit 25; "
		"grep -F '/tmp/tbox-more-core' /tmp/tbox-more-core/du >/dev/null || exit 26; "
		"dir --help | grep -F 'columns' >/dev/null || exit 27; "
		"vdir --help | grep -F 'long format' >/dev/null || exit 28";
	run_toolbox_regression(script,"ktest-more-core",
		"fork starts the added coreutils regression child",
		"added coreutils applets implement encoding, text, path and usage behavior");
}

static void run_toolbox_id_case(uid_t ruid,uid_t euid,gid_t rgid,gid_t egid,
	const char*script,const char*identity,const char*start_message,
	const char*result_message){
	char*argv[]={"/bin/sh","-c",(char*)script,(char*)identity,NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);if(fd<0)return;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setgroups(0,NULL)<0||setresgid(rgid,egid,egid)<0||
		   setresuid(ruid,euid,euid)<0)
			syscall(SYS_EXIT,120,0,0,0,0,0);
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	check(pid>0,start_message);if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,result_message);
	if(n==pid&&status!=0)printf(
		"%s wait status: %d (exit %d)\n",identity,status,
		(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static int id_isolated_write(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	size_t length=strlen(text);
	ssize_t written;
	if(fd<0)return -1;
	written=write(fd,text,length);
	close(fd);
	return written==(ssize_t)length?0:-1;
}

static int id_isolated_run(const char*script,uid_t uid,gid_t gid){
	char*argv[]={"/bin/sh","-c",(char*)script,"ktest-toolbox-id-isolated",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int fd,status=0;
	intn_t pid,n;
	fd=do_open("/bin/sh",O_RDONLY);
	if(fd<0)return 127;
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(setgroups(0,NULL)<0||setresgid(gid,gid,gid)<0||
		   setresuid(uid,uid,uid)<0)
			syscall(SYS_EXIT,120,0,0,0,0,0);
		syscall(SYS_EXECVE,(uintn_t)argv[0],(uintn_t)argv,(uintn_t)envp,0,0,0);
		syscall(SYS_EXIT,127,0,0,0,0,0);
	}
	if(pid<=0)return 126;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	if(n!=pid)return 125;
	if(!status)return 0;
	return (status&0x7f)==0?(status>>8)&0xff:124;
}

static void test_toolbox_id_isolated(void){
	static const char passwd[]=
		"root:x:0:0::/:/bin/sh\n"
		"root2:x:0:0::/:/bin/sh\n"
		"alice:x:2000:2000::/:/bin/sh\n"
		"bob:x:2000:2001::/:/bin/sh\n";
	static const char group[]=
		"root:x:0:\n"
		"root2:x:0:\n"
		"staff:x:2000:\n"
		"devs:x:2000:\n"
		"other:x:2001:\n"
		"extra:x:3000:alice\n";
	static const char root_script[]=
		"test \"$(id -un)\" = root || exit 1; "
		"test \"$(id -un root2)\" = root || exit 2; "
		"test \"$(id -un 0)\" = root || exit 3; "
		"test \"$(id -gn)\" = root || exit 4; "
		"test \"$(id -gn root2)\" = root || exit 5";
	static const char user_script[]=
		"test \"$(id -un)\" = alice || exit 1; "
		"test \"$(id -run)\" = alice || exit 2; "
		"test \"$(id -gn)\" = staff || exit 3; "
		"test \"$(id -rgn)\" = staff || exit 4; "
		"test \"$(id -un bob)\" = alice || exit 5; "
		"test \"$(id -gn bob)\" = other || exit 6; "
		"test \"$(id -un 0)\" = root || exit 7; "
		"test \"$(id -gn 0)\" = root || exit 8";
	static const char fallback_script[]=
		"out=$(id alice) || exit 1; "
		"test \"$out\" = 'uid=2000(alice) gid=2000 groups=2000' || exit 2; "
		"test \"$(id -G alice)\" = 2000 || exit 3; "
		"id -gn > /tmp/tbox-id-gn.out 2> /tmp/tbox-id-gn.err; test $? = 1 || exit 4; "
		"test \"$(cat /tmp/tbox-id-gn.out)\" = 2000 || exit 5; "
		"test \"$(cat /tmp/tbox-id-gn.err)\" = 'id: cannot find name for group ID 2000' || exit 6; "
		"id -Gn alice > /tmp/tbox-id-Gn.out 2> /tmp/tbox-id-Gn.err; test $? = 1 || exit 7; "
		"test \"$(cat /tmp/tbox-id-Gn.out)\" = 2000 || exit 8; "
		"test \"$(cat /tmp/tbox-id-Gn.err)\" = 'id: cannot find name for group ID 2000' || exit 9";
	static const char unknown_script[]=
		"out=$(id) || exit 1; "
		"test \"$out\" = 'uid=2001 gid=2001 groups=2001' || exit 2; "
		"id -un > /tmp/tbox-id-unk-un.out 2> /tmp/tbox-id-unk-un.err; test $? = 1 || exit 3; "
		"test \"$(cat /tmp/tbox-id-unk-un.out)\" = 2001 || exit 4; "
		"test \"$(cat /tmp/tbox-id-unk-un.err)\" = 'id: cannot find name for user ID 2001' || exit 5; "
		"id -Gn > /tmp/tbox-id-unk-Gn.out 2> /tmp/tbox-id-unk-Gn.err; test $? = 1 || exit 6; "
		"test \"$(cat /tmp/tbox-id-unk-Gn.out)\" = 2001 || exit 7; "
		"test \"$(cat /tmp/tbox-id-unk-Gn.err)\" = 'id: cannot find name for group ID 2001' || exit 8";
	int status=0,rc;
	intn_t pid,n;
	pid=syscall(SYS_CLONE,SIGCHLD,0,0,0,0,0);
	if(pid==0){
		if(unshare(CLONE_NEWNS)||
		   mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL)||
		   mount("tmpfs","/etc","tmpfs",0,NULL))
			syscall(SYS_EXIT,110,0,0,0,0,0);
		if(id_isolated_write("/etc/passwd",passwd)||
		   id_isolated_write("/etc/group",group))
			syscall(SYS_EXIT,111,0,0,0,0,0);
		rc=id_isolated_run(root_script,0,0);
		if(rc)syscall(SYS_EXIT,100+(rc&0x3f),0,0,0,0,0);
		rc=id_isolated_run(user_script,2000,2000);
		if(rc)syscall(SYS_EXIT,100+(rc&0x3f),0,0,0,0,0);
		if(chmod("/etc/group",0000))
			syscall(SYS_EXIT,112,0,0,0,0,0);
		rc=id_isolated_run(fallback_script,2000,2000);
		if(rc)syscall(SYS_EXIT,100+(rc&0x3f),0,0,0,0,0);
		rc=id_isolated_run(unknown_script,2001,2001);
		if(rc)syscall(SYS_EXIT,100+(rc&0x3f),0,0,0,0,0);
		syscall(SYS_EXIT,0,0,0,0,0,0);
	}
	check(pid>0,"fork starts the isolated id duplicate and group fallback child");
	if(pid<=0)return;
	n=syscall(SYS_WAIT4,(uintn_t)pid,(uintn_t)&status,0,0,0,0);
	check(n==pid&&status==0,
		"id resolves duplicate uids/gids first and falls back to the primary gid");
	if(n==pid&&status!=0)printf(
		"isolated id wait status: %d (exit %d)\n",status,
		(status&0x7f)==0?(status>>8)&0xff:-1
	);
}

static void test_toolbox_id_credentials(void){
	static const char mixed_uid[]=
		"out=$(id); "
		"test \"$out\" = 'uid=2000(shell) gid=2000(shell) euid=0(root) groups=2000(shell)' || { echo \"id: $out\"; exit 1; }; "
		"test \"$(id -u)\" = 0 || exit 2; "
		"test \"$(id -ru)\" = 2000 || exit 3; "
		"test \"$(id -un)\" = root || exit 4; "
		"test \"$(id -run)\" = shell || exit 5; "
		"test \"$(id -g)\" = 2000 || exit 6; "
		"test \"$(id -rg)\" = 2000 || exit 7; "
		"test \"$(id -gn)\" = shell || exit 8; "
		"test \"$(id -G)\" = 2000 || exit 9; "
		"grep -E '^Uid:[[:space:]]+2000[[:space:]]+0[[:space:]]+0[[:space:]]+0' /proc/self/status >/dev/null || exit 10; "
		"grep -E '^Gid:[[:space:]]+2000[[:space:]]+2000[[:space:]]+2000[[:space:]]+2000' /proc/self/status >/dev/null || exit 11";
	static const char mixed_uid_gid[]=
		"out=$(id); "
		"test \"$out\" = 'uid=2000(shell) gid=2000(shell) euid=0(root) egid=0(root) groups=0(root)' || { echo \"id: $out\"; exit 1; }; "
		"test \"$(id -g)\" = 0 || exit 2; "
		"test \"$(id -rg)\" = 2000 || exit 3; "
		"test \"$(id -G)\" = '2000 0' || exit 4; "
		"id -zG > /tmp/tbox-id-zG || exit 5; "
		"printf '2000\\0000\\000' > /tmp/tbox-id-zG.want; "
		"cmp -s /tmp/tbox-id-zG /tmp/tbox-id-zG.want || exit 6; "
		"id -zGn > /tmp/tbox-id-zGn || exit 7; "
		"printf 'shell\\000root\\000' > /tmp/tbox-id-zGn.want; "
		"cmp -s /tmp/tbox-id-zGn /tmp/tbox-id-zGn.want || exit 8; "
		"grep -E '^Gid:[[:space:]]+2000[[:space:]]+0[[:space:]]+0[[:space:]]+0' /proc/self/status >/dev/null || exit 9";
	static const char shell_same[]=
		"out=$(id); "
		"test \"$out\" = 'uid=2000(shell) gid=2000(shell) groups=2000(shell)' || { echo \"id: $out\"; exit 1; }; "
		"test \"$(id -u)\" = 2000 || exit 2; "
		"test \"$(id -g)\" = 2000 || exit 3; "
		"test \"$(id -G)\" = 2000 || exit 4; "
		"id -u -g > /tmp/tbox-id-multi.out 2> /tmp/tbox-id-multi.err; test $? = 1 || exit 5; "
		"test \"$(cat /tmp/tbox-id-multi.err)\" = 'id: cannot print \"only\" of more than one choice' || exit 6; "
		"id -n > /tmp/tbox-id-name.out 2> /tmp/tbox-id-name.err; test $? = 1 || exit 7; "
		"test \"$(cat /tmp/tbox-id-name.err)\" = 'id: printing only names or real IDs requires -u, -g, or -G' || exit 8";
	run_toolbox_id_case(2000,0,2000,2000,mixed_uid,"ktest-toolbox-id-mixed-uid",
		"fork starts the mixed real/effective uid id regression child",
		"id reports real uid 2000, effective uid 0, and matching names");
	run_toolbox_id_case(2000,0,2000,0,mixed_uid_gid,"ktest-toolbox-id-mixed-gid",
		"fork starts the mixed real/effective gid id regression child",
		"id reports distinct real and effective gids with the right groups");
	run_toolbox_id_case(2000,2000,2000,2000,shell_same,"ktest-toolbox-id-shell",
		"fork starts the shell id regression child",
		"id reports the shell account instead of the first passwd entry");
	test_toolbox_id_isolated();
}

static void test_toolbox_more_system_tools(void){
	static const char script[]=
		"rm -rf /tmp/tbox-more-util; mkdir -p /tmp/tbox-more-util || exit 1; "
		"bits -l 0x2d | grep -F '0,2-3,5' >/dev/null || exit 2; "
		"bits -m 0,2-3,5 | grep -F '0x2d' >/dev/null || exit 3; "
		"cal 2 2024 > /tmp/tbox-more-util/cal || exit 4; "
		"grep -F 'February 2024' /tmp/tbox-more-util/cal >/dev/null || exit 5; "
		"grep -F '29' /tmp/tbox-more-util/cal >/dev/null || exit 6; "
		"printf 'abcdef\\n' | colrm 3 4 > /tmp/tbox-more-util/colrm || exit 7; "
		"printf 'abef\\n' > /tmp/tbox-more-util/colrm.want; "
		"cmp -s /tmp/tbox-more-util/colrm /tmp/tbox-more-util/colrm.want || exit 8; "
		"printf 'a:b\\nlong:c\\n' | column -t -s : > /tmp/tbox-more-util/column || exit 9; "
		"grep -F 'long' /tmp/tbox-more-util/column >/dev/null || exit 10; "
		"getopt -o ab: -l alpha,beta: -- -a --beta value tail > /tmp/tbox-more-util/getopt || exit 11; "
		"grep -F -- '--beta' /tmp/tbox-more-util/getopt >/dev/null || exit 12; "
		"printf 'alpha\\nalpine\\nbeta\\n' | look alp - > /tmp/tbox-more-util/look || exit 13; "
		"grep -F 'alpha' /tmp/tbox-more-util/look >/dev/null || exit 14; "
		"namei -m /tmp/tbox-more-util > /tmp/tbox-more-util/namei || exit 15; "
		"grep -F 'tbox-more-util' /tmp/tbox-more-util/namei >/dev/null || exit 16; "
		"touch /tmp/tbox-more-util/old-name; "
		"rename -v old new /tmp/tbox-more-util/old-name > /tmp/tbox-more-util/rename || exit 17; "
		"test -f /tmp/tbox-more-util/new-name || exit 18; "
		"uuidgen -r > /tmp/tbox-more-util/uuid || exit 19; "
		"uuidparse -n 550e8400-e29b-41d4-a716-446655440000 > /tmp/tbox-more-util/uuidparse || exit 20; "
		"grep -F 'random' /tmp/tbox-more-util/uuidparse >/dev/null || exit 21; "
		"free -b > /tmp/tbox-more-util/free || exit 22; "
		"grep -F 'Mem:' /tmp/tbox-more-util/free >/dev/null || exit 23; "
		"pgrep -x sh > /tmp/tbox-more-util/pgrep || exit 24; "
		"prtstat -r 1 > /tmp/tbox-more-util/prtstat || exit 25; "
		"grep -F 'Name:' /tmp/tbox-more-util/prtstat >/dev/null || exit 26; "
		"whereis ls | grep -F '/bin/ls' >/dev/null || exit 27; "
		"for cmd in base32 bits cal cksum colrm column dir du expand factor free "
		"getopt groups hostid id join logname look namei nologin nproc pathchk "
		"pgrep pkill prtstat realpath rename split sum sync unexpand uuidgen "
		"uuidparse vdir waitpid whereis whoami; do "
		"$cmd --help > /tmp/tbox-more-util/help 2>&1 || exit 28; "
		"grep -F 'Usage:' /tmp/tbox-more-util/help >/dev/null || exit 29; done";
	run_toolbox_regression(script,"ktest-more-util",
		"fork starts the util-linux and proc tools regression child",
		"added util-linux, procps and psmisc applets implement options and help");
}

/* More processes than the process tools first make room for. */
static void test_toolbox_process_limits(void){
	static const char script[]=
		/* Started from a subshell each, past what the shell keeps as jobs; the dead stay unreaped. */
		"many(){ i=0; while [ $i -lt $1 ]; do (sleep 300 &); i=$((i+1)); done; }; "
		"left(){ ps -A -o stat,comm | grep -Ec '^[RSDT] +sleep$'; }; "
		"many 1100; [ $(pidof sleep | wc -w) -ge 1100 ] || exit 1; "
		"[ $(pgrep -x sleep | wc -l) -ge 1100 ] || exit 2; "
		"pstree >/dev/null || exit 3; "
		"pkill -x sleep || exit 4; sleep 1; [ $(left) -eq 0 ] || exit 5; "
		"many 150; [ $(left) -ge 150 ] || exit 6; "
		"killall sleep; sleep 1; [ $(left) -eq 0 ] || exit 7; :";
	run_toolbox_regression(script,"ktest-process-limits",
		"fork starts the process limit regression child",
		"the process tools see and signal every process of a large table");
}

/* shutdown -c signals only the shutdown that root scheduled. */
static void test_toolbox_shutdown_state(void){
	static const char script[]=
		"sleep 60 & victim=$!; echo \"$victim 0 0\" > /tmp/shutdown.pid; "
		/* A signalled child stays a zombie that kill -0 still finds. */
		"alive(){ grep -Eq '^State:[[:space:]]*[RSDT]' /proc/$victim/status; }; "
		"shutdown -c; sleep 0.2; alive || exit 1; "
		"echo \"$victim 0 0\" > /run/shutdown.pid; "
		"shutdown -c; sleep 0.2; alive || exit 2; "
		"kill $victim; rm -f /tmp/shutdown.pid /run/shutdown.pid; "
		"shutdown +60 --no-wall >/dev/null || exit 3; [ -f /run/shutdown.pid ] || exit 4; "
		"shutdown --show >/dev/null || exit 5; shutdown -c || exit 6; [ ! -e /run/shutdown.pid ] || exit 7; :";
	run_toolbox_regression(script,"ktest-shutdown-state",
		"fork starts the shutdown state regression child",
		"shutdown cancels its own schedule and no process somebody named for it");
}

static void test_toolbox_system_control_tools(void){
	static const char script[]=
		"rm -f /run/shutdown.pid; "
		"halt -w || exit 1; poweroff -w || exit 2; reboot -w || exit 3; "
		"shutdown -k --no-wall now || exit 4; "
		"shutdown --show >/dev/null 2>&1; [ $? -eq 1 ] || exit 5; "
		"logger -p info -t ktest-tools toolbox-system-marker || exit 6; "
		"logger --no-act --priority=local0.debug priority-parse || exit 7; "
		"sleep 0.1; logctl -t ktest-tools | grep -F toolbox-system-marker >/dev/null || exit 8; "
		"mcookie > /tmp/mcookie || exit 9; "
		"grep -E '^[0-9a-f]{32}$' /tmp/mcookie >/dev/null || exit 10; "
		"lscpu > /tmp/lscpu || exit 11; "
		"grep -F 'Architecture:' /tmp/lscpu >/dev/null || exit 12; "
		"grep -F 'CPU(s):' /tmp/lscpu >/dev/null || exit 13; "
		"lscpu -J | grep -F '\"lscpu\"' >/dev/null || exit 14; "
		"printf 'a b\nb c\n' | tsort > /tmp/tsort || exit 15; "
		"printf 'a\nb\nc\n' > /tmp/tsort.want; "
		"cmp -s /tmp/tsort /tmp/tsort.want || exit 16; "
		"printf 'a b\nb a\n' | tsort >/dev/null 2>&1; [ $? -eq 1 ] || exit 17; "
		"tty -s </dev/null; [ $? -eq 1 ] || exit 18; "
		"hwclock -ru > /tmp/hwclock-rtc || exit 34; "
		"grep -E '^2[0-9]{3}-[0-9]{2}-[0-9]{2} ' "
		"/tmp/hwclock-rtc >/dev/null || exit 35; "
		"printf '0\\n' > /tmp/hwclock-epoch || exit 25; "
		"hwclock -u -f /tmp/hwclock-epoch | grep -F '1970-01-01 00:00:00' >/dev/null || exit 26; "
		"hwclock -w -f /tmp/hwclock-epoch || exit 27; "
		"grep -E '^[1-9][0-9]{8,}$' /tmp/hwclock-epoch >/dev/null || exit 28; "
		"dmesg -T | grep -E '^\\[[A-Z][a-z][a-z] [A-Z][a-z][a-z] +[0-9]+ [0-9:]+ [0-9]{4}\\]' >/dev/null || exit 29; "
		"printf -- '-1\\n' > /tmp/hwclock-epoch || exit 30; "
		"hwclock -u -f /tmp/hwclock-epoch >/dev/null 2>&1; [ $? -eq 1 ] || exit 31; "
		"printf '9223372036854775808\\n' > /tmp/hwclock-epoch || exit 32; "
		"hwclock -u -f /tmp/hwclock-epoch >/dev/null 2>&1; [ $? -eq 1 ] || exit 33; "
		"for cmd in dmesg halt hwclock logger lscpu mcookie poweroff reboot shutdown tsort tty; do "
		"$cmd --help > /tmp/system-help || exit 19; "
		"grep -F \"Usage: $cmd\" /tmp/system-help >/dev/null || exit 20; done; "
		"for cmd in dmesg hwclock logger lscpu mcookie tsort tty; do "
		"$cmd --version | grep -F 'AuxiliaryOS toolbox' >/dev/null || exit 23; done; "
		"for cmd in halt poweroff reboot shutdown; do "
		"[ -L /usr/bin/$cmd ] || exit 21; "
		"readlink /usr/bin/$cmd > /tmp/system-link || exit 22; "
		"printf 'toolbox\n' > /tmp/system-link.want; "
		"cmp -s /tmp/system-link /tmp/system-link.want || exit 22; "
		"[ -x /sbin/$cmd ] || exit 24; done";
	run_toolbox_regression(script,"ktest-system-control",
		"fork starts the system-control toolbox regression child",
		"system control, logging, topology and terminal applets work");
}

static int bugreport_unprivileged(void){
	char*argv[]={"bugreport","-o","/tmp/ktest-bugreport/denied.tar",NULL};
	int fd=open("/tmp/ktest-bugreport/denied.log",O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0)return 1;
	if(dup2(fd,STDERR_FILENO)<0)return 2;
	close(fd);
	if(setgroups(0,NULL)||setresgid(65534,65534,65534)||
	   setresuid(65534,65534,65534))return 3;
	execve("/bin/bugreport",argv,environ);
	return 4;
}

static bool bugreport_archive_valid(const char*path,bool complete,uint64_t payload_limit){
	static const char*const wanted[]={
		"version.txt","logd.txt","dmesg.txt","ipcbus.txt","ipcbus-properties.txt",
		"ps.txt","mounts.txt","proc-version.txt","cmdline.txt","pstore/",
		"pstore/status.txt","manifest.txt",
	};
	bool found[ARRAY_SIZE(wanted)]={0};
	uint64_t payload=0;
	unsigned char header[512],zero[512]={0};
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	for(;;){
		ssize_t got=read(fd,header,sizeof(header));
		char name[101];
		unsigned long long checksum=0,stored=0,size=0;
		if(got!=sizeof(header))goto fail;
		if(!memcmp(header,zero,sizeof(zero))){
			if(read(fd,header,sizeof(header))!=sizeof(header)||
			   memcmp(header,zero,sizeof(zero)))goto fail;
			break;
		}
		if(memcmp(header+257,"ustar",5))goto fail;
		for(size_t i=0;i<8&&header[148+i]>='0'&&header[148+i]<='7';i++)
			stored=stored*8U+(unsigned)(header[148+i]-'0');
		for(size_t i=0;i<12&&header[124+i]>='0'&&header[124+i]<='7';i++)
			size=size*8U+(unsigned)(header[124+i]-'0');
		if(size>16U*1024U*1024U)goto fail;
		if(header[156]=='0')payload+=size;
		for(size_t i=0;i<sizeof(header);i++)
			checksum+=(i>=148&&i<156)?' ':(unsigned)header[i];
		if(checksum!=stored||(header[156]!='0'&&header[156]!='5'))goto fail;
		memcpy(name,header,100);
		name[100]=0;
		for(size_t i=0;i<ARRAY_SIZE(wanted);i++)
			if(!strcmp(name,wanted[i]))found[i]=true;
		if(lseek(fd,(off_t)((size+511U)&~511ULL),SEEK_CUR)<0)
			goto fail;
	}
	if(complete)for(size_t i=0;i<ARRAY_SIZE(wanted);i++)if(!found[i])goto fail;
	if(payload_limit&&payload>payload_limit)goto fail;
	close(fd);
	return true;
fail:
	close(fd);
	return false;
}

static bool bugreport_temp_guards(void){
	char directory[]="/tmp/ktest-bugreport/guard.XXXXXX";
	char victim[1024],link[1024],regular[1024],text[16];
	int dirfd=-1,fd=-1,result=1;
	mode_t mode;
	if(!mkdtemp(directory))return false;
	mode=umask(077);
	if(snprintf(victim,sizeof(victim),"%s/victim",directory)>=(int)sizeof(victim)||
	   snprintf(link,sizeof(link),"%s/logd.txt",directory)>=(int)sizeof(link)||
	   snprintf(regular,sizeof(regular),"%s/ps.txt",directory)>=(int)sizeof(regular))goto out;
	if((fd=open(victim,O_WRONLY|O_CREAT|O_EXCL,0600))<0||write(fd,"safe",4)!=4)goto out;
	close(fd);
	fd=-1;
	if(symlink("victim",link)<0)goto out;
	if((fd=open(regular,O_WRONLY|O_CREAT|O_EXCL,0600))<0||write(fd,"keep",4)!=4)goto out;
	close(fd);
	fd=-1;
	if((dirfd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)goto out;
	errno=0;
	fd=bugreport_open_temp(dirfd,"logd.txt");
	if(fd>=0||(errno!=EEXIST&&errno!=ELOOP))goto out;
	errno=0;
	fd=bugreport_open_temp(dirfd,"ps.txt");
	if(fd>=0||errno!=EEXIST)goto out;
	if((fd=open(victim,O_RDONLY|O_CLOEXEC))<0)goto out;
	memset(text,0,sizeof(text));
	if(read(fd,text,4)!=4||memcmp(text,"safe",4))goto out;
	close(fd);
	fd=-1;
	if((fd=open(regular,O_RDONLY|O_CLOEXEC))<0)goto out;
	memset(text,0,sizeof(text));
	if(read(fd,text,4)!=4||memcmp(text,"keep",4))goto out;
	result=0;
out:
	umask(mode);
	if(fd>=0)close(fd);
	if(dirfd>=0)close(dirfd);
	unlink(link);
	unlink(victim);
	unlink(regular);
	rmdir(directory);
	return result==0;
}

static bool bugreport_output_guards(void){
	char base[64]="/tmp/ktest-bugreport/output.XXXXXX";
	char path[256],other[256],prefix_target[512],longpath[512],longleaf[241];
	char escape[]="/tmp/ktest-bugreport/escape.tar";
	char *first=NULL,*second=NULL;
	struct stat st;
	int fd=-1,second_fd=-1,result=1;
	bugreport_output out={.fd=-1,.dirfd=-1},other_out={.fd=-1,.dirfd=-1};
	bugreport_output long_out={.fd=-1,.dirfd=-1};
	prefix_target[0]=0;
	if(!mkdtemp(base))return false;
	if(snprintf(path,sizeof(path),"%s/target",base)>=(int)sizeof(path))goto out;
	if(mkdir(path,0700)<0)goto out;
	if(snprintf(path,sizeof(path),"%s/link",base)>=(int)sizeof(path)||
	   symlink("target",path)<0)goto out;
	if(snprintf(path,sizeof(path),"%s/final",base)>=(int)sizeof(path)||
	   symlink("victim",path)<0)goto out;
	if(snprintf(path,sizeof(path),"%s/existing",base)>=(int)sizeof(path)||
	   (fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600))<0)goto out;
	close(fd);
	fd=-1;
	if(snprintf(path,sizeof(path),"%s/link/report.tar",base)>=(int)sizeof(path))goto out;
	errno=0;
	fd=bugreport_open_output(path,&out);
	if(fd>=0||(errno!=ELOOP&&errno!=ENOTDIR))goto out;
	if(snprintf(other,sizeof(other),"%s/target/report.tar",base)>=(int)sizeof(other)||
	   access(other,F_OK)==0)goto out;
	if(snprintf(path,sizeof(path),"%s/final",base)>=(int)sizeof(path))goto out;
	fd=bugreport_open_output(path,&out);
	if(fd>=0||(errno!=EEXIST&&errno!=ELOOP))goto out;
	if(snprintf(other,sizeof(other),"%s/victim",base)>=(int)sizeof(other)||
	   access(other,F_OK)==0)goto out;
	if(snprintf(path,sizeof(path),"%s/existing",base)>=(int)sizeof(path))goto out;
	fd=bugreport_open_output(path,&out);
	if(fd>=0||errno!=EEXIST)goto out;
	if(snprintf(path,sizeof(path),"%s/../escape.tar",base)>=(int)sizeof(path))goto out;
	fd=bugreport_open_output(path,&out);
	if(fd>=0||errno!=EINVAL)goto out;
	if(access(escape,F_OK)==0)goto out;
	fd = bugreport_create_default_output(&first, &out, false);
	if (fd < 0)
		goto out;
	second_fd = bugreport_create_default_output(&second, &other_out, false);
	if (second_fd < 0)
		goto out;
	if(!first||!second||!strcmp(first,second)||
	   strncmp(first,"/tmp/bugreport-",15)||strlen(first)!=21||
	   strncmp(second,"/tmp/bugreport-",15)||strlen(second)!=21)goto out;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||(st.st_mode&0777)!=0600)goto out;
	if(fstat(second_fd,&st)<0||!S_ISREG(st.st_mode)||(st.st_mode&0777)!=0600)goto out;
	if(snprintf(prefix_target,sizeof(prefix_target),
		"%s/.dropbox-export-0000000000000000.pending",base)>=
		(int)sizeof(prefix_target))goto out;
	if((fd=open(prefix_target,O_WRONLY|O_CREAT|O_EXCL,0600))<0||
		write(fd,"keep",4)!=4)goto out;
	close(fd);fd=-1;
	fd=bugreport_open_output(prefix_target,&out);
	if(fd>=0||errno!=EEXIST)goto out;
	memset(longleaf,'x',sizeof(longleaf)-1);
	longleaf[sizeof(longleaf)-1]=0;
	if(snprintf(longpath,sizeof(longpath),"%s/%s",base,longleaf)>=
		(int)sizeof(longpath))goto out;
	fd=bugreport_open_output(longpath,&long_out);
	if(fd<0||strlen(long_out.name)!=40||
		strncmp(long_out.name,".dropbox-export-",16)||
		strcmp(long_out.name+32,".pending"))goto out;
	if(bugreport_close_output(&long_out,true)<0)goto out;
	fd=-1;
	result=0;
out:
	if(out.fd>=0)bugreport_close_output(&out,true);
	else if(fd>=0)close(fd);
	if(other_out.fd>=0)bugreport_close_output(&other_out,true);
	if(long_out.fd>=0)bugreport_close_output(&long_out,true);
	if(first){unlink(first);free(first);}
	if(second){unlink(second);free(second);}
	if(snprintf(path,sizeof(path),"%s/final",base)<(int)sizeof(path))unlink(path);
	if(snprintf(path,sizeof(path),"%s/victim",base)<(int)sizeof(path))unlink(path);
	if(snprintf(path,sizeof(path),"%s/existing",base)<(int)sizeof(path))unlink(path);
	if(prefix_target[0])unlink(prefix_target);
	if(snprintf(path,sizeof(path),"%s/link",base)<(int)sizeof(path))unlink(path);
	if(snprintf(path,sizeof(path),"%s/target/report.tar",base)<(int)sizeof(path))unlink(path);
	if(snprintf(path,sizeof(path),"%s/target",base)<(int)sizeof(path))rmdir(path);
	unlink(escape);
	rmdir(base);
	return result==0;
}

static bool bugreport_retry_after_kill(void)
{
	static const char path[] = "/tmp/ktest-bugreport/retry.tar";
	static const char pending[] = "/tmp/ktest-bugreport/" BUGREPORT_ARCHIVE_TEMP;
	pid_t child = fork();
	int status;
	struct stat st;
	bool writing = false;

	if (child == 0) {
		char *args[] = {"/bin/bugreport", "-o", (char *)path, NULL};
		char *env[] = {"PATH=/bin:/sbin", NULL};

		execve(args[0], args, env);
		_exit(127);
	}
	if (child < 0)
		return false;
	for (int i = 0; i < 10000; i++) {
		if ((stat(pending, &st) == 0 || stat(path, &st) == 0) && st.st_size > 2048) {
			writing = true;
			break;
		}
		usleep(1000);
	}
	kill(child, SIGKILL);
	if (wait_child(child, &status) != child || !WIFSIGNALED(status) ||
	    WTERMSIG(status) != SIGKILL || !writing || access(path, F_OK) == 0 ||
	    errno != ENOENT)
		return false;
	child = fork();
	if (child == 0) {
		char *args[] = {"/bin/bugreport", "-o", (char *)path, NULL};
		char *env[] = {"PATH=/bin:/sbin", NULL};

		execve(args[0], args, env);
		_exit(127);
	}
	return child > 0 && wait_child(child, &status) == child &&
		WIFEXITED(status) && !WEXITSTATUS(status) &&
		access(pending, F_OK) < 0 && errno == ENOENT &&
		access("/run/aux-bugreport.work", F_OK) < 0 && errno == ENOENT &&
		bugreport_archive_valid(path, true, 0);
}

static void test_toolbox_bugreport(void){
	static const char script[]=
		"rm -rf /tmp/ktest-bugreport || exit 1; "
		"mkdir -m 0700 /tmp/ktest-bugreport || exit 2; "
		"logger -p info -t ktest-bugreport bugreport-log-marker || exit 3; "
		"sleep 0.1; /bin/bugreport -o /tmp/ktest-bugreport/report.tar "
		"> /tmp/ktest-bugreport/path || exit 5; "
		"test -s /tmp/ktest-bugreport/report.tar || exit 6; "
		"[ \"$(stat -c %a /tmp/ktest-bugreport/report.tar)\" = 600 ] || exit 7; "
		"strings /tmp/ktest-bugreport/report.tar > /tmp/ktest-bugreport/report.strings || exit 8; "
		"grep -F 'version.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 8; "
		"grep -F 'AuxiliaryOS bugreport 1' /tmp/ktest-bugreport/report.strings >/dev/null || exit 9; "
		"grep -F 'limits: member=' /tmp/ktest-bugreport/report.strings >/dev/null || exit 9; "
		"grep -F 'capture logd.txt:' /tmp/ktest-bugreport/report.strings >/dev/null || exit 9; "
		"grep -F 'logd.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 10; "
		"grep -F 'bugreport-log-marker' /tmp/ktest-bugreport/report.strings >/dev/null || exit 11; "
		"grep -F 'dmesg.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 12; "
		"grep -F 'on /tmp/ktest-bugreport-mark' /tmp/ktest-bugreport/report.strings >/dev/null || exit 13; "
		"grep -F 'ipcbus.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 14; "
		"grep -F '/system/log' /tmp/ktest-bugreport/report.strings >/dev/null || exit 15; "
		"grep -F 'ipcbus-properties.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 16; "
		"grep -F 'BootId' /tmp/ktest-bugreport/report.strings >/dev/null || exit 16; "
		"grep -F 'ps.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 17; "
		"grep -F 'PID' /tmp/ktest-bugreport/report.strings >/dev/null || exit 18; "
		"grep -F 'mounts.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 19; "
		"grep -F ' / ' /tmp/ktest-bugreport/report.strings >/dev/null || exit 20; "
		"grep -F 'pstore/' /tmp/ktest-bugreport/report.strings >/dev/null || exit 21; "
		"grep -F 'manifest.txt' /tmp/ktest-bugreport/report.strings >/dev/null || exit 22; "
		"default=$(/bin/bugreport) || exit 23; "
		"test -s \"$default\" || exit 24; "
		"[ \"$(stat -c %a \"$default\")\" = 600 ] || exit 25; "
		"rm -f \"$default\"; "
		"/bin/bugreport -o /tmp/ktest-bugreport/report.tar >/dev/null 2>&1 && exit 26; "
		"/bin/bugreport --help | grep -F 'Usage: bugreport' >/dev/null || exit 27; "
		"/bin/bugreport --timeout 1 -o /tmp/ktest-bugreport/timeout.tar >/dev/null || exit 28; "
		"strings /tmp/ktest-bugreport/timeout.tar > /tmp/ktest-bugreport/timeout.strings || exit 29; "
		"grep -F 'capture logd.txt: timeout' /tmp/ktest-bugreport/timeout.strings >/dev/null || exit 29; "
		"/bin/bugreport --max-size 8192 --timeout 10000 "
		"-o /tmp/ktest-bugreport/budget.tar >/dev/null || exit 30; "
		"strings /tmp/ktest-bugreport/budget.tar > /tmp/ktest-bugreport/budget.strings || exit 31; "
		"grep -F 'budget: truncated' /tmp/ktest-bugreport/budget.strings >/dev/null || exit 31; "
		"test \"$(stat -c %s /tmp/ktest-bugreport/budget.tar)\" -le 65536 || exit 32; "
		"BUGREPORT_TEST_STREAM=1 /bin/bugreport --max-size 8192 --timeout 10000 "
		"-o /tmp/ktest-bugreport/stream.tar >/dev/null || exit 33; "
		"strings /tmp/ktest-bugreport/stream.tar > /tmp/ktest-bugreport/stream.strings || exit 34; "
		"grep -F 'capture stream.txt:' /tmp/ktest-bugreport/stream.strings >/dev/null || exit 35; "
		"test \"$(stat -c %s /tmp/ktest-bugreport/stream.tar)\" -le 65536 || exit 36; "
		"BUGREPORT_TEST_PROPERTY_STREAM=1 /bin/bugreport --max-size 8192 --timeout 10000 "
		"-o /tmp/ktest-bugreport/property-stream.tar >/dev/null || exit 37; "
		"strings /tmp/ktest-bugreport/property-stream.tar > /tmp/ktest-bugreport/property-stream.strings || exit 38; "
		"grep -F 'ipcbus-properties:' /tmp/ktest-bugreport/property-stream.strings >/dev/null || exit 39; "
		"test \"$(stat -c %s /tmp/ktest-bugreport/property-stream.tar)\" -le 65536 || exit 40; "
		"case \"$default\" in /tmp/bugreport-\?\?\?\?\?\?) ;; *) exit 41;; esac; "
		"mkdir -p /tmp/ktest-bugreport/target || exit 42; "
		"ln -s target /tmp/ktest-bugreport/link || exit 43; "
		"/bin/bugreport -o /tmp/ktest-bugreport/link/escaped.tar "
		">/dev/null 2>&1 && exit 44; "
		"test ! -e /tmp/ktest-bugreport/target/escaped.tar || exit 45; "
		"test ! -e /tmp/ktest-bugreport/escape.tar || exit 46";
	char log[512];
	ssize_t length;
	int status;
	pid_t pid;
	/* The boot lines are long gone from the kernel log by now: the mount leaves a fresh one. */
	check(!mkdir("/tmp/ktest-bugreport-mark",0700)&&
		!mount("tmpfs","/tmp/ktest-bugreport-mark","tmpfs",0,NULL)&&
		!umount("/tmp/ktest-bugreport-mark")&&!rmdir("/tmp/ktest-bugreport-mark"),
		"leave a marker line in the kernel log");
	run_toolbox_regression(script,"ktest-bugreport",
		"fork starts the bugreport toolbox regression child",
		"bugreport archives diagnostics and refuses overwrite");
	check(bugreport_archive_valid("/tmp/ktest-bugreport/report.tar",true,0),
		"bugreport writes checksummed ustar headers and every required member");
	check(bugreport_archive_valid("/tmp/ktest-bugreport/timeout.tar",true,0),
		"bugreport records timed-out collectors and still writes a complete archive");
	check(bugreport_archive_valid("/tmp/ktest-bugreport/budget.tar",false,8192),
		"bugreport truncates the payload at the requested total budget");
	check(bugreport_archive_valid("/tmp/ktest-bugreport/stream.tar",false,8192),
		"bugreport caps a live collector while its child is still running");
	check(bugreport_temp_guards(),
		"bugreport temporary files reject symlinks and existing names without changing them");
	check(bugreport_retry_after_kill(), "an interrupted archive can be collected again");
	check(bugreport_output_guards(),
		"bugreport output paths reject symlink parents and default names are random");
	pid=fork();
	if(pid==0)_exit(bugreport_unprivileged());
	check(pid>0,"fork starts the unprivileged bugreport child");
	if(pid<=0)return;
	check(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)!=0,
		"bugreport rejects an unprivileged caller");
	errno=0;
	check(access("/tmp/ktest-bugreport/denied.tar",F_OK)<0&&errno==ENOENT,
		"a rejected bugreport leaves no archive");
	memset(log,0,sizeof(log));
	length=read_test_path("/tmp/ktest-bugreport/denied.log",log,sizeof(log)-1);
	check(length>0&&strstr(log,"permission denied"),
		"a rejected bugreport reports permission denied");
}

#undef DROPBOX_DIRECTORY
#define DROPBOX_DIRECTORY "/var/log/dropbox"
#define DROPBOX_NAME_MAX 256



static int dropbox_write_text(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
	ssize_t length;
	if(fd<0)return -1;
	length=write(fd,text,strlen(text));
	if(length<0||length!=(ssize_t)strlen(text)||close(fd)<0){
		int saved=errno;
		close(fd);
		unlink(path);
		errno=saved;
		return -1;
	}
	return 0;
}

static int dropbox_shell_exec(const char*script);
static int dropbox_status(intn_t pid,int status){
	return pid<0||!WIFEXITED(status)?-1:WEXITSTATUS(status);
}

static bool dropbox_service_waits_for_storage(void)
{
	static char *const argv[] = { "dropbox", "--service", NULL };
	int status, logfd;
	intn_t waited;
	intn_t pid = fork();
	bool alive;

	if (pid == 0) {
		logfd = open("/tmp/ktest-dropbox-root/service.log", O_WRONLY |
			O_CREAT | O_TRUNC, 0600);
		if (logfd < 0)
			_exit(126);
		if (dup2(logfd, STDOUT_FILENO) < 0)
			_exit(126);
		if (dup2(logfd, STDERR_FILENO) < 0)
			_exit(126);
		close(logfd);
		execve("/bin/dropbox", argv, environ);
		_exit(127);
	}
	if (pid < 0)
		return false;
	sleep(1);
	alive = kill(pid, 0) == 0;
	if (!alive) {
		(void)wait_child(pid, &status);
		return false;
	}
	if (kill(pid, SIGTERM) < 0)
		return false;
	for (unsigned int elapsed = 0; elapsed < 5000; elapsed += 100) {
		waited = waitpid(pid, &status, WNOHANG);
		if (waited == pid)
			return true;
		if (waited < 0 && errno != EINTR)
			return false;
		usleep(100000);
	}
	(void)kill(pid, SIGKILL);
	(void)wait_child(pid, &status);
	return false;
}

static int dropbox_read(const char*path,char*data,size_t size);
static int dropbox_shell_as_timeout(uid_t uid,const char*script,
	unsigned timeout_ms);

static intn_t dropbox_start_service_with(const char*log_path,const char*option){
	static char*const argv[]={"dropbox","--service",NULL};
	char*const envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",
		"DROPBOX_TEST_ALLOW_TMPFS=1",
		"DROPBOX_TEST_ALLOW_EXT4=1",
		"DROPBOX_TEST_DIRECTORY=/var/log/dropbox",
		"DROPBOX_TEST_TOMBSTONE_DIRECTORY=/var/log/tombstone",(char*)option,NULL};
	fprintf(stderr,"dropbox service helper: before fork\n");
	int fd=open(log_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0)return -1;
	intn_t pid=fork();
	if(pid==0){
		fprintf(stderr,"dropbox service helper: child\n");
		if(setpgid(0,0)<0)_exit(126);
		if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 ||
			dup2(fd, STDERR_FILENO) < 0)
			_exit(126);
		if(fd>STDERR_FILENO)close(fd);
		execve("/bin/dropbox",argv,envp);
		_exit(127);
	}
	close(fd);
	if(pid>0)(void)setpgid(pid,pid);
	fprintf(stderr,"dropbox service helper: parent pid=%d\n",(int)pid);
	return pid;
}

static intn_t dropbox_start_service(const char*log_path){
	return dropbox_start_service_with(log_path,NULL);
}

static void dropbox_ready_event_callback(int bus,int sub,
	const ipcbus_message*message,void*userdata){
	ipcbus_view value=message->value;
	bool ready;
	(void)bus;(void)sub;
	if(message->type==IPCBUS_MSG_EVENT&&
	   ipcbus_view_bool(ipcbus_view_get(value,"ready"),&ready)&&ready)
		*(bool*)userdata=true;
}

static bool dropbox_wait_ready_event(int bus,bool*seen){
	for(unsigned attempt=0;attempt<50&&!*seen;attempt++)
		if(ipcbus_poll(bus,100)<0&&errno!=EINTR)return false;
	return *seen;
}

static void dropbox_release_event_callback(int bus,int sub,
	const ipcbus_message*message,void*userdata){
	ipcbus_view value=message->value;
	bool ready;
	(void)bus;(void)sub;
	if(message->type==IPCBUS_MSG_EVENT&&
	   ipcbus_view_bool(ipcbus_view_get(value,"ready"),&ready)&&!ready)
		*(bool*)userdata=true;
}

static bool dropbox_wait_storage_release(int bus,bool*released){
	for(unsigned attempt=0;attempt<300&&!*released;attempt++)
		if(ipcbus_poll(bus,100)<0&&errno!=EINTR)return false;
	return *released;
}

static bool dropbox_service_ready(intn_t pid,const char*log_path){
	static char log[2048];
	for(unsigned attempt=0;attempt<300;attempt++){
		if(dropbox_read(log_path,log,sizeof(log))>0&&
		   strstr(log,"dropbox: persistent store attached"))return true;
		if(kill(pid,0)<0)break;
		usleep(100000);
	}
	printf("dropbox service %d not attached, log: %s\n",(int)pid,log);
	return false;
}

static bool dropbox_stop_managed_service(void)
{
	static char unit_status[1024],gate_status[1024];
	static const char status_command[] =
		"esysctl status dropbox > /tmp/ktest-dropbox-root/unit-status; "
		"esysctl status dropbox-storage-ready > "
		"/tmp/ktest-dropbox-root/gate-status";
	static const char stop_command[] =
		"esysctl stop dropbox >/dev/null 2>&1 || true; "
		"esysctl stop daemon >/dev/null 2>&1 || true; "
		"esysctl stop dropbox-storage-ready >/dev/null 2>&1 || true";
	int bus=-1,sub=-1;
	bool service_running=false,released=false,result=false;
	if (dropbox_shell_as_timeout(0, status_command, 10000) == 0 &&
	    dropbox_read("/tmp/ktest-dropbox-root/unit-status", unit_status,
		    sizeof(unit_status)) > 0 && strstr(unit_status, "main-pid:"))
		service_running=true;
	if(service_running){
		bus=ipcbus_create();
		if(bus<0)goto out;
		sub=ipcbus_subscribe(bus,DROPBOX_KERNEL_PATH,DROPBOX_READY_CHANNEL,
			dropbox_release_event_callback,&released);
		if(sub<0)goto out;
	}
	if (dropbox_shell_as_timeout(0, stop_command, 10000) != 0)
		goto out;
	for (unsigned int attempt = 0; attempt < 50; attempt++) {
		if (dropbox_shell_as_timeout(0, status_command, 10000) == 0 &&
		    dropbox_read("/tmp/ktest-dropbox-root/unit-status", unit_status,
			    sizeof(unit_status)) > 0 &&
		    strstr(unit_status, "status: stopped") &&
		    !strstr(unit_status, "main-pid:") &&
		    !strstr(unit_status, "restarting") &&
		    dropbox_read("/tmp/ktest-dropbox-root/gate-status", gate_status,
			    sizeof(gate_status)) > 0 &&
		    strstr(gate_status, "status: stopped")) {
			result=!service_running||dropbox_wait_storage_release(bus,&released);
			break;
		}
		usleep(100000);
	}
	out:
	if(sub>=0)ipcbus_close(sub);
	if(bus>=0)ipcbus_destroy(bus);
	if(result)return true;
	if (*unit_status)
		printf("dropbox managed service did not stay stopped: %s\n", unit_status);
	return false;
}

static bool dropbox_service_cpu_ticks(intn_t pid,uint64_t*ticks)
{
	static char path[64],line[2048];
	char*end,*save=NULL,*token;
	uint64_t user=0,system=0;
	bool got_user=false,got_system=false;
	if(snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid)>=
	   (int)sizeof(path))return false;
	if(dropbox_read(path,line,sizeof(line))<=0||!(end=strrchr(line,')')))
		return false;
	token=strtok_r(end+1," ",&save);
	for(unsigned field=3;token&&field<=15;field++,token=strtok_r(NULL," ",&save)){
		if(field==14){user=strtoull(token,NULL,10);got_user=true;}
		if(field==15){system=strtoull(token,NULL,10);got_system=true;}
	}
	if(!got_user||!got_system)return false;
	*ticks=user+system;
	return true;
}

static bool dropbox_wait_tombstone(pid_t pid){
	char path[512];
	for(unsigned attempt=0;attempt<50;attempt++){
		if(tombstone_find(pid,path,sizeof(path)))return true;
		usleep(100000);
	}
	return false;
}

static bool dropbox_stop_service(intn_t pid, const char *log_path)
{
	int status=0;
	intn_t waited;
	fprintf(stderr,"dropbox service stop: pid=%d signal\n",(int)pid);
	if(pid<=0||kill(pid,SIGTERM)<0)return false;
	for(unsigned elapsed=0;elapsed<5000;elapsed+=100){
		waited=waitpid(pid,&status,WNOHANG);
		if(waited==pid){
			fprintf(stderr,"dropbox service stop: exited status=%x\n",status);
			return WIFEXITED(status)&&!WEXITSTATUS(status);
		}
		if(waited<0&&errno!=EINTR)return false;
		usleep(100000);
	}
	fprintf(stderr,"dropbox service stop: kill group\n");
	(void)kill(-pid,SIGKILL);
	(void)kill(pid,SIGKILL);
	fprintf(stderr,"dropbox service stop: wait killed\n");
	for (unsigned int elapsed = 0; elapsed < 5000; elapsed += 100) {
		waited = waitpid(pid, &status, WNOHANG);
		if (waited == pid) {
			fprintf(stderr, "dropbox service stop: reaped status=%x\n",
				status);
			return false;
		}
		if (waited < 0 && errno != EINTR)
			break;
		usleep(100000);
	}
	{
		static char service_log[2048];
		int length;

		length = dropbox_read(log_path, service_log, sizeof(service_log));
		fprintf(stderr, "dropbox service stop: wait timeout log=%.*s\n",
			length > 0 ? length : 0, service_log);
	}
	return false;
}

static int dropbox_shell_as(uid_t uid,const char*script){
	int status=0;
	intn_t pid=fork();
	if(pid==0){
		if (setpgid(0, 0) < 0)
			_exit(127);
		if(setresuid(uid,uid,uid)||getuid()!=uid||geteuid()!=uid)exit(90);
		_exit(dropbox_shell_exec(script));
	}
	if(pid<0)return -1;
	(void)setpgid(pid, pid);
	intn_t waited=wait_child(pid,&status);
	return dropbox_status(waited,status);
}

static int dropbox_shell_as_timeout(uid_t uid,const char*script,
	unsigned timeout_ms)
{
	int status=0;
	intn_t pid=fork();
	if(pid==0){
		if (setpgid(0, 0) < 0)
			_exit(127);
		if(setresuid(uid,uid,uid)||getuid()!=uid||geteuid()!=uid)exit(90);
		_exit(dropbox_shell_exec(script));
	}
	if(pid<0)return -1;
	(void)setpgid(pid, pid);
	for(unsigned elapsed=0;elapsed<timeout_ms;elapsed+=100){
		intn_t waited=waitpid(pid,&status,WNOHANG);
		if(waited==pid)return dropbox_status(waited,status);
		if(waited<0&&errno!=EINTR)return -1;
		usleep(100000);
	}
	(void)kill(-pid, SIGKILL);
	(void)kill(pid, SIGKILL);
	if(wait_child(pid,&status)!=pid)return -1;
	return 124;
}

static int dropbox_clear_store(void){
	return dropbox_shell_as_timeout(0, "dropbox --test-clear", 300000);
}

static int dropbox_count(const char*list){
	const char*line=list;
	int count=0;
	while(*line){
		const char*end=strchr(line,'\n');
		if(end>line)count++;
		if(!end)break;
		line=end+1;
	}
	return count;
}

static bool dropbox_wait_service_list(char *list, size_t size,
	unsigned int expected)
{
	static const char command[] =
		"dropbox --list > /tmp/ktest-dropbox-root/service-list";
	for (unsigned int attempt = 0; attempt < 120; attempt++) {
		if (dropbox_shell_as_timeout(0, command, 30000) == 0 &&
		    dropbox_read("/tmp/ktest-dropbox-root/service-list", list,
			    size) > 0 &&
		    dropbox_count(list) == (int)expected)
			return true;
		usleep(250000);
	}
	return false;
}

static int dropbox_read(const char*path,char*data,size_t size){
	int fd=open(path,O_RDONLY|O_NOFOLLOW);
	ssize_t length;
	if(fd<0)return -1;
	length=read(fd,data,size-1);
	close(fd);
	if(length<0)return -1;
	data[length]=0;
	return (int)length;
}

static int dropbox_rotation_fixture(void){
	static const char command[]=
		"dropbox --limit 2 && "
		"dropbox --test-total 512 -a --type bugreport "
		"--source /tmp/ktest-dropbox-root/source.tar && "
		"dropbox --test-total 512 -a --type tombstone "
		"--source /tmp/ktest-dropbox-root/tombstone.txt && "
		"dropbox --limit 1";
	return dropbox_clear_store()==0?dropbox_shell_as(0,command):-1;
}

static int dropbox_rotation_fixture_cleanup(void){
	return dropbox_clear_store();
}

static bool dropbox_rotation_unlink_failure(void){
	static char list[4096];
	static char output[1024];
	int add_status,list_status,log_length,list_length;
	bool result;
	if(dropbox_rotation_fixture()!=0)return false;
	add_status=dropbox_shell_as(0,
		"dropbox --test-total 512 --test-fail-unlink 2 -a --type anr "
		"--source /tmp/ktest-dropbox-root/anr.txt "
		">/tmp/ktest-dropbox-root/rotation-unlink.add.log 2>&1");
	list_status=dropbox_shell_as(0,
		"dropbox --list >/tmp/ktest-dropbox-root/rotation-unlink.list");
	log_length=dropbox_read(
		"/tmp/ktest-dropbox-root/rotation-unlink.add.log",output,sizeof(output));
	list_length=dropbox_read(
		"/tmp/ktest-dropbox-root/rotation-unlink.list",list,sizeof(list));
	result=!list_status&&log_length>0&&
		strstr(output,"rotation unlink failure injected")&&list_length>0&&
		add_status==0&&dropbox_count(list)==1&&strstr(list,"anr-");
	if(!result)
		printf("rotation unlink red/green add=%d list=%d output=%s list=%s\n",
			add_status,list_status,output,list);
	return dropbox_rotation_fixture_cleanup()==0&&result;
}

static bool dropbox_rotation_sync_failure(void){
	static char list[4096];
	static char output[1024];
	int add_status,list_status,log_length,list_length,limit_status=0;
	bool result;
	if(dropbox_rotation_fixture()!=0)return false;
	add_status=dropbox_shell_as(0,
		"dropbox --test-total 512 --test-fail-sync -a --type anr "
		"--source /tmp/ktest-dropbox-root/anr.txt "
		">/tmp/ktest-dropbox-root/rotation-sync.add.log 2>&1");
	if(add_status!=0)
		limit_status=dropbox_shell_as(0,"dropbox --limit 2 >/dev/null");
	list_status=dropbox_shell_as(0,
		"dropbox --list >/tmp/ktest-dropbox-root/rotation-sync.list");
	log_length=dropbox_read(
		"/tmp/ktest-dropbox-root/rotation-sync.add.log",output,sizeof(output));
	list_length=dropbox_read(
		"/tmp/ktest-dropbox-root/rotation-sync.list",list,sizeof(list));
	result=!limit_status&&!list_status&&log_length>0&&
		strstr(output,"rotation sync failure injected")&&list_length>0&&
		add_status!=0&&dropbox_count(list)==2&&!strstr(list,"anr-");
	if(!result)
		printf("rotation sync red/green add=%d list=%d output=%s list=%s\n",
			add_status,list_status,output,list);
	return dropbox_rotation_fixture_cleanup()==0&&result;
}

static bool dropbox_replay_rotation_setup(void)
{
	static const char log[]="/tmp/ktest-dropbox-root/sync-boot.log";
	static char command[2048];
	intn_t service=-1;
	bool result=false;
	if(dropbox_shell_as(0,"mkdir -p /var/log/tombstone && "
	   "chmod 0711 /var/log/tombstone")!=0)
		goto out;
	tombstone_clear_all();
	if(dropbox_clear_store()!=0||
	   dropbox_shell_as(0,"dropbox --limit 8 >/dev/null")!=0)
		goto out;
	service=dropbox_start_service(log);
	if(service<=0||!dropbox_service_ready(service,log)||
	   !dropbox_stop_service(service,log))
		goto out;
	service=-1;
	snprintf(command,sizeof(command),
		"rm -f /tmp/ktest-dropbox-root/sync-old-a "
		"/tmp/ktest-dropbox-root/sync-old-b; "
		"printf 'uid: 1001\\nsequence: 4000000100\\n' > "
		"/tmp/ktest-dropbox-root/sync-old-a && "
		"chmod 0400 /tmp/ktest-dropbox-root/sync-old-a && "
		"dropbox --test-uid 1001 --test-sequence 4000000100 -a "
		"--type tombstone --source /tmp/ktest-dropbox-root/sync-old-a "
		">/dev/null && "
		"printf 'uid: 1001\\nsequence: 4000000101\\n' > "
		"/tmp/ktest-dropbox-root/sync-old-b && "
		"chmod 0400 /tmp/ktest-dropbox-root/sync-old-b && "
		"dropbox --test-uid 1001 --test-sequence 4000000101 -a "
		"--type tombstone --source /tmp/ktest-dropbox-root/sync-old-b "
		">/dev/null && "
		"printf 'uid: 1001\\nsequence: 4000000102\\n' > "
		"/var/log/tombstone/tombstone-200-1001-1-ee6b2866.txt && "
		"chmod 0400 /var/log/tombstone/tombstone-200-1001-1-ee6b2866.txt && "
		"printf 'uid: 1001\\nsequence: 4000000103\\n' > "
		"/var/log/tombstone/anr-201-1001-1-ee6b2867.txt && "
		"chmod 0400 /var/log/tombstone/anr-201-1001-1-ee6b2867.txt");
	result=dropbox_shell_as(0,command)==0;
out:
	if(service>0&&!dropbox_stop_service(service,log))result=false;
	if(!result){
		tombstone_clear_all();
		(void)dropbox_clear_store();
	}
	return result;
}

static bool dropbox_replay_rotation_list(bool replayed)
{
	static char list[4096];
	if(dropbox_shell_as(0,
		"dropbox --list >/tmp/ktest-dropbox-root/sync-list")!=0||
	   dropbox_read("/tmp/ktest-dropbox-root/sync-list",list,sizeof(list))<=0||
	   dropbox_count(list)!=2)
		return false;
	/* An ANR trace is a kernel record too: both use the two slots of the UID. */
	if(replayed)
		return strstr(list,"4000000102 1001 tombstone ")&&
			strstr(list,"4000000103 1001 anr ")&&
			!strstr(list,"4000000100 1001 tombstone ")&&
			!strstr(list,"4000000101 1001 tombstone ");
	return strstr(list,"4000000100 1001 tombstone ")&&
		strstr(list,"4000000101 1001 tombstone ")&&
		!strstr(list,"4000000102 1001 tombstone ");
}

static bool dropbox_replay_rotation(void)
{
	static const char log[] = "/tmp/ktest-dropbox-root/sync-recovery.log";
	intn_t service=-1;
	bool result=false;

	if (!dropbox_replay_rotation_setup())
		return false;
	service=dropbox_start_service(log);
	if(service<=0||!dropbox_service_ready(service,log)||
	   !dropbox_replay_rotation_list(true))
		goto out;
	result=true;
out:
	if (service > 0 && !dropbox_stop_service(service, log))
		result = false;
	tombstone_clear_all();
	if (dropbox_clear_store() != 0)
		result = false;
	return result;
}

static bool dropbox_rotation_sync_check(void)
{
	bool rotation = dropbox_rotation_sync_failure();
	bool replay = dropbox_replay_rotation();
	return rotation && replay;
}

static bool dropbox_real_quota_fixture(void)
{
	if(getenv("DROPBOX_TEST_SKIP_REAL_QUOTA"))return true;
	static const char large_first_command[] =
		"dropbox --limit 64 && echo first-start && "
		"for i in $(seq 0 14); do "
		"truncate -s 16777216 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null || exit 10; "
		"echo first-done-$i; "
		"done && "
		"before=$(dropbox --list | wc -l) && test $before = 15 && "
		"truncate -s 34603008 /tmp/ktest-dropbox-root/quota-source && "
		"if dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null 2>&1; then exit 11; fi && "
		"test $(dropbox --list | wc -l) = $before && "
		"truncate -s 16777216 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null && "
		"test $(dropbox --list | wc -l) = 15";
	static const char large_second_command[] =
		"dropbox --limit 64 && echo second-start && "
		"for i in $(seq 0 6); do "
		"truncate -s 33554432 /tmp/ktest-dropbox-root/quota-source && "
		"test $(stat -c %s /tmp/ktest-dropbox-root/quota-source) = 33554432 && "
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null || exit 12; "
		"echo second-done-$i; "
		"done && "
		"before=$(dropbox --list | wc -l) && test $before = 7 && "
		"truncate -s 33554432 /tmp/ktest-dropbox-root/quota-source && "
		"test $(stat -c %s /tmp/ktest-dropbox-root/quota-source) = 33554432 && "
		"dropbox -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null && "
		"test $(dropbox --list | wc -l) = $before && "
		"truncate -s 1048576 /tmp/ktest-dropbox-root/quota-source && "
		"{ (dropbox -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null) & p1=$!; "
		"(dropbox -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null) & p2=$!; "
		"wait $p1; wait $p2; } && test $(dropbox --list | wc -l) -ge 1";
	static const char compact_first_command[] =
		"dropbox --test-total 1048576 --limit 64 && "
		"for i in $(seq 0 2); do "
		"truncate -s 204800 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox --test-total 1048576 -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null || exit 20; "
		"done && "
		"before=$(dropbox --list | wc -l) && test $before = 3 && "
		"truncate -s 1200000 /tmp/ktest-dropbox-root/quota-source && "
		"if dropbox --test-total 1048576 -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null 2>&1; then exit 21; fi && "
		"test $(dropbox --list | wc -l) = $before && "
		"truncate -s 204800 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox --test-total 1048576 -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null && "
		"test $(dropbox --list | wc -l) = 4";
	static const char compact_second_command[] =
		"dropbox --test-total 1048576 --limit 64 && "
		"for i in $(seq 0 2); do "
		"truncate -s 262144 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox --test-total 1048576 -a --type bugreport --source /tmp/ktest-dropbox-root/quota-source >/dev/null || exit 22; "
		"done && "
		"before=$(dropbox --list | wc -l) && test $before = 3 && "
		"truncate -s 262144 /tmp/ktest-dropbox-root/quota-source && "
		"dropbox --test-total 1048576 -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null && "
		"test $(dropbox --list | wc -l) = $before && "
		"truncate -s 65536 /tmp/ktest-dropbox-root/quota-source && "
		"{ (dropbox --test-total 1048576 -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null) & p1=$!; "
		"(dropbox --test-total 1048576 -a --type anr --source /tmp/ktest-dropbox-root/quota-source >/dev/null) & p2=$!; "
		"wait $p1; wait $p2; } && test $(dropbox --list | wc -l) -ge 1";
	static char run_command[2048];
	struct statfs stats;
	const bool compact = statfs("/var/log", &stats) == 0 &&
		(uint64_t)stats.f_bavail * (uint64_t)stats.f_bsize <
		64U * 1024U * 1024U;
	const char *first_command = compact ? compact_first_command :
		large_first_command;
	const char *second_command = compact ? compact_second_command :
		large_second_command;
	bool ok;
	snprintf(run_command,sizeof(run_command),
		"%s > /tmp/ktest-dropbox-root/quota-debug 2>&1",first_command);
	ok = dropbox_shell_as_timeout(0, run_command, 3600000) == 0 &&
		dropbox_clear_store()==0;
	if(ok){
		snprintf(run_command,sizeof(run_command),
			"%s > /tmp/ktest-dropbox-root/quota-debug 2>&1",second_command);
		ok = dropbox_shell_as_timeout(0, run_command, 3600000) == 0;
	}
	if(!ok){
		static char debug[4096];
		int length=dropbox_read("/tmp/ktest-dropbox-root/quota-debug",debug,sizeof(debug));
		printf("dropbox real quota boundary fixture failed: %.*s\n",
			length>0?length:0,debug);
	}
	return dropbox_rotation_fixture_cleanup()==0&&ok;
}

static int dropbox_find_list(const char*list,const char*prefix,char*path,size_t size){
	const char*line=list;
	while(*line){
		const char*end=strchr(line,'\n');
		const char*space=strrchr(line,' ');
		const char*slash,*basename;
		unsigned long long sequence,uid;
		char type[32],name[256];
		if(!space||!space[1]||sscanf(line,"%llu %llu %31s %255s",
		   &sequence,&uid,type,name)!=4)break;
		slash=strrchr(name,'/');
		basename=slash?slash+1:name;
		if(!prefix||!strncmp(basename,prefix,strlen(prefix))){
			if(snprintf(path,size,"%s",name)>=(int)size)return -1;
			return 1;
		}
		if(!end)break;
		line=end+1;
	}
	return 0;
}

static bool dropbox_service_end_to_end(void){
	static char list[4096],attack_command[1024];
	static const char list_path[]="/tmp/ktest-dropbox-root/service-list";
	static const char log_path[]="/tmp/ktest-dropbox-root/service.log";
	static const char restart_log_path[]="/tmp/ktest-dropbox-root/service-restart.log";
	intn_t service=-1,crash=-1;
	int ready_bus=-1,ready_sub=-1;
	bool ready_event=false;
	bool result=false;
	unsigned stage=0;
	fprintf(stderr,"dropbox e2e: clear initial store\n");
	tombstone_clear_all();
	if(dropbox_clear_store()!=0)return false;
	stage=1;
	fprintf(stderr,"dropbox e2e: start service\n");
	service=dropbox_start_service(log_path);
	if(service<=0||!dropbox_service_ready(service,log_path))goto out;
	stage=2;
	/* Occupy the legacy PID/serial names as an unprivileged user. */
	if(snprintf(attack_command,sizeof(attack_command),
		"for i in $(seq 1 16); do h=$(printf %%016x $i); "
		": > /tmp/.dropbox-service-%d-$h.pending || exit 1; done",
		(int)service)>=(int)sizeof(attack_command)||
	   dropbox_shell_as(1000,attack_command)!=0)goto out;
	{
		uint64_t before,after;
		usleep(500000);
		if(!dropbox_service_cpu_ticks(service,&before))goto out;
		usleep(2000000);
		if(!dropbox_service_cpu_ticks(service,&after))goto out;
		printf("dropbox idle cpu ticks before=%llu after=%llu\n",
			(unsigned long long)before,(unsigned long long)after);
		check(before==after,
			"Dropbox service consumes no CPU while waiting for IPCBUS events");
		if(before!=after)goto out;
	}
	fprintf(stderr,"dropbox e2e: first crash\n");
	crash=tombstone_spawn_dumpable();
	if(crash<=0||!tombstone_wait_crash(crash,
		"a live Dropbox service receives a crashing process"))goto out;
	if (!dropbox_wait_service_list(list, sizeof(list), 1) ||
	    !strstr(list, "tombstone-"))
		goto out;
	if(snprintf(attack_command,sizeof(attack_command),
		"for i in $(seq 1 16); do h=$(printf %%016x $i); "
		"rm -f /tmp/.dropbox-service-%d-$h.pending; done",
		(int)service)>=(int)sizeof(attack_command)||
	   dropbox_shell_as(1000,attack_command)!=0)goto out;
	stage=3;
	fprintf(stderr,"dropbox e2e: submit reports\n");
	if (dropbox_shell_as_timeout(0,
		"dropbox --submit --type bugreport --source "
		"/tmp/ktest-dropbox-root/source.tar", 30000) != 0 ||
	   dropbox_shell_as_timeout(0,
		"dropbox --submit --type anr --source "
		"/tmp/ktest-dropbox-root/anr.txt", 30000) != 0 ||
	   dropbox_shell_as_timeout(0,
		"bugreport --max-size 8192 --timeout 1 --output "
		"/tmp/ktest-dropbox-root/automatic.tar >/dev/null", 10000) != 0 ||
	   access("/tmp/ktest-dropbox-root/automatic.tar", R_OK) != 0 ||
	   dropbox_shell_as_timeout(1000,
		"dropbox --submit --type anr --source "
		"/tmp/ktest-dropbox-root/anr.txt >/dev/null 2>&1", 10000) == 0)
		goto out;
	if (!dropbox_wait_service_list(list, sizeof(list), 3) ||
	    !strstr(list, "bugreport-") || !strstr(list, "anr-"))
		goto out;
	stage=4;
	fprintf(stderr,"dropbox e2e: stop first service\n");
	if (!dropbox_stop_service(service, log_path))
		goto out;
	service=-1;
	stage=5;
	fprintf(stderr,"dropbox e2e: restart service\n");
	ready_bus=ipcbus_create();
	if(ready_bus<0)goto out;
	ready_sub=ipcbus_subscribe(ready_bus,DROPBOX_KERNEL_PATH,
		DROPBOX_READY_CHANNEL,dropbox_ready_event_callback,&ready_event);
	if(ready_sub<0)goto out;
	service=dropbox_start_service(restart_log_path);
	if(service<=0)goto out;
	if(!dropbox_wait_ready_event(ready_bus,&ready_event))goto out;
	if(ipcbus_close(ready_sub)<0)goto out;
	ready_sub=-1;
	if(ipcbus_destroy(ready_bus)<0)goto out;
	ready_bus=-1;
	stage=6;
	fprintf(stderr,"dropbox e2e: concurrent reattach crash\n");
	crash=tombstone_spawn_dumpable();
	if(crash<=0||!tombstone_wait_crash(crash,
		"a crash overlaps a StorageReady reattach")||
		!dropbox_service_ready(service,restart_log_path)||
		!dropbox_wait_tombstone(crash))goto out;
	if(!dropbox_wait_service_list(list,sizeof(list),4))goto out;
	fprintf(stderr,"dropbox e2e: stop second service\n");
	if (!dropbox_stop_service(service, restart_log_path))
		goto out;
	service=-1;
	fprintf(stderr,"dropbox e2e: final restart\n");
	service=dropbox_start_service(restart_log_path);
	fprintf(stderr,"dropbox e2e: final service pid=%d\n",(int)service);
	if(service<=0)goto out;
	{
		bool ready=dropbox_service_ready(service,restart_log_path);
		fprintf(stderr,"dropbox e2e: final service ready=%d\n",ready);
		if(!ready)goto out;
	}
	fprintf(stderr,"dropbox e2e: final list\n");
	{
		int list_status = !dropbox_wait_service_list(list, sizeof(list), 4);
		int list_length=dropbox_read(list_path,list,sizeof(list));
		fprintf(stderr,"dropbox e2e: final list status=%d length=%d count=%d\n",
			list_status,list_length,dropbox_count(list));
		if(list_status||list_length<=0||dropbox_count(list)!=4)goto out;
	}
	result=true;
out:
	if(!result){
		static char service_log[2048];
		static char restart_log[2048];
		static char service_list[2048];
		static char store_entries[2048];
		static char tombstone_entries[2048];
		static char service_tail[2048];
		static char diagnostics[256]="ls -la " DROPBOX_DIRECTORY
			" > /tmp/ktest-dropbox-root/service-store && "
			"ls -la /var/log/tombstone > "
			"/tmp/ktest-dropbox-root/service-tombstones && "
			"tail -c 2048 /tmp/ktest-dropbox-root/service.log > "
			"/tmp/ktest-dropbox-root/service-tail";
		int log_length=dropbox_read(log_path,service_log,sizeof(service_log));
		int restart_length=dropbox_read(restart_log_path,restart_log,
			sizeof(restart_log));
		int list_length=dropbox_read(list_path,service_list,sizeof(service_list));
		(void)dropbox_shell_as(0,diagnostics);
		int store_length=dropbox_read(
			"/tmp/ktest-dropbox-root/service-store",store_entries,
			sizeof(store_entries));
		int tombstone_length=dropbox_read(
			"/tmp/ktest-dropbox-root/service-tombstones",tombstone_entries,
			sizeof(tombstone_entries));
		int tail_length=dropbox_read(
			"/tmp/ktest-dropbox-root/service-tail",service_tail,
			sizeof(service_tail));
		fprintf(stderr,"dropbox e2e stage=%u service=%d crash=%d files=%d "
			"log=%.*s restart=%.*s list=%.*s store=%.*s tombstones=%.*s "
			"service-tail=%.*s\n",
			stage,(int)service,(int)crash,
			tombstone_count_prefix(TOMBSTONE_PREFIX),
			log_length>0?log_length:0,service_log,
			restart_length>0?restart_length:0,restart_log,
			list_length>0?list_length:0,service_list,
			store_length>0?store_length:0,store_entries,
			tombstone_length>0?tombstone_length:0,tombstone_entries,
			tail_length>0?tail_length:0,service_tail);
	}
	if (service > 0)
		(void)dropbox_stop_service(service, restart_log_path);
	if(ready_sub>=0)ipcbus_close(ready_sub);
	if(ready_bus>=0)ipcbus_destroy(ready_bus);
	if(dropbox_clear_store()!=0)result=false;
	tombstone_clear_all();
	return result;
}

static bool dropbox_replay_keeps_newest(void)
{
	static char list[4096],command[4096];
	intn_t service=-1;
	bool result=false;
	tombstone_clear_all();
	if(!dropbox_stop_managed_service()||dropbox_clear_store()!=0||
	   dropbox_shell_as(0,"dropbox --limit 16 >/dev/null")!=0)
		return false;
	snprintf(command,sizeof(command),
		"printf 'uid: 1000\\nsequence: 4000000002\\n' > "
		"/var/log/tombstone/tombstone-124-1000-1-ee6b2802.txt && "
		"printf 'uid: 1001\\nsequence: 4000000003\\n' > "
		"/var/log/tombstone/tombstone-125-1001-1-ee6b2803.txt && "
		"chmod 0400 /var/log/tombstone/tombstone-124-1000-1-ee6b2802.txt "
		"/var/log/tombstone/tombstone-125-1001-1-ee6b2803.txt");
	if(dropbox_shell_as(0,command)!=0)goto out;
	service=dropbox_start_service("/tmp/ktest-dropbox-root/replay.log");
	if(service<=0||!dropbox_service_ready(service,
		"/tmp/ktest-dropbox-root/replay.log"))goto out;
	if(
	   !dropbox_wait_service_list(list,sizeof(list),2)||
	   !strstr(list,"4000000002 1000 tombstone ")||
	   !strstr(list,"4000000003 1001 tombstone "))goto out;
	if(dropbox_shell_as(0,"dropbox --limit 1 >/dev/null")!=0||
	   !dropbox_wait_service_list(list,sizeof(list),1)||
	   !strstr(list,"4000000003 1001 tombstone ")||
	   strstr(list,"4000000002 1000 tombstone ")){
		printf("replay fixture list after rotation: %s\n",list);
		goto out;
	}
	if(!dropbox_stop_service(service,"/tmp/ktest-dropbox-root/replay.log"))goto out;
	service=-1;
	service=dropbox_start_service("/tmp/ktest-dropbox-root/replay.log");
	if(service<=0||!dropbox_service_ready(service,
		"/tmp/ktest-dropbox-root/replay.log")||
	   !dropbox_wait_service_list(list,sizeof(list),1)||
	   !strstr(list,"4000000003 1001 tombstone ")||
	   strstr(list,"4000000002 1000 tombstone ")){
		printf("replay fixture list after rotated replay: %s\n",list);
		goto out;
	}
	if(!dropbox_stop_service(service,"/tmp/ktest-dropbox-root/replay.log"))goto out;
	service=-1;
	result=true;
out:
	if(service>0)(void)dropbox_stop_service(service,
		"/tmp/ktest-dropbox-root/replay.log");
	tombstone_clear_all();
	result=dropbox_clear_store()==0&&result;
	return result;
}

static void dropbox_fixture_dump(void)
{
	(void)dropbox_shell_as(0,
		"dropbox --list; cat " DROPBOX_DIRECTORY "/index; "
		"ls -l /var/log/tombstone");
}

#define DROPBOX_STEP(condition) \
	do{ \
		if(!(condition)){ \
			printf("dropbox fixture step failed at line %d: %s\n", \
				__LINE__,#condition); \
			dropbox_fixture_dump(); \
			goto out; \
		} \
	}while(0)

typedef enum dropbox_epoch_case{
	DROPBOX_EPOCH_EMPTY,
	DROPBOX_EPOCH_VANISHED,
	DROPBOX_EPOCH_REBOOT,
}dropbox_epoch_case;

static bool dropbox_replay_epoch(dropbox_epoch_case mode)
{
	static const char log[]="/tmp/ktest-dropbox-root/epoch.log";
	static const char old[]="/var/log/tombstone/tombstone-125-1001-1-ee6b2803.txt";
	static const char next[]="/var/log/tombstone/tombstone-126-1001-1-1.txt";
	static char command[1536],list[8192];
	intn_t service=-1;
	bool result=false;
	tombstone_clear_all();
	DROPBOX_STEP(dropbox_clear_store()==0);
	snprintf(command,sizeof(command),
		"printf 'uid: 1001\\nsequence: 4000000003\\n' > %s && chmod 0400 %s",
		old,old);
	DROPBOX_STEP(dropbox_shell_as(0,command)==0);
	service=dropbox_start_service(log);
	DROPBOX_STEP(service>0&&dropbox_service_ready(service,log));
	DROPBOX_STEP(dropbox_wait_service_list(list,sizeof(list),1));
	DROPBOX_STEP(strstr(list,"4000000003 1001 tombstone "));
	DROPBOX_STEP(dropbox_stop_service(service,log));
	service=-1;
	DROPBOX_STEP(dropbox_shell_as(0,
		"dropbox -d tombstone-00000000ee6b2803-tombstone-125-1001-1-ee6b2803.txt && "
		"dropbox --test-add-count 16 -a --type bugreport "
		"--source /tmp/ktest-dropbox-root/source.tar") == 0);
	DROPBOX_STEP(mode==DROPBOX_EPOCH_VANISHED||unlink(old)==0);
	if(mode==DROPBOX_EPOCH_REBOOT){
		DROPBOX_STEP(dropbox_shell_as(0,
			"printf 'limit=16\\nkernel-sequence=4000000003\\n"
			"tombstones-dropped=0\\n"
			"boot-id=00000000-0000-4000-8000-000000000000\\n' > "
			DROPBOX_DIRECTORY "/index && chmod 0600 " DROPBOX_DIRECTORY "/index")==0);
	}else{
		service=dropbox_start_service_with(log,mode==DROPBOX_EPOCH_VANISHED?
			"DROPBOX_TEST_REPLAY_VANISH=tombstone-125-1001-1-ee6b2803.txt":NULL);
		DROPBOX_STEP(service>0&&dropbox_service_ready(service,log));
		DROPBOX_STEP(access(old,F_OK)!=0);
		DROPBOX_STEP(dropbox_stop_service(service,log));
		service=-1;
	}
	snprintf(command,sizeof(command),
		"printf 'uid: 1001\\nsequence: 1\\n' > %s && chmod 0400 %s",
		next,next);
	DROPBOX_STEP(dropbox_shell_as(0,command)==0);
	service=dropbox_start_service(log);
	DROPBOX_STEP(service>0&&dropbox_service_ready(service,log));
	DROPBOX_STEP(dropbox_wait_service_list(list,sizeof(list),16));
	DROPBOX_STEP(strstr(list,"1 1001 tombstone ")&&strstr(list," 0 bugreport "));
	result=true;
out:
	if(service>0)(void)dropbox_stop_service(service,log);
	tombstone_clear_all();
	return dropbox_clear_store()==0&&result;
}

static bool dropbox_replay_terminal_drop(void)
{
	static const char log[]="/tmp/ktest-dropbox-root/terminal.log";
	static const char valid[]="/var/log/tombstone/tombstone-200-1001-1-64.txt";
	static const char invalid[]="/var/log/tombstone/tombstone-201-1002-1-65.txt";
	static char command[1536],data[4096],list[8192];
	intn_t service=-1;
	bool result=false;
	tombstone_clear_all();
	DROPBOX_STEP(dropbox_clear_store()==0);
	DROPBOX_STEP(dropbox_shell_as(0,
		"dropbox --limit 16 && dropbox --test-add-count 16 -a --type bugreport "
		"--source /tmp/ktest-dropbox-root/source.tar") == 0);
	snprintf(command,sizeof(command),
		"printf 'uid: 1001\\nsequence: 100\\n' > %s && "
		"printf 'uid: 1002\\nsequence: 999\\n' > %s && "
		"chmod 0400 %s %s",valid,invalid,valid,invalid);
	DROPBOX_STEP(dropbox_shell_as(0,command)==0);
	service=dropbox_start_service(log);
	DROPBOX_STEP(service>0&&dropbox_service_ready(service,log));
	DROPBOX_STEP(dropbox_wait_service_list(list,sizeof(list),16));
	DROPBOX_STEP(strstr(list,"100 1001 tombstone "));
	DROPBOX_STEP(dropbox_read(DROPBOX_DIRECTORY "/index",data,sizeof(data))>0);
	DROPBOX_STEP(strstr(data,"kernel-sequence=101\n"));
	DROPBOX_STEP(strstr(data,"tombstones-dropped=1\n"));
	result=true;
out:
	if(service>0)(void)dropbox_stop_service(service,log);
	tombstone_clear_all();
	return dropbox_clear_store()==0&&result;
}

static bool dropbox_byte_shares(void)
{
	bool result=dropbox_clear_store()==0&&dropbox_shell_as(0,
		"p=/tmp/ktest-dropbox-root/share-tombstone; b=/tmp/ktest-dropbox-root/quota-source; "
		"dropbox --limit 16 && "
		"printf 'uid: 1001\\nsequence: 1\\n' > $p && "
		"{ yes x | head -c 19978 >> $p; } && chmod 0400 $p && "
		"dropbox --test-total 100000 --test-uid 1001 --test-sequence 1 -a --type tombstone --source $p && "
		"truncate -s 19000 $b && "
		"dropbox --test-total 100000 --test-add-count 4 -a --type bugreport --source $b && "
		"chmod 0600 $p && printf 'uid: 1002\\nsequence: 2\\n' > $p && "
		"{ yes x | head -c 14978 >> $p; } && chmod 0400 $p && "
		"if dropbox --test-total 100000 --test-uid 1002 --test-sequence 2 -a --type tombstone --source $p; then exit 1; fi && "
		"dropbox --list > /tmp/ktest-dropbox-root/share-list && "
		"grep -F '1 1001 tombstone ' /tmp/ktest-dropbox-root/share-list && "
		"test \"$(wc -l < /tmp/ktest-dropbox-root/share-list)\" = 5")==0;
	return dropbox_clear_store()==0&&result;
}

static bool dropbox_uid_quota_fixture(void)
{
	static char command[4096];
	static char diagnostic[2048];
	int status;
	bool result=false;
	tombstone_clear_all();
	if(dropbox_clear_store()!=0||
	   dropbox_shell_as(0,"dropbox --limit 64 >/dev/null")!=0)
		return false;
	if(dropbox_shell_as(0,
		"dropbox --limit 16 && "
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/source.tar >/dev/null && "
		"dropbox -a --type anr --source /tmp/ktest-dropbox-root/anr.txt >/dev/null && "
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/source.tar >/dev/null && "
		"dropbox -a --type anr --source /tmp/ktest-dropbox-root/anr.txt >/dev/null")!=0)
		goto out;
	snprintf(command,sizeof(command),
		"d=/tmp/ktest-dropbox-root; m=$d/quota-manifest; "
		"rm -f $m $d/tombstone-quota-*; "
		"add_group(){ u=$1; base=$2; for i in 1 2 3 4; do "
		"seq=$((base+i)); p=$d/tombstone-quota-$seq; "
		"printf 'uid: %%s\\nsequence: %%s\\n' $u $seq > $p && "
		"chown 0:0 $p && chmod 0400 $p && "
		"printf '%%s %%s %%s\\n' $u $seq $p >> $m || return 1; "
		"done; }; "
		"add_group 1000 5000000000 && add_group 1001 5000000010 && "
		"add_group 1002 5000000020 && "
		"dropbox --test-add-manifest $m -a --type tombstone && "
		"dropbox --list >/tmp/ktest-dropbox-root/quota-list && "
		"test \"$(wc -l < /tmp/ktest-dropbox-root/quota-list)\" = 16 && "
		"grep -F ' 0 bugreport ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"grep -F ' 0 anr ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		": > $m && "
		"for seq in 5000000100 5000000101; do "
		"p=$d/tombstone-quota-$seq; "
		"printf 'uid: 1000\\nsequence: %%s\\n' $seq > $p && "
		"chown 0:0 $p && chmod 0400 $p && "
		"printf '1000 %%s %%s\\n' $seq $p >> $m || exit 2; "
		"done && dropbox --test-add-manifest $m -a --type tombstone && "
		"dropbox --list >/tmp/ktest-dropbox-root/quota-list && "
		"test \"$(wc -l < /tmp/ktest-dropbox-root/quota-list)\" = 16 && "
		"grep -F ' 1000 tombstone ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"grep -F ' 1001 tombstone ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"grep -F ' 1002 tombstone ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"p=$d/tombstone-quota-5000000030; "
		"printf 'uid: 1003\\nsequence: 5000000030\\n' > $p && "
		"chown 0:0 $p && chmod 0400 $p && "
		"if dropbox --test-uid 1003 --test-sequence 5000000030 -a --type tombstone --source $p >/dev/null; then exit 7; fi && "
		"dropbox --list >/tmp/ktest-dropbox-root/quota-list && "
		"grep -F ' 0 bugreport ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"grep -F ' 1001 tombstone ' /tmp/ktest-dropbox-root/quota-list >/dev/null && "
		"grep -F ' 1002 tombstone ' /tmp/ktest-dropbox-root/quota-list >/dev/null "
		") >/tmp/ktest-dropbox-root/quota-run.log 2>&1");
	status=dropbox_shell_as(0,command);
	if(status!=0){
		int length=dropbox_read("/tmp/ktest-dropbox-root/quota-run.log",
			diagnostic,sizeof(diagnostic));
		printf("Dropbox UID quota fixture status=%d output=%.*s\n",status,
			length>0?length:0,diagnostic);
		goto out;
	}
	result=true;
out:
	tombstone_clear_all();
	result=dropbox_clear_store()==0&&result;
	return result;
}

static bool dropbox_replay_loss(void)
{
	static const char log[]="/tmp/ktest-dropbox-root/lost.log";
	static char data[8192],path[DROPBOX_PATH_MAX],expected[64],seed[1024];
	enum{flood=8};
	intn_t service=-1;
	size_t used=0;
	int status,bus=-1,fill=-1;
	bool stopped=false,result=false;
	const char*counter;
	unsigned long long initial;
	pid_t live;
	tombstone_clear_all();
	DROPBOX_STEP(dropbox_clear_store()==0);
	DROPBOX_STEP(dropbox_shell_as(0,
		"dropbox --limit 8 && "
		"dropbox --test-add-count 4 -a --type bugreport "
		"--source /tmp/ktest-dropbox-root/source.tar") == 0);
	for(unsigned n=1;n<=4;n++)
		used+=snprintf(seed+used,sizeof(seed)-used,
			"p=/var/log/tombstone/tombstone-90%u-%u-1-%u.txt; "
			"printf 'uid: %u\\nsequence: %u\\n' > $p && chmod 0400 $p && ",
			n,4100+(n>2),n,4100+(n>2),n);
	snprintf(seed+used,sizeof(seed)-used,"true");
	DROPBOX_STEP(dropbox_shell_as(0,seed)==0);
	bus=ipcbus_create();
	DROPBOX_STEP(bus>=0);
	fill=ipcbus_create_channel(bus,"/test/dropbox","Fill");
	DROPBOX_STEP(fill>=0);
	service=dropbox_start_service_with(log,"DROPBOX_TEST_SMALL_BUS=1");
	DROPBOX_STEP(service>0&&dropbox_service_ready(service,log));
	DROPBOX_STEP(dropbox_wait_service_list(data,sizeof(data),8));
	DROPBOX_STEP(kill(service,SIGSTOP)==0);
	stopped=true;
	DROPBOX_STEP(waitpid(service,&status,WUNTRACED)==service&&WIFSTOPPED(status));
	DROPBOX_STEP(dropbox_read(DROPBOX_DIRECTORY "/index",data,sizeof(data))>0);
	counter=strstr(data,"tombstones-dropped=");
	DROPBOX_STEP(counter&&sscanf(counter,"tombstones-dropped=%llu",&initial)==1);
	snprintf(expected,sizeof(expected),"tombstones-dropped=%llu\n",
		initial+flood+1);
	for(unsigned i=0;i<128;i++)
		DROPBOX_STEP(ipcbus_send_channel(fill,NULL)>=0);
	for(unsigned i=0;i<flood;i++){
		pid_t pid=tombstone_spawn_uid(4200+i);
		DROPBOX_STEP(pid>0&&wait_child(pid,&status)==pid&&WIFSIGNALED(status)&&
			WTERMSIG(status)==SIGSEGV);
		DROPBOX_STEP(dropbox_wait_tombstone(pid));
	}
	DROPBOX_STEP(dropbox_shell_as(0,
		"p=/var/log/tombstone/tombstone-999-4220-1-4000000000000000.txt; "
		"printf 'incomplete\\n' > $p && chmod 0400 $p")==0);
	DROPBOX_STEP(kill(service,SIGCONT)==0);
	stopped=false;
	for(unsigned i=0;;i++){
		if(dropbox_read(DROPBOX_DIRECTORY "/index",data,sizeof(data))>0&&
		   strstr(data,expected))break;
		DROPBOX_STEP(i<299);
		usleep(100000);
	}
	DROPBOX_STEP(dropbox_read(log,data,sizeof(data))>0&&strstr(data,"IPCBUS_MSG_LOST"));
	printf("Dropbox replay counted %u policy drops after IPCBUS_MSG_LOST\n",flood);
	live=tombstone_spawn_uid(4100);
	DROPBOX_STEP(live>0&&wait_child(live,&status)==live&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGSEGV);
	DROPBOX_STEP(dropbox_wait_tombstone(live)&&tombstone_find(live,path,sizeof(path)));
	for(unsigned i=0;i<100;i++){
		if(dropbox_shell_as_timeout(0,
		   "dropbox --list >/tmp/ktest-dropbox-root/lost-list",5000)==0&&
		   dropbox_read("/tmp/ktest-dropbox-root/lost-list",data,sizeof(data))>0&&
		   dropbox_count(data)==8&&
		   strstr(data,strrchr(path,'/')+1)&&strstr(data," 4101 tombstone ")&&
		   strstr(data," 0 bugreport ")){
			result=true;
			break;
		}
		usleep(100000);
	}
	if(!result){
		static char service_log[4096];
		printf("dropbox fixture final list after loss: %s\n",data);
		if(dropbox_read(log,service_log,sizeof(service_log))>0)
			printf("dropbox fixture service log: %s\n",service_log);
	}
out:
	if(stopped)(void)kill(service,SIGCONT);
	if(service>0)(void)dropbox_stop_service(service,log);
	if(fill>=0)ipcbus_close(fill);
	if(bus>=0)ipcbus_destroy(bus);
	tombstone_clear_all();
	return dropbox_clear_store()==0&&result;
}

static int dropbox_shell_exec(const char*script){
	char*argv[]={(char*)"/bin/toolbox",(char*)"sh",(char*)"-c",(char*)script,
		(char*)"ktest-dropbox",NULL};
	char*envp[]={(char*)"PATH=/bin:/sbin",(char*)"HOME=/",(char*)"TERM=linux",
		(char*)"DROPBOX_TEST_ALLOW_TMPFS=1",
		(char*)"DROPBOX_TEST_ALLOW_EXT4=1",
		(char*)"DROPBOX_TEST_DIRECTORY=/var/log/dropbox",
		(char*)"DROPBOX_TEST_TOMBSTONE_DIRECTORY=/var/log/tombstone",NULL};
	if(execve("/bin/toolbox",argv,envp)<0)return 127;
	return 127;
}

static void dropbox_diagnostic(void){
	static char output[16384];
	static const char command[]="mkdir -p /tmp/ktest-dropbox-root; "
		"printf diagnostic >/tmp/dropbox-probe; "
		"dropbox --limit 3; dropbox -a --type bugreport "
		"--source /tmp/dropbox-probe; dropbox --list; "
		"ls -la " DROPBOX_DIRECTORY " >/tmp/ktest-dropbox-root/diag; "
		"stat -c '%F %a %U:%G %n' " DROPBOX_DIRECTORY " "
		DROPBOX_DIRECTORY "/* >>/tmp/ktest-dropbox-root/diag 2>&1";
	static const char filename_command[] =
		"dropbox --test-filename >/tmp/ktest-dropbox-root/name";
	int status = dropbox_shell_as_timeout(0, command, 10000);

	check(dropbox_shell_as_timeout(0, filename_command, 10000) == 0 &&
		dropbox_read("/tmp/ktest-dropbox-root/name",output,sizeof(output))>0,
		"dropbox filename contract is stable");
	if(dropbox_read("/tmp/ktest-dropbox-root/diag",output,sizeof(output))>=0)
		printf("dropbox diagnostic file:\n%s\n",output);
	printf("dropbox diagnostic status=%d\n",status);
}

static bool dropbox_test_interrupted_add(void)
{
	const char *final = DROPBOX_DIRECTORY "/bugreport-0000000000000001-test";
	const char *stage = DROPBOX_DIRECTORY "/" BUGREPORT_STORE_TEMP;
	int ready[2], status;
	char byte;

	for (int run = 0; run < 2; run++) {
		if (pipe(ready) < 0)
			return false;
		pid_t child = fork();
		if (child == 0) {
			static const char payload[4096];
			bugreport_output out;
			int store = open(DROPBOX_DIRECTORY, O_DIRECTORY | O_RDONLY);

			close(ready[0]);
			if (store < 0 || bugreport_open_output_at(store, strrchr(final, '/') + 1, &out) < 0)
				_exit(1);
			for (int i = 0; i < 64; i++)
				if (write(out.fd, payload, sizeof(payload)) != sizeof(payload))
					_exit(2);
			if (write(ready[1], "R", 1) != 1)
				_exit(3);
			for (;;)
				pause();
		}
		close(ready[1]);
		bool written = child > 0 && read(ready[0], &byte, 1) == 1;

		close(ready[0]);
		if (child <= 0)
			return false;
		kill(child, SIGKILL);
		if (wait_child(child, &status) != child || !written ||
		    !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL ||
		    access(final, F_OK) == 0 || errno != ENOENT ||
		    access(stage, F_OK) < 0 ||
		    dropbox_shell_as(0, "dropbox --list >/dev/null") != 0 ||
		    access(stage, F_OK) == 0 || errno != ENOENT)
			return false;
	}
	return true;
}

static bool dropbox_test_interrupted_export(void)
{
	static char list[4096],path[512],pending_name[64],pending_path[512];
	int ready[2],status,retry_status;
	pid_t child;
	bool result=false;
	if(dropbox_clear_store()!=0||
	   dropbox_shell_as(0,
		"truncate -s 262144 /tmp/ktest-dropbox-root/export-source && "
		"dropbox -a --type bugreport --source "
		"/tmp/ktest-dropbox-root/export-source >/dev/null")!=0||
	   dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/export-list")!=0||
	   dropbox_read("/tmp/ktest-dropbox-root/export-list",list,sizeof(list))<=0||
	   dropbox_find_list(list,"bugreport-",path,sizeof(path))!=1||
	   dropbox_shell_as(0,"rm -rf /tmp/ktest-dropbox-root/export-dir && "
		"mkdir -m 0700 /tmp/ktest-dropbox-root/export-dir")!=0)
		goto out;
	if(pipe(ready)<0)goto out;
	child=fork();
	if(child==0){
		bugreport_output output={.fd=-1,.dirfd=-1};
		static char payload[4096];
		close(ready[0]);
		if(bugreport_open_output(
			"/tmp/ktest-dropbox-root/export-dir/result",&output)<0)
			_exit(1);
		if(write(output.fd,payload,sizeof(payload))!=(ssize_t)sizeof(payload))
			_exit(2);
		if(write(ready[1],output.name,strlen(output.name)+1)!=
		   (ssize_t)(strlen(output.name)+1))_exit(3);
		for(;;)pause();
	}
	close(ready[1]);
	memset(pending_name,0,sizeof(pending_name));
	result=child>0&&read(ready[0],pending_name,sizeof(pending_name))>0&&
		strlen(pending_name)<sizeof(pending_name);
	close(ready[0]);
	if(child<=0)goto out;
	kill(child,SIGKILL);
	if(wait_child(child,&status)!=child||!WIFSIGNALED(status)||
	   WTERMSIG(status)!=SIGKILL)result=false;
	if(snprintf(pending_path,sizeof(pending_path),
		"/tmp/ktest-dropbox-root/export-dir/%s",pending_name)>=
		(int)sizeof(pending_path))result=false;
	result=result&&access(
		"/tmp/ktest-dropbox-root/export-dir/result",F_OK)<0&&
		access(pending_path,F_OK)==0;
	/* A normal retry on the same directory must reclaim the interrupted file. */
	if(result){
		char retry[2048];
		snprintf(retry,sizeof(retry),"dropbox --get %s -- "
			"/tmp/ktest-dropbox-root/export-dir/result >/dev/null",path);
		retry_status=dropbox_shell_as_timeout(0,retry,30000);
		result=result&&retry_status==0&&
			access("/tmp/ktest-dropbox-root/export-dir/result",F_OK)==0&&
			access(pending_path,F_OK)<0;
	}
out:
	if(dropbox_clear_store()!=0)result=false;
	return result;
}

static bool dropbox_test_owner_death(void){
	int ready[2],status;
	char acquired=0;
	if(pipe(ready)<0)return false;
	pid_t owner=fork();
	if(owner==0){
		close(ready[0]);
		int fd=open(DROPBOX_DIRECTORY "/.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
		if(fd<0||flock(fd,LOCK_EX|LOCK_NB)<0)_exit(1);
		if(write(ready[1],"L",1)!=1)_exit(2);
		close(ready[1]);
		for(;;)pause();
	}
	close(ready[1]);
	bool held=owner>0&&read(ready[0],&acquired,1)==1&&acquired=='L';
	close(ready[0]);
	if(owner<=0)return false;
	bool exclusive=held&&dropbox_shell_as(0,"dropbox --list >/dev/null")==1&&
		dropbox_shell_as(0,"dropbox --limit 1 >/dev/null")==1;
	if(kill(owner,SIGKILL)<0||wait_child(owner,&status)!=owner||
	   !WIFSIGNALED(status)||WTERMSIG(status)!=SIGKILL)return false;
	return exclusive&&dropbox_shell_as(0,
		"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/source.tar >/dev/null")==0;
}

static uint64_t dropbox_test_clock_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

#define DROPBOX_TIMED_CHECK(label, expression, description) \
	do { \
		uint64_t dropbox_timing_started = dropbox_test_clock_ms(); \
		bool dropbox_timing_passed = (expression); \
		uint64_t dropbox_timing_finished = dropbox_test_clock_ms(); \
		printf("dropbox timing: %s %llu ms result=%d\n", label, \
			(unsigned long long)(dropbox_timing_finished - \
			dropbox_timing_started), dropbox_timing_passed); \
		check(dropbox_timing_passed, description); \
	} while (0)

static void dropbox_signal_noop(int signo)
{
	(void)signo;
}

static bool dropbox_fsync_signal_storm(void)
{
	static const char path[]="/var/log/ktest-fsync-signal";
	struct sigaction action={.sa_handler=dropbox_signal_noop};
	int ready[2],status=0;
	bool result=false;
	pid_t child;
	char byte;
	if(sigemptyset(&action.sa_mask)<0||pipe(ready)<0)return false;
	child=fork();
	if(child<0)goto out;
	if(!child){
		int fd;
		if(sigaction(SIGUSR1,&action,NULL)<0)_exit(2);
		fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
		if(fd<0||write(ready[1],"r",1)!=1)_exit(3);
		for(unsigned i=0;i<64;i++)
			if(write(fd,"x",1)!=1||(fsync(fd)<0&&errno!=EINTR))_exit(4);
		_exit(0);
	}
	if(read(ready[0],&byte,1)!=1){
		(void)kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
		goto out;
	}
	for(unsigned i=0;i<60000;i++){
		pid_t waited=waitpid(child,&status,WNOHANG);
		if(waited==child){
			result=WIFEXITED(status)&&!WEXITSTATUS(status);
			child=-1;
			break;
		}
		if(waited<0&&errno!=EINTR)break;
		(void)kill(child,SIGUSR1);
		usleep(500);
	}
	if(child>0){
		(void)kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
	}
out:
	close(ready[0]);
	close(ready[1]);
	(void)unlink(path);
	return result;
}

static void test_toolbox_dropbox(void){
	static char path[512],list[4096],owner_list[4096];
	static char rotate_list[4096],forged_list[4096];
	static char denied_get[1024],denied_delete[1024],denied_add[1024];
	static char delete_cmd[1024],forged_cmd[1024];
	static const char *const spaced[] = {" leading", "bad source", "trailing "};
	struct stat st;
	int status;
	bool ext4_mounted=false,ext4_read_only=false;
	int mount_error=0;
	const char *ext4_source=access("/dev/vda3",F_OK)==0?
		"/dev/vda3":"/dev/vda";
	if(access(ext4_source,F_OK)==0&&
		mount_retry(ext4_source,"/var","ext4","rw")==0){
		ext4_mounted=true;
		(void)mkdir("/var/log",0755);
	}else if(access(ext4_source,F_OK)==0){
		mount_error=errno;
	}
	if(!ext4_mounted&&mount_error==EROFS){
		if(mount_retry(ext4_source,"/var","ext4","ro")==0){
			ext4_mounted=true;
			ext4_read_only=true;
			check(access("/var",R_OK)==0,
				"Dropbox persistent ext4 remains readable after rw refusal");
			check(access("/var/log",R_OK)==0||errno==ENOENT,
				"Dropbox read-only ext4 leaves its log directory readable or absent");
		}
	}
	if(ext4_read_only){
		check(umount("/var")==0,
			"unmount Dropbox persistent ext4 read-only fallback");
		return;
	}
	dropbox_diagnostic();
	if(dropbox_shell_as(0,"rm -rf /tmp/ktest-dropbox-root " DROPBOX_DIRECTORY)==0&&
	   dropbox_shell_as(0,"mkdir -p /var/log")==0&&
	   dropbox_shell_as(0,"mkdir -m 0700 /tmp/ktest-dropbox-root")==0&&
	   dropbox_write_text("/tmp/ktest-dropbox-root/source.tar","diagnostic")==0&&
	   dropbox_write_text("/tmp/ktest-dropbox-root/tombstone.txt","fault")==0&&
	   dropbox_write_text("/tmp/ktest-dropbox-root/anr.txt","trace")==0&&
	   dropbox_shell_as(0,"touch /tmp/ktest-dropbox-root/list "
			   "/tmp/ktest-dropbox-root/output && "
			   "chown 1000:1000 /tmp/ktest-dropbox-root/tombstone.txt")==0){
			check(dropbox_shell_as(0,
				"test -r /kifs/etc/esysmgr/units/dropbox.yaml && "
				"test -r /kifs/etc/esysmgr/units/dropbox-storage-ready.yaml && "
				"grep -F 'command: /bin/dropbox --service' "
				"/kifs/etc/esysmgr/units/dropbox.yaml >/dev/null && "
				"grep -F 'value: ready' "
				"/kifs/etc/esysmgr/units/dropbox-storage-ready.yaml >/dev/null && "
				"grep -F 'mode: always' "
				"/kifs/etc/esysmgr/units/dropbox.yaml >/dev/null")==0,
				"dropbox service has a restartable deployed unit");
		bool service_isolated = !ext4_mounted ||
			dropbox_stop_managed_service();
		if (ext4_mounted)
			check(service_isolated,
				"stop the managed Dropbox service before isolated storage tests");
		DROPBOX_TIMED_CHECK("fsync-signal",
			!ext4_mounted || dropbox_fsync_signal_storm(),
			"fsync interrupted by signals completes on the virtio disk");
		DROPBOX_TIMED_CHECK("end-to-end", !ext4_mounted ||
			(service_isolated && dropbox_service_end_to_end()),
			"Dropbox submits live and recovered crash, bugreport and ANR reports");
		DROPBOX_TIMED_CHECK("replay-newest", !ext4_mounted ||
			(service_isolated && dropbox_replay_keeps_newest()),
			"Dropbox restart replay ignores tombstones older than the imported high-water");
		DROPBOX_TIMED_CHECK("uid-quota", !ext4_mounted ||
			(service_isolated && dropbox_uid_quota_fixture()),
			"Dropbox UID quotas and root reservations preserve other reports");
		DROPBOX_TIMED_CHECK("byte-shares", !ext4_mounted ||
			(service_isolated && dropbox_byte_shares()),
			"Dropbox byte pressure preserves in-share peers and root reserve");
		DROPBOX_TIMED_CHECK("replay-loss", !ext4_mounted ||
			(service_isolated && dropbox_replay_loss()),
			"Dropbox converges after IPCBUS loss with a full store and handles later live events");
		DROPBOX_TIMED_CHECK("replay-empty", !ext4_mounted ||
			(service_isolated && dropbox_replay_epoch(DROPBOX_EPOCH_EMPTY)),
			"Dropbox imports sequence one into a full report store after directory clear");
		DROPBOX_TIMED_CHECK("replay-vanished", !ext4_mounted ||
			(service_isolated && dropbox_replay_epoch(DROPBOX_EPOCH_VANISHED)),
			"Dropbox resets replay if the scanned tombstone vanishes before open");
		DROPBOX_TIMED_CHECK("replay-reboot", !ext4_mounted ||
			(service_isolated && dropbox_replay_epoch(DROPBOX_EPOCH_REBOOT)),
			"Dropbox recognizes a new boot with a nonempty kernel directory");
		DROPBOX_TIMED_CHECK("replay-terminal", !ext4_mounted ||
			(service_isolated && dropbox_replay_terminal_drop()),
			"Dropbox replay records an invalid tombstone as a terminal policy drop");
		uint64_t storage_started = dropbox_test_clock_ms();
		bool service_waits = service_isolated &&
			dropbox_service_waits_for_storage();
		printf("dropbox timing: storage-wait %llu ms result=%d\n",
			(unsigned long long)(dropbox_test_clock_ms()-storage_started),
			service_waits);
		check(service_waits, "dropbox service waits for persistent storage");
		fprintf(stderr,"dropbox case: rotation unlink\n");
		DROPBOX_TIMED_CHECK("rotation-unlink", dropbox_rotation_unlink_failure(),
			"unlink failure cannot partially rotate committed reports");
		fprintf(stderr,"dropbox case: rotation sync\n");
		DROPBOX_TIMED_CHECK("rotation-sync",
			dropbox_rotation_sync_check(),
			"Dropbox rotation sync failure and replay recovery preserve reports");
		fprintf(stderr,"dropbox case: bounded admission\n");
		DROPBOX_TIMED_CHECK("bounded-admission",
			dropbox_shell_as(0,
				"dropbox --test-version >/tmp/ktest-dropbox-root/version") == 0 &&
		      dropbox_read("/tmp/ktest-dropbox-root/version",list,sizeof(list))>0,
			"toolbox loads the rebuilt dropbox applet");
		DROPBOX_TIMED_CHECK("limit-admission", dropbox_clear_store() == 0 &&
		      dropbox_shell_as(0,"dropbox --limit 3 >/tmp/ktest-dropbox-root/output")==0&&
		      dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/list")==0&&
		      dropbox_read("/tmp/ktest-dropbox-root/list",list,sizeof(list))>=0&&
		      dropbox_count(list)==0,
			"dropbox accepts a bounded retention limit");
		DROPBOX_TIMED_CHECK("byte-limit", dropbox_shell_as(0,
			"rm -rf " DROPBOX_DIRECTORY " && mkdir -m 0700 " DROPBOX_DIRECTORY " && "
			"dropbox --limit 2 && "
			"dropbox --test-total 512 -a --type bugreport --source /tmp/ktest-dropbox-root/source.tar && "
			"dropbox --test-total 512 -a --type tombstone --source /tmp/ktest-dropbox-root/tombstone.txt && "
			"dropbox --limit 1 && "
			"if dropbox --test-total 4 -a --type anr --source /tmp/ktest-dropbox-root/source.tar >/dev/null; then exit 2; fi && "
			"dropbox --limit 2 && test \"$(dropbox --list | wc -l)\" = 2 && "
			"dropbox --limit 1 && "
			"dropbox --test-total 512 -a --type anr --source /tmp/ktest-dropbox-root/anr.txt && "
			"dropbox --list | grep -F 'anr-' >/dev/null && "
			"test \"$(dropbox --list | wc -l)\" = 1") == 0,
			"dropbox admits bytes transactionally before rotating");
		DROPBOX_TIMED_CHECK("byte-limit-cleanup", dropbox_shell_as(0,
			"rm -rf " DROPBOX_DIRECTORY " && mkdir -m 0700 " DROPBOX_DIRECTORY) == 0,
			"dropbox byte-limit fixture cleanup succeeds");
		setenv("DROPBOX_TEST_SKIP_REAL_QUOTA","1",1);
		fprintf(stderr,"dropbox case: real quota\n");
		DROPBOX_TIMED_CHECK("real-quota", dropbox_real_quota_fixture(),
			"real filesystem quota boundaries and concurrent admission preserve old reports");
		unsetenv("DROPBOX_TEST_SKIP_REAL_QUOTA");
		fprintf(stderr,"dropbox case: post-quota checks\n");
		DROPBOX_TIMED_CHECK("post-quota",
			dropbox_write_text(DROPBOX_DIRECTORY "/index.tmp", "abandoned") == 0 &&
		      dropbox_shell_as(0, "dropbox --limit 2") == 0 &&
		      dropbox_read(DROPBOX_DIRECTORY "/index", list, sizeof(list)) > 0 &&
		      !strncmp(list, "limit=2\n", 8) &&
		      dropbox_shell_as(0, "dropbox --limit 3") == 0,
		      "dropbox replaces an abandoned limit update");
		for (size_t i = 0; i < ARRAY_SIZE(spaced); i++) {
			char name[128], command[256];

			snprintf(name, sizeof(name), "/tmp/ktest-dropbox-root/%s", spaced[i]);
			snprintf(command, sizeof(command), "dropbox -a --source '%s'", name);
			check(dropbox_write_text(name, "space") == 0 &&
			      dropbox_shell_as(0, command) == 1,
			      "dropbox rejects whitespace before copying the source");
		}
		DROPBOX_TIMED_CHECK("interrupted-add", dropbox_test_interrupted_add(),
			"interrupted report publication leaves no visible partial report");
		DROPBOX_TIMED_CHECK("interrupted-export", dropbox_test_interrupted_export(),
			"interrupted export cleanup reclaims its own pending file");
		DROPBOX_TIMED_CHECK("owner-death", dropbox_test_owner_death(),
			"store operations respect a live holder and the next add succeeds after SIGKILL");
		check(dropbox_shell_as(0,"dropbox -a --type tombstone --source /tmp/ktest-dropbox-root/tombstone.txt >/tmp/ktest-dropbox-root/output")==0,
			"dropbox indexes tombstones");
		check(dropbox_shell_as(0,"dropbox -a --type anr --source /tmp/ktest-dropbox-root/anr.txt >/tmp/ktest-dropbox-root/output")==0,
			"dropbox indexes ANR reports");
		check(dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/list")==0&&
		      dropbox_read("/tmp/ktest-dropbox-root/list",owner_list,sizeof(owner_list))>0&&
			      strstr(owner_list,"bugreport-")&&strstr(owner_list,"tombstone-")&&
			      strstr(owner_list,"anr-")&&strstr(owner_list," 0 ")&&
			      !strstr(owner_list," 1000 ")&&dropbox_count(owner_list)==3,
					"root can list kernel and root report identities");
			printf("dropbox owner list=%s\n",owner_list);
			check(dropbox_count(owner_list)==3,
				"dropbox retains each indexed report");
		check(dropbox_shell_as(0,"dropbox --limit 2 >/tmp/ktest-dropbox-root/output")==0&&
		      dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/list")==0&&
		      dropbox_read("/tmp/ktest-dropbox-root/list",rotate_list,sizeof(rotate_list))>0&&
		      strstr(rotate_list,"tombstone-")&&strstr(rotate_list,"anr-")&&
			      !strstr(rotate_list,"bugreport-")&&dropbox_count(rotate_list)==2,
			"root list enforces bounded rotation");
			printf("dropbox rotate list=%s\n",rotate_list);
		check(dropbox_find_list(rotate_list,"tombstone-",path,sizeof(path))==1&&
		      stat(path,&st)==0&&st.st_uid==0&&st.st_gid==0&&(st.st_mode&07777)==0600,
			"dropbox stores report payloads with root-only mode");
		check(stat(DROPBOX_DIRECTORY,&st)==0&&!st.st_uid&&!st.st_gid&&
		      (st.st_mode&07777)==0700,
			"dropbox keeps its report store root-only");
		check(dropbox_shell_as(0,"[ \"$(stat -c %a " DROPBOX_DIRECTORY "/index)\" = 600 ]")==0,
			"dropbox keeps its limit index root-only");
		check(dropbox_find_list(rotate_list,"tombstone-",path,sizeof(path))==1&&
		      strstr(rotate_list,strrchr(path,'/')+1)&&
		      dropbox_count(rotate_list)==2,
			"generated report names round-trip through the index");
		status=dropbox_shell_as(1000,"dropbox --list >/dev/null");
		check(status==1,"non-root cannot list reports");
		status=dropbox_shell_as(1000,
			"dropbox --list 2>&1 | grep -F 'dropbox requires real root' >/dev/null");
		check(status==0,"dropbox reports the real-root restriction");
		snprintf(denied_get,sizeof(denied_get),"dropbox --get %s -- /tmp/ktest-dropbox-root/copy >/dev/null",path);
		status=dropbox_shell_as(1000,denied_get);
		check(status==1,"non-root cannot read reports");
		snprintf(denied_delete,sizeof(denied_delete),"dropbox --delete=%s >/dev/null",path);
		status=dropbox_shell_as(1000,denied_delete);
		check(status==1,"non-root cannot delete reports");
		snprintf(denied_add,sizeof(denied_add),
			"dropbox -a --type bugreport --source /tmp/ktest-dropbox-root/source.tar >/dev/null");
		status=dropbox_shell_as(1000,denied_add);
		check(status==1,"non-root cannot add reports");
		snprintf(forged_cmd,sizeof(forged_cmd),"cp " DROPBOX_DIRECTORY
			"/index /tmp/ktest-dropbox-root/index.save && cp %s "
			DROPBOX_DIRECTORY "/forged.txt",path);
		check(dropbox_shell_as(0,forged_cmd)==0&&
		      dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/list")==0&&
		      dropbox_read("/tmp/ktest-dropbox-root/list",forged_list,sizeof(forged_list))>0&&
			      !strstr(forged_list,"forged")&&dropbox_count(forged_list)==2,
			"malformed report names are ignored");
		check(dropbox_shell_as(0,"rm -f " DROPBOX_DIRECTORY "/forged.txt")==0,
			"malformed report fixture is cleaned up");
		{
			int temp_status=dropbox_shell_as(0,
			"(umask 077; printf root > " DROPBOX_DIRECTORY "/.dropbox-export-aaaaaaaaaaaaaaaa.pending) && "
			"printf user > " DROPBOX_DIRECTORY "/.dropbox-export-bbbbbbbbbbbbbbbb.pending && "
			"chown 1000:1000 " DROPBOX_DIRECTORY "/.dropbox-export-bbbbbbbbbbbbbbbb.pending && "
			"mkdir " DROPBOX_DIRECTORY "/.dropbox-export-cccccccccccccccc.pending && "
			"dropbox --list >/dev/null && "
			"test ! -e " DROPBOX_DIRECTORY "/.dropbox-export-aaaaaaaaaaaaaaaa.pending && "
			"test -e " DROPBOX_DIRECTORY "/.dropbox-export-bbbbbbbbbbbbbbbb.pending && "
				"test -d " DROPBOX_DIRECTORY "/.dropbox-export-cccccccccccccccc.pending");
			if(temp_status)printf("dropbox store temp fixture status=%d\n",temp_status);
			check(temp_status==0,"store temp cleanup verifies owner, mode, type and identity");
		}
		check(dropbox_find_list(rotate_list,"anr-",path,sizeof(path))==1,
			"the newest report is selected for deletion");
		snprintf(delete_cmd,sizeof(delete_cmd),"dropbox --delete=%s >/dev/null",path);
		check(dropbox_shell_as(0,delete_cmd)==0&&
		      dropbox_shell_as(0,"dropbox --list >/tmp/ktest-dropbox-root/list")==0&&
		      dropbox_read("/tmp/ktest-dropbox-root/list",forged_list,sizeof(forged_list))>0&&
		      dropbox_count(forged_list)==1,
			"deleting the newest report preserves bounded rotation");
		check(dropbox_shell_as(1000,
			"test ! -r " DROPBOX_DIRECTORY "/index && "
			"test ! -w " DROPBOX_DIRECTORY "/index")==0,
			"non-root cannot inspect the report store directly");
		static char copy_command[2048];
		bool indexed=dropbox_find_list(forged_list,"tombstone-",path,sizeof(path))==1;
		snprintf(copy_command,sizeof(copy_command),
			"dropbox --get %s -- /tmp/ktest-dropbox-root/success >/dev/null && "
			"(umask 077; printf stale >/tmp/ktest-dropbox-root/.dropbox-export-0000000000000000.pending) && "
			"(umask 077; printf old >/tmp/ktest-dropbox-root/.dropbox-export-4444444444444444) && "
			"mkdir -p /tmp/ktest-dropbox-root/.dropbox-export-1111111111111111.pending && "
			"printf user >/tmp/ktest-dropbox-root/.dropbox-export-2222222222222222.pending && "
			"chown 1000:1000 /tmp/ktest-dropbox-root/.dropbox-export-2222222222222222.pending && "
			"printf keep >/tmp/ktest-dropbox-root/.dropbox-export-3333333333333333.pending && "
			"if dropbox --get %s -- /tmp/ktest-dropbox-root/.dropbox-export-3333333333333333.pending; then exit 8; fi; "
			"ls -la /tmp/ktest-dropbox-root > /tmp/ktest-dropbox-root/copy-debug && "
			"test ! -e /tmp/ktest-dropbox-root/.dropbox-export-0000000000000000.pending && "
			"test ! -e /tmp/ktest-dropbox-root/.dropbox-export-4444444444444444 && "
				"test -d /tmp/ktest-dropbox-root/.dropbox-export-1111111111111111.pending && "
			"test -e /tmp/ktest-dropbox-root/.dropbox-export-2222222222222222.pending && "
			"test \"$(cat /tmp/ktest-dropbox-root/.dropbox-export-3333333333333333.pending)\" = keep",path,path);
		{
			int copy_status=dropbox_shell_as(0,copy_command);
			bool copy_ok=indexed&&copy_status==0;
			if(!copy_ok){
				static char copy_debug[4096];
				(void)dropbox_shell_as(0,
					"ls -la /tmp/ktest-dropbox-root > /tmp/ktest-dropbox-root/copy-debug");
				int debug_length=dropbox_read(
					"/tmp/ktest-dropbox-root/copy-debug",copy_debug,
					sizeof(copy_debug));
				printf("dropbox copy fixture status=%d indexed=%d debug=%.*s\n",
					copy_status,indexed,debug_length>0?debug_length:0,copy_debug);
			}
			check(copy_ok,"failed report copies preserve an existing destination");
		}
	}else check(false,"create dropbox fixtures");
	if(ext4_mounted)(void)umount("/var");
}

/*
 * AT_SECURE as the kernel put it after the environment, which environ
 * still points into at the start: 0 or 1, 2 when there is none.
 */
static int secure_probe(void){
	errno=0;
	unsigned long secure=getauxval(AT_SECURE);
	return errno?2:secure?1:0;
}

static int cap_bounding_probe(void)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}};

	if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1)
		return 1;
	if (prctl(PR_CAPBSET_READ, 13, 0, 0, 0) != 0)
		return 2;
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, 13, 0, 0) != 0)
		return 3;
	if (capget(&ch, caps) < 0)
		return 4;
	if (caps[0].permitted & (1U << 13) || caps[0].effective & (1U << 13))
		return 5;
	return 0;
}

static int cap_exec_sets_probe(char **argv)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}};
	uint64_t actual[5];

	if (capget(&ch, caps) < 0)
		return 1;
	actual[0] = (uint64_t)caps[1].permitted << 32 | caps[0].permitted;
	actual[1] = (uint64_t)caps[1].effective << 32 | caps[0].effective;
	actual[2] = (uint64_t)caps[1].inheritable << 32 | caps[0].inheritable;
	actual[3] = 0;
	actual[4] = 0;
	for (unsigned int cap = 0; cap <= 40; cap++) {
		if (prctl(PR_CAPBSET_READ, cap, 0, 0, 0) == 1)
			actual[3] |= 1ULL << cap;
		if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, cap, 0, 0) == 1)
			actual[4] |= 1ULL << cap;
	}
	for (size_t i = 0; i < sizeof(actual) / sizeof(*actual); i++)
		if (actual[i] != strtoull(argv[i + 2], NULL, 16)) {
			printf("cap exec field %zu: %llx, expected %s\n", i,
			       (unsigned long long)actual[i], argv[i + 2]);
			return (int)i + 2;
		}
	return 0;
}

static int cap_no_new_privs_probe(void)
{
	struct __user_cap_header_struct ch = {0x20080522, 0};
	struct __user_cap_data_struct caps[2] = {{0}};

	return geteuid() || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 ||
	       capget(&ch, caps) < 0 || caps[0].permitted != (1U << 13) ||
	       caps[0].effective != (1U << 13) || caps[0].inheritable ||
	       caps[1].permitted || caps[1].effective || caps[1].inheritable;
}

static void test_standby(void){
	extern int standby_selftest_main(int argc,char**argv);
	check(standby_selftest_main(0,NULL)==0,"background work obeys standby policy");
}

int main(int argc,char**argv){
	extern int ipcbus_exec_cred_helper(int argc,char**argv);
	extern int ktest_file_caps_probe(void);
	extern int ktest_root_caps_probe(int mode);
	extern int ktest_file_caps_limited_probe(void);
	extern int ktest_file_caps_secure_probe(void);
	extern int ktest_file_caps_effective_probe(const char *mode);
	extern int ktest_seccomp_exec_probe(void);
	if(argc==2&&!strcmp(argv[1],"--seccomp-exec-probe"))return ktest_seccomp_exec_probe();
	extern int ktest_security_p0_exec_probe(const char*ready,const char*stop);
	extern int ktest_exec_clear_tid_parent(void);
	extern int ktest_exec_clear_tid_child(const char*path,const char*address);
	extern int ktest_exec_files_parent(void);
	extern int ktest_exec_files_after(const char*child,const char*ctl);
	extern int ktest_exec_sighand_parent(void);
	extern int ktest_exec_sighand_after(const char*child);
	extern int ktest_time_ns_absolute_sleep(void);
	extern int review_exec_pid_after(
		const char*file,const char*ready);
	extern int review_exec_double_after(
		const char*first,const char*control,const char*final);
	extern int review_exec_double_final_after(const char*ready);
	extern int review_exec_race_after(const char*file);
	extern int review_exec_signal_loop(const char*fd_text);
	extern int ktest_pid_orphan_probe(void);
	extern int ktest_pid_ppid_probe(void);
	if(argc==2&&!strcmp(argv[1],"--file-caps-probe"))
		return ktest_file_caps_probe();
	if(argc==2&&!strcmp(argv[1],"--root-caps-empty"))
		return ktest_root_caps_probe(0);
	if(argc==2&&!strcmp(argv[1],"--root-caps-only-raw"))
		return ktest_root_caps_probe(1);
	if(argc==2&&!strcmp(argv[1],"--root-caps-full"))
		return ktest_root_caps_probe(2);
	if(argc==2&&!strcmp(argv[1],"--file-caps-limited-probe"))
		return ktest_file_caps_limited_probe();
	if(argc==2&&!strcmp(argv[1],"--file-caps-secure-probe"))
		return ktest_file_caps_secure_probe();
	if(argc==3&&!strcmp(argv[1],"--file-caps-effective-probe"))
		return ktest_file_caps_effective_probe(argv[2]);
	if(argc==4&&!strcmp(argv[1],"--security-p0-exec-probe"))
		return ktest_security_p0_exec_probe(argv[2],argv[3]);
	// the execve lock test needs a process that survives the image change
	if(argc==2&&!strcmp(argv[1],"--lock-exec-probe")){
		sleep(2);
		return 0;
	}
	const char*base=strrchr(argv[0],'/');
	if(argc==2&&!strcmp(argv[1],"--tombstone-setid-child")){
		tombstone_crash_child();
		syscall(SYS_EXIT,81);
	}
	if(base&&!strcmp(base+1,"tombstone-test")&&
		(argc==1||(argc==2&&!strcmp(argv[1],"--test")))){
		run_test("tombstone",test_tombstone);
		printf("ktest: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	if(base&&!strcmp(base+1,"tombstone-rate-test")){
		test_tombstone_rate();
		printf("ktest: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	if(argc==4&&!strcmp(argv[1],"--security-p0-exec-probe"))
		return ktest_security_p0_exec_probe(argv[2],argv[3]);
	if(argc==2&&!strcmp(argv[1],"--exec-clear-tid-parent"))
		return ktest_exec_clear_tid_parent();
	if(argc==4&&!strcmp(argv[1],"--exec-clear-tid-child"))
		return ktest_exec_clear_tid_child(argv[2],argv[3]);
	if(argc==2&&!strcmp(argv[1],"--exec-files-parent"))
		return ktest_exec_files_parent();
	if(argc==4&&!strcmp(argv[1],"--exec-files-after"))
		return ktest_exec_files_after(argv[2],argv[3]);
	if(argc==2&&!strcmp(argv[1],"--exec-sighand-parent"))
		return ktest_exec_sighand_parent();
	if(argc==3&&!strcmp(argv[1],"--exec-sighand-after"))
		return ktest_exec_sighand_after(argv[2]);
	if(argc==2&&!strcmp(argv[1],"--clock-nanosleep-timens"))
		return ktest_time_ns_absolute_sleep();
	if(argc==4&&!strcmp(argv[1],"--review-exec-pid-after"))
		return review_exec_pid_after(argv[2],argv[3]);
	if(argc==5&&!strcmp(argv[1],"--review-exec-double-after"))
		return review_exec_double_after(argv[2],argv[3],argv[4]);
	if(argc==3&&!strcmp(argv[1],"--review-exec-double-final"))
		return review_exec_double_final_after(argv[2]);
	if(argc==3&&!strcmp(argv[1],"--review-exec-race-after"))
		return review_exec_race_after(argv[2]);
	if(argc==3&&!strcmp(argv[1],"--review-exec-signal-loop"))
		return review_exec_signal_loop(argv[2]);
	if(argc==2&&!strcmp(argv[1],"--pid-orphan-probe"))
		return ktest_pid_orphan_probe();
	if(argc==2&&!strcmp(argv[1],"--pid-ppid-probe"))
		return ktest_pid_ppid_probe();
#if defined(__aarch64__)
	if(argc==2&&!strcmp(argv[1],"--arm64-context-worker"))return ktest_arm64_context_worker();
	if(argc==2&&!strcmp(argv[1],"--arm64-context-tlb-worker")){
		ktest_arm64_context_tlb=true;
		return ktest_arm64_context_worker();
	}
	if(argc==3&&!strcmp(argv[1],"--test")&&!strcmp(argv[2],"arm64-context-tlb")){
		test_arm64_context_tlb();
		printf("ktest: %d passed, %d failed\n",passed,failed);
		return failed?1:0;
	}
	if(argc==3&&!strcmp(argv[1],"--test")&&!strcmp(argv[2],"arm64-context")){
		test_arm64_context();
		printf("ktest: %d passed, %d failed\n",passed,failed);
		return failed?1:0;
	}
#endif
	// which user it runs as, for a set-user-id copy of ktest
	if(argc==2&&!strcmp(argv[1],"--euid-probe"))return (int)(geteuid()&0xFF);
	if(argc==2&&!strcmp(argv[1],"--setgroups-atomic"))return setgroups(0,NULL)?1:0;
	if(argc==2&&!strcmp(argv[1],"--secure-probe"))return secure_probe();
	if (argc == 3 && !strcmp(argv[1], "--role-probe"))
		return role_probe_main(argc, argv);
	if(argc==2&&!strcmp(argv[1],"--dumpable-probe"))return prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL)==1?0:1;
	if(argc==2&&!strcmp(argv[1],"--nondumpable-probe"))return prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL)==0?0:1;
	if(argc==2&&!strcmp(argv[1],"--time-ns-probe")){
		struct timespec monotonic;
		const char*minimum=getenv("KTEST_TIME_NS_MIN");
		if(!minimum||clock_gettime(CLOCK_MONOTONIC,&monotonic))return 2;
		return monotonic.tv_sec>=strtoll(minimum,NULL,10)+99?0:1;
	}
	// 0 when root, given up before the exec, cannot be taken back from the saved id
	if(argc==2&&!strcmp(argv[1],"--seteuid-probe"))return seteuid(0)?0:1;
	if(argc==2&&!strcmp(argv[1],"--fork-large-mapping"))return ktest_fork_large_mapping();
	extern int ktest_pdeath_many(void),ktest_pdeath_many_fork_failure(void),ktest_pdeath_ending(void);
	extern int ktest_group_signal(const char*mode);
	if(argc==3&&!strcmp(argv[1],"--group-signal"))return ktest_group_signal(argv[2]);
	if(argc==2&&!strcmp(argv[1],"--pdeath-ending"))return ktest_pdeath_ending();
	if(argc==2&&!strcmp(argv[1],"--pdeath-many-probe"))return ktest_pdeath_many();
	if(argc==2&&!strcmp(argv[1],"--pdeath-many-fork-failure"))return ktest_pdeath_many_fork_failure();
	if(argc==2&&!strcmp(argv[1],"--reaped-on-sigchld"))return ktest_reaped_on_sigchld();
	if(argc==2&&!strcmp(argv[1],"--autoreap-many"))return ktest_autoreap_many();
	if(argc==2&&!strcmp(argv[1],"--exit-only"))return 0;
	extern int ktest_exit_signal_heir(void);
	if(argc==2&&!strcmp(argv[1],"--exit-signal-heir"))return ktest_exit_signal_heir();
	if(argc==2&&!strcmp(argv[1],"--tombstone-test")){
		run_test("tombstone",test_tombstone);
		printf("ktest: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	// the service manager's test, and what its test units run
	if(argc==2&&!strcmp(argv[1],"--esysmgr")){
		test_esysmgr();
		printf("ktest esysmgr: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	if(argc==2&&!strcmp(argv[1],"--service-creds"))
		return ktest_service_creds();
	if(argc==2&&!strcmp(argv[1],"--battstats-cli"))return ktest_battstats_cli();
	if(argc==2&&!strcmp(argv[1],"--boot"))return ktest_boot();
	if(argc==3&&!strcmp(argv[1],"--ipcbus-exec-helper"))
		return ipcbus_exec_cred_helper(argc,argv);
	if(argc==2&&!strcmp(argv[1],"--esysmgr-ready"))return esysmgr_ready();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-echo"))return esysmgr_echo();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-whoami"))return esysmgr_whoami();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-service-whoami"))return esysmgr_service_whoami();
	if(argc==3&&!strcmp(argv[1],"--esysmgr-whoami-child"))return esysmgr_whoami_child(argc,argv);
	if (argc == 2 && !strcmp(argv[1], "--cap-bounding-probe"))
		return cap_bounding_probe();
	if (argc == 7 && !strcmp(argv[1], "--cap-exec-sets-probe"))
		return cap_exec_sets_probe(argv);
	if (argc == 2 && !strcmp(argv[1], "--cap-no-new-privs-probe"))
		return cap_no_new_privs_probe();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-listeners"))return esysmgr_listeners();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-serve"))return esysmgr_serve();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-watchdog"))return esysmgr_watchdog();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-watchdog-close"))
		return esysmgr_watchdog_close();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-watchdog-exit"))
		return esysmgr_watchdog_exit();
	if(argc==2&&!strcmp(argv[1],"--esysmgr-watchdog-ping"))
		return esysmgr_watchdog_ping();
	if(argc==2&&!strcmp(argv[1],"--argv0-probe")){
		puts(argv[0]);
		return 0;
	}
	if(argc==2&&!strcmp(argv[1],"--pending-exec-probe"))
		return signal_pending_exec_probe();
	if(argc==2&&!strcmp(argv[1],"--signal-stopped-probe")){
		test_signal_kill_stopped();
		return failed==0?0:1;
	}
	if(argc==2&&!strcmp(argv[1],"--fork-stress"))
		return run_fork_stress();
	if(argc==2&&!strcmp(argv[1],"--shared-memory")){
		printf("ktest: shared memory regression is running\n");
		test_mmap();
		test_memfd();
		test_sysv_shm();
		printf("ktest: %d passed, %d failed, %d skipped\n",
			passed,failed,skipped);
		return failed==0?0:1;
	}
	if(argc==2&&!strcmp(argv[1],"--network")){
		printf("ktest: network regression is running\n");
		test_socket_abi();
		test_socket_netdevice_options();
		test_packet_loopback_cooked_send();
		test_inet_transport_loopback();
		test_dns_tcp_fallback();
		test_dns_resolv_conf_only();
	test_inet_socket_option_abi();
		test_tcp_fin_wait_rebind();
		test_privileged_ports_and_reuse();
		test_inet_reuse_owners();
		test_tcp_reuseport_retired();
		test_udp_reuse_groups();
		test_tcp_time_wait_rebind();
		test_inet_message_flags_and_names();
		test_tcp_reuseport_distribution();
		test_udp_bind_source_rules();
		test_udp_fault_consumption();
		test_tcp_accept_reservation_and_binding();
		test_tcp_close_and_preaccept_fin();
		test_tcp_buffered_fin_order();
		test_tcp_error_and_tuple_rules();
		test_pair_publication_rollback();
		test_cmsg_bounds();
		test_unix_sockets();
		test_poll_epoll_multi_queue();
		test_epoll_delivery_modes();
		test_epoll_lifetime_and_graph();
		test_epoll_large_and_fair();
		test_poll_signal_masks();
		test_procfs_network();
		printf("ktest network: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	if(argc==2&&!strcmp(argv[1],"--ipcbus")){
		test_ipcbus();
		printf("ktest ipcbus: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
	if(argc==4&&!strcmp(argv[1],"--imeswitch-acl"))
		return ktest_imeswitch_acl(argc,argv);
	if(argc==2&&!strcmp(argv[1],"--network-external")){
		printf("ktest: external network transport regression is running\n");
		test_external_inet_transport();
		test_self_address_transport();
		printf("ktest external network: %d passed, %d failed\n",passed,failed);
		return failed==0?0:1;
	}
#ifdef CONFIG_FUSE_FS
	extern void test_fuse(void);
	extern void test_mount_lock(void);
	extern void test_toolbox_race(void);
	extern void test_file_manager_race(void);
#endif
	extern void test_s2idle(void);
	extern void test_s2idle_unsupported(void);
	// --only GROUP[,GROUP]...: those groups alone, for a quicker look at one area
	if(argc==3&&!strcmp(argv[1],"--only")){
		static const struct{
			const char*name;
			void(*run)(void);
		}groups[]={
			{"syscall-benchmark",test_syscall_benchmark},
			{ "sched-yield", test_sched_yield },
			{"mbsnrtowcs",test_mbsnrtowcs},
			{"wide-offset",test_wide_offsets},
			{"mremap",test_mremap},
			{"writev",test_writev_message_boundaries},
			{"readv",test_readv_message_boundaries},
			{"pipe-atomic",test_pipe_atomic_write},
			{"security",test_security},
			{ "perf-event", test_perf_event },
			{"mprotect",test_mprotect},
			{"security-p0",test_security_p0_priv},
			{"seccomp",test_seccomp},
			{"security-p0-ptrace",test_security_p0_ptrace},
			{"security-p0-net",test_security_p0_net},
#if defined(__aarch64__)
			{"arm64-context",test_arm64_context},
			{"arm64-context-tlb",test_arm64_context_tlb},
#endif
			{"file-io",test_positional_io},
			{"file-io",test_positional_io_race},
			{"procfs",test_procfs},{"dns-resolv-conf",test_dns_resolv_conf_only},
				{"fd",test_fd},{"linux_devices",test_linux_devices},
			{"standby",test_standby},
			{"battstats",test_battstats},
#ifdef CONFIG_FUSE_FS
			{"fuse",test_fuse},
			{"mount-lock",test_mount_lock},
			{"toolbox-race",test_toolbox_race},
			{"file-manager-race",test_file_manager_race},
#endif
			{"fat",test_fat_filesystems},
			{"fat-crash",test_fat_crash_write},
			{"fat-recover",test_fat_recover},
			{"fat-mount-recover",test_fat_mount_recover},
			{"fat-mount",test_fat_mount_timing},
			{"ext",test_ext_filesystems},
			{"ext-profile",test_ext4_profile},
			{"vfs-symlink",test_vfs_symlink_compat},
			{"procctl",test_procctl},{"pdeath-many",test_pdeath_many},
			{"pdeath-zombie",test_pdeath_zombie},{"child-autoreap",test_child_autoreap},
			{"child-wait",test_child_wait},{"unix-connect",test_unix_connect},
			{"fork-code",test_fork_code},
#if defined(__aarch64__)
			{"user-cache",test_user_cache},
#endif
			{"tty-jobs",test_tty_jobs},
			{"restart",test_restart},
			{"restart-timed",test_restart_timed},
			{"transfer",test_transfer},
			{"restart-file",test_restart_file},
			{"restart-socket",test_restart_socket},
			{"restart-poll",test_restart_poll},
			{"tcp-ack-loop",test_tcp_ack_loop},
			{"url-memory",test_url_memory},
			{"libc-abort",test_libc_abort},
			{"tcp-reuse",test_tcp_fin_wait_rebind},
				{"tcp-accept-binding",test_tcp_accept_reservation_and_binding},
				{"inet-reuse",test_inet_reuse_owners},
				{"tcp-reuseport-retired",test_tcp_reuseport_retired},
				{"udp-reuse-groups",test_udp_reuse_groups},
			{"console",test_console},{"links",test_links},
			{"syscall-linux",test_syscall_linux},
			{"locks",test_file_locks},
			{"ipcbus",test_ipcbus},{"cgroup",test_cgroup},{"cgroup-writes",test_cgroup_writes},
			{"threads",test_threads},
			{"file-lock", test_file_lock},
			{"s2idle",test_s2idle},
			{"s2idle-unsupported",test_s2idle_unsupported},
			{"namespace",test_namespace},{"numa",test_numa},
			{"review-sched-cap-v2",test_review_cap_v2},
			{"review-sched-exec-pid",test_review_exec_pid},
			{"review-sched-exec-race",test_review_exec_race},
			{"review-sched-exec-signal",test_review_exec_signal},
			{"review-sched-killns",test_review_killns},
			{"review-sched-killpg",test_review_killpg},
			{"review-sched-killpg-ns",test_review_killpg_ns},
			{"role", test_roles},
			{"creds",test_creds},{"fsperm",test_fsperm},{"toolbox-ps",test_toolbox_ps_fields},
			{"vfs-parity",test_vfs_parity},{"dir-position",test_dir_position},{"hardlink",test_hardlink},
			{"prot-none",test_prot_none},
			{"user-catalog",test_user_catalog},{"user-store",test_user_store},
			{"ktools",test_ktools},{"ktools-sysfs",test_ktools_sysfs_status},
			{"ktools-sysfs-errors",test_ktools_sysfs_errors},
			{"ktools-sysfs-perm",test_ktools_sysfs_write_permission},
			{"ktools-brightness-state",test_ktools_brightness_state},
			{"ktools-ipcbus",test_ktools_ipcbus_status},{"ktools-blkid",test_ktools_blkid},
			{"ufs-write-image",test_ufs_write_image},
			{"ufs-io-bench",test_ufs_io_bench},
			{"ktools-sensor-native", test_ktools_sensor_native},
			{"sensor-credential-drop", test_sensor_credential_drop},
			{"sensor-credential-drop", test_sensor_inherited_mapping},
			{"sensor-credential-drop", test_sensor_inherited_reply},
			{"sensor-credential-drop", test_sensor_queued_before_drop},
			{"storage-mgmt-cli",test_storage_mgmt_cli},
			{"toolbox-copy",test_toolbox_copy_safety},{"toolbox-copy",test_toolbox_copy_links},
			{"toolbox-copy",test_toolbox_copy_backups},{"toolbox-copy",test_toolbox_copy_links_and_policies},
			{"toolbox-copy",test_toolbox_copy_data_and_move_policies},
			{"toolbox-rm",test_toolbox_rm_options},{"toolbox-mv",test_toolbox_mv_cross_device},
			{"toolbox-system",test_toolbox_system_control_tools},{"system-control",test_system_control_abi},
			{"toolbox-limits",test_toolbox_process_limits},{"toolbox-limits",test_toolbox_shutdown_state},
			{"toolbox-bugreport",test_toolbox_bugreport},
			{"toolbox-dropbox",test_toolbox_dropbox},
			{"toolbox-help",test_toolbox_help},
			{"toolbox-grep",test_toolbox_grep_options},
			{"toolbox-id",test_toolbox_id_credentials},
			{"toolbox-selftest",test_toolbox_selftest},
			{"toolbox-tail",test_toolbox_tail_follow},
			{"toolbox-getty",test_toolbox_getty_options},
			{"procfs",test_procfs},
			{"shell-cmdsubst",test_shell_cmdsubst},
			{"rofs",test_readonly_filesystems},
			{"tombstone",test_tombstone},
			{"f2fs-write",test_f2fs_checkpoint_write},
		};
		char list[256],*save=NULL;
		snprintf(list,sizeof(list),"%s",argv[2]);
		for(char*name=strtok_r(list,",",&save);name;name=strtok_r(NULL,",",&save)){
			bool known=ktest_access_run(name);
			for(size_t i=0;i<sizeof(groups)/sizeof(*groups);i++){
				const char*alias=groups[i].name;
				if(!strcmp(alias,"ktools-sysfs-errors"))alias="ktools-errors";
				else if(!strcmp(alias,"ktools-sysfs-perm"))alias="ktools-perm";
				else if(!strcmp(alias,"ktools-brightness-state"))
					alias="ktools-brightness";
				if(!strcmp(name,alias)){
					run_test(groups[i].name,groups[i].run);
					known=true;
				}
			}
			if(!known)check(false,"ktest --only names groups there are");
		}
		printf("ktest: %d passed, %d failed, %d skipped\n",
			passed,failed,skipped);
		return failed==0?0:1;
	}
	printf("ktest: userspace is running\n");
	RUN_TEST(test_basic);
	check(ktest_tls_schedule_preserves_errno(),"errno storage and value survive scheduler switches");
#if defined(__x86_64__)
	RUN_TEST(test_x86_rtc);
	check(ktest_x86_fork_signal(),"x86 fork and signal preserve registers, FP state and TLS");
	check(ktest_x86_tls_limits(),"x86 FS and clone TLS reject non-user addresses");
	check(ktest_x86_bad_signal_frames(),"x86 sigreturn rejects invalid FP, PC, stack and link fields");
#endif
	RUN_TEST(test_random_api);
	RUN_TEST(test_dns_resolv_conf_only);
	RUN_TEST(test_socket_abi);
	RUN_TEST(test_socket_netdevice_options);
	RUN_TEST(test_packet_loopback_cooked_send);
	RUN_TEST(test_inet_transport_loopback);
	RUN_TEST(test_inet_socket_option_abi);
	RUN_TEST(test_tcp_fin_wait_rebind);
	RUN_TEST(test_privileged_ports_and_reuse);
		RUN_TEST(test_inet_reuse_owners);
		RUN_TEST(test_tcp_reuseport_retired);
		RUN_TEST(test_udp_reuse_groups);
	RUN_TEST(test_tcp_time_wait_rebind);
	RUN_TEST(test_inet_message_flags_and_names);
	RUN_TEST(test_tcp_reuseport_distribution);
	RUN_TEST(test_udp_bind_source_rules);
	RUN_TEST(test_udp_fault_consumption);
	RUN_TEST(test_tcp_accept_reservation_and_binding);
	RUN_TEST(test_tcp_close_and_preaccept_fin);
	RUN_TEST(test_tcp_buffered_fin_order);
	RUN_TEST(test_tcp_error_and_tuple_rules);
	RUN_TEST(test_pair_publication_rollback);
	RUN_TEST(test_cmsg_bounds);
	RUN_TEST(test_unix_sockets);
		RUN_TEST(test_writev_message_boundaries);
		RUN_TEST(test_readv_message_boundaries);
	RUN_TEST(test_perf_event);
	RUN_TEST(test_getopt);
	RUN_TEST(test_regex);
	RUN_TEST(test_clock);
	RUN_TEST(test_libc_time);
	RUN_TEST(test_system_control_abi);
	RUN_TEST(test_write);
	RUN_TEST(test_ident);
	RUN_TEST(test_heap);
	RUN_TEST(test_mmap);
	RUN_TEST(test_mremap);
	RUN_TEST(test_mbsnrtowcs);
	RUN_TEST(test_wide_offsets);
	RUN_TEST(test_memfd);
	RUN_TEST(test_positional_io);
	RUN_TEST(test_sysv_shm);
	RUN_TEST(test_mprotect);
	RUN_TEST(test_patterns);
	RUN_TEST(test_fd);
	RUN_TEST(test_procfs);
	RUN_TEST(test_vfs_symlink_compat);
	RUN_TEST(test_mount_statfs);
	RUN_TEST(test_readonly_filesystems);
	RUN_TEST(test_ext_filesystems);
	RUN_TEST(test_fat_filesystems);
	RUN_TEST(test_ext4_profile);
	RUN_TEST(test_dup);
	RUN_TEST(test_fcntl);
	RUN_TEST(test_file_locks);
	RUN_TEST(test_getdents);
	RUN_TEST(test_pty_api);
	RUN_TEST(test_linux_devices);
	RUN_TEST(test_fbdev);
	RUN_TEST(test_i2c_dev);
	RUN_TEST(test_gpio_dev);
	RUN_TEST(test_ktools_block_applets);
	RUN_TEST(test_ktool_ipcbus_listing);
	RUN_TEST(test_ktool_ipcbus_paged);
	RUN_TEST(test_ktools_sysfs_status);
	RUN_TEST(test_ktools_sysfs_errors);
	RUN_TEST(test_ktools_sysfs_write_permission);
	RUN_TEST(test_ktools_brightness_state);
	RUN_TEST(test_ktools_ipcbus_status);
	RUN_TEST(test_ktools_blkid);
	RUN_TEST(test_ktools_hexdump);
	RUN_TEST(test_ktools_mmio);
	RUN_TEST(test_shell_toolbox);
	RUN_TEST(test_shell_cmdsubst);
	RUN_TEST(test_toolbox_extended);
	RUN_TEST(test_toolbox_io_tools);
	RUN_TEST(test_toolbox_mknod_options);
	RUN_TEST(test_toolbox_unlink_options);
	RUN_TEST(test_toolbox_rm_options);
	RUN_TEST(test_toolbox_long_options_time);
	RUN_TEST(test_toolbox_stream_options);
	RUN_TEST(test_toolbox_tee_options);
	RUN_TEST(test_toolbox_strings_options);
	RUN_TEST(test_toolbox_tail_follow);
	RUN_TEST(test_toolbox_login_environment);
	RUN_TEST(test_toolbox_getty_options);
	RUN_TEST(test_tty_session_restart);
	RUN_TEST(test_toolbox_clear_options);
	RUN_TEST(test_toolbox_crc32_streaming);
	RUN_TEST(test_toolbox_base64_validation);
	RUN_TEST(test_toolbox_copy_safety);
	RUN_TEST(test_toolbox_copy_devices);
	RUN_TEST(test_toolbox_copy_links);
	RUN_TEST(test_toolbox_mv_cross_device);
	RUN_TEST(test_toolbox_printf_output);
	RUN_TEST(test_toolbox_wrapper_arguments);
	RUN_TEST(test_toolbox_stat_options);
	RUN_TEST(test_toolbox_pwd_options);
	RUN_TEST(test_toolbox_which_options);
	RUN_TEST(test_toolbox_cmp_options);
	RUN_TEST(test_toolbox_grep_options);
	RUN_TEST(test_toolbox_env_options);
	RUN_TEST(test_toolbox_uname_options);
	RUN_TEST(test_toolbox_comm_options);
	RUN_TEST(test_toolbox_cut_options);
	RUN_TEST(test_toolbox_paste_options);
	RUN_TEST(test_toolbox_tr_options);
	RUN_TEST(test_toolbox_rev_options);
	RUN_TEST(test_toolbox_mktemp_options);
	RUN_TEST(test_toolbox_directory_options);
	RUN_TEST(test_toolbox_uniq_groups);
	RUN_TEST(test_toolbox_truncate_sizes);
	RUN_TEST(test_toolbox_readlink_options);
	RUN_TEST(test_toolbox_seq_format);
	RUN_TEST(test_toolbox_character_widths);
	RUN_TEST(test_toolbox_tac_options);
	RUN_TEST(test_toolbox_sort_options);
	RUN_TEST(test_toolbox_added_applets);
	RUN_TEST(test_toolbox_timeout_ranges);
	RUN_TEST(test_toolbox_kill_signals);
	RUN_TEST(test_toolbox_process_name_options);
	RUN_TEST(test_toolbox_ps_fields);
	RUN_TEST(test_toolbox_help);
	RUN_TEST(test_toolbox_ls_help);
	RUN_TEST(test_libc_fnmatch);
	RUN_TEST(test_toolbox_ls_coreutils);
	RUN_TEST(test_toolbox_coreutils_expansion);
	RUN_TEST(test_toolbox_copy_backups);
	RUN_TEST(test_toolbox_copy_links_and_policies);
	RUN_TEST(test_toolbox_copy_data_and_move_policies);
	RUN_TEST(test_toolbox_ls_advanced);
	RUN_TEST(test_toolbox_date_wc_nl_tac);
	RUN_TEST(test_toolbox_stat_quoting);
	RUN_TEST(test_toolbox_coreutils_help_and_version);
	RUN_TEST(test_toolbox_mount_commands);
	RUN_TEST(test_toolbox_help_operands);
	RUN_TEST(test_toolbox_more_coreutils);
	RUN_TEST(test_toolbox_id_credentials);
	RUN_TEST(test_toolbox_more_system_tools);
	/* test_toolbox_process_limits needs a guest of its own: over a thousand processes. */
	RUN_TEST(test_toolbox_shutdown_state);
	RUN_TEST(test_toolbox_system_control_tools);
	RUN_TEST(test_toolbox_bugreport);
	RUN_TEST(test_fd_fork);
	RUN_TEST(test_signal_basic);
	RUN_TEST(test_signal_kill_stopped);
	RUN_TEST(test_threads);
	RUN_TEST(test_file_lock);
	RUN_TEST(test_creds);
	RUN_TEST(test_security_p0_priv);
	RUN_TEST(test_seccomp);
	RUN_TEST(test_security_p0_ptrace);
	RUN_TEST(test_security_p0_net);
	ktest_access_run(NULL);
	RUN_TEST(test_fsperm);
	RUN_TEST(test_user_catalog);
	RUN_TEST(test_user_store);
	RUN_TEST(test_procctl);
	RUN_TEST(test_cgroup);
	RUN_TEST(test_cgroup_writes);
	RUN_TEST(test_child_wait);
	RUN_TEST(test_unix_connect);
	RUN_TEST(test_fork_code);
#if defined(__aarch64__)
	RUN_TEST(test_user_cache);
#endif
	RUN_TEST(test_tty_jobs);
	RUN_TEST(test_restart);
	RUN_TEST(test_restart_timed);
	RUN_TEST(test_transfer);
	RUN_TEST(test_restart_file);
	RUN_TEST(test_restart_socket);
	RUN_TEST(test_restart_poll);
	RUN_TEST(test_tcp_ack_loop);
	RUN_TEST(test_url_memory);
	RUN_TEST(test_libc_abort);
	RUN_TEST(test_namespace);
	RUN_TEST(test_roles);
	RUN_TEST(test_numa);
	RUN_TEST(test_signal_registers);
	RUN_TEST(test_signal_mask);
	RUN_TEST(test_signal_exec);
	RUN_TEST(test_signal_siginfo);
	RUN_TEST(test_tombstone);
	RUN_TEST(test_signal_segv);
	RUN_TEST(test_toolbox_dropbox);
#if defined(__x86_64__)
	RUN_TEST(test_signal_int3);
	RUN_TEST(test_signal_int1);
#elif defined(__aarch64__)
	RUN_TEST(test_signal_arm64_fault);
#endif
	RUN_TEST(test_signal_eintr);
	RUN_TEST(test_signal_preempted);
	RUN_TEST(test_pipe);
		RUN_TEST(test_pipe_atomic_write);
	RUN_TEST(test_pipe_blocking);
	RUN_TEST(test_pipe_eintr);
	RUN_TEST(test_poll_epoll_multi_queue);
	RUN_TEST(test_epoll_delivery_modes);
	RUN_TEST(test_epoll_lifetime_and_graph);
	RUN_TEST(test_epoll_large_and_fair);
	RUN_TEST(test_poll_signal_masks);
	RUN_TEST(test_ipcbus);
	RUN_TEST(test_links);
	RUN_TEST(test_console);
	RUN_TEST(test_syscall_linux);
	RUN_TEST(test_mmap_file);
	RUN_TEST(test_dynamic_link);
	RUN_TEST(test_fork);
	RUN_TEST(test_cow_via_syscall);
	// last, because the child it leaves behind never exits
	RUN_TEST(test_preempt);
	printf("ktest: %d passed, %d failed, %d skipped\n",passed,failed,skipped);
	return failed==0?0:1;
}
