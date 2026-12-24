/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../pkgd.h"
#include<linux/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define TARGET "/tmp/pkgd-stalled-file"

static bool event(int fd,char expected){
	struct pollfd item={.fd=fd,.events=POLLIN};char byte;
	return poll(&item,1,5000)==1&&read(fd,&byte,1)==1&&byte==expected;
}

static void answer(int fd,uint64_t unique,int error,const void*data,size_t size){
	fuse_out_header header={.len=sizeof(header)+size,.unique=unique,.error=-error};
	struct iovec vec[2]={{.iov_base=&header,.iov_len=sizeof(header)},
		{.iov_base=(void*)data,.iov_len=size}};
	(void)writev(fd,vec,size?2:1);
}

static fuse_attr attributes(uint64_t inode){
	return (fuse_attr){.ino=inode,.mode=inode==1?S_IFDIR|0755:S_IFREG|0444,
		.size=22,.nlink=1,.blksize=4096};
}

static void peer(int command,int notice){
	int fd=open("/dev/fuse",O_RDWR|O_NONBLOCK|O_CLOEXEC);uint64_t pending[8];size_t count=0;
	char options[128];unsigned char buffer[8192];
	snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0,group_id=0",fd);
	if(fd<0||mount("pkgd-test",TARGET,"fuse",0,options)<0)_exit(1);
	(void)write(notice,"R",1);
	for(;;){
		struct pollfd items[2]={{.fd=command,.events=POLLIN},{.fd=fd,.events=POLLIN}};
		if(poll(items,2,-1)<0){if(errno==EINTR)continue;break;}
		if(items[0].revents&POLLIN){
			char byte;if(read(command,&byte,1)!=1||byte=='q')break;
			if(byte=='p'){for(size_t i=0;i<count;i++)answer(fd,pending[i],0,NULL,0);count=0;}
		}
		if(!(items[1].revents&POLLIN))continue;
		ssize_t length=read(fd,buffer,sizeof(buffer));
		if(length<(ssize_t)sizeof(fuse_in_header))continue;
		const fuse_in_header*in=(const void*)buffer;
		switch(in->opcode){
		case FUSE_INIT:{
			fuse_init_out out={.major=7,.minor=31,.max_write=4096};
			answer(fd,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_LOOKUP:{
			fuse_entry_out out={.nodeid=2,.generation=1,.attr=attributes(2)};
			answer(fd,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_GETATTR:{
			fuse_attr_out out={.attr=attributes(in->nodeid)};
			answer(fd,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_OPEN:{
			fuse_open_out out={.fh=1};answer(fd,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_READ:
			if(count<sizeof(pending)/sizeof(pending[0]))pending[count++]=in->unique;
			(void)write(notice,"H",1);break;
		case FUSE_ACCESS:case FUSE_FLUSH:case FUSE_RELEASE:answer(fd,in->unique,0,NULL,0);break;
		case FUSE_FORGET:break;
		default:answer(fd,in->unique,ENOSYS,NULL,0);break;
		}
	}
	close(fd);_exit(0);
}

static int stalled_file(int(*install)(int),int(*probe)(void)){
	int commands[2],notices[2],fd=-1,result=-1;pid_t child;
	if(mkdir(TARGET,0700)<0&&errno!=EEXIST)return -1;
	if(pipe(commands)<0)return -1;
	if(pipe(notices)<0){close(commands[0]);close(commands[1]);return -1;}
	child=fork();
	if(!child){close(commands[1]);close(notices[0]);peer(commands[0],notices[1]);}
	close(commands[0]);close(notices[1]);
	if(child<0)goto done;
	if(!event(notices[0],'R')||(fd=open(TARGET "/file",O_RDONLY|O_CLOEXEC))<0)goto done;
	struct timespec start,end;clock_gettime(CLOCK_MONOTONIC,&start);
	unsigned attempts=probe?4:1;bool held=true;
	for(unsigned i=0;i<attempts;i++){
		int input=probe?open(TARGET "/file",O_RDONLY|O_CLOEXEC):fd;
		int installed=input<0?-1:install(input),saved=errno;clock_gettime(CLOCK_MONOTONIC,&end);
		if(probe&&input>=0)close(input);
		if(installed>=0||saved!=ETIMEDOUT||end.tv_sec-start.tv_sec>=20||!event(notices[0],'H'))held=false;
	}
	if(held){
		if(!probe)result=0;
		else{
			void*data=NULL;size_t length=0;
			int rejected=pkgd_snapshot(fd,&data,&length,100,NULL),saved=errno;free(data);
			if(rejected<0&&saved==EBUSY&&probe()==0)result=0;
		}
	}
	(void)write(commands[1],"p",1);
done:
	(void)write(commands[1],"q",1);
	close(commands[1]);close(notices[0]);
	if(fd>=0)close(fd);
	if(child>0){
		bool exited=false;
		for(unsigned i=0;i<200;i++){
			if(waitpid(child,NULL,WNOHANG)==child){exited=true;break;}
			usleep(10000);
		}
		if(!exited){kill(child,SIGKILL);result=-1;}
	}
	(void)umount2(TARGET,MNT_DETACH);(void)rmdir(TARGET);return result;
}

int pkgd_test_stalled_file(int(*install)(int)){return stalled_file(install,NULL);}

/* Long enough for a busy host to start the reader, which has to reach its read to stall. */
static int short_snapshot(int fd){
	void*data=NULL;size_t length=0;int result=pkgd_snapshot(fd,&data,&length,2000,NULL);
	free(data);return result;
}

int pkgd_test_stalled_pool(int(*probe)(void)){return stalled_file(short_snapshot,probe);}
