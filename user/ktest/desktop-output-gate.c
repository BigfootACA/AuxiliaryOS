/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Test-only launcher for the session's components: hold late children before
 * they open an output, or bind the Scene checks in place of a shell.
 *
 * A test links /bin/desktopd to /kifs/bin/ktests. A process that is to take a
 * role may only run programs of kifs, so everything run from here is one.
 */
#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<unistd.h>

/* The role this program was given ends with it unless asked for again. */
static void keep_role(void){
	const char*unit=getenv("AUX_DESKTOP_SESSION_UNIT");
	if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
		unit&&unit[0]?unit:"desktop-session",0,0)<0)
		perror("desktop-output-gate: role");
}

int desktop_output_gate_main(int argc,char**argv){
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
		keep_role();
		execv("/kifs/bin/ktests",args);
		perror("desktop-output-gate: exec");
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
	/*
	 * The accessibility role ends with an exec of another program and cannot
	 * be taken again, so a late assistive stays here.
	 */
	if(!strcmp(name,"assistive"))for(;;)pause();
	keep_role();
	execv("/kifs/bin/desktopd",argv);
	perror("desktop-output-gate: exec");
	return 127;
}
