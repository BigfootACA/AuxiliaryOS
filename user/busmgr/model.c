/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"model.h"
#include"busctl.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define BUSMGR_LIST_PAGE_MAX 64U
#define BUSMGR_LIST_PAGE_BYTES 32768U

typedef struct busmgr_list_cursor{
	char path[BUSMGR_PATH_MAX];
	char name[BUSMGR_NAME_MAX];
	unsigned kind;
	bool done;
}busmgr_list_cursor;

static const char*view_text(ipcbus_view map,const char*key);
static int64_t view_int(ipcbus_view map,const char*key);
static char*describe_value(ipcbus_view value);

static char*dup_error_name(const char*name,const char*message){
	size_t length;
	char*copy;
	if(!name)return NULL;
	length=strlen(name)+(message?strlen(message)+2U:0U);
	if(!(copy=malloc(length+1U)))return NULL;
	snprintf(copy,length+1U,"%s%s%s",name,message?": ":"",message?message:"");
	return copy;
}

static void copy_text(char*out,size_t size,const char*text){
	if(!size)return;
	if(!text)text="";
	snprintf(out,size,"%s",text);
}

static void set_error(busmgr_model*model,busmgr_error error,int code){
	model->error=error;
	model->error_code=code?code:EIO;
	model->tree_dirty=true;
}

static void set_call_result(
	busmgr_model*model,busmgr_call_kind kind,char*text,int status,uint64_t request
){
	free(model->call_result);
	model->call_result=text;
	model->call_kind=kind;
	model->call_status=status;
	model->call_result_request=request;
	model->call_dirty=true;
}

static void reset_entries(busmgr_model*model){
	for(size_t i=0;i<model->count;i++)free(model->entries[i].description);
	free(model->entries);
	model->entries=NULL,model->count=model->capacity=0;
}

static void reset_properties(busmgr_model*model){
	for(size_t i=0;i<model->property_count;i++)free(model->properties[i].value);
	free(model->properties);
	model->properties=NULL,model->property_count=model->property_capacity=0;
}

/* Properties keep the name order of the selected path's sorted entries. */
static size_t property_index(const busmgr_model*model,const char*name){
	size_t low=0,high=model->property_count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		int order=strcmp(model->properties[middle].name,name);
		if(!order)return middle;
		if(order<0)low=middle+1U;
		else high=middle;
	}
	return model->property_count;
}

static int reserve_entries(busmgr_model*model,size_t required){
	busmgr_entry*grown;
	size_t capacity;
	if(required<=model->capacity)return 0;
	capacity=model->capacity?model->capacity:128U;
	while(capacity<required)capacity*=2U;
	if(!(grown=realloc(model->entries,capacity*sizeof(*grown))))return -1;
	model->entries=grown,model->capacity=capacity;
	return 0;
}

static int append_entries(busmgr_model*model,ipcbus_view rows){
	size_t count=ipcbus_view_count(rows);
	if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||reserve_entries(model,model->count+count)<0)
		return -1;
	for(size_t i=0;i<count;i++){
		ipcbus_view value=ipcbus_view_at(rows,i);
		busmgr_entry*entry=&model->entries[model->count++];
		copy_text(entry->path,sizeof(entry->path),view_text(value,"path"));
		copy_text(entry->name,sizeof(entry->name),view_text(value,"name"));
		entry->kind=view_int(value,"kind");
		entry->pid=view_int(value,"pid"),entry->uid=view_int(value,"uid");
		entry->gid=view_int(value,"gid"),entry->mode=view_int(value,"mode");
		entry->description=describe_value(ipcbus_view_get(value,"description"));
	}
	return 0;
}

static int list_page(
	busmgr_model*model,const char*prefix,busmgr_list_cursor*cursor,ipcbus_result*result
){
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	r=ipcbus_write_map_begin(&writer);
	if(!r)r=ipcbus_write_key(&writer,"prefix");
	if(!r)r=ipcbus_write_string(&writer,prefix);
	if(!r&&cursor->path[0]){
		if(!(r=ipcbus_write_key(&writer,"cursor")))r=ipcbus_write_map_begin(&writer);
		if(!r)r=ipcbus_write_key(&writer,"path");
		if(!r)r=ipcbus_write_string(&writer,cursor->path);
		if(!r)r=ipcbus_write_key(&writer,"name");
		if(!r)r=ipcbus_write_string(&writer,cursor->name);
		if(!r)r=ipcbus_write_key(&writer,"kind");
		if(!r)r=ipcbus_write_int(&writer,(int64_t)cursor->kind);
		if(!r)r=ipcbus_write_map_end(&writer);
	}
	if(!r)r=ipcbus_write_map_end(&writer);
	if(!r)r=ipcbus_call_method_writer(model->bus,model->list_path,"ListPage",&writer,result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	if(result->status<0||(result->flags&IPCBUS_MSGF_ERROR)){
		r=result->status<0?(int)-result->status:EIO;
		ipcbus_result_release(model->bus,result);
		errno=r;
		return -1;
	}
	return 0;
}

static int refresh_paged(busmgr_model*model){
	busmgr_list_cursor cursor={0},next;
	ipcbus_result result={0};
	ipcbus_view rows,at;
	const char*path,*name;
	size_t length;
	int64_t kind;
	int r;
	for(;;){
		if(list_page(model,"/",&cursor,&result)<0)return -1;
		rows=ipcbus_view_get(result.value,"entries");
		if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(rows)>BUSMGR_LIST_PAGE_MAX||
			(result.status>=0&&ipcbus_view_count(rows)!=(size_t)result.status)||
			ipcbus_view_size(result.value)>BUSMGR_LIST_PAGE_BYTES){
			ipcbus_result_release(model->bus,&result);
			errno=EBADMSG;
			return -1;
		}
		if(append_entries(model,rows)<0){
			ipcbus_result_release(model->bus,&result);
			errno=ENOMEM;
			return -1;
		}
		at=ipcbus_view_get(result.value,"next");
		if(ipcbus_view_is_null(at)){
			cursor.done=true;
			ipcbus_result_release(model->bus,&result);
			break;
		}
		path=ipcbus_view_string(ipcbus_view_get(at,"path"),&length);
		if(!path||!length||length>=sizeof(next.path))goto invalid;
		copy_text(next.path,sizeof(next.path),path);
		name=ipcbus_view_string(ipcbus_view_get(at,"name"),&length);
		if(!name||!length||length>=sizeof(next.name))goto invalid;
		copy_text(next.name,sizeof(next.name),name);
		if(!ipcbus_view_int(ipcbus_view_get(at,"kind"),&kind)||
			(kind!=IPCBUS_OBJ_CHANNEL&&kind!=IPCBUS_OBJ_METHOD&&kind!=IPCBUS_OBJ_PROPERTY))
			goto invalid;
		next.kind=(unsigned)kind,next.done=false;
		r=cursor.path[0]?strcmp(next.path,cursor.path):1;
		if(!r)r=strcmp(next.name,cursor.name);
		if(r<0||(!r&&next.kind<=cursor.kind))goto invalid;
		cursor=next;
		ipcbus_result_release(model->bus,&result);
	}
	return 0;
invalid:
	ipcbus_result_release(model->bus,&result);
	errno=EBADMSG;
	return -1;
}

static int reserve_properties(busmgr_model*model,size_t required){
	busmgr_property*grown;
	size_t capacity,old;
	if(required<=model->property_capacity)return 0;
	old=model->property_capacity;
	capacity=model->property_capacity?model->property_capacity:8U;
	while(capacity<required)capacity*=2U;
	if(!(grown=realloc(model->properties,capacity*sizeof(*grown))))return -1;
	model->properties=grown,model->property_capacity=capacity;
	memset(grown+old,0,(capacity-old)*sizeof(*grown));
	return 0;
}

static const char*view_text(ipcbus_view map,const char*key){
	const char*text=ipcbus_view_string(ipcbus_view_get(map,key),NULL);
	return text?text:"";
}

static int64_t view_int(ipcbus_view map,const char*key){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(map,key),&value);
	return value;
}

static busmgr_value_state value_state(ipcbus_view value){
	if(ipcbus_view_type(value)==IPCBUS_TYPE_INVALID)return BUSMGR_VALUE_UNAVAILABLE;
	if(ipcbus_view_is_null(value))return BUSMGR_VALUE_NONE;
	return BUSMGR_VALUE_PRESENT;
}

static char*describe_value(ipcbus_view value){
	return value_state(value)==BUSMGR_VALUE_PRESENT?value_string(value,-1):NULL;
}

static int compare_entries(const void*a,const void*b){
	const busmgr_entry*x=a,*y=b;
	int result=strcmp(x->path,y->path);
	return result?result:strcmp(x->name,y->name);
}

static int compare_entry_order(const void*a,const void*b){
	return compare_entries(*(busmgr_entry*const*)a,*(busmgr_entry*const*)b);
}

/* Sorting pointers moves each entry once instead of through every merge. */
static void sort_entries(busmgr_model*model){
	busmgr_entry*scratch,**order;
	size_t count=model->count,index;
	if(count<2)return;
	scratch=malloc(count*sizeof(*scratch));
	order=malloc(count*sizeof(*order));
	if(!scratch||!order)goto out;
	memcpy(scratch,model->entries,count*sizeof(*scratch));
	for(index=0;index<count;index++)order[index]=&scratch[index];
	qsort(order,count,sizeof(*order),compare_entry_order);
	for(index=0;index<count;index++)model->entries[index]=*order[index];
	free(order);free(scratch);
	return;
out:
	free(order);free(scratch);
	qsort(model->entries,count,sizeof(*model->entries),compare_entries);
}

static bool contains_ci(const char*haystack,const char*needle){
	size_t length;
	if(!needle||!*needle)return true;
	if(!haystack)return false;
	length=strlen(needle);
	for(;*haystack;haystack++){
		size_t i;
		for(i=0;i<length;i++){
			unsigned char a=(unsigned char)haystack[i],b=(unsigned char)needle[i];
			if(!a)return false;
			if(a>='A'&&a<='Z')a=(unsigned char)(a-'A'+'a');
			if(b>='A'&&b<='Z')b=(unsigned char)(b-'A'+'a');
			if(a!=b)break;
		}
		if(i==length)return true;
	}
	return false;
}

bool busmgr_entry_visible(const busmgr_model*model,const busmgr_entry*entry){
	return contains_ci(entry->path,model->filter)||contains_ci(entry->name,model->filter)||
		contains_ci(entry->description,model->filter);
}

static void log_line(busmgr_model*model,const char*text){
	size_t index;
	struct timespec now;
	char stamp[16]="";
	if(clock_gettime(CLOCK_MONOTONIC,&now)==0)
		snprintf(stamp,sizeof(stamp),"%02ld:%02ld:%02ld ",
			(long)(now.tv_sec/3600%100),(long)(now.tv_sec/60%60),(long)(now.tv_sec%60));
	if(model->log_count<BUSMGR_LOG_COUNT){
		index=(model->log_first+model->log_count)%BUSMGR_LOG_COUNT;
		model->log_count++;
	}else{
		index=model->log_first;
		model->log_first=(model->log_first+1U)%BUSMGR_LOG_COUNT;
	}
	snprintf(model->log[index],sizeof(model->log[index]),"%s%s",stamp,text?text:"");
	model->log_dirty=true;
}

static const char*message_name(uint32_t type){
	switch(type){
		case IPCBUS_MSG_EVENT:return "event";
		case IPCBUS_MSG_CALL:return "call";
		case IPCBUS_MSG_REPLY:return "reply";
		case IPCBUS_MSG_LOST:return "lost";
		case IPCBUS_MSG_HANGUP:return "down";
		case IPCBUS_MSG_UP:return "up";
		case IPCBUS_MSG_CHANGED:return "changed";
		case IPCBUS_MSG_SET:return "set";
		case IPCBUS_MSG_NAME_ACQUIRED:return "acquired";
		case IPCBUS_MSG_NAME_LOST:return "name-lost";
		default:return "message";
	}
}

static void message_log(busmgr_model*model,const ipcbus_message*message){
	char line[BUSMGR_LOG_LINE_MAX],*value=NULL;
	size_t used;
	const char*path=message->path?message->path:model->path;
	const char*name=message->name?message->name:"";
	if(message->type==IPCBUS_MSG_LOST){
		snprintf(line,sizeof(line),"lost under %s: %llu events",path,
			(unsigned long long)message->lost);
		log_line(model,line);
		return;
	}
	snprintf(line,sizeof(line),"%s %s%s%s",message_name(message->type),path,
		path[0]&&strcmp(path,"/")?"/":"",name);
	used=strlen(line);
	if(message->type==IPCBUS_MSG_REPLY)
		snprintf(line+used,sizeof(line)-used," status %d",(int)message->status);
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_INVALID){
		value=value_string(message->value,-1);
		if(value){
			used=strlen(line);
			snprintf(line+used,sizeof(line)-used," %s",value);
			free(value);
		}
	}
	log_line(model,line);
}

static bool entry_known(
	const busmgr_model*model,const char*path,const char*name,int64_t kind
){
	size_t low=0,high=model->count;
	while(low<high){
		size_t middle=low+(high-low)/2;
		const busmgr_entry*entry=&model->entries[middle];
		int order=strcmp(entry->path,path);
		if(!order)order=strcmp(entry->name,name);
		if(order<0)low=middle+1U;
		else high=middle;
	}
	for(;low<model->count;low++){
		const busmgr_entry*entry=&model->entries[low];
		if(strcmp(entry->path,path)||strcmp(entry->name,name))break;
		if(entry->kind==kind)return true;
	}
	return false;
}

/* A name absent from the listing can come and go without a new listing. */
static bool track_new_name(busmgr_model*model,const ipcbus_message*message){
	busmgr_name_key*key;
	for(size_t i=0;i<model->pending_name_count;i++){
		key=&model->pending_names[i];
		if(key->kind!=message->kind||strcmp(key->path,message->path)||
			strcmp(key->name,message->name))continue;
		if(message->type==IPCBUS_MSG_HANGUP)
			*key=model->pending_names[--model->pending_name_count];
		return true;
	}
	if(message->type==IPCBUS_MSG_HANGUP)return true;
	if(model->pending_name_count==BUSMGR_PENDING_NAMES)return false;
	key=&model->pending_names[model->pending_name_count++];
	copy_text(key->path,sizeof(key->path),message->path);
	copy_text(key->name,sizeof(key->name),message->name);
	key->kind=message->kind;
	return true;
}

static void on_name(int bus,int watch,const ipcbus_message*message,void*opaque){
	busmgr_model*model=opaque;
	bool known=true;
	(void)bus,(void)watch;
	if(message->type==IPCBUS_MSG_LOST)message_log(model,message);
	else if(message->type!=IPCBUS_MSG_UP&&message->type!=IPCBUS_MSG_HANGUP)return;
	else if(message->path&&message->name&&strlen(message->path)<BUSMGR_PATH_MAX&&
		strlen(message->name)<BUSMGR_NAME_MAX)
		known=entry_known(model,message->path,message->name,message->kind);
	if(known&&message->type==IPCBUS_MSG_HANGUP&&++model->source_epoch==0)model->source_epoch=1;
	if(!model->count){
		model->refresh_due=true;
		return;
	}
	if(!known&&(model->refresh_due||model->bg_refresh_due||track_new_name(model,message)))return;
	model->pending_name_count=0;
	model->bg_refresh_due=true;
}

static void on_property(int bus,int watch,const ipcbus_message*message,void*opaque){
	busmgr_model*model=opaque;
	busmgr_value_state state;
	size_t index;
	char*value=NULL;
	(void)bus,(void)watch;
	if (message->type == IPCBUS_MSG_LOST) {
		message_log(model, message);
		if (!model->count)
			model->refresh_due = true;
		else
			model->bg_refresh_due = true;
		return;
	}
	if(message->type!=IPCBUS_MSG_CHANGED||!message->name||!message->path||
		strcmp(message->path,model->path)||
		ipcbus_view_type(message->value)==IPCBUS_TYPE_INVALID)return;
	state=value_state(message->value);
	if(state==BUSMGR_VALUE_PRESENT){
		value=value_string(message->value,-1);
		if(!value)state=BUSMGR_VALUE_UNREADABLE;
	}
	index=property_index(model,message->name);
	if(index<model->property_count){
		free(model->properties[index].value);
		model->properties[index].value=value;
		model->properties[index].state=state;
		value=NULL;
		model->details_dirty=true;
	}
	free(value);
	message_log(model,message);
}

static void on_channel(int bus,int watch,const ipcbus_message*message,void*opaque){
	busmgr_model*model=opaque;
	ipcbus_message named=*message;
	(void)bus,(void)watch;
	if(!named.path&&model->channel_path[0])named.path=model->channel_path;
	if(!named.name&&model->channel_name[0])named.name=model->channel_name;
	message_log(model,&named);
	/* The name watch may cover another prefix; the refresh decides whether the channel is gone. */
	if(named.type!=IPCBUS_MSG_HANGUP)return;
	if(!model->count)model->refresh_due=true;
	else model->bg_refresh_due=true;
}

static void on_call(int bus,int watch,const ipcbus_message*message,void*opaque){
	busmgr_model*model=opaque;
	const char*error=NULL,*name;
	char*value=NULL,*text=NULL;
	uint64_t request;
	(void)bus,(void)watch;
	request=model->call_request;
	model->call_pending=false;
	model->call_request=0;
	model->call_handle=-1;
	if(message->error){
		set_call_result(model,BUSMGR_CALL_FAILED,NULL,message->error,request);
	}else if(message->status<0||(message->flags&IPCBUS_MSGF_ERROR)){
		name=ipcbus_error_name(message->value,message->flags,&error);
		if(name)text=dup_error_name(name,error);
		set_call_result(model,name?BUSMGR_CALL_REMOTE_ERROR:BUSMGR_CALL_STATUS,
			text,message->status,request);
	}else if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_INVALID){
		value=value_string(message->value,2);
		set_call_result(model,value?BUSMGR_CALL_VALUE:BUSMGR_CALL_FAILED,
			value,value?0:ENOMEM,request);
	}else set_call_result(model,BUSMGR_CALL_NONE,NULL,0,request);
	if(model->call_result)log_line(model,model->call_result);
	else log_line(model,"call answered");
}

static void close_watch(int*handle){
	if(*handle>=0)(void)ipcbus_close(*handle);
	*handle=-1;
}

static void stop_channel(busmgr_model*model){
	close_watch(&model->channel_watch);
	model->channel_listening=false;
	model->channel_path[0]=model->channel_name[0]=0;
	model->details_dirty=true;
}

static int watch_properties(busmgr_model*model){
	close_watch(&model->property_watch);
	if(!model->path[0])return 0;
	model->property_watch=ipcbus_watch_properties(model->bus,model->path,on_property,model);
	return model->property_watch<0?-1:0;
}

static int read_properties(busmgr_model*model){
	ipcbus_result result={0};
	busmgr_entry*entries=model->entries;
	size_t count=model->count,properties=0;
	int code;
	reset_properties(model);
	for(size_t i=0;i<count;i++)if(entries[i].kind==IPCBUS_OBJ_PROPERTY&&
		!strcmp(entries[i].path,model->path))properties++;
	if(!properties)return 0;
	if(reserve_properties(model,properties)<0){
		set_error(model,BUSMGR_ERROR_READ,ENOMEM);
		return -1;
	}
	if(ipcbus_read_properties(model->bus,model->path,&result)<0||
		result.status<0||(result.flags&IPCBUS_MSGF_ERROR)){
		code=errno?errno:EIO;
		if(result.status<0)code=(int)-result.status;
		ipcbus_result_release(model->bus,&result);
		for(size_t i=0;i<count;i++)if(entries[i].kind==IPCBUS_OBJ_PROPERTY&&
			!strcmp(entries[i].path,model->path)){
			busmgr_property*property=&model->properties[model->property_count++];
			copy_text(property->name,sizeof(property->name),entries[i].name);
			property->value=NULL;
			property->state=BUSMGR_VALUE_UNAVAILABLE;
		}
		set_error(model,BUSMGR_ERROR_READ,code);
		errno=code;
		return -1;
	}
	for(size_t i=0;i<count;i++)if(entries[i].kind==IPCBUS_OBJ_PROPERTY&&
		!strcmp(entries[i].path,model->path)){
		busmgr_property*property=&model->properties[model->property_count++];
		copy_text(property->name,sizeof(property->name),entries[i].name);
		property->value=NULL;
		property->state=value_state(ipcbus_view_get(result.value,entries[i].name));
		if(property->state==BUSMGR_VALUE_PRESENT){
			property->value=value_string(ipcbus_view_get(result.value,entries[i].name),-1);
			if(!property->value)property->state=BUSMGR_VALUE_UNREADABLE;
		}
	}
	ipcbus_result_release(model->bus,&result);
	return 0;
}

int busmgr_select_path(busmgr_model*model,const char*path){
	int result=0;
	if(!model||!path||!*path){errno=EINVAL;return -1;}
	copy_text(model->path,sizeof(model->path),path);
	model->name[0]=0,model->selected_kind=0;
	model->error=BUSMGR_ERROR_NONE,model->error_code=0;
	if(watch_properties(model)<0){
		result=-1;
		set_error(model,BUSMGR_ERROR_WATCH,errno);
	}
	if(read_properties(model)<0)result=-1;
	model->tree_selection_dirty=model->details_dirty=true;
	return result;
}

unsigned busmgr_take_tree_dirty(busmgr_model*model){
	unsigned dirty=0;
	if(!model)return 0;
	if(model->tree_dirty)dirty|=BUSMGR_TREE_REFRESH,model->tree_dirty=false;
	if(model->tree_selection_dirty)
		dirty|=BUSMGR_TREE_SELECTION,model->tree_selection_dirty=false;
	return dirty;
}

int busmgr_select_object(busmgr_model*model,const char*path,const char*name,int64_t kind){
	int result=0;
	if(!model||!path||!name||!*name){errno=EINVAL;return -1;}
	result=busmgr_select_path(model,path);
	copy_text(model->name,sizeof(model->name),name);
	model->selected_kind=kind;
	model->details_dirty=true;
	return result;
}

static const char*default_path(const busmgr_model*model){
	for(size_t i=0;i<model->count;i++)if(!strcmp(model->entries[i].path,"/bus"))
		return model->entries[i].path;
	return model->count?model->entries[0].path:"/";
}

bool busmgr_needs_refresh(const busmgr_model*model){
	return model->refresh_due||model->bg_refresh_due||model->pending_name_count;
}

int busmgr_refresh(busmgr_model*model){
	ipcbus_result result={0};
	busmgr_entry*old_entries;
	size_t old_count,old_capacity;
	const char*path;
	int r=-1,code=0;
	if(!model||model->bus<0){errno=EINVAL;return -1;}
	old_entries=model->entries,old_count=model->count,old_capacity=model->capacity;
	model->entries=NULL,model->count=model->capacity=0;
	if(model->paged>=0){
		if(refresh_paged(model)==0)model->paged=1,r=0;
		else{
			code=errno;
			if(!model->paged&&(code==ENOENT||code==ENOSYS||code==EOPNOTSUPP)){
				reset_entries(model);
				model->paged=-1;
				code=0;
			}
		}
	}
	if(model->paged<0&&!code&&r<0){
		if(ipcbus_list(model->bus,"/",&result)<0){
			code=errno;
		}else{
			r=append_entries(model,result.value);
			ipcbus_result_release(model->bus,&result);
			if(r<0)code=ENOMEM;
		}
	}
	if(code||r<0){
		reset_entries(model);
		model->entries=old_entries,model->count=old_count,model->capacity=old_capacity;
		set_error(model,BUSMGR_ERROR_LIST,code?code:EIO);
		errno=code?code:EIO;
		return -1;
	}
	for(size_t i=0;i<old_count;i++)free(old_entries[i].description);
	free(old_entries);
	sort_entries(model);
	model->refresh_due = false;
	model->bg_refresh_due = false;
	model->pending_name_count=0;
	model->error=BUSMGR_ERROR_NONE,model->error_code=0;
	/* The watch follows the name, so a channel that came back by now keeps it. */
	if(model->channel_listening&&!entry_known(
		model,model->channel_path,model->channel_name,IPCBUS_OBJ_CHANNEL
	))stop_channel(model);
	path=model->path[0]?model->path:default_path(model);
	(void)busmgr_select_path(model,path);
	model->tree_dirty=true;
	return 0;
}

int busmgr_set_filter(busmgr_model*model,const char*filter){
	if(!model){errno=EINVAL;return -1;}
	copy_text(model->filter,sizeof(model->filter),filter);
	model->tree_dirty=true;
	return 0;
}

int busmgr_toggle_channel(busmgr_model*model,const char*path,const char*name){
	int watch;
	if(!model||!path||!name){errno=EINVAL;return -1;}
	if(model->channel_listening&&!strcmp(model->channel_path,path)&&
		!strcmp(model->channel_name,name)){
		stop_channel(model);
		return 0;
	}
	watch=ipcbus_subscribe(model->bus,path,name,on_channel,model);
	if(watch<0){
		set_error(model,BUSMGR_ERROR_SUBSCRIBE,errno);
		model->details_dirty=true;
		return -1;
	}
	close_watch(&model->channel_watch);
	model->channel_watch=watch;
	copy_text(model->channel_path,sizeof(model->channel_path),path);
	copy_text(model->channel_name,sizeof(model->channel_name),name);
	model->channel_listening=true;
	model->error=BUSMGR_ERROR_NONE,model->error_code=0;
	model->details_dirty=true;
	return 0;
}

int busmgr_call(
	busmgr_model*model,const char*path,const char*name,
	busmgr_argument_type type,const char*text,uint64_t*request
){
	ipcbus_writer writer;
	char error[128]="";
	uint64_t id;
	char*end;
	long long integer;
	int result=0;
	if(request)*request=0;
	if(!model||!path||!name){errno=EINVAL;return -1;}
	if(model->call_pending){errno=EBUSY;return -1;}
	if(!(id=++model->next_call_request))id=++model->next_call_request;
	if(request)*request=id;
	ipcbus_writer_init(&writer,NULL,0);
	switch(type){
		case BUSMGR_ARGUMENT_NONE:result=0;break;
		case BUSMGR_ARGUMENT_STRING:result=ipcbus_write_string(&writer,text?text:"");break;
		case BUSMGR_ARGUMENT_INTEGER:
			errno=0;
			integer=text?strtoll(text,&end,0):0;
			if(!text||!*text||errno||*end){
				ipcbus_writer_fini(&writer);
				set_call_result(model,BUSMGR_CALL_INTEGER_EXPECTED,NULL,0,id);
				errno=EINVAL;
				return -1;
			}
			result=ipcbus_write_int(&writer,integer);
			break;
		case BUSMGR_ARGUMENT_BOOLEAN:
			if(text&&(!strcmp(text,"true")||!strcmp(text,"1")))result=ipcbus_write_bool(&writer,true);
			else if(text&&(!strcmp(text,"false")||!strcmp(text,"0")))result=ipcbus_write_bool(&writer,false);
			else{
				ipcbus_writer_fini(&writer);
				set_call_result(model,BUSMGR_CALL_BOOLEAN_EXPECTED,NULL,0,id);
				errno=EINVAL;
				return -1;
			}
			break;
		case BUSMGR_ARGUMENT_JSON:
			result=value_parse(&writer,text?text:"",true,error,sizeof(error));
			if(result){
				ipcbus_writer_fini(&writer);
				set_call_result(model,BUSMGR_CALL_JSON_INVALID,NULL,result,id);
				errno=result;
				return -1;
			}
			break;
		default:result=EINVAL;break;
	}
	if(result){
		ipcbus_writer_fini(&writer);
		set_call_result(model,BUSMGR_CALL_FAILED,NULL,result,id);
		errno=result;
		return -1;
	}
	result=ipcbus_call_method_async_writer(model->bus,path,name,&writer,0,on_call,model);
	value_fds_close(&writer);
	ipcbus_writer_fini(&writer);
	if(result<0){
		set_call_result(model,BUSMGR_CALL_FAILED,NULL,errno,id);
		return -1;
	}
	free(model->call_result);
	model->call_result=NULL,model->call_kind=BUSMGR_CALL_NONE;
	model->call_status=0,model->call_result_request=0;
	model->call_request=id,model->call_handle=result;
	model->call_pending=true;
	model->details_dirty=true;
	return 0;
}

void busmgr_clear_log(busmgr_model*model){
	model->log_first=model->log_count=0;
	model->log_dirty=true;
}

busmgr_value_state busmgr_property_state(
	const busmgr_model*model,const char*name,const char**value
){
	if(value)*value=NULL;
	size_t index;
	if(!model||!name)return BUSMGR_VALUE_UNAVAILABLE;
	index=property_index(model,name);
	if(index==model->property_count)return BUSMGR_VALUE_UNAVAILABLE;
	if(value)*value=model->properties[index].value;
	return model->properties[index].state;
}

bool busmgr_call_result_owned(const busmgr_model*model,uint64_t request){
	return model&&request&&!model->call_pending&&request==model->call_result_request;
}

const char*busmgr_log_text(const busmgr_model*model){
	static char text[BUSMGR_LOG_TEXT_MAX];
	size_t used=0;
	text[0]=0;
	for(size_t i=0;i<model->log_count;i++){
		const char*line=model->log[(model->log_first+i)%BUSMGR_LOG_COUNT];
		int written=snprintf(text+used,sizeof(text)-used,"%s%s",i?"\n":"",line);
		if(written<0||(size_t)written>=sizeof(text)-used)break;
		used+=(size_t)written;
	}
	return text;
}

static int busmgr_model_init_common(busmgr_model *model, int bus, const char *prefix, bool immediate)
{
	int r;
	if(!model||bus<0){errno=EINVAL;return -1;}
	memset(model,0,sizeof(*model));
	model->bus=bus,model->name_watch=model->property_watch=model->channel_watch=-1;
	model->source_epoch=1;
	model->list_path="/bus";
	model->call_handle=-1;
	model->name_watch=ipcbus_watch_names(bus,prefix,on_name,model);
	if(model->name_watch<0){
		r=errno?errno:EIO;
		set_error(model,BUSMGR_ERROR_NAME_WATCH,r);
		errno=r;
		return -1;
	}
	if(immediate){
		if (busmgr_refresh(model) < 0)
			return -1;
	}else{
		model->refresh_due = true;
		model->tree_dirty = true;
	}
	return 0;
}

int busmgr_model_init(busmgr_model *model, int bus, const char *prefix)
{
	return busmgr_model_init_common(model, bus, prefix, true);
}

int busmgr_model_init_deferred(busmgr_model *model, int bus, const char *prefix)
{
	return busmgr_model_init_common(model, bus, prefix, false);
}

void busmgr_model_destroy(busmgr_model*model){
	if(!model)return;
	close_watch(&model->name_watch);
	close_watch(&model->property_watch);
	close_watch(&model->channel_watch);
	close_watch(&model->call_handle);
	reset_entries(model);
	reset_properties(model);
	free(model->call_result);
	memset(model,0,sizeof(*model));
	model->name_watch=model->property_watch=model->channel_watch=-1;
	model->call_handle=-1;
}
