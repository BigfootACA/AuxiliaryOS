/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Serial backend discovery and TTY device registration.
 */

#define TAG "tty"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/boot.h>
#include<kernel/core/of.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/tty.h>
#include"tty-private.h"

typedef struct tty_class{
	const char*name_prefix;
	unsigned major;
	unsigned minor;
	unsigned next_index;
	unsigned count;
}tty_class;

static bool initialized;
static tty_class classes[16];
static size_t class_count;

bool tty_is_initialized(void){
	return __atomic_load_n(&initialized,__ATOMIC_ACQUIRE);
}

static bool serial_output(device*dev){
	serial_driver*drv;
	if(!dev||!dev->driver||dev->status!=DEVICE_STARTED)return false;
	if(dev->driver->type!=DRIVER_SERIAL)return false;
	if(serdev_controller_attached(dev))return false;
	drv=(serial_driver*)dev->driver;
	return drv->putc||drv->write;
}

static tty_class*tty_find_class(
	tty_class*classes,size_t count,const serial_tty*meta
){
	size_t i;
	for(i=0;i<count;i++)if(
		classes[i].major==meta->major&&
		classes[i].minor==meta->minor&&
		!strcmp(classes[i].name_prefix,meta->name_prefix)
	)return &classes[i];
	return NULL;
}

static int tty_attach_console_logger(device*backend){
	char bootserial[256]={0},earlycon[256]={0};
	int error,node;
	(void)cmdline_get_value(bootserial,sizeof(bootserial),"bootserial");
	(void)cmdline_get_value(earlycon,sizeof(earlycon),"earlycon");
	for(list_ext*entry=list_first_ext(drv_devices);entry;entry=list_next_ext(entry)){
		device*previous=LIST_DATA(entry,device*);
		fdt tree;
		if(previous==backend||!previous->driver||previous->driver->type!=DRIVER_SERIAL||
		   !previous->features.logger)continue;
		tree=of_node_get_fdt(&previous->of);
		if(!previous->features.early&&(!tree||
		   boot_serial_find_console(tree,bootserial,earlycon,&node)||node!=previous->of.node))
			continue;
		error=serial_logger_unregister(previous);
		if(error&&error!=ENOENT)return error;
	}
	return serial_logger_register(backend,LOG_ALL);
}

static int tty_register_backend(
	device*backend,tty_class*classes,size_t*class_count,size_t class_max,
	unsigned*registered,const char*requested,device**selected
){
	int r;
	unsigned i;
	unsigned index;
	char name[32];
	tty_class*class;
	const serial_tty*meta;
	serial_driver*driver=(serial_driver*)backend->driver;
	bool known=false;
	spinlock_lock(&tty_ports_lock);
	for(list*l=list_first(tty_ports);l;l=list_next(l)){
		tty_port*port=container_of(l,tty_port,node);
		if(port->backend==backend){known=true;break;}
	}
	spinlock_unlock(&tty_ports_lock);
	if(known)return 0;
	meta=&driver->tty;
	if(!meta->name_prefix||!meta->name_prefix[0]||meta->count==0)return 0;
	class=tty_find_class(classes,*class_count,meta);
	if(!class){
		if(unlikely(*class_count>=class_max))RET(ENOSPC);
		class=&classes[(*class_count)++];
		class->name_prefix=meta->name_prefix;
		class->major=meta->major;
		class->minor=meta->minor;
		class->next_index=meta->index;
		class->count=0;
	}
	for(i=0;i<meta->count;i++){
		bool existing_console;
		index=class->next_index++;
		snprintf(name,sizeof(name),"%s%u",meta->name_prefix,index);
		existing_console=boot_serial_console_selected(backend);
		if(unlikely((r=tty_register_port(
			name,meta->major,meta->minor+class->count,backend
		))!=0))RET(r);
		class->count++;
		(*registered)++;
		if(!strcmp(name,requested)){
			*selected=backend;
			if(backend->features.logger&&!existing_console&&
			   (r=tty_attach_console_logger(backend))!=0)
				RET(r);
		}
	}
	return 0;
}

void tty_console_requested(char*requested,size_t size){
	char bootserial[256];
	memzero(requested,size);
	if(cmdline_get_value(bootserial,sizeof(bootserial),"bootserial")&&bootserial[0])return;
	if(cmdline_get_value(requested,size,"console")){
		char*options=strchr(requested,',');
		if(options)*options=0;
	}
}

/*
 * console= first, then the early boot console, then the port stdout-path
 * names (as Linux, when no early console was asked for), then any console
 * port, then any serial port.
 */
device*tty_console_choose(device*selected,device*boot,device*stdout_port,device*physical,device*first){
	return selected?:boot?:stdout_port?:physical?:first;
}

/* Whether dev is the port stdout-path (or serial0) names. */
static bool tty_stdout_port(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	int node;
	if(!tree||dev->of.node<0)return false;
	return !boot_serial_find_console(tree,NULL,NULL,&node)&&node==dev->of.node;
}

int tty_populate_backend(device*backend){
	unsigned registered=0;
	device*selected=NULL;
	char requested[64]={0};
	if(!serial_output(backend))return ENODEV;
	tty_console_requested(requested,sizeof(requested));
	return tty_register_backend(backend,classes,&class_count,ARRAYLEN(classes),
		&registered,requested,&selected);
}

int tty_populate(void){
	int r;
	unsigned registered=0;
	list_ext*l;
	device*first=NULL;
	device*physical=NULL;
	device*boot=NULL;
	device*stdout_port=NULL;
	device*console;
	device*selected=NULL;
	char requested[64]={0};
	tty_console_requested(requested,sizeof(requested));
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!serial_output(dev))continue;
		if(!first)first=dev;
		if(!physical&&dev->features.console)physical=dev;
		if(!boot&&dev->features.console&&dev->features.early)boot=dev;
		if(!stdout_port&&dev->features.console&&tty_stdout_port(dev))stdout_port=dev;
		if(unlikely((r=tty_register_backend(
			dev,classes,&class_count,ARRAYLEN(classes),&registered,requested,&selected
		))!=0))RET(r);
	}while((l=list_next_ext(l)));
	if(tty_is_initialized()){
		if(registered)log_info("registered %u additional tty devices",registered);
		return 0;
	}
	console=tty_console_choose(selected,boot,stdout_port,physical,first);
	if(unlikely(!console))RET(ENODEV);
	if(unlikely((r=tty_register_port("console",5,1,console))!=0))RET(r);
	if(unlikely((r=tty_register_port("tty0",4,0,console))!=0))RET(r);
	if(unlikely((r=tty_register_port("tty",5,0,console))!=0))RET(r);
	__atomic_store_n(&initialized,true,__ATOMIC_RELEASE);
	log_info(
		"registered %u tty devices, /dev/console uses %s",
		registered,console->id
	);
	return 0;
}

/*
 * With no early console there may be no serial port yet: the console is
 * then chosen by tty_populate() once the drivers have probed, which still
 * fails without one.
 */
int tty_init(void){
	int r;
	if(tty_is_initialized())return 0;
	r=tty_populate();
	if(r==ENODEV&&!boot_serial_early_requested()){
		log_debug("no serial port yet: the console waits for the driver probe");
		return 0;
	}
	return r;
}
