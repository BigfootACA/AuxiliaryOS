/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<signal.h>
#include<pty.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/wait.h>
#include<termios.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static int tty_transfer(bool privileged){
	int master,slave,status;
	if(setsid()<0||openpty(&master,&slave,NULL,NULL,NULL))return 120;
	(void)signal(SIGHUP,SIG_IGN);
	if(ioctl(slave,TIOCSCTTY,0))return 121;
	pid_t child=fork();
	if(!child){
		if(setsid()<0)_exit(122);
		if(!privileged&&setresuid(1000,1000,1000))_exit(123);
		int result=ioctl(slave,TIOCSCTTY,1);
		_exit(privileged?(result==0?0:124):
			(result<0&&errno==EPERM?0:125));
	}
	bool good=child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
	close(slave);
	close(master);
	return good?0:126;
}

static void test_access_tty(void){
	for(unsigned int privileged=0;privileged<2;privileged++){
		int status;
		pid_t child=fork();
		if(!child)_exit(tty_transfer(privileged));
		ktest_check(child>0&&waitpid(child,&status,0)==child&&
			WIFEXITED(status)&&!WEXITSTATUS(status),privileged?
			"CAP_SYS_ADMIN permits an explicit controlling-terminal transfer":
			"a different session cannot take a controlling terminal without CAP_SYS_ADMIN");
	}
	int master=-1,slave=-1,status;
	bool ready=!openpty(&master,&slave,NULL,NULL,NULL);
	pid_t child=ready?fork():-1;
	if(!child){
		if(setsid()<0||setresuid(1000,1000,1000))_exit(120);
		_exit(ioctl(slave,TIOCSCTTY,1)?121:0);
	}
	ktest_check(ready&&child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"an unowned terminal accepts TIOCSCTTY(1) without CAP_SYS_ADMIN");
	if(slave>=0)close(slave);
	if(master>=0)close(master);
}
KTEST_ACCESS(tty_access,"access-tty",test_access_tty);
