/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kconf.h>
#include<kernel/time/timer.h>

struct kconf_watch{
	ipcbus_kconn*conn;
	ipcbus_ksub*sub;
	char*path;
};

static int remaining(uint64_t deadline){
	uint64_t now=timer_read_milliseconds();
	if(deadline==UINT64_MAX)return -1;
	return now>=deadline?0:(int)(deadline-now);
}

static int receive(ipcbus_kconn*conn,struct ipcbus_recv_ent*ent,uint64_t deadline){
	size_t count;
	int r=ipcbus_kconn_recv(conn,NULL,0,ent,1,remaining(deadline),&count);
	if(r==EAGAIN)return ETIMEDOUT;
	return r?:count?0:ETIMEDOUT;
}

static void release(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent){
	size_t count;
	if(ent->off!=IPCBUS_OFF_NONE)(void)ipcbus_kconn_recv(conn,&ent->handle,1,NULL,0,0,&count);
}

int kconf_get(const char*path,void*buf,size_t cap,size_t*len,int timeout_ms){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_writer w;
	const void*data;
	size_t size;
	int r,status;
	uint64_t deadline;
	if(!path||!*path||!len||(cap&&!buf)||((uintptr_t)buf&7)||timeout_ms<0)return EINVAL;
	*len=0;
	deadline=timer_read_milliseconds()+(unsigned)timeout_ms;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");
	ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&size)))goto out;
	if((r=ipcbus_kconn_create(0,&conn)))goto out;
	if((r=ipcbus_kconn_subscribe_ex(conn,KCONF_PATH,"Get",IPCBUS_REG_METHOD,0,&sub)))goto out;
	for(;;){
		int wait_ms=remaining(deadline);
		if(!wait_ms){
			r=ETIMEDOUT;
			goto out;
		}
		r=ipcbus_kconn_call(
			conn,KCONF_PATH,"Get",data,size,buf,cap,len,&status,wait_ms
		);
		if(r!=ENOENT){
			if(!r&&status<0)r=status>=-4095?-status:EPROTO;
			break;
		}
		for(;;){
			struct ipcbus_recv_ent ent;
			if(!remaining(deadline)){r=ETIMEDOUT;goto out;}
			if((r=receive(conn,&ent,deadline)))goto out;
			release(conn,&ent);
			if(ent.type==IPCBUS_MSG_UP||ent.type==IPCBUS_MSG_LOST)break;
		}
	}
	out:
	if(r==EMSGSIZE)r=ERANGE;
	if(r==ENOENT){
		*len=0;
		if(cap)memset(buf,0,cap);
	}
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	ipcbus_writer_fini(&w);
	return r;
}

void kconf_unwatch(kconf_watch_t*watch){
	if(!watch)return;
	if(watch->sub)ipcbus_ksub_destroy(watch->sub);
	if(watch->conn)ipcbus_kconn_destroy(watch->conn);
	free(watch->path);
	free(watch);
}

void kconf_watch_cancel(kconf_watch_t*watch){
	if(watch)ipcbus_kconn_shutdown(watch->conn);
}

int kconf_watch_begin(const char*path,kconf_watch_t**out){
	kconf_watch_t*watch;
	int r;
	if(!out||!path||!*path)return EINVAL;
	*out=NULL;
	if(!(watch=calloc(1,sizeof(*watch))))return ENOMEM;
	if(!(watch->path=strdup(path))){r=ENOMEM;goto fail;}
	if((r=ipcbus_kconn_create(0,&watch->conn)))goto fail;
	if((r=ipcbus_kconn_subscribe(watch->conn,KCONF_CHANNEL_PATH,"Changed",0,&watch->sub)))goto fail;
	*out=watch;
	return 0;
	fail:
	kconf_unwatch(watch);
	return r;
}

int kconf_watch(const char*path,int timeout_ms,kconf_watch_t**out){
	kconf_watch_t*watch;
	uint64_t deadline;
	int r;
	if(!out||timeout_ms<0)return EINVAL;
	*out=NULL;
	if((r=kconf_watch_begin(path,&watch)))return r;
	deadline=timer_read_milliseconds()+(unsigned)timeout_ms;
	for(;;){
		struct ipcbus_recv_ent ent;
		if((r=receive(watch->conn,&ent,deadline)))goto fail;
		release(watch->conn,&ent);
		if(ent.type==IPCBUS_MSG_UP)break;
		if(!remaining(deadline)){r=ETIMEDOUT;goto fail;}
	}
	*out=watch;
	return 0;
	fail:
	kconf_unwatch(watch);
	return r;
}

int kconf_wait(kconf_watch_t*watch,void*buf,size_t cap,size_t*len,int timeout_ms){
	uint64_t deadline;
	int r;
	if(!watch||!len||(cap&&!buf)||((uintptr_t)buf&7)||timeout_ms< -1)return EINVAL;
	*len=0;
	deadline=timeout_ms<0?UINT64_MAX:timer_read_milliseconds()+(unsigned)timeout_ms;
	for(;;){
		struct ipcbus_recv_ent ent;
		bool matched=false,deleted=false;
		if((r=receive(watch->conn,&ent,deadline)))return r;
		if(ent.type==IPCBUS_MSG_LOST)r=EOVERFLOW;
		else if(ent.type==IPCBUS_MSG_HANGUP)r=ECONNRESET;
		else if(ent.type==IPCBUS_MSG_UP)matched=true;
		else if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view value=ipcbus_kconn_value(watch->conn,&ent);
			size_t size;
			const char*path=ipcbus_view_string(ipcbus_view_get(value,"path"),&size);
			if(!path||!size||path[0]!='/'||strlen(path)!=size||
				!ipcbus_view_bool(ipcbus_view_get(value,"deleted"),&deleted))r=EPROTO;
			else matched=!strcmp(path,"/")||(!strncmp(path,watch->path,size)&&
				(!watch->path[size]||watch->path[size]=='/'));
		}
		release(watch->conn,&ent);
		if(r)return r;
		if(matched){
			if(deleted){
				if(cap)memset(buf,0,cap);
				return ENOENT;
			}
			{
				int get_timeout=remaining(deadline);
				/* A config service can disappear after UP; keep removal bounded. */
				if(get_timeout<0||get_timeout>1000)get_timeout=1000;
				return kconf_get(watch->path,buf,cap,len,get_timeout);
			}
		}
		if(!remaining(deadline))return ETIMEDOUT;
	}
}
