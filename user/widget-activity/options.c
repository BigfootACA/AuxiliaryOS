/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"widget.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static bool fields(ipcbus_view map,const char*allowed){
	if(ipcbus_view_type(map)!=IPCBUS_TYPE_MAP)return false;
	for(size_t i=0;i<ipcbus_view_count(map);i++){
		size_t length;
		const char*key=ipcbus_view_key_at(map,i,&length),*p=allowed;
		while(*p){
			size_t n=strcspn(p," ");
			if(n==length&&!memcmp(p,key,n))break;
			p+=n;if(*p)p++;
		}
		if(!*p)return false;
	}
	return true;
}

static bool string(ipcbus_view map,const char*key,char*out,size_t size,const char*fallback){
	ipcbus_view v=ipcbus_view_get(map,key);
	size_t len;
	const char*p=ipcbus_view_string(v,&len);
	if(!v.at&&fallback){p=fallback;len=strlen(p);}
	if(!p||len>=size||memchr(p,0,len))return false;
	memcpy(out,p,len);out[len]=0;
	return true;
}

static int files(widget_request*r,ipcbus_view map){
	ipcbus_view array=ipcbus_view_get(map,"files"),v=ipcbus_view_get(map,"multiple");
	char mode[8];
	if(!string(map,"mode",mode,sizeof(mode),"open")||
		(strcmp(mode,"open")&&strcmp(mode,"save")&&strcmp(mode,"folder"))||
		(v.at&&!ipcbus_view_bool(v,&r->multiple))||
		(r->multiple&&strcmp(mode,"open")))return -EINVAL;
	if(ipcbus_view_type(array)!=IPCBUS_TYPE_ARRAY||!ipcbus_view_count(array)||
		ipcbus_view_count(array)>GUI_WIDGET_CHOICES_MAX)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(array);i++){
		widget_option*opt=&r->options[i];
		ipcbus_view entry=ipcbus_view_at(array,i),handle=ipcbus_view_get(entry,"fd");
		int fd=ipcbus_view_fd(handle),flags;
		struct stat st;
		if(!fields(entry,"displayName fd")||
			!string(entry,"displayName",opt->label,sizeof(opt->label),NULL)||
			!opt->label[0]||strchr(opt->label,'/')||fd<0)return -EINVAL;
		if(fstat(fd,&st)<0||(flags=fcntl(fd,F_GETFL))<0)return -errno;
		if(flags&O_PATH)return -EACCES;
		if(!strcmp(mode,"folder")?!S_ISDIR(st.st_mode):!S_ISREG(st.st_mode))return -EINVAL;
		if(!strcmp(mode,"save")?(flags&O_ACCMODE)==O_RDONLY:
			(flags&O_ACCMODE)==O_WRONLY)return -EACCES;
		if((opt->fd=ipcbus_view_take_fd(handle))<0)return -EINVAL;
		r->count++;
	}
	return 0;
}

int widget_read(widget_request*r,gui_widget_kind kind,ipcbus_view map){
	ipcbus_view v=ipcbus_view_get(map,"timeout");
	int64_t timeout=60000;
	const char*allowed=kind==GUI_WIDGET_FILE?"request title timeout files mode multiple":
		kind==GUI_WIDGET_INPUT?"request title timeout message initialText acceptLabel cancelLabel":
		"request title timeout message choices cancelLabel";
	if(!fields(map,allowed)||!string(map,"title",r->title,sizeof(r->title),NULL)||
		!r->title[0]||!ipcbus_view_int(ipcbus_view_get(map,"request"),&r->id)||r->id<1||
		(v.at&&!ipcbus_view_int(v,&timeout))||timeout<1||timeout>GUI_WIDGET_TIMEOUT_MAX)
		return -EINVAL;
	r->deadline=widget_now()+(uint64_t)timeout;
	if(!string(map,"cancelLabel",r->cancel,sizeof(r->cancel),"Cancel")||
		!string(map,"acceptLabel",r->accept,sizeof(r->accept),"OK")||
		!string(map,"message",r->message,sizeof(r->message),""))return -EINVAL;
	if(kind==GUI_WIDGET_FILE)return files(r,map);
	if(kind==GUI_WIDGET_INPUT)
		return r->accept[0]&&r->cancel[0]&&
			string(map,"initialText",r->initial,sizeof(r->initial),"")&&
			!strpbrk(r->initial,"\r\n")?0:-EINVAL;
	v=ipcbus_view_get(map,"choices");
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(v)>GUI_WIDGET_CHOICES_MAX||
		(!ipcbus_view_count(v)&&!r->cancel[0]))return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(v);i++){
		widget_option*opt=&r->options[i];
		ipcbus_view entry=ipcbus_view_at(v,i);
		if(!fields(entry,"id label")||!string(entry,"id",opt->id,sizeof(opt->id),NULL)||
			!string(entry,"label",opt->label,sizeof(opt->label),NULL)||
			!opt->id[0]||!opt->label[0])return -EINVAL;
		for(size_t j=0;j<i;j++)if(!strcmp(opt->id,r->options[j].id))return -EINVAL;
		opt->fd=-1;r->count++;
	}
	return 0;
}

void widget_free(widget_request*r){
	for(size_t i=0;i<r->count;i++)if(r->options[i].fd>=0)close(r->options[i].fd);
	free(r);
}
