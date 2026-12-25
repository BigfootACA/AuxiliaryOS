/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* What sendfile, splice and copy_file_range leave behind when the output does not take it all. */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

#define TRANSFER_SIZE (3U<<16)
// a file system with room for the input and a part of its copy
#define SMALL_DIR "/tmp/ktest-transfer"
#define SMALL_SIZE "size=300k"

enum transfer_call{
	TRANSFER_SENDFILE,
	TRANSFER_SPLICE,
	TRANSFER_COPY,
};

typedef struct transfer{
	enum transfer_call call;
	int in,out;
	// NULL to use the position of the input
	int64_t*offset;
	size_t size;
}transfer;

static restart_shared*shared;

static char pattern(size_t at){
	return (char)(at%251);
}

static long transfer_make(const transfer*t){
	switch(t->call){
		case TRANSFER_SENDFILE:return syscall(SYS_sendfile,t->out,t->in,t->offset,t->size);
		case TRANSFER_SPLICE:return syscall(SYS_splice,t->in,t->offset,t->out,NULL,t->size,0);
		default:return syscall(SYS_copy_file_range,t->in,t->offset,t->out,NULL,t->size,0);
	}
}

// adds size bytes that go on from position at of the pattern
static bool pattern_write(int fd,size_t at,size_t size){
	char data[1024];
	while(size){
		size_t want=size<sizeof(data)?size:sizeof(data);
		for(size_t i=0;i<want;i++)data[i]=pattern(at+i);
		if(write(fd,data,want)!=(ssize_t)want)return false;
		at+=want,size-=want;
	}
	return true;
}

// takes what there is, at most size bytes, and says how many went on from position at, -1 if one did not
static long pattern_drain(int fd,size_t at,size_t size){
	char data[1024];
	size_t done=0;
	int flags=fcntl(fd,F_GETFL);
	fcntl(fd,F_SETFL,flags|O_NONBLOCK);
	while(done<size){
		ssize_t got=read(fd,data,size-done<sizeof(data)?size-done:sizeof(data));
		if(got<=0)break;
		for(ssize_t i=0;i<got;i++)if(data[i]!=pattern(at+done+i))return -1;
		done+=got;
	}
	fcntl(fd,F_SETFL,flags);
	return (long)done;
}

static bool zero_drain(int fd,size_t size){
	char data[1024];
	while(size){
		ssize_t got=read(fd,data,size<sizeof(data)?size:sizeof(data));
		if(got<=0)return false;
		size-=got;
	}
	return true;
}

// what fits, of zeros
static size_t zero_fill(int fd){
	char data[1024]={0};
	size_t done=0;
	ssize_t put;
	int flags=fcntl(fd,F_GETFL);
	fcntl(fd,F_SETFL,flags|O_NONBLOCK);
	while((put=write(fd,data,sizeof(data)))>0)done+=put;
	fcntl(fd,F_SETFL,flags);
	return done;
}

static int pattern_file(size_t size){
	char path[]="/tmp/ktest-transfer-XXXXXX";
	int fd=mkstemp(path);
	if(fd<0)return -1;
	unlink(path);
	if(pattern_write(fd,0,size)&&!lseek(fd,0,SEEK_SET))return fd;
	close(fd);
	return -1;
}

// begins the transfer in a process of its own, with a handler of those flags, and waits until it blocks or ends
static pid_t transfer_begin(const transfer*t,int flags){
	pid_t pid;
	memset(shared,0,offsetof(restart_shared,fill));
	if(!(pid=fork())){
		restart_catch(shared,SIGUSR1,flags);
		shared->ready=1;
		shared->result=transfer_make(t);
		shared->left=t->offset?*t->offset:0;
		_exit(0);
	}
	if(pid>0&&(!restart_reaches(&shared->ready,1)||!restart_settles(pid)))shared->ready=2;
	return pid;
}

static bool transfer_signal(pid_t pid){
	return pid>0&&shared->ready==1&&!kill(pid,SIGUSR1)&&restart_reaches(&shared->handled,1)&&restart_settles(pid);
}

static bool transfer_end(pid_t pid){
	int status=0;
	bool ended;
	if(pid<=0)return false;
	if(!(ended=restart_settles(pid)&&restart_state(pid)=='Z'))kill(pid,SIGKILL);
	while(waitpid(pid,&status,0)<0&&errno==EINTR);
	return ended&&shared->ready==1&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

// a file into a pipe that has room for only some of it
static bool file_to_pipe(enum transfer_call call,bool offset){
	int fds[2],in=pattern_file(TRANSFER_SIZE);
	int64_t at=0;
	transfer t={.call=call,.in=in,.offset=offset?&at:NULL,.size=TRANSFER_SIZE};
	bool good;
	pid_t pid;
	if(in<0||pipe(fds))return false;
	t.out=fds[1];
	pid=transfer_begin(&t,SA_RESTART);
	// splice is content with what there was room for
	good=pid>0&&(call==TRANSFER_SPLICE||transfer_signal(pid));
	good=transfer_end(pid)&&good;
	good=good&&shared->result>0&&shared->result<(long)TRANSFER_SIZE&&
		lseek(in,0,SEEK_CUR)==(offset?0:shared->result)&&shared->left==(offset?shared->result:0)&&
		pattern_drain(fds[0],0,TRANSFER_SIZE)==shared->result;
	close(in),close(fds[0]),close(fds[1]);
	return good;
}

// into a full pipe, from a file, a pipe or a socket: nothing goes before a signal, and with again all does after it
static bool to_full_pipe(enum transfer_call call,char kind,bool again){
	enum{SOME=2000};
	int in[2]={-1,-1},out[2]={-1,-1};
	size_t filled=0;
	bool good=!pipe(out);
	pid_t pid=-1;
	if(kind=='f')good=(in[0]=pattern_file(SOME))>=0&&good;
	else good=!(kind=='p'?pipe(in):socketpair(AF_UNIX,SOCK_STREAM,0,in))&&pattern_write(in[1],0,SOME)&&good;
	if(good){
		transfer t={.call=call,.in=in[0],.out=out[1],.size=SOME};
		good=(filled=zero_fill(out[1]))>0;
		pid=transfer_begin(&t,again?SA_RESTART:0);
		good=transfer_signal(pid)&&good;
		// it either waits again or has failed by now
		good=good&&restart_state(pid)==(again?'S':'Z')&&zero_drain(out[0],filled);
		good=transfer_end(pid)&&good;
		// splice is content with the room there is once the pipe is being drained, sendfile with no less than all
		long went=again?shared->result:0;
		good=good&&(again?went>0&&went<=SOME&&(call==TRANSFER_SPLICE||went==SOME):shared->result==-EINTR)&&
			pattern_drain(out[0],0,SOME)==went&&pattern_drain(in[0],went,SOME)==SOME-went;
	}
	for(int i=0;i<2;i++){
		if(in[i]>=0)close(in[i]);
		if(out[i]>=0)close(out[i]);
	}
	return good;
}

// a pipe into one with little room, which is all that goes
static bool pipe_to_pipe(void){
	int in[2],out[2];
	size_t held;
	bool good;
	pid_t pid;
	if(pipe(in))return false;
	if(pipe(out)){
		close(in[0]),close(in[1]);
		return false;
	}
	transfer t={.call=TRANSFER_SPLICE,.in=in[0],.out=out[1],.size=TRANSFER_SIZE};
	held=zero_fill(out[1]);
	good=pattern_write(in[1],0,3000)&&zero_drain(out[0],1024);
	pid=transfer_begin(&t,SA_RESTART);
	if(pid>0&&restart_state(pid)=='S')transfer_signal(pid);
	good=transfer_end(pid)&&good;
	good=good&&shared->result==1024&&zero_drain(out[0],held-1024)&&
		pattern_drain(out[0],0,TRANSFER_SIZE)==1024&&pattern_drain(in[0],1024,TRANSFER_SIZE)==3000-1024;
	close(in[0]),close(in[1]),close(out[0]),close(out[1]);
	return good;
}

// a pipe into a socket that is nearly full: what did not go is still in the pipe
static bool pipe_to_socket(void){
	int in[2],out[2];
	size_t held;
	long left;
	bool good;
	pid_t pid;
	if(pipe(in))return false;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,out)){
		close(in[0]),close(in[1]);
		return false;
	}
	transfer t={.call=TRANSFER_SPLICE,.in=in[0],.out=out[1],.size=TRANSFER_SIZE};
	held=zero_fill(out[1]);
	good=pattern_write(in[1],0,3000);
	pid=transfer_begin(&t,0);
	good=transfer_signal(pid)&&good;
	good=transfer_end(pid)&&good;
	good=good&&(shared->result==-EINTR||(shared->result>0&&shared->result<3000))&&zero_drain(out[0],held);
	left=shared->result>0?shared->result:0;
	good=good&&pattern_drain(out[0],0,TRANSFER_SIZE)==left&&pattern_drain(in[0],left,TRANSFER_SIZE)==3000-left;
	close(in[0]),close(in[1]),close(out[0]),close(out[1]);
	return good;
}

// into a file system that gets full: what went is what is returned, and the next call says why no more did
static bool to_full_filesystem(enum transfer_call call,bool offset){
	int in,out;
	int64_t at=0;
	struct stat info={0};
	bool good;
	long result;
	mkdir(SMALL_DIR,0700);
	if(mount("tmpfs",SMALL_DIR,"tmpfs",0,SMALL_SIZE))return false;
	in=open(SMALL_DIR"/in",O_RDWR|O_CREAT,0600);
	out=open(SMALL_DIR"/out",O_RDWR|O_CREAT,0600);
	transfer t={.call=call,.in=in,.out=out,.offset=offset?&at:NULL,.size=TRANSFER_SIZE};
	good=in>=0&&out>=0&&pattern_write(in,0,TRANSFER_SIZE)&&!lseek(in,0,SEEK_SET);
	result=good?transfer_make(&t):-1;
	good=good&&result>0&&result<(long)TRANSFER_SIZE&&!fstat(out,&info)&&info.st_size==result&&
		(offset?at:lseek(in,0,SEEK_CUR))==result&&!lseek(out,0,SEEK_SET)&&
		pattern_drain(out,0,TRANSFER_SIZE)==result&&transfer_make(&t)==-ENOSPC&&
		(offset?at:lseek(in,0,SEEK_CUR))==result;
	if(in>=0)close(in);
	if(out>=0)close(out);
	umount(SMALL_DIR);
	rmdir(SMALL_DIR);
	return good;
}

static bool same_pipe(void){
	int fds[2];
	bool good;
	if(pipe(fds))return false;
	transfer t={.call=TRANSFER_SPLICE,.in=fds[0],.out=fds[1],.size=1};
	good=write(fds[1],"x",1)==1&&transfer_make(&t)==-EINVAL;
	close(fds[0]),close(fds[1]);
	return good;
}

// more than the kernel's largest single allocation, in one write
#define LARGE_WRITE (40U<<20)

static bool large_write(void){
	static const char dir[]="/tmp/ktest-large",path[]="/tmp/ktest-large/file";
	char*data=mmap(NULL,LARGE_WRITE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	char back[1024];
	// room of its own: the size of /tmp follows the machine's memory
	mkdir(dir,0700);
	bool good=data!=MAP_FAILED&&!mount("tmpfs",dir,"tmpfs",0,"size=64m");
	int fd=-1;
	if(good){
		// only what is compared is filled in: the test machine has no room for a second copy
		for(size_t at=0;at<LARGE_WRITE;at+=(1U<<20)-512U)
			for(size_t i=at;i<at+sizeof(back);i++)data[i]=pattern(i);
		fd=open(path,O_RDWR|O_CREAT|O_TRUNC,0600);
		ssize_t wrote=fd>=0?write(fd,data,LARGE_WRITE):-1;
		good=wrote==(ssize_t)LARGE_WRITE;
		if(!good)printf("large write: %zd of %u errno %d\n",wrote,LARGE_WRITE,errno);
	}
	for(size_t at=0;good&&at<LARGE_WRITE;at+=(1U<<20)-512U)
		good=pread(fd,back,sizeof(back),(off_t)at)==(ssize_t)sizeof(back)&&!memcmp(back,data+at,sizeof(back));
	// what cannot be read ends the write there, and what went before it is written
	if(good&&!munmap(data+(2U<<20),LARGE_WRITE-(2U<<20))){
		ssize_t wrote=!ftruncate(fd,0)&&!lseek(fd,0,SEEK_SET)?write(fd,data,LARGE_WRITE):-2;
		good=wrote==(ssize_t)(2U<<20);
		if(!good)printf("large write of a partly unmapped buffer: %zd errno %d\n",wrote,errno);
		munmap(data,2U<<20);
	}else if(data!=MAP_FAILED)munmap(data,LARGE_WRITE);
	if(fd>=0)close(fd);
	umount(dir);
	rmdir(dir);
	return good;
}

void test_transfer(void){
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	ktest_check(file_to_pipe(TRANSFER_SENDFILE,false),"an interrupted sendfile moves the position by what it sent");
	ktest_check(file_to_pipe(TRANSFER_SENDFILE,true),"an interrupted sendfile moves the offset by what it sent");
	ktest_check(file_to_pipe(TRANSFER_SPLICE,false),"splice moves the position by what the pipe had room for");
	ktest_check(file_to_pipe(TRANSFER_SPLICE,true),"splice moves the offset by what the pipe had room for");
	ktest_check(to_full_pipe(TRANSFER_SENDFILE,'f',false),"a sendfile that sent nothing leaves the position");
	ktest_check(to_full_pipe(TRANSFER_SENDFILE,'f',true),"a sendfile that sent nothing is made again");
	ktest_check(to_full_pipe(TRANSFER_SPLICE,'p',false),"a splice that moved nothing leaves the pipe it reads");
	ktest_check(to_full_pipe(TRANSFER_SPLICE,'p',true),"a splice that moved nothing is made again");
	ktest_check(to_full_pipe(TRANSFER_SPLICE,'s',false),"a splice that moved nothing leaves the socket it reads");
	ktest_check(to_full_pipe(TRANSFER_SPLICE,'s',true),"a splice from a socket that moved nothing is made again");
	ktest_check(pipe_to_pipe(),"splice leaves in the pipe what the other had no room for");
	ktest_check(pipe_to_socket(),"an interrupted splice leaves in the pipe what the socket did not take");
	ktest_check(to_full_filesystem(TRANSFER_SENDFILE,false),"sendfile returns what it wrote before the disk was full");
	ktest_check(to_full_filesystem(TRANSFER_COPY,false),"copy_file_range returns what it wrote before the disk was full");
	ktest_check(to_full_filesystem(TRANSFER_COPY,true),"copy_file_range moves the offset by what it wrote");
	ktest_check(same_pipe(),"splice fails with EINVAL from a pipe to itself");
	ktest_check(large_write(),"one write larger than any single allocation reaches tmpfs, up to what can be read");
	munmap(shared,sizeof(*shared));
}
