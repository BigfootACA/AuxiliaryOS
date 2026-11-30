/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<gui/bus.h>
#include<gui/window-client.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define OUTPUT "/kernel/window/0"

/* Kept local so this test can be overlaid on the pre-activity archive. */
#define ACTIVITY_CREATED 1U
#define ACTIVITY_STARTED 2U
#define ACTIVITY_RESUMED 3U
#define ACTIVITY_STOPPED 5U

static unsigned checks,failures;

static bool check(bool ok,const char*what){
	checks++;
	if(!ok){
		failures++;
		printf("activity compatibility: FAIL %s (errno=%d)\n",what,errno);
	}
	return ok;
}

static void args_begin(ipcbus_writer*args,const gui_window_client*client){
	ipcbus_writer_init(args,NULL,0);
	ipcbus_write_map_begin(args);
	ipcbus_write_key(args,"client");
	ipcbus_write_int(args,client->id);
}

static void arg_int(ipcbus_writer*args,const char*name,int64_t value){
	ipcbus_write_key(args,name);
	ipcbus_write_int(args,value);
}

static int output_call(
	const gui_window_client*client,const char*method,ipcbus_writer*args,
	int64_t*id,ipcbus_shm_ref*pixels
){
	ipcbus_result reply={0};
	int r;
	ipcbus_write_map_end(args);
	r=ipcbus_call_method_writer(gui_bus(),OUTPUT,method,args,&reply);
	ipcbus_writer_fini(args);
	if(r<0)return -errno;
	r=reply.status;
	if(!r&&id&&!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),id))r=-EPROTO;
	if(pixels){
		*pixels=(ipcbus_shm_ref){.fd=-1};
		if(!r&&ipcbus_view_get(reply.value,"pixels").at&&
			ipcbus_view_take_shm(ipcbus_view_get(reply.value,"pixels"),pixels)<0)r=-EPROTO;
	}
	ipcbus_result_release(gui_bus(),&reply);
	(void)client;
	return r;
}

static int output_action(const gui_window_client*client,const char*method,ipcbus_shm_ref*pixels){
	ipcbus_writer args;
	args_begin(&args,client);
	return output_call(client,method,&args,NULL,pixels);
}

static int read_activity(const gui_window_client*client){
	char path[64];
	ipcbus_result result={0};
	int64_t state;
	int r;
	snprintf(path,sizeof(path),OUTPUT "/clients/%u",client->id);
	r=ipcbus_read_property(gui_bus(),path,"Activity",&result);
	if(r<0)return -errno;
	r=result.status;
	if(!r&&!ipcbus_view_int(ipcbus_view_get(result.value,"state"),&state))r=-EPROTO;
	ipcbus_result_release(gui_bus(),&result);
	return r?r:(state<0||state>UINT32_MAX?-EPROTO:(int)state);
}

static void test_activity_lifecycle(void){
	gui_window_client client;
	ipcbus_writer args;
	ipcbus_shm_ref pixels={.fd=-1};
	ipcbus_shm_ref buffer={.fd=-1};
	int64_t id;
	int created_state,resumed_state,stopped_state,r;
	gui_window_client_init(&client);
	if(!check(gui_window_client_open(&client,0)==0,"open the output bus"))goto out;
	args_begin(&args,&client);
	arg_int(&args,"width",128);
	arg_int(&args,"height",96);
	arg_int(&args,"format",WINDOW_FORMAT_BGRA8888);
	ipcbus_write_key(&args,"activity");
	ipcbus_write_bool(&args,true);
	r=output_call(&client,"Create",&args,&id,&pixels);
	check(r==0&&pixels.fd<0,
		"activity Create withholds a drawing buffer until the window can draw");
	if(pixels.fd>=0){close(pixels.fd);pixels.fd=-1;}
	created_state=read_activity(&client);
	check(created_state==(int)ACTIVITY_CREATED,
		"activity Create publishes a Created property");
	args_begin(&args,&client);
	ipcbus_write_key(&args,"visible");
	ipcbus_write_bool(&args,true);
	check(output_call(&client,"SetVisible",&args,NULL,NULL)==0,
		"making the activity visible starts drawing");
	for(unsigned i=0;i<300&&(resumed_state=read_activity(&client))!=(int)ACTIVITY_RESUMED&&
		resumed_state!=(int)ACTIVITY_STARTED;i++)usleep(10000);
	check(resumed_state==(int)ACTIVITY_STARTED||resumed_state==(int)ACTIVITY_RESUMED,
		"visible activity has a readable lifecycle property");
	r=output_action(&client,"Buffer",&buffer);
	check(r==0&&buffer.fd>=0,"a resumed activity obtains a fresh buffer");
	if(buffer.fd>=0){close(buffer.fd);buffer.fd=-1;}
	args_begin(&args,&client);
	ipcbus_write_key(&args,"visible");
	ipcbus_write_bool(&args,false);
	check(output_call(&client,"SetVisible",&args,NULL,NULL)==0,
		"hiding the activity stops drawing");
	for(unsigned i=0;i<300&&(stopped_state=read_activity(&client))!=(int)ACTIVITY_STOPPED;i++)usleep(10000);
	check(stopped_state==(int)ACTIVITY_STOPPED,
		"minimizing the activity reaches Stopped");
	errno=0;
	r=output_action(&client,"Buffer",&buffer);
	check(r==-EAGAIN&&buffer.fd<0,
		"a stopped activity rejects buffer acquisition and releases staging");
	if(buffer.fd>=0)close(buffer.fd);
destroy:
	(void)output_action(&client,"Destroy",NULL);
out:
	if(pixels.fd>=0)close(pixels.fd);
	if(buffer.fd>=0)close(buffer.fd);
	(void)gui_window_client_close(&client);
}

int main(void){
	setvbuf(stdout,NULL,_IONBF,0);
	test_activity_lifecycle();
	printf("activity compatibility: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
