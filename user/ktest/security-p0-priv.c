#include<errno.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdc/syscall.h>
#include<sys/syscall.h>
#include<sys/resource.h>
#include<sys/reboot.h>
#include<sys/klog.h>
#include<sys/prctl.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<sys/timex.h>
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
#define SYS_sched_setscheduler 119
#define SYS_sched_setattr 274
#define SYS_capset 91
#define SYS_capget 90
#endif
#define REBOOT_CAD_OFF 0
#define CAP_VERSION 0x20080522U
#define SCHED_OTHER 0
#define SCHED_IDLE 5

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
	pid_t child=fork();
	if(child==0){
		raise(SIGSTOP);
		_exit(0);
	}
	if(child<=0||waitpid(child,&status,WUNTRACED)!=child||
		!WIFSTOPPED(status))return false;
	bool ok=drop_capabilities(0);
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
	return waitpid(child,&status,0)==child&&ok&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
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
