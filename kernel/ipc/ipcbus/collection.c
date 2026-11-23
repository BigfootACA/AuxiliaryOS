/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-collection"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>

static int collection_write_int(ipcbus_writer*w,int64_t value){
	return ipcbus_write_int(w,value);
}

static size_t collection_count_locked(ipcbus_collection*c){
	size_t n=0;
	for(struct ipcbus_collection_entry*e=c->entries;e;e=e->next)n++;
	return n;
}

static int collection_count_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	ipcbus_collection*c=priv;
	if(c->access_check){
		int r=c->access_check(read);
		if(r)return r;
	}
	mutex_lock_uninterruptible(&c->lock);
	int r=collection_write_int(w,collection_count_locked(c));
	mutex_unlock(&c->lock);
	return r;
}

static int collection_generation_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	ipcbus_collection*c=priv;
	if(c->access_check){
		int r=c->access_check(read);
		if(r)return r;
	}
	mutex_lock_uninterruptible(&c->lock);
	int r=collection_write_int(w,c->generation);
	mutex_unlock(&c->lock);
	return r;
}

static void collection_write_cursor(ipcbus_writer*w,bool present,
	uint64_t generation,const char*path){
	if(!present){ipcbus_write_null(w);return;}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_map_end(w);
}

static int collection_list_page(ipcbus_kcall*call,void*priv){
	ipcbus_collection*c=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view cursor=ipcbus_view_get(request,"cursor");
	ipcbus_view limit_view=ipcbus_view_get(request,"limit");
	struct ipcbus_collection_entry*start=NULL,*row;
	uint64_t want_generation=0;
	const char*want_path=NULL;
	int64_t limit=64;
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint64_t generation;
	int r=0;
	if(c->access_check){
		ipcbus_kread read;
		ipcbus_kcall_read(call,&read);
		if((r=c->access_check(&read)))return -r;
	}
	if(!request.at||ipcbus_view_is_null(request))request=(ipcbus_view){0};
	if(request.at&&ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if(request.at)for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"cursor")&&strcmp(key,"limit")))return -EINVAL;
	}
	if(cursor.at){
		if(ipcbus_view_type(cursor)!=IPCBUS_TYPE_MAP)return -EINVAL;
		int64_t generation_arg;
		if(!ipcbus_view_int(ipcbus_view_get(cursor,"generation"),
		   &generation_arg)||generation_arg<0)return -EINVAL;
		want_generation=(uint64_t)generation_arg;
		if(!(want_path=ipcbus_view_string(ipcbus_view_get(cursor,"path"),
		   NULL)))return -EINVAL;
	}
	if(limit_view.at&&(!ipcbus_view_int(limit_view,&limit)||limit<1||limit>64))
		return -EINVAL;
	mutex_lock_uninterruptible(&c->lock);
	generation=c->generation;
	if(cursor.at&&want_generation!=generation){r=EAGAIN;goto out;}
	if(want_path){
		size_t len_path=strlen(want_path);
		for(start=c->entries;start;start=start->next){
			size_t n=strlen(start->path);
			if(n>len_path||(n==len_path&&!strcmp(start->path,want_path))){
				start=start->next;
				break;
			}
		}
		if(!start&&c->entries){r=EAGAIN;goto out;}
	}else start=c->entries;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"entries");ipcbus_write_array_begin(&w);
	size_t n=0;
	for(row=start;row&&n<(size_t)limit;row=row->next,n++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,row->path);
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,row->instance);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"next");
	collection_write_cursor(&w,row!=NULL,generation,row?row->path:"");
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
out:
	mutex_unlock(&c->lock);
	return r;
}

static int collection_write_name(ipcbus_collection*c,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!c->changed||!name)return 0;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=ipcbus_write_string(&w,name))&&
	   !(r=ipcbus_writer_finish(&w,&data,&len)))
		r=c->access_check?ipcbus_kchannel_send_checked(c->changed,data,len,c->access_check):
			ipcbus_kchannel_send(c->changed,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

int ipcbus_collection_init_checked(ipcbus_collection*c,const char*path,
	uint32_t read_mode,uint32_t method_mode,int(*check)(const ipcbus_kread*read)){
	int r;
	if(!c||!path||strlen(path)>=sizeof(c->path))return EINVAL;
	memset(c,0,sizeof(*c));
	strcpy(c->path,path);
	c->access_check=check;
	mutex_init(&c->lock,"ipcbus-collection");
	c->generation=1;
	if((r=check?ipcbus_kproperty_create_lazy_per_caller(c->path,"Count",0,read_mode,
	   NULL,collection_count_read,c,&c->count):
	   ipcbus_kproperty_create_lazy(c->path,"Count",0,read_mode,
	   NULL,collection_count_read,c,&c->count)))return r;
	if((r=check?ipcbus_kproperty_create_lazy_per_caller(c->path,"Generation",0,read_mode,
	   NULL,collection_generation_read,c,&c->generation_prop):
	   ipcbus_kproperty_create_lazy(c->path,"Generation",0,read_mode,
	   NULL,collection_generation_read,c,&c->generation_prop)))
		goto fail_count;
	if((r=ipcbus_kmethod_create_group(c->path,"ListPage",0,0,method_mode,
	   collection_list_page,c,&c->list_page)))goto fail_generation;
	if((r=ipcbus_kchannel_create_mode(c->path,"Changed",read_mode,&c->changed)))
		goto fail_list;
	c->ready=true;
	return 0;
fail_list:
	ipcbus_kmethod_destroy(c->list_page);c->list_page=NULL;
fail_generation:
	ipcbus_kproperty_destroy(c->generation_prop);c->generation_prop=NULL;
fail_count:
	ipcbus_kproperty_destroy(c->count);c->count=NULL;
	return r;
}

int ipcbus_collection_init_modes(ipcbus_collection*c,const char*path,
	uint32_t read_mode,uint32_t method_mode){
	return ipcbus_collection_init_checked(c,path,read_mode,method_mode,NULL);
}

int ipcbus_collection_init_system(ipcbus_collection*c,const char*path){
	return ipcbus_collection_init_modes(c,path,
		IPCBUS_SYSTEM_ONLY|0444,IPCBUS_SYSTEM_ONLY|0555);
}

int ipcbus_collection_init(ipcbus_collection*c,const char*path){
	return ipcbus_collection_init_modes(c,path,0444,0555);
}

static void collection_bump_locked(ipcbus_collection*c){
	if(++c->generation>INT64_MAX)c->generation=1;
}

int ipcbus_collection_add(ipcbus_collection*c,const char*path,
	uint32_t instance){
	struct ipcbus_collection_entry*e,**at;
	size_t count;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!c||!c->ready||!path||
	   strlen(path)>=sizeof(((struct ipcbus_collection_entry*)0)->path))
		return EINVAL;
	if(!(e=zalloc(sizeof(*e))))return ENOMEM;
	strcpy(e->path,path);
	e->instance=instance;
	mutex_lock_uninterruptible(&c->lock);
	for(at=&c->entries;*at;at=&(*at)->next)
		if(!strcmp((*at)->path,path))break;
	if(*at){e->next=(*at)->next;(*at)->next=e;}
	else e->next=c->entries,c->entries=e;
	collection_bump_locked(c);
	count=collection_count_locked(c);
	mutex_unlock(&c->lock);
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_int(&w,count);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(c->count,data,len);
	ipcbus_writer_fini(&w);
	if(!r)r=collection_write_name(c,"Count");
	if(!r)r=collection_write_name(c,"Generation");
	return r;
}

void ipcbus_collection_remove(ipcbus_collection*c,const char*path){
	struct ipcbus_collection_entry**at,*e;
	size_t count;
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!c||!c->ready||!path)return;
	mutex_lock_uninterruptible(&c->lock);
	for(at=&c->entries;*at;at=&(*at)->next)if(!strcmp((*at)->path,path))break;
	if(!(e=*at)){mutex_unlock(&c->lock);return;}
	*at=e->next;
	collection_bump_locked(c);
	count=collection_count_locked(c);
	mutex_unlock(&c->lock);
	free(e);
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_int(&w,count)&&
	   !ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kproperty_set(c->count,data,len);
	ipcbus_writer_fini(&w);
	(void)collection_write_name(c,"Count");
	(void)collection_write_name(c,"Generation");
}

void ipcbus_collection_changed(ipcbus_collection*c,const char*name){
	if(c&&c->ready)(void)collection_write_name(c,name);
}

void ipcbus_collection_invalidate(ipcbus_collection*c){
	if(!c||!c->ready)return;
	mutex_lock_uninterruptible(&c->lock);
	collection_bump_locked(c);
	mutex_unlock(&c->lock);
	ipcbus_collection_changed(c,"Generation");
}

void ipcbus_collection_destroy(ipcbus_collection*c){
	struct ipcbus_collection_entry*e,*next;
	if(!c)return;
	c->ready=false;
	if(c->list_page)ipcbus_kmethod_destroy(c->list_page);
	if(c->count)ipcbus_kproperty_destroy(c->count);
	if(c->generation_prop)ipcbus_kproperty_destroy(c->generation_prop);
	if(c->changed)ipcbus_kchannel_destroy(c->changed);
	for(e=c->entries;e;e=next){next=e->next;free(e);}
	memset(c,0,sizeof(*c));
}
