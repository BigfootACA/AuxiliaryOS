/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<conf.h>
#include<errno.h>
#include<string.h>

int conf_request(int bus,const char*method,const ipcbus_value*args,ipcbus_value**out){
	ipcbus_result reply={.timeout_ms=10000};
	int r,saved;
	if(out)*out=NULL;
	if(ipcbus_call_method(bus,CONF_BUS_PATH,method,args,&reply)<0)return -1;
	r=reply.status<0?-1:0;saved=-reply.status;
	if(!r&&out&&!(*out=ipcbus_value_from_view(reply.value)))r=-1,saved=errno;
	ipcbus_result_release(bus,&reply);
	if(r<0)errno=saved;
	return r;
}

static int conf_call(int bus,const char*method,const char*path,const ipcbus_value*value,
	bool tree,const char*format,const char*text,ipcbus_value**out){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=3000};
	int r,saved;
	if(out)*out=NULL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(path){
		ipcbus_write_key(&writer,"path");
		ipcbus_write_string(&writer,path);
	}
	if(value){
		ipcbus_write_key(&writer,"value");
		ipcbus_value_write(value,&writer);
	}
	if(tree){ipcbus_write_key(&writer,"tree");ipcbus_write_bool(&writer,true);}
	if(format){ipcbus_write_key(&writer,"format");ipcbus_write_string(&writer,format);}
	if(text){ipcbus_write_key(&writer,"data");ipcbus_write_string(&writer,text);}
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(bus,CONF_BUS_PATH,method,&writer,&reply);
	saved=errno;
	ipcbus_writer_fini(&writer);
	if(r<0){errno=saved;return -1;}
	if(reply.status<0)saved=-reply.status,r=-1;
	else if(out&&!(*out=ipcbus_value_from_view(reply.value)))saved=errno,r=-1;
	ipcbus_result_release(bus,&reply);
	if(r<0)errno=saved;
	return r<0?-1:0;
}

int conf_get(int bus,const char*path,ipcbus_value**value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,"Get",path,NULL,false,NULL,NULL,value);
}

int conf_set(int bus,const char*path,const ipcbus_value*value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,"Set",path,value,false,NULL,NULL,NULL);
}

int conf_set_tree(int bus,const char*path,const ipcbus_value*value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,"Set",path,value,true,NULL,NULL,NULL);
}

int conf_delete(int bus,const char*path){
	if(!path){errno=EINVAL;return -1;}
	return conf_call(bus,"Delete",path,NULL,false,NULL,NULL,NULL);
}

int conf_list(int bus,const char*path,ipcbus_value**value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,"List",path,NULL,false,NULL,NULL,value);
}

int conf_save(int bus,const char*path,const char*format){
	return conf_call(bus,"Save",path,NULL,false,format,NULL,NULL);
}

int conf_load(int bus,const char*path,const char*format,bool defaults){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r&&format)r=ipcbus_value_set(args,"format",ipcbus_value_string(format));
	if(!r)r=ipcbus_value_set(args,"defaults",ipcbus_value_bool(defaults));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"Load",args,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_export(int bus,const char*path,const char*format,ipcbus_value**text){
	if(!path||!format||!text){errno=EINVAL;return -1;}
	return conf_call(bus,"Export",path,NULL,false,format,NULL,text);
}

int conf_import(int bus,const char*path,const char*format,const char*text){
	if(!path||!format||!text){errno=EINVAL;return -1;}
	return conf_call(bus,"Import",path,NULL,false,format,text,NULL);
}

int conf_watch(int bus,ipcbus_event_cb callback,void*userdata){
	return ipcbus_subscribe(bus,CONF_BUS_PATH,"Changed",callback,userdata);
}

static bool conf_prefix(const char*prefix,const char*path){
	size_t n=strlen(prefix);
	return !strcmp(prefix,"/")||(!strncmp(prefix,path,n)&&(!path[n]||path[n]=='/'));
}

bool conf_changed(const ipcbus_message*message,const char*prefix){
	const char*path;
	if(!message||!prefix)return false;
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_LOST||
		message->type==IPCBUS_MSG_HANGUP)return true;
	if(message->type!=IPCBUS_MSG_EVENT)return false;
	path=ipcbus_view_string(ipcbus_view_get(message->value,"path"),NULL);
	return path&&(conf_prefix(prefix,path)||conf_prefix(path,prefix));
}
