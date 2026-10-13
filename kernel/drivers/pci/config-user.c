/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux userspace configuration-space access helpers.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<kernel/pci/pci.h>
#include"pci-internal.h"

static size_t config_size(const pci_dev*dev){
	return dev&&dev->cfg_size==PCI_CFG_SPACE_EXP_SIZE?
		PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE;
}

static void put_le(void*out,uint32_t value,unsigned size){
	uint8_t*p=out;
	for(unsigned i=0;i<size;i++)p[i]=(uint8_t)(value>>(i*8));
}

static uint32_t get_le(const void*in,unsigned size){
	const uint8_t*p=in;
	uint32_t value=0;
	for(unsigned i=0;i<size;i++)value|=(uint32_t)p[i]<<(i*8);
	return value;
}

static int config_read_unit(
	pci_dev*dev,unsigned where,unsigned size,uint8_t*out
){
	uint32_t value=0xffffffff;
	int r=pci_bus_read_config(dev->bus,dev->devfn,where,size,&value);
	if(unlikely(r!=0))RET(r);
	put_le(out,value,size);
	return 0;
}

static int config_write_unit(
	pci_dev*dev,unsigned where,unsigned size,const uint8_t*in
){
	return pci_bus_write_config(
		dev->bus,dev->devfn,where,size,get_le(in,size)
	);
}

/* Match Linux proc_bus_pci_read(), including its alignment decomposition. */
int pci_user_config_read(
	pci_dev*dev,size_t off,void*buffer,size_t count,size_t*done
){
	uint8_t*out=buffer;
	size_t pos=off,left,size;
	int r;
	if(done)*done=0;
	if(unlikely(!dev||(!buffer&&count)))RET(EINVAL);
	size=config_size(dev);
	if(off>=size||!count)return 0;
	left=MIN(count,size-off);
	if((pos&1)&&left){
		if(unlikely((r=config_read_unit(dev,pos,1,out))!=0))RET(r);
		pos++,out++,left--;
	}
	if((pos&3)&&left>2){
		if(unlikely((r=config_read_unit(dev,pos,2,out))!=0))RET(r);
		pos+=2,out+=2,left-=2;
	}
	while(left>=4){
		if(unlikely((r=config_read_unit(dev,pos,4,out))!=0))RET(r);
		pos+=4,out+=4,left-=4;
	}
	if(left>=2){
		if(unlikely((r=config_read_unit(dev,pos,2,out))!=0))RET(r);
		pos+=2,out+=2,left-=2;
	}
	if(left){
		if(unlikely((r=config_read_unit(dev,pos,1,out))!=0))RET(r);
		pos++;
	}
	if(done)*done=pos-off;
	return 0;
}

/* Match Linux proc_bus_pci_write(), including per-device short writes. */
int pci_user_config_write(
	pci_dev*dev,size_t off,const void*buffer,size_t count,size_t*done
){
	const uint8_t*in=buffer;
	size_t pos=off,left,size;
	int r;
	if(done)*done=0;
	if(unlikely(!dev||(!buffer&&count)))RET(EINVAL);
	size=config_size(dev);
	if(off>=size||!count)return 0;
	left=MIN(count,size-off);
	if((pos&1)&&left){
		if(unlikely((r=config_write_unit(dev,pos,1,in))!=0))RET(r);
		pos++,in++,left--;
	}
	if((pos&3)&&left>2){
		if(unlikely((r=config_write_unit(dev,pos,2,in))!=0))RET(r);
		pos+=2,in+=2,left-=2;
	}
	while(left>=4){
		if(unlikely((r=config_write_unit(dev,pos,4,in))!=0))RET(r);
		pos+=4,in+=4,left-=4;
	}
	if(left>=2){
		if(unlikely((r=config_write_unit(dev,pos,2,in))!=0))RET(r);
		pos+=2,in+=2,left-=2;
	}
	if(left){
		if(unlikely((r=config_write_unit(dev,pos,1,in))!=0))RET(r);
		pos++;
	}
	if(done)*done=pos-off;
	return 0;
}
