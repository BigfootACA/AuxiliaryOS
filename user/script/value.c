/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>

ipcbus_value*script_tree_at(const ipcbus_value*v,size_t i){
	const char*key=ipcbus_value_key_at(v,i);
	return key?ipcbus_value_get(v,key):ipcbus_value_at(v,i);
}

static void close_descriptors(const ipcbus_value*v){
	ipcbus_type t=ipcbus_value_type(v);
	ipcbus_shm_ref shm;
	if(t==IPCBUS_TYPE_FD)close(ipcbus_value_as_fd(v));
	else if(t==IPCBUS_TYPE_SHM){ ipcbus_value_as_shm(v,&shm);close(shm.fd); }
	else if(t==IPCBUS_TYPE_ARRAY||t==IPCBUS_TYPE_MAP)
		for(size_t i=0;i<ipcbus_value_count(v);i++)close_descriptors(script_tree_at(v,i));
}

void script_tree_free(ipcbus_value*v){ close_descriptors(v);ipcbus_value_free(v); }

static int descriptors(const ipcbus_value*v,int*fds,size_t*n){
	ipcbus_type t=ipcbus_value_type(v);
	if(t==IPCBUS_TYPE_FD||t==IPCBUS_TYPE_SHM){
		if(*n==IPCBUS_MAX_FDS)return -1;
		if(t==IPCBUS_TYPE_FD)fds[(*n)++]=ipcbus_value_as_fd(v);
		else{ ipcbus_shm_ref ref;ipcbus_value_as_shm(v,&ref);fds[(*n)++]=ref.fd; }
	}else if(t==IPCBUS_TYPE_ARRAY||t==IPCBUS_TYPE_MAP)
		for(size_t i=0;i<ipcbus_value_count(v);i++)
			if(descriptors(script_tree_at(v,i),fds,n)<0)return -1;
	return 0;
}

static int insert(ipcbus_value*v,const char*key,ipcbus_value*item){
	int fds[IPCBUS_MAX_FDS],old[IPCBUS_MAX_FDS],error;
	size_t count=0,old_count=0;
	if(!item){ errno=ENOMEM;return -1; }
	if(descriptors(item,fds,&count)<0){ script_tree_free(item);errno=EMSGSIZE;return -1; }
	if(key){
		if(descriptors(ipcbus_value_get(v,key),old,&old_count)<0){
			script_tree_free(item);errno=EMSGSIZE;return -1;
		}
		error=ipcbus_value_set(v,key,item);
	}else error=ipcbus_value_append(v,item);
	if(!error){ for(size_t i=0;i<old_count;i++)close(old[i]);return 0; }
	for(size_t i=0;i<count;i++)close(fds[i]);
	errno=error;
	return -1;
}
int script_tree_append(ipcbus_value*v,ipcbus_value*item){ return insert(v,NULL,item); }
int script_tree_set(ipcbus_value*v,const char*key,ipcbus_value*item){ return insert(v,key,item); }

static ipcbus_value*clone(const ipcbus_value*v,unsigned depth){
	ipcbus_type t=ipcbus_value_type(v);
	ipcbus_value*r=NULL;
	int64_t n;
	double d;
	bool b;
	size_t len;
	const void*p;
	if(depth>SCRIPT_DEPTH){ errno=EOVERFLOW;return NULL; }
	switch(t){
		case IPCBUS_TYPE_NULL:return ipcbus_value_null();
		case IPCBUS_TYPE_BOOL:ipcbus_value_as_bool(v,&b);return ipcbus_value_bool(b);
		case IPCBUS_TYPE_INTEGER:ipcbus_value_as_int(v,&n);return ipcbus_value_int(n);
		case IPCBUS_TYPE_NUMBER:ipcbus_value_as_number(v,&d);return ipcbus_value_number(d);
		case IPCBUS_TYPE_STRING:p=ipcbus_value_as_string(v,&len);return ipcbus_value_stringn(p,len);
		case IPCBUS_TYPE_BLOB:p=ipcbus_value_as_blob(v,&len);return ipcbus_value_blob(p,len);
		case IPCBUS_TYPE_FD:case IPCBUS_TYPE_SHM:{
			ipcbus_shm_ref ref;
			int source;
			if(t==IPCBUS_TYPE_FD)source=ipcbus_value_as_fd(v);
			else{ ipcbus_value_as_shm(v,&ref);source=ref.fd; }
			int fd=fcntl(source,F_DUPFD_CLOEXEC,0);
			if(fd<0)return NULL;
			r=t==IPCBUS_TYPE_FD?ipcbus_value_fd(fd):ipcbus_value_shm(fd,ref.offset,ref.size,ref.writable);
			if(!r)close(fd);
			return r;
		}
		case IPCBUS_TYPE_MAP:case IPCBUS_TYPE_ARRAY:
			if(!(r=t==IPCBUS_TYPE_MAP?ipcbus_value_map():ipcbus_value_array()))return NULL;
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				ipcbus_value*item=clone(script_tree_at(v,i),depth+1);
				if(!item)goto fail;
				int rc=t==IPCBUS_TYPE_MAP?script_tree_set(r,ipcbus_value_key_at(v,i),item):script_tree_append(r,item);
				if(rc<0)goto fail;
			}
			return r;
		default:errno=ENOTSUP;return NULL;
	}
fail:
	script_tree_free(r);
	return NULL;
}

ipcbus_value*script_tree_clone(const ipcbus_value*v){ return clone(v,0); }

ipcbus_value*script_tree_import(ipcbus_view view){
	ipcbus_value*borrowed=ipcbus_value_from_view(view);
	if(!borrowed)return NULL;
	ipcbus_value*owned=clone(borrowed,0);
	ipcbus_value_free(borrowed);
	return owned;
}
