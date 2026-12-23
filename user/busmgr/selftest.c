/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"selftest.h"
#include"model.h"
#include"busctl.h"
#include<ipcbus.h>
#include<cJSON.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/resource.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned checks,failures;
static ipcbus_call*deferred_call;
static unsigned counted;
static const char*page_path;
static int page_calls,page_fail,page_bad;
static char long_text[2048];

static void check(bool condition,const char*what){
	checks++;
	if(condition)return;
	failures++;
	fprintf(stderr,"busmgr selftest: %s\n",what);
}

static int32_t echo(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	ipcbus_writer writer;
	int result;
	(void)bus,(void)opaque;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_INVALID)
		result=ipcbus_write_view(&writer,message->value);
	else result=0;
	if(!result)result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t delay_reply(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus,(void)message,(void)opaque;
	deferred_call=ipcbus_defer(call);
	return 0;
}

static int32_t count_reply(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus,(void)message,(void)opaque;
	counted++;
	return ipcbus_reply(call,0,NULL)<0?-errno:0;
}

static int page_row(ipcbus_writer*w,const char*path,const char*name){
	int r=ipcbus_write_map_begin(w);
	if(!r)r=ipcbus_write_key(w,"path");
	if(!r)r=ipcbus_write_string(w,path);
	if(!r)r=ipcbus_write_key(w,"name");
	if(!r)r=ipcbus_write_string(w,name);
	if(!r)r=ipcbus_write_key(w,"kind");
	if(!r)r=ipcbus_write_int(w,IPCBUS_OBJ_METHOD);
	return r?r:ipcbus_write_map_end(w);
}

static int page_cursor(ipcbus_writer*w,const char*path,const char*name){
	int r=ipcbus_write_map_begin(w);
	if(!r)r=ipcbus_write_key(w,"path");
	if(!r)r=ipcbus_write_string(w,path);
	if(!r)r=ipcbus_write_key(w,"name");
	if(!r)r=ipcbus_write_string(w,name);
	if(!r)r=ipcbus_write_key(w,"kind");
	if(!r)r=ipcbus_write_int(w,IPCBUS_OBJ_METHOD);
	return r?r:ipcbus_write_map_end(w);
}

static int32_t page_list(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	ipcbus_writer writer;
	const char*name;
	int page=++page_calls,status=1,r=0;
	(void)bus,(void)message,(void)opaque;
	if(page_fail&&page==page_fail)return -EIO;
	name=page==1?"PageOne":"PageTwo";
	ipcbus_writer_init(&writer,NULL,0);
	if(!(r=ipcbus_write_map_begin(&writer))&&!(r=ipcbus_write_key(&writer,"entries")))
		r=ipcbus_write_array_begin(&writer);
	if(!r)r=page_row(&writer,page_path,name);
	if(!r)r=ipcbus_write_array_end(&writer);
	if(!r)r=ipcbus_write_key(&writer,"next");
	if(!r){
		if(page_bad==1&&page==1)r=page_cursor(&writer,"","");
		else if(page_bad==3)r=page_cursor(&writer,"/a","a");
		else if(page==1)r=page_cursor(&writer,"/zz-page","zz-page");
		else r=ipcbus_write_null(&writer);
	}
	if(!r)r=ipcbus_write_map_end(&writer);
	if(page_bad==2)status=0;
	if(!r)r=ipcbus_reply_writer(call,status,&writer);
	ipcbus_writer_fini(&writer);
	return r<0?-errno:0;
}

static pid_t page_server_start(void){
	pid_t pid;
	char ready;
	int pipefd[2],bus;
	if(pipe(pipefd)<0)return -1;
	if((pid=fork())<0){
		close(pipefd[0]),close(pipefd[1]);
		return -1;
	}
	if(!pid){
		close(pipefd[0]);
		if((bus=ipcbus_create())<0)_exit(1);
		if(ipcbus_create_method(bus,page_path,"ListPage",page_list,NULL)<0)_exit(2);
		ready=1;
		if(write(pipefd[1],&ready,1)!=1)_exit(3);
		close(pipefd[1]);
		for(;;)(void)ipcbus_poll(bus,-1);
	}
	close(pipefd[1]);
	if(read(pipefd[0],&ready,1)!=1){
		close(pipefd[0]);
		(void)kill(pid,SIGKILL);
		(void)waitpid(pid,NULL,0);
		return -1;
	}
	close(pipefd[0]);
	return pid;
}

static void page_server_stop(pid_t pid){
	if(pid<=0)return;
	(void)kill(pid,SIGKILL);
	(void)waitpid(pid,NULL,0);
}

static int open_fds(void){
	int count=0;
	for(int fd=0;fd<1024;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static __attribute__((noinline)) void test_refresh_failure_cleanup(int bus){
	busmgr_model*model;
	pid_t server;
	int before;
	if(!(model=malloc(sizeof(*model)))){
		check(false,"allocates a failed-refresh model");
		return;
	}
	before=open_fds();
	if(busmgr_model_init(model,bus,page_path)<0){
		check(false,"initializes a failed-refresh model");
		busmgr_model_destroy(model);
		free(model);
		check(open_fds()==before,"releases a model after initialization fails");
		return;
	}
	model->list_path=page_path,model->paged=0;
	page_fail=1;
	server=page_server_start();
	if(server>0){
		check(busmgr_refresh(model)<0&&errno==EIO&&model->error==BUSMGR_ERROR_LIST,
			"fails the forced refresh");
		page_server_stop(server);
	}else check(false,"starts the failing paging stub");
	page_fail=0;
	busmgr_model_destroy(model);
	free(model);
	check(open_fds()==before,"releases the model descriptors after a failed refresh");
}

static busmgr_entry*snapshot_entry(const char*path,const char*name){
	busmgr_entry*entry;
	if(!(entry=calloc(1,sizeof(*entry))))return NULL;
	snprintf(entry->path,sizeof(entry->path),"%s",path);
	snprintf(entry->name,sizeof(entry->name),"%s",name);
	entry->kind=IPCBUS_OBJ_PROPERTY;
	return entry;
}

static void prepare_snapshot_model(busmgr_model*model,int bus,const char*path,const char*name){
	memset(model,0,sizeof(*model));
	model->bus=bus,model->name_watch=model->property_watch=model->channel_watch=-1;
	model->call_handle=-1;
	model->entries=snapshot_entry(path,name);
	if(model->entries)model->count=model->capacity=1;
	if((model->properties=malloc(8*sizeof(*model->properties)))){
		memset(model->properties,0xa5,8*sizeof(*model->properties));
		model->property_capacity=8;
	}
}

static __attribute__((noinline)) void test_property_snapshots(
	int bus,const char*path,int null_property
){
	busmgr_model*model;
	ipcbus_value*value;
	const char*text=NULL;
	if(!(model=malloc(sizeof(*model)))){
		check(false,"allocates a property snapshot model");
		return;
	}
	prepare_snapshot_model(model,bus,path,"NullProperty");
	check(model->entries&&model->properties,"prepares poisoned property storage");
	check(busmgr_select_path(model,path)==0,"reads a null property snapshot");
	check(model->property_count==1&&model->properties[0].state==BUSMGR_VALUE_NONE&&
		model->properties[0].value==NULL,"keeps a null snapshot freeable");
	value=ipcbus_value_int(5);
	check(value&&ipcbus_property_set(null_property,value)==0,"updates the null property");
	ipcbus_value_free(value);
	test_wait_loop_state("NullProperty becomes present with value 5","text=%s",text?:"null"){
		if(busmgr_property_state(model,"NullProperty",&text)==BUSMGR_VALUE_PRESENT&&
			text&&!strcmp(text,"5"))break;
		if(ipcbus_poll(bus,100)<0)break;
	}
	check(text&&!strcmp(text,"5"),"updates a poisoned property slot in place");
	value=ipcbus_value_null();
	if(value)check(ipcbus_property_set(null_property,value)==0,"writes a live null value");
	ipcbus_value_free(value);
	test_wait_loop_state("NullProperty becomes none","text=%s",text?:"null"){
		if(busmgr_property_state(model,"NullProperty",&text)==BUSMGR_VALUE_NONE&&!text)break;
		if(ipcbus_poll(bus,100)<0)break;
	}
	check(text==NULL&&busmgr_property_state(model,"NullProperty",NULL)==BUSMGR_VALUE_NONE,
		"keeps a live null update typed as none");
	check(busmgr_select_path(model,path)==0&&
		busmgr_property_state(model,"NullProperty",&text)==BUSMGR_VALUE_NONE&&!text,
		"shows the same none state from a refresh");
	value=ipcbus_value_int(7);
	check(value&&ipcbus_property_set(null_property,value)==0,"writes after a live null value");
	ipcbus_value_free(value);
	test_wait_loop_state("NullProperty becomes present with value 7","text=%s",text?:"null"){
		if(busmgr_property_state(model,"NullProperty",&text)==BUSMGR_VALUE_PRESENT&&
			text&&!strcmp(text,"7"))break;
		if(ipcbus_poll(bus,100)<0)break;
	}
	check(text&&!strcmp(text,"7"),"returns a null property to present");
	check(busmgr_select_path(model,path)==0&&
		busmgr_property_state(model,"NullProperty",&text)==BUSMGR_VALUE_PRESENT&&
		text&&!strcmp(text,"7"),"keeps a present value consistent across a refresh");
	value=ipcbus_value_null();
	if(value)check(ipcbus_property_set(null_property,value)==0,"restores the null property");
	ipcbus_value_free(value);
	test_wait_while(busmgr_property_state(model,"NullProperty",NULL)!=BUSMGR_VALUE_NONE)
		if(ipcbus_poll(bus,100)<0)break;
	busmgr_model_destroy(model);
	prepare_snapshot_model(model,bus,path,"MissingProperty");
	check(busmgr_select_path(model,path)==0,"reads a missing property snapshot");
	check(model->property_count==1&&model->properties[0].state==BUSMGR_VALUE_UNAVAILABLE&&
		model->properties[0].value==NULL,"keeps an unavailable snapshot freeable");
	busmgr_model_destroy(model);
	prepare_snapshot_model(model,bus,"not/absolute","Gone");
	check(busmgr_select_path(model,"not/absolute")<0&&model->error==BUSMGR_ERROR_READ,
		"reports a failed property read");
	check(model->property_count==1&&model->properties[0].value==NULL,
		"keeps a failed-read snapshot freeable");
	busmgr_model_destroy(model);
	free(model);
}

static __attribute__((noinline)) void test_name_watch_failure(int bus){
	struct rlimit old,low;
	busmgr_model*model;
	int saved,r,fds,watch,code;
	busmgr_error error;
	if(!(model=malloc(sizeof(*model)))){
		check(false,"allocates a name watch model");
		return;
	}
	if(getrlimit(RLIMIT_NOFILE,&old)<0){
		check(false,"reads the descriptor limit");
		free(model);
		return;
	}
	fds=open_fds();
	low=old,low.rlim_cur=(rlim_t)fds;
	if(low.rlim_cur>=old.rlim_cur||setrlimit(RLIMIT_NOFILE,&low)<0){
		check(false,"lowers the descriptor limit");
		free(model);
		return;
	}
	r=busmgr_model_init(model,bus,"/");
	saved=errno;
	watch=model->name_watch,error=model->error,code=model->error_code;
	busmgr_model_destroy(model);
	free(model);
	check(setrlimit(RLIMIT_NOFILE,&old)==0,"restores the descriptor limit");
	check(r<0&&saved==EMFILE&&watch==-1&&error==BUSMGR_ERROR_NAME_WATCH&&code==EMFILE,
		"reports a failed name watch");
}

static bool has_entry(const busmgr_model*model,const char*path,const char*name,unsigned kind){
	for(size_t i=0;i<model->count;i++)if(model->entries[i].kind==(int64_t)kind&&
		!strcmp(model->entries[i].path,path)&&!strcmp(model->entries[i].name,name))return true;
	return false;
}

static bool wait_call(busmgr_model*model,const char*expected){
	test_wait_while(model->call_pending)if(ipcbus_poll(model->bus,100)<0)break;
	return !model->call_pending&&model->call_result&&!strcmp(model->call_result,expected);
}

static bool deferred_ready(void*opaque){
	(void)opaque;
	return deferred_call!=NULL;
}

static bool refresh_ready(void*opaque){
	return busmgr_needs_refresh(opaque);
}

static void clear_refresh(busmgr_model*model){
	model->refresh_due=model->bg_refresh_due=false;
	model->pending_name_count=0;
}

static void poll_for_bound(busmgr_model*model,bool(*done)(void*),void*opaque,
	const char*condition,const char*file,unsigned line){
	test_wait wait=test_wait_begin(condition,file,line);
	for(;;){
		bool ready=done(opaque);
		if(ready)return;
		test_wait_check(&wait,true,"callback=%s observed=%u",condition,ready);
		if(ipcbus_poll(model->bus,100)<0&&errno!=EINTR){
			fprintf(stderr,"FAIL: test wait failed: %s at %s:%u; last callback=0 errno=%d\n",
				condition,file,line,errno);
			_exit(1);
		}
	}
}
#define poll_for(model,done,opaque) \
	poll_for_bound((model),(done),(opaque),#done,__FILE__,__LINE__)

static bool poll_barrier(busmgr_model*model,const char*path){
	uint64_t request;
	return !busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_NONE,"",&request)&&
		wait_call(model,"null");
}

static void test_value_formatter(void){
	ipcbus_writer writer;
	ipcbus_fdset fds;
	ipcbus_view view;
	const void*data;
	size_t length;
	char text[512];
	char path[64];
	int fd,file;
	int32_t numbers[1];
	FILE*stream;
	char*heap;
	cJSON*json;
	if((fd=open("/dev/zero",O_RDONLY|O_CLOEXEC))<0){
		check(false,"opens a descriptor for the SHM formatter test");
		return;
	}
	ipcbus_writer_init(&writer,NULL,0);
	check(ipcbus_write_shm(&writer,fd,1048575,1048576,false)==0,"encodes a large SHM value");
	check(ipcbus_writer_finish(&writer,&data,&length)==0,"finishes the large SHM value");
	numbers[0]=fd,fds=(ipcbus_fdset){.fds=numbers,.count=1};
	view=ipcbus_view_root(data,length,&fds);
	heap=value_string(view,-1);
	check(heap&&strlen(heap)>63&&strstr(heap,"\"writable\":false}}")!=NULL,
		"heap SHM output keeps its final brace");
	json=heap?cJSON_Parse(heap):NULL;
	check(json!=NULL,"heap SHM output is complete JSON");
	cJSON_Delete(json);
	snprintf(path,sizeof(path),"/tmp/busmgr-value-%d",(int)getpid());
	file=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	stream=file>=0?fdopen(file,"w+"):NULL;
	check(stream!=NULL,"opens a formatter output file");
	if(stream){
		value_print(stream,view,-1);
		check(fflush(stream)==0&&fseek(stream,0,SEEK_SET)==0,"rewinds formatter output");
		memset(text,0,sizeof(text));
		check(fread(text,1,sizeof(text)-1,stream)>0,"reads formatter output");
		check(heap&&!strcmp(text,heap),"CLI SHM output matches the complete heap output");
		fclose(stream);
	}else if(file>=0)close(file);
	unlink(path);
	free(heap);
	ipcbus_writer_fini(&writer);
	close(fd);
}

/* Closes and recreates the channel the model listens to; returns the last one. */
static __attribute__((noinline)) int test_removed_channel(busmgr_model*model,const char*path,int channel){
	ipcbus_value*value;
	check(model->channel_listening&&model->channel_watch>=0,"still listens to the test channel");
	(void)ipcbus_close(channel);
	channel=ipcbus_create_channel(model->bus,path,"TestChannel");
	check(channel>=0,"recreates the test channel");
	test_wait_while(!model->bg_refresh_due)if(ipcbus_poll(model->bus,100)<0)break;
	check(busmgr_refresh(model)==0&&model->channel_listening&&model->channel_watch>=0,
		"keeps listening to a channel that came back before the refresh");
	value=ipcbus_value_string("came-back");
	check(value&&ipcbus_send_channel(channel,value)==0,"sends an event on the recreated channel");
	ipcbus_value_free(value);
	test_wait_while(!strstr(busmgr_log_text(model),"came-back"))if(ipcbus_poll(model->bus,100)<0)break;
	check(strstr(busmgr_log_text(model),"came-back")!=NULL,"logs events of the recreated channel");
	(void)ipcbus_close(channel);
	clear_refresh(model);
	test_wait_while(!model->bg_refresh_due)if(ipcbus_poll(model->bus,100)<0)break;
	check(busmgr_refresh(model)==0&&!has_entry(model,path,"TestChannel",IPCBUS_OBJ_CHANNEL)&&
		!model->channel_listening&&model->channel_watch<0&&!model->channel_path[0]&&
		!model->channel_name[0]&&model->details_dirty,
		"stops listening to a removed channel");
	channel=ipcbus_create_channel(model->bus,path,"TestChannel");
	check(channel>=0&&busmgr_refresh(model)==0&&
		has_entry(model,path,"TestChannel",IPCBUS_OBJ_CHANNEL)&&!model->channel_listening,
		"a channel that returns later is not shown as listening");
	check(busmgr_toggle_channel(model,path,"TestChannel")==0&&model->channel_listening,
		"listens to the returned channel again");
	return channel;
}

int busmgr_selftest(int bus){
	ipcbus_set_timeout(bus,TEST_WAIT_MS);
	char path[96],child[128],marker[160],pages[96];
	busmgr_model*model=NULL;
	int property=-1,child_property=-1,null_property=-1,method=-1,channel=-1,later=-1;
	int count_method=-1;
	int discovered=-1,fds_before,init_result;
	ipcbus_value*value=NULL;
	size_t visible=0;
	uint64_t request=0,request_a=0,request_b=0;
	snprintf(path,sizeof(path),"/system/busmgr-test-%d",(int)getpid());
	snprintf(child,sizeof(child),"%s/child",path);
	snprintf(pages,sizeof(pages),"/system/busmgr-pages-%d",(int)getpid());
	page_path=pages;
	test_value_formatter();
	value=ipcbus_value_int(7);
	if(value)property=ipcbus_create_property(bus,path,"TestProperty",0,value,NULL,NULL);
	ipcbus_value_free(value);
	value=ipcbus_value_int(99);
	if(value)child_property=ipcbus_create_property(bus,child,"TestProperty",0,value,NULL,NULL);
	ipcbus_value_free(value);
	null_property=ipcbus_create_property(bus,path,"NullProperty",0,NULL,NULL,NULL);
	method=ipcbus_create_method(bus,path,"Echo",echo,NULL);
	channel=ipcbus_create_channel(bus,path,"TestChannel");
	later=ipcbus_create_method(bus,path,"Later",delay_reply,NULL);
	count_method=ipcbus_create_method(bus,path,"Count",count_reply,NULL);
	check(property>=0&&child_property>=0&&null_property>=0&&method>=0&&channel>=0&&
		later>=0&&count_method>=0,"creates test objects");
	if(property<0||child_property<0||null_property<0||method<0||channel<0||later<0)goto out;
	if(!(model=malloc(sizeof(*model))))goto out;
	fds_before=open_fds();
	init_result=busmgr_model_init(model,bus,path);
	check(init_result==0,"lists the bus");
	if(init_result<0){
		busmgr_model_destroy(model);
		free(model);
		model=NULL;
		check(open_fds()==fds_before,"releases a failed model initialization");
	}else{
		uint64_t epoch=model->source_epoch;
		check(epoch!=0,"initializes a nonzero bus source epoch");
		check(busmgr_refresh(model)==0&&model->source_epoch==epoch,
			"refresh keeps the source epoch for stable tree anchors");
		{
			int burst[512];
			size_t burst_count=0;
			char name[32];
			clear_refresh(model);
			for(unsigned index=0;index<512U;index++){
				snprintf(name,sizeof(name),"Burst%03u",index);
				burst[burst_count]=ipcbus_create_method(bus,path,name,echo,NULL);
				if(burst[burst_count]>=0)burst_count++;
			}
			test_wait_while(!model->bg_refresh_due)if(ipcbus_poll(bus,100)<0)break;
			check(burst_count>64U&&model->bg_refresh_due&&!model->refresh_due&&
				model->source_epoch==epoch,
				"a lost name notification refresh keeps the source epoch for tree anchors");
			for(size_t index=0;index<burst_count;index++)(void)ipcbus_close(burst[index]);
		}
	}
	test_refresh_failure_cleanup(bus);
	test_name_watch_failure(bus);
	if(!model)goto out;
	check(has_entry(model,path,"TestProperty",IPCBUS_OBJ_PROPERTY),"finds the test property");
	check(has_entry(model,child,"TestProperty",IPCBUS_OBJ_PROPERTY),"finds the child property");
	check(has_entry(model,path,"Echo",IPCBUS_OBJ_METHOD),"finds the test method");
	check(has_entry(model,path,"TestChannel",IPCBUS_OBJ_CHANNEL),"finds the test channel");
	check(busmgr_select_path(model,path)==0,"selects the test path");
	check(busmgr_property_state(model,"TestProperty",NULL)==BUSMGR_VALUE_PRESENT,
		"reads the property value");
	check(busmgr_property_state(model,"NullProperty",NULL)==BUSMGR_VALUE_NONE,"keeps a null value typed");
	test_property_snapshots(bus,path,null_property);
	value=ipcbus_value_int(100);
	check(value&&ipcbus_property_set(child_property,value)==0,"writes the child property");
	ipcbus_value_free(value);
	check(poll_barrier(model,path),"dispatches the descendant update before checking its isolation");
	{
		const char*text=NULL;
		check(busmgr_property_state(model,"TestProperty",&text)==BUSMGR_VALUE_PRESENT&&text&&!strcmp(text,"7"),
			"ignores a descendant property with the same name");
	}
	value=ipcbus_value_int(9);
	check(value&&ipcbus_property_set(property,value)==0,"writes the test property");
	ipcbus_value_free(value);
	test_wait_loop("TestProperty becomes present with value 9"){
		const char*text=NULL;
		if(busmgr_property_state(model,"TestProperty",&text)==BUSMGR_VALUE_PRESENT&&text&&!strcmp(text,"9"))break;
		if(ipcbus_poll(bus,100)<0)break;
	}
	{
		const char*text=NULL;
		check(busmgr_property_state(model,"TestProperty",&text)==BUSMGR_VALUE_PRESENT&&text&&!strcmp(text,"9"),
			"watches the selected property change");
	}
	check(busmgr_toggle_channel(model,path,"TestChannel")==0,"subscribes to the test channel");
	check(busmgr_toggle_channel(model,"not/absolute","TestChannel")<0,
		"rejects a failed channel replacement");
	check(model->channel_listening&&!strcmp(model->channel_path,path)&&
		!strcmp(model->channel_name,"TestChannel"),"keeps the old channel after replacement fails");
	value=ipcbus_value_int(42);
	check(value&&ipcbus_send_channel(channel,value)==0,"sends a test event");
	ipcbus_value_free(value);
	snprintf(marker,sizeof(marker),"%s/TestChannel 42",path);
	test_wait_while(!strstr(busmgr_log_text(model),marker))if(ipcbus_poll(bus,100)<0)break;
	check(strstr(busmgr_log_text(model),marker)!=NULL,"logs the channel event through the old watch");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_JSON,"\"hello\"",&request)==0&&request!=0,
		"calls the test method");
	check(wait_call(model,"\"hello\"")&&model->call_result_request==request,
		"receives the method answer with its request identity");
	fds_before=open_fds();
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_JSON,
		"{\"$fd\":\"/dev/zero\"}",&request)==0,"calls with an FD argument");
	test_wait_while(model->call_pending)if(ipcbus_poll(bus,100)<0)break;
	check(!model->call_pending&&model->call_result&&strstr(model->call_result,"\"$fd\""),
		"receives the FD answer");
	check(open_fds()==fds_before,"closes a submitted FD argument");
	fds_before=open_fds();
	{
		bool failed=true;
		for(unsigned i=0;i<32;i++)if(busmgr_call(model,"/system/no-such-object","Echo",
			BUSMGR_ARGUMENT_JSON,"{\"$fd\":\"/dev/zero\"}",&request)>=0)failed=false;
		check(failed,"rejects repeated submissions to a missing object");
	}
	check(open_fds()==fds_before,"closes FD arguments after failed submissions");
	fds_before=open_fds();
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_JSON,
		"{\"fd\":{\"$fd\":\"/dev/zero\"},\"bad\":{\"$int\":\"x\"}}",&request)<0&&
		model->call_kind==BUSMGR_CALL_JSON_INVALID,"reports a nested FD parse failure");
	check(open_fds()==fds_before,"closes FDs before a nested value fails");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_STRING,"world",&request)==0,
		"calls with a string argument");
	check(wait_call(model,"\"world\""),"receives the string answer");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_INTEGER,"0x2a",&request)==0,
		"calls with an integer argument");
	check(wait_call(model,"42"),"receives the integer answer");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_BOOLEAN,"true",&request)==0,
		"calls with a boolean argument");
	check(wait_call(model,"true"),"receives the boolean answer");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_NONE,"",&request)==0,
		"calls without an argument");
	check(wait_call(model,"null"),"receives the null answer");
	{
		memset(long_text,'x',sizeof(long_text)-1);
		long_text[sizeof(long_text)-1]=0;
		check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_STRING,long_text,&request)==0,
			"calls with a long string");
		test_wait_while(model->call_pending)if(ipcbus_poll(bus,100)<0)break;
		check(!model->call_pending&&model->call_result&&
			strlen(model->call_result)==sizeof(long_text)+1U&&model->call_result[0]=='\"'&&
			model->call_result[strlen(model->call_result)-1]=='\"',
			"keeps a method reply larger than one kilobyte");
	}
	check(busmgr_call(model,path,"Later",BUSMGR_ARGUMENT_NONE,"",&request_a)==0&&request_a!=0,
		"starts a delayed call");
	poll_for(model,deferred_ready,NULL);
	request_b=request_a+1;
	value=ipcbus_value_string("later");
	check(deferred_call&&value&&ipcbus_reply(deferred_call,0,value)==0,
		"completes the delayed call after its owner is gone");
	ipcbus_value_free(value);
	deferred_call=NULL;
	test_wait_while(model->call_pending)if(ipcbus_poll(bus,100)<0)break;
	check(!model->call_pending&&busmgr_call_result_owned(model,request_a)&&
		!busmgr_call_result_owned(model,request_b)&&model->call_result&&
		!strcmp(model->call_result,"\"later\""),
		"delivers a delayed reply only to its owning request, not a later dialog");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_BOOLEAN,"maybe",&request)<0&&request!=0&&
		model->call_kind==BUSMGR_CALL_BOOLEAN_EXPECTED&&model->call_result_request==request,
		"reports an invalid boolean as typed state");
	check(busmgr_call(model,path,"Echo",BUSMGR_ARGUMENT_JSON,"{\"key\":1,\"key\":2}",&request)<0&&request!=0&&
		model->call_kind==BUSMGR_CALL_JSON_INVALID&&model->call_result_request==request,
		"reports invalid JSON as typed state");
	{
		static const char*invalid[]={"{","","true false","{\"a\":1}junk"};
		bool rejected=true;
		for(size_t i=0;i<sizeof(invalid)/sizeof(*invalid);i++)
			if(busmgr_call(model,path,"Count",BUSMGR_ARGUMENT_JSON,invalid[i],&request)>=0||
				model->call_kind!=BUSMGR_CALL_JSON_INVALID)rejected=false;
		check(poll_barrier(model,path),"dispatches earlier submissions before checking rejected JSON");
		check(rejected&&counted==0,"rejects incomplete, empty and trailing JSON before submission");
		check(busmgr_call(model,path,"Count",BUSMGR_ARGUMENT_JSON," \n42\t ",&request)==0,
			"submits one JSON value within whitespace");
		test_wait_while(model->call_pending)if(ipcbus_poll(bus,100)<0)break;
		check(!model->call_pending&&counted==1,"runs a method once for valid JSON");
	}
	check(busmgr_select_path(model,"not/absolute")<0&&
		model->error!=BUSMGR_ERROR_NONE,"surfaces a failed property watch");
	check(busmgr_select_path(model,path)==0,"restores the selected test path");
	model->tree_dirty=model->tree_selection_dirty=false;
	check(busmgr_select_path(model,path)==0&&model->tree_selection_dirty&&!model->tree_dirty,
		"selecting a path only invalidates the visible tree rows");
	model->tree_selection_dirty=false;
	model->tree_dirty=model->tree_selection_dirty=true;
	check(busmgr_take_tree_dirty(model)==(BUSMGR_TREE_REFRESH|BUSMGR_TREE_SELECTION)&&
		!model->tree_dirty&&!model->tree_selection_dirty,
		"one sync takes refresh and selection changes without dropping either");
	clear_refresh(model);
	value=ipcbus_value_int(1);
	for(unsigned i=0;i<300;i++)if(value&&ipcbus_property_set(property,value)<0)break;
	ipcbus_value_free(value);
	poll_for(model,refresh_ready,model);
	check(model->bg_refresh_due,"schedules a re-read after lost property events");
	clear_refresh(model);
	for(unsigned i=0;i<BUSMGR_LOG_COUNT;i++){
		char payload[480],text[512];
		memset(payload,'a'+(i%26),sizeof(payload)-1);
		payload[sizeof(payload)-1]=0;
		snprintf(text,sizeof(text),"marker-%02u-%s",i,payload);
		value=ipcbus_value_string(text);
		if(value)check(ipcbus_send_channel(channel,value)==0,"sends a long log event");
		ipcbus_value_free(value);
		snprintf(marker,sizeof(marker),"marker-%02u",i);
		test_wait_while(!strstr(busmgr_log_text(model),marker))if(ipcbus_poll(bus,100)<0)break;
	}
	snprintf(marker,sizeof(marker),"marker-%02u",BUSMGR_LOG_COUNT-1U);
	check(strstr(busmgr_log_text(model),marker)!=NULL,"shows the newest long log event");
	clear_refresh(model);
	discovered=ipcbus_create_method(bus,path,"Discovered",echo,NULL);
	check(discovered>=0,"creates an object after model init");
	poll_for(model,refresh_ready,model);
	check(model->pending_name_count==1&&!model->bg_refresh_due&&!model->refresh_due,
		"schedules a refresh for a created object");
	check(busmgr_refresh(model)==0&&has_entry(model,path,"Discovered",IPCBUS_OBJ_METHOD),
		"adds a created object to the tree");
	if(discovered>=0)(void)ipcbus_close(discovered);
	discovered=-1;
	clear_refresh(model);
	{
		uint64_t epoch=model->source_epoch;
		poll_for(model,refresh_ready,model);
		check(model->bg_refresh_due&&model->source_epoch!=epoch,
			"schedules a refresh for a removed object");
		check(busmgr_refresh(model)==0&&!has_entry(model,path,"Discovered",IPCBUS_OBJ_METHOD),
			"removes a closed object from the tree");
		epoch=model->source_epoch;
		discovered=ipcbus_create_method(bus,path,"Transient",echo,NULL);
		check(discovered>=0,"creates a short-lived object");
		poll_for(model,refresh_ready,model);
		if(discovered>=0)(void)ipcbus_close(discovered);
		discovered=-1;
		test_wait_while(model->pending_name_count)if(ipcbus_poll(bus,100)<0)break;
		check(!busmgr_needs_refresh(model)&&model->source_epoch==epoch,
			"an object that comes and goes needs no new listing");
	}
	channel=test_removed_channel(model,path,channel);
	{
		size_t page_count=0;
		pid_t server;
		model->list_path=pages,model->paged=0;
		page_fail=page_bad=0;
		server=page_server_start();
		check(server>0,"starts the paging stub");
		if(server>0){
			check(busmgr_refresh(model)==0&&model->paged==1&&
				has_entry(model,pages,"PageOne",IPCBUS_OBJ_METHOD)&&
				has_entry(model,pages,"PageTwo",IPCBUS_OBJ_METHOD),
				"loads all pages of a paged listing");
			page_count=model->count;
			page_server_stop(server);
			server=page_server_start();
			if(server>0)check(busmgr_refresh(model)==0&&model->count==page_count&&
				has_entry(model,pages,"PageOne",IPCBUS_OBJ_METHOD),
				"repeats a paged listing");
			page_server_stop(server);
			page_fail=2,server=page_server_start();
			if(server>0)check(busmgr_refresh(model)<0&&errno==EIO&&
				model->error==BUSMGR_ERROR_LIST&&model->count==page_count&&
				has_entry(model,pages,"PageOne",IPCBUS_OBJ_METHOD),
				"keeps the old tree when a later page fails");
			page_server_stop(server);
			page_fail=1,server=page_server_start();
			if(server>0)check(busmgr_refresh(model)<0&&errno==EIO&&
				model->count==page_count,"keeps the old tree when the first page fails");
			page_server_stop(server);
			page_fail=0,page_bad=1,server=page_server_start();
			if(server>0)check(busmgr_refresh(model)<0&&errno==EBADMSG&&
				model->count==page_count,"rejects a malformed page cursor");
			page_server_stop(server);
			page_bad=2,server=page_server_start();
			if(server>0)check(busmgr_refresh(model)<0&&errno==EBADMSG&&
				model->count==page_count,"rejects a page whose count does not match");
			page_server_stop(server);
			page_bad=3,server=page_server_start();
			if(server>0)check(busmgr_refresh(model)<0&&errno==EBADMSG&&
				model->count==page_count,"rejects a cursor that does not advance");
			page_server_stop(server);
		}
		page_bad=0,model->list_path="/bus",model->paged=0;
		check(busmgr_refresh(model)==0,"restores the bus listing");
	}
	(void)busmgr_set_filter(model,"Echo");
	for(size_t i=0;i<model->count;i++)if(!strcmp(model->entries[i].path,path)&&
		busmgr_entry_visible(model,&model->entries[i]))visible++;
	check(visible==1,"filters the object tree");
	(void)busmgr_set_filter(model,"");
out:
	if(model){
		busmgr_model_destroy(model);
		free(model);
	}
	if(property>=0)(void)ipcbus_close(property);
	if(child_property>=0)(void)ipcbus_close(child_property);
	if(null_property>=0)(void)ipcbus_close(null_property);
	if(method>=0)(void)ipcbus_close(method);
	if(channel>=0)(void)ipcbus_close(channel);
	if(later>=0)(void)ipcbus_close(later);
	if(count_method>=0)(void)ipcbus_close(count_method);
	if(discovered>=0)(void)ipcbus_close(discovered);
	printf("busmgr selftest: %u passed, %u failed\n",checks,failures);
	return failures?1:0;
}
