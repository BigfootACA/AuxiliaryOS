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
		if(fdt_get_path(fdt_address,off,curr,sizeof(curr))<0)return false;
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
	fdt tree;
	int r,node;
	if(!dev||dev->parent)return;
	if(dev->acpi){
		if(device_register(drv_system,dev)!=0)dev_warn(dev,"register device failed: %s",strerr);
		return;
	}
	if((tree=of_node_get_fdt(&dev->of))==NULL)return;
	node=fdt_parent_offset(tree,dev->of.node);
	while(node>=0){
		if((parent=device_find_by_node(tree,node))&&parent->status==DEVICE_STARTED){
			if((r=device_register(parent,dev))==0)return;
			errno=r;
			break;
		}
		node=fdt_parent_offset(tree,node);
	}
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
	if((memory=fdt_subnode_offset(tree,root,"reserved-memory"))<0)
		return ENOENT;
	scan_ramoops_children(tree,memory,&console,&other);
	if(console>=0)*offset=console;
	else if(other>=0)*offset=other;
	else return ENOENT;
	return 0;
}

static bool do_scan_serial_path(list_ext**lst,int root,const char*tag,const char*path,size_t len){
	struct serial_match match={.node.off=-1};
	char spec[256],name[512];
	const char*resolved;
	char*options;
	if(unlikely(!path||!*path||len<=0))return false;
	memzero(spec,sizeof(spec));
	strncpy(spec,path,MIN(sizeof(spec)-1,len));
	/* stdout-path appends line settings after the node path or alias. */
	if((options=strchr(spec,':')))*options=0;
	if(unlikely(!spec[0]))return false;
	resolved=spec;
	if(spec[0]!='/'){
		if(!(resolved=fdt_get_alias(fdt_address,spec))){
			r_log_warn(false,"resolve %s %s failed",tag,spec);
			return false;
		}
		snprintf(name,sizeof(name),"%s (%s)",spec,resolved);
	}else strlcpy(name,spec,sizeof(name));
	len=strlen(resolved);
	if(unlikely(len==0))return false;
	log_info("use %s %s",tag,name);
	match.path.path=resolved,match.path.len=len;
	if(scan_serial_driver(lst,&fdt_address,root,-1,&match))return true;
	if(boot_serial_ramoops_path(resolved)){
		int node;
		if(!boot_serial_find_ramoops(&fdt_address,root,&node)){
			char found[256];
			match.path.path=NULL,match.path.len=0;
			match.node.off=node;
			if(!fdt_get_path(fdt_address,node,found,sizeof(found))&&
			   scan_serial_driver(lst,&fdt_address,root,-1,&match)){
				log_info("use ramoops %s for %s",found,name);
				return true;
			}
		}
	}
	r_log_warn(false,"%s %s not found",tag,name);
	return true;
}

static bool do_scan_serial_stdout_path(list_ext**lst,int root){
	char name[512];
	const char*path;
	bool success=false;
	int chosen,len=0,i;
	if((chosen=fdt_path_offset(fdt_address,"/chosen"))<0)return false;
	for(i=0;i<fdt_stringlist_count(fdt_address,chosen,"stdout-path");i++){
		memzero(name,sizeof(name));
		path=fdt_stringlist_get(fdt_address,chosen,"stdout-path",i,&len);
		if(!path||len<=0||!*path)continue;
		if(do_scan_serial_path(lst,root,"stdout-path",path,len))success=true;
	}
	return success;
}

static bool do_scan_serial_earlycon(list_ext**lst,int root){
	struct serial_match match={.node.off=-1};
	char spec[sizeof(earlycon)],*cursor,*end,*next;
	unsigned long long address;
	if(!earlycon[0])return false;
	strlcpy(spec,earlycon,sizeof(spec));
	if(!(cursor=strchr(spec,','))||!*++cursor){
		log_warn("invalid earlycon specification %s",earlycon);
		return true;
	}
	while(cursor&&*cursor){
		next=strchr(cursor,',');
		if(next)*next=0;
		errno=0,end=NULL,address=strtoull(cursor,&end,0);
		if(!errno&&end!=cursor&&!*end)break;
		cursor=next?next+1:NULL;
	}
	if(!cursor||!*cursor){
		log_warn("earlycon %s does not contain an address",earlycon);
		return true;
	}
	match.address.base=(uint64_t)address;
	match.address.valid=true;
	log_info("use earlycon address 0x%"FMT_H64,match.address.base);
	if(!scan_serial_driver(lst,&fdt_address,root,-1,&match))
		log_warn("earlycon device at 0x%"FMT_H64" not found",match.address.base);
	return true;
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
	if((chosen=fdt_path_offset(fdt_address,"/chosen"))>=0)fdt_for_each_subnode(off,fdt_address,chosen){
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

static bool do_scan_serial(list_ext**lst){
	int root;
	if(boot_info.source==BOOT_SOURCE_ACPI){
		device*dev=acpi_serial_device();
		if(!dev)return false;
		list_obj_insert_new(lst,dev);
		if((*lst=list_first_ext(*lst)))return true;
	}
	FOREACH_INITDATA(INITDATA_BOOT_SERIAL_SOURCE,item){
		boot_serial_source source=(boot_serial_source)item.data->value;
		fdt*tree=source?source(bootserial):NULL;
		if(tree&&scan_serial_driver(lst,tree,0,-1,NULL))return true;
	}
	if(unlikely((root=fdt_path_offset(fdt_address,"/"))<0))return false;
	if(do_scan_serial_path(lst,root,"bootserial",bootserial,strlen(bootserial)))return true;
	if(do_scan_serial_stdout_path(lst,root))return true;
	if(do_scan_serial_earlycon(lst,root))return true;
	return scan_serial_driver(lst,&fdt_address,root,-1,NULL);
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

void boot_serial_init(void){
	int r;
	list_ext*lst=NULL,*l,*n;
	bool success=false,serial;
	serial=do_scan_serial(&lst);
	if(!do_scan_firmware_displays(&lst)&&!serial)goto done;
	if(likely((l=list_first_ext(lst))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		d->features.early=true;
		boot_serial_attach_parent(d);
		if(!d->parent){
			r=errno?:ENODEV;
			log_warn("register device %s failed: %s",d->id,strerror(r));
			continue;
		}
		// one that fails, a serial port or a firmware display, leaves the others to come up
		if(unlikely((r=driver_call_probe(d))!=0)){
			boot_serial_report_probe_failure(d,r);
			continue;
		}
		if(d->driver->type==DRIVER_SERIAL){
			if(!d->driver->features.early)continue;
			if(!d->driver->features.logger)continue;
			(void)serial_print(d,"\r\n");
			if(likely(serial_logger_register(d,LOG_ALL)==0)){
				arch_boot_serial_handoff();
				r = clk_boot_handoff_register(d);
				if (r) {
					(void)serial_logger_unregister(d);
					log_warn("boot clock handoff registration failed: %s",
						 strerror(r));
					continue;
				}
				log_info(
					"initialized boot serial driver %s (%s)",
					d->id,d->driver->name
				);
				success=true;
			}else log_warn("register logger failed: %s",strerr);
		}else if(d->driver->type==DRIVER_DISPLAY){
			if(!d->driver->features.early)continue;
			if(!d->driver->features.console)continue;
			r = clk_boot_handoff_register(d);
			if (r) {
				log_warn("boot clock handoff registration failed: %s", strerror(r));
				continue;
			}
			log_info(
				"use screen %s (%s) as boot console backend",
				d->id,d->driver->name
			);
			success=true;
		}else continue;
	}while((l=n));
	if(!success)log_warn("no any boot serial initialized");
	done:
	list_free_all((list*)lst,NULL);
}

weak_func void arch_boot_serial_handoff(void){}
