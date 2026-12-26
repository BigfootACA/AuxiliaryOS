/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"portal.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/pidfd.h>
#include<sys/prctl.h>
#include<sys/random.h>
#include<sys/syscall.h>
#include<time.h>
#include<unistd.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/wait.h>

static int portal_credential_number(const char*text,uint32_t*number){
	char*end;
	unsigned long value;
	if(!text||!*text)return -1;
	errno=0;value=strtoul(text,&end,10);
	if(errno||*end||value>UINT32_MAX)return -1;
	*number=(uint32_t)value;
	return 0;
}

static int portal_credential_user(uid_t uid,portal_user_credential*credential){
	FILE*file=fopen("/etc/passwd","r");
	char*line=NULL;
	size_t capacity=0;
	int result=-1;
	if(!file)return -1;
	errno=0;
	while(getline(&line,&capacity,file)>=0){
		char*fields[7],*at=line;
		uint32_t user,group;
		for(unsigned i=0;i<7;i++){
			fields[i]=at;
			char*colon=strchr(at,':');
			if(i<6){if(!colon)goto next;*colon=0;at=colon+1;}
			else if(colon)*colon=0;
		}
		if(portal_credential_number(fields[2],&user)<0||
			portal_credential_number(fields[3],&group)<0||user!=uid)goto next;
		if(strlen(fields[0])>=sizeof(credential->name)||
			strlen(fields[5])>=sizeof(credential->home)){errno=ERANGE;break;}
		strcpy(credential->name,fields[0]);
		strcpy(credential->home,fields[5]);
		credential->uid=uid,credential->gid=(gid_t)group;
		result=0;break;
next:
		continue;
	}
	if(result<0&&errno==0)errno=ENOENT;
	free(line);fclose(file);
	return result;
}

int portal_credential_resolve_groups(uid_t uid,gid_t gid,const gid_t*groups,
	size_t group_count,portal_user_credential*credential){
	if(!credential||group_count>PORTAL_USER_GROUPS_MAX||
		(group_count&&!groups)){errno=EINVAL;return -1;}
	memset(credential,0,sizeof(*credential));
	if(portal_credential_user(uid,credential)<0)return -1;
	credential->gid=gid;
	credential->group_count=group_count;
	if(group_count)memcpy(credential->groups,groups,group_count*sizeof(*groups));
	return 0;
}

typedef int(*portal_credential_action)(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
);

static int portal_credential_harden(void){
	struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
	struct __user_cap_data_struct caps[2]={{0}};
	if(capset(&header,caps)<0)return -1;
	return prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)<0?-1:0;
}

#define PORTAL_PTRACE_ATTACH 16
#define PORTAL_PTRACE_DETACH 17

#define PORTAL_PROBE_SIGNAL 1
#define PORTAL_PROBE_TRACE  2
#define PORTAL_PROBE_UNSURE 4

/* Run by a process of the user's own: what it can do to its parent. */
static int portal_credential_probe_parent(void){
	char path[32];
	const pid_t parent=getppid();
	int memory,can=0;
	if(!kill(parent,0))can|=PORTAL_PROBE_SIGNAL;
	else if(errno!=EPERM)return PORTAL_PROBE_UNSURE;
	/* The C library's syscall() gives the kernel's own result, not errno. */
	const long traced=syscall(SYS_ptrace,PORTAL_PTRACE_ATTACH,parent,0,0,0,0);
	if(!traced){
		(void)waitpid(parent,NULL,0);
		(void)syscall(SYS_ptrace,PORTAL_PTRACE_DETACH,parent,0,0,0,0);
		return can|PORTAL_PROBE_TRACE;
	}
	if(traced!=-EPERM)return PORTAL_PROBE_UNSURE;
	snprintf(path,sizeof(path),"/proc/%d/mem",(int)parent);
	if((memory=open(path,O_RDWR|O_CLOEXEC))>=0){
		close(memory);
		return can|PORTAL_PROBE_TRACE;
	}
	return errno==EACCES||errno==EPERM?can:PORTAL_PROBE_UNSURE;
}

/*
 * How long one request's child may take. The portal serves one at a time, so it
 * is also how long the others may be kept behind a child which was starved or
 * is stuck in a file system.
 */
#define PORTAL_CREDENTIAL_TIMEOUT_MS 30000
/* How long a killed child is given to go before it is reaped later. */
#define PORTAL_CREDENTIAL_KILL_MS 1000

static int portal_credential_timeout_ms=PORTAL_CREDENTIAL_TIMEOUT_MS;
static pid_t portal_credential_lost;

static uint64_t portal_credential_now(void){
	struct timespec now={0};
	(void)clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static bool portal_credential_wait(int fd,uint64_t deadline){
	struct pollfd poller={.fd=fd,.events=POLLIN};
	for(;;){
		const uint64_t now=portal_credential_now();
		const int r=poll(&poller,1,now<deadline?(int)(deadline-now):0);
		if(r>0)return true;
		if(!r||errno!=EINTR)return false;
	}
}

/* Credential changes zero revoked IPCBUS pool mappings. Every pool pointer
 * passed to a child action must be copied into private memory before this fork. */
static int portal_credential_run_stage(
	const portal_user_credential*credential,portal_credential_action action,
	void*opaque,uint32_t*stage,bool expect_fd
){
	struct{int error;uint32_t stage;}reply={0};
	struct iovec vector={.iov_base=&reply,.iov_len=sizeof(reply)};
	union{struct cmsghdr align;char bytes[CMSG_SPACE(sizeof(int))];}control;
	struct msghdr message={.msg_iov=&vector,.msg_iovlen=1,
		.msg_control=control.bytes,.msg_controllen=sizeof(control.bytes)};
	struct cmsghdr*header;
	int pair[2],file=-1,received=-1,status,pidfd,failed=0;
	pid_t child;
	ssize_t length=-1;
	uint32_t action_stage=0;
	if(!credential||!action){errno=EINVAL;return -1;}
	if(stage)*stage=0;
	if(portal_credential_lost>0&&waitpid(portal_credential_lost,NULL,WNOHANG))portal_credential_lost=0;
	if(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair)<0)return -1;
	child=fork();
	if(child<0){int saved=errno;close(pair[0]);close(pair[1]);errno=saved;return -1;}
	if(!child){
		close(pair[0]);
		if(setgroups(credential->group_count,credential->groups)<0||
			setresgid(credential->gid,credential->gid,credential->gid)<0||
			setresuid(credential->uid,credential->uid,credential->uid)<0||
			portal_credential_harden()<0){
			reply.error=errno;
		}else if((file=action(credential,opaque,&action_stage))<0){
			reply.error=errno;reply.stage=action_stage;
		}else{
			reply.error=0;reply.stage=action_stage;
		}
		memset(&control,0,sizeof(control));
		message.msg_controllen=0;
		if(expect_fd&&file>=0){
			message.msg_control=control.bytes;
			message.msg_controllen=sizeof(control.bytes);
			header=CMSG_FIRSTHDR(&message);
			header->cmsg_level=SOL_SOCKET;
			header->cmsg_type=SCM_RIGHTS;
			header->cmsg_len=CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(header),&file,sizeof(file));
		}
		(void)sendmsg(pair[1],&message,0);
		if(file>=0)close(file);
		close(pair[1]);
		_exit(reply.error?1:0);
	}
	close(pair[1]);
	memset(&control,0,sizeof(control));
	const uint64_t deadline=portal_credential_now()+(uint64_t)portal_credential_timeout_ms;
	if((pidfd=pidfd_open(child,0))<0)failed=errno;
	else if(portal_credential_wait(pair[0],deadline)){
		do length=recvmsg(pair[0],&message,MSG_CMSG_CLOEXEC|MSG_DONTWAIT);
		while(length<0&&errno==EINTR);
	}
	/* Its end too: one which answered may still be held up closing the file. */
	if(!failed&&!portal_credential_wait(pidfd,deadline))failed=ETIMEDOUT;
	if(length==(ssize_t)sizeof(reply)&&!(message.msg_flags&MSG_CTRUNC)){
		if(stage)*stage=reply.stage;
		header=CMSG_FIRSTHDR(&message);
		if(expect_fd&&!reply.error&&header&&header->cmsg_level==SOL_SOCKET&&
			header->cmsg_type==SCM_RIGHTS&&header->cmsg_len>=CMSG_LEN(sizeof(int)))
			memcpy(&received,CMSG_DATA(header),sizeof(received));
	}
	close(pair[0]);
	if(failed){
		(void)kill(child,SIGKILL);
		if(pidfd>=0&&!portal_credential_wait(pidfd,portal_credential_now()+PORTAL_CREDENTIAL_KILL_MS)){
			portal_credential_lost=child;
			close(pidfd);
			if(received>=0)close(received);
			errno=failed;
			return -1;
		}
	}
	if(pidfd>=0)close(pidfd);
	while(waitpid(child,&status,0)<0)if(errno!=EINTR){
		int saved=errno;if(received>=0)close(received);errno=saved;return -1;
	}
	if(failed){
		if(received>=0)close(received);
		errno=failed;
		return -1;
	}
	if(length!=(ssize_t)sizeof(reply)||!WIFEXITED(status)||WEXITSTATUS(status)||
		(expect_fd&&reply.error==0&&received<0)){
		if(received>=0)close(received);
		errno=reply.error?:EPROTO;
		return -1;
	}
	return expect_fd?received:0;
}

static int portal_credential_run(
	const portal_user_credential*credential,portal_credential_action action,
	void*opaque
){
	return portal_credential_run_stage(credential,action,opaque,NULL,true);
}

static int portal_credential_capture_state(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	portal_credential_test_caps*state=opaque;
	struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
	struct __user_cap_data_struct caps[2]={{0}};
	int no_new_privs,status;
	pid_t probe;
	(void)stage;
	/* Asked by one who is the user through and through. */
	if((probe=fork())<0)return -1;
	if(!probe){
		if(setresuid(credential->uid,credential->uid,credential->uid)<0)_exit(2);
		_exit(portal_credential_probe_parent());
	}
	while(waitpid(probe,&status,0)<0)if(errno!=EINTR)return -1;
	if(!WIFEXITED(status)||WEXITSTATUS(status)>=PORTAL_PROBE_UNSURE){errno=EIO;return -1;}
	state->user_may_signal=WEXITSTATUS(status)&PORTAL_PROBE_SIGNAL;
	state->user_may_trace=WEXITSTATUS(status)&PORTAL_PROBE_TRACE;
	const int dumpable=prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL);
	if(dumpable<0)return -1;
	state->dumpable=dumpable!=0;
	if(capget(&header,caps)<0)return -1;
	if((no_new_privs=prctl(PR_GET_NO_NEW_PRIVS,0UL,0UL,0UL,0UL))<0)return -1;
	for(unsigned i=0;i<2;i++){
		state->effective[i]=caps[i].effective;
		state->permitted[i]=caps[i].permitted;
		state->inheritable[i]=caps[i].inheritable;
	}
	state->no_new_privs=no_new_privs!=0;
	return 0;
}

int portal_credential_test_state(const portal_user_credential*credential,
	portal_credential_test_caps*state
){
	portal_credential_test_caps*shared;
	void*mapping;
	int r;
	if(!credential||!state){errno=EINVAL;return -1;}
	mapping=mmap(NULL,sizeof(*shared),PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(mapping==MAP_FAILED)return -1;
	shared=mapping;
	memset(shared,0,sizeof(*shared));
	r=portal_credential_run_stage(credential,
		portal_credential_capture_state,shared,NULL,false);
	if(!r)memcpy(state,shared,sizeof(*shared));
	munmap(shared,sizeof(*shared));
	return r;
}

static int portal_credential_stall(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	(void)credential;
	(void)opaque;
	(void)stage;
	return raise(SIGSTOP);
}

int portal_credential_test_stall(const portal_user_credential*credential,int timeout_ms){
	portal_credential_timeout_ms=timeout_ms;
	const int r=portal_credential_run_stage(credential,portal_credential_stall,NULL,NULL,false);
	const int saved=errno;
	portal_credential_timeout_ms=PORTAL_CREDENTIAL_TIMEOUT_MS;
	errno=saved;
	return r;
}

typedef struct portal_credential_path{
	const char*path;
	int flags;
	mode_t mode;
}portal_credential_path;

static int portal_credential_path_open(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	portal_credential_path*request=opaque;
	const char*path=request->path;
	char component[GUI_FILE_MANAGER_NAME_MAX];
	int dir=-1,next=-1;
	(void)credential;
	(void)stage;
	if(!path||path[0]!='/'){errno=EINVAL;return -1;}
	if((dir=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	for(;;){
		size_t length;
		while(*path=='/')path++;
		if(!*path)return next>=0?next:dir;
		length=strcspn(path,"/");
		if(length>=sizeof(component)||(length==1&&path[0]=='.')||
			(length==2&&path[0]=='.'&&path[1]=='.')){errno=EINVAL;goto fail;}
		memcpy(component,path,length);component[length]=0;
		path+=length;
		if(*path){
			if((next=openat(dir,component,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
				goto fail;
			close(dir);dir=next;next=-1;
		}else{
			next=openat(dir,component,request->flags|O_CLOEXEC|O_NOFOLLOW,request->mode);
			if(next<0)goto fail;
			close(dir);
			return next;
		}
	}
fail:
	{int saved=errno;if(next>=0)close(next);if(dir>=0)close(dir);errno=saved;return -1;}
}

static int portal_credential_copy_string(const char*source,size_t capacity,
	char**copy){
	size_t length;
	char*buffer;
	if(!source||!copy){errno=EINVAL;return -1;}
	length=strnlen(source,capacity);
	if(length>=capacity){errno=ENAMETOOLONG;return -1;}
	if(!(buffer=malloc(length+1U))){errno=ENOMEM;return -1;}
	memcpy(buffer,source,length+1U);
	*copy=buffer;
	return 0;
}

int portal_credential_open(
	const portal_user_credential*credential,const char*path,int flags,mode_t mode
){
	char*path_copy;
	portal_credential_path request;
	int r,saved;
	if(!path||!path[0]){errno=EINVAL;return -1;}
	if(portal_credential_copy_string(path,GUI_FILE_CHOOSER_PATH_MAX,&path_copy)<0)
		return -1;
	request=(portal_credential_path){.path=path_copy,.flags=flags,.mode=mode};
	r=portal_credential_run(credential,portal_credential_path_open,&request);
	saved=errno;free(path_copy);errno=saved;
	return r;
}

typedef struct portal_credential_at{
	int dirfd;
	const char*name;
	int flags;
	mode_t mode;
}portal_credential_at;

static int portal_credential_open_at(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	portal_credential_at*request=opaque;
	(void)credential;
	(void)stage;
	if(request->dirfd<0||!request->name||!request->name[0]||
		strchr(request->name,'/')||!strcmp(request->name,".")||
		!strcmp(request->name,"..")){errno=EINVAL;return -1;}
	return openat(request->dirfd,request->name,
		request->flags|O_CLOEXEC|O_NOFOLLOW,request->mode);
}

int portal_credential_openat(
	const portal_user_credential*credential,int dirfd,const char*name,
	int flags,mode_t mode
){
	char*name_copy;
	portal_credential_at request;
	int r,saved;
	if(portal_credential_copy_string(name,GUI_FILE_CHOOSER_NAME_MAX,
		&name_copy)<0)return -1;
	request=(portal_credential_at){
		.dirfd=dirfd,.name=name_copy,.flags=flags,.mode=mode,
	};
	r=portal_credential_run(credential,portal_credential_open_at,&request);
	saved=errno;free(name_copy);errno=saved;
	return r;
}

typedef struct portal_credential_unused{
	int dirfd,fd;
	const char*name;
}portal_credential_unused;

static int portal_credential_remove_unused_at(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	portal_credential_unused*request=opaque;
	struct stat held,named;
	(void)credential;
	(void)stage;
	if(fstat(request->fd,&held)<0||
		fstatat(request->dirfd,request->name,&named,AT_SYMLINK_NOFOLLOW)<0)return -1;
	if(!S_ISREG(named.st_mode)||named.st_dev!=held.st_dev||named.st_ino!=held.st_ino||named.st_size){
		errno=ESTALE;
		return -1;
	}
	return unlinkat(request->dirfd,request->name,0);
}

int portal_credential_remove_unused(
	const portal_user_credential*credential,int dirfd,const char*name,int fd
){
	char*name_copy;
	portal_credential_unused request;
	int r,saved;
	if(portal_credential_copy_string(name,GUI_FILE_CHOOSER_NAME_MAX,
		&name_copy)<0)return -1;
	request=(portal_credential_unused){.dirfd=dirfd,.fd=fd,.name=name_copy};
	r=portal_credential_run_stage(credential,portal_credential_remove_unused_at,&request,NULL,false);
	saved=errno;free(name_copy);errno=saved;
	return r;
}

static bool portal_save_fsync_dir_failed;

void portal_credential_save_test_fsync_dir(bool failed){
	portal_save_fsync_dir_failed=failed;
}

static int portal_save_write(int fd,const void*data,size_t size){
	const unsigned char*bytes=data;
	size_t done=0;
	while(done<size){
		ssize_t written=write(fd,bytes+done,size-done);
		if(written<0&&errno==EINTR)continue;
		if(written<=0){if(!written)errno=EIO;return -1;}
		done+=(size_t)written;
	}
	return fsync(fd);
}

static int portal_save_at_fd(int dirfd,const char*name,const void*data,
	size_t size,bool*committed,uint32_t*stage){
	char temporary[40]={0};
	unsigned char random[12];
	struct stat status;
	int fd=-1,r=-1,saved;
	if(committed)*committed=false;
	if(stage)*stage=0;
	if(dirfd<0||!name||!name[0]||strchr(name,'/')||
		!strcmp(name,".")||!strcmp(name,"..")){errno=EINVAL;return -1;}
	if(fstat(dirfd,&status)<0)return -1;
	if(!S_ISDIR(status.st_mode)){errno=EINVAL;return -1;}
	if(fstatat(dirfd,name,&status,AT_SYMLINK_NOFOLLOW)==0){
		if(S_ISLNK(status.st_mode)){errno=ELOOP;return -1;}
		if(!S_ISREG(status.st_mode)){errno=EINVAL;return -1;}
	}else if(errno!=ENOENT)return -1;
	if(getentropy(random,sizeof(random))<0)return -1;
	strlcpy(temporary,".confmgr-",sizeof(temporary));
	for(size_t i=0;i<sizeof(random);i++)
		snprintf(temporary+9+i*2,3,"%02x",random[i]);
	if((fd=openat(dirfd,temporary,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|
		O_CLOEXEC,0600))<0)goto done;
	if(portal_save_write(fd,data,size)<0)goto done;
	if(close(fd)<0){fd=-1;goto done;}
	fd=-1;
	if(renameat(dirfd,temporary,dirfd,name)<0)goto done;
	temporary[0]=0;
	if(committed)*committed=true;
	if(stage)*stage=1;
	if(portal_save_fsync_dir_failed){errno=EIO;goto done;}
	if(fsync(dirfd)<0)goto done;
	r=0;
done:
	saved=errno?:EIO;
	if(fd>=0)close(fd);
	if(temporary[0])unlinkat(dirfd,temporary,0);
	errno=saved;
	return r;
}

typedef struct portal_credential_save{
	const char*path;
	bool by_dirfd;
	int dirfd;
	const char*name;
	const void*data;
	size_t size;
}portal_credential_save;

static int portal_credential_parent(const char*path,char*name,size_t size){
	const char*component,*slash;
	int dir=-1,next=-1,saved;
	size_t length;
	if(!path||path[0]!='/'){errno=EINVAL;return -1;}
	if((dir=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	for(component=path+1;;component=slash+1){
		slash=strchr(component,'/');
		length=slash?(size_t)(slash-component):strlen(component);
		if(!length||(length==1U&&component[0]=='.')||
			(length==2U&&component[0]=='.'&&component[1]=='.')){errno=EINVAL;goto fail;}
		if(length>=size){errno=ENAMETOOLONG;goto fail;}
		memcpy(name,component,length);name[length]=0;
		if(!slash)return dir;
		if((next=openat(dir,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
			goto fail;
		close(dir);dir=next;next=-1;
	}
fail:
	saved=errno;
	if(next>=0)close(next);
	if(dir>=0)close(dir);
	errno=saved;return -1;
}

static int portal_credential_save_action(
	const portal_user_credential*credential,void*opaque,uint32_t*stage
){
	portal_credential_save*request=opaque;
	char name[GUI_FILE_CHOOSER_NAME_MAX];
	bool committed=false;
	int dir=-1,r,saved;
	(void)credential;
	if(request->by_dirfd)
		r=portal_save_at_fd(request->dirfd,request->name,request->data,
			request->size,&committed,stage);
	else{
		if((dir=portal_credential_parent(request->path,name,sizeof(name)))<0)return -1;
		r=portal_save_at_fd(dir,name,request->data,request->size,&committed,stage);
		saved=errno;close(dir);errno=saved;
	}
	if(committed)*stage=1;
	return r;
}

static int portal_credential_save_common(
	const portal_user_credential*credential,portal_credential_save*request,
	bool*committed
){
	portal_credential_save private_request=*request;
	char*path_copy=NULL,*name_copy=NULL;
	void*data_copy=NULL;
	int r,saved;
	uint32_t stage=0;
	if(committed)*committed=false;
	if(request->by_dirfd){
		if(portal_credential_copy_string(request->name,GUI_FILE_CHOOSER_NAME_MAX,
			&name_copy)<0)return -1;
		private_request.name=name_copy;
	}else{
		if(portal_credential_copy_string(request->path,GUI_FILE_CHOOSER_PATH_MAX,
			&path_copy)<0)return -1;
		private_request.path=path_copy;
	}
	if(request->size>GUI_FILE_CHOOSER_SAVE_MAX){
		saved=EFBIG;goto fail;
	}
	if(request->size&&!request->data){
		saved=EINVAL;goto fail;
	}
	if(!(data_copy=malloc(request->size?request->size:1U))){
		saved=ENOMEM;goto fail;
	}
	if(request->size)memcpy(data_copy,request->data,request->size);
	private_request.data=data_copy;
	r=portal_credential_run_stage(credential,portal_credential_save_action,
		&private_request,&stage,false);
	if(committed&&(stage&1U))*committed=true;
	saved=errno;
	free(data_copy);free(name_copy);free(path_copy);
	errno=saved;
	return r;

fail:
	free(data_copy);free(name_copy);free(path_copy);
	errno=saved;
	return -1;
}

int portal_credential_save_path(const portal_user_credential*credential,
	const char*path,const void*data,size_t size,bool*committed){
	portal_credential_save request={.size=size};
	char*path_copy,*data_copy=NULL;
	size_t length;
	int result,saved;
	if(!path||!path[0]||(size&&!data)){errno=EINVAL;return -1;}
	length=strnlen(path,GUI_FILE_CHOOSER_PATH_MAX);
	if(length>=GUI_FILE_CHOOSER_PATH_MAX){errno=ENAMETOOLONG;return -1;}
	if(!(path_copy=malloc(length+1U)))return -1;
	memcpy(path_copy,path,length+1U);
	if(size&&!(data_copy=malloc(size))){free(path_copy);return -1;}
	if(size)memcpy(data_copy,data,size);
	request.path=path_copy;request.data=data_copy;
	result=portal_credential_save_common(credential,&request,committed);
	saved=errno;free(data_copy);free(path_copy);errno=saved;
	return result;
}

int portal_credential_save_at(const portal_user_credential*credential,
	int dirfd,const char*name,const void*data,size_t size,bool*committed){
	portal_credential_save request={.by_dirfd=true,.dirfd=dirfd,.size=size};
	char*name_copy,*data_copy=NULL;
	size_t length;
	int result,saved;
	if(!name||!name[0]||(size&&!data)){errno=EINVAL;return -1;}
	length=strnlen(name,GUI_FILE_CHOOSER_NAME_MAX);
	if(length>=GUI_FILE_CHOOSER_NAME_MAX){errno=ENAMETOOLONG;return -1;}
	if(!(name_copy=malloc(length+1U)))return -1;
	memcpy(name_copy,name,length+1U);
	if(size&&!(data_copy=malloc(size))){free(name_copy);return -1;}
	if(size)memcpy(data_copy,data,size);
	request.name=name_copy;request.data=data_copy;
	result=portal_credential_save_common(credential,&request,committed);
	saved=errno;free(data_copy);free(name_copy);errno=saved;
	return result;
}
