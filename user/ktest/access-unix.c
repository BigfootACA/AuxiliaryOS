/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/un.h>
#include<sys/wait.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static bool connect_as_user(const struct sockaddr_un*address,socklen_t length,
	int type,int expected){
	int status;
	pid_t child=fork();
	if(!child){
		int fd=socket(AF_UNIX,type,0),r;
		if(fd<0||setresuid(1000,1000,1000))_exit(120);
		r=connect(fd,(const struct sockaddr*)address,length);
		bool good=expected?(r<0&&errno==expected):r==0;
		close(fd);
		_exit(good?0:121);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

void test_access_unix(void){
	struct sockaddr_un address={.sun_family=AF_UNIX};
	strcpy(address.sun_path,"/tmp/ktest-unix-access.sock");
	for(int type=SOCK_STREAM;type<=SOCK_DGRAM;type++){
		unlink(address.sun_path);
		int fd=socket(AF_UNIX,type,0);
		bool ready=fd>=0&&!bind(fd,(struct sockaddr*)&address,sizeof(address));
		if(ready&&type==SOCK_STREAM)ready=!listen(fd,4);
		ktest_check(ready,"create pathname socket for access checks");
		if(ready){
			ktest_check(!chmod(address.sun_path,0644)&&
				connect_as_user(&address,sizeof(address),type,EACCES),
				"pathname Unix connect requires write permission");
			ktest_check(!chmod(address.sun_path,0666)&&
				connect_as_user(&address,sizeof(address),type,0),
				"writable pathname Unix sockets remain accessible");
		}
		if(fd>=0)close(fd);
		unlink(address.sun_path);
	}
	memset(address.sun_path,0,sizeof(address.sun_path));
	strcpy(address.sun_path+1,"ktest-unix-abstract-access");
	socklen_t length=offsetof(struct sockaddr_un,sun_path)+1+
		strlen(address.sun_path+1);
	int fd=socket(AF_UNIX,SOCK_DGRAM,0);
	ktest_check(fd>=0&&!bind(fd,(struct sockaddr*)&address,length)&&
		connect_as_user(&address,length,SOCK_DGRAM,0),
		"abstract Unix sockets do not acquire pathname permissions");
	if(fd>=0)close(fd);
}
KTEST_ACCESS(unix_access,"access-unix",test_access_unix);
