/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>

static int answer_status(int bus,ipcbus_result*result){
	int error=0;
	if(result->status<0)error=-result->status;
	else if(result->flags&IPCBUS_MSGF_ERROR)error=result->status?result->status:EIO;
	ipcbus_result_release(bus,result);
	if(error){
		errno=error;
		return -1;
	}
	return 0;
}

static bool key_supported(ipcbus_view keys,uint16_t code){
	char name[16];
	snprintf(name,sizeof(name),"%u",code);
	return ipcbus_view_get(keys,name).at!=NULL;
}

static bool path_is_keyboard(int bus,const char*path){
	ipcbus_result result={0};
	bool keyboard;
	if(ipcbus_read_property(bus,path,"Keys",&result)<0)return false;
	keyboard=key_supported(result.value,KEY_A)&&
		key_supported(result.value,KEY_Z)&&
		key_supported(result.value,KEY_ENTER);
	ipcbus_result_release(bus,&result);
	return keyboard;
}

static int device_name(int bus,const char*path,char*name,size_t size){
	ipcbus_result result={0};
	const char*value;
	int written;
	if(ipcbus_read_property(bus,path,"Info",&result)<0)return -1;
	value=ipcbus_view_string(ipcbus_view_get(result.value,"name"),NULL);
	if(!value||!value[0]){
		ipcbus_result_release(bus,&result);
		errno=ENODEV;
		return -1;
	}
	written=snprintf(name,size,"%s",value);
	ipcbus_result_release(bus,&result);
	if(written<0||(size_t)written>=size){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

/* Walks the Open methods of the input devices; stops when visit returns true. */
static int each_device(int bus,bool(*visit)(int bus,const char*path,void*opaque),
	void*opaque){
	ipcbus_list_cursor cursor={0};
	bool stop=false;
	while(!stop){
		ipcbus_result result={0};
		ipcbus_view rows;
		int r=ipcbus_list_page(bus,EMULATED_INPUT_BUS_PATH,&cursor,&result);
		if(r<0)return -1;
		rows=result.value;
		for(size_t index=0;index<ipcbus_view_count(rows)&&!stop;index++){
			ipcbus_view row=ipcbus_view_at(rows,index);
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t kind;
			if(!path||!name||strcmp(name,"Open")||
			   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||
			   kind!=IPCBUS_OBJ_METHOD||strstr(path,"/session/"))continue;
			stop=visit(bus,path,opaque);
		}
		ipcbus_result_release(bus,&result);
		if(cursor.done)break;
	}
	return 0;
}

struct find_keyboard_state{
	char found[EMULATED_INPUT_PATH_MAX];
};

static bool visit_keyboard(int bus,const char*path,void*opaque){
	struct find_keyboard_state*state=opaque;
	if(!path_is_keyboard(bus,path))return false;
	snprintf(state->found,sizeof(state->found),"%s",path);
	return true;
}

struct list_keyboards_state{
	emulated_input_keyboard_show_fn show;
	void*opaque;
};

static bool visit_list_keyboards(int bus,const char*path,void*opaque){
	struct list_keyboards_state*state=opaque;
	char name[EMULATED_INPUT_NAME_MAX];
	if(!path_is_keyboard(bus,path))return false;
	if(device_name(bus,path,name,sizeof(name))<0)name[0]=0;
	return state->show(state->opaque,path,name);
}

int emulated_input_list_keyboards(int bus,emulated_input_keyboard_show_fn show,
	void*opaque){
	struct list_keyboards_state state={show,opaque};
	return each_device(bus,visit_list_keyboards,&state);
}

static int find_keyboard(emulated_input_client*client){
	struct find_keyboard_state state={0};
	if(each_device(client->bus,visit_keyboard,&state)<0)return -1;
	if(!state.found[0]){
		errno=ENODEV;
		return -1;
	}
	snprintf(client->device,sizeof(client->device),"%s",state.found);
	return 0;
}

/* The geometry the touch axes of a device report, from its Axes snapshot. */
static int read_axes(int bus,const char*path,emulated_input_touch_caps*caps,
	bool*has_x,bool*has_y,bool*has_mt_x,bool*has_mt_y){
	ipcbus_value*request=ipcbus_value_map();
	ipcbus_result result={0};
	int r;
	if(!request){
		errno=ENOMEM;
		return -1;
	}
	ipcbus_value_set(request,"name",ipcbus_value_string("Axes"));
	r=ipcbus_call_method(bus,path,"Snapshot",request,&result);
	ipcbus_value_free(request);
	if(r<0)return -1;
	if(result.status<0||(result.flags&IPCBUS_MSGF_ERROR)){
		errno=result.status<0?-result.status:EIO;
		ipcbus_result_release(bus,&result);
		return -1;
	}
	for(size_t index=0;index<ipcbus_view_count(result.value);index++){
		ipcbus_view row=ipcbus_view_at(result.value,index);
		int64_t code,minimum,maximum;
		if(!ipcbus_view_int(ipcbus_view_get(row,"code"),&code)||
		   !ipcbus_view_int(ipcbus_view_get(row,"min"),&minimum)||
		   !ipcbus_view_int(ipcbus_view_get(row,"max"),&maximum)||
		   minimum<INT32_MIN||maximum>INT32_MAX)continue;
		switch(code){
		case ABS_X:
			*has_x=true;caps->x_min=(int32_t)minimum;caps->x_max=(int32_t)maximum;
			break;
		case ABS_Y:
			*has_y=true;caps->y_min=(int32_t)minimum;caps->y_max=(int32_t)maximum;
			break;
		case ABS_MT_POSITION_X:
			*has_mt_x=true;caps->x_min=(int32_t)minimum;caps->x_max=(int32_t)maximum;
			break;
		case ABS_MT_POSITION_Y:
			*has_mt_y=true;caps->y_min=(int32_t)minimum;caps->y_max=(int32_t)maximum;
			break;
		case ABS_MT_SLOT:
			caps->has_slot=true;caps->slot_max=(int32_t)maximum;
			break;
		case ABS_MT_TRACKING_ID:
			caps->has_tracking_id=true;caps->tracking_max=(int32_t)maximum;
			break;
		}
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

static int probe_touch(int bus,const char*path,emulated_input_touch_caps*caps,
	bool strict){
	emulated_input_touch_caps found={0};
	bool x=false,y=false,mt_x=false,mt_y=false;
	ipcbus_result result={0};
	char name[EMULATED_INPUT_NAME_MAX];
	/* A virtual touchscreen of a gesture under way is not a device to drive. */
	if(device_name(bus,path,name,sizeof(name))==0&&
	   !strcmp(name,EMULATED_INPUT_VIRTUAL_NAME)){
		errno=ENOTSUP;
		return -1;
	}
	if(read_axes(bus,path,&found,&x,&y,&mt_x,&mt_y)<0)return -1;
	if(ipcbus_read_property(bus,path,"Keys",&result)>=0){
		found.has_touch_key=key_supported(result.value,BTN_TOUCH);
		ipcbus_result_release(bus,&result);
	}
	/* Protocol B needs slots and tracking ids, or it is not multitouch. */
	found.multitouch=mt_x&&mt_y&&found.has_slot&&found.has_tracking_id;
	/* Without multitouch the single-touch axes carry the position. */
	if(!found.multitouch){
		if(mt_x||mt_y||!x||!y||(strict&&!found.has_touch_key)){
			errno=ENOTSUP;
			return -1;
		}
		found.has_slot=found.has_tracking_id=false;
	}
	*caps=found;
	return 0;
}

struct find_touch_state{
	emulated_input_touch_caps*caps;
	char found[EMULATED_INPUT_PATH_MAX];
};

static bool visit_touch(int bus,const char*path,void*opaque){
	struct find_touch_state*state=opaque;
	emulated_input_touch_caps caps;
	if(probe_touch(bus,path,&caps,true)<0)return false;
	*state->caps=caps;
	snprintf(state->found,sizeof(state->found),"%s",path);
	return true;
}

static int find_touch(emulated_input_client*client,emulated_input_touch_caps*caps){
	struct find_touch_state state={.caps=caps};
	if(each_device(client->bus,visit_touch,&state)<0)return -1;
	if(!state.found[0]){
		errno=ENODEV;
		return -1;
	}
	snprintf(client->device,sizeof(client->device),"%s",state.found);
	return 0;
}

struct list_touch_state{
	emulated_input_touch_show_fn show;
	void*opaque;
	bool strict;
};

static bool visit_list_touch(int bus,const char*path,void*opaque){
	struct list_touch_state*state=opaque;
	emulated_input_touch_caps caps;
	char name[EMULATED_INPUT_NAME_MAX];
	if(probe_touch(bus,path,&caps,state->strict)<0)return false;
	if(device_name(bus,path,name,sizeof(name))<0)name[0]=0;
	state->show(state->opaque,path,name,&caps);
	return false;
}

int emulated_input_list_touch(emulated_input_touch_show_fn show,void*opaque,
	bool strict){
	struct list_touch_state state={show,opaque,strict};
	int bus,r;
	if(!show){
		errno=EINVAL;
		return -1;
	}
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_set_timeout(bus,3000);
	r=each_device(bus,visit_list_touch,&state);
	ipcbus_destroy(bus);
	return r;
}

static int open_device(emulated_input_client*client,const char*method){
	ipcbus_value*request=ipcbus_value_map();
	ipcbus_result result={0};
	const char*path;
	int error=0;
	int r;
	if(!request){
		errno=ENOMEM;
		return -1;
	}
	r=ipcbus_call_method(client->bus,client->device,method,request,&result);
	ipcbus_value_free(request);
	if(r<0)return -1;
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=result.status?result.status:EIO;
	if(error){
		ipcbus_result_release(client->bus,&result);
		errno=error;
		return -1;
	}
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!path){
		ipcbus_result_release(client->bus,&result);
		errno=EBADMSG;
		return -1;
	}
	snprintf(client->session,sizeof(client->session),"%s",path);
	if(!strcmp(method,"CreateVirtual")){
		const char*device=ipcbus_view_string(
			ipcbus_view_get(result.value,"device"),NULL);
		if(!device||strlen(device)>=sizeof(client->virtual_device)){
			ipcbus_result_release(client->bus,&result);
			errno=EBADMSG;
			return -1;
		}
		snprintf(client->virtual_device,sizeof(client->virtual_device),"%s",
			device);
	}
	ipcbus_result_release(client->bus,&result);
	if(strncmp(client->session,EMULATED_INPUT_DEVICE_PREFIX,
	   strlen(EMULATED_INPUT_DEVICE_PREFIX))||
	   !strstr(client->session,"/session/")){
		errno=EBADMSG;
		return -1;
	}
	return 0;
}

static int client_open(emulated_input_client*client,const char*device,
	emulated_input_touch_caps*touch){
	if(!client){
		errno=EINVAL;
		return -1;
	}
	if(client->bus_open)emulated_input_client_close(client);
	else{
		client->bus=-1;
		client->bus_open=false;
		client->opened=false;
		client->device[0]=0;
		client->session[0]=0;
		client->virtual_device[0]=0;
		client->name[0]=0;
	}
	client->error=0;
	client->bus=ipcbus_create();
	if(client->bus<0)goto fail;
	client->bus_open=true;
	ipcbus_set_timeout(client->bus,3000);
	if(device){
		if(strncmp(device,EMULATED_INPUT_DEVICE_PREFIX,
		   strlen(EMULATED_INPUT_DEVICE_PREFIX))){
			errno=EINVAL;
			goto fail;
		}
		snprintf(client->device,sizeof(client->device),"%s",device);
	}else if(touch){
		if(find_touch(client,touch)<0)goto fail;
	}else if(find_keyboard(client)<0)goto fail;
	if(touch&&device&&probe_touch(client->bus,client->device,touch,false)<0)
		goto fail;
	if(device_name(client->bus,client->device,client->name,
	   sizeof(client->name))<0)goto fail;
	if(open_device(client,touch?"CreateVirtual":"Open")<0)goto fail;
	client->opened=true;
	client->error=0;
	return 0;
fail:
	client->error=errno?:ENODEV;
	emulated_input_client_close(client);
	client->error=client->error?:ENODEV;
	errno=client->error;
	return -1;
}

static int write_events(ipcbus_writer*writer,
	const emulated_input_event*events,size_t count){
	int r=ipcbus_write_map_begin(writer);
	if(!r){
		r=ipcbus_write_key(writer,"events");
		if(!r)r=ipcbus_write_array_begin(writer);
	}
	for(size_t index=0;index<count&&!r;index++){
		r=ipcbus_write_map_begin(writer);
		if(!r)r=ipcbus_write_key(writer,"type");
		if(!r)r=ipcbus_write_int(writer,events[index].type);
		if(!r)r=ipcbus_write_key(writer,"code");
		if(!r)r=ipcbus_write_int(writer,events[index].code);
		if(!r)r=ipcbus_write_key(writer,"value");
		if(!r)r=ipcbus_write_int(writer,events[index].value);
		if(!r)r=ipcbus_write_map_end(writer);
	}
	if(!r)r=ipcbus_write_array_end(writer);
	if(!r)r=ipcbus_write_map_end(writer);
	return r;
}

int emulated_input_client_send(void*opaque,
	const emulated_input_event*events,size_t count){
	emulated_input_client*client=opaque;
	ipcbus_result result={0};
	ipcbus_writer writer;
	int r;
	if(!client||!client->opened||!events||!count){
		errno=EINVAL;
		return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	r=write_events(&writer,events,count);
	if(!r)r=ipcbus_call_method_writer(client->bus,client->session,
		"Inject",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	if(r){
		errno=r;
		return -1;
	}
	return answer_status(client->bus,&result);
}

int emulated_input_client_open(emulated_input_client*client,
	const char*device){
	return client_open(client,device,NULL);
}

int emulated_input_client_open_touch(emulated_input_client*client,
	const char*device,emulated_input_touch_caps*caps){
	if(!caps){
		errno=EINVAL;
		return -1;
	}
	return client_open(client,device,caps);
}

void emulated_input_client_close(emulated_input_client*client){
	if(!client)return;
	if(client->bus_open)ipcbus_destroy(client->bus);
	client->bus=-1;
	client->bus_open=false;
	client->opened=false;
	client->device[0]=0;
	client->session[0]=0;
	client->virtual_device[0]=0;
	client->name[0]=0;
}
