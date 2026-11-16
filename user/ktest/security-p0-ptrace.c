#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<stdc/syscall.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include<sys/uio.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<signal.h>
#include<unistd.h>
#include<ipcbus.h>
#define CAP_VERSION 0x20080522U
#define CAP_SYS_PTRACE 19
#define CAP_NET_ADMIN 12
#define CAP_PERFMON 38
#define PTRACE_ATTACH 16
#define CLONE_SIGHAND 0x00000800UL
#define PERF_ATTR_DISABLED (1ULL<<0)
#define PERF_ATTR_EXCLUDE_KERNEL (1ULL<<5)
#define PERF_SAMPLE_IP (1ULL<<0)
#define CLONE_VM 0x00000100UL

extern int __clone(
	int(*entry)(void*),void*stack,int flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);

extern void ktest_check(bool ok,const char*what);
extern void ktest_skip(const char*what);
#define check ktest_check

enum target_kind{MATCHING_IDS,MIXED_UIDS,MIXED_GIDS,NONDUMPABLE,PTRACE_CAP,
	CAP_TARGET,ROOT_NO_CAPS,PERMITTED_MATCH};

static bool proc_stat_hides_mm(pid_t child);

static bool caps_only(uint64_t bits)
{
	struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
	struct {
		uint32_t effective, permitted, inheritable;
	} caps[2] = {
		{ (uint32_t)bits, (uint32_t)bits, 0 },
		{ (uint32_t)(bits >> 32), (uint32_t)(bits >> 32), 0 },
	};
	return syscall(SYS_capset,&header,caps,0,0,0,0)==0;
}

static bool expect_result(const char*what,long result,long expected){
	if(result==expected)return true;
	fprintf(stderr,"security-p0: %s returned %ld, expected %ld (errno=%d)\n",
		what,result,expected,errno);
	return false;
}

static bool child_ok(pid_t child){
	int status=0;
	pid_t waited;
	if(child<0)return false;
	do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	if(waited==child&&WIFEXITED(status)&&!WEXITSTATUS(status))return true;
	fprintf(stderr,"security-p0: child %d wait=%d status=%#x errno=%d\n",
		(int)child,(int)waited,status,errno);
	return false;
}

static bool process_vm_init(bool root){
	int value=0;
	struct iovec local={&value,sizeof(value)};
	struct iovec remote={(void*)(uintptr_t)1,sizeof(value)};
	if((!root&&setresuid(1003,1003,1003))||!caps_only(0))return false;
	return expect_result("process_vm_writev pid 1",syscall(SYS_process_vm_writev,
		1, &local, 1, &remote, 1, (uintn_t)0), -EPERM);
}

static bool target_probe(bool to_remote,enum target_kind kind){
	volatile int remote_value=0x1234;
	int local_value=0x5678,ready[2],stop[2];
	struct iovec local={&local_value,sizeof(local_value)};
	struct iovec remote={(void*)&remote_value,sizeof(remote_value)};
	bool allowed=kind==MATCHING_IDS||kind==PTRACE_CAP||kind==PERMITTED_MATCH,ok=true;
	char byte;
	pid_t child;
	long result;
	if(pipe(ready))return false;
	if(pipe(stop)){close(ready[0]);close(ready[1]);return false;}
	child=fork();
	if(child==0){
		close(ready[0]);close(stop[1]);
		if((kind==CAP_TARGET||kind==PERMITTED_MATCH)&&
			prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL))_exit(119);
		if(kind!=ROOT_NO_CAPS&&(setresgid(1001,kind==MIXED_GIDS?0:1001,1001)||
			setresuid(1001,kind==MIXED_UIDS?0:1001,1001)))_exit(120);
		if((kind==CAP_TARGET||kind==PERMITTED_MATCH)&&!caps_only(1U<<CAP_NET_ADMIN))
			_exit(119);
		if(prctl(PR_SET_DUMPABLE,kind==NONDUMPABLE||kind==PTRACE_CAP?0:1,
			0UL,0UL,0UL))_exit(121);
		if(write(ready[1],"x",1)!=1)_exit(122);
		close(ready[1]);
		do result=read(stop[0],&byte,1);while(result<0&&errno==EINTR);
		close(stop[0]);
		_exit(result==1&&remote_value==(to_remote&&allowed?0x5678:0x1234)?0:123);
	}
	close(ready[1]);close(stop[0]);
	if(child<0){close(ready[0]);close(stop[1]);return false;}
	do result=read(ready[0],&byte,1);while(result<0&&errno==EINTR);
	close(ready[0]);
	if(result!=1){close(stop[1]);child_ok(child);return false;}
	if(kind==PTRACE_CAP)ok=caps_only(1U<<CAP_SYS_PTRACE);
	else if(kind==ROOT_NO_CAPS)ok=caps_only(0);
	else if(kind==PERMITTED_MATCH){
		struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
		struct{uint32_t effective,permitted,inheritable;}caps[2]={
			{0,1U<<CAP_NET_ADMIN,0}};
		ok=prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL)==0&&
			setresgid(1001,1001,1001)==0&&setresuid(1001,1001,1001)==0&&
			syscall(SYS_capset,&header,caps,0,0,0,0)==0;
	}
	else ok=setresgid(1001,1001,1001)==0&&
		setresuid(1001,1001,1001)==0&&caps_only(0);
	if(ok){
		result=syscall(to_remote?SYS_process_vm_writev:SYS_process_vm_readv,
			child, &local, 1, &remote, 1, (uintn_t)0);
		fprintf(stderr,"security-p0: process_vm_%s kind=%u result=%ld expected=%ld\n",
			to_remote?"writev":"readv",(unsigned)kind,result,
			allowed?(long)sizeof(int):-(long)EPERM);
		ok=expect_result("process_vm target",result,allowed?(long)sizeof(int):-EPERM);
		if(ok&&!to_remote&&allowed)ok=local_value==0x1234;
		if(kind==CAP_TARGET||kind==ROOT_NO_CAPS||kind==PERMITTED_MATCH){
			char path[64];
			snprintf(path,sizeof(path),"/proc/%d/mem",(int)child);
			int fd=open(path,O_RDONLY),error=errno;
			if(fd>=0)close(fd);
			if(!expect_result("capability subset proc mem",fd<0?-error:0,-EACCES))
				ok=false;
		}
		if(kind==NONDUMPABLE&&!proc_stat_hides_mm(child))ok=false;
	}
	if(write(stop[1],"x",1)!=1)ok=false;
	close(stop[1]);
	if(!child_ok(child))ok=false;
	if(!ok)return false;
	if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
	local_value=0x5678;
	result=syscall(to_remote?SYS_process_vm_writev:SYS_process_vm_readv,
		getpid(), &local, 1, &remote, 1, (uintn_t)0);
	return expect_result("nondumpable self process_vm",result,sizeof(int))&&
		(to_remote?remote_value==0x5678:local_value==0x1234);
}

static bool proc_probe(const char*name,bool self){
	char path[64],byte;
	int fd;
	if(snprintf(path,sizeof(path),"/proc/%d/%s",(int)(self?getpid():getppid()),
		name)>=(int)sizeof(path))return false;
	if(self){
		if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
		if(!caps_only(0))return false;
	}else if(setresuid(1002,1002,1002)||!caps_only(0))return false;
	fd=open(path,O_RDONLY);
	if(!self){
		int error=errno;
		if(fd>=0)close(fd);
		return expect_result("protected proc open",fd<0?-error:0,-EACCES);
	}
	if(fd<0)return false;
	ssize_t got=read(fd,&byte,1);
	close(fd);
	return got==1;
}

static bool task_registers_probe(bool self){
	char path[64];
	ipcbus_result listing={0},result={0};
	int bus,error,status;
	pid_t target=self?getpid():1;
	if(self){
		if(!caps_only(0))return false;
	}else if(setresuid(1002,1002,1002)||!caps_only(0))return false;
	bus=ipcbus_create();
	if(bus<0)return false;
	bool found=false;
	if(self&&ipcbus_call_method(bus,"/kernel/task","Self",NULL,&listing)>=0&&
		listing.status>=0){
		const char*candidate=ipcbus_view_string(ipcbus_view_get(listing.value,"path"),NULL);
		if(candidate&&strlen(candidate)<sizeof(path)){
			strcpy(path,candidate);
			found=true;
		}
	}else if(!self&&ipcbus_call_method(bus,"/kernel/task","ListPage",NULL,&listing)>=0&&
		listing.status>=0){
		ipcbus_view entries=ipcbus_view_get(listing.value,"entries");
		for(size_t i=0;i<ipcbus_view_count(entries);i++){
			ipcbus_view row=ipcbus_view_at(entries,i);
			const char*candidate=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*slash=candidate?strrchr(candidate,'/'):NULL;
			if(slash&&atoi(slash+1)==target){
				snprintf(path,sizeof(path),"%s",candidate);
				found=true;
				break;
			}
		}
	}
	ipcbus_result_release(bus,&listing);
	if(!found){ipcbus_destroy(bus);return false;}
	status=ipcbus_read_property(bus,path,"Registers",&result);
	error=status<0?errno:-result.status;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return self?(status<0&&error==EBUSY):(status<0&&error==EACCES);
}

static bool proc_mem_same_uid(void){
	int fd;
	char path[64];
	if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
	fd=open("/proc/self/mem",O_RDONLY);
	if(fd<0)return false;
	if(!caps_only(0)){close(fd);return false;}
	pid_t child=fork();
	if(child==0){
		char byte;
		long result=read(fd,&byte,1);
		int error=errno;
		close(fd);
		if(!expect_result("inherited proc mem read",result<0?-error:0,-EACCES))
			_exit(120);
		snprintf(path,sizeof(path),"/proc/%d/mem",(int)getppid());
		fd=open(path,O_RDONLY);
		error=errno;
		if(fd>=0)close(fd);
		_exit(expect_result("same UID nondumpable proc mem",fd<0?-error:0,
			-EACCES)?0:121);
	}
	close(fd);
	return child_ok(child);
}

static bool prepare_setuid_probe(char*path,size_t size){
	int in=-1,out=-1;
	ssize_t got;
	const size_t capacity=4096;
	char*buffer=NULL;
	bool ok=false;
	if(!path||size<32)return false;
	if(snprintf(path,size,"/tmp/ktest-setuid-%d",(int)getpid())>=(int)size)
		return false;
	(void)unlink(path);
	if(!(buffer=malloc(capacity)))goto out;
	in=open("/bin/ktest",O_RDONLY);
	if(in<0)goto out;
	out=open(path,O_WRONLY|O_CREAT|O_TRUNC,0755);
	if(out<0)goto out;
	while((got=read(in,buffer,capacity))>0){
		ssize_t off=0;
		while(off<got){
			ssize_t wrote=write(out,buffer+off,(size_t)(got-off));
			if(wrote<=0)goto out;
			off+=wrote;
		}
	}
	if(got<0)goto out;
	if(close(out)!=0){out=-1;goto out;}
	out=-1;
	if(chmod(path,04755)!=0)goto out;
	ok=true;
out:
	if(in>=0)close(in);
	if(out>=0)close(out);
	free(buffer);
	if(!ok)unlink(path);
	return ok;
}

static bool proc_mem_same_uid_setuid_exec(void){
	int ready[2],stop[2],fd=-1,status=0;
	char path[64],probe_path[64]={0},ready_arg[16],stop_arg[16];
	char byte;
	pid_t child=-1;
	bool ok=false;
	if(pipe(ready)||pipe(stop))return false;
	if(!prepare_setuid_probe(probe_path,sizeof(probe_path))){
		close(ready[0]);close(ready[1]);close(stop[0]);close(stop[1]);
		return false;
	}
	child=fork();
	if(child==0){
		char*args[]={"/bin/ktest","--security-p0-exec-probe",ready_arg,stop_arg,NULL};
		char*env[]={"SECURITY_P0_EXEC=setuid",NULL};
		close(ready[0]);close(stop[1]);
		if(setresgid(1001,1001,1001)||setresuid(1001,1001,1001)||
			!caps_only(0)||
			snprintf(ready_arg,sizeof(ready_arg),"%d",ready[1])<0||
			snprintf(stop_arg,sizeof(stop_arg),"%d",stop[0])<0||
			execve(probe_path,args,env))_exit(120);
	}
	close(ready[1]);close(stop[0]);
	if(child<0||setresgid(1001,1001,1001)||setresuid(1001,1001,1001)||
		!caps_only(0))goto reap;
	if(read(ready[0],&byte,1)!=1)goto reap;
	snprintf(path,sizeof(path),"/proc/%d/mem",(int)child);
	fd=open(path,O_RDONLY);
	if(fd>=0){close(fd);fd=-1;goto reap;}
	if(errno!=EACCES)goto reap;
	if(write(stop[1],"x",1)!=1)goto reap;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))
		goto done;
	ok=true;
	goto done;
reap:
	(void)write(stop[1],"x",1);
	if(child>0)(void)waitpid(child,&status,0);
done:
	if(fd>=0)close(fd);
	close(ready[0]);close(stop[1]);
	if(probe_path[0])unlink(probe_path);
	return ok;
}

static bool proc_stat_hides_mm(pid_t child){
	const size_t capacity=4096;
	char path[64],*buffer;
	unsigned long long fields[53]={0};
	char *cursor,*end;
	int fd;
	bool hidden=false;
	ssize_t length;
	if(snprintf(path,sizeof(path),"/proc/%d/stat",(int)child)>=(int)sizeof(path))return false;
	if(!(buffer=malloc(capacity)))return false;
	fd=open(path,O_RDONLY);
	if(fd<0)goto out;
	length=read(fd,buffer,capacity-1);
	close(fd);
	if(length<=0)goto out;
	buffer[length]=0;
	end=strrchr(buffer,')');
	if(!end||end[1]!=' '||!end[2]||end[3]!=' ')goto out;
	cursor=end+4;
	for(unsigned field=4;field<=52;field++){
		char*next;
		while(*cursor==' ')cursor++;
		if(!*cursor||*cursor=='\n')goto out;
		errno=0;
		if(field==25)
			fields[field]=strtoull(cursor,&next,10);
		else fields[field]=(unsigned long long)strtoll(cursor,&next,10);
		if(errno||next==cursor)goto out;
		cursor=next;
	}
	hidden=fields[26]==1&&fields[27]==1&&fields[28]==0&&
		fields[45]==0&&fields[46]==0&&fields[47]==0&&
		fields[48]==0&&fields[49]==0&&fields[50]==0&&fields[51]==0&&
		fields[52]==0;
out:
	free(buffer);
	return hidden;
}

static bool ptrace_probe(void){
	if(setresuid(1002,1002,1002)||!caps_only(0))return false;
	return expect_result("ptrace attach pid 1",
		syscall(SYS_ptrace,PTRACE_ATTACH,1,0,0,0,0),-EPERM);
}

static bool process_vm_overflow(bool write_remote,bool remote_overflow,bool aggregate){
	int value=0x1234,source=0x5678;
	struct iovec local[2]={{&source,sizeof(source)},{(void*)1,(size_t)SSIZE_MAX}};
	struct iovec remote[2]={{&value,sizeof(value)},{(void*)1,(size_t)SSIZE_MAX}};
	unsigned count=aggregate?2:1;
	if(!aggregate)(remote_overflow?remote:local)[0].iov_len=(size_t)SSIZE_MAX+1;
	long result=syscall(write_remote?SYS_process_vm_writev:SYS_process_vm_readv,
		getpid(), local, remote_overflow ? 1 : count, remote,
		remote_overflow ? count : 1,
		(uintn_t)0);
	return expect_result("process_vm oversized total",result,-EINVAL)&&
		value==0x1234&&source==0x5678;
}

static bool perf_probe(bool perfmon)
{
	struct perf_event_attr {
		uint32_t type, size;
		uint64_t config, period, sample, read_format, flags;
		uint32_t wakeup, bp_type;
		uint64_t bp_addr;
	} attr = {
		.size = 64,
		.flags = PERF_ATTR_DISABLED,
	};
	long result, user_result;

	if (perfmon && prctl(PR_SET_KEEPCAPS, 1UL, 0UL, 0UL, 0UL)) {
		fprintf(stderr, "security-p0: CAP_PERFMON keepcaps failed errno=%d\n",
			errno);
		return false;
	}
	if (setresuid(1002, 1002, 1002)) {
		fprintf(stderr, "security-p0: CAP_PERFMON setresuid failed errno=%d\n",
			errno);
		return false;
	}
	if (!caps_only(perfmon ? 1ULL << CAP_PERFMON : 0)) {
		fprintf(stderr, "security-p0: CAP_PERFMON capset failed errno=%d\n",
			errno);
		return false;
	}
	if (perfmon) {
		struct { uint32_t version; int32_t pid; } header = {
			CAP_VERSION, 0,
		};
		struct {
			uint32_t effective, permitted, inheritable;
		} caps[2] = { { 0 } };
		if (syscall(SYS_capget, &header, caps, 0, 0, 0, 0)) {
			fprintf(stderr, "security-p0: CAP_PERFMON capget failed errno=%d\n",
				errno);
			return false;
		}
		fprintf(stderr, "security-p0: CAP_PERFMON effective=%#x/%#x permitted=%#x/%#x\n",
			caps[1].effective, caps[0].effective,
			caps[1].permitted, caps[0].permitted);
	}
	attr.period = 1;
	attr.sample = PERF_SAMPLE_IP;
	result = syscall(SYS_perf_event_open, &attr, 0, (uintn_t)-1,
		(uintn_t)-1, 0, 0);
	if (perfmon) {
		if (result >= 0)
			close((int)result);
		else if (result != -ENODEV && result != -EOPNOTSUPP) {
			fprintf(stderr, "security-p0: CAP_PERFMON event returned %ld\n",
				result);
			return false;
		}
	} else if (!expect_result("kernel sampling without perf privilege",
		result, -EACCES))
		return false;
	attr.flags = PERF_ATTR_DISABLED | PERF_ATTR_EXCLUDE_KERNEL;
	user_result = syscall(SYS_perf_event_open, &attr, 0,
		(uintn_t)-1, (uintn_t)-1, 0, 0);
	if (user_result >= 0)
		close((int)user_result);
	return user_result >= 0 || user_result == -ENODEV ||
		user_result == -EOPNOTSUPP;
}

int ktest_security_p0_exec_probe(const char*ready_arg,const char*stop_arg){
	int ready=atoi(ready_arg),stop=atoi(stop_arg);
	char byte;
	const char*mode=getenv("SECURITY_P0_EXEC");
	bool setuid_mode=mode&&!strcmp(mode,"setuid");
	bool memaddr_mode=mode&&!strcmp(mode,"memaddr");
	if(!setuid_mode&&
		prctl(PR_SET_DUMPABLE,1,0UL,0UL,0UL))return 122;
	if(memaddr_mode){
		volatile unsigned marker=UINT32_C(0x5a17c0de);
		uintptr_t address=(uintptr_t)&marker;
		if(write(ready,&address,sizeof(address))!=(ssize_t)sizeof(address))return 120;
	}else if(write(ready,"x",1)!=1)return 120;
	return read(stop,&byte,1)==1?0:121;
}

static ssize_t proc_read_retry(int fd,void*buffer,size_t size){
	for(unsigned attempt=0;attempt<32;attempt++){
		ssize_t result=read(fd,buffer,size);
		if(result>=0||errno!=EBUSY||attempt==31)return result;
		usleep(1000);
	}
	return -1;
}

static bool proc_exec_probe(const char*node){
	int ready[2],stop[2],fd=-1,fresh=-1;
	char byte,path[64],buffer[256];
	uintptr_t old_address=0;
	static const unsigned marker_value=UINT32_C(0x5a17c0de);
	bool mem_node=!strcmp(node,"mem");
	bool ok=false;
	if(pipe(ready))return false;
	if(pipe(stop)){close(ready[0]);close(ready[1]);return false;}
	pid_t child=fork();
	if(child==0){
		char ready_arg[16],stop_arg[16];
		volatile unsigned marker=marker_value;
		uintptr_t address=(uintptr_t)&marker;
		close(ready[0]);close(stop[1]);
		snprintf(ready_arg,sizeof(ready_arg),"%d",ready[1]);
		snprintf(stop_arg,sizeof(stop_arg),"%d",stop[0]);
		char*args[]={"/bin/ktest","--security-p0-exec-probe",ready_arg,stop_arg,NULL};
		char*env[]={mem_node?"SECURITY_P0_EXEC=mem":"SECURITY_P0_EXEC=other",NULL};
		if(prctl(PR_SET_DUMPABLE,1,0UL,0UL,0UL)||
			write(ready[1],&address,sizeof(address))!=(ssize_t)sizeof(address)||
			read(stop[0],&byte,1)!=1)_exit(120);
		execve(args[0],args,env);
		_exit(121);
	}
	close(ready[1]);close(stop[0]);
	if(child<0){close(ready[0]);close(stop[1]);return false;}
	if(read(ready[0],&old_address,sizeof(old_address))!=(ssize_t)sizeof(old_address))goto done;
	snprintf(path,sizeof(path),"/proc/%d/%s",(int)child,node);
	fd=open(path,O_RDONLY);
	if(fd<0)goto done;
	if(mem_node){
		unsigned value=0;
		if(lseek(fd,(off_t)old_address,SEEK_SET)<0||
			proc_read_retry(fd,&value,sizeof(value))!=(ssize_t)sizeof(value)||
			value!=marker_value)goto done;
	}else{
		if(proc_read_retry(fd,buffer,sizeof(buffer))<=0||lseek(fd,0,SEEK_SET)<0)goto done;
	}
	if(write(stop[1],"x",1)!=1||read(ready[0],&byte,1)!=1)goto done;
	if(mem_node){
		unsigned value=0;
		ssize_t result;
		if(lseek(fd,(off_t)old_address,SEEK_SET)<0)goto done;
		result=proc_read_retry(fd,&value,sizeof(value));
		if(result!=0)goto done;
		fresh=open(path,O_RDONLY);
		if(fresh<0)goto done;
	}else{
		ssize_t result=proc_read_retry(fd,buffer,sizeof(buffer));
		if(result!=0)goto done;
		fresh=open(path,O_RDONLY);
		if(fresh<0)goto done;
		result=proc_read_retry(fresh,buffer,sizeof(buffer));
		if(!strcmp(node,"environ")){
			static const char expected[]="SECURITY_P0_EXEC=other";
			if(result!=(ssize_t)sizeof(expected)||memcmp(buffer,expected,sizeof(expected)))goto done;
		}else if(result<=0)goto done;
	}
	ok=true;
done:
	if(fd>=0)close(fd);
	if(fresh>=0)close(fresh);
	write(stop[1],"x",1);
	close(stop[1]);close(ready[0]);
	return child_ok(child)&&ok;
}

typedef struct proc_exec_shared_probe{
	int ready[2],stop[2];
	bool mem_node;
}proc_exec_shared_probe;

static int proc_exec_shared_child(void*argument){
	proc_exec_shared_probe*p=argument;
	volatile unsigned marker=UINT32_C(0x5a17c0de);
	uintptr_t address=(uintptr_t)&marker;
	char ready_arg[16],stop_arg[16],byte;
	char*args[]={"/bin/ktest","--security-p0-exec-probe",ready_arg,stop_arg,NULL};
	char*env[]={p->mem_node?"SECURITY_P0_EXEC=memaddr":"SECURITY_P0_EXEC=other",NULL};
	close(p->ready[0]);close(p->stop[1]);
	if(snprintf(ready_arg,sizeof(ready_arg),"%d",p->ready[1])<0||
		snprintf(stop_arg,sizeof(stop_arg),"%d",p->stop[0])<0||
		prctl(PR_SET_DUMPABLE,1,0UL,0UL,0UL)||
		write(p->ready[1],&address,sizeof(address))!=(ssize_t)sizeof(address)||
		read(p->stop[0],&byte,1)!=1)_exit(120);
	execve(args[0],args,env);
	_exit(121);
}

static bool proc_exec_shared_mm_probe(const char*node,bool write_node){
	static uint8_t stack[65536];
	proc_exec_shared_probe probe={.ready={-1,-1},.stop={-1,-1},
		.mem_node=!strcmp(node,"mem")};
	char byte,path[64],buffer[256];
	uintptr_t old_address=0,new_address=0;
	int fd=-1,fresh=-1,status=0;
	pid_t child=-1;
	bool ok=false;
	if(write_node&&!probe.mem_node)return false;
	if(probe.mem_node&&!caps_only(0))return false;
	if(pipe(probe.ready)||pipe(probe.stop))goto done;
	child=__clone(proc_exec_shared_child,stack+sizeof(stack),
		CLONE_VM|CLONE_SIGHAND|SIGCHLD,&probe,NULL,NULL,NULL);
	if(child<0)goto done;
	close(probe.ready[1]);close(probe.stop[0]);
	if(read(probe.ready[0],&old_address,sizeof(old_address))!=(ssize_t)sizeof(old_address))goto reap;
	snprintf(path,sizeof(path),"/proc/%d/%s",(int)child,node);
	fd=open(path,write_node?O_RDWR:O_RDONLY);
	if(fd<0)goto reap;
	if(probe.mem_node){
		unsigned value=0;
		if(lseek(fd,(off_t)old_address,SEEK_SET)<0||
			read(fd,&value,sizeof(value))!=(ssize_t)sizeof(value)||
			value!=UINT32_C(0x5a17c0de))goto reap;
		if(write_node&&
			(lseek(fd,(off_t)old_address,SEEK_SET)<0||
			write(fd,&value,sizeof(value))!=(ssize_t)sizeof(value)))goto reap;
	}else if(read(fd,buffer,sizeof(buffer))<=0||lseek(fd,0,SEEK_SET)<0)goto reap;
	if(write(probe.stop[1],"x",1)!=1)goto reap;
	if(probe.mem_node){
		if(read(probe.ready[0],&new_address,sizeof(new_address))!=(ssize_t)sizeof(new_address))goto reap;
	}else if(read(probe.ready[0],&byte,1)!=1)goto reap;
	if(lseek(fd,probe.mem_node?(off_t)old_address:0,SEEK_SET)<0)goto reap;
	if(probe.mem_node){
		uint32_t value=0;
		if(read(fd,&value,sizeof(value))!=0)goto reap;
		if(write_node){
			uint32_t stale=UINT32_C(0x5a17c0de);
			if(lseek(fd,(off_t)old_address,SEEK_SET)<0||
				write(fd,&stale,sizeof(stale))!=0)goto reap;
		}
	}else if(read(fd,buffer,sizeof(buffer))!=0)goto reap;
	fresh=open(path,write_node?O_RDWR:O_RDONLY);
	if(fresh<0)goto reap;
	if(probe.mem_node){
		uint32_t value=0;
		if(lseek(fresh,(off_t)new_address,SEEK_SET)<0||
			read(fresh,&value,sizeof(value))!=(ssize_t)sizeof(value)||
			value!=UINT32_C(0x5a17c0de))goto reap;
		if(write_node){
			uint32_t updated=UINT32_C(0xa5e13f21);
			if(lseek(fresh,(off_t)new_address,SEEK_SET)<0||
				write(fresh,&updated,sizeof(updated))!=(ssize_t)sizeof(updated))goto reap;
			if(lseek(fresh,(off_t)new_address,SEEK_SET)<0||
				read(fresh,&value,sizeof(value))!=(ssize_t)sizeof(value)||
				value!=updated)goto reap;
		}
	}else if(!strcmp(node,"environ")){
		static const char expected[]="SECURITY_P0_EXEC=other";
		ssize_t got=read(fresh,buffer,sizeof(buffer));
		if(got!=(ssize_t)sizeof(expected)||memcmp(buffer,expected,sizeof(expected)))goto reap;
	}else if(read(fresh,buffer,sizeof(buffer))<=0)goto reap;
	ok=true;
reap:
	if(child>0){
		(void)write(probe.stop[1],"x",1);
		if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))ok=false;
	}
done:
	if(fd>=0)close(fd);
	if(fresh>=0)close(fresh);
	for(unsigned i=0;i<2;i++){
		if(probe.ready[i]>=0)close(probe.ready[i]);
		if(probe.stop[i]>=0)close(probe.stop[i]);
	}
	return ok;
}

void test_security_p0_ptrace(void){
	pid_t child;
	for(unsigned root=0;root<2;root++){
		child=fork();
		if(child==0)_exit(process_vm_init(root)?0:120);
		check(child_ok(child),root?"root without caps cannot write pid 1":
			"nonroot cannot write pid 1");
	}
	static const char*names[]={"matching credentials","mixed UIDs","mixed GIDs",
		"nondumpable target","CAP_SYS_PTRACE override","target retained capabilities",
		"root target with empty caller caps","permitted versus effective capabilities"};
	for(unsigned kind=0;kind<=PERMITTED_MATCH;kind++)for(unsigned write=0;write<2;write++){
		char name[112];
		snprintf(name,sizeof(name),"process_vm_%s checks %s and permits self access",
			write?"writev":"readv",names[kind]);
		child=fork();
		if(child==0)_exit(target_probe(write,kind)?0:120);
		check(child_ok(child),name);
	}
	static const char*nodes[]={"maps","environ","mem","numa_maps"};
	for(unsigned node=0;node<sizeof(nodes)/sizeof(*nodes);node++){
		child=fork();
		if(child==0)_exit(proc_probe(nodes[node],false)?0:120);
		check(child_ok(child),nodes[node]);
	}
	child=fork();
	if(child==0)_exit(task_registers_probe(false)?0:120);
	check(child_ok(child),"task IPCBus Registers denies an unrelated task");
	child=fork();
	if(child==0)_exit(task_registers_probe(true)?0:120);
	check(child_ok(child),"task IPCBus Registers requires a stopped task");
	child=fork();
	if(child==0)_exit(proc_probe("maps",true)?0:120);
	check(child_ok(child),"nondumpable self maps remain readable");
	child=fork();
	if(child==0)_exit(proc_mem_same_uid()?0:120);
	check(child_ok(child),"proc mem checks nondumpability at open and inherited fd read");
	child=fork();
	if(child==0)_exit(proc_mem_same_uid_setuid_exec()?0:120);
	check(child_ok(child),
		"no-caps same-uid nondumpable proc mem survives setuid exec");
	child=fork();
	if(child==0)_exit(ptrace_probe()?0:120);
	check(child_ok(child),"ptrace attach to pid 1 requires access");
	child = fork();
	if (child == 0)
		_exit(perf_probe(false) ? 0 : 120);
	check(child_ok(child), "perf event denies kernel sampling without perf privilege");
	child = fork();
	if (child == 0)
		_exit(perf_probe(true) ? 0 : 120);
	check(child_ok(child), "perf event accepts CAP_PERFMON kernel sampling");
	for(unsigned write_remote=0;write_remote<2;write_remote++)
		for(unsigned remote=0;remote<2;remote++)for(unsigned aggregate=0;aggregate<2;aggregate++)
			check(process_vm_overflow(write_remote,remote,aggregate),
				"process_vm rejects individual and summed overflow before copying");
	static const char*exec_nodes[]={"maps","environ","mem","numa_maps"};
	for(unsigned node=0;node<sizeof(exec_nodes)/sizeof(*exec_nodes);node++){
		char check_name[96];
		child=fork();
		if(child==0)_exit(proc_exec_probe(exec_nodes[node])?0:120);
		snprintf(check_name,sizeof(check_name),
			"proc %s snapshots become empty after target exec",exec_nodes[node]);
		check(child_ok(child),check_name);
	}
	static const char*shared_nodes[]={"maps","environ","mem","numa_maps"};
	for(unsigned node=0;node<sizeof(shared_nodes)/sizeof(*shared_nodes);node++){
		bool write_node=!strcmp(shared_nodes[node],"mem");
		char check_name[112];
		child=fork();
		if(child==0)_exit(proc_exec_shared_mm_probe(shared_nodes[node],false)?0:120);
		snprintf(check_name,sizeof(check_name),
			"proc %s rejects a stale fd after CLONE_VM child exec",
			shared_nodes[node]);
		check(child_ok(child),check_name);
		if(write_node){
			child=fork();
			if(child==0)_exit(proc_exec_shared_mm_probe(shared_nodes[node],true)?0:120);
			check(child_ok(child),
				"proc mem write rejects a stale fd after CLONE_VM child exec");
		}
	}
}
