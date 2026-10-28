/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include"secret.h"
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

typedef struct confd_server{
	confd_store*store;
	int channel;
}confd_server;

typedef struct confd_method{
	confd_server*server;
	const char*name;
}confd_method;

static const char*string_arg(ipcbus_view value,const char*key){
	size_t n;
	const char*s=ipcbus_view_string(ipcbus_view_get(value,key),&n);
	return s&&!memchr(s,0,n)?s:NULL;
}

static void changed(confd_server*s,const char*path,bool deleted){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"deleted");ipcbus_write_bool(&w,deleted);
	ipcbus_write_map_end(&w);
	if(ipcbus_send_channel_writer(s->channel,&w)<0)perror("confd: Changed");
	ipcbus_writer_fini(&w);
}

static int32_t answer(ipcbus_call*call,ipcbus_value*v){
	int r;
	if(!v)return -errno;
	r=ipcbus_reply(call,0,v);ipcbus_value_free(v);
	return r<0?-errno:0;
}

static int32_t dispatch(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	confd_method*method=userdata;
	confd_server*s=method->server;
	confd_store*store=s->store;
	const char*name=method->name,*path=string_arg(m->value,"path"),*format=string_arg(m->value,"format");
	ipcbus_view field=ipcbus_view_get(m->value,"tree");
	bool tree=false;
	int r=-1;
	(void)bus;
	store->uid=m->uid;store->gid=m->gid;
	if(field.at&&!ipcbus_view_bool(field,&tree))return -EINVAL;
	if(!strcmp(name,"GetMimeDefault")||!strcmp(name,"SetMimeDefault")||
		!strcmp(name,"DeleteMimeDefault")){
		const char*media_type=string_arg(m->value,"mediaType");
		char default_path[CONF_PATH_MAX];
		ipcbus_value*value;
		if(!media_type||!confd_mime_type_valid(media_type))return -EINVAL;
		if(!strcmp(name,"GetMimeDefault"))
			return answer(call,confd_mime_default_get(store,media_type));
		if(!strcmp(name,"SetMimeDefault")){
			const char*app_id=string_arg(m->value,"appId");
			if(!app_id||!confd_app_id_valid(app_id))return -EINVAL;
			r=confd_mime_default_set(store,media_type,app_id);
		}else r=confd_mime_default_delete(store,media_type);
		if(r<0)return -errno;
		if(confd_mime_default_path(m->uid,media_type,default_path,sizeof(default_path))==0)
			changed(s,default_path,!strcmp(name,"DeleteMimeDefault"));
		value=ipcbus_value_null();
		return answer(call,value);
	}
	if(!path)return -EINVAL;
	if(!strcmp(name,"Load")||!strcmp(name,"Include")||!strcmp(name,"Save")||!strcmp(name,"Flush")){
		bool defaults=false;
		if(m->uid)return -EACCES;
		field=ipcbus_view_get(m->value,"format");
		if(field.at&&!format)return -EINVAL;
		field=ipcbus_view_get(m->value,"defaults");
		if(field.at&&!ipcbus_view_bool(field,&defaults))return -EINVAL;
		if(!strcmp(name,"Save")||!strcmp(name,"Flush"))return confd_save(store,path,format)<0?-errno:0;
		if(confd_load(store,path,format,defaults,!strcmp(name,"Include"))<0){
			int saved=errno;
			if(store->secrets&&store->secrets->migration_pending)changed(s,"/",false);
			return -saved;
		}
		changed(s,"/",false);return 0;
	}
	if(!confd_path_valid(path))return -EINVAL;
	if(!strcmp(name,"Get")||!strcmp(name,"List")||!strcmp(name,"Count")){
		ipcbus_value*v=confd_get(store,path,strcmp(name,"Get")!=0);
		if(v&&!strcmp(name,"Count")){
			size_t count=ipcbus_value_count(v);
			ipcbus_value_free(v);v=ipcbus_value_int(count);
		}
		return answer(call,v);
	}
	if(!strcmp(name,"Export")){
		ipcbus_value*v,*result;
		char*text;
		if(!format)return -EINVAL;
		if(!(v=confd_get(store,path,false)))return -errno;
		text=confd_format(v,format);ipcbus_value_free(v);
		if(!text)return -errno;
		result=ipcbus_value_string(text);free(text);
		return answer(call,result);
	}
	if(!strncmp(name,"Get",3)||(!strncmp(name,"Set",3)&&strcmp(name,"SetDefault")&&strcmp(name,"Set"))){
		const char*attr=name+3;
		const char*key=!strcmp(attr,"Owner")?"owner":!strcmp(attr,"Group")?"group":
			!strcmp(attr,"Mode")?"mode":"save";
		if(name[0]=='G'){
			confd_node*n=confd_lookup(store,path,4);
			if(!n)return -errno;
			return answer(call,!strcmp(key,"save")?ipcbus_value_bool(n->save):
				ipcbus_value_int(!strcmp(key,"owner")?n->uid:!strcmp(key,"group")?n->gid:n->mode));
		}
		r=confd_meta(store,path,key,ipcbus_view_get(m->value,"value"));
	}else if(!strcmp(name,"Set")||!strcmp(name,"SetDefault")){
		ipcbus_view value=ipcbus_view_get(m->value,"value");
		r=!strcmp(name,"Set")?confd_set(store,path,value,tree):confd_default(store,path,value,tree);
	}else if(!strcmp(name,"Delete"))r=confd_delete(store,path);
	else if(!strcmp(name,"Rename")){
		const char*to=string_arg(m->value,"to");
		if(!to)return -EINVAL;
		r=confd_rename(store,path,to);
		if(!r)changed(s,to,false);
	}else if(!strcmp(name,"Import")){
		const char*text=string_arg(m->value,"data");
		ipcbus_value*v;
		ipcbus_writer w;
		int saved;
		if(!text||!format)return -EINVAL;
		if(!(v=confd_parse(text,strlen(text),format)))return -errno;
		ipcbus_writer_init(&w,NULL,0);
		r=confd_result(ipcbus_value_write(v,&w));
		if(!r)r=confd_set(store,path,ipcbus_view_root(w.buf,w.len,NULL),tree);
		saved=errno;ipcbus_writer_fini(&w);ipcbus_value_free(v);errno=saved;
	}
	if(r<0){
		int saved=errno;
		if(store->secrets&&store->secrets->migration_pending)changed(s,"/",false);
		return -saved;
	}
	changed(s,path,!strcmp(name,"Delete")||!strcmp(name,"Rename"));
	return 0;
}

int confd_run(confd_store*store,volatile sig_atomic_t*stop){
	static const char*const names[]={
		"Get","Set","Delete","List","Count","Rename","SetDefault",
		"GetMimeDefault","SetMimeDefault","DeleteMimeDefault",
		"GetOwner","SetOwner","GetGroup","SetGroup","GetMode","SetMode","GetSave","SetSave",
		"Load","Include","Save","Flush","Export","Import",
	};
	confd_server s={.store=store,.channel=-1};
	confd_secrets secrets={0};
	confd_method methods[sizeof(names)/sizeof(*names)];
	const char*ready=getenv("ESYSMGR_STARTUP_FD");
	int bus,r=-1,saved;
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_set_policy(bus,CONF_BUS_PATH,0,-1)<0||ipcbus_set_mode(bus,0555)<0||
		(s.channel=ipcbus_create_channel(bus,CONF_BUS_PATH,"Changed"))<0)goto done;
	if(confd_secret_register(bus,&secrets,store)<0)goto done;
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++){
		int h;
		methods[i]=(confd_method){.server=&s,.name=names[i]};
		if((h=ipcbus_create_method(bus,CONF_BUS_PATH,names[i],dispatch,&methods[i]))<0)goto done;
		if((!strcmp(names[i],"Save")||!strcmp(names[i],"Flush")||!strcmp(names[i],"Load")||
			!strcmp(names[i],"Include"))&&ipcbus_chmod(h,0500)<0)goto done;
	}
	if(ready){
		char*end;
		long fd=strtol(ready,&end,10);
		if(*ready&&!*end&&fd>=0&&fd<=INT32_MAX){
			if(write((int)fd,"OK\n",3)!=3)goto done;
			close((int)fd);
		}
	}
	r=0;
	while(!*stop){
		struct pollfd pfd={.fd=bus,.events=POLLIN};
		if(poll(&pfd,1,-1)<0&&errno!=EINTR){r=-1;break;}
		if(ipcbus_poll(bus,0)<0&&errno!=EINTR){r=-1;break;}
	}
done:
	saved=errno;ipcbus_destroy(bus);confd_secret_fini(&secrets);store->secrets=NULL;errno=saved;return r;
}
