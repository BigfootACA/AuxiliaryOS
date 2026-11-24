/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

/* Test-only launcher: hold late children before they open an output. */
int main(int argc,char**argv){
	const char*display=NULL,*name=strrchr(argv[0],'/');
	char text[32];
	unsigned primary;
	FILE*gate;
	bool held=false;
	name=name?name+1:argv[0];
	for(int index=1;index+1<argc;index++)
		if(!strcmp(argv[index],"--display"))display=argv[index+1];
	if(display&&!strcmp(name,"desktop-shell")&&!access("/tmp/splitwin-scene-shell",F_OK)){
		char*args[]={"window-manager-selftest","--scene-shell",(char*)display,NULL};
		execv("/bin/window-manager-selftest",args);
		return 127;
	}
	if(display&&(gate=fopen("/tmp/desktop-output-primary","r"))){
		if(fgets(text,sizeof(text),gate)&&sscanf(text,"%u",&primary)==1)
			held=strtoul(display,NULL,10)!=primary;
		fclose(gate);
	}
	if(held){
		int bus=ipcbus_create();
		ipcbus_value*pid=ipcbus_value_int(getpid());
		if(bus<0||!pid||ipcbus_create_property(
			bus,"/test/desktop-output-gate",name,0,pid,NULL,NULL
		)<0)return 1;
		ipcbus_value_free(pid);
		for(;;)pause();
	}
	execv("/tmp/desktopd-real",argv);
	perror("desktop-output-gate: exec");
	return 127;
}
