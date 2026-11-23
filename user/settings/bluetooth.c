/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"bluetooth.h"
#include<errno.h>
#include<string.h>

void settings_bluetooth_close(settings_bluetooth*bt){
	if(bt->bus>=0)ipcbus_destroy(bt->bus);
	ipcbus_value_free(bt->state);*bt=(settings_bluetooth){.bus=-1};
}

int settings_bluetooth_refresh(settings_bluetooth*bt){
	if(bt->bus<0&&(bt->bus=ipcbus_create())<0)return -1;
	ipcbus_result reply={.timeout_ms=1000};
	if(ipcbus_read_property(bt->bus,"/system/bluetooth","State",&reply)<0){bt->error=errno;return -1;}
	ipcbus_value*state=ipcbus_value_from_view(reply.value);
	bool changed=reply.version!=bt->version;bt->version=reply.version;
	ipcbus_result_release(bt->bus,&reply);
	if(!state)return -1;
	ipcbus_value_free(bt->state);bt->state=state;bt->error=0;return changed;
}

int settings_bluetooth_call(settings_bluetooth*bt,const char*adapter,const char*method,const ipcbus_value*args){
	if(bt->bus<0){errno=ENODEV;return -1;}
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	bool radio=!strcmp(method,"SetBlocked");
	ipcbus_write_key(&w,radio?"adapter":"Adapter");ipcbus_write_string(&w,adapter);
	if(args){ipcbus_write_key(&w,radio?"blocked":"Arguments");ipcbus_value_write(args,&w);}
	ipcbus_write_map_end(&w);
	ipcbus_result reply={.timeout_ms=3000};
	int r=ipcbus_call_method_writer(bt->bus,radio?"/system/network":"/system/bluetooth",radio?"SetRfkill":method,&w,&reply);
	ipcbus_writer_fini(&w);
	if(r<0){bt->error=errno;return -1;}
	int status=reply.status;ipcbus_result_release(bt->bus,&reply);
	if(status){errno=bt->error=status<0?-status:status;return -1;}
	return 0;
}
