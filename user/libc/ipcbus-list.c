/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<ipcbus.h>

int ipcbus_list_page_ex(int bus,const char*prefix,ipcbus_list_cursor*cursor,ipcbus_result*res,ipcbus_view*unavailable){
	ipcbus_writer w;
	uint64_t buffer[128];
	if(unavailable)*unavailable=(ipcbus_view){0};
	if(!cursor||!res){errno=EINVAL;return -1;}
	if(!prefix)prefix="/";
	if(strnlen(prefix,IPCBUS_PATH_MAX)==IPCBUS_PATH_MAX||
	   strnlen(cursor->path,sizeof(cursor->path))==sizeof(cursor->path)||
	   strnlen(cursor->name,sizeof(cursor->name))==sizeof(cursor->name)){
		errno=EINVAL;return -1;
	}
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,prefix);
	if(cursor->path[0]){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,cursor->path);
		ipcbus_write_key(&w,"name");ipcbus_write_string(&w,cursor->name);
		ipcbus_write_key(&w,"kind");ipcbus_write_int(&w,cursor->kind);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_call_method_writer(bus,"/kernel/ipcbus","ListPage",&w,res);
	ipcbus_writer_fini(&w);
	if(r<0||res->status<0||(res->flags&IPCBUS_MSGF_ERROR))return r;
	ipcbus_view rows=ipcbus_view_get(res->value,"entries"),at=ipcbus_view_get(res->value,"next");
	ipcbus_list_cursor next={0};
	if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(rows)>IPCBUS_LIST_PAGE_MAX||
	   ipcbus_view_count(rows)!=(size_t)res->status||ipcbus_view_size(res->value)>IPCBUS_LIST_PAGE_BYTES)goto invalid;
	if(ipcbus_view_is_null(at))next.done=true;
	else{
		size_t plen,nlen;
		int64_t kind;
		const char*path=ipcbus_view_string(ipcbus_view_get(at,"path"),&plen);
		const char*name=ipcbus_view_string(ipcbus_view_get(at,"name"),&nlen);
		if(!path||!name||!plen||!nlen||plen>=sizeof(next.path)||nlen>=sizeof(next.name)||
		   !ipcbus_view_int(ipcbus_view_get(at,"kind"),&kind)||
		   (kind!=IPCBUS_OBJ_CHANNEL&&kind!=IPCBUS_OBJ_METHOD&&kind!=IPCBUS_OBJ_PROPERTY))goto invalid;
		strlcpy(next.path,path,sizeof(next.path));
		strlcpy(next.name,name,sizeof(next.name));
		next.kind=(unsigned)kind;
		if(cursor->path[0]){
			int cmp=strcmp(next.path,cursor->path);
			if(!cmp)cmp=strcmp(next.name,cursor->name);
			if(cmp<0||(!cmp&&next.kind<=cursor->kind))goto invalid;
		}
	}
	*cursor=next;
	if(unavailable)*unavailable=ipcbus_view_get(res->value,"unavailable");
	res->value=rows;
	return r;
invalid:
	ipcbus_result_release(bus,res);
	errno=EBADMSG;
	return -1;
}

int ipcbus_list_page(int bus,const char*prefix,ipcbus_list_cursor*cursor,ipcbus_result*res){
	return ipcbus_list_page_ex(bus,prefix,cursor,res,NULL);
}
