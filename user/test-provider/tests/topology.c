// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<string.h>
#include"test.h"

static int topology_sample(struct provider_test*test,int64_t time,int angle,bool connected,bool dock,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test);
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"timeMs",ipcbus_value_int(time));
	ipcbus_value_set(args,"angle",ipcbus_value_int(angle));
	ipcbus_value_set(args,"connected",ipcbus_value_bool(connected));
	ipcbus_value_set(args,"dock",ipcbus_value_bool(dock));
	status=provider_test_call(test,"Inject",args,reply);
	ipcbus_value_free(args);
	return status;
}

int provider_topology_test(int argc,char**argv){
	struct provider_test test;
	ipcbus_result reply={0};
	uint64_t before=0,after=0;
	int status=provider_test_open(&test,"topology");
	(void)argc;(void)argv;
	if(status>=0)status=provider_test_configure(&test,NULL,&reply);
	provider_test_expect(&test,status==0,"expected dock transition at one revision");
	if(status<0)goto out;
	provider_test_expect(&test,provider_test_bool(reply.value,"known",false)&&
		provider_test_text(reply.value,"posture","unknown"),"missing angle starts with unknown posture");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,100,120,true,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"dock",false),"dock attach is debounced");
	provider_test_revision(&reply,&before);
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,299,121,true,true,&reply);
	provider_test_revision(&reply,&after);
	provider_test_expect(&test,status==0&&before==after&&provider_test_bool(reply.value,"dock",false),"noisy hinge samples do not commit a dock revision");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,300,119,true,true,&reply);
	provider_test_revision(&reply,&after);
	provider_test_expect(&test,status==0&&after==before+1&&provider_test_bool(reply.value,"dock",true)&&
		provider_test_text(reply.value,"posture","tabletop"),"expected dock transition at one revision");
	provider_test_expect(&test,ipcbus_view_count(ipcbus_view_get(reply.value,"regions"))==2,
		"tabletop has two usable regions around the hinge");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,400,-1,true,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"known",false)&&
		provider_test_text(reply.value,"posture","unknown"),"unknown angle removes stale tabletop regions");
	provider_test_expect(&test,ipcbus_view_count(ipcbus_view_get(reply.value,"regions"))==0,
		"unknown posture has no invented usable geometry");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,500,180,false,false,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"dock",false)&&
		provider_test_bool(reply.value,"connected",false),"detach clears dock and sensor state together");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=topology_sample(&test,499,180,true,false,&reply);
	provider_test_expect(&test,status==-ESTALE,"a late topology sample cannot restore detached coordinates");
	provider_test_denials(&test);
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=provider_test_revoke(&test,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"known",false)&&
		provider_test_bool(reply.value,"connected",false)&&provider_test_text(reply.value,"posture","unknown"),
		"revocation leaves no stale sensor or posture state");
out:
	if(test.bus>=0)ipcbus_result_release(test.bus,&reply);
	return provider_test_close(&test);
}
