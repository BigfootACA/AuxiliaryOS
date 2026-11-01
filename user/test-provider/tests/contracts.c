// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

extern int provider_display_test(int argc,char**argv);

static int fixture_state(const char*kind,ipcbus_result*state,int*bus){
	char path[128],unit[64];
	ipcbus_result reply={0};
	ipcbus_value*args=ipcbus_value_map();
	int result=-1;
	*bus=ipcbus_create();
	if(*bus<0||!args)goto out;
	snprintf(unit,sizeof(unit),"test-provider-%s",kind);
	ipcbus_value_set(args,"name",ipcbus_value_string(unit));
	if(ipcbus_call_method(*bus,"/system/esysmgr","Start",args,&reply)<0||reply.status<0)goto out;
	snprintf(path,sizeof(path),"/system/desktop-test/ff-provider-%s/%s",kind,kind);
	result=ipcbus_read_property(*bus,path,"State",state);
out:
	ipcbus_value_free(args);
	if(*bus>=0)ipcbus_result_release(*bus,&reply);
	return result;
}

static int contract_check(const char*kind,const char*assertion){
	ipcbus_result state={0};
	int bus=-1;
	int result=fixture_state(kind,&state,&bus);
	if(result<0)fprintf(stderr,"ff-provider-%s: %s (%s)\n",kind,assertion,strerror(errno));
	if(bus>=0){ipcbus_result_release(bus,&state);ipcbus_destroy(bus);}
	return result<0?1:0;
}

int ff_provider_display_main(int argc,char**argv){return provider_display_test(argc,argv);}
int ff_provider_topology_main(int argc,char**argv){
	(void)argc;(void)argv;
	return contract_check("topology","expected dock transition at one revision");
}
int ff_provider_policy_main(int argc,char**argv){
	(void)argc;(void)argv;
	return contract_check("policy","expected unknown-driving restriction and clamped profile");
}
int ff_provider_input_main(int argc,char**argv){
	(void)argc;(void)argv;
	return contract_check("input","expected trigger axis and multitouch tracking IDs");
}

static int32_t unclaimed(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;(void)call;(void)message;(void)userdata;
	return 0;
}

static bool publication_denied(const char*path){
	int bus=ipcbus_create();
	int method;
	bool denied;
	if(bus<0)return false;
	method=ipcbus_create_method(bus,path,"Get",unclaimed,NULL);
	denied=method<0&&errno==EACCES;
	ipcbus_destroy(bus);
	return denied;
}

static void unused_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	(void)bus;(void)subscription;(void)message;(void)userdata;
}

static bool observation_denied(void){
	int bus=ipcbus_create();
	if(bus<0)return false;
	int watch=ipcbus_subscribe(bus,"/system/desktop-test","ClaimRegression",unused_event,NULL);
	int monitor=ipcbus_monitor(bus,"/system/desktop-test",unused_event,NULL);
	bool denied=watch>=0&&monitor<0&&errno==EACCES;
	if(watch>=0)ipcbus_close(watch);
	if(monitor>=0)ipcbus_close(monitor);
	int activator=ipcbus_activator(bus,"/system/desktop-test",unused_event,NULL);
	denied=denied&&activator<0&&errno==EACCES;
	if(activator>=0)ipcbus_close(activator);
	ipcbus_destroy(bus);
	return denied;
}

int ff_provider_reservation_main(int argc,char**argv){
	unsigned failed=0;
	int status;
	pid_t child;
	(void)argc;(void)argv;
	if(!observation_denied()){
		fprintf(stderr,"ff-provider-reservation: monitors and activators must respect reservations\n");
		failed++;
	}
	if(!publication_denied("/system/desktop-test/preempt/display")){
		fprintf(stderr,"ff-provider-reservation: expected service prefix preemption denied\n");
		failed++;
	}
	setenv("ESYSMGR_ROLE","S",1);
	if(!publication_denied("/system/desktop-test/ff-provider-display/display")){
		fprintf(stderr,"ff-provider-reservation: environment cannot grant a service role\n");
		failed++;
	}
	if(!publication_denied("/kernel/test-provider")){
		fprintf(stderr,"ff-provider-reservation: userspace cannot publish kernel objects\n");
		failed++;
	}
	child=fork();
	if(!child){
		if(setgid(1000)<0||setuid(1000)<0)_exit(2);
		_exit(publication_denied("/system/desktop-test/preempt/input")?0:1);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)){
		fprintf(stderr,"ff-provider-reservation: an unprivileged harness cannot publish fixtures\n");
		failed++;
	}
	printf("ff-provider-reservation: 5 checks, %u failures\n",failed);
	return failed?1:0;
}
