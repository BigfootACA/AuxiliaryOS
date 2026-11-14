#include<errno.h>
#include <fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include <stdlib.h>
#include <string.h>
#include<stdc/syscall.h>
#include<sys/syscall.h>
#include<sys/resource.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include<sys/reboot.h>
#include<sys/klog.h>
#include<sys/prctl.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<sys/timex.h>
#include <sched.h>
#include<signal.h>
#include<time.h>
#include<unistd.h>
#define SYSLOG_ACTION_CLEAR 5
#define SYSLOG_ACTION_SIZE_UNREAD 9
#define SYSLOG_ACTION_SIZE_BUFFER 10
#if !defined(__x86_64__)
#define SYS_reboot 142
#if defined(__arm__)
#define SYS_kexec_load 347
#define SYS_kexec_file_load 401
#else
#define SYS_kexec_load 104
#define SYS_kexec_file_load 294
#endif
#define SYS_adjtimex 171
#define SYS_syslog 116
#define SYS_sched_setparam 118
#define SYS_sched_setscheduler 119
#define SYS_sched_setattr 274
#define SYS_capset 91
#define SYS_capget 90
#endif
#define REBOOT_CAD_OFF 0
#define CAP_VERSION 0x20080522U
#define SCHED_OTHER 0
#define SCHED_IDLE 5
#if defined(__x86_64__)
#define SYS_SCHED_SETAFFINITY 203
#define SYS_SCHED_GETAFFINITY 204
#define SYS_MLOCK 149
#define SYS_MBIND 237
#else
#define SYS_SCHED_SETAFFINITY 122
#define SYS_SCHED_GETAFFINITY 123
#define SYS_MLOCK 228
#define SYS_MBIND 235
#endif

extern void ktest_check(bool ok,const char*what);
extern void ktest_skip(const char*what);
#define check ktest_check

static bool expect_eperm(intn_t result){
	if(result==-EPERM)return true;
	fprintf(stderr,"security-p0: raw result=%ld expected=%d\n",(long)result,-EPERM);
	return false;
}
static bool expect_posix_eperm(int result){
	if(result==-1&&errno==EPERM)return true;
	fprintf(stderr,"security-p0: result=%d errno=%d expected EPERM\n",result,errno);
	return false;
}
static bool expect_eperm_result(intn_t result){
	return expect_eperm(result)||expect_posix_eperm((int)result);
}

static bool drop_capabilities(uint32_t bits){
	struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
	struct{uint32_t effective,permitted,inheritable;}caps[2]={{0}};
	caps[0].permitted=bits;
	caps[0].effective=bits;
	return syscall(SYS_capset,&header,caps,0,0,0,0)==0;
}

static bool get_capabilities(uint64_t*effective,uint64_t*permitted){
	struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
	struct{uint32_t effective,permitted,inheritable;}caps[2]={{0}};
	long result=syscall(SYS_capget,&header,caps,0,0,0,0);
	if(result)return false;
	*effective=caps[0].effective|((uint64_t)caps[1].effective<<32);
	*permitted=caps[0].permitted|((uint64_t)caps[1].permitted<<32);
	return true;
}

static bool clear_effective_capabilities(uint32_t bits)
{
	struct {
		uint32_t version;
		int32_t pid;
	} header = { CAP_VERSION, 0 };
	struct {
		uint32_t effective, permitted, inheritable;
	} caps[2] = { { 0 } };
	if (syscall(SYS_capget, &header, caps, 0, 0, 0, 0))
		return false;
	caps[0].effective &= ~bits;
	return syscall(SYS_capset, &header, caps, 0, 0, 0, 0) == 0;
}

static bool root_dac_without_caps(void)
{
	const char *path = "/tmp/ktest-root-caps-secret";
	int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600), status = 0;
	pid_t child;

	if (fd < 0)
		return false;
	close(fd);
	if (chown(path, 2003, 2003) || chmod(path, 0600)) {
		unlink(path);
		return false;
	}
	child = fork();
	if (!child) {
		if (!clear_effective_capabilities((1U << 1) | (1U << 2)))
			_exit(120);
		fd = open(path, O_RDONLY);
		if (fd >= 0) {
			close(fd);
			_exit(121);
		}
		_exit(errno == EACCES ? 0 : 122);
	}
	bool ok = child > 0 && waitpid(child, &status, 0) == child &&
		  status == 0;
	unlink(path);
	return ok;
}

static bool access_uses_requested_credentials(bool real_root)
{
	const char *dir = "/tmp/ktest-root-caps-access";
	const char *path = "/tmp/ktest-root-caps-access/secret";
	int fd, status = 0;
	pid_t child;
	bool ok;

	if (mkdir(dir, 0700))
		return false;
	fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
	if (fd < 0) {
		rmdir(dir);
		return false;
	}
	close(fd);
	if (real_root && (chown(dir, 2004, 2004) || chown(path, 2004, 2004))) {
		unlink(path);
		rmdir(dir);
		return false;
	}
	child = fork();
	if (!child) {
		if (real_root) {
			if (!clear_effective_capabilities((1U << 1) |
							  (1U << 2)))
				_exit(120);
			if (access(path, R_OK))
				_exit(121);
			_exit(faccessat(AT_FDCWD, path, R_OK, AT_EACCESS) ==
						      -1 &&
					      errno == EACCES ?
				      0 :
				      122);
		}
		if (setresuid(2003, 0, 0))
			_exit(123);
		if (access(path, R_OK) != -1 || errno != EACCES)
			_exit(124);
		_exit(faccessat(AT_FDCWD, path, R_OK, AT_EACCESS) == 0 ? 0 :
									 125);
	}
	ok = child > 0 && waitpid(child, &status, 0) == child && status == 0;
	unlink(path);
	rmdir(dir);
	return ok;
}

static bool root_time_namespace_without_cap(void)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		const char offset[] = "monotonic 1 0\n";
		int fd;

		if (unshare(CLONE_NEWTIME))
			_exit(120);
		fd = open("/proc/self/timens_offsets", O_WRONLY);
		if (fd < 0 || !clear_effective_capabilities(1U << 25))
			_exit(121);
		_exit(write(fd, offset, sizeof(offset) - 1) == -1 && errno == EPERM ?
			      0 : 122);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_target_without_cap(unsigned int which)
{
	int ready[2], stop[2], status = 0, target_status = 0;
	char byte;

	if (pipe(ready) || pipe(stop))
		return false;
	pid_t target = fork();

	if (!target) {
		close(ready[0]);
		close(stop[1]);
		if (setresuid(2003, 2003, 2003) || write(ready[1], "x", 1) != 1)
			_exit(120);
		close(ready[1]);
		while (read(stop[0], &byte, 1) < 0 && errno == EINTR)
			;
		_exit(0);
	}
	close(ready[1]);
	close(stop[0]);
	if (target < 0 || read(ready[0], &byte, 1) != 1) {
		close(ready[0]);
		close(stop[1]);
		if (target > 0)
			waitpid(target, NULL, 0);
		return false;
	}
	close(ready[0]);
	pid_t child = fork();

	if (!child) {
		uint64_t mask[4] = { 0 };
		struct rlimit limit;
		unsigned int cap = which == 0 ? 5 : which == 1 ? 24 : 23;

		if (!clear_effective_capabilities(1U << cap))
			_exit(121);
		if (which == 0)
			_exit(kill(target, 0) == -1 && errno == EPERM ? 0 :
									122);
		if (which == 1)
			_exit(prlimit(target, RLIMIT_NOFILE, NULL, &limit) ==
						      -1 &&
					      errno == EPERM ?
				      0 :
				      123);
		if (syscall(SYS_SCHED_GETAFFINITY, 0, sizeof(mask), mask, 0, 0,
			    0) <= 0)
			_exit(124);
		_exit(syscall(SYS_SCHED_SETAFFINITY, target, sizeof(mask), mask,
			      0, 0, 0) == -EPERM ?
			      0 :
			      125);
	}
	bool ok = child > 0 && waitpid(child, &status, 0) == child &&
		  status == 0;
	close(stop[1]);
	return waitpid(target, &target_status, 0) == target &&
	       target_status == 0 && ok;
}

static bool nonroot_with_kill_cap(void)
{
	int status = 0;
	pid_t target = getpid(), child = fork();

	if (!child) {
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
		    setresuid(2003, 2003, 2003) || !drop_capabilities(1U << 5))
			_exit(120);
		_exit(kill(target, 0) == 0 ? 0 : 121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool nice_permitted_subset(unsigned int which)
{
	int ready[2], stop[2], status = 0, target_status = 0;
	char byte;

	if (pipe(ready) || pipe(stop))
		return false;
	pid_t target = fork();

	if (!target) {
		close(ready[0]);
		close(stop[1]);
		if (write(ready[1], "x", 1) != 1)
			_exit(120);
		while (read(stop[0], &byte, 1) < 0 && errno == EINTR)
			;
		_exit(0);
	}
	close(ready[1]);
	close(stop[0]);
	if (target < 0 || read(ready[0], &byte, 1) != 1) {
		close(ready[0]);
		close(stop[1]);
		if (target > 0)
			waitpid(target, NULL, 0);
		return false;
	}
	close(ready[0]);
	pid_t child = fork();

	if (!child) {
		uint64_t mask[4] = { 0 };

		if (syscall(SYS_SCHED_GETAFFINITY, 0, sizeof(mask), mask, 0, 0,
			    0) <= 0 ||
		    !drop_capabilities(0))
			_exit(121);
		if (which)
			_exit(setpriority(PRIO_PROCESS, target, 0) == -1 &&
					      errno == EPERM ?
				      0 :
				      122);
		_exit(syscall(SYS_SCHED_SETAFFINITY, target, sizeof(mask), mask,
			      0, 0, 0) == -EPERM ?
			      0 :
			      123);
	}
	bool ok = child > 0 && waitpid(child, &status, 0) == child &&
		  status == 0;
	close(stop[1]);
	return waitpid(target, &target_status, 0) == target &&
	       target_status == 0 && ok;
}

static bool kmsg_capability(bool privileged)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		struct {
			uint32_t version;
			int32_t pid;
		} header = { CAP_VERSION, 0 };
		struct {
			uint32_t effective, permitted, inheritable;
		} caps[2] = { { 0 } };
		char *buffer = malloc(16384);
		int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
		ssize_t result;

		if (!buffer || fd < 0 ||
		    (privileged && (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
				    setresuid(2003, 2003, 2003))) ||
		    syscall(SYS_capget, &header, caps, 0, 0, 0, 0))
			_exit(120);
		caps[0].effective = 0;
		caps[1].effective = privileged ? 1U << (34 - 32) : 0;
		if (syscall(SYS_capset, &header, caps, 0, 0, 0, 0))
			_exit(121);
		result = read(fd, buffer, 16384);
		_exit(privileged ? (result >= 0 || errno == EAGAIN ? 0 : 122) :
				   (result == -1 && errno == EACCES ? 0 : 123));
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_setid_without_cap(unsigned int which)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		if (!clear_effective_capabilities(1U << (which ? 6 : 7)))
			_exit(120);
		int result = which ? setresgid(2003, 2003, 2003) :
				     setresuid(2003, 2003, 2003);
		_exit(result == -1 && errno == EPERM ? 0 : 121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_hard_limit_without_cap(void)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		struct rlimit limit = { .rlim_cur = 1, .rlim_max = 1 };

		if (setrlimit(RLIMIT_CORE, &limit) ||
		    !clear_effective_capabilities(1U << 24))
			_exit(120);
		limit.rlim_max = 2;
		_exit(setrlimit(RLIMIT_CORE, &limit) == -1 && errno == EPERM ?
			      0 :
			      121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_other_privilege_without_cap(unsigned int which)
{
	const char *path = "/tmp/ktest-root-caps-device";
	const unsigned int caps[] = { 27, 18, 21 };
	int status = 0;
	pid_t child = fork();

	if (!child) {
		int result;

		if (!clear_effective_capabilities(1U << caps[which]))
			_exit(120);
		if (which == 0)
			result = mknod(path, S_IFCHR | 0600, 0);
		else if (which == 1)
			result = chroot("/tmp");
		else
			result = sethostname("ktest", 5);
		_exit(result == -1 && errno == EPERM ? 0 : 121);
	}
	bool ok = child > 0 && waitpid(child, &status, 0) == child &&
		  status == 0;

	if (which == 0)
		unlink(path);
	return ok;
}

static bool root_write_without_fsetid(void)
{
	const char *path = "/tmp/ktest-root-caps-setid";
	struct stat info;
	int fd, status = 0;
	pid_t child;

	fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0700);
	if (fd < 0)
		return false;
	close(fd);
	if (chmod(path, 04700)) {
		unlink(path);
		return false;
	}
	child = fork();
	if (!child) {
		if (!clear_effective_capabilities(1U << 4))
			_exit(120);
		fd = open(path, O_WRONLY);
		if (fd < 0 || write(fd, "x", 1) != 1 || close(fd) ||
		    stat(path, &info))
			_exit(121);
		_exit(info.st_mode & S_ISUID ? 122 : 0);
	}
	bool ok = child > 0 && waitpid(child, &status, 0) == child &&
		  status == 0;

	unlink(path);
	return ok;
}

static bool root_memlock_without_cap(void)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		struct rlimit limit = { .rlim_cur = 0, .rlim_max = 0 };
		void *area = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
				  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

		if (area == MAP_FAILED || setrlimit(RLIMIT_MEMLOCK, &limit) ||
		    !clear_effective_capabilities(1U << 14))
			_exit(120);
		_exit(syscall(SYS_MLOCK, area, 4096, 0, 0, 0, 0) == -EPERM ?
			      0 :
			      121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_mbind_without_cap(void)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		void *area = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
				  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

		if (area == MAP_FAILED ||
		    !clear_effective_capabilities(1U << 23))
			_exit(120);
		_exit(syscall(SYS_MBIND, area, 4096, 0, 0, 0, 4) == -EPERM ?
			      0 :
			      121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool root_spoof_without_cap(unsigned int which)
{
	int status = 0;
	pid_t child = fork();

	if (!child) {
		union {
			struct cmsghdr alignment;
			uint8_t bytes[CMSG_SPACE(sizeof(struct ucred))];
		} control = { 0 };
		struct ucred credentials = { .pid = getpid(),
					     .uid = 0,
					     .gid = 0 };
		char byte = 'x';
		struct iovec vector = { .iov_base = &byte, .iov_len = 1 };
		struct msghdr message = { .msg_iov = &vector,
					  .msg_iovlen = 1,
					  .msg_control = control.bytes,
					  .msg_controllen =
						  sizeof(control.bytes) };
		struct cmsghdr *header = CMSG_FIRSTHDR(&message);
		int sockets[2];

		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) ||
		    !clear_effective_capabilities(1U << (which ? 6 : 7)))
			_exit(120);
		if (which)
			credentials.gid = 2003;
		else
			credentials.uid = 2003;
		header->cmsg_len = CMSG_LEN(sizeof(credentials));
		header->cmsg_level = SOL_SOCKET;
		header->cmsg_type = SCM_CREDENTIALS;
		memcpy(CMSG_DATA(header), &credentials, sizeof(credentials));
		_exit(sendmsg(sockets[0], &message, 0) == -1 && errno == EPERM ?
			      0 :
			      121);
	}
	return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static bool uid_capabilities(unsigned which){
	uint64_t effective,permitted,original;
	if(!get_capabilities(&effective,&original)||!effective||!original)return false;
	if(which==3){
		if(seteuid(1000)||!get_capabilities(&effective,&permitted)||effective||
			permitted!=original||seteuid(0)||!get_capabilities(&effective,&permitted))
			return false;
		return effective==original&&permitted==original;
	}
	if(which&&prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL))return false;
	if(!which){
		if(setresuid(1001,1001,1001))return false;
	}else if(which==1){
		if(setuid(1001))return false;
	}else{
		if(setresuid(1001,1001,1002))return false;
		if(prctl(PR_SET_KEEPCAPS,0UL,0UL,0UL,0UL))return false;
		if(setresuid(1002,1002,1002))return false;
	}
	if(!get_capabilities(&effective,&permitted))return false;
	fprintf(stderr,"security-p0: UID transition=%u effective=%#llx permitted=%#llx\n",
		which,(unsigned long long)effective,(unsigned long long)permitted);
	return effective==0&&permitted==(which?original:0);
}

static bool root_without_caps_denied(void){
	int status;
	pid_t child=fork();
	if(child==0){
		struct timex timex={.modes=ADJ_OFFSET};
		if(!drop_capabilities(0))_exit(120);
		_exit((expect_posix_eperm(reboot(REBOOT_CAD_OFF))&&
			expect_posix_eperm(clock_adjtime(CLOCK_REALTIME,&timex))&&
			expect_eperm_result(syscall(SYS_syslog,SYSLOG_ACTION_READ_CLEAR,
				1,1,0,0,0)))?0:121);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool root_target_permission(void){
	for(unsigned same=0;same<2;same++){
		int status=0;
		pid_t child=fork();
		if(child==0){
			int ready[2],stop[2],result,target_status;
			char byte;
			bool ok;
			if(pipe(ready)||pipe(stop))_exit(120);
			pid_t target=fork();
			if(target==0){
				close(ready[0]);close(stop[1]);
				if(setresuid(2003,2003,2003)||write(ready[1],"x",1)!=1)_exit(121);
				close(ready[1]);
				while(read(stop[0],&byte,1)<0&&errno==EINTR);
				_exit(0);
			}
			close(ready[1]);close(stop[0]);
			if(target<0||read(ready[0],&byte,1)!=1)_exit(122);
			close(ready[0]);
			if((same&&setresuid(2003,2003,2003))||!drop_capabilities(0))_exit(123);
			result=setpriority(PRIO_PROCESS,target,19);
			fprintf(stderr,"security-p0: setpriority same=%u result=%d errno=%d\n",
				same,result,errno);
			ok=same?result==0:expect_posix_eperm(result);
			if(same){
				result=setpriority(PRIO_PROCESS,target,-20);
				if(result!=-1||errno!=EACCES){
					fprintf(stderr,"security-p0: nice raise=%d errno=%d expected EACCES\n",
						result,errno);
					ok=false;
				}
			}
			close(stop[1]);
			if(waitpid(target,&target_status,0)!=target||target_status)ok=false;
			_exit(ok?0:124);
		}
		if(child<0||waitpid(child,&status,0)!=child||status){
			fprintf(stderr,"security-p0: priority fixture same=%u status=%#x errno=%d\n",
				same,status,errno);
			return false;
		}
	}
	return true;
}

static bool targeted_privileged_call(unsigned which){
	int status,sched=0,ready_pipe[2],stop_pipe[2],result;
	char byte;
	pid_t target;
	struct sched_attr{
		uint32_t size;
		uint32_t policy;
		uint64_t flags;
		int32_t nice;
		uint32_t priority;
		uint64_t runtime;
		uint64_t deadline;
		uint64_t period;
	}attr={.size=sizeof(struct sched_attr),.policy=SCHED_OTHER};
	if(pipe(ready_pipe))return false;
	if(pipe(stop_pipe)){
		close(ready_pipe[0]);
		close(ready_pipe[1]);
		return false;
	}
	target=fork();
	if(target==0){
		close(ready_pipe[0]);
		close(stop_pipe[1]);
		if(setresuid(1001,1001,1001)||write(ready_pipe[1],"x",1)!=1)_exit(120);
		close(ready_pipe[1]);
		while(read(stop_pipe[0],&byte,1)<0&&errno==EINTR);
		_exit(0);
	}
	close(ready_pipe[1]);
	close(stop_pipe[0]);
	if(target<0||read(ready_pipe[0],&byte,1)!=1){
		if(target>0)close(stop_pipe[1]),waitpid(target,NULL,0);
		close(ready_pipe[0]);
		return false;
	}
	if(setresuid(1000,1000,1000))return false;
	if(which==7)result=expect_posix_eperm(setpriority(PRIO_PROCESS,target,19));
	else if(which==8)result=expect_eperm_result(
		syscall(SYS_sched_setscheduler,target,SCHED_OTHER,&sched)
	);
	else if(which==9)result=expect_eperm_result(
		syscall(SYS_sched_setattr,target,&attr,0)
	);
	else result=false;
	close(ready_pipe[0]);
	close(stop_pipe[1]);
	if(waitpid(target,&status,0)!=target)return false;
	return result&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool sched_same_user(void){
	int status,sched=0;
	struct sched_attr{
		uint32_t size;
		uint32_t policy;
		uint64_t flags;
		int32_t nice;
		uint32_t priority;
		uint64_t runtime;
		uint64_t deadline;
		uint64_t period;
	}attr={.size=sizeof(struct sched_attr),.policy=SCHED_OTHER};
	pid_t privileged = fork();

	if (privileged == 0) {
		raise(SIGSTOP);
		_exit(0);
	}
	if (privileged <= 0 || waitpid(privileged, &status, WUNTRACED) != privileged ||
		!WIFSTOPPED(status))
		return false;
	pid_t child=fork();
	if(child==0){
		if (!drop_capabilities(0))
			_exit(120);
		raise(SIGSTOP);
		_exit(0);
	}
	if(child<=0||waitpid(child,&status,WUNTRACED)!=child||
		!WIFSTOPPED(status)) {
		kill(privileged, SIGCONT);
		waitpid(privileged, NULL, 0);
		return false;
	}
	bool ok=drop_capabilities(0);
	attr.nice = 19;
	if (!expect_eperm_result(syscall(SYS_sched_setattr, privileged, &attr, 0)))
		ok = false;
	if (!expect_eperm_result(syscall(SYS_sched_setscheduler, privileged, SCHED_IDLE, &sched)))
		ok = false;
	if (!expect_eperm_result(syscall(SYS_sched_setparam, privileged, &sched)))
		ok = false;
	attr.nice=-1;
	if(!expect_eperm_result(syscall(SYS_sched_setattr,child,&attr,0)))
		ok=false;
	attr.nice=19;
	long result=syscall(SYS_sched_setattr,child,&attr,0);
	fprintf(stderr,"security-p0: same-user sched_setattr nice 19=%ld\n",result);
	if(result)ok=false;
	result=syscall(SYS_sched_setscheduler,child,SCHED_IDLE,&sched,0,0,0);
	fprintf(stderr,"security-p0: same-user sched_setscheduler IDLE=%ld\n",result);
	if(result)ok=false;
	if(syscall(SYS_sched_setscheduler,0,SCHED_OTHER,&sched,0,0,0))ok=false;
	if(!expect_eperm_result(syscall(SYS_sched_setscheduler,
		child,SCHED_OTHER,&sched,0,0,0)))ok=false;
	kill(child,SIGCONT);
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
		ok = false;
	kill(privileged, SIGCONT);
	return waitpid(privileged, &status, 0) == privileged && ok &&
		WIFEXITED(status) && !WEXITSTATUS(status);
}

static bool privileged_call(unsigned which){
	struct timespec ts={0};
	struct timeval tv={0};
	struct timex timex={0};
	if(which>=7&&which<=9)return targeted_privileged_call(which);
	if(which==10){
		long buffer,unread;
		if(setresuid(1000,1000,1000))return false;
		buffer=syscall(SYS_syslog,SYSLOG_ACTION_SIZE_BUFFER,0,0,0,0,0);
		unread=syscall(SYS_syslog,SYSLOG_ACTION_SIZE_UNREAD,0,0,0,0,0);
		fprintf(stderr,"security-p0: syslog size buffer=%ld unread=%ld\n",buffer,unread);
		return buffer>0&&expect_eperm(unread);
	}
	if(setresuid(1000,1000,1000))return false;
	if(which==11){
		timex.modes=ADJ_OFFSET;
		return expect_posix_eperm(clock_adjtime(CLOCK_REALTIME,&timex));
	}
	if(which==12){
		if(adjtimex(&timex)<0||clock_adjtime(CLOCK_REALTIME,&timex)<0)return false;
		timex.modes=ADJ_OFFSET_SS_READ;
		return adjtimex(&timex)>=0&&clock_adjtime(CLOCK_REALTIME,&timex)>=0;
	}
	if(which==13)return expect_posix_eperm(settimeofday(NULL,NULL));
	if(!which)return expect_posix_eperm(reboot(REBOOT_CAD_OFF));
	if(which==1)return expect_eperm_result(syscall(SYS_kexec_load,0,0,0,0,0,0));
	if(which==2)return expect_eperm_result(syscall(SYS_kexec_file_load,-1,-1,0,0,0,0));
	if(which==3)return expect_posix_eperm(settimeofday(&tv,NULL));
	if(which==4)return expect_posix_eperm(clock_settime(CLOCK_REALTIME,&ts));
	if(which==5){
		timex.modes=ADJ_OFFSET;
		return expect_posix_eperm(adjtimex(&timex));
	}
	if(which==6)return expect_eperm_result(syscall(SYS_syslog,
		SYSLOG_ACTION_READ_CLEAR,1,1,0,0,0));
	return false;
}

void test_security_p0_priv(void){
	check(root_dac_without_caps(),
	      "root without DAC capabilities cannot read another user's file");
	check(access_uses_requested_credentials(false),
	      "access uses real credentials for directory traversal");
	check(access_uses_requested_credentials(true),
	      "access uses permitted capabilities for real root");
	check(root_time_namespace_without_cap(),
	      "root without CAP_SYS_TIME cannot change time namespace offsets");
	check(root_target_without_cap(0),
	      "root without CAP_KILL cannot signal another user");
	check(nonroot_with_kill_cap(),
	      "non-root CAP_KILL can signal another user");
	check(kmsg_capability(false),
	      "root without CAP_SYSLOG cannot read kmsg");
	check(kmsg_capability(true), "non-root CAP_SYSLOG can read kmsg");
	check(root_target_without_cap(1),
	      "root without CAP_SYS_RESOURCE cannot inspect another user's limits");
	check(root_target_without_cap(2),
	      "root without CAP_SYS_NICE cannot set another user's affinity");
	check(nice_permitted_subset(0),
	      "affinity cannot target a same-UID process with more permitted capabilities");
	check(nice_permitted_subset(1),
	      "priority cannot target a same-UID process with more permitted capabilities");
	check(root_setid_without_cap(0),
	      "root without CAP_SETUID cannot change all user IDs");
	check(root_setid_without_cap(1),
	      "root without CAP_SETGID cannot change all group IDs");
	check(root_hard_limit_without_cap(),
	      "root without CAP_SYS_RESOURCE cannot raise a hard limit");
	check(root_other_privilege_without_cap(0),
	      "root without CAP_MKNOD cannot create a device");
	check(root_other_privilege_without_cap(1),
	      "root without CAP_SYS_CHROOT cannot chroot");
	check(root_other_privilege_without_cap(2),
	      "root without CAP_SYS_ADMIN cannot set hostname");
	check(root_write_without_fsetid(),
	      "root without CAP_FSETID cannot retain setuid after write");
	check(root_memlock_without_cap(),
	      "root without CAP_IPC_LOCK follows the memlock limit");
	check(root_mbind_without_cap(),
	      "root without CAP_SYS_NICE cannot move all pages");
	check(root_spoof_without_cap(0),
	      "root without CAP_SETUID cannot forge a Unix UID");
	check(root_spoof_without_cap(1),
	      "root without CAP_SETGID cannot forge a Unix GID");
	static const char*uid_names[]={
		"setresuid to all nonroot clears permitted and effective capabilities",
		"setuid with keep_caps retains permitted and clears effective capabilities",
		"nonroot to nonroot retains permitted capabilities without keep_caps",
		"restoring effective root restores effective capabilities from permitted"
	};
	for(unsigned which=0;which<4;which++){
		int status=0;
		pid_t child=fork();
		if(child==0)_exit(uid_capabilities(which)?0:120);
		check(child>0&&waitpid(child,&status,0)==child&&status==0,uid_names[which]);
	}
	check(root_without_caps_denied(),
		"root without effective capabilities is unprivileged");
	check(root_target_permission(),
		"root target follows setpriority permission rules");
	int status=0;
	pid_t child=fork();
	if(child==0)_exit(sched_same_user()?0:120);
	check(child>0&&waitpid(child,&status,0)==child&&status==0,
		"same-user scheduler transitions are allowed");
	static const char*names[]={
		"reboot","kexec_load","kexec_file_load","settimeofday","clock_settime",
		"adjtimex","syslog read-clear","setpriority","sched_setscheduler",
		"sched_setattr","syslog sizes","clock_adjtime modification",
		"unprivileged time discipline queries","settimeofday null arguments"
	};
	for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++){
		int status;
#if defined(__riscv)
		char name[96];
		if(i==1||i==2||i==3||i==13){
			snprintf(name,sizeof(name),"RISC-V does not implement %s",names[i]);
			ktest_skip(name);
			continue;
		}
#endif
		pid_t child=fork();
		if(child==0)_exit(privileged_call(i)?0:121);
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			!WEXITSTATUS(status),names[i]);
	}
}
