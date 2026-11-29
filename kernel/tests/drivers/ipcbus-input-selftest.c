/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-input-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/video/kiosk-guard.h>

static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	if(out_len)reply_len=*out_len;
	return r?:status<0?-status:0;
}

static uint8_t request_data[8192]__attribute__((aligned(8)));

static int finish(ipcbus_writer*w,const void**data,size_t*length){
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length<=sizeof(request_data)){
		memcpy(request_data,*data,*length);
		*data=request_data;
	}else if(!r)r=EMSGSIZE;
	ipcbus_writer_fini(w);
	return r;
}

static uint64_t property_value[2048];

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int empty_call(ipcbus_kconn*conn,const char*path,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,name,data,length,&length);
	return r;
}

static int list_mode(const char*path,const char*name,unsigned kind,
	unsigned*mode){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(NULL,"/bus","List",data,length,&length);
	if(r)return r;
	ipcbus_view rows=ipcbus_view_root(reply,reply_len,NULL);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t row_kind,row_mode;
		if(!row_path||!row_name||strcmp(row_path,path)||
		   strcmp(row_name,name))continue;
		if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&row_kind)||
		   !ipcbus_view_int(ipcbus_view_get(row,"mode"),&row_mode))return EBADMSG;
		if((unsigned)row_kind!=kind)return ENOENT;
		*mode=(unsigned)row_mode;
		return 0;
	}
	return ENOENT;
}

typedef struct input_event_row{
	int64_t sequence,type,code,value;
	uint64_t timestamp_ns;
	bool clocked;
}input_event_row;

static int recv_event(ipcbus_kconn*conn,input_event_row*out){
	for(unsigned attempt=0;attempt<16;attempt++){
		struct ipcbus_recv_ent ent;
		size_t got=0;
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view view=ipcbus_kconn_value(conn,&ent);
			ipcbus_view clock=ipcbus_view_get(view,"clock");
			ipcbus_view stamp=clock.at?ipcbus_view_get(view,"timestamp_ns"):
				ipcbus_view_get(view,"monotonic_ns");
			int64_t timestamp=0;
			r=!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&out->sequence)||
			   !ipcbus_view_int(ipcbus_view_get(view,"type"),&out->type)||
			   !ipcbus_view_int(ipcbus_view_get(view,"code"),&out->code)||
			   !ipcbus_view_int(ipcbus_view_get(view,"value"),&out->value)||
			   !ipcbus_view_int(stamp,&timestamp)?EBADMSG:0;
			out->clocked=clock.at;
			out->timestamp_ns=(uint64_t)timestamp;
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			return r;
		}
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
	return EAGAIN;
}

static void drain(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t got;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)&&got){
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
}

static bool no_input_event(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t count=0;
	for(;;){
		int r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&count);
		if(r==EAGAIN||!count)return true;
		if(r)return false;
		if(ent.type==IPCBUS_MSG_EVENT)return false;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&count);
		}
	}
}

static bool receive_one_event(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t count=0;
	int r=selftest_wait_recv(conn,NULL,0,&ent,1,&count);
	if(r||!count)return false;
	if(ent.off!=IPCBUS_OFF_NONE){
		uint32_t handle=ent.handle;
		(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&count);
	}
	return ent.type==IPCBUS_MSG_EVENT;
}

static void kiosk_channel_revoke_behavior_test(void){
	ipcbus_kconn*sync=NULL,*held=NULL;
	ipcbus_ksub*sync_sub=NULL,*held_sub=NULL;
	ipcbus_kchannel*channel=NULL;
	int r;
	if(cmdline_lookup("kiosk_guard_behavior_test")<0)return;
	r=ipcbus_kchannel_create("/kernel/input","kiosk-revoke",&channel);
	check(!r,"create a production IPCBUS channel for revoke testing");
	if(r)return;
	check(!ipcbus_kconn_create(0,&sync)&&!ipcbus_kconn_create(0,&held),
		"create independent prefix queue observers");
	if(!sync||!held)goto out;
	check(!ipcbus_kconn_subscribe_ex(sync,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,10,&sync_sub)&&
		!ipcbus_kconn_subscribe_ex(held,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,11,&held_sub),
		"subscribe both observers to the channel prefix");
	if(!sync_sub||!held_sub)goto out;
	drain(sync);drain(held);
	check(!ipcbus_kchannel_send(channel,NULL,0),
		"send a production channel event before revoke");
	check(receive_one_event(sync),
		"one observer receives the event before revoke");
	check(!no_input_event(held),
		"the second observer retains the event until revoke");
	ipcbus_kchannel_destroy(channel);
	channel=NULL;
	check(no_input_event(held),
		"channel destruction clears prefix queues before returning");
out:
	if(sync_sub)ipcbus_ksub_destroy(sync_sub);
	if(held_sub)ipcbus_ksub_destroy(held_sub);
	if(sync)ipcbus_kconn_destroy(sync);
	if(held)ipcbus_kconn_destroy(held);
	if(channel)ipcbus_kchannel_destroy(channel);
}

static int find_object(input_dev*dev,char*path,size_t size){
	input_record*records;
	size_t written=0,total=0;
	int r;
	if((r=input_inventory_snapshot(NULL,0,&written,&total))&&r!=ENOSPC)return r;
	if(!total)return ENOENT;
	if(!(records=malloc(total*sizeof(*records))))return ENOMEM;
	r=input_inventory_snapshot(records,total,&written,&total);
	if(!r||r==ENOSPC){
		r=ENOENT;
		for(size_t i=0;i<written;i++)if(!strcmp(records[i].name,dev->name)){
			if(snprintf(path,size,"/kernel/input/%llu",
			   (unsigned long long)records[i].id)>=(int)size)r=ENAMETOOLONG;
			else r=0;
			break;
		}
	}
	free(records);
	return r;
}

static int open_session(ipcbus_kconn*conn,const char*path,char*out,
	size_t size){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Open",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	int64_t instance;
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&instance)||instance<=0)
		return EBADMSG;
	strcpy(out,created);
	return 0;
}

static int snapshot(ipcbus_kconn*conn,const char*path,const char*name,
	ipcbus_view*out){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Snapshot",data,length,&length)))return r;
	*out=ipcbus_view_root(reply,reply_len,NULL);
	return 0;
}

static bool array_has(ipcbus_view array,int64_t wanted){
	for(size_t i=0;i<ipcbus_view_count(array);i++){
		int64_t value;
		if(ipcbus_view_int(ipcbus_view_at(array,i),&value)&&value==wanted)
			return true;
	}
	return false;
}

static int configuration(const char*path,const char*clock,int type,int code,
	bool filtered){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int32_t status=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"clock");ipcbus_write_string(&w,clock);
	ipcbus_write_key(&w,"event_masks");ipcbus_write_array_begin(&w);
	if(filtered){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");ipcbus_write_int(&w,type);
		ipcbus_write_key(&w,"codes");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,code);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	r=ipcbus_kproperty_write(path,"Configuration",data,length,0,&status);
	return r?:status<0?-status:0;
}

static int grab(ipcbus_kconn*conn,const char*path,bool exclusive){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"exclusive");ipcbus_write_bool(&w,exclusive);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Grab",data,length,&length);
	return r;
}

static int inject(ipcbus_kconn*conn,const char*path,int type,int code,
	int value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,type);
	ipcbus_write_key(&w,"code");ipcbus_write_int(&w,code);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Inject",data,length,&length);
	return r;
}

static int resync(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"types");ipcbus_write_array_begin(&w);
	ipcbus_write_int(&w,EV_KEY);ipcbus_write_int(&w,EV_ABS);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Resync",data,length,&length);
	return r;
}

static int set_keycode(ipcbus_kconn*conn,const char*path,int64_t index,
	int64_t scan,bool have_index,bool have_scan,int64_t keycode){
	uint8_t scancode[4]={(uint8_t)scan,0,0,0};
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(have_index){ipcbus_write_key(&w,"index");ipcbus_write_int(&w,index);}
	if(have_scan){
		ipcbus_write_key(&w,"scancode");
		ipcbus_write_blob(&w,scancode,4);
	}
	ipcbus_write_key(&w,"keycode");ipcbus_write_int(&w,keycode);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetKeycode",data,length,&length);
	return r;
}

static int set_axis(ipcbus_kconn*conn,const char*path,int code,int value,
	int minimum,int maximum){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"code");ipcbus_write_int(&w,code);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_key(&w,"min");ipcbus_write_int(&w,minimum);
	ipcbus_write_key(&w,"max");ipcbus_write_int(&w,maximum);
	ipcbus_write_key(&w,"fuzz");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"flat");ipcbus_write_int(&w,3);
	ipcbus_write_key(&w,"resolution");ipcbus_write_int(&w,4);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetAxis",data,length,&length);
	return r;
}

static int set_repeat(ipcbus_kconn*conn,const char*path,int delay,int period){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"delay_ms");ipcbus_write_int(&w,delay);
	ipcbus_write_key(&w,"period_ms");ipcbus_write_int(&w,period);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetRepeat",data,length,&length);
	return r;
}

static unsigned ff_uploads,ff_plays,ff_erases;
static int ff_last_id=-1,ff_last_value;

static int ff_upload(input_dev*dev,input_ff_effect*effect,
	const input_ff_effect*old){
	(void)dev;(void)effect;(void)old;
	ff_uploads++;
	return 0;
}

static int ff_erase(input_dev*dev,unsigned effect_id){
	(void)dev;(void)effect_id;
	ff_erases++;
	return 0;
}

static int ff_playback(input_dev*dev,unsigned effect_id,int value){
	(void)dev;
	ff_last_id=(int)effect_id;
	ff_last_value=value;
	ff_plays++;
	return 0;
}

static int upload_rumble(ipcbus_kconn*conn,const char*path,int strong,
	int weak,int64_t*id){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_RUMBLE);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0x4000);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"strong");ipcbus_write_int(&w,strong);
	ipcbus_write_key(&w,"weak");ipcbus_write_int(&w,weak);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"UploadEffect",data,length,&length)))return r;
	return ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,
		NULL),"id"),id)?0:EBADMSG;
}

static int play_effect(ipcbus_kconn*conn,const char*path,int64_t id,
	int64_t count){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"count");ipcbus_write_int(&w,count);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"PlayEffect",data,length,&length);
	return r;
}

static int erase_effect(ipcbus_kconn*conn,const char*path,int64_t id){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"EraseEffect",data,length,&length);
	return r;
}

static int bad_condition(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_SPRING);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"axes");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"UploadEffect",data,length,&length);
	return r;
}

static int unsupported_effect(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_GAIN);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"UploadEffect",data,length,&length);
	return r;
}

static void kiosk_input_behavior_test(ipcbus_kconn*owner,input_dev*dev,
	const char*path){
	ipcbus_kconn*prefix=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	input_event_row event;
	int r;
	if(cmdline_lookup("kiosk_guard_behavior_test")<0)return;
	check(!get(path,"Keys",&value),
		"kiosk input Keys is readable before the guard transition");
	prefix=owner;
	check(!ipcbus_kconn_subscribe_ex(prefix,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,1,&subscription),
		"subscribe to every input Events channel through the production prefix path");
	drain(prefix);
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(prefix,&event),
		"prefix observer receives the input event before transition");
	drain(prefix);
	check(!kiosk_guard_boot_unavailable(),
		"production kiosk transition enters the locked input profile");
	r=ipcbus_kproperty_get(path,"Keys",property_value,
		sizeof(property_value),&reply_len,NULL);
	check(r==EPERM,
		"an already published input Keys property is denied after transition");
	check(no_input_event(prefix),
		"transition clears prefix input queues and leaves no stale raw event");
	if(subscription)ipcbus_ksub_destroy(subscription);
}

static void input_tests(void){
	ipcbus_kconn*conn=NULL,*second_conn=NULL;
	ipcbus_ksub*subscription=NULL;
	input_dev*dev=zalloc(sizeof(*dev));
	input_event_row event;
	ipcbus_view value,rows;
	char path[64]={0},session[64]={0},second[64]={0};
	int64_t number,effect_id;
	unsigned mode;
	int r;
	if(!dev){check(false,"allocate synthetic input device");return;}
	dev->name="ipcbus-input-test";
	dev->phys="ipcbus-input-test/0";
	dev->kind=INPUT_DEVICE_KEYBOARD;
	dev->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=1};
	if(input_set_capability(dev,EV_KEY,KEY_A)||
	   input_set_capability(dev,EV_KEY,KEY_1)||
	   input_set_capability(dev,EV_KEY,KEY_ESC)||
	   input_set_abs_params(dev,ABS_X,0,1000,1,2,3)||
	   input_set_abs_params(dev,ABS_Y,0,500,0,0,1)||
	   input_set_capability(dev,EV_FF,FF_RUMBLE)||
	   input_set_capability(dev,EV_FF,FF_CONSTANT)){
		check(false,"configure synthetic input capabilities");
		goto out;
	}
	if(input_ff_create(dev,4)){
		check(false,"create synthetic force feedback");
		goto out;
	}
	dev->ff->upload=ff_upload;
	dev->ff->erase=ff_erase;
	dev->ff->playback=ff_playback;
	if(!check(!input_register_device(dev),"register the synthetic input device"))
		goto out;
	if((r=find_object(dev,path,sizeof(path)))){
		log_error("input object lookup: %d",r);
		check(false,"publish the synthetic input object");
		goto out;
	}
	check(!get(path,"Device",&value)&&
		!strcmp(ipcbus_view_string(value,NULL),path),
		"input Device names its canonical object");
	check(!get(path,"Instance",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"input Instance is a positive boot-local allocation");
	check(!get(path,"Generation",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"input Generation starts positive");
	check(!get(path,"Capabilities",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"schema_version"),&number)&&
		number==1&&ipcbus_view_get(value,"methods").at,
		"input Capabilities advertises the schema and methods");
	if(!check(!get(path,"Info",&value),"read synthetic input Info"))goto out;
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		dev->name)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"phys"),NULL),
		dev->phys)&&ipcbus_view_int(ipcbus_view_get(value,"bus"),&number)&&
		number==BUS_VIRTUAL,"input Info reports name, phys and bus");
	if(!check(!snapshot(NULL,path,"SupportedEvents",&rows),
	   "snapshot supported input events"))goto out;
	check(ipcbus_view_count(rows)==5&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"type"),
		&number)&&number==EV_SYN&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,1),"type"),
		&number)&&number==EV_KEY&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,2),"type"),
		&number)&&number==EV_ABS,
		"SupportedEvents includes complete event groups");
	if(!check(!snapshot(NULL,path,"Axes",&rows),"snapshot input axes"))goto out;
	check(ipcbus_view_count(rows)==2&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"code"),
		&number)&&number==ABS_X&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"max"),
		&number)&&number==1000,"Axes reports absolute axis geometry");
	check(!get(path,"Effects",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"maximum"),&number)&&number==4&&
		array_has(ipcbus_view_get(value,"supported"),FF_RUMBLE),
		"Effects advertises slots and supported effects");
	check(!list_mode(path,"Info",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0444,
		"input Info is public metadata");
	check(!list_mode(path,"Keys",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"raw key state is restricted");
	check(!list_mode(path,"Changed",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"input change events are restricted");
	check(!list_mode(path,"Open",IPCBUS_OBJ_METHOD,&mode)&&mode==0600,
		"opening an input session requires Input authority");
	if(!check(!ipcbus_kconn_create(0,&conn),"create input test bus"))goto out;
	if(!check(!open_session(conn,path,session,sizeof(session)),
	   "open an input session"))goto out;
	check(!list_mode(session,"State",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"session State is private");
	check(!list_mode(session,"Events",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"session Events are private");
	check(!get(session,"Configuration",&value)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"clock"),NULL),
		"monotonic")&&ipcbus_view_count(ipcbus_view_get(value,"event_masks"))==0,
		"Configuration defaults to monotonic and no masks");
	check(!get(session,"OwnerBus",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"a kernel session records its owning bus");
	if(!check(!ipcbus_kconn_subscribe(conn,session,"Events",1,&subscription),
	   "subscribe to session input events"))goto out;
	drain(conn);
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_A&&event.value==1&&!event.clocked&&
		event.timestamp_ns>0,"deliver a key press with a monotonic timestamp");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"preserve the SYN_REPORT frame boundary");
	input_report_abs(dev,ABS_X,321);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_ABS&&
		event.code==ABS_X&&event.value==321,"deliver an absolute axis frame");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"finish the axis frame");
	check(!configuration(session,"realtime",EV_KEY,KEY_A,true),
		"configure a realtime clock and key-only mask");
	input_report_key(dev,KEY_1,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"masking drops an unselected key but keeps the frame");
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_A&&event.clocked&&event.timestamp_ns>0,
		"selected events carry the configured realtime clock");
	check(!recv_event(conn,&event)&&event.type==EV_SYN,
		"realtime frames retain SYN_REPORT");
	check(!configuration(session,"monotonic",0,0,false),
		"restore the monotonic unfiltered clock");
	check(!resync(conn,session),"resynchronize selected session types");
	rows=ipcbus_view_root(reply,reply_len,NULL);
	value=ipcbus_view_get(rows,"state");
	check(ipcbus_view_get(value,"keys").at&&ipcbus_view_int(
		ipcbus_view_get(rows,"sequence"),&number)&&number>=0,
		"Resync returns the selected current state and sequence");
	check(!grab(conn,session,true),"exclusively grab the synthetic device");
	if(!check(!ipcbus_kconn_create(0,&second_conn),"create a second input bus"))
		goto out;
	if(!check(!open_session(second_conn,path,second,sizeof(second)),
	   "open a second input session"))goto out;
	check(grab(second_conn,second,true)==EBUSY,
		"a second session cannot grab a grabbed device");
	input_report_key(dev,KEY_ESC,true);
	input_sync(dev);
	check(!grab(conn,session,false),"release the exclusive input grab");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_DROPPED,"grab release starts with SYN_DROPPED");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"grab release resumes at SYN_REPORT");
	drain(conn);drain(second_conn);
	check(!inject(second_conn,second,EV_KEY,KEY_1,1)&&
		!inject(second_conn,second,EV_SYN,SYN_REPORT,0),
		"an authorized session injects a complete frame");
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_1&&event.value==1,"injected keys reach other readers");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"injection preserves its frame boundary");
	check(set_keycode(conn,session,0,0,false,false,KEY_A)==EINVAL,
		"SetKeycode requires exactly one selector");
	check(set_keycode(conn,session,0,0x1e,true,true,KEY_A)==EINVAL,
		"SetKeycode refuses index and scancode together");
	check(!set_keycode(conn,session,0,0x1e,false,true,KEY_1),
		"SetKeycode updates a scancode mapping");
	check(set_axis(conn,session,ABS_Y,100,20,10)==EINVAL,
		"SetAxis rejects a reversed interval");
	check(!set_axis(conn,session,ABS_Y,100,0,200),
		"SetAxis updates geometry and current value");
	check(!set_repeat(conn,session,300,40),
		"SetRepeat updates keyboard repeat timing");
	check(!get(path,"Repeat",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"delay_ms"),&number)&&
		number==300&&ipcbus_view_int(ipcbus_view_get(value,"period_ms"),
		&number)&&number==40,"Repeat reflects committed timing");
	check(!upload_rumble(conn,session,1000,500,&effect_id)&&effect_id>=0&&
		ff_uploads==1,"upload a bounded rumble effect");
	check(bad_condition(conn,session)==EINVAL,
		"conditions require exactly two axes");
	check(unsupported_effect(conn,session)==EOPNOTSUPP,
		"an unsupported effect type is refused explicitly");
	check(play_effect(second_conn,second,effect_id,1)==EACCES,
		"only the effect owner may play it");
	check(!play_effect(conn,session,effect_id,1)&&ff_plays==1&&
		ff_last_id==effect_id&&ff_last_value==1,
		"the owner plays its uploaded effect");
	check(erase_effect(second_conn,second,effect_id)==EACCES,
		"only the effect owner may erase it");
	check(!erase_effect(conn,session,effect_id)&&ff_erases==1,
		"the owner erases its uploaded effect");
	kiosk_input_behavior_test(conn,dev,path);
	kiosk_channel_revoke_behavior_test();
	check(!input_unregister_device(dev),"remove synthetic input device");
	check(ipcbus_kproperty_get(path,"Info",reply,sizeof(reply),&reply_len,
		NULL)==ENOENT,"removal withdraws the input object");
	r=empty_call(conn,session,"Resync");
	check(r==ENOENT||r==ESTALE,"removal closes the input session");
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(second_conn)ipcbus_kconn_destroy(second_conn);
	if(conn)ipcbus_kconn_destroy(conn);
	if(dev){
		if(dev->registered)(void)input_unregister_device(dev);
		free(dev);
	}
}

static int ipcbus_input_selftest(void){
	passed=failed=0;
	input_tests();
	log_info("IPCBUS input object self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_input_objects,"ipcbus-input",
	"IPCBUS input device and session objects",
	ipcbus_input_selftest,SELFTEST_DEFAULT);
