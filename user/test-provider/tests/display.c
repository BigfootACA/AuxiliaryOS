// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include"test.h"

static int display_request(struct provider_test*test,const char*event,int64_t now,
	int64_t output,int64_t frame,bool full,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test);
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"event",ipcbus_value_string(event));
	ipcbus_value_set(args,"timeMs",ipcbus_value_int(now));
	ipcbus_value_set(args,"output",ipcbus_value_int(output));
	ipcbus_value_set(args,"frame",ipcbus_value_int(frame));
	ipcbus_value_set(args,"damageWidth",ipcbus_value_int(full?800:100));
	ipcbus_value_set(args,"damageHeight",ipcbus_value_int(full?600:100));
	ipcbus_value_set(args,"fullRefresh",ipcbus_value_bool(full));
	status=provider_test_call(test,"Inject",args,reply);
	ipcbus_value_free(args);
	return status;
}

static int display_action(struct provider_test*test,const char*event,int64_t output,
	int64_t value,bool owner,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test);
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"event",ipcbus_value_string(event));
	ipcbus_value_set(args,"output",ipcbus_value_int(output));
	ipcbus_value_set(args,"owner",ipcbus_value_bool(owner));
	ipcbus_value_set(args,!strcmp(event,"selectWaveform")?"waveform":"profile",ipcbus_value_int(value));
	int status=provider_test_call(test,"Inject",args,reply);
	ipcbus_value_free(args);
	return status;
}

int provider_display_test(int argc,char**argv){
	struct provider_test test;
	ipcbus_result reply={0};
	ipcbus_view displays,watch,eink;
	int status=provider_test_open(&test,"display");
	(void)argc;(void)argv;
	if(status>=0)status=provider_test_configure(&test,"watch-eink",&reply);
	displays=ipcbus_view_get(reply.value,"displays");
	provider_test_expect(&test,status==0&&ipcbus_view_type(displays)==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(displays)==2,"expected two advertised test displays");
	if(status<0)goto out;
	watch=ipcbus_view_at(displays,0);
	eink=ipcbus_view_at(displays,1);
	provider_test_expect(&test,provider_test_text(reply.value,"evidence","model")&&
		provider_test_bool(reply.value,"independentScanouts",false),"model evidence does not claim independent scanouts");
	provider_test_expect(&test,provider_test_text(watch,"shape","round")&&
		provider_test_int(watch,"refreshCapHz",60),"round Watch has a bounded refresh capability");
	provider_test_expect(&test,provider_test_bool(eink,"eink",true)&&
		provider_test_bool(eink,"animations",false),"E-ink advertises update-only presentation");
	memset(&reply,0,sizeof(reply));
	status=display_action(&test,"selectWaveform",22,1,false,&reply);
	provider_test_expect(&test,status==-EACCES,"ordinary clients cannot select an output waveform");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_action(&test,"setPowerProfile",22,1,false,&reply);
	provider_test_expect(&test,status==-EACCES,"ordinary clients cannot set output power policy");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_action(&test,"selectWaveform",22,1,true,&reply);
	provider_test_expect(&test,status==-EOPNOTSUPP,
		"the output owner is told waveform control is unsupported");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_action(&test,"setPowerProfile",22,1,true,&reply);
	provider_test_expect(&test,status==-EOPNOTSUPP,
		"the output owner is told power control is unsupported");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",1000,11,1,false,&reply);
	watch=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),0);
	provider_test_expect(&test,status==0&&provider_test_int(watch,"submitted",1)&&
		provider_test_int(watch,"completed",0),"submission does not imply update completion");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"tick",1001,11,0,false,&reply);
	watch=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),0);
	provider_test_expect(&test,status==0&&provider_test_int(watch,"completed",1),"Watch completes on its model clock");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",1010,11,2,false,&reply);
	provider_test_expect(&test,status==-EAGAIN,"Watch rejects submissions over its refresh cap");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",1017,11,2,false,&reply);
	provider_test_expect(&test,status==-EAGAIN,"60 Hz Watch rejects the millisecond before its completion-based boundary");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",1018,11,2,false,&reply);
	watch=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),0);
	provider_test_expect(&test,status==0&&provider_test_int(watch,"submitted",2),
		"60 Hz Watch accepts exactly at its completion-based boundary");
	ipcbus_result_release(test.bus,&reply);
	for(int64_t frame=1;frame<=3;frame++){
		int64_t present=2000+(frame-1)*1120;
		if(frame>1){
			memset(&reply,0,sizeof(reply));
			status=display_request(&test,"present",present-1,22,frame,false,&reply);
			provider_test_expect(&test,status==-EAGAIN,
				"E-ink rejects the millisecond before its completion-based boundary");
			ipcbus_result_release(test.bus,&reply);
		}
		memset(&reply,0,sizeof(reply));
		status=display_request(&test,"present",present,22,frame,false,&reply);
		eink=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),1);
		provider_test_expect(&test,status==0&&provider_test_int(eink,"submitted",frame),
			"E-ink accepts bounded partial damage at its completion-based boundary");
		ipcbus_result_release(test.bus,&reply);
		memset(&reply,0,sizeof(reply));
		status=display_request(&test,"tick",present+119,22,0,false,&reply);
		eink=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),1);
		provider_test_expect(&test,status==0&&provider_test_int(eink,"completed",frame-1),"E-ink completion waits for the full update interval");
		ipcbus_result_release(test.bus,&reply);
		memset(&reply,0,sizeof(reply));
		status=display_request(&test,"tick",present+120,22,0,false,&reply);
		eink=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),1);
		provider_test_expect(&test,status==0&&provider_test_int(eink,"completed",frame),"E-ink reports completion after its model interval");
		ipcbus_result_release(test.bus,&reply);
	}
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",5359,22,4,true,&reply);
	provider_test_expect(&test,status==-EAGAIN,"E-ink full refresh also waits for the completion-based boundary");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",5360,22,4,false,&reply);
	provider_test_expect(&test,status==-EAGAIN,"periodic E-ink full refresh is required");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",5360,22,4,true,&reply);
	provider_test_expect(&test,status==0,"E-ink accepts a full refresh over its entire bounds");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"tick",5480,22,0,false,&reply);
	eink=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),1);
	provider_test_expect(&test,status==0&&provider_test_int(eink,"fullUpdates",1)&&
		provider_test_bool(eink,"fullRefreshDue",false),"a completed full refresh resets the partial budget");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",6479,22,5,false,&reply);
	provider_test_expect(&test,status==-EAGAIN,"completed E-ink full refresh advances the timing base");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",6480,22,5,false,&reply);
	eink=ipcbus_view_at(ipcbus_view_get(reply.value,"displays"),1);
	provider_test_expect(&test,status==0&&provider_test_int(eink,"submitted",5),
		"E-ink resumes partial updates exactly one period after full completion");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=display_request(&test,"present",7000,99,1,false,&reply);
	provider_test_expect(&test,status==-EACCES,"unleased output presentation is denied");
	provider_test_denials(&test);
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=provider_test_revoke(&test,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"revoked",true),
		"closing the display lease revokes its presentation methods");
out:
	if(test.bus>=0)ipcbus_result_release(test.bus,&reply);
	return provider_test_close(&test);
}
