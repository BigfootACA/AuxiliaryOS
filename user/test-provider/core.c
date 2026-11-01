// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/random.h>
#include"provider.h"

static volatile sig_atomic_t stopping;

bool test_provider_integer(ipcbus_view args,const char*key,int64_t min,int64_t max,int64_t*value){
	return ipcbus_view_int(ipcbus_view_get(args,key),value)&&*value>=min&&*value<=max;
}

bool test_provider_string(ipcbus_view args,const char*key,const char*expected){
	size_t length;
	const char*value=ipcbus_view_string(ipcbus_view_get(args,key),&length);
	return value&&length==strlen(expected)&&!memcmp(value,expected,length);
}

void test_provider_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

void test_provider_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

void test_provider_text(ipcbus_writer*writer,const char*key,const char*value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static void provider_write(struct test_provider*provider,ipcbus_writer*writer){
	ipcbus_write_map_begin(writer);
	test_provider_text(writer,"run",provider->run);
	test_provider_int(writer,"epoch",(int64_t)provider->epoch);
	test_provider_int(writer,"revision",(int64_t)provider->revision);
	test_provider_bool(writer,"active",provider->active);
	test_provider_bool(writer,"revoked",provider->revoked);
	test_provider_int(writer,"seat",provider->seat);
	ipcbus_write_key(writer,"outputs");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<provider->output_count;index++)ipcbus_write_int(writer,provider->outputs[index]);
	ipcbus_write_array_end(writer);
	provider->ops->write(provider,writer);
	ipcbus_write_map_end(writer);
}

static int provider_publish(struct test_provider*provider){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	provider_write(provider,&writer);
	result=ipcbus_property_set_writer(provider->state,&writer);
	if(!result)result=ipcbus_send_channel_writer(provider->changed,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static void provider_revoke(struct test_provider*provider){
	if(provider->revoked)return;
	provider->active=false;
	provider->revoked=true;
	provider->revision++;
	if(provider->ops->revoke)provider->ops->revoke(provider);
	if(provider->state>=0)(void)provider_publish(provider);
}

static void lifetime(int bus,int subscription,const ipcbus_message*message,void*userdata){
	struct test_provider*provider=userdata;
	(void)bus;(void)subscription;
	if(message->type==IPCBUS_MSG_UP)provider->lease_seen=true;
	if(message->type==IPCBUS_MSG_HANGUP||message->type==IPCBUS_MSG_LOST)provider_revoke(provider);
}

static bool lease_owner_matches(struct test_provider*provider,const char*path){
	ipcbus_result reply={0};
	bool matched=false;
	int64_t owner,kind;
	if(ipcbus_list(provider->bus,path,&reply)>=0&&reply.status>=0)
		for(size_t index=0;index<ipcbus_view_count(reply.value);index++){
			ipcbus_view entry=ipcbus_view_at(reply.value,index);
			if(test_provider_string(entry,"path",path)&&test_provider_string(entry,"name","Lifetime")&&
				ipcbus_view_int(ipcbus_view_get(entry,"kind"),&kind)&&kind==IPCBUS_OBJ_METHOD&&
				ipcbus_view_int(ipcbus_view_get(entry,"bus"),&owner)&&(uint64_t)owner==provider->owner)matched=true;
		}
	ipcbus_result_release(provider->bus,&reply);
	return matched;
}

static int provider_configure(struct test_provider*provider,ipcbus_view args){
	ipcbus_view outputs=ipcbus_view_get(args,"outputs");
	int64_t seat,output;
	uint32_t assigned[2];
	uint32_t old_seat=provider->seat,old_outputs[2];
	size_t old_count=provider->output_count;
	size_t count=ipcbus_view_count(outputs);
	int result;
	if(provider->active)return -EBUSY;
	if(ipcbus_view_type(outputs)!=IPCBUS_TYPE_ARRAY||!count||count>2||
		!test_provider_integer(args,"seat",0,UINT32_MAX,&seat))return -EINVAL;
	for(size_t index=0;index<count;index++){
		if(!ipcbus_view_int(ipcbus_view_at(outputs,index),&output)||output<0||output>UINT32_MAX)return -EINVAL;
		assigned[index]=(uint32_t)output;
		if(index&&assigned[index]==assigned[0])return -EINVAL;
	}
	memcpy(old_outputs,provider->outputs,sizeof(old_outputs));
	provider->seat=(uint32_t)seat;
	memcpy(provider->outputs,assigned,count*sizeof(*assigned));
	provider->output_count=count;
	result=provider->ops->configure(provider,args);
	if(result>0)provider->active=true;
	else if(result<0){
		provider->seat=old_seat;
		provider->output_count=old_count;
		memcpy(provider->outputs,old_outputs,sizeof(old_outputs));
	}
	return result;
}

static int32_t binding_probe(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;(void)call;(void)message;(void)userdata;
	return 0;
}

static int provider_check_binding(struct test_provider*provider,ipcbus_call*call){
	ipcbus_writer writer;
	int other=ipcbus_create(),method,result;
	bool denied,reservation_denied,binding_denied;
	if(other<0)return -errno;
	method=ipcbus_create_method(other,provider->path,"BindingProbe",binding_probe,NULL);
	denied=method<0&&errno==EACCES;
	reservation_denied=ipcbus_reserve_path(other,provider->path,"foreign-unit",NULL)<0&&errno==EPERM;
	binding_denied=ipcbus_bind_path(other,provider->path,other,provider->owner^1,0)<0&&errno==EPERM;
	ipcbus_destroy(other);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	test_provider_bool(&writer,"siblingDenied",denied);
	test_provider_bool(&writer,"reservationDenied",reservation_denied);
	test_provider_bool(&writer,"bindingDenied",binding_denied);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

enum provider_operation{PROVIDER_CONFIGURE,PROVIDER_CHECK_BINDING,PROVIDER_STOP,PROVIDER_INJECT};

static int32_t provider_call(ipcbus_call*call,const ipcbus_message*message,void*userdata,enum provider_operation operation){
	struct test_provider*provider=userdata;
	ipcbus_writer writer;
	int result;
	int64_t now,epoch;
	uint64_t previous_time=provider->time_ms;
	if(!call)return 0;
	if(message->bus!=provider->owner||provider->revoked||!provider->lease_seen)return -EACCES;
	if(!test_provider_string(message->value,"run",provider->run))return -EACCES;
	if(!test_provider_integer(message->value,"epoch",1,INT64_MAX,&epoch)||
		(uint64_t)epoch!=provider->epoch)return -ESTALE;
	if(operation==PROVIDER_CHECK_BINDING)return provider_check_binding(provider,call);
	if(operation==PROVIDER_CONFIGURE)result=provider_configure(provider,message->value);
	else if(operation==PROVIDER_STOP){
		provider_revoke(provider);
		return 0;
	}else{
		if(!provider->active)return -ENOTCONN;
		if(!test_provider_integer(message->value,"timeMs",0,INT64_MAX,&now))return -EINVAL;
		if((uint64_t)now<provider->time_ms)return -ESTALE;
		provider->time_ms=(uint64_t)now;
		result=provider->ops->inject(provider,message->value);
		if(result<0)provider->time_ms=previous_time;
	}
	if(result<0)return result;
	if(result>0){
		provider->revision++;
		if(provider_publish(provider)<0)return -errno;
	}
	ipcbus_writer_init(&writer,NULL,0);
	provider_write(provider,&writer);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t configure_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return provider_call(call,message,userdata,PROVIDER_CONFIGURE);
}

static int32_t binding_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return provider_call(call,message,userdata,PROVIDER_CHECK_BINDING);
}

static int32_t stop_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return provider_call(call,message,userdata,PROVIDER_STOP);
}

static int32_t inject_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return provider_call(call,message,userdata,PROVIDER_INJECT);
}

static void provider_signal(int number){
	(void)number;
	stopping=1;
}

int main(int argc,char**argv){
	struct test_provider provider={.bus=-1,.state=-1,.changed=-1};
	struct ipcbus_info info;
	const struct test_provider_ops*ops=NULL;
	char lease_path[96];
	ipcbus_writer initial;
	ipcbus_result lease_reply={0};
	int result=1;
	bool publication_open=true;
	if(argc!=3||!argv[2][0]||strlen(argv[2])>=sizeof(provider.run)||strchr(argv[2],'/'))return 2;
	USER_INITDATA_FOREACH(USER_INITDATA_TEST_PROVIDER,item){
		const struct test_provider_ops*candidate=item->value;
		if(!strcmp(candidate->name,argv[1]))ops=candidate;
	}
	if(!ops||ipcbus_sys_ctl(3,IPCBUS_CTL_INFO,&info)<0||!info.lease_bus)return 2;
	provider.ops=ops;
	provider.owner=info.lease_bus;
	if(!(provider.data=calloc(1,ops->size)))return 1;
	strcpy(provider.run,argv[2]);
	snprintf(provider.path,sizeof(provider.path),"/system/desktop-test/%s/%s",provider.run,ops->name);
	snprintf(lease_path,sizeof(lease_path),"/tests/desktop-lease/%llu",(unsigned long long)provider.owner);
	if(getrandom(&provider.epoch,sizeof(provider.epoch),0)!=(ssize_t)sizeof(provider.epoch))goto out;
	provider.epoch&=INT64_MAX;
	if(!provider.epoch)provider.epoch=1;
	if(signal(SIGTERM,provider_signal)==SIG_ERR||signal(SIGINT,provider_signal)==SIG_ERR)goto out;
	if((provider.bus=ipcbus_import(3))<0)goto out;
	if(ipcbus_watch_method(provider.bus,lease_path,"Lifetime",lifetime,&provider)<0)goto out;
	if(!lease_owner_matches(&provider,lease_path))goto out;
	if(ipcbus_call_method(provider.bus,lease_path,"Lifetime",NULL,&lease_reply)<0||lease_reply.status<0)goto out;
	ipcbus_result_release(provider.bus,&lease_reply);
	if(ipcbus_poll(provider.bus,0)<0||!provider.lease_seen||provider.revoked)goto out;
	if((provider.changed=ipcbus_create_channel(provider.bus,provider.path,"Changed"))<0)goto out;
	if(ipcbus_create_method(provider.bus,provider.path,"Configure",configure_method,&provider)<0||
		ipcbus_create_method(provider.bus,provider.path,"CheckBinding",binding_method,&provider)<0||
		ipcbus_create_method(provider.bus,provider.path,"Stop",stop_method,&provider)<0)goto out;
	if(ops->register_input){
		if(ops->register_input(&provider,inject_method)<0)goto out;
	}else if(ipcbus_create_method(provider.bus,provider.path,"Inject",inject_method,&provider)<0)goto out;
	ipcbus_writer_init(&initial,NULL,0);
	provider_write(&provider,&initial);
	provider.state=ipcbus_create_property_writer(provider.bus,provider.path,"State",IPCBUS_PROP_READONLY,&initial,NULL,NULL);
	ipcbus_writer_fini(&initial);
	if(provider.state<0)goto out;
	close(3);
	publication_open=false;
	while(!stopping){
		if(ipcbus_poll(provider.bus,-1)<0&&errno!=EINTR)goto out;
	}
	result=0;
out:
	if(publication_open)close(3);
	if(provider.bus>=0)ipcbus_result_release(provider.bus,&lease_reply);
	if(provider.bus>=0)ipcbus_destroy(provider.bus);
	free(provider.data);
	return result;
}
