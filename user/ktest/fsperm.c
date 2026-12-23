/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * File permissions: owners and modes on tmpfs, the umask, who may open,
 * make, remove and search what, chmod and chown, access(2), the sticky
 * and set-group-id folder bits, access control lists and default ones,
 * and a set-user-id program. Every check as another user runs in a child
 * that gives root up, so the test itself stays root.
 */
#include<defines.h>
#include<errno.h>
#include<elf.h>
#include<fcntl.h>
#include<pthread.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/mman.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/capability.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/xattr.h>
#include<syscall.h>
#include <sys/capability.h>
#include<linux/posix_acl_xattr.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define DIR_ "/tmp/ktest-perm"
#define LABEL_ "system_u:object_r:file_t:s0"
#define NEW_LABEL_ "system_u:object_r:test_object_t:s0"
#define OWNER 1000
#define OTHER 1001
#define SHARED_GROUP 50

// a child that becomes uid, in group gid and SHARED_GROUP, and runs fn: 0 when every check held
static int as(uid_t uid,gid_t gid,int(*fn)(void)){
	gid_t groups[1]={SHARED_GROUP};
	int status=0;
	pid_t pid=fork();
	if(!pid){
		if(setgroups(1,groups)||setresgid(gid,gid,gid)||setresuid(uid,uid,uid))_exit(100);
		_exit(fn());
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void check_as(uid_t uid,int(*fn)(void),const char*what){
	int r=as(uid,uid,fn);
	if(r)printf("  %s: failed at %d\n",what,r);
	check(!r,what);
}

static int make_file(const char*path,mode_t mode){
	int fd=open(path,O_CREAT|O_WRONLY|O_TRUNC,mode);
	if(fd<0)return -1;
	if(write(fd,"x",1)!=1){
		close(fd);
		return -1;
	}
	return close(fd);
}

static mode_t mode_of(const char*path){
	struct stat st;
	return stat(path,&st)?(mode_t)-1:(st.st_mode&07777);
}

static bool owned(const char*path,uid_t uid,gid_t gid){
	struct stat st;
	return !stat(path,&st)&&st.st_uid==uid&&st.st_gid==gid;
}

typedef struct posix_acl_xattr_entry acl_entry;

static int set_acl_flags(const char*path,const char*name,const acl_entry*ent,size_t n,int flags){
	uint8_t buf[posix_acl_xattr_size(8)];
	struct posix_acl_xattr_header h={POSIX_ACL_XATTR_VERSION};
	memcpy(buf,&h,sizeof(h));
	memcpy(buf+sizeof(h),ent,n*sizeof(*ent));
	return setxattr(path,name,buf,posix_acl_xattr_size(n),flags);
}

static int set_acl(const char*path,const char*name,const acl_entry*ent,size_t n){
	return set_acl_flags(path,name,ent,n,0);
}

static bool opens(const char*path,int flags){
	int fd=open(path,flags);
	if(fd<0)return false;
	close(fd);
	return true;
}

static bool refused(int r,int error){
	return r<0&&errno==error;
}

static bool real_uid_access(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		if(setresuid(OWNER,0,0)||getuid()!=OWNER||geteuid()!=0)_exit(1);
		if(!opens(DIR_ "/secret",O_RDONLY))_exit(2);
		if(!refused(access(DIR_ "/secret",R_OK),EACCES))_exit(3);
		_exit(0);
	}
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int unprivileged_general_xattr(void){
	char names[128];
	ssize_t len;
	if(!refused((int)getxattr(DIR_ "/xattrs","trusted.test",NULL,0),ENODATA))return 1;
	if(!refused(setxattr(DIR_ "/xattrs","trusted.test","x",1,0),EPERM))return 2;
	len=listxattr(DIR_ "/xattrs",names,sizeof(names));
	if(len<0||memmem(names,(size_t)len,"trusted.test",sizeof("trusted.test")))return 3;
	if(!refused((int)getxattr(DIR_ "/xattrs","user.test",NULL,0),EACCES))return 4;
	if(!refused(setxattr(DIR_ "/xattrs","user.test","x",1,0),EACCES))return 5;
	return 0;
}

static int unprivileged_security_xattr(void)
{
	char value[sizeof(LABEL_)];
	if (getxattr(DIR_ "/secret", "security.auxlabel", value,
		     sizeof(value)) != sizeof(LABEL_)-1 ||
	    memcmp(value,LABEL_,sizeof(LABEL_)-1))
		return 3;
	if (!refused(setxattr(DIR_ "/secret", "security.auxlabel", "bad", 3, 0),
		     EPERM))
		return 1;
	if (!refused(removexattr(DIR_ "/secret", "security.auxlabel"), EPERM))
		return 2;
	return 0;
}

static int stranger_reads_security_xattr(void)
{
	char value[sizeof(LABEL_)];
	return getxattr(DIR_ "/secret", "security.auxlabel", value,
			sizeof(value)) != sizeof(LABEL_)-1 ||
	       memcmp(value,LABEL_,sizeof(LABEL_)-1);
}

static int root_without_admin(void)
{
	struct __user_cap_header_struct header = { 0x20080522, 0 };
	struct __user_cap_data_struct caps[2] = { { 0 } };
	if (capset(&header, caps))
		return 1;
	if (!refused(setxattr(DIR_ "/secret", "security.auxlabel", "x", 1, 0),
		     EPERM))
		return 2;
	if (!refused(removexattr(DIR_ "/secret", "security.auxlabel"), EPERM))
		return 3;
	return 0;
}

static bool security_xattr_limit(void)
{
	const char *name = "security.large";
	size_t length = XATTR_SIZE_MAX - strlen(name) - 1;
	char *value = malloc(length);
	bool ok;
	if (!value)
		return false;
	memset(value, 'x', length);
	ok = setxattr(DIR_ "/narrow", name, value, length, 0) == 0 &&
	     getxattr(DIR_ "/narrow", name, NULL, 0) == (ssize_t)length &&
	     refused(setxattr(DIR_ "/narrow", "security.other", "x", 1, 0),
		     ENOSPC) &&
	     removexattr(DIR_ "/narrow", name) == 0;
	free(value);
	return ok;
}

static bool invalid_security_xattrs(void)
{
	char name[XATTR_NAME_MAX + 2];
	memset(name, 'x', sizeof(name));
	memcpy(name, "security.", 9);
	name[sizeof(name) - 1] = 0;
	return refused(setxattr(DIR_ "/secret", name, "x", 1, 0), ERANGE) &&
	       refused(setxattr(DIR_ "/secret", "security.", "x", 1, 0),
		       EOPNOTSUPP) &&
	       refused(setxattr(DIR_ "/secret", "security.auxlabel", NULL, 1,
				0),
		       EFAULT);
}

// someone else: may not read, make, change or remove what is not theirs
static int stranger(void){
	if(opens(DIR_ "/secret",O_RDONLY)||errno!=EACCES)return 1;
	if(!refused(access(DIR_ "/secret",R_OK),EACCES))return 2;
	if(access(DIR_ "/secret",F_OK))return 3;
	if(make_file(DIR_ "/mine",0644)>=0||errno!=EACCES)return 4;
	if(!refused(chmod(DIR_ "/secret",0777),EPERM))return 5;
	if(!refused(unlink(DIR_ "/secret"),EACCES))return 6;
	if(!refused(mkdir(DIR_ "/sub",0755),EACCES))return 7;
	if(mode_of(DIR_ "/private/inside")!=(mode_t)-1||errno!=EACCES)return 8;
	if(!refused(chdir(DIR_ "/private"),EACCES))return 9;
	return 0;
}

// the owner: reads and writes it, changes its mode, but gives it to nobody else
static int owner(void){
	acl_entry ent[]={
		{ACL_USER_OBJ,6,ACL_UNDEFINED_ID},{ACL_USER,ACL_READ,OTHER},{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,ACL_READ,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	if(!opens(DIR_ "/secret",O_RDWR))return 1;
	if(chmod(DIR_ "/secret",0640)||mode_of(DIR_ "/secret")!=0640)return 2;
	if(!refused(chown(DIR_ "/secret",0,(gid_t)-1),EPERM))return 3;
	if(!refused(chown(DIR_ "/secret",(uid_t)-1,5),EPERM))return 4;
	if(chown(DIR_ "/secret",(uid_t)-1,SHARED_GROUP)||!owned(DIR_ "/secret",OWNER,SHARED_GROUP))return 5;
	// one more user may read it, which the mask in the group bits says
	if(set_acl(DIR_ "/secret",XATTR_NAME_POSIX_ACL_ACCESS,ent,ARRAY_SIZE(ent))||mode_of(DIR_ "/secret")!=0640)return 6;
	return 0;
}

// someone a list names
static int named(void){
	if(!opens(DIR_ "/secret",O_RDONLY))return 1;
	if(opens(DIR_ "/secret",O_WRONLY)||errno!=EACCES)return 2;
	if(access(DIR_ "/secret",R_OK)||!refused(access(DIR_ "/secret",W_OK),EACCES))return 3;
	return 0;
}

static int named_masked(void){
	return opens(DIR_ "/secret",O_RDONLY)||errno!=EACCES;
}

// in a sticky folder anyone may make names, but only take their own away
static int sticky_maker(void){
	return make_file(DIR_ "/sticky/theirs",0666)<0;
}

static int sticky_other(void){
	if(make_file(DIR_ "/sticky/other",0666))return 1;
	if(!refused(unlink(DIR_ "/sticky/theirs"),EPERM))return 2;
	if(!refused(rename(DIR_ "/sticky/theirs",DIR_ "/sticky/taken"),EPERM))return 3;
	return unlink(DIR_ "/sticky/other")?4:0;
}

static int sticky_root_without_fowner(void){
	struct __user_cap_header_struct header={0x20080522,0};
	struct __user_cap_data_struct caps[2]={{0}};
	if(capget(&header,caps))return 1;
	caps[0].effective&=~(1U<<CAP_FOWNER);
	if(capset(&header,caps))return 2;
	return refused(unlink(DIR_ "/sticky-cap/root"),EPERM)?0:3;
}

static int sticky_nonowner_with_fowner(void){
	struct __user_cap_header_struct header={0x20080522,0};
	struct __user_cap_data_struct caps[2]={{0}};
	if(prctl(PR_SET_KEEPCAPS,1,0,0,0)||setresuid(1002,1002,1002))return 1;
	if(capget(&header,caps))return 2;
	caps[0].effective=1U<<CAP_FOWNER;
	caps[1].effective=0;
	if(capset(&header,caps))return 3;
	return unlink(DIR_ "/sticky-cap/nonowner")?4:0;
}

// a member of a set-group-id folder's group: what it makes takes the folder's group
static int grouped(void){
	if(make_file(DIR_ "/shared/file",0666))return 1;
	if(!owned(DIR_ "/shared/file",OWNER,SHARED_GROUP))return 2;
	if(mkdir(DIR_ "/shared/sub",0777)||!(mode_of(DIR_ "/shared/sub")&S_ISGID))return 3;
	return 0;
}

static const char*probe_mode="--euid-probe";

// what a set-user-id copy of ktest runs as: its owner, or the caller without the bit; or as probe_mode says
static int run_probe(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		char*argv[]={DIR_ "/probe",(char*)probe_mode,NULL},*envp[]={NULL};
		execve(argv[0],argv,envp);
		_exit(255);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return 254;
	return WEXITSTATUS(status);
}

static void*idle_thread(void*arg){
	(void)arg;
	for(;;)pause();
	return NULL;
}

// as run_probe, from a process with another thread going on as before: the bit is not honoured
static int run_probe_shared(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		char*argv[]={DIR_ "/probe",(char*)probe_mode,NULL},*envp[]={NULL};
		pthread_t thread;
		if(pthread_create(&thread,NULL,idle_thread,NULL))_exit(253);
		execve(argv[0],argv,envp);
		_exit(255);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return 254;
	return WEXITSTATUS(status);
}

extern int __clone(int(*entry)(void*),void*stack,int flags,void*arg,
	int*parent_tid,void*tls,int*child_tid);

static int fs_exec_child(void*arg){
	(void)arg;
	char*argv[]={DIR_ "/probe",(char*)probe_mode,NULL},*envp[]={NULL};
	execve(argv[0],argv,envp);
	return 255;
}

static int run_probe_shared_fs(void){
	void*stack=malloc(65536);
	int status=0;
	if(!stack)return 254;
	pid_t pid=__clone(fs_exec_child,(char*)stack+65536,CLONE_FS|SIGCHLD,
		NULL,NULL,NULL,NULL);
	bool ok=pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status);
	free(stack);
	return ok?WEXITSTATUS(status):254;
}

static void rm_rf(const char*path){
	int status;
	pid_t pid=fork();
	if(!pid){
		char*argv[]={"rm","-rf",(char*)path,NULL},*envp[]={NULL};
		execve("/bin/rm",argv,envp);
		_exit(127);
	}
	if(pid>0)waitpid(pid,&status,0);
}

// one who makes a file with no write permission still writes it, through that open only
static int make_readonly(void){
	int fd=open(DIR_ "/sticky/readonly",O_CREAT|O_WRONLY,0444);
	bool wrote=fd>=0&&write(fd,"x",1)==1;
	if(fd>=0)close(fd);
	if(!wrote)return 1;
	return opens(DIR_ "/sticky/readonly",O_WRONLY)||errno!=EACCES?2:0;
}

static bool copy_file(const char*from,const char*to,mode_t mode){
	static char buf[4096];
	ssize_t n=0;
	int in=open(from,O_RDONLY),out=open(to,O_CREAT|O_WRONLY|O_TRUNC,mode);
	bool ok=in>=0&&out>=0;
	while(ok&&(n=read(in,buf,sizeof(buf)))>0)ok=write(out,buf,(size_t)n)==n;
	if(in>=0)close(in);
	if(out>=0)close(out);
	return ok&&n==0;
}

static int in_child(int(*fn)(void));
static const uint32_t file_caps[] = { 0x02000001, 1U << CAP_NET_RAW, 0, 0, 0 };

int ktest_file_caps_probe(void)
{
	int fd = socket(AF_PACKET, SOCK_RAW, 0);
	if (fd < 0)
		return errno == EPERM ? 1 : 2;
	close(fd);
	return 0;
}

int ktest_file_caps_limited_probe(void)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	if (geteuid() != 0 || capget(&header, caps) ||
	    caps[0].effective != (1U << CAP_NET_RAW) ||
	    caps[0].permitted != (1U << CAP_NET_RAW) ||
	    caps[1].effective || caps[1].permitted)
		return 1;
	return ktest_file_caps_probe();
}

int ktest_root_caps_probe(int mode)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	uint32_t raw = 1U << CAP_NET_RAW;
	if (geteuid() || capget(&header, caps)) return 1;
	if (mode == 0)
		return caps[0].effective || caps[0].permitted ||
		       caps[1].effective || caps[1].permitted;
	if (mode == 1)
		return caps[0].effective != raw || caps[0].permitted != raw ||
		       caps[1].effective || caps[1].permitted;
	return !(caps[0].effective & raw) || !(caps[0].permitted & raw) ||
	       !(caps[0].effective & (1U << CAP_SETFCAP));
}

static int root_caps_exec_child(void *arg)
{
	char *const argv[] = { "/bin/ktest", (char *)arg, NULL };
	char *const envp[] = { NULL };
	execve(argv[0], argv, envp);
	return 255;
}

static int root_caps_exec(bool shared, bool retain_raw)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
		struct __user_cap_data_struct caps[2] = { { 0 }, { 0 } };
		void *stack;
		pid_t child;
		if (retain_raw)
			caps[0].effective = caps[0].permitted = 1U << CAP_NET_RAW;
		if (capset(&header, caps)) _exit(250);
		if (!shared) _exit(root_caps_exec_child("--root-caps-full"));
		stack = malloc(65536);
		if (!stack) _exit(251);
		child = __clone(root_caps_exec_child, (char *)stack + 65536,
				CLONE_FS | SIGCHLD,
				retain_raw ? "--root-caps-only-raw" : "--root-caps-empty",
				NULL, NULL, NULL);
		if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status))
			_exit(252);
		_exit(WEXITSTATUS(status));
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

static int root_file_caps_exec(const char *path, bool noroot)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
		struct __user_cap_data_struct caps[2] = { { 0 }, { 0 } };
		char *const argv[] = { (char *)path, noroot ? "--root-caps-only-raw" : "--root-caps-full", NULL };
		char *const envp[] = { NULL };
		if ((noroot && prctl(PR_SET_SECUREBITS, SECBIT_NOROOT, 0, 0, 0)) ||
		    capset(&header, caps)) _exit(250);
		execve(path, argv, envp);
		_exit(255);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

static int file_caps_uid_fixup(const char *path, bool no_fixup)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
		struct __user_cap_data_struct caps[2];
		char *const argv[] = { (char *)path, "--file-caps-probe", NULL };
		char *const envp[] = { NULL };
		if ((no_fixup && prctl(PR_SET_SECUREBITS, SECBIT_NO_SETUID_FIXUP, 0, 0, 0)) ||
		    setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER) ||
		    capget(&header, caps)) _exit(250);
		if (!!(caps[0].effective & (1U << CAP_NET_RAW)) != no_fixup ||
		    !!(caps[0].permitted & (1U << CAP_NET_RAW)) != no_fixup) _exit(251);
		execve(path, argv, envp);
		_exit(255);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

int ktest_file_caps_secure_probe(void)
{
	return getauxval(AT_SECURE) == 1 &&
	       prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) == 0 ? 0 : 1;
}

int ktest_file_caps_effective_probe(const char *mode)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	int signal = -1;
	if (capget(&header, caps) || caps[0].permitted != (1U << CAP_NET_RAW) ||
	    caps[0].effective != (1U << CAP_NET_RAW) || caps[1].permitted || caps[1].effective)
		return 1;
	if (!strcmp(mode, "secure")) return getauxval(AT_SECURE) != 1;
	if (!strcmp(mode, "pdeath")) return prctl(PR_GET_PDEATHSIG, &signal) || signal != 0;
	if (!strcmp(mode, "dumpable")) return prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) != 1;
	return 1;
}

static int execute_effective_only(const char *path, const char *mode)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
		struct __user_cap_data_struct caps[2] = { { 0 }, { 0 } };
		char *const argv[] = { (char *)path, "--file-caps-effective-probe", (char *)mode, NULL };
		char *const envp[] = { NULL };
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
		    setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER)) _exit(250);
		caps[0].permitted = 1U << CAP_NET_RAW;
		if (capset(&header, caps) || prctl(PR_SET_DUMPABLE, 1, 0, 0, 0) ||
		    prctl(PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0)) _exit(251);
		execve(path, argv, envp);
		_exit(255);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

static int execute_file_caps_mode(const char *path, bool no_new_privs, const char *mode)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		char *const argv[] = { (char *)path, (char *)mode, NULL };
		char *const envp[] = { NULL };
		if (setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER))
			_exit(252);
		if (no_new_privs && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
			_exit(253);
		execve(path, argv, envp);
		_exit(255);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return 254;
	return WEXITSTATUS(status);
}

int ktest_execute_file_caps(const char *path, bool no_new_privs)
{
	return execute_file_caps_mode(path, no_new_privs, "--file-caps-probe");
}

#define execute_file_caps ktest_execute_file_caps

static int no_setfcap(void)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	if (capget(&header, caps))
		return 1;
	caps[0].effective &= ~(1U << CAP_SETFCAP);
	caps[0].permitted &= ~(1U << CAP_SETFCAP);
	if (capset(&header, caps))
		return 2;
	return refused(setxattr(DIR_ "/cap-probe", "security.capability",
				file_caps, sizeof(file_caps), 0), EPERM) ? 0 : 3;
}

static int ambient_exec_child(void *arg)
{
	const char *path = arg;
	char *const argv[] = { (char *)path, "--file-caps-probe", NULL };
	char *const envp[] = { NULL };
	execve(path, argv, envp);
	return 255;
}

static int execute_with_ambient(const char *path, bool no_new_privs, bool shared)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	int status;
	pid_t pid = fork();
	if (!pid) {
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
		    setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER) ||
		    capget(&header, caps))
			_exit(250);
		caps[0].inheritable |= 1U << CAP_NET_RAW;
		if (capset(&header, caps) ||
		    prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_NET_RAW, 0, 0) ||
		    (no_new_privs && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)))
			_exit(251);
		if (shared) {
			void *stack = malloc(65536);
			pid_t child;
			int child_status;
			if (!stack) _exit(252);
			child = __clone(ambient_exec_child, (char *)stack + 65536,
					CLONE_FS | SIGCHLD, (void *)path, NULL, NULL, NULL);
			if (child < 0 || waitpid(child, &child_status, 0) != child ||
			    !WIFEXITED(child_status)) _exit(253);
			_exit(WEXITSTATUS(child_status));
		}
		_exit(ambient_exec_child((void *)path));
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return 254;
	return WEXITSTATUS(status);
}

static int execute_with_inheritable(const char *path, bool include_cap)
{
	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct caps[2];
	int status;
	pid_t pid = fork();
	if (!pid) {
		char *const argv[] = { (char *)path, "--file-caps-probe", NULL };
		char *const envp[] = { NULL };
		if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
		    setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER) ||
		    capget(&header, caps)) _exit(250);
		if (include_cap) caps[0].inheritable |= 1U << CAP_NET_RAW;
		else caps[0].inheritable &= ~(1U << CAP_NET_RAW);
		if (capset(&header, caps)) _exit(251);
		execve(path, argv, envp);
		_exit(255);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

static int execute_without_bounding(const char *path)
{
	int status;
	pid_t pid = fork();
	if (!pid) {
		char *const argv[] = { (char *)path, "--file-caps-probe", NULL };
		char *const envp[] = { NULL };
		if (prctl(PR_CAPBSET_DROP, CAP_NET_RAW, 0, 0, 0) ||
		    setresgid(OWNER, OWNER, OWNER) || setresuid(OWNER, OWNER, OWNER)) _exit(250);
		execve(path, argv, envp);
		_exit(errno == EPERM ? 0 : 1);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 254;
	return WEXITSTATUS(status);
}

static int shared_map_write(bool protect_first)
{
	int fd = open(DIR_ "/cap-probe", O_RDWR);
	volatile char *map;
	if (fd < 0) return 1;
	map = mmap(NULL, 4096, PROT_READ | (protect_first ? 0 : PROT_WRITE), MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return 2;
	if (protect_first && mprotect((void *)map, 4096, PROT_READ | PROT_WRITE)) return 3;
	map[0] = map[0];
	if (munmap((void *)map, 4096)) return 4;
	return 0;
}

static int shared_map_direct(void) { return shared_map_write(false); }
static int shared_map_protect(void) { return shared_map_write(true); }

static bool mapped_writer_blocks_caps(const char *path)
{
	int fd = open(path, O_RDWR);
	void *map;
	bool blocked;
	if (fd < 0) return false;
	map = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return false;
	blocked = refused(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0), ETXTBSY);
	return munmap(map, 4096) == 0 && blocked;
}

static bool private_map_preserves_caps(const char *path)
{
	int fd = open(path, O_RDONLY);
	volatile char *map;
	bool preserved;
	if (fd < 0) return false;
	map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return false;
	map[0] = map[0];
	preserved = getxattr(path, "security.capability", NULL, 0) == sizeof(file_caps);
	return munmap((void *)map, 4096) == 0 && preserved;
}

static bool transfer_clears_caps(const char *path, bool send)
{
	/* copy_file_range() stays within one filesystem and /bin may be KIFS. */
	const char *source = DIR_ "/cap-source";
	int input = copy_file("/bin/ktest", source, 0644) ? open(source, O_RDONLY) : -1;
	int output = open(path, O_WRONLY);
	intn_t result = -1;
	if (input >= 0 && output >= 0) {
#if defined(__x86_64__)
		result = send ? syscall(40, output, input, 0, 1, 0, 0) :
			syscall(326, input, 0, output, 0, 1, 0);
#else
		result = send ? syscall(71, output, input, 0, 1, 0, 0) :
			syscall(285, input, 0, output, 0, 1, 0);
#endif
	}
	if (input >= 0) close(input);
	if (output >= 0) close(output);
	return result == 1 && getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA;
}

static void test_file_caps(void)
{
	const char *path = DIR_ "/cap-probe";
	const char *mounted = DIR_ "/cap-mount";
	const char *nosuid_path = DIR_ "/cap-mount/probe";
	uint32_t malformed[] = { 0x04000001, 1U << CAP_NET_RAW, 0, 0, 0 };
	uint32_t version3[] = { 0x03000001, 1U << CAP_NET_RAW, 0, 0, 0, 0 };
	uint32_t empty_caps[] = { 0x02000000, 0, 0, 0, 0 };
	uint32_t nonempty_caps[] = { 0x02000000, 1U << CAP_NET_BIND_SERVICE, 0, 0, 0 };
	uint32_t inheritable_caps[] = { 0x02000001, 0, 1U << CAP_NET_RAW, 0, 0 };
	int fd;
	bool prepared = copy_file("/bin/ktest", path, 0755);
	check(prepared, "prepare a file capabilities executable");
#ifdef CONFIG_KIFS_BUILTIN
	check(getxattr("/bin/file-cap-probe", "security.capability", NULL, 0) == sizeof(file_caps) &&
	      execute_file_caps("/bin/file-cap-probe", false) == 0,
	      "kifs executable supplies immutable file capabilities");
#endif
	check(in_child(no_setfcap) == 0, "setting file capabilities requires CAP_SETFCAP");
	check(refused(setxattr(path, "security.capability", file_caps,
			       sizeof(file_caps) - 1, 0), EINVAL) &&
	      refused(setxattr(path, "security.capability", malformed,
			       sizeof(malformed), 0), EINVAL),
	      "reject malformed file capability values");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0,
	      "set cap_net_raw on an executable");
	check(root_caps_exec(false, false) == 0, "unshared root exec restores capabilities");
	check(root_caps_exec(true, false) == 0, "CLONE_FS root exec cannot restore dropped capabilities");
	check(root_caps_exec(true, true) == 0, "CLONE_FS root exec retains only previously permitted capabilities");
	check(root_file_caps_exec(path, false) == 0, "root override includes capabilities beyond file caps");
	check(root_file_caps_exec(path, true) == 0, "SECURE_NOROOT limits root exec to file capabilities");
	check(file_caps_uid_fixup(path, false) == 0, "setuid fixup drops capabilities before file caps exec");
	check(file_caps_uid_fixup(path, true) == 0, "NO_SETUID_FIXUP preserves capabilities before file caps exec");
	check(execute_file_caps(path, false) == 0,
	      "file capabilities permit uid 1000 to open AF_PACKET");
	check(execute_without_bounding(path) == 0,
	      "effective file capability outside bounding set rejects exec with EPERM");
	check(setxattr(path, "security.capability", inheritable_caps, sizeof(inheritable_caps), 0) == 0 &&
	      execute_with_inheritable(path, true) == 0 && execute_with_inheritable(path, false) == 1 &&
	      setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0,
	      "file inheritable capabilities require intersection with process inheritable");
	check(execute_file_caps_mode(path, false, "--file-caps-secure-probe") == 0,
	      "file capability elevation sets AT_SECURE and clears dumpability");
	check(execute_effective_only(path, "secure") == 0,
	      "effective-only file capability sets AT_SECURE");
	check(execute_effective_only(path, "pdeath") == 0,
	      "effective-only file capability clears parent-death signal");
	check(execute_effective_only(path, "dumpable") == 0,
	      "effective-only file capability retains dumpability");
	check(getxattr(path, "security.capability", NULL, 0) == sizeof(file_caps) &&
	      execute_file_caps(path, true) == 1,
	      "no_new_privs prevents file capabilities from elevating");
	check(mkdir(mounted, 0755) == 0 &&
	      mount("tmpfs", mounted, "tmpfs", MS_NOSUID, NULL) == 0 &&
	      copy_file("/bin/ktest", nosuid_path, 0755) &&
	      setxattr(nosuid_path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      execute_file_caps(nosuid_path, false) == 1,
	      "nosuid prevents file capabilities from elevating");
	check(umount(mounted) == 0, "unmount file capabilities fixture");
	fd = open(path, O_WRONLY | O_APPEND);
	check(fd >= 0 && getxattr(path, "security.capability", NULL, 0) == sizeof(file_caps) &&
	      write(fd, "x", 1) == 1 &&
	      getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA,
	      "writing a file clears its capabilities");
	if (fd >= 0)
		close(fd);
	check(copy_file("/bin/ktest", path, 0755) && chmod(path, 0777) == 0 &&
	      setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      private_map_preserves_caps(path), "private mmap writes preserve file capabilities");
	check(mapped_writer_blocks_caps(path),
	      "shared writable-capable mapping blocks capability installation until unmap");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      as(OWNER, OWNER, shared_map_direct) == 0 &&
	      getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA &&
	      execute_file_caps(path, false) == 1,
	      "unprivileged shared mmap write clears capabilities and prevents elevation");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      as(OWNER, OWNER, shared_map_protect) == 0 &&
	      getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA &&
	      execute_file_caps(path, false) == 1,
	      "shared mmap made writable by mprotect clears capabilities");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      truncate(path, 4096) == 0 &&
	      getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA,
	      "truncate clears file capabilities");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      transfer_clears_caps(path, false), "copy_file_range clears destination capabilities");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      transfer_clears_caps(path, true), "sendfile clears destination capabilities");
	check(chmod(path, 0755) == 0, "restore file capability fixture mode");
	check(copy_file("/bin/ktest", path, 0755) &&
	      setxattr(path, "security.capability", version3, sizeof(version3), 0) == 0 &&
	      execute_file_caps(path, false) == 0,
	      "revision 3 rootid zero grants file capabilities");
	version3[5] = 1000;
	check(setxattr(path, "security.capability", version3, sizeof(version3), 0) == 0 &&
	      execute_file_caps(path, false) == 1,
	      "revision 3 rootid outside the initial namespace root is ignored");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      chmod(path, 04755) == 0 &&
	      execute_file_caps_mode(path, false, "--file-caps-limited-probe") == 0,
	      "setuid root with file capabilities uses only the file capability set");
	check(chmod(path, 0755) == 0 &&
	      setxattr(path, "security.capability", empty_caps, sizeof(empty_caps), 0) == 0 &&
	      execute_with_ambient(path, false, false) == 1 &&
	      execute_with_ambient(path, true, false) == 1,
	      "file capabilities clear ambient capabilities even with no_new_privs");
	check(execute_with_ambient(path, false, true) == 1,
	      "shared exec clears ambient capabilities for empty file capabilities");
	check(setxattr(path, "security.capability", nonempty_caps, sizeof(nonempty_caps), 0) == 0 &&
	      execute_with_ambient(path, false, true) == 1,
	      "shared exec clears ambient capabilities for nonempty file capabilities");
	check(removexattr(path, "security.capability") == 0 &&
	      chmod(path, 0755) == 0 && execute_with_ambient(path, true, false) == 0,
	      "no_new_privs preserves ambient capabilities for an unprivileged executable");
	check(chmod(path, 04755) == 0 && execute_with_ambient(path, true, false) == 1,
	      "ignored setuid clears ambient capabilities with no_new_privs");
	check(execute_with_ambient(path, false, true) == 1,
	      "ignored setuid clears ambient capabilities with shared state");
	check(setxattr(path, "security.capability", file_caps, sizeof(file_caps), 0) == 0 &&
	      chown(path, OWNER, OWNER) == 0 && owned(path, OWNER, OWNER) &&
	      getxattr(path, "security.capability", NULL, 0) < 0 && errno == ENODATA,
	      "changing ownership clears file capabilities");
}

static bool replace_interpreter(const char*replacement,char*original,size_t capacity){
#if __SIZEOF_POINTER__==8
	Elf64_Ehdr header;
	Elf64_Phdr program;
#else
	Elf32_Ehdr header;
	Elf32_Phdr program;
#endif
	struct stat status;
	int fd=open(DIR_ "/probe",O_RDWR);
	bool ok=false;
	if(fd<0)return false;
	if(fstat(fd,&status)||pread(fd,&header,sizeof(header),0)!=sizeof(header)||
		memcmp(header.e_ident,ELFMAG,SELFMAG)||header.e_phentsize!=sizeof(program))
		goto done;
	for(unsigned index=0;index<header.e_phnum;index++){
		off_t offset=(off_t)header.e_phoff+(off_t)index*sizeof(program);
		if(pread(fd,&program,sizeof(program),offset)!=sizeof(program))break;
		if(program.p_type!=PT_INTERP)continue;
		if(!program.p_filesz||program.p_filesz>=capacity||
			pread(fd,original,program.p_filesz,program.p_offset)!=program.p_filesz)
			break;
		original[program.p_filesz]=0;
		if(!memchr(original,0,program.p_filesz))break;
		program.p_offset=status.st_size;
		program.p_filesz=strlen(replacement)+1;
		ok=pwrite(fd,replacement,program.p_filesz,program.p_offset)==program.p_filesz&&
			pwrite(fd,&program,sizeof(program),offset)==sizeof(program);
		break;
	}
done:
	close(fd);
	return ok;
}

// a member of the group writes a set-user-id program it may write: it runs as nobody else after
static int writes_program(void){
	int fd=open(DIR_ "/probe",O_WRONLY|O_APPEND);
	bool wrote=fd>=0&&write(fd,"",1)==1;
	if(fd>=0)close(fd);
	if(!wrote)return 1;
	return mode_of(DIR_ "/probe")&S_ISUID?2:0;
}

// a folder named with O_PATH, never opened for reading, is not listed through it
static int lists_unreadable(void){
	char buf[512];
	int fd=open(DIR_ "/private",O_PATH|O_DIRECTORY);
	ssize_t n;
	if(fd<0)return 1;
	n=getdents64(fd,buf,sizeof(buf));
	close(fd);
	if(n>=0||errno!=EACCES)return 2;
	return 0;
}

// a folder opened for reading by root is listed after root is given up, as it was checked then
static int lists_after_dropping(void){
	char buf[512];
	int fd=open(DIR_ "/private",O_RDONLY|O_DIRECTORY);
	ssize_t n;
	if(fd<0)return 1;
	if(setresuid(OTHER,OTHER,OTHER))return 2;
	n=getdents64(fd,buf,sizeof(buf));
	close(fd);
	return n>0?0:3;
}

static int in_child(int(*fn)(void)){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(fn());
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// what is mounted decides what runs as whom: not a user's to do
static int mounts(void){
	if(mount("tmpfs",DIR_ "/sticky","tmpfs",0,NULL)>=0||errno!=EPERM)return 1;
	if(umount2("/run",0)>=0||errno!=EPERM)return 2;
	return 0;
}

// root put aside for a user with root still saved, then a program run: it cannot have root back
static int exec_drops_saved(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		char*argv[]={"/bin/ktest","--seteuid-probe",NULL},*envp[]={NULL};
		if(setresuid(OTHER,OTHER,0))_exit(3);
		execve(argv[0],argv,envp);
		_exit(4);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// the toolbox's chmod, chown, chgrp, getfacl and setfacl, as a script
static void test_tools(void){
	static const char script[]=
		"umask 022; d=" DIR_ "/tools; mkdir -p $d || exit 1; cd $d || exit 2; "
		"printf x > f; chmod 640 f || exit 3; stat -c %a f > m; echo 640 > w; cmp -s m w || exit 3; "
		"chmod g+w,o+r f || exit 4; stat -c %a f > m; echo 664 > w; cmp -s m w || exit 4; "
		"chown 1000:50 f || exit 5; stat -c '%u %g' f > m; echo '1000 50' > w; cmp -s m w || exit 5; "
		"chgrp 0 f || exit 6; stat -c %g f > m; echo 0 > w; cmp -s m w || exit 6; "
		"mkdir -p t/a && printf y > t/a/b && chmod -R 700 t || exit 7; "
		"stat -c %a t/a/b > m; echo 700 > w; cmp -s m w || exit 7; "
		"setfacl -m u:1001:r,g:60:rw f || exit 8; "
		"getfacl f > out || exit 9; "
		"printf '# file: f\\n# owner: 1000\\n# group: 0\\nuser::rw-\\nuser:1001:r--\\ngroup::rw-\\n"
		"group:60:rw-\\nmask::rw-\\nother::r--\\n\\n' > want; cmp -s out want || exit 10; "
		"chmod 604 f || exit 11; getfacl -a f > out; grep -qF 'user:1001:r--\t#effective:---' out || exit 11; "
		// with no named entries left there is no mask, and the owning group's entry is the group bits again
		"setfacl -x u:1001,g:60 f && getfacl -a f > out && "
		"printf '# file: f\\n# owner: 1000\\n# group: 0\\nuser::rw-\\ngroup::rw-\\nother::r--\\n\\n' > want && "
		"cmp -s out want || exit 12; "
		"setfacl -b f || exit 13; stat -c %a f > m; echo 664 > w; cmp -s m w || exit 13; "
		"setfacl -d -m g:60:rx t || exit 14; getfacl -d t > out; grep -qF 'group:60:r-x' out || exit 15; "
		"setfacl -k t || exit 16; getfacl -d t > out; grep -qF 'group:60' out; [ $? -eq 1 ] || exit 16; "
		// what a link in the tree points at, outside it, is left as it was
		"printf z > outside && chmod 600 outside && ln -s ../../outside t/a/out && mkdir t/a/c || exit 17; "
		"chmod -R 755 t && chown -R 1000 t || exit 17; "
		"stat -c '%a %u' outside > m; echo '600 0' > w; cmp -s m w || exit 18; "
		"stat -c '%a %u' t/a/c > m; echo '755 1000' > w; cmp -s m w || exit 19";
	char*argv[]={"/bin/sh","-c",(char*)script,NULL},*envp[]={"PATH=/bin:/sbin",NULL};
	int status=0;
	pid_t pid=fork();
	if(!pid){
		execve(argv[0],argv,envp);
		_exit(127);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))status=-1;
	else status=WEXITSTATUS(status);
	if(status)printf("  the permission tools failed at %d\n",status);
	check(!status,"chmod, chown, chgrp, getfacl and setfacl change and show what they should");
}

void test_fsperm(void){
	acl_entry dflt[]={
		{ACL_USER_OBJ,7,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,5,ACL_UNDEFINED_ID},{ACL_GROUP,7,60},
		{ACL_MASK,7,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	char names[128];
	ssize_t len;
	mode_t old;
	struct stat kifs_keys,root_keys;
	printf("ktest: file permissions\n");
	if(stat("/kifs/etc/adb/adb_keys",&kifs_keys)==0){
		check(stat("/etc/adb/adb_keys",&root_keys)==0&&
			kifs_keys.st_uid==0&&kifs_keys.st_gid==999&&(kifs_keys.st_mode&07777)==0640&&
			root_keys.st_uid==0&&root_keys.st_gid==999&&(root_keys.st_mode&07777)==0640,
			"KIFS and its root alias apply the adb key policy");
	}
	rm_rf(DIR_);
	old=umask(022);
	check(mkdir(DIR_,0777)==0&&mode_of(DIR_)==0755,"the umask takes bits from a new folder");
	check(make_file(DIR_ "/secret",0666)==0&&mode_of(DIR_ "/secret")==0644,"and from a new file");
	test_file_caps();
	check(make_file(DIR_ "/xattrs",0600)==0,"create a file for general xattrs");
	check(setxattr(DIR_ "/xattrs","user.test","one",3,XATTR_CREATE)==0,
		"tmpfs stores a user xattr");
	check(refused(setxattr(DIR_ "/xattrs","user.test","two",3,XATTR_CREATE),EEXIST),
		"creating an existing xattr fails");
	check(setxattr(DIR_ "/xattrs","user.test","two",3,XATTR_REPLACE)==0&&
		getxattr(DIR_ "/xattrs","user.test",names,sizeof(names))==3&&
		!memcmp(names,"two",3),"replacing a user xattr changes its value");
	check(setxattr(DIR_ "/xattrs","trusted.test","private",7,0)==0&&
		getxattr(DIR_ "/xattrs","trusted.test",names,sizeof(names))==7,
		"a privileged caller can store a trusted xattr");
	check_as(OTHER,unprivileged_general_xattr,
		"unprivileged callers cannot access trusted xattrs or bypass user DAC");
	check(removexattr(DIR_ "/xattrs","trusted.test")==0,
		"a privileged caller can remove a trusted xattr");
	check(removexattr(DIR_ "/xattrs","user.test")==0&&
		refused((int)getxattr(DIR_ "/xattrs","user.test",NULL,0),ENODATA),
		"removing a user xattr removes its value");
	check(umask(077)==022&&make_file(DIR_ "/narrow",0666)==0&&mode_of(DIR_ "/narrow")==0600,"umask says what it was");
	umask(022);
	check(chmod(DIR_ "/secret",0600)==0&&mode_of(DIR_ "/secret")==0600,"root changes a mode");
	check(real_uid_access(),"access uses real UID capabilities when effective UID is root");
	check(chown(DIR_ "/secret",OWNER,OWNER)==0&&owned(DIR_ "/secret",OWNER,OWNER),"root gives a file away");
	check(setxattr(DIR_ "/secret", "security.auxlabel",LABEL_,sizeof(LABEL_)-1,0) == 0,
	      "privileged caller sets a security label");
	check(getxattr(DIR_ "/secret", "security.auxlabel", names,
		       sizeof(names)) == sizeof(LABEL_)-1 &&
		      !memcmp(names,LABEL_,sizeof(LABEL_)-1),
	      "security label reads back");
	check_as(OWNER, unprivileged_security_xattr,
		 "unprivileged owner cannot change a security label");
	check_as(OTHER, stranger_reads_security_xattr,
		 "security xattrs can be read without file data permission");
	check(in_child(root_without_admin) == 0,
	      "root without CAP_SYS_ADMIN cannot change a security label");
	check(refused(setxattr(DIR_ "/secret", "security.auxlabel",LABEL_,sizeof(LABEL_)-1,
			       XATTR_CREATE),
		      EEXIST) &&
		      refused(setxattr(DIR_ "/secret", "security.missing", "x",
				       1, XATTR_REPLACE),
			      ENODATA) &&
		      refused(setxattr(DIR_ "/secret", "security.auxlabel", LABEL_,
				       sizeof(LABEL_)-1, XATTR_CREATE | XATTR_REPLACE),
			      EEXIST) &&
		      refused(setxattr(DIR_ "/secret", "security.missing", "x",
				       1, XATTR_CREATE | XATTR_REPLACE),
			      ENODATA),
	      "security xattr create and replace flags are checked");
	check(refused((int)getxattr(DIR_ "/secret", "security.auxlabel", names,
				    1),
		      ERANGE) &&
		      getxattr(DIR_ "/secret", "security.auxlabel", NULL, 0) ==
			      sizeof(LABEL_)-1,
	      "security xattr size checks");
	check(refused(setxattr(DIR_ "/secret", "security.auxlabel", "x",
			       XATTR_SIZE_MAX + 1, 0),
		      E2BIG),
	      "oversized security xattrs are refused before copying");
	check(security_xattr_limit(),
	      "tmpfs enforces the per-inode xattr storage limit");
	check(invalid_security_xattrs(),
	      "security xattr names and value pointers are checked");
	check(setxattr(DIR_ "/secret", "security.empty", NULL, 0, 0) == 0 &&
		      getxattr(DIR_ "/secret", "security.empty", NULL, 0) ==
			      0 &&
		      removexattr(DIR_ "/secret", "security.empty") == 0,
	      "empty security xattrs are distinct from absent ones");
	check(setxattr(DIR_ "/secret", "security.auxlabel",NEW_LABEL_,sizeof(NEW_LABEL_)-1,
		       XATTR_REPLACE) == 0 &&
		      getxattr(DIR_ "/secret", "security.auxlabel", names,
		       sizeof(names)) == sizeof(NEW_LABEL_)-1 &&
		      !memcmp(names,NEW_LABEL_,sizeof(NEW_LABEL_)-1),
	      "security xattr replacement is visible");
	len = listxattr(DIR_ "/secret", names, sizeof(names));
	check(len > 0 && memmem(names, (size_t)len, "security.auxlabel",
				sizeof("security.auxlabel")) != NULL,
	      "security xattr appears in the list");
	check(removexattr(DIR_ "/secret", "security.auxlabel") == 0,
	      "privileged caller removes a security label");
	check(mkdir(DIR_ "/private",0700)==0&&make_file(DIR_ "/private/inside",0644)==0,"a private folder");
	check_as(OTHER,stranger,"others may not read, make, change, remove or search what is not theirs");
	check_as(OWNER,owner,"its owner reads, writes and changes it, but cannot give it away");
	len=listxattr(DIR_ "/secret",names,sizeof(names));
	check(len==(ssize_t)sizeof(XATTR_NAME_POSIX_ACL_ACCESS)&&!strcmp(names,XATTR_NAME_POSIX_ACL_ACCESS),"its list is listed");
	check(getxattr(DIR_ "/secret",XATTR_NAME_POSIX_ACL_ACCESS,NULL,0)==(ssize_t)posix_acl_xattr_size(5),"and as long as its entries");
	check_as(OTHER,named,"a user the list names reads, as the list and mask say");
	check(chmod(DIR_ "/secret",0600)==0,"the mask is the group bits");
	check_as(OTHER,named_masked,"which take what the list gives away again");
	check(removexattr(DIR_ "/secret",XATTR_NAME_POSIX_ACL_ACCESS)==0&&
		refused((int)getxattr(DIR_ "/secret",XATTR_NAME_POSIX_ACL_ACCESS,NULL,0),ENODATA),"a list goes");
	check(make_file(DIR_ "/acl-flags",0600)==0,"create an ACL flags fixture");
	check(refused(set_acl_flags(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS,dflt,ARRAY_SIZE(dflt),XATTR_REPLACE),ENODATA),
		"replacing an absent ACL reports ENODATA");
	check(set_acl_flags(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS,dflt,ARRAY_SIZE(dflt),XATTR_CREATE)==0,
		"create an absent ACL with XATTR_CREATE");
	check(refused(set_acl_flags(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS,dflt,ARRAY_SIZE(dflt),XATTR_CREATE),EEXIST),
		"creating an existing ACL reports EEXIST");
	check(set_acl_flags(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS,dflt,ARRAY_SIZE(dflt),XATTR_REPLACE)==0,
		"replace an existing ACL with XATTR_REPLACE");
	check(removexattr(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS)==0&&
		refused(removexattr(DIR_ "/acl-flags",XATTR_NAME_POSIX_ACL_ACCESS),ENODATA),
		"removing an absent ACL reports ENODATA");
	struct stat unsupported;
	if(!stat("/kifs",&unsupported)){
		check(refused((int)getxattr("/kifs",XATTR_NAME_POSIX_ACL_ACCESS,NULL,0),EOPNOTSUPP),
			"unsupported filesystems reject ACL reads");
		check(refused(setxattr("/kifs",XATTR_NAME_POSIX_ACL_ACCESS,"",0,XATTR_REPLACE),EOPNOTSUPP),
			"unsupported filesystems reject ACL replacement");
		check(refused(removexattr("/kifs",XATTR_NAME_POSIX_ACL_ACCESS),EOPNOTSUPP),
			"unsupported filesystems reject ACL removal");
	}
	// sticky
	check(mkdir(DIR_ "/sticky",0777)==0&&chmod(DIR_ "/sticky",01777)==0,"a sticky folder");
	check_as(OWNER,sticky_maker,"anyone makes names in a sticky folder");
	check_as(OTHER,sticky_other,"but takes only their own away");
	check(unlink(DIR_ "/sticky/theirs")==0,"root takes anything away");
	check(mkdir(DIR_ "/sticky-cap",0777)==0&&chmod(DIR_ "/sticky-cap",01777)==0&&
		make_file(DIR_ "/sticky-cap/root",0666)==0&&
		make_file(DIR_ "/sticky-cap/nonowner",0666)==0&&
		chown(DIR_ "/sticky-cap/root",OTHER,OTHER)==0&&
		chown(DIR_ "/sticky-cap/nonowner",OTHER,OTHER)==0&&
		chown(DIR_ "/sticky-cap",OWNER,OWNER)==0,"prepare sticky capability fixtures");
	check(in_child(sticky_root_without_fowner)==0,"root without CAP_FOWNER cannot delete another owner's file");
	check(in_child(sticky_nonowner_with_fowner)==0,"CAP_FOWNER permits a nonowner to delete a sticky file");
	// set-group-id folder
	check(mkdir(DIR_ "/shared",0777)==0&&chown(DIR_ "/shared",0,SHARED_GROUP)==0&&chmod(DIR_ "/shared",02777)==0,
		"a set-group-id folder");
	check_as(OWNER,grouped,"what is made in it takes its group, and folders its bit");
	// default list
	check(mkdir(DIR_ "/inherit",0755)==0&&
		set_acl(DIR_ "/inherit",XATTR_NAME_POSIX_ACL_DEFAULT,dflt,ARRAY_SIZE(dflt))==0,"a folder takes a default list");
	check(make_file(DIR_ "/inherit/file",0666)==0&&mode_of(DIR_ "/inherit/file")==0660&&
		getxattr(DIR_ "/inherit/file",XATTR_NAME_POSIX_ACL_ACCESS,NULL,0)>0,
		"a new file takes its access list from it, the umask left out");
	check(mkdir(DIR_ "/inherit/sub",0777)==0&&
		getxattr(DIR_ "/inherit/sub",XATTR_NAME_POSIX_ACL_DEFAULT,NULL,0)==(ssize_t)posix_acl_xattr_size(5),
		"and a new folder its default list as well");
	check(refused(set_acl(DIR_ "/secret",XATTR_NAME_POSIX_ACL_DEFAULT,dflt,ARRAY_SIZE(dflt)),EACCES),"only a folder has a default list");
	check_as(OWNER,make_readonly,"an open that makes a file writes it whatever its mode, and only that open");
	// set-user-id
	check(copy_file("/bin/ktest",DIR_ "/probe",0755)&&chown(DIR_ "/probe",OWNER,OWNER)==0,"a copy of ktest");
	check(as(OTHER,OTHER,run_probe)==(OTHER&0xFF),"without the set-user-id bit it runs as its caller");
	check(chmod(DIR_ "/probe",04755)==0&&as(OTHER,OTHER,run_probe)==(OWNER&0xFF),"with it, as its owner");
	probe_mode="--secure-probe";
	check(as(OTHER,OTHER,run_probe)==1,"told AT_SECURE, so a dynamic linker takes nothing from whoever ran it");
	probe_mode="--dumpable-probe";
	check(as(OTHER,OTHER,run_probe)==1,"a set-user-id exec stays non-dumpable");
	check(as(OWNER,OWNER,run_probe)==0,"and not when its owner runs it, gaining nothing");
	check(as(OTHER,OTHER,run_probe_shared)==0,"nor when its caller shares its state, the bit not honoured then");
	probe_mode="--euid-probe";
	check(as(OTHER,OTHER,run_probe_shared)==(OTHER&0xFF),"which runs it as its caller");
	check(as(OTHER,OTHER,run_probe_shared_fs)==(OTHER&0xFF),
		"CLONE_FS prevents set-id elevation while a filesystem context is shared");
	probe_mode="--secure-probe";
	check(as(OTHER,OTHER,run_probe_shared_fs)==0,"CLONE_FS suppresses secure exec credentials");
	probe_mode="--dumpable-probe";
	check(chmod(DIR_ "/probe",0111)==0&&as(OTHER,OTHER,run_probe)==1,
		"an executable its caller cannot read is nondumpable");
	probe_mode="--euid-probe";
	check(as(OTHER,OTHER,run_probe)==(OTHER&0xFF),"execute-only image keeps caller credentials");
	check(chmod(DIR_ "/probe",04755)==0,"restore the set-id executable fixture");
	check(chown(DIR_ "/probe",OTHER,(gid_t)-1)==0&&!(mode_of(DIR_ "/probe")&S_ISUID),"giving it away takes the bit away");
	check(chown(DIR_ "/probe",OWNER,SHARED_GROUP)==0&&chmod(DIR_ "/probe",04775)==0,"a set-user-id program its group may write");
	check_as(OTHER,writes_program,"written by one of the group, it runs as its owner no more");
	check_as(OTHER,lists_unreadable,"a folder may not be listed through a descriptor that only names it");
	check(in_child(lists_after_dropping)==0,"but one opened for reading is listed whoever lists it later");
	check_as(OTHER,mounts,"a user neither mounts nor unmounts");
	check(exec_drops_saved()==0,"a program run after root was put aside cannot take it back");
	check(chmod(DIR_ "/probe",0644)==0&&as(OTHER,OTHER,run_probe)==255,"and nobody runs what nobody may execute");
	test_tools();
	char interpreter[256];
	bool prepared=copy_file("/bin/ktest",DIR_ "/probe",0755)&&
		chmod(DIR_ "/probe",0755)==0&&
		replace_interpreter(DIR_ "/ldso",interpreter,sizeof(interpreter))&&
		copy_file(interpreter,DIR_ "/ldso",0755);
	check(prepared,"prepare a readable executable with a private ELF interpreter");
	probe_mode="--dumpable-probe";
	check(prepared&&as(OTHER,OTHER,run_probe)==0,"a readable ELF interpreter permits dumpability");
	check(prepared&&chmod(DIR_ "/ldso",0111)==0&&as(OTHER,OTHER,run_probe)==1,
		"an unreadable ELF interpreter makes its executable nondumpable");
	umask(old);
	rm_rf(DIR_);
}
