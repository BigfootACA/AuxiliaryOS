// SPDX-License-Identifier: LGPL-3.0-or-later
#include<aux/usb-still-image.h>
#include<errno.h>
#include<ipcbus.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<unistd.h>
#include"mtp.h"

typedef struct mtp_link{
	int bus;
	int64_t generation;
	ipcbus_writer writer;
	ipcbus_result rx,tx;
}mtp_link;

static int send_bulk(void*context,const void*data,size_t size,bool last){
	mtp_link*link=context;
	ipcbus_result*result=&link->tx;
	ipcbus_writer*w=&link->writer;
	int r;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,link->generation);
	ipcbus_write_key(w,"data");ipcbus_write_blob(w,data,size);
	ipcbus_write_key(w,"last");ipcbus_write_bool(w,last);
	ipcbus_write_map_end(w);
	result->timeout_ms=-1;
	r=ipcbus_call_method_writer(link->bus,USB_STILL_IMAGE_PATH,"Send",w,result);
	ipcbus_writer_fini(w);
	if(r<0)return errno;
	r=-result->status;
	ipcbus_result_release(link->bus,result);
	return r;
}

static int receive(mtp_link*link,mtp_session*session){
	ipcbus_result*result=&link->rx;
	ipcbus_writer*w=&link->writer;
	int64_t generation;
	bool active,mtp;
	const void*data;
	size_t size;
	int r;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,link->generation);
	ipcbus_write_map_end(w);
	result->timeout_ms=-1;
	r=ipcbus_call_method_writer(link->bus,USB_STILL_IMAGE_PATH,"Receive",w,result);
	ipcbus_writer_fini(w);
	if(r<0)return errno;
	r=-result->status;
	if(r)goto out;
	if(!ipcbus_view_int(ipcbus_view_get(result->value,"generation"),&generation)||generation<=0||
	   !ipcbus_view_bool(ipcbus_view_get(result->value,"active"),&active)||
	   !ipcbus_view_bool(ipcbus_view_get(result->value,"mtp"),&mtp)||
	   !(data=ipcbus_view_blob(ipcbus_view_get(result->value,"data"),&size))){
		r=EPROTO;
		goto out;
	}
	if(link->generation!=generation){
		mtp_close(session);
		link->generation=generation;
		session->mtp=mtp;
	}
	if(active&&size)r=mtp_command(session,data,size,send_bulk,link);
out:
	ipcbus_result_release(link->bus,result);
	return r;
}

static void report_ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	if(!text)return;
	long fd=strtol(text,&end,10);
	if(!*end&&fd>=3&&fd<=INT_MAX){
		(void)write(fd,"OK\n",3);
		close(fd);
	}
}

int main(void){
	static mtp_session session={.directory="/var/lib/mtp"};
	static mtp_link link;
	int r;
	link.bus=ipcbus_create();
	if(link.bus<0){perror("mtpd: ipcbus");return 1;}
	while(true){
		r=receive(&link,&session);
		if(!r&&link.generation){report_ready();break;}
		if(r!=EINTR&&r!=ETIMEDOUT)goto out;
	}
	while(true){
		r=receive(&link,&session);
		if(!r||r==EINTR||r==ETIMEDOUT)continue;
		mtp_close(&session);
		if(r==ESHUTDOWN||r==ECONNRESET||r==ECANCELED)continue;
		if(r==EAGAIN||r==EPIPE||r==EIO){usleep(100000);continue;}
		break;
	}
out:
	ipcbus_destroy(link.bus);
	errno=r;
	perror("mtpd: USB transport");
	return 1;
}
