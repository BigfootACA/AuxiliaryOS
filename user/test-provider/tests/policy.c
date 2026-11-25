// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<string.h>
#include"test.h"

static int policy_sample_mode(struct provider_test*test,int64_t time,const char*driving,int battery,
	int thermal,int requested,int hz,bool connected,const char*mode,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test);
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"timeMs",ipcbus_value_int(time));
	ipcbus_value_set(args,"driving",ipcbus_value_string(driving));
	ipcbus_value_set(args,"battery",ipcbus_value_int(battery));
	ipcbus_value_set(args,"thermal",ipcbus_value_int(thermal));
	ipcbus_value_set(args,"requestedProfile",ipcbus_value_int(requested));
	ipcbus_value_set(args,"requestedHz",ipcbus_value_int(hz));
	ipcbus_value_set(args,"connected",ipcbus_value_bool(connected));
	if(mode)ipcbus_value_set(args,"requestedMode",ipcbus_value_string(mode));
	status=provider_test_call(test,"Inject",args,reply);
	ipcbus_value_free(args);
	return status;
}

static int policy_sample(struct provider_test*test,int64_t time,const char*driving,int battery,
	int thermal,int requested,int hz,bool connected,ipcbus_result*reply){
	return policy_sample_mode(test,time,driving,battery,thermal,requested,hz,connected,NULL,reply);
}

int provider_policy_test(int argc,char**argv){
	struct provider_test test;
	ipcbus_result reply={0};
	int status=provider_test_open(&test,"policy");
	(void)argc;(void)argv;
	if(status>=0)status=provider_test_configure(&test,NULL,&reply);
	if(status<0){provider_test_expect(&test,false,"expected unknown-driving restriction and clamped profile");goto out;}
	provider_test_expect(&test,provider_test_text(reply.value,"driving","unknown")&&
		provider_test_bool(reply.value,"restricted",true),"missing driving state restricts activity policy");
	ipcbus_view profile=ipcbus_view_get(reply.value,"powerProfile");
	provider_test_expect(&test,provider_test_text(profile,"requested","performance")&&
		provider_test_text(profile,"effective","performance")&&
		provider_test_int(profile,"tdpWatts",20)&&
		provider_test_text(profile,"dvfsStrategy","performance")&&
		provider_test_int(profile,"refreshCapHz",120),
		"performance mode publishes its TDP, DVFS and refresh combination");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,100,"unknown",18,1,2,120,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"restricted",true)&&
		provider_test_int(reply.value,"requestedProfile",2)&&provider_test_int(reply.value,"effectiveProfile",1)&&
		provider_test_int(reply.value,"refreshCapHz",60)&&
		provider_test_text(reply.value,"effectiveMode","balanced")&&
		provider_test_int(reply.value,"effectiveTdpWatts",10)&&
		provider_test_text(reply.value,"effectiveDvfs","schedutil"),
		"expected unknown-driving restriction and clamped profile");
	profile=ipcbus_view_get(reply.value,"powerProfile");
	provider_test_expect(&test,provider_test_text(profile,"effective","balanced")&&
		provider_test_int(profile,"tdpWatts",10)&&provider_test_text(profile,"dvfsStrategy","schedutil"),
		"environment limits clamp the complete performance combination");
	provider_test_expect(&test,provider_test_int(reply.value,"limitsRevision",2),"thermal and battery limits commit at one limits revision");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,200,"parked",18,1,2,120,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"restricted",false)&&
		provider_test_int(reply.value,"limitsRevision",2),"driving changes preserve the current power limits revision");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,300,"moving",5,2,2,144,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"restricted",true)&&
		provider_test_int(reply.value,"effectiveProfile",0)&&provider_test_int(reply.value,"refreshCapHz",30)&&
		provider_test_int(reply.value,"limitsRevision",3),"critical thermal and battery limits override requested performance");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,400,"parked",100,0,2,90,true,&reply);
	provider_test_expect(&test,status==0&&provider_test_int(reply.value,"effectiveProfile",2)&&
		provider_test_int(reply.value,"refreshCapHz",90)&&provider_test_int(reply.value,"limitsRevision",4),
		"recovered limits permit a new profile and requested refresh rate");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample_mode(&test,500,"parked",100,0,0,120,true,"power-save",&reply);
	provider_test_expect(&test,status==0&&provider_test_text(reply.value,"effectiveMode","power-save")&&
		provider_test_int(reply.value,"effectiveTdpWatts",5)&&
		provider_test_text(reply.value,"effectiveDvfs","powersave")&&
		provider_test_int(reply.value,"refreshCapHz",60),
		"power-save mode switches TDP, DVFS and refresh together");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,600,"parked",100,0,2,90,false,&reply);
	provider_test_expect(&test,status==0&&provider_test_text(reply.value,"driving","unknown")&&
		provider_test_bool(reply.value,"restricted",true)&&provider_test_int(reply.value,"effectiveProfile",0)&&
		provider_test_int(reply.value,"effectiveTdpWatts",5)&&provider_test_text(reply.value,"effectiveDvfs","powersave"),
		"disconnected driving signal fails closed");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample_mode(&test,700,"parked",100,0,2,90,true,"turbo",&reply);
	provider_test_expect(&test,status==-EINVAL,"unknown performance modes are rejected");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample_mode(&test,800,"parked",100,0,2,90,true,"balanced",&reply);
	provider_test_expect(&test,status==-EINVAL,"a mode and numeric profile cannot disagree");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=policy_sample(&test,900,"parked",101,0,2,90,true,&reply);
	provider_test_expect(&test,status==-EINVAL,"out-of-range battery samples are rejected");
	provider_test_denials(&test);
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=provider_test_revoke(&test,&reply);
	provider_test_expect(&test,status==0&&provider_test_bool(reply.value,"connected",false)&&
		provider_test_text(reply.value,"driving","unknown")&&provider_test_bool(reply.value,"restricted",true),
		"revoking a driving provider preserves conservative restrictions");
	provider_test_expect(&test,provider_test_int(reply.value,"effectiveTdpWatts",5)&&
		provider_test_int(reply.value,"refreshCapHz",30)&&provider_test_text(reply.value,"effectiveDvfs","powersave"),
		"revoking a provider forces the conservative performance combination");
out:
	if(test.bus>=0)ipcbus_result_release(test.bus,&reply);
	return provider_test_close(&test);
}
