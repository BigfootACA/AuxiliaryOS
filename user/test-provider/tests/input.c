// SPDX-License-Identifier: LGPL-3.0-or-later
#include<tests/wait.h>
#include<errno.h>
#include<linux/input.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>
#include"test.h"

static ipcbus_value*report_event(unsigned type,unsigned code,int value){
	ipcbus_value*event=ipcbus_value_map();
	ipcbus_value_set(event,"type",ipcbus_value_int(type));
	ipcbus_value_set(event,"code",ipcbus_value_int(code));
	ipcbus_value_set(event,"value",ipcbus_value_int(value));
	return event;
}

static int input_report(struct provider_test*test,int64_t time,unsigned output,unsigned seat,
	const char*event,ipcbus_value*events,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test);
	int status;
	if(!args){ipcbus_value_free(events);return -ENOMEM;}
	ipcbus_value_set(args,"timeMs",ipcbus_value_int(time));
	ipcbus_value_set(args,"output",ipcbus_value_int(output));
	ipcbus_value_set(args,"seat",ipcbus_value_int(seat));
	ipcbus_value_set(args,"event",ipcbus_value_string(event));
	if(events)ipcbus_value_set(args,"events",events);
	status=provider_test_call(test,"Inject",args,reply);
	ipcbus_value_free(args);
	return status;
}

static ipcbus_value*two_contacts(void){
	ipcbus_value*events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_ABS,ABS_Z,127));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_RZ,255));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_HAT0X,-1));
	ipcbus_value_append(events,report_event(EV_KEY,BTN_SOUTH,1));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_SLOT,0));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_TRACKING_ID,101));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_POSITION_X,100));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_POSITION_Y,200));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_SLOT,1));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_TRACKING_ID,202));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_POSITION_X,300));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_POSITION_Y,400));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	return events;
}

static bool tracking_id(ipcbus_view state,size_t slot,int64_t expected){
	int64_t actual;
	return ipcbus_view_int(ipcbus_view_at(ipcbus_view_get(state,"trackingIds"),slot),&actual)&&actual==expected;
}

static bool contains_event(ipcbus_view state,int type,int code,int value){
	ipcbus_view events=ipcbus_view_get(state,"events");
	for(size_t index=0;index<ipcbus_view_count(events);index++){
		ipcbus_view event=ipcbus_view_at(events,index);
		if(provider_test_int(event,"type",type)&&provider_test_int(event,"code",code)&&
			provider_test_int(event,"value",value))return true;
	}
	return false;
}

static int harness_death(void){
	struct provider_test observer;
	ipcbus_result reply={0};
	pid_t child;
	int status=0;
	if(provider_test_observe(&observer,"input")<0)return 1;
	child=fork();
	if(!child){
		struct provider_test owner;
		int result=provider_test_open(&owner,"input");
		if(result>=0)result=provider_test_configure(&owner,NULL,&reply);
		ipcbus_result_release(owner.bus,&reply);
		memset(&reply,0,sizeof(reply));
		if(result>=0)result=input_report(&owner,100,11,7,"report",two_contacts(),&reply);
		_exit(result<0?1:0);
	}
	provider_test_expect(&observer,child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==0,"a leased harness can exit with active contacts");
	bool gone=false;
	test_wait_loop_state("leased input provider disappears after harness death","gone=%u",(unsigned)observer.gone){
		ipcbus_poll(observer.bus,100);
		if((gone=observer.gone))break;
	}
	provider_test_expect(&observer,gone,"harness death removes the leased input provider");
	int result=ipcbus_read_property(observer.bus,observer.path,"State",&reply);
	provider_test_expect(&observer,result<0,"dead harness state cannot remain readable");
	ipcbus_result_release(observer.bus,&reply);
	return provider_test_close(&observer);
}

int provider_input_test(int argc,char**argv){
	struct provider_test test;
	ipcbus_result reply={0};
	ipcbus_value*events;
	ipcbus_view stream,first,last;
	uint64_t before_cancel=0,after_cancel=0;
	int status=provider_test_open(&test,"input");
	(void)argc;(void)argv;
	if(status>=0)status=provider_test_configure(&test,NULL,&reply);
	if(status<0){provider_test_expect(&test,false,"expected trigger axis and multitouch tracking IDs");goto out;}
	provider_test_expect(&test,tracking_id(reply.value,0,-1)&&tracking_id(reply.value,9,-1),"touch slots start unassigned");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,100,11,7,"report",two_contacts(),&reply);
	stream=ipcbus_view_get(reply.value,"events");
	first=ipcbus_view_at(stream,0);
	last=ipcbus_view_at(stream,ipcbus_view_count(stream)?ipcbus_view_count(stream)-1:0);
	provider_test_expect(&test,status==0&&provider_test_int(first,"type",EV_ABS)&&
		provider_test_int(first,"code",ABS_Z)&&provider_test_int(first,"value",127)&&
		tracking_id(reply.value,0,101)&&tracking_id(reply.value,1,202),"expected trigger axis and multitouch tracking IDs");
	provider_test_expect(&test,ipcbus_view_count(stream)==13&&provider_test_int(last,"type",EV_SYN)&&
		provider_test_int(last,"code",SYN_REPORT),"trigger, hats, buttons and touch contacts share a complete evdev report");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_SLOT,2));
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_TRACKING_ID,101));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,200,11,7,"report",events,&reply);
	provider_test_expect(&test,status==-EEXIST,"simultaneous contacts cannot share a tracking ID");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=ipcbus_read_property(test.bus,test.path,"State",&reply);
	provider_test_expect(&test,status>=0&&tracking_id(reply.value,0,101)&&tracking_id(reply.value,1,202)&&
		tracking_id(reply.value,2,-1)&&provider_test_int(reply.value,"reports",1),"invalid reports leave slots and frame count unchanged");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,300,99,7,"cancel",NULL,&reply);
	provider_test_expect(&test,status==-EACCES,"input cannot target an unleased output");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,300,11,8,"cancel",NULL,&reply);
	provider_test_expect(&test,status==-EACCES,"input cannot target another seat");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_ABS,ABS_MT_POSITION_X,600));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,350,22,7,"report",events,&reply);
	provider_test_expect(&test,status==-EBUSY,"active contacts cannot migrate to a different leased output");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_KEY,KEY_ENTER,1));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,400,22,7,"report",events,&reply);
	provider_test_expect(&test,status==-EACCES,"CEC cannot bypass display focus");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_KEY,BTN_DPAD_RIGHT,1));
	ipcbus_value_append(events,report_event(EV_KEY,BTN_DPAD_RIGHT,0));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,450,22,7,"report",events,&reply);
	provider_test_expect(&test,status==0&&contains_event(reply.value,EV_KEY,BTN_DPAD_RIGHT,1),
		"gamepad D-pad buttons use Linux evdev codes");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_KEY,BTN_TL2,1));
	ipcbus_value_append(events,report_event(EV_KEY,BTN_TL2,0));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,460,22,7,"report",events,&reply);
	provider_test_expect(&test,status==0&&contains_event(reply.value,EV_KEY,BTN_TL2,1),
		"gamepad trigger buttons remain available to applications");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,400,22,7,"focus",NULL,&reply);
	provider_test_expect(&test,status==0&&tracking_id(reply.value,0,-1)&&tracking_id(reply.value,1,-1)&&
		provider_test_int(reply.value,"cancellations",1),"a focus move cancels every active contact once");
	provider_test_expect(&test,contains_event(reply.value,EV_KEY,BTN_SOUTH,0)&&
		contains_event(reply.value,EV_ABS,ABS_Z,0)&&contains_event(reply.value,EV_ABS,ABS_RZ,0)&&
		contains_event(reply.value,EV_ABS,ABS_HAT0X,0),"focus cancellation releases held buttons, triggers and hats");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	events=ipcbus_value_array();
	ipcbus_value_append(events,report_event(EV_KEY,KEY_ENTER,1));
	ipcbus_value_append(events,report_event(EV_KEY,KEY_ENTER,0));
	ipcbus_value_append(events,report_event(EV_SYN,SYN_REPORT,0));
	status=input_report(&test,500,22,7,"report",events,&reply);
	provider_test_expect(&test,status==0&&provider_test_int(reply.value,"output",22),"CEC reports follow the leased display focus");
	provider_test_revision(&reply,&before_cancel);
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,550,22,7,"cancel",NULL,&reply);
	provider_test_revision(&reply,&after_cancel);
	provider_test_expect(&test,status==0&&before_cancel==after_cancel&&
		ipcbus_view_count(ipcbus_view_get(reply.value,"events"))==3&&provider_test_int(reply.value,"reports",3),
		"idle cancellation preserves the last committed input report");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,600,11,7,"report",two_contacts(),&reply);
	provider_test_expect(&test,status==0,"released slots accept new tracking IDs");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	provider_test_denials(&test);
	status=provider_test_revoke(&test,&reply);
	provider_test_expect(&test,status>=0&&provider_test_bool(reply.value,"revoked",true)&&
		tracking_id(reply.value,0,-1)&&tracking_id(reply.value,1,-1)&&
		provider_test_int(reply.value,"cancellations",2),"lease loss cancels slots and revokes injection");
	ipcbus_result_release(test.bus,&reply);
	memset(&reply,0,sizeof(reply));
	status=input_report(&test,700,11,7,"cancel",NULL,&reply);
	provider_test_expect(&test,status==-EACCES,"a revoked lease cannot inject again");
out:
	if(test.bus>=0)ipcbus_result_release(test.bus,&reply);
	int result=provider_test_close(&test);
	if(!result)result=harness_death();
	return result;
}
