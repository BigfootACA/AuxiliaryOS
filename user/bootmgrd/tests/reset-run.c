/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

int main(int argc,char**argv){
	const char*name=argc>0?strrchr(argv[0],'/'):NULL;
	const char*type="Shutdown";
	name=name?name+1:argv[0];
	if(strstr(name,"warm"))type="Warm";
	else if(strstr(name,"cold"))type="Cold";
	printf("Requesting EFI %s reset\n",type);
	fflush(stdout);
	FILE*file=fopen("/run/bootmgrd-reset-selftest","w");
	if(!file)return 1;
	if(fprintf(file,"%s\n",type)<0||fclose(file))return 1;
	fflush(stdout);
	pid_t pid=fork();
	if(pid<0)return 1;
	if(!pid){
		char*argv[]={"esysctl","restart","bootmgrd",NULL};
		execv("/bin/esysctl",argv);_exit(127);
	}
	int status=0;
	pid_t done;
	do done=waitpid(pid,&status,0);while(done<0&&errno==EINTR);
	if(done<0||!WIFEXITED(status)||WEXITSTATUS(status)){
		printf("FAIL: could not start bootmgrd for the EFI %s reset\n",type);
		return 1;
	}
	for(unsigned attempt=0;attempt<1000;attempt++){
		file=fopen("/run/bootmgrd-reset-result","r");
		if(file){
			int error=EIO;
			char line[32];
			if(!fgets(line,sizeof(line),file)||sscanf(line,"%d",&error)!=1)error=EIO;
			fclose(file);
			unlink("/run/bootmgrd-reset-result");
			printf("FAIL: ResetSystem(%s) returned to bootmgrd: %s\n",type,strerror(error));
			return 1;
		}
		usleep(10000);
	}
	printf("FAIL: ResetSystem(%s) did not complete\n",type);
	return 1;
}
