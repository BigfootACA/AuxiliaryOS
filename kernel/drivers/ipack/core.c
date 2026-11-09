/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IndustryPack bus matching and ID PROM support.
 */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipack.h>

static spinlock ipack_lock=spinlock_initiator;
static ipack_bus*ipack_buses;
static ipack_driver*ipack_drivers;
static unsigned ipack_next_bus;

static uint8_t ipack_id_read(const ipack_device*dev,size_t offset){
	const uint8_t*base;
	if(!dev||!dev->region[IPACK_ID_SPACE].address)return 0;
	base=dev->region[IPACK_ID_SPACE].address;
	if(offset>=dev->region[IPACK_ID_SPACE].length)return 0;
	return mmio_read8((void*)(base+offset));
}

static uint8_t ipack_id1_read(const ipack_device*dev,size_t index){
	return ipack_id_read(dev,index*2U+1U);
}

static uint16_t ipack_crc_byte(uint16_t crc,uint8_t value){
	unsigned i;
	crc^=(uint16_t)value<<8;
	for(i=0;i<8;i++)crc=(uint16_t)((crc<<1)^((crc&0x8000U)?0x1021U:0));
	return crc;
}

static uint8_t ipack_crc1(const ipack_device*dev){
	uint16_t crc=0xffffU;
	size_t i;
	for(i=0;i<dev->id_avail;i++)
		crc=ipack_crc_byte(crc,i==11?0:dev->id[i]);
	return (uint8_t)~crc;
}

static uint16_t ipack_crc2(const ipack_device*dev){
	uint16_t crc=0xffffU;
	size_t i;
	for(i=0;i<dev->id_avail;i++)
		crc=ipack_crc_byte(crc,(i==0x18||i==0x19)?0:dev->id[i]);
	return (uint16_t)~crc;
}

static int ipack_read_id(ipack_device*dev){
	size_t i;
	uint16_t expected;
	if(!dev||!dev->region[IPACK_ID_SPACE].address||
		dev->region[IPACK_ID_SPACE].length<0x1aU)RET(ENODEV);
	if(ipack_id1_read(dev,0)=='I'&&ipack_id1_read(dev,1)=='P'&&
		ipack_id1_read(dev,2)=='A'&&(ipack_id1_read(dev,3)=='C'||
		ipack_id1_read(dev,3)=='H')){
		dev->id_format=IPACK_ID_VERSION_1;
		dev->id_avail=ipack_id_read(dev,0x15U);
		if(dev->id_avail<0x0cU||dev->id_avail>0x40U)dev->id_avail=0x0cU;
	}else if(ipack_id_read(dev,0)=='I'&&ipack_id_read(dev,1)=='V'&&
		ipack_id_read(dev,2)=='A'&&ipack_id_read(dev,3)=='T'&&
		ipack_id_read(dev,4)==' '&&ipack_id_read(dev,5)=='4'){
		dev->id_format=IPACK_ID_VERSION_2;
		dev->id_avail=(uint16_t)ipack_id_read(dev,0x16U)<<8;
		dev->id_avail|=ipack_id_read(dev,0x17U);
		if(dev->id_avail<0x1aU||dev->id_avail>0x40U)dev->id_avail=0x1aU;
	}else{
		dev->id_format=IPACK_ID_VERSION_INVALID;
		dev->id_avail=0;
	}
	if(!dev->id_avail)RET(ENODEV);
	if(!(dev->id=malloc(dev->id_avail)))RET(ENOMEM);
	for(i=0;i<dev->id_avail;i++)
		dev->id[i]=dev->id_format==IPACK_ID_VERSION_1?
			ipack_id1_read(dev,i):ipack_id_read(dev,i);
	if(dev->id_format==IPACK_ID_VERSION_1){
		dev->id_vendor=dev->id[4];
		dev->id_device=dev->id[5];
		dev->speed_8mhz=true;
		dev->speed_32mhz=dev->id[7]=='H';
		expected=ipack_crc1(dev);
		dev->id_crc_correct=(uint8_t)expected==dev->id[11];
	}else{
		dev->id_vendor=((uint32_t)dev->id[7]<<16)|
			((uint32_t)dev->id[8]<<8)|dev->id[9];
		dev->id_device=((uint32_t)dev->id[10]<<8)|dev->id[11];
		dev->speed_8mhz=(((uint16_t)dev->id[20]<<8|dev->id[21])&2U)!=0;
		dev->speed_32mhz=(((uint16_t)dev->id[20]<<8|dev->id[21])&4U)!=0;
		expected=ipack_crc2(dev);
		dev->id_crc_correct=expected==
			((uint16_t)dev->id[24]<<8|dev->id[25]);
	}
	if(!dev->id_crc_correct)
		log_warn("ipack bus %u slot %u has invalid ID CRC",dev->bus->number,dev->slot);
	return 0;
}

static bool ipack_id_match(
	const ipack_device_id*id,const ipack_device*dev
){
	return id&&(id->format==IPACK_ANY_FORMAT||id->format==dev->id_format)&&
		(id->vendor==IPACK_ANY_ID||id->vendor==dev->id_vendor)&&
		(id->device==IPACK_ANY_ID||id->device==dev->id_device);
}

static const ipack_device_id*ipack_match(
	const ipack_driver*driver,const ipack_device*dev
){
	const ipack_device_id*id;
	if(!driver||!driver->id_table)return NULL;
	for(id=driver->id_table;id->vendor!=0||id->device!=0;id++)
		if(ipack_id_match(id,dev))return id;
	return NULL;
}

static void ipack_try_probe(ipack_device*dev){
	ipack_driver*driver;
	int r;
	if(!dev||dev->driver)return;
	spinlock_lock(&ipack_lock);
	for(driver=ipack_drivers;driver;driver=driver->next)
		if(ipack_match(driver,dev))break;
	if(driver)dev->driver=driver;
	spinlock_unlock(&ipack_lock);
	if(!driver||!driver->probe)return;
	if((r=driver->probe(dev))!=0){
		log_warn("ipack %s probe on bus %u slot %u failed: %s",
			driver->name?:"driver",dev->bus->number,dev->slot,strerror(r));
		if(!dev->driver_data){
			spinlock_lock(&ipack_lock);
			dev->driver=NULL;
			spinlock_unlock(&ipack_lock);
		}
	}
}

ipack_bus*ipack_bus_register(
	device*parent,unsigned slots,const ipack_bus_ops*ops,void*private_data
){
	ipack_bus*bus;
	if(!slots||!ops)return NULL;
	if(!(bus=zalloc(sizeof(*bus))))return NULL;
	bus->parent=parent,bus->slots=slots,bus->ops=ops;
	bus->private_data=private_data;
	spinlock_lock(&ipack_lock);
	bus->number=ipack_next_bus++;
	bus->next=ipack_buses,ipack_buses=bus;
	spinlock_unlock(&ipack_lock);
	return bus;
}

int ipack_bus_unregister(ipack_bus*bus){
	ipack_bus**at;
	if(!bus)RET(EINVAL);
	while(bus->devices){
		int r=ipack_device_destroy(bus->devices);
		if(r)return r;
	}
	spinlock_lock(&ipack_lock);
	for(at=&ipack_buses;*at&&*at!=bus;at=&(*at)->next);
	if(!*at){spinlock_unlock(&ipack_lock);RET(ENOENT);}
	*at=bus->next;
	spinlock_unlock(&ipack_lock);
	free(bus);
	return 0;
}

int ipack_driver_register(ipack_driver*driver){
	ipack_bus*bus;
	ipack_device*dev;
	if(!driver||!driver->probe||!driver->id_table)RET(EINVAL);
	spinlock_lock(&ipack_lock);
	driver->next=ipack_drivers,ipack_drivers=driver;
	spinlock_unlock(&ipack_lock);
	for(bus=ipack_buses;bus;bus=bus->next)for(dev=bus->devices;dev;dev=dev->next)
		ipack_try_probe(dev);
	return 0;
}

int ipack_driver_unregister(ipack_driver*driver){
	ipack_driver**at;
	ipack_bus*bus;
	ipack_device*dev;
	int r;
	if(!driver)RET(EINVAL);
	for(bus=ipack_buses;bus;bus=bus->next)for(dev=bus->devices;dev;dev=dev->next)
		if(dev->driver==driver){
			if(driver->remove&&(r=driver->remove(dev))!=0)return r;
			dev->driver=NULL;
		}
	spinlock_lock(&ipack_lock);
	for(at=&ipack_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){spinlock_unlock(&ipack_lock);RET(ENOENT);}
	*at=driver->next,driver->next=NULL;
	spinlock_unlock(&ipack_lock);
	return 0;
}

ipack_device*ipack_device_create(
	ipack_bus*bus,unsigned slot,const ipack_region*regions
){
	ipack_device*dev;
	if(!bus||slot>=bus->slots||!regions)EPRET(EINVAL);
	if(!(dev=zalloc(sizeof(*dev))))EPRET(ENOMEM);
	dev->bus=bus,dev->parent=bus->parent,dev->slot=slot;
	memcpy(dev->region,regions,sizeof(dev->region));
	if(bus->ops->set_clockrate)bus->ops->set_clockrate(dev,8);
	if(bus->ops->reset_timeout)bus->ops->reset_timeout(dev);
	if(ipack_read_id(dev)!=0){free(dev->id);free(dev);EPRET(ENODEV);}
	spinlock_lock(&ipack_lock);
	dev->next=bus->devices,bus->devices=dev;
	spinlock_unlock(&ipack_lock);
	if(bus->ops->set_clockrate)bus->ops->set_clockrate(dev,dev->speed_32mhz?32:8);
	ipack_try_probe(dev);
	errno=0;
	return dev;
}

int ipack_device_destroy(ipack_device*dev){
	ipack_device**at;
	if(!dev||!dev->bus)RET(EINVAL);
	if(dev->driver&&dev->driver->remove){
		int r=dev->driver->remove(dev);
		if(r)return r;
	}
	spinlock_lock(&ipack_lock);
	for(at=&dev->bus->devices;*at&&*at!=dev;at=&(*at)->next);
	if(!*at){spinlock_unlock(&ipack_lock);RET(ENOENT);}
	*at=dev->next;
	spinlock_unlock(&ipack_lock);
	free(dev->id),free(dev);
	return 0;
}

int ipack_request_irq(ipack_device*dev,ipack_irq_handler handler,void*arg){
	if(!dev||!dev->bus||!dev->bus->ops||!dev->bus->ops->request_irq)RET(ENOTSUP);
	return dev->bus->ops->request_irq(dev,handler,arg);
}

int ipack_free_irq(ipack_device*dev){
	if(!dev||!dev->bus||!dev->bus->ops||!dev->bus->ops->free_irq)RET(ENOTSUP);
	return dev->bus->ops->free_irq(dev);
}
