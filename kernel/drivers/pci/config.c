/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI configuration-space access and capability walking
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/pci/pci.h>

static bool cfg_valid(unsigned where,unsigned size){
	if(where>=4096||size>4096-where)return false;
	if(size!=1&&size!=2&&size!=4)return false;
	return (where&(size-1))==0;
}

int pci_bus_read_config(
	pci_bus*bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value
){
	if(value)*value=0xffffffff;
	if(unlikely(!bus||!bus->domain||!value||!cfg_valid(where,size)))RET(EINVAL);
	if(unlikely(!bus->domain->host))RET(ENODEV);
	return bus->domain->host->ops.read(
		bus->domain->host,bus->number,devfn,where,size,value
	);
}

int pci_bus_write_config(
	pci_bus*bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value
){
	if(unlikely(!bus||!bus->domain||!cfg_valid(where,size)))RET(EINVAL);
	if(unlikely(!bus->domain->host))RET(ENODEV);
	return bus->domain->host->ops.write(
		bus->domain->host,bus->number,devfn,where,size,value
	);
}

int pci_read_config_byte(pci_dev*dev,unsigned where,uint8_t*value){
	uint32_t v=0xff;
	int r;
	if(unlikely(!dev||!value))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	r=pci_bus_read_config(dev->bus,dev->devfn,where,1,&v);
	*value=(uint8_t)v;
	return r;
}

int pci_read_config_word(pci_dev*dev,unsigned where,uint16_t*value){
	uint32_t v=0xffff;
	int r;
	if(unlikely(!dev||!value))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	r=pci_bus_read_config(dev->bus,dev->devfn,where,2,&v);
	*value=(uint16_t)v;
	return r;
}

int pci_read_config_dword(pci_dev*dev,unsigned where,uint32_t*value){
	if(unlikely(!dev||!value))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	return pci_bus_read_config(dev->bus,dev->devfn,where,4,value);
}

int pci_write_config_byte(pci_dev*dev,unsigned where,uint8_t value){
	if(unlikely(!dev))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	return pci_bus_write_config(dev->bus,dev->devfn,where,1,value);
}

int pci_write_config_word(pci_dev*dev,unsigned where,uint16_t value){
	if(unlikely(!dev))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	return pci_bus_write_config(dev->bus,dev->devfn,where,2,value);
}

int pci_write_config_dword(pci_dev*dev,unsigned where,uint32_t value){
	if(unlikely(!dev))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	return pci_bus_write_config(dev->bus,dev->devfn,where,4,value);
}

int pci_find_next_capability(
	pci_dev*dev,uint8_t capability,unsigned start
){
	uint16_t status;
	uint32_t entry;
	uint8_t pos;
	uint64_t seen=0;
	unsigned ttl=48;
	bool after=start==0;
	if(unlikely(!dev||start>0xfc||(start&&start<0x40)||(start&3)))return 0;
	if(pci_read_config_word(dev,PCI_STATUS,&status)!=0||!(status&PCI_STATUS_CAP_LIST))return 0;
	pos=(dev->header_type==2)?0x14:PCI_CAPABILITY_LIST;
	if(pci_read_config_byte(dev,pos,&pos)!=0)return 0;
	while(ttl--&&pos){
		pos&=~3U;
		if(pos<0x40||pos>0xfc)return 0;
		if(seen&BIT(pos>>2))return 0;
		seen|=BIT(pos>>2);
		if(pci_read_config_dword(dev,pos,&entry)!=0)return 0;
		if(after&&(entry&0xff)==capability)return pos;
		if(pos==start)after=true;
		pos=(entry>>8)&0xff;
	}
	return 0;
}

int pci_find_capability(pci_dev*dev,uint8_t capability){
	return pci_find_next_capability(dev,capability,0);
}

int pci_find_ext_capability(pci_dev*dev,uint16_t capability){
	uint32_t header;
	unsigned pos=0x100,ttl=256;
	if(unlikely(!dev||dev->cfg_size<PCI_CFG_SPACE_EXP_SIZE))return 0;
	while(ttl--){
		if(pci_read_config_dword(dev,pos,&header)!=0)return 0;
		if((header&0xffff)==0||(header&0xffff)==0xffff)return 0;
		if((header&0xffff)==capability)return pos;
		pos=(header>>20)&0xfff;
		if(pos<0x100||pos>0xffc||(pos&3))return 0;
	}
	return 0;
}
