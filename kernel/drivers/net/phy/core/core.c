/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Ethernet PHY driver registry, generic Clause 22 helpers and state machine.
 */

#define TAG "phylib"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/phy.h>
#include"phylib.h"

static spinlock phy_driver_lock=spinlock_initiator;
static phy_driver*phy_drivers;

static const char*const phy_interface_names[PHY_INTERFACE_MODE_MAX]={
	[PHY_INTERFACE_MODE_NA]="",
	[PHY_INTERFACE_MODE_INTERNAL]="internal",
	[PHY_INTERFACE_MODE_MII]="mii",
	[PHY_INTERFACE_MODE_GMII]="gmii",
	[PHY_INTERFACE_MODE_SGMII]="sgmii",
	[PHY_INTERFACE_MODE_TBI]="tbi",
	[PHY_INTERFACE_MODE_REVMII]="rev-mii",
	[PHY_INTERFACE_MODE_RMII]="rmii",
	[PHY_INTERFACE_MODE_REVRMII]="rev-rmii",
	[PHY_INTERFACE_MODE_RGMII]="rgmii",
	[PHY_INTERFACE_MODE_RGMII_ID]="rgmii-id",
	[PHY_INTERFACE_MODE_RGMII_RXID]="rgmii-rxid",
	[PHY_INTERFACE_MODE_RGMII_TXID]="rgmii-txid",
	[PHY_INTERFACE_MODE_RTBI]="rtbi",
	[PHY_INTERFACE_MODE_SMII]="smii",
	[PHY_INTERFACE_MODE_XGMII]="xgmii",
	[PHY_INTERFACE_MODE_XLGMII]="xlgmii",
	[PHY_INTERFACE_MODE_MOCA]="moca",
	[PHY_INTERFACE_MODE_PSGMII]="psgmii",
	[PHY_INTERFACE_MODE_QSGMII]="qsgmii",
	[PHY_INTERFACE_MODE_TRGMII]="trgmii",
	[PHY_INTERFACE_MODE_100BASEX]="100base-x",
	[PHY_INTERFACE_MODE_1000BASEX]="1000base-x",
	[PHY_INTERFACE_MODE_2500BASEX]="2500base-x",
	[PHY_INTERFACE_MODE_5GBASER]="5gbase-r",
	[PHY_INTERFACE_MODE_RXAUI]="rxaui",
	[PHY_INTERFACE_MODE_XAUI]="xaui",
	[PHY_INTERFACE_MODE_10GBASER]="10gbase-r",
	[PHY_INTERFACE_MODE_25GBASER]="25gbase-r",
	[PHY_INTERFACE_MODE_USXGMII]="usxgmii",
	[PHY_INTERFACE_MODE_10GKR]="10gbase-kr",
	[PHY_INTERFACE_MODE_QUSGMII]="qusgmii",
	[PHY_INTERFACE_MODE_1000BASEKX]="1000base-kx",
	[PHY_INTERFACE_MODE_10G_QXGMII]="10g-qxgmii",
	[PHY_INTERFACE_MODE_50GBASER]="50gbase-r",
	[PHY_INTERFACE_MODE_LAUI]="laui",
	[PHY_INTERFACE_MODE_100GBASEP]="100gbase-p",
	[PHY_INTERFACE_MODE_MIILITE]="mii-lite",
};

phy_interface_t phy_interface_by_name(const char*name){
	if(!name)return PHY_INTERFACE_MODE_NA;
	for(unsigned i=0;i<PHY_INTERFACE_MODE_MAX;i++)
		if(phy_interface_names[i]&&!strcmp(name,phy_interface_names[i]))
			return (phy_interface_t)i;
	return PHY_INTERFACE_MODE_NA;
}

const char*phy_interface_name(phy_interface_t interface){
	return interface>=0&&interface<PHY_INTERFACE_MODE_MAX?
		phy_interface_names[interface]:NULL;
}

int phy_driver_register(phy_driver*driver){
	phy_driver*it;
	if(unlikely(!driver||!driver->name||(!driver->phy_id_mask&&!driver->match)))RET(EINVAL);
	spinlock_lock(&phy_driver_lock);
	for(it=phy_drivers;it;it=it->next)if(it==driver)break;
	if(it||driver->registered){
		spinlock_unlock(&phy_driver_lock);
		RET(EEXIST);
	}
	driver->next=phy_drivers;
	phy_drivers=driver;
	driver->registered=true;
	spinlock_unlock(&phy_driver_lock);
	return 0;
}

static void phy_driver_init(void){
	int r;
	FOREACH_INITDATA(INITDATA_PHY_DRIVER,i){
		const phy_driver_registration*reg=i.data->value;
		if(!reg||!reg->driver)continue;
		if(reg->prepare)reg->prepare(reg->driver);
		if((r=phy_driver_register(reg->driver))!=0&&r!=EEXIST)
			log_warn("register %s failed: %d",reg->driver->name,r);
	}
}
KERNEL_CONSTRUCTOR(phy_driver_init);

int phy_driver_unregister(phy_driver*driver){
	phy_driver**at;
	if(unlikely(!driver))RET(EINVAL);
	spinlock_lock(&phy_driver_lock);
	for(at=&phy_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&phy_driver_lock);
		RET(ENOENT);
	}
	if(driver->users){
		spinlock_unlock(&phy_driver_lock);
		RET(EBUSY);
	}
	*at=driver->next;
	driver->next=NULL;
	driver->registered=false;
	spinlock_unlock(&phy_driver_lock);
	return 0;
}

static phy_driver*phy_find_driver(phy_device*phydev){
	phy_driver*driver,*found=NULL;
	spinlock_lock(&phy_driver_lock);
	for(driver=phy_drivers;driver;driver=driver->next){
		if(driver->match){
			if(!driver->match(phydev))continue;
		}
		else if((phydev->phy_id&driver->phy_id_mask)!=(driver->phy_id&driver->phy_id_mask))continue;
		if(driver->fallback){
			if(!found)found=driver;
			continue;
		}
		found=driver;
		break;
	}
	if(found)found->users++;
	spinlock_unlock(&phy_driver_lock);
	return found;
}

void phy_driver_put(phy_driver*driver){
	if(!driver)return;
	spinlock_lock(&phy_driver_lock);
	WARN_ON(!driver->users);
	if(driver->users)driver->users--;
	spinlock_unlock(&phy_driver_lock);
}

phy_device*phy_device_create(mii_bus*bus,int addr,uint32_t phy_id){
	phy_device*phydev;
	if(unlikely(!bus||addr<0||addr>=PHY_MAX_ADDR))return NULL;
	if(unlikely(!(phydev=zalloc(sizeof(*phydev)))))return NULL;
	if(unlikely(!(phydev->dev=zalloc(sizeof(*phydev->dev))))){
		free(phydev);
		return NULL;
	}
	mutex_init(&phydev->lock,"phy-control");
	spinlock_init(&phydev->state_lock);
	phydev->state_wait=(wait_queue)wait_queue_initiator("phy-state");
	atomic_set(&phydev->refs,1);
	phydev->bus=mdiobus_get(bus);
	phydev->dev->parent=bus->parent;
	phydev->dev->status=DEVICE_STARTED;
	phydev->addr=addr;
	phydev->phy_id=phy_id;
	phydev->speed=SPEED_UNKNOWN;
	phydev->duplex=DUPLEX_UNKNOWN;
	phydev->autoneg=true;
	phydev->irq=IRQ_SPURIOUS;
	phydev->irq_type=IRQ_TYPE_NONE;
	phydev->supported=PHY_FEATURE_GBIT;
	phydev->advertising=phydev->supported;
	return phydev;
}

phy_device*phy_device_get(phy_device*phydev){
	if(phydev)atomic_inc(&phydev->refs);
	return phydev;
}

void phy_device_put(phy_device*phydev){
	if(!phydev||!atomic_dec_and_test(&phydev->refs))return;
	mdiobus_put(phydev->bus);
	free(phydev->dev);
	free(phydev);
}

int phy_device_free(phy_device*phydev){
	int r;
	if(!phydev)return 0;
	if((r=phy_disconnect(phydev))!=0)return r;
	phy_device_put(phydev);
	return 0;
}

int phy_read(phy_device*phydev,int reg){
	if(phydev)
		return mdiobus_read(phydev->bus,phydev->addr,reg);
	return -EINVAL;
}

int phy_write(phy_device*phydev,int reg,uint16_t value){
	if(phydev)
		return mdiobus_write(phydev->bus,phydev->addr,reg,value);
	return -EINVAL;
}

int phy_modify(phy_device*phydev,int reg,uint16_t clear,uint16_t set){
	if(phydev)
		return mdiobus_modify(phydev->bus,phydev->addr,reg,clear,set);
	return -EINVAL;
}

int phy_read_mmd(phy_device*phydev,int devad,uint16_t reg){
	if(phydev)
		return phydev->is_c45?
			mdiobus_read_c45(phydev->bus,phydev->addr,devad,reg):
			mdiobus_read_mmd_indirect(phydev->bus,phydev->addr,devad,reg);
	return -EINVAL;
}

int phy_write_mmd(phy_device*phydev,int devad,uint16_t reg,uint16_t value){
	if(phydev)
		return phydev->is_c45?
			mdiobus_write_c45(phydev->bus,phydev->addr,devad,reg,value):
			mdiobus_write_mmd_indirect(phydev->bus,phydev->addr,devad,reg,value);
	return -EINVAL;
}

int phy_modify_mmd(
	phy_device*phydev,int devad,uint16_t reg,uint16_t clear,uint16_t set
){
	int old;
	uint16_t next;
	if(unlikely(!phydev))return -EINVAL;
	if((old=phy_read_mmd(phydev,devad,reg))<0)return old;
	next=(uint16_t)(((uint16_t)old&~clear)|set);
	if(next==(uint16_t)old)return 0;
	return phy_write_mmd(phydev,devad,reg,next);
}

int genphy_soft_reset(phy_device*phydev){
	int value,r;
	if((r=phy_modify(phydev,MII_BMCR,0,BMCR_RESET))<0)return r;
	for(unsigned i=0;i<500;i++){
		if((value=phy_read(phydev,MII_BMCR))<0)return value;
		if(!(value&BMCR_RESET))return 0;
		task_msleep(1);
	}
	return -ETIMEDOUT;
}

static void genphy_detect_features(phy_device*phydev){
	int bmsr=phy_read(phydev,MII_BMSR),estatus;
	uint64_t features=0;
	if(bmsr<0)return;
	if(bmsr&(BMSR_10HALF|BMSR_10FULL))features|=PHY_FEATURE_10;
	if(bmsr&(BMSR_100HALF|BMSR_100FULL))features|=PHY_FEATURE_100;
	if((bmsr&BMSR_ESTATEN)&&(estatus=phy_read(phydev,MII_ESTATUS))>=0&&(estatus&(ESTATUS_1000_THALF|ESTATUS_1000_TFULL)))
		features|=PHY_FEATURE_1000;
	if(!features)features=PHY_FEATURE_10|PHY_FEATURE_100;
	features|=PHY_FEATURE_PAUSE|PHY_FEATURE_ASYM;
	if(phydev->drv&&phydev->drv->features)features&=phydev->drv->features;
	phydev->supported=features;
	phydev->advertising&=features;
	if(!phydev->advertising)phydev->advertising=features;
}

int genphy_config_aneg(phy_device*phydev){
	int advertise=ADVERTISE_CSMA,ctrl1000=0,r;
	if(unlikely(!phydev))return -EINVAL;
	if(!phydev->autoneg){
		uint16_t bmcr=phydev->duplex==DUPLEX_FULL?BMCR_FULLDPLX:0;
		if(phydev->speed==SPEED_1000)bmcr|=BMCR_SPEED1000;
		else if(phydev->speed==SPEED_100)bmcr|=BMCR_SPEED100;
		return phy_write(phydev,MII_BMCR,bmcr);
	}
	if(phydev->advertising&PHY_FEATURE_10)
		advertise|=ADVERTISE_10HALF|ADVERTISE_10FULL;
	if(phydev->advertising&PHY_FEATURE_100)
		advertise|=ADVERTISE_100HALF|ADVERTISE_100FULL;
	if(phydev->advertising&PHY_FEATURE_PAUSE)advertise|=ADVERTISE_PAUSE_CAP;
	if(phydev->advertising&PHY_FEATURE_ASYM)advertise|=ADVERTISE_PAUSE_ASYM;
	if(phydev->advertising&PHY_FEATURE_1000)
		ctrl1000=ADVERTISE_1000HALF|ADVERTISE_1000FULL;
	uint16_t mask=ADVERTISE_ALL|ADVERTISE_100BASE4|ADVERTISE_PAUSE_CAP|ADVERTISE_PAUSE_ASYM;
	if((r=phy_modify(phydev,MII_ADVERTISE,mask,(uint16_t)advertise&mask))<0)return r;
	if(phydev->supported&PHY_FEATURE_1000)
		if((r=phy_write(phydev,MII_CTRL1000,(uint16_t)ctrl1000))<0)return r;
	return phy_modify(
		phydev,MII_BMCR,BMCR_ISOLATE|BMCR_PDOWN,
		BMCR_ANENABLE|BMCR_ANRESTART
	);
}

int genphy_read_status(phy_device*phydev){
	int bmsr,bmcr,lpa=0,adv=0,stat1000=0,ctrl1000=0;
	if(unlikely(!phydev))return -EINVAL;
	/* BMSR link is latch-low; the second read is the current state. */
	if((bmsr=phy_read(phydev,MII_BMSR))<0)return bmsr;
	if((bmsr=phy_read(phydev,MII_BMSR))<0)return bmsr;
	phydev->link=!!(bmsr&BMSR_LSTATUS);
	phydev->autoneg_complete=!!(bmsr&BMSR_ANEGCOMPLETE);
	phydev->pause=phydev->asym_pause=false;
	if(!phydev->link){
		phydev->speed=SPEED_UNKNOWN;
		phydev->duplex=DUPLEX_UNKNOWN;
		return 0;
	}
	if((bmcr=phy_read(phydev,MII_BMCR))<0)return bmcr;
	phydev->autoneg=!!(bmcr&BMCR_ANENABLE);
	if(!phydev->autoneg){
		phydev->speed=(bmcr&BMCR_SPEED1000)?SPEED_1000:
			((bmcr&BMCR_SPEED100)?SPEED_100:SPEED_10);
		phydev->duplex=(bmcr&BMCR_FULLDPLX)?DUPLEX_FULL:DUPLEX_HALF;
		return 0;
	}
	if((lpa=phy_read(phydev,MII_LPA))<0)return lpa;
	if((adv=phy_read(phydev,MII_ADVERTISE))<0)return adv;
	if(phydev->supported&PHY_FEATURE_1000){
		stat1000=phy_read(phydev,MII_STAT1000);
		ctrl1000=phy_read(phydev,MII_CTRL1000);
		if(stat1000<0||ctrl1000<0)return stat1000<0?stat1000:ctrl1000;
	}
	if((stat1000&LPA_1000FULL)&&(ctrl1000&ADVERTISE_1000FULL)){
		phydev->speed=SPEED_1000;
		phydev->duplex=DUPLEX_FULL;
	}else if((stat1000&LPA_1000HALF)&&(ctrl1000&ADVERTISE_1000HALF)){
		phydev->speed=SPEED_1000;
		phydev->duplex=DUPLEX_HALF;
	}else if((lpa&adv&LPA_100FULL)){
		phydev->speed=SPEED_100;
		phydev->duplex=DUPLEX_FULL;
	}else if((lpa&adv&LPA_100HALF)){
		phydev->speed=SPEED_100;
		phydev->duplex=DUPLEX_HALF;
	}else if((lpa&adv&LPA_10FULL)){
		phydev->speed=SPEED_10;
		phydev->duplex=DUPLEX_FULL;
	}else{
		phydev->speed=SPEED_10;
		phydev->duplex=DUPLEX_HALF;
	}
	if(phydev->duplex==DUPLEX_FULL){
		phydev->pause=!!((adv&ADVERTISE_PAUSE_CAP)&&(lpa&LPA_PAUSE_CAP));
		phydev->asym_pause=!!((adv&ADVERTISE_PAUSE_ASYM)&&
			(lpa&(LPA_PAUSE_CAP|LPA_PAUSE_ASYM)));
	}
	return 0;
}

int phy_read_status(phy_device*phydev){
	if(phydev->fixed)return 0;
	if(phydev->drv&&phydev->drv->read_status)
		return phydev->drv->read_status(phydev);
	return genphy_read_status(phydev);
}

void phy_adjust(phy_device*phydev){
	if(phydev->adjust_link&&phydev->attached_dev)
		phydev->adjust_link(phydev->attached_dev,phydev);
	else if(phydev->attached_dev)
		(void)netdev_set_carrier(phydev->attached_dev,phydev->link);
}

void phy_trigger_machine(phy_device*phydev){
	uintn_t flags;
	if(!phydev)return;
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(phydev->started&&!phydev->stopping)phydev->irq_pending=true;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
}

bool phy_interrupt(unsigned irq,void*arg){
	phy_device*phydev=arg;
	bool handled=false;
	uintn_t flags;
	if(!phydev)return false;
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(phydev->started&&!phydev->stopping&&phydev->irq_registered&&irq==phydev->irq){
		phydev->irq_pending=true;
		irq_disable(irq);
		wait_queue_wake_all(&phydev->state_wait);
		handled=true;
	}
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	return handled;
}

int phy_state_machine(void*arg){
	phy_device*phydev=arg;
	bool old_link,pending,suspended,enable_irq;
	int old_speed,old_duplex;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&phydev->state_lock);
		if(phydev->stopping){
			spinlock_unlock_irqrestore(&phydev->state_lock,flags);
			break;
		}
		old_link=phydev->link;
		old_speed=phydev->speed;
		old_duplex=phydev->duplex;
		pending=phydev->irq_pending;
		phydev->irq_pending=false;
		suspended=phydev->suspended;
		enable_irq=phydev->irq_registered&&phydev->interrupts_enabled;
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		if(!suspended&&pending&&phydev->drv&&phydev->drv->handle_interrupt)
			(void)phydev->drv->handle_interrupt(phydev);
		if(!suspended&&phy_read_status(phydev)>=0&&(old_link!=phydev->link||old_speed!=phydev->speed||old_duplex!=phydev->duplex))phy_adjust(phydev);
		/* Re-enable and register the wait while holding the predicate lock.
		 * An IRQ in this interval either leaves irq_pending set for the
		 * condition check or wakes the waiter after it is registered. */
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		if(pending&&enable_irq&&!phydev->stopping&&!phydev->suspended&&phydev->irq_registered&&phydev->interrupts_enabled)
			irq_enable(phydev->irq);
		if(!phydev->stopping&&!phydev->irq_pending){
			// where a kexec or firmware handoff can freeze it, holding nothing but the state lock it gives up
			(void)sched_handoff_wait(
				&phydev->state_wait,&phydev->state_lock,&flags,
				phydev->irq_registered?5000:200
			);
		}
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	}
	return 0;
}

int phy_connect_direct(
	net_device*dev,phy_device*phydev,
	void(*adjust_link)(net_device*,phy_device*),phy_interface_t interface
){
	phy_driver*driver=NULL;
	net_device*held=NULL;
	int r=0;
	if(unlikely(!dev||!phydev))RET(EINVAL);
	if((r=mutex_lock(&phydev->lock))!=0)return r;
	if(phydev->disconnecting){
		mutex_unlock(&phydev->lock);
		RET(EBUSY);
	}
	if(phydev->attached_dev&&phydev->attached_dev!=dev){
		mutex_unlock(&phydev->lock);
		RET(EBUSY);
	}
	if(phydev->attached_dev==dev){
		phydev->adjust_link=adjust_link;
		phydev->interface=interface;
		mutex_unlock(&phydev->lock);
		return 0;
	}
	if(!phydev->fixed){
		driver=phy_find_driver(phydev);
		phydev->drv=driver;
		genphy_detect_features(phydev);
		if(driver&&driver->probe&&(r=driver->probe(phydev))<0){
			if(driver->remove)driver->remove(phydev);
			phydev->drv=NULL;
			phy_driver_put(driver);
			mutex_unlock(&phydev->lock);
			RET(-r);
		}
	}
	if(unlikely(!(held=netdev_get(dev)))){
		if(driver&&driver->remove)driver->remove(phydev);
		phydev->drv=NULL;
		phy_driver_put(driver);
		mutex_unlock(&phydev->lock);
		RET(ENODEV);
	}
	phydev->attached_dev=held;
	phydev->adjust_link=adjust_link;
	phydev->interface=interface;
	mutex_unlock(&phydev->lock);
	return 0;
}
