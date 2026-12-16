/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * SPMI controller registry and synchronous transfer helpers.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>

static spinlock spmi_registry_lock=spinlock_initiator;
static spmi_controller*spmi_controllers;
static unsigned spmi_next_id;

static spmi_controller*spmi_find_locked(fdt tree,int node){
	spmi_controller*controller;
	for(controller=spmi_controllers;controller;controller=controller->next)
		if(controller->registered&&of_node_get_fdt(&controller->node)==tree&&controller->node.node==node)return controller;
	return NULL;
}

spmi_controller*spmi_controller_find(fdt tree,int node){
	spmi_controller*controller;
	if(unlikely(!tree||node<0))EPRET(EINVAL);
	spinlock_lock(&spmi_registry_lock);
	controller=spmi_find_locked(tree,node);
	spinlock_unlock(&spmi_registry_lock);
	if(!controller)errno=ENOENT;
	return controller;
}

int spmi_controller_register(spmi_controller*controller){
	spmi_controller*it;
	fdt tree;
	if(
		unlikely(
			!controller||!controller->dev||!controller->ops||!controller->ops->read||!controller->ops->write||
			!(tree=of_node_get_fdt(&controller->node))||controller->node.node<0
		)
	)RET(EINVAL);
	spinlock_lock(&spmi_registry_lock);
	if(controller->registered){
		spinlock_unlock(&spmi_registry_lock);
		RET(EALREADY);
	}
	for(it=spmi_controllers;it;it=it->next)
		if(it==controller||(of_node_get_fdt(&it->node)==tree&&it->node.node==controller->node.node))break;
	if(it){
		spinlock_unlock(&spmi_registry_lock);
		RET(EEXIST);
	}
	controller->id=spmi_next_id++;
	if(!controller->name[0])snprintf(controller->name,sizeof(controller->name),"spmi-%u",controller->id);
	if(!controller->max_transfer)
		controller->max_transfer=SPMI_DEFAULT_MAX_TRANSFER;
	spinlock_init(&controller->lock);
	controller->next=spmi_controllers;
	spmi_controllers=controller;
	controller->registered=true;
	spinlock_unlock(&spmi_registry_lock);
	return 0;
}

int spmi_controller_unregister(spmi_controller*controller){
	spmi_controller**at;
	if(unlikely(!controller))RET(EINVAL);
	spinlock_lock(&spmi_registry_lock);
	for(at=&spmi_controllers;*at&&*at!=controller;at=&(*at)->next);
	if(!*at||!controller->registered){
		spinlock_unlock(&spmi_registry_lock);
		RET(ENOENT);
	}
	*at=controller->next;
	controller->next=NULL;
	controller->registered=false;
	spinlock_unlock(&spmi_registry_lock);
	return 0;
}

static int spmi_device_setup(device*dev,spmi_device*out,const uint16_t*base,bool observer){
	spmi_controller*controller=NULL;
	fdt tree;
	int address_node,child,current,r;
	uint32_t sid;
	uint32_t address=0;
	if(unlikely(!dev||!out||(tree=device_get_fdt(dev))==NULL||dev->of.node<0))RET(EINVAL);
	child=dev->of.node;
	spinlock_lock(&spmi_registry_lock);
	for(current=child;current>=0;current=fdt_parent_offset(tree,current)){
		if((controller=spmi_find_locked(tree,current)))break;
		child=current;
	}
	spinlock_unlock(&spmi_registry_lock);
	if(!controller)RET(EPROBE_DEFER);
	if(child==current||fdt_getprop_u32(tree,child,"reg",0,&sid)<0||sid>=SPMI_MAX_SLAVE_ID)RET(EINVAL);
	if(base)address=*base;
	else if(dev->of.node!=child){
		/* Addressless children may inherit a peripheral address. */
		for(address_node=dev->of.node;address_node>=0&&address_node!=child;
			address_node=fdt_parent_offset(tree,address_node)){
			of_node node={.fdt=dev->of.fdt,.node=address_node};
			/* Vendor bindings append size/type cells to the address. */
			r=of_read_u32_index(&node,"reg",0,&address);
			if(!r)break;
			if(r!=-FDT_ERR_NOTFOUND)RET(EINVAL);
		}
		if(address_node<0||address_node==child)RET(ENODEV);
		if(address>UINT16_MAX)RET(EINVAL);
	}
	if(observer){
		if(dev->of.node==child||!controller->ops->address_observable||
			!controller->ops->address_observable(controller,(uint8_t)sid,(uint16_t)address))
			RET(ENODEV);
	}else if((base||dev->of.node!=child)&&controller->ops->address_owned){
		if(!controller->ops->address_owned(
			controller,(uint8_t)sid,(uint16_t)address
		))RET(ENODEV);
	}
	*out=(spmi_device){
		.dev=dev,
		.controller=controller,
		.node=dev->of,
		.sid=(uint8_t)sid,
		.observer=observer,
		.observed_page=(uint16_t)(address&0xff00),
	};
	return 0;
}

int spmi_device_init(device*dev,spmi_device*out){
	return spmi_device_setup(dev,out,NULL,false);
}

int spmi_device_init_at(device*dev,spmi_device*out,uint16_t address){
	return spmi_device_setup(dev,out,&address,false);
}

int spmi_device_observe(device*dev,spmi_device*out){
	return spmi_device_setup(dev,out,NULL,true);
}

static int spmi_validate(spmi_device*dev,size_t length){
	spmi_controller*controller;
	if(unlikely(!dev||(controller=dev->controller)==NULL||!controller->registered||!controller->ops||dev->sid>=SPMI_MAX_SLAVE_ID||!length))return EINVAL;
	return 0;
}

static int spmi_read_locked(spmi_device*dev,uint16_t address,uint8_t*buffer,size_t length){
	spmi_controller*controller=dev->controller;
	size_t chunk,limit=MIN(controller->max_transfer,(size_t)8);
	int r;
	if(unlikely((size_t)address+length>UINT16_MAX+1ULL))return ERANGE;
	while(length){
		chunk=MIN(length,limit);
		r=controller->ops->read(controller,SPMI_CMD_EXT_READL,dev->sid,address,buffer,chunk);
		if(unlikely(r))return r;
		address=(uint16_t)(address+chunk);
		buffer+=chunk;
		length-=chunk;
	}
	return 0;
}

static int spmi_write_locked(spmi_device*dev,uint16_t address,const uint8_t*buffer,size_t length){
	spmi_controller*controller=dev->controller;
	size_t chunk,limit=MIN(controller->max_transfer,(size_t)8);
	int r;
	if(unlikely((size_t)address+length>UINT16_MAX+1ULL))return ERANGE;
	while(length){
		chunk=MIN(length,limit);
		r=controller->ops->write(controller,SPMI_CMD_EXT_WRITEL,dev->sid,address,buffer,chunk);
		if(unlikely(r))return r;
		address=(uint16_t)(address+chunk);
		buffer+=chunk;
		length-=chunk;
	}
	return 0;
}

int spmi_command(spmi_device*dev,uint8_t opcode){
	spmi_controller*controller;
	uintn_t flags;
	int r;
	if(
		unlikely(
			!dev||(controller=dev->controller)==NULL||!controller->registered||!controller->ops||
			!controller->ops->command||dev->sid>=SPMI_MAX_SLAVE_ID
		)
	)RET(EINVAL);
	if(dev->observer)return EACCES;
	flags=spinlock_lock_irqsave(&controller->lock);
	r=controller->ops->command(controller,opcode,dev->sid);
	spinlock_unlock_irqrestore(&controller->lock,flags);
	return r;
}

int spmi_read(spmi_device*dev,uint16_t address,void*buffer,size_t length){
	uintn_t flags;
	int r=spmi_validate(dev,length);
	if(unlikely(r||!buffer))return r?:EINVAL;
	if(dev->observer&&((address&0xff00)!=dev->observed_page||
		length>0x100U-(address&0xffU)))return EACCES;
	flags=spinlock_lock_irqsave(&dev->controller->lock);
	r=spmi_read_locked(dev,address,buffer,length);
	spinlock_unlock_irqrestore(&dev->controller->lock,flags);
	return r;
}

int spmi_write(spmi_device*dev,uint16_t address,const void*buffer,size_t length){
	uintn_t flags;
	int r=spmi_validate(dev,length);
	if(unlikely(r||!buffer))return r?:EINVAL;
	if(dev->observer)return EACCES;
	flags=spinlock_lock_irqsave(&dev->controller->lock);
	r=spmi_write_locked(dev,address,buffer,length);
	spinlock_unlock_irqrestore(&dev->controller->lock,flags);
	return r;
}

int spmi_bulk_update_bits(spmi_device*dev,uint16_t address,const void*mask,const void*value,size_t length){
	spmi_controller*controller;
	const uint8_t*m=mask,*v=value;
	uint8_t current[SPMI_DEFAULT_MAX_TRANSFER];
	size_t chunk,offset=0,limit;
	uintn_t flags;
	int r=spmi_validate(dev,length);
	if(unlikely(r||!mask||!value))return r?:EINVAL;
	if(dev->observer)return EACCES;
	controller=dev->controller;
	limit=MIN(controller->max_transfer,sizeof(current));
	flags=spinlock_lock_irqsave(&controller->lock);
	while(offset<length){
		chunk=MIN(length-offset,limit);
		if(unlikely((size_t)address+offset+chunk>UINT16_MAX+1ULL)){
			r=ERANGE;
			break;
		}
		if(controller->ops->masked_write){
			r=controller->ops->masked_write(controller,dev->sid,(uint16_t)(address+offset),v+offset,m+offset,chunk);
		}else{
			r=spmi_read_locked(dev,(uint16_t)(address+offset),current,chunk);
			if(!r){
				for(size_t i=0;i<chunk;i++)current[i]=(current[i]&~m[offset+i])|(v[offset+i]&m[offset+i]);
				r=spmi_write_locked(dev,(uint16_t)(address+offset),current,chunk);
			}
		}
		if(r)break;
		offset+=chunk;
	}
	spinlock_unlock_irqrestore(&controller->lock,flags);
	return r;
}

int spmi_update_bits(spmi_device*dev,uint16_t address,uint8_t mask,uint8_t value){
	return spmi_bulk_update_bits(dev,address,&mask,&value,1);
}
