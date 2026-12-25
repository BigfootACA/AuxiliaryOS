/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What EFI programs of a user without privileges can get at, against what
 * root's can: utils/efi-fixtures/access-probe.c tries one thing at a time.
 */

#include<aux/efi.h>
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/loop.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define PROBE "/efi/access-probe.efi"
#define BROKEN "/efi/access-broken.efi"
#define LOWERED "/efi/access-lowered.efi"
#define RAISED "/efi/access-raised.efi"
#define IMAGE "/access-disk.img"
#define SOMEBODY 2000
#define RUNTIMES_USER 4
#define NO_NAMESPACE 99
#define NOT_RUN 100

typedef enum user_namespace{
	NAMESPACE_KEPT,
	NAMESPACE_OWN,
	NO_NEW_PRIVS,
}user_namespace;

static unsigned passed,failed;
static gid_t extra_group;
static char disk[32];

static void check(bool condition,const char*what){
	if(condition)passed++;
	else failed++;
	printf("  %s: %s\n",condition?"pass":"FAIL",what);
}

// the errno an exec failed with comes back above NOT_RUN
static pid_t start(uid_t uid,user_namespace space,const char*path,char what){
	char option[2]={what,0};
	char*argv[]={(char*)path,option,NULL};
	char*envp[]={NULL};
	pid_t pid=fork();
	if(pid)return pid;
	if(uid&&(setgroups(extra_group?1:0,&extra_group)||setgid(uid)||setuid(uid)))_exit(NOT_RUN);
	if(space==NAMESPACE_OWN&&unshare(CLONE_NEWUSER))_exit(NO_NAMESPACE);
	if(space==NO_NEW_PRIVS&&prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0))_exit(NOT_RUN);
	execve(path,argv,envp);
	_exit(NOT_RUN+errno);
}

static int finish(pid_t pid){
	int status;
	if(pid<0||waitpid(pid,&status,0)!=pid)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):-WTERMSIG(status);
}

static int run(uid_t uid,char what){
	return finish(start(uid,NAMESPACE_KEPT,PROBE,what));
}

static bool disk_byte(off_t at,unsigned char*byte){
	int fd=open(IMAGE,O_RDONLY|O_CLOEXEC);
	bool done=fd>=0&&pread(fd,byte,1,at)==1;
	if(fd>=0)close(fd);
	return done;
}

static bool make_disk(void){
	static const char marker[]="EFI ACCESS DISK";
	int image=open(IMAGE,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	int control=open("/dev/loop-control",O_RDWR|O_CLOEXEC);
	if(image<0||control<0||ftruncate(image,1<<20)||pwrite(image,marker,sizeof(marker),0)!=sizeof(marker))return false;
	int number=ioctl(control,LOOP_CTL_GET_FREE,0);
	snprintf(disk,sizeof(disk),"/dev/loop%d",number);
	int loop=number<0?-1:open(disk,O_RDWR|O_CLOEXEC);
	bool made=loop>=0&&!ioctl(loop,LOOP_SET_FD,image);
	close(control);
	close(image);
	// the loop keeps its file by itself
	if(loop>=0)close(loop);
	return made;
}

static void pause_ms(long ms){
	struct timespec wait={ms/1000,ms%1000*1000000L};
	nanosleep(&wait,NULL);
}

// Runtimes there are besides the default one, once those that end have
static int runtimes_left(int bus){
	static aux_efi_list_request list;
	int left=-1;
	for(unsigned i=0;i<100;i++){
		memset(&list,0,sizeof(list));
		list.capacity=AUX_EFI_LIST_MAX;
		if(aux_efi_list(bus,&list)<0)return -1;
		if(!(left=(int)list.count-1))return 0;
		pause_ms(50);
	}
	return left;
}

static long free_kilobytes(void){
	char line[128];
	long value=-1;
	FILE*file=fopen("/proc/meminfo","re");
	while(file&&fgets(line,sizeof(line),file))if(sscanf(line,"MemFree: %ld",&value)==1)break;
	if(file)fclose(file);
	return value;
}

static void test_disk(void){
	unsigned char byte=0;
	struct stat st;
	check(!run(0,'r'),"root's program reads a disk that is not mounted");
	check(!run(0,'w')&&disk_byte(512,&byte)&&byte==0xA5,"and writes to it");
	int image=open(IMAGE,O_RDWR|O_CLOEXEC);
	check(image>=0&&pwrite(image,"",1,512)==1,"clear what root's program wrote");
	if(image>=0)close(image);
	check(run(SOMEBODY,'r')==1,"a user's program does not get to read the disk");
	check(run(SOMEBODY,'w')==1&&disk_byte(512,&byte)&&!byte,"nor to write to it");
	int result=finish(start(SOMEBODY,NAMESPACE_OWN,PROBE,'r'));
	if(result==NO_NAMESPACE)puts("  skip: this kernel has no user namespaces");
	else{
		check(result==1,"nor with every capability of a user namespace");
		check(finish(start(0,NAMESPACE_OWN,PROBE,'g'))==1,"root of a user namespace is not the machine's");
	}
	check(!chmod(disk,0664)&&!run(SOMEBODY,'r'),"it reads a disk whose node lets it");
	check(!run(SOMEBODY,'o'),"which it is told is read only, and cannot write, flush or reset");
	check(disk_byte(512,&byte)&&!byte,"the disk is as it was");
	check(!chmod(disk,0660)&&run(SOMEBODY,'r')==1,"and none of it once the node does not any more");
	if(!stat(disk,&st)&&st.st_gid){
		extra_group=st.st_gid;
		check(!run(SOMEBODY,'w')&&disk_byte(512,&byte)&&byte==0xA5,"a supplementary group of the user counts");
		extra_group=0;
	}
}

static bool copy_program(const char*from,const char*to,uid_t owner,mode_t mode){
	static char data[65536];
	int in=open(from,O_RDONLY|O_CLOEXEC),out=open(to,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	ssize_t size=0;
	bool good=in>=0&&out>=0;
	while(good&&(size=read(in,data,sizeof(data)))>0)good=write(out,data,size)==size;
	good=good&&!size&&!fchown(out,owner,owner)&&!fchmod(out,mode);
	if(in>=0)close(in);
	if(out>=0)close(out);
	return good;
}

static int run_file(uid_t uid,user_namespace space,const char*path,char what){
	return finish(start(uid,space,path,what));
}

// what a program may do goes by who it is run as, not by who runs it
static void test_set_id(void){
	check(copy_program(PROBE,LOWERED,SOMEBODY,04755)&&copy_program(PROBE,RAISED,0,04755),"set up set-user-id programs");
	check(!run_file(0,NAMESPACE_KEPT,RAISED,'r'),"root's own set-user-id program reads the disk");
	check(run_file(0,NAMESPACE_KEPT,LOWERED,'r')==1&&run_file(0,NAMESPACE_KEPT,LOWERED,'g')==1,
		"one of a user that root runs gets neither the disk nor root's variables");
	check(!run_file(SOMEBODY,NAMESPACE_KEPT,RAISED,'r'),"one of root's that a user runs is root's");
	check(run_file(SOMEBODY,NO_NEW_PRIVS,RAISED,'r')==1,"unless the user can gain no privileges");
}

static void test_runtime(void){
	check(!run(0,'s')&&!run(0,'g'),"a variable root's program set is there for its next one");
	check(run(SOMEBODY,'g')==1,"a user's program does not see it");
	(void)run(SOMEBODY,'S');
	check(run(SOMEBODY,'G')==1,"what a user's program sets ends with it");
	check(run(0,'G')==1,"and never reaches root's or the stored variables");
	(void)run(0,'i');
	check(run(SOMEBODY,'l')==1,"a user's program does not see the handles of root's");
	check(!run(0,'g')&&!run(0,'r'),"root's programs go on as before");
}

static void test_providers(void){
	check(!run(SOMEBODY,'p'),"a user's program finds the protocols on the list and no other");
	check(!run(SOMEBODY,'c'),"and none of the machine's own tables");
	check(!run(SOMEBODY,'t'),"it reads the clock, but sets neither that nor an alarm");
	check(!run(0,'T'),"which root's does");
	check(run(SOMEBODY,'q')==1,"and does not get to reset the machine");
}

static bool make_file(const char*path,mode_t mode){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	bool made=fd>=0&&write(fd,"text",4)==4&&!fchmod(fd,mode);
	if(fd>=0)close(fd);
	return made;
}

static void test_files(void){
	struct stat st;
	check(!mkdir("/access",0755)&&!mkdir("/access/shared",0755)&&!chmod("/access/shared",01777)&&
		!mkdir("/access/hidden",0711)&&make_file("/access/secret",0600)&&make_file("/access/public",0644)&&
		make_file("/access/shared/theirs",0666),"set up root's files");
	check(!run(0,'1')&&!run(0,'2')&&!run(0,'9'),"root's program opens them all");
	check(run(SOMEBODY,'1')==1,"a user's program does not read a file only root may");
	check(run(SOMEBODY,'2')==1,"nor write one others may only read");
	check(!run(SOMEBODY,'3'),"it reads that one");
	check(run(SOMEBODY,'9')==1,"but not a folder it may only pass through");
	check(run(SOMEBODY,'4')==1&&stat("/access/new",&st)<0,"it makes no file in root's folder");
	check(!run(SOMEBODY,'5')&&!stat("/access/shared/new",&st)&&st.st_uid==SOMEBODY,"one it makes where all may is its user's");
	check(run(SOMEBODY,'7')==1&&run(SOMEBODY,'8')==1&&!stat("/access/shared/theirs",&st),
		"it neither removes nor renames another's file in a sticky folder");
	check(!run(SOMEBODY,'6')&&stat("/access/shared/new",&st)<0,"but removes its own");
	check(!run(SOMEBODY,'e'),"it loads a program it may execute");
	check(run(SOMEBODY,'E')==1&&!run(0,'E'),"and not one it may only read, which root's does");
}

static void test_limits(int bus){
	pid_t pids[RUNTIMES_USER];
	unsigned started=0;
	check(!run(SOMEBODY,'m'),"there is an end to the memory a user's program gets");
	check(!runtimes_left(bus),"each Runtime of a user is gone with its program");
	long before=free_kilobytes();
	for(unsigned round=0;round<10;round++){
		for(unsigned i=0;i<RUNTIMES_USER;i++)pids[i]=start(SOMEBODY,NAMESPACE_KEPT,PROBE,'x');
		pause_ms(1500);
		if(!round){
			int extra=run(SOMEBODY,'x');
			check(extra==NOT_RUN+EAGAIN,"a user can have only so many programs at once");
			check(!run(0,'g'),"which leaves root's alone");
		}
		for(unsigned i=0;i<RUNTIMES_USER;i++)if(!waitpid(pids[i],NULL,WNOHANG))started++;
		for(unsigned i=0;i<RUNTIMES_USER;i++)kill(pids[i],SIGKILL);
		for(unsigned i=0;i<RUNTIMES_USER;i++)(void)finish(pids[i]);
		if(runtimes_left(bus))break;
	}
	check(started==10*RUNTIMES_USER,"killed ones make room for as many again, every time");
	check(!runtimes_left(bus),"and leave no Runtime");
	bool refused=true;
	for(unsigned i=0;i<3*RUNTIMES_USER;i++){
		int result=finish(start(SOMEBODY,NAMESPACE_KEPT,BROKEN,'r'));
		if(result<=NOT_RUN||result==NOT_RUN+EAGAIN)refused=false;
	}
	check(refused&&!runtimes_left(bus),"nor does an exec that fails on the way");
	long after=free_kilobytes();
	printf("  MemFree %ld kB before, %ld kB after\n",before,after);
	check(before>0&&after>before-8192,"the memory comes back");
}

int main(void){
	int bus=ipcbus_create();
	check(bus>=0&&make_disk(),"set up a disk of root's");
	if(!failed){
		test_disk();
		test_runtime();
		test_set_id();
		test_providers();
		test_files();
		test_limits(bus);
	}
	if(bus>=0)ipcbus_destroy(bus);
	printf("EFI access self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
