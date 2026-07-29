/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux compatible TTY character devices
 *
 */

#define TAG "tty"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<termios.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<kernel/tty.h>

typedef struct tty_port{
	device*backend;
	struct termios termios;
	struct winsize winsize;
	spinlock lock;
}tty_port;

static bool initialized=false;

static void tty_port_init(tty_port*port,device*backend){
	memzero(port,sizeof(*port));
	port->backend=backend;
	port->lock=(spinlock)spinlock_initiator;
	port->termios.c_iflag=ICRNL|IXON;
	port->termios.c_oflag=OPOST|ONLCR;
	port->termios.c_cflag=CS8|CREAD|HUPCL|CLOCAL;
	port->termios.c_lflag=ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	port->winsize.ws_row=24;
	port->winsize.ws_col=80;
}

static int tty_open(file*fo,void*data){
	tty_port*port=data;
	if(unlikely(!fo||!port))RET(EINVAL);
	fo->private=port;
	if(unlikely(!port->backend))RET(ENODEV);
	return 0;
}

static int tty_read(file*fo,void*buff,size_t len,size_t*reads){
	int r;
	size_t done=0;
	uint8_t*dst=buff;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	if(unlikely(!fo||!buff||!reads||!port||!port->backend))RET(EINVAL);
	*reads=0;
	while(done<len){
		r=serial_call_getc(port->backend,nonblock||done>0,&dst[done]);
		if(r>0){
			done++;
			continue;
		}
		if(r<0&&done==0)RET(-r);
		break;
	}
	*reads=done;
	return 0;
}

static int tty_write(file*fo,const void*buff,size_t len,size_t*writes){
	int r;
	size_t done=0;
	const uint8_t*src=buff;
	tcflag_t oflag;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	if(unlikely(!fo||!buff||!writes||!port||!port->backend))RET(EINVAL);
	*writes=0;
	spinlock_lock(&port->lock);
	oflag=port->termios.c_oflag;
	spinlock_unlock(&port->lock);
	while(done<len){
		if(src[done]=='\n'&&(oflag&OPOST)&&(oflag&ONLCR)){
			r=serial_call_putc(port->backend,nonblock,'\r');
			if(r<=0){
				if(done==0&&r<0)RET(-r);
				break;
			}
		}
		r=serial_call_putc(port->backend,nonblock,src[done]);
		if(r<=0){
			if(done==0&&r<0)RET(-r);
			break;
		}
		done++;
	}
	*writes=done;
	return 0;
}

static int tty_ioctl(file*fo,uint64_t action,uint64_t value){
	tty_port*port=fo?fo->private:NULL;
	if(unlikely(!port||!value))RET(EINVAL);
	spinlock_lock(&port->lock);
	switch(action){
		case TCGETS:
			memcpy((void*)(uintptr_t)value,&port->termios,sizeof(port->termios));
			break;
		case TCSETS:case TCSETSW:case TCSETSF:
			memcpy(&port->termios,(const void*)(uintptr_t)value,sizeof(port->termios));
			break;
		case TIOCGWINSZ:
			memcpy((void*)(uintptr_t)value,&port->winsize,sizeof(port->winsize));
			break;
		default:
			spinlock_unlock(&port->lock);
			RET(ENOTTY);
	}
	spinlock_unlock(&port->lock);
	return 0;
}

static int tty_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int tty_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int tty_get_size(file*fo,size_t*size){
	(void)fo;
	if(unlikely(!size))RET(EINVAL);
	*size=0;
	return 0;
}

static const file_operations tty_ops={
	.open=tty_open,
	.read=tty_read,
	.write=tty_write,
	.ioctl=tty_ioctl,
	.set_pos=tty_set_pos,
	.get_pos=tty_get_pos,
	.get_size=tty_get_size,
};

static bool serial_output(device*dev){
	serial_driver*drv;
	if(!dev||!dev->driver||dev->status!=DEVICE_STARTED)return false;
	if(dev->driver->type!=DRIVER_SERIAL)return false;
	drv=(serial_driver*)dev->driver;
	return drv->putc||drv->write;
}

static int tty_register(const char*name,unsigned major_no,unsigned minor_no,device*backend){
	int r;
	tty_port*port;
	mode_t mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP;
	if(unlikely(!(port=zalloc(sizeof(*port)))))RET(ENOMEM);
	tty_port_init(port,backend);
	r=devfs_register(
		name,FILE_CHAR,makedev(major_no,minor_no),mode,
		&tty_ops,port
	);
	if(unlikely(r!=0))free(port);
	return r;
}

int tty_init(void){
	int r;
	unsigned ns=0,ama=0,i;
	char name[32];
	list_ext*l;
	device*first=NULL,*physical=NULL,*screen=NULL,*virtual_backend,*console;
	if(initialized)return 0;
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!serial_output(dev))continue;
		if(!first)first=dev;
		if(!strcmp(dev->driver->id,"screen-vconsole")){
			if(!screen)screen=dev;
			continue;
		}
		if(!physical&&dev->features.console)physical=dev;
		if(!strcmp(dev->driver->id,"ns16550")){
			snprintf(name,sizeof(name),"ttyS%u",ns);
			if(unlikely((r=tty_register(name,4,64+ns,dev))!=0))RET(r);
			ns++;
		}else if(!strcmp(dev->driver->id,"arm-pl01x")){
			snprintf(name,sizeof(name),"ttyAMA%u",ama);
			if(unlikely((r=tty_register(name,204,64+ama,dev))!=0))RET(r);
			ama++;
		}
	}while((l=list_next_ext(l)));
	console=physical?:first;
	/* Keep the conventional first node visible even without that UART class. */
	if(ns==0&&unlikely((r=tty_register("ttyS0",4,64,console))!=0))RET(r);
	if(ama==0&&unlikely((r=tty_register("ttyAMA0",204,64,console))!=0))RET(r);
	virtual_backend=screen?:console;
	for(i=1;i<=7;i++){
		snprintf(name,sizeof(name),"tty%u",i);
		if(unlikely((r=tty_register(name,4,i,virtual_backend))!=0))RET(r);
	}
	if(unlikely((r=tty_register("console",5,1,console?:virtual_backend))!=0))RET(r);
	initialized=true;
	log_info(
		"registered %u ttyS, %u ttyAMA and 7 virtual consoles",
		ns?:1,ama?:1
	);
	return 0;
}
