/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * User and group ids: root setting them all, a process giving up root for
 * good or for a while and getting it back from its saved id, what an
 * unprivileged process may not do, and children inheriting them. Each
 * case runs in a child, so the test itself stays root.
 */
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<unistd.h>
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
	check(getuid()==0&&geteuid()==0,"a child's ids are its own");
}
