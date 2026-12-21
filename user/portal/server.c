/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include<portal-notify.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<regex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<sys/capability.h>
#include<gui/wm-client.h>

void portal_announce(portal*s,const portal_item*item,const char*state){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,item->id);
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,state);
	ipcbus_write_map_end(&w);
	if(!w.error)(void)ipcbus_send_channel_writer(s->events,&w);
	ipcbus_writer_fini(&w);
}

void portal_finish(portal*s,size_t index,unsigned choice,bool remember,const char*reason){
	if(index>=s->count)return;
	portal_item*item=&s->items[index];
	if(choice&&portal_now()>=item->deadline){choice=0;reason="timeout";}
	if(item->file_chooser){
		if(portal_chooser_reply(s,item,choice!=0)<0)
			(void)ipcbus_reply_error(item->call,-errno,"org.auxiliaryos.Error.FileChooser",strerror(errno));
		if(!index)portal_ui_close(s);
		portal_announce(s,item,"closed");
		if(index+1<s->count)memmove(item,item+1,(s->count-index-1)*sizeof(*item));
		memset(&s->items[--s->count],0,sizeof(*item));
		return;
	}
	if(choice>=item->request.count)choice=0;
	remember=choice&&remember&&item->request.remember;
	if(item->adb_port){
		int result=portal_adb_answer(s,item,choice,remember);
		if(result<0)choice=0,remember=false;
		else remember=remember&&result>0;
	}
	if(item->call){
		ipcbus_writer*w=malloc(sizeof(*w));
		if(!w)(void)ipcbus_reply_error(item->call,-ENOMEM,"org.auxiliaryos.Error.Memory","out of memory");
		else{
			ipcbus_writer_init(w,NULL,0);
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"id");ipcbus_write_int(w,item->id);
			ipcbus_write_key(w,"choice");ipcbus_write_int(w,choice);
			ipcbus_write_key(w,"remember");ipcbus_write_bool(w,remember);
			ipcbus_write_key(w,"reason");ipcbus_write_string(w,reason);
			ipcbus_write_map_end(w);
			(void)ipcbus_reply_writer(item->call,0,w);
			ipcbus_writer_fini(w);free(w);
		}
	}
	portal_announce(s,item,"closed");
	if(!index)portal_ui_close(s);
	if(index+1<s->count)memmove(item,item+1,(s->count-index-1)*sizeof(*item));
	memset(&s->items[--s->count],0,sizeof(*item));
	s->adb_dirty=true;
}

static int32_t request(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_item*item;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(s->count==PORTAL_QUEUE_MAX)return -EBUSY;
	item=&s->items[s->count];
	memset(item,0,sizeof(*item));
	if(portal_request_read(msg->value,&item->request)<0)return -errno;
	if(!strcmp(item->request.kind,"adb"))return -EPERM;
	if(!(item->call=ipcbus_defer(call)))return -errno;
	item->id=++s->next_id,item->bus=msg->bus,item->uid=msg->uid,item->pid=msg->tgid;
	item->deadline=portal_now()+item->request.timeout;
	s->count++;
	portal_announce(s,item,"new");
	return 0;
}

static int32_t file_chooser(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_item*item;
	ipcbus_view field;
	const char*text;
	size_t length;
	bool multiple=false;
	ipcbus_view filters;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(s->count==PORTAL_QUEUE_MAX)return -EBUSY;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	field=ipcbus_view_get(msg->value,"mode");
	text=ipcbus_view_string(field,&length);
	if(!text)return -EINVAL;
	item=&s->items[s->count];
	memset(item,0,sizeof(*item));
	if(length==4&&!memcmp(text,"open",4))item->chooser_mode=GUI_FILE_CHOOSER_OPEN;
	else if(length==4&&!memcmp(text,"save",4))item->chooser_mode=GUI_FILE_CHOOSER_SAVE;
	else if(length==6&&!memcmp(text,"folder",6))item->chooser_mode=GUI_FILE_CHOOSER_FOLDER;
	else return -EINVAL;
	field=ipcbus_view_get(msg->value,"title");
	text=ipcbus_view_string(field,&length);
	if(!text||!length||length>=sizeof(item->request.title)||memchr(text,0,length))return -EINVAL;
	memcpy(item->request.title,text,length);item->request.title[length]=0;
	field=ipcbus_view_get(msg->value,"currentFolder");
	text=ipcbus_view_string(field,&length);
	if(!text||length>=sizeof(item->current_folder)||memchr(text,0,length))return -EINVAL;
	memcpy(item->current_folder,text,length);item->current_folder[length]=0;
	field=ipcbus_view_get(msg->value,"currentName");
	text=ipcbus_view_string(field,&length);
	if(!text||length>=sizeof(item->current_name)||memchr(text,0,length))return -EINVAL;
	memcpy(item->current_name,text,length);item->current_name[length]=0;
	field=ipcbus_view_get(msg->value,"task");
	if(field.at){
		text=ipcbus_view_string(field,&length);
		if(!text||length>=sizeof(item->task)||memchr(text,0,length))return -EINVAL;
		memcpy(item->task,text,length);item->task[length]=0;
	}
	field=ipcbus_view_get(msg->value,"package");
	if(field.at){
		text=ipcbus_view_string(field,&length);
		if(!text||!length||length>=sizeof(item->package)||memchr(text,0,length))return -EINVAL;
		memcpy(item->package,text,length);item->package[length]=0;
	}
	field=ipcbus_view_get(msg->value,"multiple");
	if(field.at&&!ipcbus_view_bool(field,&multiple))return -EINVAL;
	item->multiple=multiple&&item->chooser_mode==GUI_FILE_CHOOSER_OPEN;
	filters=ipcbus_view_get(msg->value,"filters");
	if(filters.at){
		if(ipcbus_view_type(filters)!=IPCBUS_TYPE_ARRAY||
			ipcbus_view_count(filters)>GUI_FILE_CHOOSER_FILTERS_MAX)return -EINVAL;
		item->filter_count=ipcbus_view_count(filters);
		for(size_t i=0;i<item->filter_count;i++){
			text=ipcbus_view_string(ipcbus_view_at(filters,i),&length);
			if(!text||!length||length>=GUI_FILE_CHOOSER_FILTER_NAME_MAX||memchr(text,0,length))
				return -EINVAL;
			memcpy(item->filters[i],text,length);
			item->filters[i][length]=0;
		}
		for(size_t i=0;i<item->filter_count;i++)
			if(portal_filter_preflight(item->filters[i])<0)return -EINVAL;
	}
	if(portal_credential_resolve_groups(msg->uid,msg->gid,msg->groups,
		msg->ngroups,&item->credential)<0)return -errno;
	if(!(item->call=ipcbus_defer(call)))return -errno;
	item->id=++s->next_id,item->bus=msg->bus,item->uid=msg->uid,item->pid=msg->tgid;
	item->file_chooser=true,item->deadline=portal_now()+PORTAL_TIMEOUT_MAX;
	s->count++;
	portal_announce(s,item,"new");
	return 0;
}

static bool open_path_allowed(const char*path,size_t length){
	static const char*const roots[]={"/run","/tmp","/data","/home","/mnt","/media"};
	const char*component,*slash,*end;
	bool allowed=false;
	size_t part;
	if(!length||length>=GUI_FILE_CHOOSER_PATH_MAX||path[0]!='/')return false;
	end=path+length;
	for(component=path+1;;component=slash+1){
		if(component>=end)return false;
		slash=memchr(component,'/',(size_t)(end-component));
		part=slash?(size_t)(slash-component):(size_t)(end-component);
		if(!part||(part==1U&&component[0]=='.')||
			(part==2U&&component[0]=='.'&&component[1]=='.'))return false;
		if(part>=GUI_FILE_CHOOSER_NAME_MAX)return false;
		if(!slash)break;
	}
	for(size_t i=0;i<sizeof(roots)/sizeof(roots[0]);i++){
		part=strlen(roots[i]);
		if(length>=part&&!memcmp(path,roots[i],part)&&
			(length==part||path[part]=='/')){
			allowed=true;break;
		}
	}
	return allowed;
}

static char*portal_copy_field(const char*text,size_t length){
	char*copy=malloc(length+1U);
	if(!copy)return NULL;
	memcpy(copy,text,length);
	copy[length]=0;
	return copy;
}

static int32_t open_path(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal_user_credential*credential=NULL;
	const char*path;
	char*path_copy=NULL;
	struct stat status;
	ipcbus_writer writer;
	size_t length;
	int fd,r,saved;
	(void)bus;(void)opaque;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	path=ipcbus_view_string(ipcbus_view_get(msg->value,"path"),&length);
	if(!path||memchr(path,0,length)||!open_path_allowed(path,length))return -EACCES;
	if(!(path_copy=portal_copy_field(path,length)))return -ENOMEM;
	if(!(credential=malloc(sizeof(*credential)))){free(path_copy);return -ENOMEM;}
	if(portal_credential_resolve_groups(msg->uid,msg->gid,msg->groups,
		msg->ngroups,credential)<0){
		saved=errno;free(path_copy);free(credential);return -saved;
	}
	fd=portal_credential_open(credential,path_copy,O_RDONLY|O_NONBLOCK,0);
	saved=errno;free(path_copy);free(credential);errno=saved;
	if(fd<0)return -errno;
	if(fstat(fd,&status)<0){saved=errno;close(fd);return -saved;}
	if(!S_ISREG(status.st_mode)){close(fd);return -EINVAL;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
	ipcbus_write_map_end(&writer);
	r=writer.error?-1:ipcbus_reply_writer(call,0,&writer);
	saved=writer.error?:errno;
	ipcbus_writer_fini(&writer);
	close(fd);
	errno=saved;
	return r<0?-errno:0;
}

static int32_t save_reply(ipcbus_call*call,int error,bool committed,bool durable){
	ipcbus_writer writer;
	int saved;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,error);
	ipcbus_write_key(&writer,"committed");ipcbus_write_bool(&writer,committed);
	ipcbus_write_key(&writer,"durable");ipcbus_write_bool(&writer,durable);
	ipcbus_write_map_end(&writer);
	int result=writer.error?-1:ipcbus_reply_writer(call,0,&writer);
	saved=writer.error?:errno;
	ipcbus_writer_fini(&writer);
	errno=saved;
	return result<0?-errno:0;
}

static int32_t save_path(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal_user_credential*credential=NULL;
	const char*path,*data;
	char*path_copy=NULL;
	size_t length,data_length;
	bool committed=false;
	int error,saved;
	(void)bus;(void)opaque;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	path=ipcbus_view_string(ipcbus_view_get(msg->value,"path"),&length);
	if(!path||memchr(path,0,length)||!open_path_allowed(path,length))return -EACCES;
	data=ipcbus_view_string(ipcbus_view_get(msg->value,"data"),&data_length);
	if(!data||memchr(data,0,data_length)||data_length>GUI_FILE_CHOOSER_SAVE_MAX)
		return -EFBIG;
	if(!(path_copy=portal_copy_field(path,length)))return -ENOMEM;
	if(!(credential=malloc(sizeof(*credential)))){free(path_copy);return -ENOMEM;}
	if(portal_credential_resolve_groups(msg->uid,msg->gid,msg->groups,
		msg->ngroups,credential)<0){
		saved=errno;free(path_copy);free(credential);return -saved;
	}
	if(portal_credential_save_path(credential,path_copy,data,data_length,&committed)<0)
		error=errno;
	else error=0;
	saved=errno;free(path_copy);
	free(credential);
	errno=saved;
	return save_reply(call,error,committed,!error);
}

static int32_t save_at(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal_user_credential*credential=NULL;
	const char*name,*data;
	char*name_copy=NULL;
	size_t length,data_length;
	bool committed=false;
	int dirfd,error,saved;
	(void)bus;(void)opaque;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	dirfd=ipcbus_view_fd(ipcbus_view_get(msg->value,"dirfd"));
	name=ipcbus_view_string(ipcbus_view_get(msg->value,"name"),&length);
	if(dirfd<0||!name||!length||length>=GUI_FILE_CHOOSER_NAME_MAX||
		memchr(name,0,length)||memchr(name,'/',length)||
		(length==1U&&name[0]=='.')||
		(length==2U&&name[0]=='.'&&name[1]=='.'))return -EINVAL;
	data=ipcbus_view_string(ipcbus_view_get(msg->value,"data"),&data_length);
	if(!data||memchr(data,0,data_length)||data_length>GUI_FILE_CHOOSER_SAVE_MAX)
		return -EFBIG;
	if(!(name_copy=portal_copy_field(name,length)))return -ENOMEM;
	if(!(credential=malloc(sizeof(*credential)))){free(name_copy);return -ENOMEM;}
	if(portal_credential_resolve_groups(msg->uid,msg->gid,msg->groups,
		msg->ngroups,credential)<0){
		saved=errno;free(name_copy);free(credential);return -saved;
	}
	if(portal_credential_save_at(credential,dirfd,name_copy,data,data_length,&committed)<0)
		error=errno;
	else error=0;
	saved=errno;free(name_copy);
	free(credential);
	errno=saved;
	return save_reply(call,error,committed,!error);
}

static void canceled(int bus,int handle,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	(void)bus;(void)handle;
	for(size_t i=0;i<s->count;i++)if(s->items[i].call&&
		ipcbus_call_id(s->items[i].call)==msg->call_id){
		portal_finish(s,i,0,false,"canceled");break;
	}
}

static int32_t cancel(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	int64_t id;
	(void)bus;(void)call;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"id"),&id)||id<0)return -EINVAL;
	for(size_t i=s->count;i>0;i--)if(s->items[i-1].bus==msg->bus&&
		(!id||s->items[i-1].id==(uint64_t)id))portal_finish(s,i-1,0,false,"canceled");
	return 0;
}

static int32_t list(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	ipcbus_writer w;
	(void)bus;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<s->count;i++)if(ipcbus_peer_capable(msg,CAP_SYS_ADMIN)||s->items[i].bus==msg->bus){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,s->items[i].id);
		ipcbus_write_key(&w,"active");ipcbus_write_bool(&w,!i&&s->window);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	int r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r<0?-errno:0;
}

static void adb_event(int bus,int handle,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	(void)bus;(void)handle;(void)msg;
	s->adb_dirty=true;
}

static bool test_enabled(void){
	FILE*file=fopen("/proc/cmdline","r");
	char*line=NULL,*save=NULL;
	size_t size=0;
	bool enabled=false;
	if(!file)return false;
	if(getline(&line,&size,file)>0)
		for(char*word=strtok_r(line," \t\r\n",&save);word;word=strtok_r(NULL," \t\r\n",&save))
			if(!strcmp(word,"portal_test=1"))enabled=true;
	free(line);fclose(file);
	return enabled;
}

static int32_t test_inspect(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	ipcbus_writer w;
	uint64_t now=portal_now();
	(void)bus;
	if(!ipcbus_peer_capable(msg,CAP_SYS_ADMIN))return -EACCES;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<s->count;i++){
		portal_item*item=&s->items[i];
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,item->id);
		ipcbus_write_key(&w,"active");ipcbus_write_bool(&w,!i&&s->window);
		ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,item->uid);
		ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,item->pid);
		const char *origin=item->adb_port?PORTAL_ADB_PATH:"";
		ipcbus_write_key(&w,"backend");ipcbus_write_string(&w,origin);
		ipcbus_write_key(&w,"port");ipcbus_write_int(&w,item->adb_port);
		ipcbus_write_key(&w,"origin");ipcbus_write_string(&w,origin);
		ipcbus_write_key(&w,"source_id");ipcbus_write_int(&w,item->adb_id);
		ipcbus_write_key(&w,"remaining");ipcbus_write_int(&w,item->deadline>now?item->deadline-now:0);
		ipcbus_write_key(&w,"request");portal_request_write(&w,&item->request);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	int r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r<0?-errno:0;
}

static int32_t test_answer(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	int64_t id,choice;
	bool remember=false;
	ipcbus_view field=ipcbus_view_get(msg->value,"remember");
	(void)bus;(void)call;
	if(!ipcbus_peer_capable(msg,CAP_SYS_ADMIN))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"id"),&id)||id<=0||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"choice"),&choice)||choice<0||
		(field.at&&!ipcbus_view_bool(field,&remember)))return -EINVAL;
	if(!s->count||!s->window||s->shown!=(uint64_t)id)return -ESTALE;
	if(choice>=s->items[0].request.count)return -EINVAL;
	if(portal_now()>=s->items[0].deadline){portal_finish(s,0,0,false,"timeout");return -ESTALE;}
	portal_finish(s,0,choice,remember,"choice");
	return 0;
}

static int test_adb_kernel_call(portal*s,int64_t port,int64_t id,bool authorize,int64_t*pending_id){
	ipcbus_writer w;
	ipcbus_result reply={0};
	int error;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"port");ipcbus_write_int(&w,port);
	if(authorize){
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
		ipcbus_write_key(&w,"allow");ipcbus_write_bool(&w,false);
	}
	ipcbus_write_map_end(&w);
	if(w.error)error=-w.error;
	else if(ipcbus_call_method_writer(s->backend,PORTAL_ADB_PATH,
		authorize?"Authorize":"Pending",&w,&reply)<0)error=-errno;
	else{
		error=reply.status;
		if(pending_id)*pending_id=0;
		if(!error&&pending_id)(void)ipcbus_view_int(ipcbus_view_get(reply.value,"id"),pending_id);
		ipcbus_result_release(s->backend,&reply);
	}
	ipcbus_writer_fini(&w);
	return error;
}

static int32_t test_kernel_auth(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	ipcbus_writer w;
	int64_t port,id,pending_id=0;
	int pending_status,authorize_status,r;
	(void)bus;
	if(!ipcbus_peer_capable(msg,CAP_SYS_ADMIN))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"port"),&port)||port<=0||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"id"),&id)||id<=0)return -EINVAL;
	pending_status=test_adb_kernel_call(s,port,id,false,&pending_id);
	authorize_status=test_adb_kernel_call(s,port,id,true,NULL);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pending_status");ipcbus_write_int(&w,pending_status);
	ipcbus_write_key(&w,"pending_id");ipcbus_write_int(&w,pending_id);
	ipcbus_write_key(&w,"authorize_status");ipcbus_write_int(&w,authorize_status);
	ipcbus_write_map_end(&w);
	r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r<0?-errno:0;
}

int portal_open(portal*s,const char*path){
	int method,grant,open,revoke,finish;
	s->path=path?:PORTAL_PATH;
	s->backend=-1;
	s->package_events=s->task_events=-1;
	s->bus=ipcbus_create();
	if(s->bus<0)return -1;
	if((s->backend=ipcbus_create())<0)goto fail;
	ipcbus_set_timeout(s->backend,1000);
	if(ipcbus_set_policy(s->bus,s->path,geteuid(),-1)<0)goto fail;
	if((s->events=ipcbus_create_channel(s->bus,s->path,"Requests"))<0)goto fail;
	if(ipcbus_set_mode(s->bus,0555)<0)goto fail;
	if((method=ipcbus_create_method_ex(s->bus,s->path,"Request",IPCBUS_REG_CANCEL,request,s))<0||
		ipcbus_method_on_cancel(method,canceled)<0||
		(method=ipcbus_create_method_ex(s->bus,s->path,"FileChooser",IPCBUS_REG_CANCEL,file_chooser,s))<0||
		ipcbus_method_on_cancel(method,canceled)<0||
		ipcbus_create_method(s->bus,s->path,"OpenPath",open_path,s)<0||
		ipcbus_create_method(s->bus,s->path,"SavePath",save_path,s)<0||
		ipcbus_create_method(s->bus,s->path,"SaveAt",save_at,s)<0||
		ipcbus_create_method(s->bus,s->path,"Cancel",cancel,s)<0||
		ipcbus_create_method(s->bus,s->path,"List",list,s)<0)goto fail;
	grant=ipcbus_create_method(s->bus,s->path,"GrantUri",portal_uri_grant_method,s);
	open=ipcbus_create_method(s->bus,s->path,"OpenUri",portal_uri_open_method,s);
	revoke=ipcbus_create_method(s->bus,s->path,"RevokeUri",portal_uri_revoke_method,s);
	finish=ipcbus_create_method(s->bus,s->path,"FinishTask",portal_uri_finish_task_method,s);
	if(grant<0||open<0||revoke<0||finish<0||ipcbus_chmod(grant,0555)<0||
		ipcbus_chmod(open,0555)<0||ipcbus_chmod(revoke,0555)<0||
		ipcbus_chmod(finish,0555)<0)goto fail;
	if((s->package_events=ipcbus_subscribe(s->bus,PKGD_PACKAGES_PATH,PKGD_PACKAGE_EVENTS,
		portal_uri_package_event,s))<0||
		(s->task_events=ipcbus_subscribe(s->bus,GUI_TASK_PATH,GUI_TASK_EVENTS,
		portal_uri_task_event,s))<0)goto fail;
	/* Notices from system services, which run as root. */
	if(ipcbus_set_mode(s->bus,0600)<0)goto fail;
	if(ipcbus_create_method(s->bus,s->path,PORTAL_NOTIFY_METHOD,portal_notify,s)<0)goto fail;
	if(ipcbus_subscribe_prefix(s->bus,PORTAL_ADB_PATH,adb_event,s)<0||
		ipcbus_watch_names(s->bus,PORTAL_ADB_PATH,adb_event,s)<0)goto fail;
	if(test_enabled()){
		if(ipcbus_set_mode(s->bus,0700)<0)goto fail;
		if((method=ipcbus_create_method(s->bus,s->path,"TestInspect",test_inspect,s))<0||
			ipcbus_chmod(method,0777)<0)goto fail;
		if((method=ipcbus_create_method(s->bus,s->path,"TestAnswer",test_answer,s))<0||
			ipcbus_chmod(method,0777)<0)goto fail;
		if((method=ipcbus_create_method(s->bus,s->path,"TestKernelAuth",test_kernel_auth,s))<0||
			ipcbus_chmod(method,0777)<0)goto fail;
	}
	s->adb_dirty=true;
	s->last_tick=portal_now();
	return 0;
fail:
	int saved=errno;
	if(s->package_events>=0)(void)ipcbus_close(s->package_events);
	if(s->task_events>=0)(void)ipcbus_close(s->task_events);
	if(s->backend>=0)ipcbus_destroy(s->backend);
	ipcbus_destroy(s->bus);s->bus=-1;errno=saved;
	return -1;
}

void portal_close(portal*s){
	while(s->count)portal_finish(s,0,0,false,"shutdown");
	portal_ui_close(s);
	portal_uri_close(s);
	if(s->package_events>=0)(void)ipcbus_close(s->package_events);
	if(s->task_events>=0)(void)ipcbus_close(s->task_events);
	if(s->bus>=0)ipcbus_destroy(s->bus);
	if(s->backend>=0)ipcbus_destroy(s->backend);
	s->bus=-1;
	s->backend=-1;
	free(s->notices);
	s->notices=NULL;
}

static bool portal_can_answer(portal*s){
	if(s->ops)return true;
	ipcbus_result scene={0};
	bool locked=true;
	bool allowed=ipcbus_read_property(s->backend,WM_BUS_PATH,"Scene",&scene)==0&&
		scene.status>=0&&ipcbus_view_bool(ipcbus_view_get(scene.value,"locked"),&locked)&&
		!locked;
	ipcbus_result_release(s->backend,&scene);
	return allowed;
}

int portal_step(portal*s,int timeout){
	uint64_t now=portal_now();
	portal_uri_expire(s,now);
	struct pollfd fds[2]={{.fd=s->bus,.events=POLLIN}};
	nfds_t count=1;
	if(s->adb_dirty){
		s->adb_dirty=false;
		if(!s->ops)
			(void)portal_adb_refresh(s);
		portal_notify_flush(s);
	}
	for(size_t i=s->count;i>0;i--)if(now>=s->items[i-1].deadline)
		portal_finish(s,i-1,0,false,"timeout");
	if(s->count&&!s->window&&portal_ui_show(s)<0){
		int error=errno;
		if(error==EBUSY){
			/* The manager may still be showing another system modal. */
			portal_ui_close(s);
		}else{
			if(s->items[0].file_chooser)s->items[0].chooser_error=error?:EIO;
			portal_finish(s,0,0,false,"no-display");
		}
	}
	if(s->window){
		fds[count++]=(struct pollfd){.fd=gui_window_client_poll_fd(aux_lv_window_client(s->window)),.events=POLLIN};
		if(timeout<0||timeout>16)timeout=16;
	}
	for(size_t i=0;i<s->count;i++){
		int remain=s->items[i].deadline>now?(int)(s->items[i].deadline-now):0;
		if(timeout<0||remain<timeout)timeout=remain;
	}
	int r=poll(fds,count,timeout);
	if(r<0&&errno!=EINTR)return -1;
	if(ipcbus_poll(s->bus,0)<0&&errno!=EINTR)return -1;
	if(s->window){
		if(aux_lv_window_poll(s->window,0)<0||!aux_lv_window_alive(s->window)){
			portal_finish(s,0,0,false,"no-display");return 0;
		}
		now=portal_now();aux_lv_tick(now-s->last_tick);s->last_tick=now;
		aux_lv_timer_handler();
		if(s->answer){
			gui_window_info info;
			s->answer=false;
			if(gui_window_client_get_info(aux_lv_window_client(s->window),&info)<0||
				!(info.flags&WINDOW_CREATE_VISIBLE)||!info.opacity||!info.focused||
				!portal_can_answer(s)){
				s->raise=true;
				return 0;
			}else{
				portal_finish(s,0,s->choice,s->remember_choice,"choice");return 0;
			}
		}
		if(s->raise){
			if(s->ops){
				s->raise=false;
				(void)gui_window_client_restack(aux_lv_window_client(s->window),WINDOW_RESTACK_RAISE,0);
			}else{
				gui_window_info info;
				(void)gui_wm_client_activate(NULL,aux_lv_window_id(s->window),0);
				if(gui_window_client_get_info(aux_lv_window_client(s->window),&info)==0&&
					(info.flags&WINDOW_CREATE_VISIBLE))s->raise=false;
			}
		}
		(void)aux_lv_window_present(s->window);
	}
	return 0;
}
