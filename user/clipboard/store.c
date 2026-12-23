/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"clipboard-private.h"
#include<conf.h>
#include<errno.h>

int clipboard_store_load(clipboard_history*history){
	ipcbus_value*value=NULL;
	int bus,result=0,saved;
	if((bus=ipcbus_create())<0)return -1;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,&value)<0){
		if(errno==ENOENT)clipboard_history_destroy(history);
		else result=-1;
	}else if(clipboard_history_from_value(history,value)<0)result=-1;
	saved=errno;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	if(result<0)errno=saved;
	return result;
}

int clipboard_store_save(const clipboard_history*history,void*opaque){
	const int*unread=opaque;
	ipcbus_value*value;
	int bus,result,saved;
	if(unread&&*unread){errno=*unread;return -1;}
	if(!(value=clipboard_history_to_value(history)))return -1;
	if((bus=ipcbus_create())<0){ipcbus_value_free(value);return -1;}
	result=conf_set(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,value);
	saved=errno;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	if(result<0)errno=saved;
	return result;
}
