/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style MDIO bus registration and PHY discovery.
 */

#define TAG "mdio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/kernel.h>
#include<kernel/fdt.h>
#include<kernel/log.h>
#include<kernel/mdio.h>
#include<kernel/net/phy.h>

static spinlock mdio_lock=spinlock_initiator;
static mii_bus*mdio_buses;

mii_bus*mdiobus_alloc(void){
	mii_bus*bus=zalloc(sizeof(*bus));
	if(bus){
		mutex_init(&bus->lock,"mdio-bus");
		atomic_set(&bus->refs,1);
	}
	return bus;
}

mii_bus*mdiobus_get(mii_bus*bus){
	if(bus)atomic_inc(&bus->refs);
	return bus;
}

void mdiobus_put(mii_bus*bus){
	if(bus&&atomic_dec_and_test(&bus->refs))free(bus);
}

void mdiobus_free(mii_bus*bus){
	if(!bus)return;
	if(WARN_ON(bus->registered))return;
	mdiobus_put(bus);
}

static int mdiobus_read_unlocked(mii_bus*bus,int addr,int reg){
	return bus->read(bus,addr,reg);
}

static int mdiobus_write_unlocked(
	mii_bus*bus,int addr,int reg,uint16_t value
){
	return bus->write(bus,addr,reg,value);
}

int mdiobus_read(mii_bus*bus,int addr,int reg){
	int value,r;
	if(unlikely(!bus||!bus->read||addr<0||addr>=PHY_MAX_ADDR||
	   reg<0||reg>0xffff))return -EINVAL;
	if((r=mutex_lock(&bus->lock))!=0)return -r;
	if(bus->unregistering)value=-ENODEV;
	else value=mdiobus_read_unlocked(bus,addr,reg);
	mutex_unlock(&bus->lock);
	return value;
}

int mdiobus_write(mii_bus*bus,int addr,int reg,uint16_t value){
	int r;
	if(unlikely(!bus||!bus->write||addr<0||addr>=PHY_MAX_ADDR||
	   reg<0||reg>0xffff))return -EINVAL;
	if((r=mutex_lock(&bus->lock))!=0)return -r;
	if(bus->unregistering)r=-ENODEV;
	else r=mdiobus_write_unlocked(bus,addr,reg,value);
	mutex_unlock(&bus->lock);
	return r;
}

int mdiobus_read_c45(mii_bus*bus,int addr,int devad,uint16_t reg){
	int value;
	if(unlikely(!bus||addr<0||addr>=PHY_MAX_ADDR||devad<0||devad>31))
		return -EINVAL;
	if((value=mutex_lock(&bus->lock))!=0)return -value;
	if(bus->unregistering)value=-ENODEV;
	else if(bus->read_c45)value=bus->read_c45(bus,addr,devad,reg);
	else if(!bus->read||!bus->write)value=-EOPNOTSUPP;
	else{
		value=mdiobus_write_unlocked(bus,addr,MII_MMD_CTRL,(uint16_t)devad);
		if(!value)value=mdiobus_write_unlocked(bus,addr,MII_MMD_DATA,reg);
		if(!value)value=mdiobus_write_unlocked(
			bus,addr,MII_MMD_CTRL,(uint16_t)(devad|MII_MMD_CTRL_NOINCR)
		);
		if(!value)value=mdiobus_read_unlocked(bus,addr,MII_MMD_DATA);
	}
	mutex_unlock(&bus->lock);
	return value;
}

int mdiobus_write_c45(
	mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value
){
	int r;
	if(unlikely(!bus||addr<0||addr>=PHY_MAX_ADDR||devad<0||devad>31))
		return -EINVAL;
	if((r=mutex_lock(&bus->lock))!=0)return -r;
	if(bus->unregistering)r=-ENODEV;
	else if(bus->write_c45)r=bus->write_c45(bus,addr,devad,reg,value);
	else if(!bus->read||!bus->write)r=-EOPNOTSUPP;
	else{
		r=mdiobus_write_unlocked(bus,addr,MII_MMD_CTRL,(uint16_t)devad);
		if(!r)r=mdiobus_write_unlocked(bus,addr,MII_MMD_DATA,reg);
		if(!r)r=mdiobus_write_unlocked(
			bus,addr,MII_MMD_CTRL,(uint16_t)(devad|MII_MMD_CTRL_NOINCR)
		);
		if(!r)r=mdiobus_write_unlocked(bus,addr,MII_MMD_DATA,value);
	}
	mutex_unlock(&bus->lock);
	return r;
}

int mdiobus_modify(
	mii_bus*bus,int addr,int reg,uint16_t clear,uint16_t set
){
	int old,r;
	uint16_t next;
	if(unlikely(!bus||!bus->read||!bus->write||addr<0||
	   addr>=PHY_MAX_ADDR||reg<0||reg>0xffff))return -EINVAL;
	if((r=mutex_lock(&bus->lock))!=0)return -r;
	if(bus->unregistering){r=-ENODEV;goto done;}
	if((old=mdiobus_read_unlocked(bus,addr,reg))<0){r=old;goto done;}
	next=(uint16_t)(((uint16_t)old&~clear)|set);
	if((uint16_t)old==next)r=0;
	else r=mdiobus_write_unlocked(bus,addr,reg,next);
	done:
	mutex_unlock(&bus->lock);
	return r;
}

static bool mdio_phy_id_valid(uint32_t id){
	return id!=0&&id!=UINT32_MAX&&id!=0xffff0000U&&id!=0x0000ffffU;
}

static int mdio_read_phy_id_c22(mii_bus*bus,int addr,uint32_t*out){
	int high=mdiobus_read(bus,addr,MII_PHYSID1);
	int low;
	if(high<0)return high;
	if((low=mdiobus_read(bus,addr,MII_PHYSID2))<0)return low;
	*out=((uint32_t)(uint16_t)high<<16)|(uint16_t)low;
	return mdio_phy_id_valid(*out)?0:-ENODEV;
}

static int mdio_read_phy_id_c45(
	mii_bus*bus,int addr,uint32_t*out,uint32_t*devices
){
	int high,low,devs1,devs2;
	if((devs1=mdiobus_read_c45(bus,addr,MDIO_MMD_PMAPMD,MDIO_DEVS1))<0)
		return devs1;
	if((devs2=mdiobus_read_c45(bus,addr,MDIO_MMD_PMAPMD,MDIO_DEVS2))<0)
		return devs2;
	*devices=(uint32_t)(uint16_t)devs1|((uint32_t)(uint16_t)devs2<<16);
	if(!*devices||*devices==UINT32_MAX)return -ENODEV;
	if((high=mdiobus_read_c45(bus,addr,MDIO_MMD_PMAPMD,MDIO_DEVID1))<0)
		return high;
	if((low=mdiobus_read_c45(bus,addr,MDIO_MMD_PMAPMD,MDIO_DEVID2))<0)
		return low;
	*out=((uint32_t)(uint16_t)high<<16)|(uint16_t)low;
	return mdio_phy_id_valid(*out)?0:-ENODEV;
}

static int mdio_add_phy(mii_bus*bus,int addr,const of_node*node){
	phy_device*phydev;
	uint32_t id,devices=0;
	irq_type type=IRQ_TYPE_NONE;
	unsigned irq=IRQ_SPURIOUS;
	bool is_c45=false;
	int r;
	if(bus->phy_map[addr])return 0;
	if((r=mdio_read_phy_id_c22(bus,addr,&id))<0){
		if((r=mdio_read_phy_id_c45(bus,addr,&id,&devices))<0)return r;
		is_c45=true;
	}
	if(unlikely(!(phydev=phy_device_create(bus,addr,id))))return -ENOMEM;
	phydev->is_c45=is_c45;
	phydev->c45_devices=devices;
	if(node){
		phydev->of_node=*node;
		if(of_irq_get((of_node*)node,0,&irq,&type)==0){
			phydev->irq=irq;
			phydev->irq_type=type;
		}
	}
	bus->phy_map[addr]=phydev;
	return 0;
}

static void mdio_scan_of(mii_bus*bus){
	fdt tree=of_node_get_fdt(&bus->of_node);
	int child;
	if(!tree)return;
	fdt_for_each_subnode(child,tree,bus->of_node.node){
		of_node node={.fdt=bus->of_node.fdt,.node=child};
		uint32_t addr;
		if(!of_is_enabled(&node)||of_read_u32(&node,"reg",&addr)<0||
		   addr>=PHY_MAX_ADDR||(bus->phy_mask&BIT(addr)))continue;
		(void)mdio_add_phy(bus,(int)addr,&node);
	}
}

int mdiobus_register(mii_bus*bus){
	mii_bus*it;
	int r=0;
	if(unlikely(!bus||
	   ((!bus->read||!bus->write)&&(!bus->read_c45||!bus->write_c45))))
		RET(EINVAL);
	if(!bus->name[0])strlcpy(bus->name,"MDIO bus",sizeof(bus->name));
	if(!bus->id[0])snprintf(bus->id,sizeof(bus->id),"mdio-%p",bus);
	if(bus->unregistering)RET(ENODEV);
	if(bus->reset){
		if((r=mutex_lock(&bus->lock))!=0)return r;
		r=bus->reset(bus);
		mutex_unlock(&bus->lock);
		if(r)RET(r<0?-r:r);
	}
	spinlock_lock(&mdio_lock);
	for(it=mdio_buses;it;it=it->next)
		if(it==bus||!strcmp(it->id,bus->id))break;
	if(it||bus->registered){spinlock_unlock(&mdio_lock);RET(EEXIST);}
	bus->next=mdio_buses;
	mdio_buses=bus;
	bus->registered=true;
	spinlock_unlock(&mdio_lock);
	mdio_scan_of(bus);
	for(int addr=0;addr<PHY_MAX_ADDR;addr++){
		if((bus->phy_mask&BIT(addr))||bus->phy_map[addr])continue;
		(void)mdio_add_phy(bus,addr,NULL);
	}
	return 0;
}

int mdiobus_unregister(mii_bus*bus){
	mii_bus**at;
	if(unlikely(!bus))RET(EINVAL);
	spinlock_lock(&mdio_lock);
	for(at=&mdio_buses;*at&&*at!=bus;at=&(*at)->next);
	if(!*at){spinlock_unlock(&mdio_lock);RET(ENOENT);}
	*at=bus->next;
	bus->next=NULL;
	bus->registered=false;
	spinlock_unlock(&mdio_lock);
	for(int addr=0;addr<PHY_MAX_ADDR;addr++)if(bus->phy_map[addr]){
		phy_device_free(bus->phy_map[addr]);
		bus->phy_map[addr]=NULL;
	}
	if(mutex_lock(&bus->lock)==0){
		bus->unregistering=true;
		mutex_unlock(&bus->lock);
	}
	return 0;
}

mii_bus*mdiobus_find(const char*id){
	mii_bus*bus;
	if(unlikely(!id))return NULL;
	spinlock_lock(&mdio_lock);
	for(bus=mdio_buses;bus&&strcmp(bus->id,id);bus=bus->next);
	if(bus)mdiobus_get(bus);
	spinlock_unlock(&mdio_lock);
	return bus;
}

phy_device*mdiobus_find_phy_by_node(const of_node*node){
	mii_bus*bus;
	phy_device*phydev=NULL;
	if(unlikely(!node))return NULL;
	spinlock_lock(&mdio_lock);
	for(bus=mdio_buses;bus&&!phydev;bus=bus->next)
		for(int addr=0;addr<PHY_MAX_ADDR;addr++){
			phy_device*candidate=bus->phy_map[addr];
			if(candidate&&candidate->of_node.fdt==node->fdt&&
			   candidate->of_node.node==node->node){
				phydev=phy_device_get(candidate);
				break;
			}
		}
	spinlock_unlock(&mdio_lock);
	return phydev;
}
