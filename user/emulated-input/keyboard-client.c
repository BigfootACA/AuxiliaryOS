/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>

/* Closes nothing: the answer to Hold comes when the keyboard is closed already. */
static void hold_done(int bus,int call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)call;(void)message;(void)opaque;
}

static int keyboard_call(int bus,const char*service,const char*method,
	ipcbus_writer*writer,ipcbus_result*result){
	int error=writer->error;
	if(!error&&ipcbus_call_method_writer(bus,service,method,writer,result)<0)error=errno;
	else if(!error&&result->status<0)error=-result->status;
	else if(!error&&(result->flags&IPCBUS_MSGF_ERROR))error=result->status?result->status:EIO;
	ipcbus_writer_fini(writer);
	if(!error)return 0;
	ipcbus_result_release(bus,result);
	errno=error;
	return -1;
}

int emulated_input_keyboard_each(const char*service,
	emulated_input_keyboard_show_fn show,void*opaque){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int bus,error;
	if(!show){errno=EINVAL;return -1;}
	if(!service)service=EMULATED_INPUT_KEYBOARD_PATH;
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_set_timeout(bus,5000);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(keyboard_call(bus,service,"Refresh",&writer,&result)<0)goto fail;
	ipcbus_result_release(bus,&result);
	result=(ipcbus_result){0};
	if(ipcbus_read_property(bus,service,"Keyboards",&result)<0)goto fail;
	for(size_t index=0;index<ipcbus_view_count(result.value);index++){
		ipcbus_view row=ipcbus_view_at(result.value,index);
		const char*device=ipcbus_view_string(ipcbus_view_get(row,"device"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		if(device&&show(opaque,device,name?name:""))break;
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return 0;
fail:
	error=errno;
	ipcbus_destroy(bus);
	errno=error;
	return -1;
}

int emulated_input_keyboard_open(emulated_input_keyboard*keyboard,
	const char*service,const char*device){
	ipcbus_result result={0};
	ipcbus_writer writer;
	const char*path,*name;
	int error;
	if(!keyboard){errno=EINVAL;return -1;}
	*keyboard=(emulated_input_keyboard){.bus=-1};
	if(!service)service=EMULATED_INPUT_KEYBOARD_PATH;
	if(strlen(service)>=sizeof(keyboard->service)){errno=ENAMETOOLONG;return -1;}
	strcpy(keyboard->service,service);
	if((keyboard->bus=ipcbus_create())<0)return -1;
	ipcbus_set_timeout(keyboard->bus,5000);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(device){ipcbus_write_key(&writer,"device");ipcbus_write_string(&writer,device);}
	ipcbus_write_map_end(&writer);
	if(keyboard_call(keyboard->bus,service,"Open",&writer,&result)<0)goto fail;
	path=ipcbus_view_string(ipcbus_view_get(result.value,"device"),NULL);
	name=ipcbus_view_string(ipcbus_view_get(result.value,"name"),NULL);
	snprintf(keyboard->device,sizeof(keyboard->device),"%s",path?path:"");
	snprintf(keyboard->name,sizeof(keyboard->name),"%s",name?name:"");
	ipcbus_result_release(keyboard->bus,&result);
	if(ipcbus_call_method_async(keyboard->bus,service,"Hold",NULL,-1,hold_done,NULL)<0)goto fail;
	keyboard->opened=true;
	return 0;
fail:
	error=errno;
	emulated_input_keyboard_close(keyboard);
	errno=error;
	return -1;
}

static int keyboard_send(emulated_input_keyboard*keyboard,const char*method,
	uint16_t code,const bool*pressed){
	ipcbus_result result={0};
	ipcbus_writer writer;
	if(!keyboard||!keyboard->opened){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"code");ipcbus_write_int(&writer,code);
	if(pressed){ipcbus_write_key(&writer,"pressed");ipcbus_write_bool(&writer,*pressed);}
	ipcbus_write_map_end(&writer);
	if(keyboard_call(keyboard->bus,keyboard->service,method,&writer,&result)<0)return -1;
	ipcbus_result_release(keyboard->bus,&result);
	return 0;
}

int emulated_input_keyboard_key(emulated_input_keyboard*keyboard,uint16_t code,bool pressed){
	return keyboard_send(keyboard,"Key",code,&pressed);
}

int emulated_input_keyboard_tap(emulated_input_keyboard*keyboard,uint16_t code){
	return keyboard_send(keyboard,"Tap",code,NULL);
}

void emulated_input_keyboard_close(emulated_input_keyboard*keyboard){
	ipcbus_result result={0};
	ipcbus_writer writer;
	if(!keyboard)return;
	if(keyboard->opened){
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_map_end(&writer);
		if(!keyboard_call(keyboard->bus,keyboard->service,"Close",&writer,&result))
			ipcbus_result_release(keyboard->bus,&result);
	}
	/* Should that have failed, the service closes it as the bus with its Hold goes. */
	if(keyboard->bus>=0)ipcbus_destroy(keyboard->bus);
	keyboard->bus=-1;
	keyboard->opened=false;
}
