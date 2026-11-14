/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel early serial device initialize
 *
 */

#define TAG "boot-serial"
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/boot.h>
#include<kernel/core/driver.h>
#include<value.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include <kernel/soc/clock.h>
#include<kernel/core/boot-info.h>
#include<kernel/firmware/acpi-input.h>

static char bootserial[256]={0};
REGISTER_EARLY_CMDLINE(bootserial){
	.key="bootserial=",
	.type=cmd_cb_str,
	.target.ptr=bootserial,
	.val_len=sizeof(bootserial),
};
static char earlycon[256]={0};
REGISTER_EARLY_CMDLINE(earlycon){
	.key="earlycon=",
	.type=cmd_cb_str,
	.target.ptr=earlycon,
	.val_len=sizeof(earlycon),
};
static char ramoops_trace[256];
REGISTER_EARLY_CMDLINE(ramoops_boot_trace){
	.key="ramoops.boot_trace=",
	.type=cmd_cb_str,
	.target.ptr=ramoops_trace,
	.val_len=sizeof(ramoops_trace),
};
struct serial_match{
	struct{
		int off;
	}node;
	struct{
		const char*path;
		size_t len;
	}path;
	struct{
		uint64_t base;
		bool valid;
	}address;
};

static bool match_driver_address(fdt*fdt,int off,int parent_node,uint64_t expected){
	of_node node={.fdt=fdt,.node=off};
	uint64_t base=0;
	if(parent_node>=0&&fdt_get_reg_with_parent(*fdt,off,parent_node,0,&base,NULL)&&base==expected)return true;
	if(of_address_to_resource(&node,0,&base,NULL)==0&&base==expected)return true;
	return fdt_get_reg(*fdt,off,0,&base,NULL)&&base==expected;
}

static bool match_driver(const driver*drv,fdt*fdt,int off,int parent_node,struct serial_match*match){
	char curr[256];
	size_t curr_len;
	if(unlikely(!drv||!fdt||!*fdt||off<0))return false;
	if(drv->type==DRIVER_SERIAL){
		if(!drv->features.logger)return false;
		if(!drv->features.early)return false;
	}else if(drv->type==DRIVER_DISPLAY){
		if(!drv->features.early)return false;
	}else return false;
	if(!match)return true;
	if(match->node.off>=0&&match->node.off==off)return true;
	if(match->address.valid&&match_driver_address(fdt,off,parent_node,match->address.base))return true;
	if(match->path.path){
		if(match->path.len<=0)match->path.len=strlen(match->path.path);
		of_node path_node={.fdt=&fdt_address,.node=off};
		if(of_node_full_name(&path_node,curr,sizeof(curr))<0)return false;
		curr_len=strlen(curr);
		if(match->path.len==curr_len&&memcmp(match->path.path,curr,curr_len)==0)return true;
	}
	return false;
}

static bool cmp_driver(list*l,void*d){
	LIST_DATA_DECLARE(dev,l,device*);
	const driver*drv=d;
	return dev->driver==drv;
}

static device*scan_serial_driver(list_ext**lst,fdt*fdt,int off,int parent_node,struct serial_match*match){
	int r;
	list_ext*l;
	of_node node;
	of_match*of=NULL;
	const driver*drv=NULL;
	device *dev = NULL;
	if(!fdt_is_enabled(*fdt,off))return NULL;
	if(
		(drv=driver_find_by_node(*fdt,off,&of))&&
		match_driver(drv,fdt,off,parent_node,match)
	)goto add;
	if((r=fdt_first_subnode(*fdt,off))>=0)do{
		dev = scan_serial_driver(lst, fdt, r, off, match);
		if (dev)
			return dev;
	}while((r=fdt_next_subnode(*fdt,r))>=0);
	done:
	return NULL;
	add:
	if((l=(list_ext*)list_search_one((list*)*lst,cmp_driver,(void*)drv)))
		return LIST_DATA(l,device*);
	if(unlikely(!(dev=device_create_by_driver(drv))))
		EDONE(log_warn("create device failed: %s",strerr));
	node.fdt=fdt,node.node=off,node.match=of;
	r = device_fill_of_node_physical(dev, &node);
	if (unlikely(r)) {
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
		log_warn("fill of node failed: %s", strerror(r));
		errno = r;
		goto done;
	}
	list_obj_insert_new(lst,dev);
	if((l=list_first_ext(*lst)))*lst=l;
	return dev;
}

static void boot_serial_attach_parent(device*dev){
	device*parent;
	int r;
	of_node node;
	if(!dev||dev->parent)return;
	if(dev->acpi){
		if(device_register(drv_system,dev)!=0)dev_warn(dev,"register device failed: %s",strerr);
		return;
	}
	if(!of_node_is_valid(&dev->of))return;
	if(of_get_parent(&dev->of,&node)){
		if((r=device_register(drv_system,dev))!=0)errno=r;
		return;
	}
	do{
		if((parent=device_find_by_of_node(&node))&&parent->status==DEVICE_STARTED){
			if((r=device_register(parent,dev))==0)return;
			errno=r;
			break;
		}
	}while(!of_get_parent(&node,&node));
	if((r=device_register(drv_system,dev))!=0)errno=r;
}

bool boot_serial_ramoops_path(const char*path){
	const char*name;
	if(!path||!*path)return false;
	name=strrchr(path,'/');
	name=name?name+1:path;
	return strstr(name,"ramoops")!=NULL;
}

static bool boot_serial_ramoops_console(fdt tree,int node){
	const void*prop;
	int length;
	if(!(prop=fdt_getprop(tree,node,"console-size",&length)))
		return false;
	return length==(int)sizeof(fdt32_t)&&fdt32_to_cpu(*(const fdt32_t*)prop);
}

static void scan_ramoops_children(fdt tree,int parent,int*console,int*other){
	int node;
	fdt_for_each_subnode(node,tree,parent){
		if(!fdt_is_enabled(tree,node))continue;
		if(!fdt_node_check_compatible(tree,node,"ramoops")||
		   !fdt_node_check_compatible(tree,node,"qcom,ramoops")){
			if(boot_serial_ramoops_console(tree,node)){
				if(*console<0)*console=node;
			}else if(*other<0)*other=node;
		}
		scan_ramoops_children(tree,node,console,other);
	}
}

int boot_serial_find_ramoops(fdt tree,int root,int*offset){
	int console=-1,other=-1,memory;
	if(!tree||root<0||!offset)return EINVAL;
	*offset=-1;
	if((memory=of_subnode_offset(tree,root,"reserved-memory"))<0)
		return ENOENT;
	scan_ramoops_children(tree,memory,&console,&other);
	if(console>=0)*offset=console;
	else if(other>=0)*offset=other;
	else return ENOENT;
	return 0;
}

static int serial_path_node(fdt tree,const char*selection){
	char path[256];
	const char*resolved;
	if(!tree||!selection||!*selection)return -1;
	if(strlcpy(path,selection,sizeof(path))>=sizeof(path))return -1;
	path[strcspn(path,":,")]=0;
	resolved=path[0]=='/'?path:fdt_get_alias(tree,path);
	return resolved?of_path_offset(tree,resolved):-1;
}

bool boot_serial_ramoops_trace_enabled(void){
	return ramoops_trace[0]!=0;
}

bool boot_serial_ramoops_trace_selected(device*dev){
	return boot_serial_ramoops_trace_enabled()&&dev&&of_node_get_fdt(&dev->of)==fdt_address&&
		dev->of.node==serial_path_node(fdt_address,ramoops_trace);
}

int boot_serial_find_console(fdt tree,const char*selection,const char*early,int*node){
	int chosen,length;
	const char*path;
	if(!tree||!node)return EINVAL;
	*node=-1;
	if(selection&&*selection){
		FOREACH_INITDATA(INITDATA_BOOT_SERIAL_SOURCE,item){
			boot_serial_source source=(boot_serial_source)item.data->value;
			fdt*selected=source?source(selection):NULL;
			if(selected&&*selected!=tree)return ENOENT;
		}
		*node=serial_path_node(tree,selection);
		if(*node<0&&boot_serial_ramoops_path(selection))
			return boot_serial_find_ramoops(tree,0,node);
		return *node<0?ENOENT:0;
	}
	if((chosen=of_path_offset(tree,"/chosen"))>=0&&
	   (path=fdt_stringlist_get(tree,chosen,"stdout-path",0,&length))){
		*node=serial_path_node(tree,path);
		return *node<0?ENOENT:0;
	}
	if(early&&*early){
		char spec[256],*cursor,*end,*next;
		unsigned long long address=0;
		if(strlcpy(spec,early,sizeof(spec))>=sizeof(spec))return EINVAL;
		cursor=strchr(spec,',');
		while(cursor&&*++cursor){
			next=strchr(cursor,',');
			if(next)*next=0;
			errno=0;
			address=strtoull(cursor,&end,0);
			if(!errno&&end!=cursor&&!*end)break;
			cursor=next;
		}
		if(!cursor||!*cursor)return EINVAL;
		int offset=-1;
		while((offset=fdt_next_node(tree,offset,NULL))>=0)
			if(fdt_is_enabled(tree,offset)&&match_driver_address(
				&tree,offset,of_parent_offset(tree,offset),(uint64_t)address)){
				*node=offset;
				return 0;
			}
		return ENOENT;
	}
	*node=serial_path_node(tree,"serial0");
	return *node<0?ENOENT:0;
}

bool boot_serial_console_selected(device*dev){
	char console[256];
	fdt tree;
	int node;
	bool known,selected;
	if(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL||!dev->features.logger)
		return false;
	if(!bootserial[0]&&cmdline_get_value(console,sizeof(console),"console")){
		console[strcspn(console,",")]=0;
		selected=tty_console_backend_selected(console,dev,&known);
		if(known)return selected;
		if((tree=of_node_get_fdt(&dev->of))&&(node=serial_path_node(tree,console))>=0)
			return node==dev->of.node;
	}
	if(dev->features.early)return true;
	if(!(tree=of_node_get_fdt(&dev->of)))return false;
	return !boot_serial_find_console(tree,bootserial,earlycon,&node)&&node==dev->of.node;
}

/*
 * The framebuffers firmware left lit, which the device tree lists under
 * /chosen: each comes up with the boot serial, before any provider it names
 * exists, keeping the firmware's display state until those do, so the boot
 * logo is on screen from the start rather than once the display's clocks
 * and power domains have probed.
 */
static bool do_scan_firmware_displays(list_ext**lst){
	const driver*drv;
	of_match*of=NULL;
	bool found=false;
	int chosen,off;
	if((chosen=of_path_offset(fdt_address,"/chosen"))>=0)fdt_for_each_subnode(off,fdt_address,chosen){
		struct serial_match match={.node.off=off};
		if(!fdt_is_enabled(fdt_address,off))continue;
		if(!(drv=driver_find_by_node(fdt_address,off,&of))||drv->type!=DRIVER_DISPLAY||!drv->features.early)continue;
		if(scan_serial_driver(lst,&fdt_address,chosen,-1,&match))found=true;
	}
	if(found)return true;
	FOREACH_INITDATA(INITDATA_FIRMWARE_DISPLAY,item){
		firmware_display_source source=(firmware_display_source)item.data->value;
		fdt*tree=source?source():NULL;
		if(!tree)continue;
		fdt_for_each_subnode(off,*tree,0){
			struct serial_match match={.node.off=off};
			if(!(drv=driver_find_by_node(*tree,off,&of))||drv->type!=DRIVER_DISPLAY||!drv->features.early)continue;
			if(scan_serial_driver(lst,tree,0,-1,&match))found=true;
		}
	}
	return found;
}

static bool scan_serial_sources(list_ext**lst){
	FOREACH_INITDATA(INITDATA_BOOT_SERIAL_SOURCE,item){
		boot_serial_source source=(boot_serial_source)item.data->value;
		fdt*tree=source?source(bootserial):NULL;
		if(tree)return scan_serial_driver(lst,tree,0,-1,NULL)!=NULL;
	}
	return false;
}

/*
 * As Linux: a UART is an early console only when the command line asks for
 * one (bootserial=, or earlycon with or without a value; console= naming a
 * node is handled above); a bare stdout-path or console= naming a tty is
 * not enough. The early console writes its registers before
 * any driver turns on its clocks and interconnect votes, which holds only if
 * the bootloader left it running: after a kexec the previous OS may have
 * shut it down, and the first access hangs or resets the SoC. Without one,
 * the port becomes the console once its driver has probed.
 */
bool boot_serial_early_requested(void){
	char value[256];
	if(cmdline_get_value(value,sizeof(value),"bootserial")&&value[0])return true;
	return cmdline_lookup("earlycon")>=0;
}

static bool do_scan_serial(list_ext**lst){
	struct serial_match match={.node.off=-1};
	char console[256];
	int root,error;
	if(boot_info.source==BOOT_SOURCE_ACPI){
		device*dev=acpi_serial_device();
		if(!dev)return false;
		list_obj_insert_new(lst,dev);
		if((*lst=list_first_ext(*lst)))return true;
	}
	if(scan_serial_sources(lst))return true;
	if(unlikely((root=of_path_offset(fdt_address,"/"))<0))return false;
	if(!bootserial[0]&&cmdline_get_value(console,sizeof(console),"console")){
		match.node.off=serial_path_node(fdt_address,console);
	}
	if(match.node.off<0){
		if(!boot_serial_early_requested())return false;
		error=boot_serial_find_console(fdt_address,bootserial,earlycon,&match.node.off);
		if(error)return false;
	}
	return scan_serial_driver(lst,&fdt_address,root,-1,&match)!=NULL;
}

void boot_serial_report_probe_failure(device*dev,int error){
	const driver*driver=dev?dev->driver:NULL;
	bool absent=error==ENODEV&&driver&&!strcmp(driver->id,"ramoops");
	if(error==EPROBE_DEFER||absent)
		log_debug("probe of %s (%s) %s",dev?dev->id:"unknown",
			driver?driver->id:"unknown",absent?"found no hardware":"deferred");
	else
		log_warn("probe of %s (%s) failed: %s",dev?dev->id:"unknown",
			driver?driver->id:"unknown",strerror(error));
}

static bool boot_serial_start_device(device*d){
	int r;
	if(unlikely(!d||!d->driver))return false;
	d->features.early=true;
	boot_serial_attach_parent(d);
	if(!d->parent){
		r=errno?:ENODEV;
		log_warn("register device %s failed: %s",d->id,strerror(r));
		return false;
	}
	// one that fails, a serial port or a firmware display, leaves the others to come up
	if(unlikely((r=driver_call_probe(d))!=0)){
		boot_serial_report_probe_failure(d,r);
		return false;
	}
	if(d->driver->type==DRIVER_SERIAL){
		if(!d->driver->features.early)return false;
		if(!d->driver->features.logger)return false;
		(void)serial_print(d,"\r\n");
		if(likely(serial_logger_register(d,LOG_ALL)==0)){
			arch_boot_serial_handoff();
			r = clk_boot_handoff_register(d);
			if (r) {
				(void)serial_logger_unregister(d);
				log_warn("boot clock handoff registration failed: %s",
					 strerror(r));
				return false;
			}
			log_info(
				"initialized boot serial driver %s (%s)",
				d->id,d->driver->name
			);
			return true;
		}else log_warn("register logger failed: %s",strerr);
	}else if(d->driver->type==DRIVER_DISPLAY){
		if(!d->driver->features.early)return false;
		if(!d->driver->features.console)return false;
		r = clk_boot_handoff_register(d);
		if (r) {
			log_warn("boot clock handoff registration failed: %s", strerror(r));
			return false;
		}
		log_info(
			"use screen %s (%s) as boot console backend",
			d->id,d->driver->name
		);
		return true;
	}
	return false;
}

static bool boot_serial_probe(list_ext**lst){
	list_ext*l,*n;
	bool success=false;
	if(likely((l=list_first_ext(*lst))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(boot_serial_start_device(d))success=true;
	}while((l=n));
	if(!success)log_warn("no any boot serial initialized");
	return success;
}

/*
 * The log ring still holds everything printed before the MMU was up, so
 * replay it once the ramoops mapping exists to keep the full boot log in
 * the persistent buffer rather than only the part after device probing.
 */
static void boot_serial_replay_log(void){
	char buffer[256];
	size_t length;
	uint64_t cursor=0;
	while(!log_read(&cursor,buffer,sizeof(buffer),&length)&&length)
		if(!ramoops_write_atomic(buffer,length))break;
}

/*
 * A ramoops console needs the MMU to map its region, so it is attached
 * right after mm_init() rather than with the other boot consoles. At that
 * point it still comes up well before device probing, and the boot log
 * replay covers everything printed before it.
 */
void boot_serial_attach_ramoops(void){
	struct serial_match match={.node.off=-1};
	list_ext*lst=NULL;
	device*d;
	int root,node;
	if(boot_info.source==BOOT_SOURCE_ACPI)return;
	if((root=of_path_offset(fdt_address,"/"))<0)return;
	if(ramoops_trace[0]){
		const driver*drv;
		node=serial_path_node(fdt_address,ramoops_trace);
		if(node<0||!(drv=driver_find_by_node(fdt_address,node,NULL))||
		   strcmp(drv->id,"ramoops")){
			log_warn("ramoops boot trace node unavailable: %s",ramoops_trace);
			return;
		}
	}else if(boot_serial_find_ramoops(fdt_address,root,&node))return;
	if((d=device_find_by_node(fdt_address,node))&&d->status==DEVICE_STARTED){
		boot_serial_replay_log();
		return;
	}
	if(!d){
		match.node.off=node;
		if(!(d=scan_serial_driver(&lst,&fdt_address,root,-1,&match)))goto out;
	}
	if(boot_serial_start_device(d))boot_serial_replay_log();
	out:
	list_free_all((list*)lst,NULL);
}

void boot_serial_init(void){
	list_ext*lst=NULL;
	bool serial=do_scan_serial(&lst);
	if(!do_scan_firmware_displays(&lst)&&!serial)goto done;
	(void)boot_serial_probe(&lst);
done:
	list_free_all((list*)lst,NULL);
}

/* Sources that depend on the live physical map become available only after
 * mm_init(); probe them once more without rescanning unrelated firmware. */
void boot_serial_init_late(void){
	list_ext*lst=NULL;
	if(scan_serial_sources(&lst))(void)boot_serial_probe(&lst);
	list_free_all((list*)lst,NULL);
}

weak_func void arch_boot_serial_handoff(void){}
