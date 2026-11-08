/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<pty.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static void test_access_pty(void){
	int status;
	pid_t child=fork();
	if(!child){
		if(setresgid(1000,1000,1000)||setresuid(1000,1000,1000))_exit(120);
		for(unsigned int i=0;i<270;i++){
			int master,slave;
			char path[64];
			struct stat st;
			if(openpty(&master,&slave,path,NULL,NULL))_exit(121);
			if(fstat(slave,&st)||st.st_uid!=1000||st.st_gid!=1000||
				(st.st_mode&0777)!=0620)_exit(122);
			close(slave);
			close(master);
			if(stat(path,&st)>=0||errno!=ENOENT)_exit(123);
		}
		_exit(0);
	}
	ktest_check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"unprivileged PTYs have caller ownership and release their device nodes");
}
KTEST_ACCESS(pty_access,"access-pty",test_access_pty);
