/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"saved-state.h"
#include<conf.h>
#include<gui/saved-state.h>
#include<gui/session.h>
#include<errno.h>
#include<stdlib.h>

static int forward(desktop_saved_state_store*store,ipcbus_call*call,const ipcbus_message*m,const char*method){
	ipcbus_value*args,*value;ipcbus_result result={0};int r,saved;
	if(!m||ipcbus_view_type(m->value)!=IPCBUS_TYPE_MAP||!(args=ipcbus_value_from_view(m->value)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,method,args,&result);saved=errno;ipcbus_value_free(args);
	if(r<0){errno=saved;return -errno;}
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	value=ipcbus_value_from_view(result.value);saved=errno;ipcbus_result_release(store->bus,&result);if(!value){errno=saved;return -errno;}
	r=ipcbus_reply(call,0,value);saved=errno;ipcbus_value_free(value);errno=saved;return r<0?-errno:0;
}

static int32_t on_save(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;ipcbus_value*args,*value;ipcbus_result result={0};int r,saved;
	(void)bus;
	if(!m||ipcbus_view_type(m->value)!=IPCBUS_TYPE_MAP||!(args=ipcbus_value_from_view(m->value)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"BindActivity",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(!(args=ipcbus_value_from_view(m->value)))return -ENOMEM;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"ArmSave",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(!(args=ipcbus_value_from_view(m->value)))return -ENOMEM;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"CommitSave",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	value=ipcbus_value_from_view(result.value);saved=errno;ipcbus_result_release(store->bus,&result);if(!value){errno=saved;return -errno;}
	r=ipcbus_reply(call,0,value);saved=errno;ipcbus_value_free(value);errno=saved;return r<0?-errno:0;
}

static int32_t on_restore(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;ipcbus_value*args,*value;ipcbus_result result={0};int r;
	(void)bus;
	if(!m||ipcbus_view_type(m->value)!=IPCBUS_TYPE_MAP||!(args=ipcbus_value_from_view(m->value)))return -EINVAL;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"BindActivity",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	ipcbus_result_release(store->bus,&result);
	if(!(args=ipcbus_value_from_view(m->value)))return -ENOMEM;
	r=ipcbus_call_method(store->bus,CONF_SAVED_STATE_PATH,"ReadState",args,&result);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	if(result.status<0){r=result.status;ipcbus_result_release(store->bus,&result);return r;}
	value=ipcbus_value_from_view(result.value);ipcbus_result_release(store->bus,&result);if(!value)return -errno;
	r=ipcbus_reply(call,0,value);ipcbus_value_free(value);return r<0?-errno:0;
}

static int32_t on_drop(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	desktop_saved_state_store*store=userdata;(void)bus;
	return forward(store,call,m,"DropActivity");
}

int desktop_saved_state_open(desktop_saved_state_store*store,int bus){
	static const char*const names[]={"SaveState","RestoreState","DropState","ReclaimState"};
	static ipcbus_method_cb callbacks[]={on_save,on_restore,on_drop,on_save};
	if(!store||bus<0){errno=EINVAL;return -1;}
	*store=(desktop_saved_state_store){.bus=bus};
	for(size_t i=0;i<sizeof(store->methods)/sizeof(*store->methods);i++)store->methods[i]=-1;
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++){
		store->methods[i]=ipcbus_create_method(store->bus,GUI_SAVED_STATE_PATH,names[i],callbacks[i],store);
		if(store->methods[i]<0){int saved=errno;desktop_saved_state_close(store);errno=saved;return -1;}
		if(ipcbus_chmod(store->methods[i],0500)<0){int saved=errno;desktop_saved_state_close(store);errno=saved;return -1;}
	}
	return 0;
}

void desktop_saved_state_close(desktop_saved_state_store*store){
	if(!store)return;
	for(size_t i=0;i<sizeof(store->methods)/sizeof(*store->methods);i++)
		if(store->methods[i]>=0)ipcbus_close(store->methods[i]);
	*store=(desktop_saved_state_store){.bus=-1};
}
