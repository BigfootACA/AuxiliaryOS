/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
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

static int find_keyboard(emulated_input_client*client){
	ipcbus_list_cursor cursor={0};
	char found[EMULATED_INPUT_PATH_MAX]={0};
	for(;;){
		ipcbus_result result={0};
		ipcbus_view rows;
		int r=ipcbus_list_page(client->bus,EMULATED_INPUT_BUS_PATH,
			&cursor,&result);
		if(r<0)return -1;
		rows=result.value;
		for(size_t index=0;index<ipcbus_view_count(rows);index++){
			ipcbus_view row=ipcbus_view_at(rows,index);
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t kind;
			if(!path||!name||strcmp(name,"Open")||
			   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||
			   kind!=IPCBUS_OBJ_METHOD||strstr(path,"/session/")||
			   !path_is_keyboard(client->bus,path))continue;
			snprintf(found,sizeof(found),"%s",path);
			break;
		}
		ipcbus_result_release(client->bus,&result);
		if(found[0]||cursor.done)break;
	}
	if(!found[0]){
		errno=ENODEV;
		return -1;
	}
	snprintf(client->device,sizeof(client->device),"%s",found);
	return 0;
}

static int open_device(emulated_input_client*client){
	ipcbus_value*request=ipcbus_value_map();
	ipcbus_result result={0};
	const char*path;
	int error=0;
	int r;
	if(!request){
		errno=ENOMEM;
		return -1;
	}
	r=ipcbus_call_method(client->bus,client->device,"Open",request,&result);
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
	ipcbus_result_release(client->bus,&result);
	if(strncmp(client->session,EMULATED_INPUT_DEVICE_PREFIX,
	   strlen(EMULATED_INPUT_DEVICE_PREFIX))||
	   !strstr(client->session,"/session/")){
		errno=EBADMSG;
		return -1;
	}
	return 0;
}

int emulated_input_client_open(emulated_input_client*client,
	const char*device){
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
	}else if(find_keyboard(client)<0)goto fail;
	if(device_name(client->bus,client->device,client->name,
	   sizeof(client->name))<0)goto fail;
	if(open_device(client)<0)goto fail;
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

void emulated_input_client_close(emulated_input_client*client){
	if(!client)return;
	if(client->bus_open)ipcbus_destroy(client->bus);
	client->bus=-1;
	client->bus_open=false;
	client->opened=false;
	client->device[0]=0;
	client->session[0]=0;
	client->name[0]=0;
}
