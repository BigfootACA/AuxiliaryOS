/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"
#include<limits.h>

int ktool_ipcbus_open(void){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	ipcbus_set_timeout(bus,5000);
	return bus;
}

void ktool_ipcbus_close(int bus){
	if(bus>=0)ipcbus_destroy(bus);
}

int ktool_ipcbus_read_int(int bus,const char*path,const char*name,int64_t*value){
	ipcbus_result result={0};
	int r;
	if(!value)return errno=EINVAL,-1;
	if((r=ipcbus_read_property(bus,path,name,&result))<0)return -1;
	if(!ipcbus_view_int(result.value,value))r=-1,errno=EPROTO;
	ipcbus_result_release(bus,&result);
	return r<0?-1:0;
}

char*ktool_ipcbus_read_string(int bus,const char*path,const char*name){
	ipcbus_result result={0};
	const char*value;
	char*copy=NULL;
	size_t length;
	if(ipcbus_read_property(bus,path,name,&result)<0)return NULL;
	if((value=ipcbus_view_string(result.value,&length)))
		copy=strndup(value,length);
	else errno=EPROTO;
	{
		int saved=errno;
		ipcbus_result_release(bus,&result);
		errno=saved;
	}
	return copy;
}

int ktool_ipcbus_write_int(int bus,const char*path,const char*name,int64_t value){
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_int(&writer,value);
	r=ipcbus_write_property_writer(bus,path,name,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

int ktool_ipcbus_write_string(int bus,const char*path,const char*name,const char*value){
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_string(&writer,value);
	r=ipcbus_write_property_writer(bus,path,name,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int compare_paths(const void*a,const void*b){
	return strcmp(*(const char*const*)a,*(const char*const*)b);
}

int ktool_ipcbus_listing_paths(ipcbus_view listing,const char*prefix,char***paths,size_t*count){
	char**list=NULL;
	size_t used=0,capacity=0,length;
	if(!prefix||!paths||!count)return errno=EINVAL,-1;
	*paths=NULL,*count=0;
	length=strlen(prefix);
	for(size_t i=0;i<ipcbus_view_count(listing);i++){
		ipcbus_view entry=ipcbus_view_at(listing,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
		size_t path_len,name_len,dir_len,j;
		char*copy;
		if(!path||!name)continue;
		path_len=strlen(path),name_len=strlen(name);
		if(path_len<=name_len||path[path_len-name_len-1]!='/'||
		   strcmp(path+path_len-name_len,name))continue;
		dir_len=path_len-name_len-1;
		if(dir_len<=length||strncmp(path,prefix,length))continue;
		for(j=0;j<used;j++)if(strlen(list[j])==dir_len&&!memcmp(list[j],path,dir_len))break;
		if(j<used)continue;
		if(used==capacity){
			char**next;
			capacity=capacity?capacity*2:16;
			next=realloc(list,capacity*sizeof(*list));
			if(!next)goto fail;
			list=next;
		}
		copy=strndup(path,dir_len);
		if(!copy)goto fail;
		list[used++]=copy;
	}
	qsort(list,used,sizeof(*list),compare_paths);
	*paths=list,*count=used;
	return 0;
fail:
	{
		int saved=errno;
		ktool_ipcbus_free_paths(list,used);
		errno=saved;
	}
	return -1;
}

/* ListPage rows carry the object path apart from the member name. */
static int merge_page(char***list,size_t*used,ipcbus_view rows,const char*prefix){
	size_t length=strlen(prefix);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(rows,i),"path"),NULL);
		size_t j=0;
		if(!path||strlen(path)<=length||strncmp(path,prefix,length)||path[length]!='/')continue;
		while(j<*used&&strcmp((*list)[j],path))j++;
		if(j<*used)continue;
		char*copy=strdup(path);
		char**next=copy?realloc(*list,(*used+1)*sizeof(**list)):NULL;
		if(!next){free(copy);return -1;}
		*list=next;
		(*list)[(*used)++]=copy;
	}
	return 0;
}

/* Paged like busctl: a single List fails once the subtree outgrows one message. */
int ktool_ipcbus_paths(int bus,const char*prefix,char***paths,size_t*count){
	ipcbus_list_cursor cursor={0};
	char**list=NULL;
	size_t used=0;
	int saved;
	if(!paths||!count)return errno=EINVAL,-1;
	do{
		ipcbus_result result={0};
		if(ipcbus_list_page(bus,prefix,&cursor,&result)<0)goto fail;
		if(result.status<0){
			ipcbus_result_release(bus,&result);
			errno=-result.status;
			goto fail;
		}
		int r=merge_page(&list,&used,result.value,prefix);
		saved=errno;
		ipcbus_result_release(bus,&result);
		if(r<0){errno=saved;goto fail;}
	}while(!cursor.done);
	qsort(list,used,sizeof(*list),compare_paths);
	*paths=list,*count=used;
	return 0;
fail:
	saved=errno;
	ktool_ipcbus_free_paths(list,used);
	errno=saved;
	return -1;
}

void ktool_ipcbus_free_paths(char**paths,size_t count){
	for(size_t i=0;i<count;i++)free(paths[i]);
	free(paths);
}

bool ktool_ipcbus_path_index(const char*path,const char*prefix,unsigned*index){
	char*end;
	unsigned long value;
	if(!path||!prefix||strncmp(path,prefix,strlen(prefix)))return false;
	path+=strlen(prefix);
	if(!*path)return false;
	errno=0;
	value=strtoul(path,&end,10);
	if(errno||end==path||*end||value>UINT_MAX)return false;
	if(index)*index=(unsigned)value;
	return true;
}

char*ktool_ipcbus_hz(char*out,size_t size,int64_t hz){
	double value;
	const char*unit;
	if(hz<0)snprintf(out,size,"unknown");
	else if(hz>=1000000000)value=(double)hz/1000000000.0,unit="GHz";
	else if(hz>=1000000)value=(double)hz/1000000.0,unit="MHz";
	else if(hz>=1000)value=(double)hz/1000.0,unit="kHz";
	else value=(double)hz,unit="Hz";
	if(hz>=0)snprintf(out,size,"%.3g %s",value,unit);
	return out;
}

bool ktool_ipcbus_parse_hz(const char*text,int64_t*out){
	char*end;
	int64_t value,scale=1;
	if(!text||!*text||!out||*text<'0'||*text>'9')return false;
	errno=0;
	value=strtoll(text,&end,10);
	if(errno||end==text||value<0)return false;
	if(!strcasecmp(end,"ghz"))scale=1000000000;
	else if(!strcasecmp(end,"mhz"))scale=1000000;
	else if(!strcasecmp(end,"khz"))scale=1000;
	else if(*end&&strcasecmp(end,"hz"))return false;
	if(value>INT64_MAX/scale)return false;
	*out=value*scale;
	return true;
}
