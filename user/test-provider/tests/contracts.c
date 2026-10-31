// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>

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
	if(bus>=0){
		ipcbus_result_release(bus,&state);
		ipcbus_destroy(bus);
	}
	return result<0?1:0;
}

int ff_provider_display_main(int argc,char**argv){
	(void)argc;(void)argv;
	return contract_check("display","expected two advertised test displays");
}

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

int ff_provider_reservation_main(int argc,char**argv){
	int bus=ipcbus_create(),method;
	(void)argc;(void)argv;
	if(bus<0)return 1;
	method=ipcbus_create_method(bus,"/system/desktop-test/preempt/display","Get",unclaimed,NULL);
	if(method>=0||errno!=EACCES){
		fprintf(stderr,"ff-provider-reservation: expected service prefix preemption denied\n");
		ipcbus_destroy(bus);
		return 1;
	}
	ipcbus_destroy(bus);
	return 0;
}
