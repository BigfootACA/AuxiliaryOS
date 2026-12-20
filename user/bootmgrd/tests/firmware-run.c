/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ipcbus.h>
#include<errno.h>
#include<stdio.h>
#include<signal.h>
#include<unistd.h>
#include<sys/wait.h>

int main(void){
	FILE*file=fopen("/run/bootmgrd-firmware-selftest","w");
	if(!file)return 1;
	fclose(file);
	pid_t pid=fork();
	if(pid<0)return 1;
	if(!pid){
		char*argv[]={"esysctl","restart","bootmgrd",NULL};
		execv("/bin/esysctl",argv);_exit(127);
	}
	int status=0;
	for(unsigned i=0;i<1000;i++){
		file=fopen("/run/firmware-variables-result","r");
		if(file){
			unsigned failures=1;
			char line[32];
			if(fgets(line,sizeof(line),file))(void)sscanf(line,"%u",&failures);
			fclose(file);
			while(waitpid(pid,&status,0)<0&&errno==EINTR);
			puts(failures?"firmware variables acceptance: FAIL:":"firmware variables acceptance: passed");
			return failures?1:0;
		}
		usleep(10000);
	}
	puts("firmware variables acceptance: FAIL: service did not finish");
	kill(pid,9);
	while(waitpid(pid,&status,0)<0&&errno==EINTR);
	return 1;
}
