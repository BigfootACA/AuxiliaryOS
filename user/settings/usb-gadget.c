/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"usb-gadget.h"
#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define GADGET "/system/usb"
#define STORAGE GADGET "/storage"
#define GADGET_LUN_COUNT 16

static void changed(int bus,int sub,const ipcbus_message*msg,void*opaque){
	settings_gadget*g=opaque;
	(void)bus;(void)sub;(void)msg;
	g->dirty=true;
	gui_window_interrupt();
}

void settings_gadget_close(settings_gadget*g){
	if(g->bus>=0)ipcbus_destroy(g->bus);
	for(unsigned i=0;i<GADGET_PROPERTIES;i++)free(g->properties[i].data);
	*g=(settings_gadget){.bus=-1,.subscription=-1};
}

ipcbus_view settings_gadget_property(settings_gadget*g,enum gadget_property i){
	return (ipcbus_view){.at=g->properties[i].data};
}

bool settings_gadget_refresh(settings_gadget*g){
	static const struct{const char*path,*name;}sources[GADGET_PROPERTIES]={
		[GADGET_LINK]={GADGET,"State"},
		[GADGET_COMPOSITION]={GADGET,"Functions"},
		[GADGET_SWITCH]={STORAGE,"Switch"},
		[GADGET_LUNS]={STORAGE,"Luns"},
	};
	bool redraw=false;
	if(g->bus<0){
		if((g->bus=ipcbus_create())<0)return false;
		g->dirty=true;
	}
	if(g->subscription<0&&(g->subscription=ipcbus_subscribe(g->bus,STORAGE,"Changed",changed,g))>=0)
		g->dirty=true;
	(void)ipcbus_poll(g->bus,0);
	if(!g->dirty)return false;
	g->dirty=false;
	for(unsigned i=0;i<GADGET_PROPERTIES;i++){
		ipcbus_result result={.timeout_ms=1000};
		int r=ipcbus_call_method(g->bus,sources[i].path,sources[i].name,NULL,&result);
		size_t len=r>=0&&result.status>=0?ipcbus_view_size(result.value):0;
		if(len!=g->properties[i].length||(len&&memcmp(g->properties[i].data,result.value.at,len))){
			uint8_t*copy=len?malloc(len):NULL;
			if(copy)memcpy(copy,result.value.at,len);
			free(g->properties[i].data);
			g->properties[i].data=copy;g->properties[i].length=copy?len:0;
			redraw=true;
		}
		if(r>=0)ipcbus_result_release(g->bus,&result);
	}
	return redraw;
}

int settings_gadget_image(int fd,bool read_only){
	struct stat st;
	int flags;
	if(fstat(fd,&st)<0)return -1;
	if(!S_ISREG(st.st_mode)){errno=EINVAL;return -1;}
	if((flags=fcntl(fd,F_GETFL))<0)return -1;
	if((flags&O_PATH)||(flags&O_ACCMODE)==O_WRONLY||
	   (!read_only&&((flags&O_ACCMODE)!=O_RDWR||(flags&O_APPEND)))){
		errno=EACCES;return -1;
	}
	return 0;
}

int settings_gadget_open(const char*path,int chosen,bool read_only){
	struct stat want,got;
	int fd,error;
	if(!path||!path[0]){errno=EINVAL;return -1;}
	if(fstat(chosen,&want)<0)return -1;
	if(!S_ISREG(want.st_mode)){errno=EINVAL;return -1;}
	/* An application without access to the path got its name alone. */
	if(path[0]!='/'){
		if(settings_gadget_image(chosen,read_only)<0)return -1;
		return fcntl(chosen,F_DUPFD_CLOEXEC,3);
	}
	fd=open(path,(read_only?O_RDONLY:O_RDWR)|O_NOFOLLOW|O_NONBLOCK|O_NOCTTY|O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,&got)<0)error=errno;
	else if(got.st_dev!=want.st_dev||got.st_ino!=want.st_ino)error=ESTALE;
	else if(settings_gadget_image(fd,read_only)<0)error=errno;
	else return fd;
	close(fd);
	errno=error;
	return -1;
}

static int call(settings_gadget*g,const char*name,ipcbus_writer*w,int64_t*generation){
	ipcbus_result result={.timeout_ms=3000};
	ipcbus_write_map_end(w);
	int r=ipcbus_call_method_writer(g->bus,STORAGE,name,w,&result);
	ipcbus_writer_fini(w);
	if(r<0)return -1;
	int error=result.status<0?-result.status:0;
	if(!error&&generation&&(!ipcbus_view_int(result.value,generation)||*generation<1))error=EPROTO;
	ipcbus_result_release(g->bus,&result);
	g->dirty=true;
	if(error){errno=error;return -1;}
	return 0;
}

static void request(ipcbus_writer*w){
	ipcbus_writer_init(w,NULL,0);ipcbus_write_map_begin(w);
}

int settings_gadget_add(settings_gadget*g,int fd,bool read_only,bool removable){
	ipcbus_writer w;
	bool used[GADGET_LUN_COUNT]={0};
	ipcbus_view luns=settings_gadget_property(g,GADGET_LUNS);
	unsigned id=0;
	if(settings_gadget_image(fd,read_only)<0)return -1;
	if(ipcbus_view_type(luns)!=IPCBUS_TYPE_ARRAY){errno=EACCES;return -1;}
	for(size_t i=0;i<ipcbus_view_count(luns);i++){
		int64_t n;
		if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(luns,i),"lun"),&n)||
			n<0||n>=GADGET_LUN_COUNT){errno=EPROTO;return -1;}
		used[n]=true;
	}
	while(id<GADGET_LUN_COUNT&&used[id])id++;
	if(id==GADGET_LUN_COUNT){errno=ENOSPC;return -1;}
	request(&w);
	ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"file");ipcbus_write_fd(&w,fd);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,read_only);
	ipcbus_write_key(&w,"removable");ipcbus_write_bool(&w,removable);
	return call(g,"AddLun",&w,NULL);
}

int settings_gadget_lun(settings_gadget*g,bool eject,unsigned lun){
	ipcbus_writer w;
	request(&w);
	ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,lun);
	return call(g,eject?"Eject":"RemoveLun",&w,NULL);
}

int settings_gadget_test(settings_gadget*g,const char*composition){
	ipcbus_writer w;
	request(&w);
	ipcbus_write_key(&w,"composition");ipcbus_write_string(&w,composition);
	ipcbus_write_key(&w,"seconds");ipcbus_write_int(&w,30);
	return call(g,"TestComposition",&w,&g->trial);
}

bool settings_gadget_can_confirm(settings_gadget*g){
	ipcbus_view s=settings_gadget_property(g,GADGET_SWITCH);
	int64_t generation;
	bool pending,testing;
	return g->trial>0&&ipcbus_view_int(ipcbus_view_get(s,"generation"),&generation)&&
		generation==g->trial&&ipcbus_view_bool(ipcbus_view_get(s,"testing"),&testing)&&testing&&
		ipcbus_view_bool(ipcbus_view_get(s,"pending"),&pending)&&!pending;
}

int settings_gadget_confirm(settings_gadget*g){
	ipcbus_writer w;
	if(!settings_gadget_can_confirm(g)){errno=ESTALE;return -1;}
	request(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,g->trial);
	if(call(g,"ConfirmComposition",&w,NULL)<0)return -1;
	g->trial=0;
	return 0;
}
