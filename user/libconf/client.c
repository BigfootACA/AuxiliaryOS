/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<conf.h>
#include<errno.h>
#include<string.h>

int conf_request(int bus,const char*method,const ipcbus_value*args,const char*ns,ipcbus_value**out){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=10000};
	const char*explicit_ns=ns&&*ns?ns:NULL;
	int r,saved;
	if(out)*out=NULL;
	if(args&&ipcbus_value_get(args,"ns")){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ns");
	if(explicit_ns)ipcbus_write_string(&writer,explicit_ns);
	else ipcbus_write_string(&writer,"");
	if(args)for(size_t i=0;i<ipcbus_value_count(args);i++){
		const char*key=ipcbus_value_key_at(args,i);
		const ipcbus_value*value;
		if(!key||!(value=ipcbus_value_get(args,key)))continue;
		ipcbus_write_key(&writer,key);ipcbus_value_write(value,&writer);
	}
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;ipcbus_writer_fini(&writer);return -1;}
	r=ipcbus_call_method_writer(bus,CONF_BUS_PATH,method,&writer,&reply);
	saved=errno;ipcbus_writer_fini(&writer);
	if(r<0){errno=saved;return -1;}
	r=reply.status<0?-1:0;saved=-reply.status;
	if(!r&&out&&!(*out=ipcbus_value_from_view(reply.value)))r=-1,saved=errno;
	ipcbus_result_release(bus,&reply);
	if(r<0)errno=saved;
	return r;
}

static int conf_call(int bus,const char*ns,const char*method,const char*path,const ipcbus_value*value,
	bool tree,const char*format,const char*text,ipcbus_value**out){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=3000};
	int r,saved;
	if(out)*out=NULL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ns");
	ipcbus_write_string(&writer,ns?ns:"");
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

int conf_get(int bus,const char*ns,const char*path,ipcbus_value**value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Get",path,NULL,false,NULL,NULL,value);
}

int conf_set(int bus,const char*ns,const char*path,const ipcbus_value*value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Set",path,value,false,NULL,NULL,NULL);
}

int conf_set_tree(int bus,const char*ns,const char*path,const ipcbus_value*value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Set",path,value,true,NULL,NULL,NULL);
}

int conf_delete(int bus,const char*ns,const char*path){
	if(!path){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Delete",path,NULL,false,NULL,NULL,NULL);
}

int conf_list(int bus,const char*ns,const char*path,ipcbus_value**value){
	if(!path||!value){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"List",path,NULL,false,NULL,NULL,value);
}

int conf_save(int bus,const char*ns,const char*path,const char*format){
	return conf_call(bus,ns,"Save",path,NULL,false,format,NULL,NULL);
}

int conf_load(int bus,const char*ns,const char*path,const char*format,bool defaults){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r&&format)r=ipcbus_value_set(args,"format",ipcbus_value_string(format));
	if(!r)r=ipcbus_value_set(args,"defaults",ipcbus_value_bool(defaults));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"Load",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_export(int bus,const char*ns,const char*path,const char*format,ipcbus_value**text){
	if(!path||!format||!text){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Export",path,NULL,false,format,NULL,text);
}

int conf_import(int bus,const char*ns,const char*path,const char*format,const char*text){
	if(!path||!format||!text){errno=EINVAL;return -1;}
	return conf_call(bus,ns,"Import",path,NULL,false,format,text,NULL);
}

int conf_namespace_list(int bus,ipcbus_value**namespaces){
	if(!namespaces){errno=EINVAL;return -1;}
	return conf_request(bus,"ListNamespaces",NULL,NULL,namespaces);
}

int conf_namespace_info(int bus,const char*name,ipcbus_value**info){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!name||!info){errno=EINVAL;ipcbus_value_free(args);return -1;}
	*info=NULL;
	if(!args)return -1;
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"GetNamespace",args,NULL,info);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_current(int bus,ipcbus_value**info){
	return conf_request(bus,"CurrentNamespace",NULL,NULL,info);
}

int conf_namespace_flush(int bus){
	return conf_request(bus,"FlushNamespaces",NULL,NULL,NULL);
}

int conf_namespace_register_client(int bus,pid_t pid,uid_t uid,const char*name){
	return conf_namespace_register_client_for(bus,pid,uid,uid,name);
}

int conf_namespace_register_client_for(int bus,pid_t pid,uid_t uid,uid_t owner,const char*name){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"pid",ipcbus_value_int(pid));
	if(!r)r=ipcbus_value_set(args,"uid",ipcbus_value_int(uid));
	if(!r&&owner!=uid)r=ipcbus_value_set(args,"owner",ipcbus_value_int(owner));
	if(!r)r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"RegisterClient",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_unregister_client(int bus,pid_t pid,uid_t uid){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"pid",ipcbus_value_int(pid));
	if(!r)r=ipcbus_value_set(args,"uid",ipcbus_value_int(uid));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"UnregisterClient",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_create(int bus,const char*name,uid_t owner,gid_t gid,mode_t mode,size_t quota,
	const char*const*parents,size_t parent_count,bool readonly){
	ipcbus_value*args=ipcbus_value_map(),*list;
	int r,saved;
	if(!name||(parent_count&&!parents)){errno=EINVAL;ipcbus_value_free(args);return -1;}
	if(!args)return -1;
	if(!(list=ipcbus_value_array())){ipcbus_value_free(args);return -1;}
	for(size_t i=0;i<parent_count;i++)if(ipcbus_value_append(list,ipcbus_value_string(parents[i]))<0){
		ipcbus_value_free(list);ipcbus_value_free(args);return -1;
	}
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!r)r=ipcbus_value_set(args,"owner",ipcbus_value_int(owner));
	if(!r)r=ipcbus_value_set(args,"group",ipcbus_value_int(gid));
	if(!r)r=ipcbus_value_set(args,"mode",ipcbus_value_int(mode));
	if(!r)r=ipcbus_value_set(args,"quota",ipcbus_value_int((int64_t)quota));
	if(!r)r=ipcbus_value_set(args,"readonly",ipcbus_value_bool(readonly));
	if(!r)r=ipcbus_value_set(args,"parents",list);
	else ipcbus_value_free(list);
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"CreateNamespace",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int namespace_delete(int bus,const char*name,bool keep_readonly){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!name){errno=EINVAL;ipcbus_value_free(args);return -1;}
	if(!args)return -1;
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!r&&keep_readonly)r=ipcbus_value_set(args,"keepReadonly",ipcbus_value_bool(true));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"DeleteNamespace",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_delete(int bus,const char*name){
	return namespace_delete(bus,name,false);
}

int conf_namespace_delete_writable(int bus,const char*name){
	return namespace_delete(bus,name,true);
}

int conf_namespace_rename(int bus,const char*name,const char*to){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!name||!to||!args){if(args)ipcbus_value_free(args);errno=EINVAL;return -1;}
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!r)r=ipcbus_value_set(args,"to",ipcbus_value_string(to));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"RenameNamespace",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_set_owner(int bus,const char*name,uid_t owner,gid_t gid){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!name||!args){if(args)ipcbus_value_free(args);errno=EINVAL;return -1;}
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!r)r=ipcbus_value_set(args,"owner",ipcbus_value_int(owner));
	if(!r)r=ipcbus_value_set(args,"group",ipcbus_value_int(gid));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"SetNamespaceOwner",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

int conf_namespace_set_readonly(int bus,const char*name,bool readonly){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!name||!args){if(args)ipcbus_value_free(args);errno=EINVAL;return -1;}
	r=ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(!r)r=ipcbus_value_set(args,"readonly",ipcbus_value_bool(readonly));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"SetReadonly",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int namespace_channel_path(const char*name,char*path,size_t size){
	static const char hex[]="0123456789abcdef";
	size_t base=strlen(CONF_NAMESPACE_PATH_PREFIX),length;
	if(!name||!*name||strlen(name)>CONF_NAMESPACE_NAME_MAX){errno=EINVAL;return -1;}
	length=strlen(name);
	if(base+length*2+1>size){errno=ENAMETOOLONG;return -1;}
	memcpy(path,CONF_NAMESPACE_PATH_PREFIX,base);
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)name[i];
		path[base+i*2]=hex[c>>4];path[base+i*2+1]=hex[c&15U];
	}
	path[base+length*2]=0;
	return 0;
}

static int conf_watch_name(int bus,const char*ns,ipcbus_event_cb callback,void*userdata){
	char path[CONF_PATH_MAX];
	ipcbus_value*args;
	int r,saved;
	if(!ns||!*ns){errno=EINVAL;return -1;}
	if(!(args=ipcbus_value_map()))return -1;
	r=ipcbus_value_set(args,"name",ipcbus_value_string(ns));
	if(r)errno=r,r=-1;
	else r=conf_request(bus,"WatchNamespace",args,NULL,NULL);
	saved=errno;ipcbus_value_free(args);
	if(r<0){errno=saved;return -1;}
	if(namespace_channel_path(ns,path,sizeof(path))<0)return -1;
	return ipcbus_subscribe(bus,path,"Changed",callback,userdata);
}

int conf_watch(int bus,const char*ns,ipcbus_event_cb callback,void*userdata){
	ipcbus_value*info=NULL;
	const char*name;
	int r,saved;
	if(ns&&*ns)return conf_watch_name(bus,ns,callback,userdata);
	if(conf_namespace_current(bus,&info)<0)return -1;
	name=ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL);
	if(!name){errno=EINVAL;ipcbus_value_free(info);return -1;}
	r=conf_watch_name(bus,name,callback,userdata);
	saved=errno;ipcbus_value_free(info);errno=saved;
	return r;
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
