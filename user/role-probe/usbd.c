/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>

#define USBD_STORAGE "/kernel/usb/storage"

static uint64_t monotonic_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static int usbd_call(int fd,const char *path,const char *method,ipcbus_value *arg)
{
	ipcbus_result reply={0};
	if(!arg)return ENOMEM;
	int r=ipcbus_call_method(fd,path,method,arg,&reply)<0?errno:
		reply.status<0?-reply.status:0;
	ipcbus_result_release(fd,&reply);
	ipcbus_value_free(arg);
	return r;
}

static int read_composition(int fd,char *selection,size_t capacity)
{
	ipcbus_result reply={0};
	int r=ipcbus_read_property(fd,USBD_STORAGE,"Composition",&reply)<0?errno:
		reply.status<0?-reply.status:0;
	size_t length;
	const char *value=r?NULL:ipcbus_view_string(reply.value,&length);
	if(!r){
		if(!value||length>=capacity)r=EPROTO;
		else memcpy(selection,value,length+1);
	}
	ipcbus_result_release(fd,&reply);
	return r;
}

static int wait_composition(int fd,const char *expected)
{
	char current[2048];
	uint64_t deadline=monotonic_ms()+5000;
	do{
		int r=read_composition(fd,current,sizeof(current));
		if(r)return r;
		if(!strcmp(current,expected))return 0;
		usleep(25000);
	}while(monotonic_ms()<deadline);
	return ETIMEDOUT;
}

static int usbd_proxy_test(int fd,const char *method,const char *key,int64_t value,
		const char *path)
{
	ipcbus_value *arg=ipcbus_value_map();
	int backing=-1,r;
	if(!arg)return ENOMEM;
	if(path&&(backing=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC))<0){
		r=errno;
		ipcbus_value_free(arg);
		return r;
	}
	if(ipcbus_value_set(arg,key,ipcbus_value_int(value))<0||
	   (path&&ipcbus_value_set(arg,"file",ipcbus_value_fd(backing))<0)){
		ipcbus_value_free(arg);
		r=ENOMEM;
	}else r=usbd_call(fd,"/system/usb/storage",method,arg);
	if(backing>=0)close(backing);
	return r;
}

static int read_gadget_state(int fd)
{
	ipcbus_result reply={0};
	int r=ipcbus_call_method(fd,"/system/usb","State",NULL,&reply)<0?errno:
		reply.status<0?-reply.status:0;
	if(!r&&(!ipcbus_view_string(ipcbus_view_get(reply.value,"speed"),NULL)||
	   !ipcbus_view_string(ipcbus_view_get(ipcbus_view_get(reply.value,"functions"),"adb"),NULL)))r=EPROTO;
	ipcbus_result_release(fd,&reply);
	return r;
}

int role_probe_usbd(const char *result,const char *backing)
{
	int state_error=-1,test_error=-1;
	char original[2048],line[128];
	int open_error=0,set_error=0,read_error=0,restore_error=0;
	int add_error=-1,eject_error=-1,remove_error=-1,confirm_error=-1;
	int fd=ipcbus_create(),out,n;
	if(fd<0)open_error=errno;
	else{
		open_error=read_composition(fd,original,sizeof(original));
		if(!open_error){
			const char *alternate=strcmp(original,"adb,cdc-ncm")?"adb,cdc-ncm":"adb";
			set_error=usbd_call(fd,"/system/usb","SetComposition",
				ipcbus_value_string(alternate));
			if(!set_error){
				read_error=wait_composition(fd,alternate);
				restore_error=usbd_call(fd,"/system/usb","SetComposition",
					ipcbus_value_string(original));
				if(!restore_error)restore_error=wait_composition(fd,original);
			}
		}
		add_error=usbd_proxy_test(fd,"AddLun","lun",15,backing);
		if(!add_error){
			eject_error=usbd_proxy_test(fd,"Eject","lun",15,NULL);
			remove_error=usbd_proxy_test(fd,"RemoveLun","lun",15,NULL);
		}
		confirm_error=usbd_proxy_test(fd,"ConfirmComposition","generation",
			INT64_MAX,NULL);
		state_error=read_gadget_state(fd);
		test_error=usbd_proxy_test(fd,"TestComposition","seconds",0,NULL);
		ipcbus_destroy(fd);
	}
	out=open(result,O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
	if(out<0)return 1;
	n=snprintf(line,sizeof(line),"%d %d %d %d %d %d %d %d %d %d\n",open_error,
		set_error,read_error,restore_error,add_error,eject_error,remove_error,
		confirm_error,state_error,test_error);
	int r=write(out,line,n)==n?0:1;
	close(out);
	return r;
}
