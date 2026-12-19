// SPDX-License-Identifier: LGPL-3.0-or-later
#include<tests/wait.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>
#include"test.h"

static void property_event(int bus,int sub,const ipcbus_message*message,void*userdata){
	struct provider_test*test=userdata;
	(void)bus;(void)sub;
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_CHANGED){test->ready=true;test->gone=false;}
	if(message->type==IPCBUS_MSG_CHANGED)test->changes++;
	if(message->type==IPCBUS_MSG_HANGUP)test->gone=true;
}

static int32_t lifetime(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;(void)call;(void)message;(void)userdata;
	return 0;
}

void provider_test_expect(struct provider_test*test,bool pass,const char*assertion){
	test->checks++;
	if(pass)return;
	test->failed++;
	fprintf(stderr,"%s: %s\n",test->run,assertion);
}

ipcbus_value*provider_test_args(struct provider_test*test){
	ipcbus_value*args=ipcbus_value_map();
	if(args)ipcbus_value_set(args,"run",ipcbus_value_string(test->run));
	if(args)ipcbus_value_set(args,"epoch",ipcbus_value_int((int64_t)test->epoch));
	return args;
}

int provider_test_call(struct provider_test*test,const char*method,ipcbus_value*args,ipcbus_result*result){
	const char*path=!strcmp(method,"Inject")?test->inject_path:test->path;
	int status=ipcbus_call_method(test->bus,path,method,args,result);
	if(status>=0)status=result->status;
	return status;
}

static int manager_call(struct provider_test*test,const char*method){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"name",ipcbus_value_string(test->unit));
	status=ipcbus_call_method(test->bus,"/system/esysmgr",method,args,&reply);
	if(status<0)status=-errno;
	if(status>=0)status=reply.status;
	if(status<0&&geteuid()==0)fprintf(stderr,"%s: %s returned %d\n",test->run,method,status);
	ipcbus_result_release(test->bus,&reply);
	ipcbus_value_free(args);
	return status;
}

/* The manager watches this connection's lifetime method before it is bound. */
static int watch_client(struct provider_test*test){
	char path[96];
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int status;
	snprintf(path,sizeof(path),"/tests/desktop-lease/%llu",
		(unsigned long long)ipcbus_bus_id(test->bus));
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"path",ipcbus_value_string(path));
	ipcbus_value_set(args,"member",ipcbus_value_string("Lifetime"));
	ipcbus_value_set(args,"ownerEpoch",ipcbus_value_int((int64_t)ipcbus_bus_id(test->bus)));
	status=ipcbus_call_method(test->bus,"/system/esysmgr","WatchClient",args,&reply);
	if(status>=0)status=reply.status;
	ipcbus_result_release(test->bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static void start_denials(struct provider_test*test){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int other=ipcbus_create(),status;
	pid_t child;
	if(!args||other<0){provider_test_expect(test,false,"prepare a forged lease descriptor");goto out;}
	ipcbus_value_set(args,"name",ipcbus_value_string(test->unit));
	ipcbus_value_set(args,"lease",ipcbus_value_fd(other));
	status=ipcbus_call_method(test->bus,"/system/esysmgr","StartBound",args,&reply);
	provider_test_expect(test,status<0&&errno==EBADF,"bus descriptors cannot be passed through queued calls");
	ipcbus_result_release(test->bus,&reply);
	memset(&reply,0,sizeof(reply));
	ipcbus_value_set(args,"lease",ipcbus_value_int((int64_t)ipcbus_bus_id(test->bus)));
	status=ipcbus_call_method(test->bus,"/system/esysmgr","StartBound",args,&reply);
	provider_test_expect(test,status>=0&&reply.status==-EINVAL,"a caller-supplied bus number cannot replace the authenticated lease");
	ipcbus_result_release(test->bus,&reply);
	child=fork();
	if(!child){
		struct provider_test unprivileged;
		if(setgid(1000)<0||setuid(1000)<0||provider_test_observe(&unprivileged,"display")<0)_exit(2);
		status=manager_call(&unprivileged,"StartBound");
		_exit(status==-EACCES||(status==-1&&errno==EACCES)?0:1);
	}
	status=0;
	provider_test_expect(test,child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"an unprivileged harness cannot start a leased system provider");
out:
	ipcbus_value_free(args);
	if(other>=0)ipcbus_destroy(other);
}

int provider_test_observe(struct provider_test*test,const char*kind){
	*test=(struct provider_test){.bus=-1};
	snprintf(test->run,sizeof(test->run),"ff-provider-%s",kind);
	snprintf(test->unit,sizeof(test->unit),"test-provider-%s",kind);
	snprintf(test->path,sizeof(test->path),"/system/desktop-test/%s/%s",test->run,kind);
	if(!strcmp(kind,"input"))snprintf(test->inject_path,sizeof(test->inject_path),"/desktop/wm/test-%s",test->run);
	else strcpy(test->inject_path,test->path);
	if((test->bus=ipcbus_create())<0)return -1;
	ipcbus_set_timeout(test->bus,TEST_WAIT_MS);
	return ipcbus_watch_property(test->bus,test->path,"State",property_event,test)<0?-1:0;
}

int provider_test_open(struct provider_test*test,const char*kind){
	char lease_path[96];
	ipcbus_result state={0};
	int64_t epoch;
	uint64_t deadline;
	if(provider_test_observe(test,kind)<0)return -1;
	start_denials(test);
	snprintf(lease_path,sizeof(lease_path),"/tests/desktop-lease/%llu",(unsigned long long)ipcbus_bus_id(test->bus));
	if((test->lifetime=ipcbus_create_method(test->bus,lease_path,"Lifetime",lifetime,test))<0)return -1;
	if(watch_client(test)<0)return -1;
	if(manager_call(test,"StartBound")<0)return -1;
	deadline=test_wait_now()+10000;
	while(!test->ready&&!test->gone){
		if(ipcbus_poll(test->bus,100)<0&&errno!=EINTR)return -1;
		if(test_wait_now()>=deadline){
			fprintf(stderr,"%s: timed out waiting for State (gone=%u)\n",
				test->run,test->gone);
			return -1;
		}
	}
	if(!test->ready){
		fprintf(stderr,"%s: provider exited before publishing State\n",test->run);
		return -1;
	}
	if(ipcbus_read_property(test->bus,test->path,"State",&state)<0)return -1;
	bool valid=ipcbus_view_int(ipcbus_view_get(state.value,"epoch"),&epoch)&&epoch>0;
	if(valid)test->epoch=(uint64_t)epoch;
	ipcbus_result_release(test->bus,&state);
	return valid?0:-1;
}

static bool manager_stopped(struct provider_test*test){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	bool stopped=false;
	if(!args)return false;
	ipcbus_value_set(args,"name",ipcbus_value_string(test->unit));
	if(ipcbus_call_method(test->bus,"/system/esysmgr","Get",args,&reply)>=0&&reply.status>=0)
		stopped=provider_test_text(reply.value,"status","stopped");
	ipcbus_result_release(test->bus,&reply);
	ipcbus_value_free(args);
	return stopped;
}

int provider_test_close(struct provider_test*test){
	if(test->bus>=0){
		bool stopped=false;
		int status=manager_call(test,"Stop");
		provider_test_expect(test,status>=0,"provider unit stops");
		{
			test_wait _do_wait=test_wait_begin("loop exit when ipcbus_poll(test->bus,100)<0&&errno!=EINTR",__FILE__,__LINE__);
			do{
				if(ipcbus_poll(test->bus,100)<0&&errno!=EINTR)break;
				stopped=manager_stopped(test);
			}while(((!stopped||(test->ready&&!test->gone)) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		if(test->ready)provider_test_expect(test,test->gone,"provider objects are removed after unit stop");
		provider_test_expect(test,stopped,"the provider process is reaped before the next lease starts");
		ipcbus_destroy(test->bus);
		test->bus=-1;
	}
	printf("%s: %u checks, %u failures\n",test->run,test->checks,test->failed);
	return test->failed?1:0;
}

bool provider_test_int(ipcbus_view value,const char*key,int64_t expected){
	int64_t actual;
	return ipcbus_view_int(ipcbus_view_get(value,key),&actual)&&actual==expected;
}

bool provider_test_text(ipcbus_view value,const char*key,const char*expected){
	size_t length;
	const char*actual=ipcbus_view_string(ipcbus_view_get(value,key),&length);
	return actual&&length==strlen(expected)&&!memcmp(actual,expected,length);
}

bool provider_test_bool(ipcbus_view value,const char*key,bool expected){
	bool actual;
	return ipcbus_view_bool(ipcbus_view_get(value,key),&actual)&&actual==expected;
}

bool provider_test_revision(ipcbus_result*result,uint64_t*revision){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(result->value,"revision"),&value)||value<0)return false;
	*revision=(uint64_t)value;
	return true;
}

int provider_test_configure(struct provider_test*test,const char*preset,ipcbus_result*reply){
	ipcbus_value*args=provider_test_args(test),*outputs=ipcbus_value_array();
	int status;
	if(!args||!outputs){ipcbus_value_free(args);ipcbus_value_free(outputs);return -ENOMEM;}
	ipcbus_value_append(outputs,ipcbus_value_int(11));
	ipcbus_value_append(outputs,ipcbus_value_int(22));
	ipcbus_value_set(args,"outputs",outputs);
	ipcbus_value_set(args,"seat",ipcbus_value_int(7));
	if(preset)ipcbus_value_set(args,"preset",ipcbus_value_string(preset));
	status=provider_test_call(test,"Configure",args,reply);
	ipcbus_value_free(args);
	return status;
}

void provider_test_denials(struct provider_test*test){
	ipcbus_result reply={0};
	ipcbus_value*args=provider_test_args(test);
	int other=ipcbus_create();
	int status;
	if(args){
		status=provider_test_call(test,"CheckBinding",args,&reply);
		provider_test_expect(test,status==0&&provider_test_bool(reply.value,"siblingDenied",true)&&
			provider_test_bool(reply.value,"reservationDenied",true)&&provider_test_bool(reply.value,"bindingDenied",true),
			"a second connection with the same service role cannot claim or reserve its names");
		ipcbus_result_release(test->bus,&reply);
		memset(&reply,0,sizeof(reply));
	}
	if(other<0||!args){provider_test_expect(test,false,"create an independent caller connection");goto out;}
	status=ipcbus_call_method(other,test->inject_path,"Inject",args,&reply);
	provider_test_expect(test,status<0?errno==EACCES:reply.status==-EACCES,
		"same-uid sibling connection cannot inject with another lease");
	ipcbus_result_release(other,&reply);
	memset(&reply,0,sizeof(reply));
	ipcbus_value_set(args,"run",ipcbus_value_string("other-session"));
	status=provider_test_call(test,"Inject",args,&reply);
	provider_test_expect(test,status==-EACCES,"cross-session injection is denied");
	ipcbus_result_release(test->bus,&reply);
	memset(&reply,0,sizeof(reply));
	ipcbus_value_set(args,"run",ipcbus_value_string(test->run));
	ipcbus_value_set(args,"epoch",ipcbus_value_int((int64_t)(test->epoch^1)));
	status=provider_test_call(test,"Inject",args,&reply);
	provider_test_expect(test,status==-ESTALE||status==-EACCES,"stale provider epochs cannot mutate a restarted session");
	ipcbus_result_release(test->bus,&reply);
out:
	ipcbus_value_free(args);
	if(other>=0)ipcbus_destroy(other);
}

int provider_test_revoke(struct provider_test*test,ipcbus_result*reply){
	uint64_t before=0,after=0;
	int status=ipcbus_read_property(test->bus,test->path,"State",reply);
	if(status<0||!provider_test_revision(reply,&before))return -EIO;
	ipcbus_result_release(test->bus,reply);
	memset(reply,0,sizeof(*reply));
	if(ipcbus_close(test->lifetime)<0)return -errno;
	test->lifetime=-1;
	for(;;){
		if(ipcbus_poll(test->bus,100)<0&&errno!=EINTR)return -errno;
		status=ipcbus_read_property(test->bus,test->path,"State",reply);
		if(status>=0&&provider_test_bool(reply->value,"revoked",true))break;
		ipcbus_result_release(test->bus,reply);
		memset(reply,0,sizeof(*reply));
	}
	provider_test_expect(test,provider_test_bool(reply->value,"active",false)&&
		provider_test_revision(reply,&after)&&after==before+1,
		"lease loss commits one inactive revision");
	return 0;
}
