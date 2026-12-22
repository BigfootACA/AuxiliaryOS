/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * User and group ids: root setting them all, a process giving up root for
 * good or for a while and getting it back from its saved id, what an
 * unprivileged process may not do, and children inheriting them. Each
 * case runs in a child, so the test itself stays root.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<pthread.h>
#include<sched.h>
#include<sys/types.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

// a child's checks, run where it can change its ids: 0 when every one held
static int in_child(int(*fn)(void)){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(fn());
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static int uid_status(void){
	return (int)(getuid()&0xFF);
}

static char*read_text(const char*path){
	char*text=NULL;
	size_t used=0,capacity=4096;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return NULL;
	text=malloc(capacity);
	if(!text){close(fd);return NULL;}
	for(;;){
		if(used+1==capacity){
			char*more;
			if(capacity>SIZE_MAX/2){free(text);close(fd);return NULL;}
			more=realloc(text,capacity*2);
			if(!more){free(text);close(fd);return NULL;}
			text=more;capacity*=2;
		}
		ssize_t got=read(fd,text+used,capacity-used-1);
		if(got>0){used+=(size_t)got;continue;}
		if(!got)break;
		if(errno==EINTR)continue;
		free(text);close(fd);return NULL;
	}
	close(fd);text[used]=0;return text;
}

static bool parse_id(const char*text,unsigned long*out){
	char*end;
	if(!text||*text<'0'||*text>'9')return false;
	errno=0;*out=strtoul(text,&end,10);
	return !errno&&end!=text&&!*end;
}

static int account_databases_unique(void){
	enum{MAX_ENTRIES=64,NAME_MAX_LEN=64};
	char group_names[MAX_ENTRIES][NAME_MAX_LEN];
	unsigned long group_ids[MAX_ENTRIES];
	char user_names[MAX_ENTRIES][NAME_MAX_LEN];
	unsigned long user_ids[MAX_ENTRIES];
	size_t groups=0,users=0;
	char*passwd=read_text("/etc/passwd");
	char*group=read_text("/etc/group");
	int result=1;
	if(!passwd||!group)goto out;
	for(char*line=group;line&&*line;){
		char*next=strchr(line,'\n');
		if(next)*next++=0;
		char*first=strchr(line,':');
		char*second=first?strchr(first+1,':'):NULL;
		char*third=second?strchr(second+1,':'):NULL;
		if(!first||!second||!third||strchr(third+1,':')||first==line||
		   (size_t)(first-line)>=NAME_MAX_LEN||groups>=MAX_ENTRIES)goto out;
		*first=*second=*third=0;
		unsigned long gid;
		if(!parse_id(second+1,&gid))goto out;
		for(size_t i=0;i<groups;i++)
			if(!strcmp(group_names[i],line)||group_ids[i]==gid)goto out;
		strcpy(group_names[groups],line);
		group_ids[groups++]=gid;
		line=next;
	}
	for(char*line=passwd;line&&*line;){
		char*next=strchr(line,'\n');
		if(next)*next++=0;
		char*fields[7];
		char*at=line;
		for(unsigned i=0;i<6;i++){
			fields[i]=at;
			at=strchr(at,':');
			if(!at)goto out;
			*at++=0;
		}
		fields[6]=at;
		if(!fields[0][0]||strlen(fields[0])>=NAME_MAX_LEN||strchr(fields[6],':')||
		   users>=MAX_ENTRIES)goto out;
		unsigned long uid,gid;
		if(!parse_id(fields[2],&uid)||!parse_id(fields[3],&gid))goto out;
		bool gid_found=false;
		for(size_t i=0;i<groups;i++)if(group_ids[i]==gid){gid_found=true;break;}
		if(!gid_found)goto out;
		for(size_t i=0;i<users;i++)
			if(!strcmp(user_names[i],fields[0])||user_ids[i]==uid)goto out;
		strcpy(user_names[users],fields[0]);
		user_ids[users++]=uid;
		line=next;
	}
	result=0;
out:
	free(passwd);free(group);
	return result;
}

static int setgroups_fork_stress(void){
	static const gid_t groups[][2]={{5,6},{7,0}};
	for(unsigned worker=0;worker<4;worker++){
		pid_t pid=fork();
		if(pid<0)return 1;
		if(!pid){
			for(unsigned iteration=0;iteration<64;iteration++){
				size_t count=groups[iteration&1][1]?2:1;
				if(setgroups(count,groups[iteration&1]))_exit(2);
				pid_t child=fork();
				if(child<0)_exit(3);
				if(!child)_exit(getgroups(2,(gid_t[2]){0})<0?4:0);
				int status;
				if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))_exit(5);
			}
			_exit(0);
		}
	}
	for(unsigned worker=0;worker<4;worker++){
		int status;
		if(wait(&status)<0||!WIFEXITED(status)||WEXITSTATUS(status))return 1;
	}
	return 0;
}

#define GROUP_STRESS_THREADS 4
#define GROUP_STRESS_ROUNDS 128

typedef struct group_stress_state{
	volatile unsigned ready;
	volatile bool failed;
}group_stress_state;

static void*group_stress_worker(void*arg){
	group_stress_state*state=arg;
	gid_t groups[2];
	unsigned id=__atomic_fetch_add(&state->ready,1,__ATOMIC_ACQ_REL);
	while(__atomic_load_n(&state->ready,__ATOMIC_ACQUIRE)<GROUP_STRESS_THREADS)
		sched_yield();
	for(unsigned round=0;round<GROUP_STRESS_ROUNDS;round++){
		groups[0]=(gid_t)(5+id);
		groups[1]=(gid_t)(50+round%4);
		if(setgroups(2,groups)){
			__atomic_store_n(&state->failed,true,__ATOMIC_RELEASE);
			break;
		}
	}
	return NULL;
}

static bool setgroups_smp_stress(void){
	pthread_t threads[GROUP_STRESS_THREADS];
	group_stress_state state={0};
	unsigned started=0;
	for(;started<GROUP_STRESS_THREADS;started++)
		if(pthread_create(&threads[started],NULL,group_stress_worker,&state))break;
	for(unsigned i=0;i<started;i++)pthread_join(threads[i],NULL);
	if(started<GROUP_STRESS_THREADS)state.failed=true;
	if(!state.failed)setgroups(0,NULL);
	return started==GROUP_STRESS_THREADS&&!state.failed;
}

// root gives everything up for good
static int drop_for_good(void){
	gid_t groups[4]={5,6},got[4];
	uid_t r,e,s;
	if(setgid(100)||getgid()!=100||getegid()!=100)return 1;
	if(setgroups(2,groups)||getgroups(4,got)!=2||got[0]!=5||got[1]!=6)return 2;
	if(setuid(1000)||getuid()!=1000||geteuid()!=1000)return 3;
	if(getresuid(&r,&e,&s)||r!=1000||e!=1000||s!=1000)return 4;
	if(setuid(0)>=0||errno!=EPERM)return 5;
	if(seteuid(0)>=0||errno!=EPERM)return 6;
	if(setgroups(0,groups)>=0||errno!=EPERM)return 7;
	if(setgid(0)>=0||errno!=EPERM)return 8;
	// a child of an unprivileged process is just as unprivileged
	if(in_child(uid_status)!=(int)(1000&0xFF))return 9;
	return 0;
}

// root steps aside for a while, keeping its saved id, and comes back
static int drop_for_a_while(void){
	if(setresuid(1000,1000,0)||geteuid()!=1000)return 1;
	if(setuid(2000)>=0||errno!=EPERM)return 2;
	if(seteuid(0)||geteuid()!=0||getuid()!=1000)return 3;
	// root again, it may set all three
	if(setuid(2000)||getuid()!=2000||geteuid()!=2000)return 4;
	if(setreuid(2000,2000)||setreuid(0,(uid_t)-1)>=0||errno!=EPERM)return 5;
	return 0;
}

void test_creds(void){
	uid_t r,e,s;
	check(getuid()==0&&geteuid()==0&&getgid()==0&&getegid()==0,"a process starts as root");
	check(!getresuid(&r,&e,&s)&&!r&&!e&&!s,"its saved id is root too");
	check(!in_child(drop_for_good),"root gives up its ids for good, and cannot take them back");
	check(!in_child(drop_for_a_while),"root steps aside keeping its saved id, and comes back");
	check(!setgroups_fork_stress(),"concurrent setgroups and fork preserve scheduler locking");
	check(!account_databases_unique(),"passwd and group databases keep unique names and ids");
	check(setgroups_smp_stress(),"setgroups updates credentials safely on SMP");
	check(getuid()==0&&geteuid()==0,"a child's ids are its own");
}
