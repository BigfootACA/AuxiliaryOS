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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/driver.h>
#include<kernel/netdevice.h>
#include<kernel/net/phy.h>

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
	if(unlikely(!driver||!driver->name||
	   (!driver->phy_id_mask&&!driver->match)))RET(EINVAL);
	spinlock_lock(&phy_driver_lock);
	for(it=phy_drivers;it;it=it->next)if(it==driver)break;
	if(it||driver->registered){spinlock_unlock(&phy_driver_lock);RET(EEXIST);}
	driver->next=phy_drivers;
	phy_drivers=driver;
	driver->registered=true;
	spinlock_unlock(&phy_driver_lock);
	return 0;
}

int phy_driver_unregister(phy_driver*driver){
	phy_driver**at;
	if(unlikely(!driver))RET(EINVAL);
	spinlock_lock(&phy_driver_lock);
	for(at=&phy_drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){spinlock_unlock(&phy_driver_lock);RET(ENOENT);}
	if(driver->users){spinlock_unlock(&phy_driver_lock);RET(EBUSY);}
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
		if(driver->match){if(!driver->match(phydev))continue;}
		else if((phydev->phy_id&driver->phy_id_mask)!=
		        (driver->phy_id&driver->phy_id_mask))continue;
		found=driver;
		found->users++;
		break;
	}
	spinlock_unlock(&phy_driver_lock);
	return found;
}

static void phy_driver_put(phy_driver*driver){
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
	mutex_init(&phydev->lock,"phy-control");
	spinlock_init(&phydev->state_lock);
	phydev->state_wait=(wait_queue)wait_queue_initiator("phy-state");
	atomic_set(&phydev->refs,1);
	phydev->bus=mdiobus_get(bus);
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
	free(phydev);
}

void phy_device_free(phy_device*phydev){
	if(!phydev)return;
	(void)phy_stop(phydev);
	phy_disconnect(phydev);
	phy_device_put(phydev);
}

int phy_read(phy_device*phydev,int reg){
	return phydev?mdiobus_read(phydev->bus,phydev->addr,reg):-EINVAL;
}

int phy_write(phy_device*phydev,int reg,uint16_t value){
	return phydev?mdiobus_write(phydev->bus,phydev->addr,reg,value):-EINVAL;
}

int phy_modify(phy_device*phydev,int reg,uint16_t clear,uint16_t set){
	return phydev?mdiobus_modify(
		phydev->bus,phydev->addr,reg,clear,set
	):-EINVAL;
}

int phy_read_mmd(phy_device*phydev,int devad,uint16_t reg){
	return phydev?mdiobus_read_c45(
		phydev->bus,phydev->addr,devad,reg
	):-EINVAL;
}

int phy_write_mmd(phy_device*phydev,int devad,uint16_t reg,uint16_t value){
	return phydev?mdiobus_write_c45(
		phydev->bus,phydev->addr,devad,reg,value
	):-EINVAL;
}

int phy_modify_mmd(
	phy_device*phydev,int devad,uint16_t reg,uint16_t clear,uint16_t set
){
	int old;
	uint16_t next;
	if(unlikely(!phydev))return -EINVAL;
	if((old=phy_read_mmd(phydev,devad,reg))<0)return old;
	next=(uint16_t)(((uint16_t)old&~clear)|set);
	return next==(uint16_t)old?0:phy_write_mmd(phydev,devad,reg,next);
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
	if((bmsr&BMSR_ESTATEN)&&(estatus=phy_read(phydev,MII_ESTATUS))>=0&&
	   (estatus&(ESTATUS_1000_THALF|ESTATUS_1000_TFULL)))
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
	if((r=phy_write(phydev,MII_ADVERTISE,(uint16_t)advertise))<0)return r;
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
	if((stat1000&LPA_1000FULL)&&(ctrl1000&ADVERTISE_1000FULL))
		phydev->speed=SPEED_1000,phydev->duplex=DUPLEX_FULL;
	else if((stat1000&LPA_1000HALF)&&(ctrl1000&ADVERTISE_1000HALF))
		phydev->speed=SPEED_1000,phydev->duplex=DUPLEX_HALF;
	else if((lpa&adv&LPA_100FULL))
		phydev->speed=SPEED_100,phydev->duplex=DUPLEX_FULL;
	else if((lpa&adv&LPA_100HALF))
		phydev->speed=SPEED_100,phydev->duplex=DUPLEX_HALF;
	else if((lpa&adv&LPA_10FULL))
		phydev->speed=SPEED_10,phydev->duplex=DUPLEX_FULL;
	else phydev->speed=SPEED_10,phydev->duplex=DUPLEX_HALF;
	if(phydev->duplex==DUPLEX_FULL){
		phydev->pause=!!((adv&ADVERTISE_PAUSE_CAP)&&(lpa&LPA_PAUSE_CAP));
		phydev->asym_pause=!!((adv&ADVERTISE_PAUSE_ASYM)&&
			(lpa&(LPA_PAUSE_CAP|LPA_PAUSE_ASYM)));
	}
	return 0;
}

static int phy_read_status(phy_device*phydev){
	if(phydev->fixed)return 0;
	if(phydev->drv&&phydev->drv->read_status)
		return phydev->drv->read_status(phydev);
	return genphy_read_status(phydev);
}

static void phy_adjust(phy_device*phydev){
	if(phydev->adjust_link&&phydev->attached_dev)
		phydev->adjust_link(phydev->attached_dev,phydev);
	else if(phydev->attached_dev)
		(void)netdev_set_carrier(phydev->attached_dev,phydev->link);
}

void phy_trigger_machine(phy_device*phydev){
	if(!phydev)return;
	spinlock_lock(&phydev->state_lock);
	if(phydev->started&&!phydev->stopping)phydev->irq_pending=true;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock(&phydev->state_lock);
}

static bool phy_interrupt(unsigned irq,void*arg){
	phy_device*phydev=arg;
	bool handled=false;
	if(!phydev)return false;
	spinlock_lock(&phydev->state_lock);
	if(phydev->started&&!phydev->stopping&&phydev->irq_registered&&
	   irq==phydev->irq){
		phydev->irq_pending=true;
		irq_disable(irq);
		wait_queue_wake_all(&phydev->state_wait);
		handled=true;
	}
	spinlock_unlock(&phydev->state_lock);
	return handled;
}

static int phy_state_machine(void*arg){
	phy_device*phydev=arg;
	bool old_link,pending,suspended,enable_irq;
	int old_speed,old_duplex;
	for(;;){
		spinlock_lock(&phydev->state_lock);
		if(phydev->stopping){spinlock_unlock(&phydev->state_lock);break;}
		old_link=phydev->link;
		old_speed=phydev->speed;
		old_duplex=phydev->duplex;
		pending=phydev->irq_pending;
		phydev->irq_pending=false;
		suspended=phydev->suspended;
		enable_irq=phydev->irq_registered&&phydev->interrupts_enabled;
		spinlock_unlock(&phydev->state_lock);
		if(!suspended&&pending&&phydev->drv&&phydev->drv->handle_interrupt)
			(void)phydev->drv->handle_interrupt(phydev);
		if(!suspended&&phy_read_status(phydev)>=0&&
		   (old_link!=phydev->link||old_speed!=phydev->speed||
		    old_duplex!=phydev->duplex))phy_adjust(phydev);
		if(pending&&enable_irq)irq_enable(phydev->irq);
		(void)wait_queue_wait_timeout(
			&phydev->state_wait,phydev->irq_registered?5000:200
		);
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
			phydev->drv=NULL;
			phy_driver_put(driver);
			mutex_unlock(&phydev->lock);
			RET(-r);
		}
	}
	if(unlikely(!(held=netdev_get(dev)))){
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

void phy_disconnect(phy_device*phydev){
	phy_driver*driver;
	net_device*dev;
	if(!phydev)return;
	(void)phy_stop(phydev);
	if(mutex_lock(&phydev->lock)!=0)return;
	dev=phydev->attached_dev;
	driver=phydev->drv;
	phydev->attached_dev=NULL;
	phydev->adjust_link=NULL;
	phydev->adjust_link_data=NULL;
	phydev->drv=NULL;
	mutex_unlock(&phydev->lock);
	if(dev)netdev_put(dev);
	phy_driver_put(driver);
}

static phy_device*phy_find_by_node(mii_bus*bus,const of_node*node){
	if(!bus||!node)return NULL;
	for(int addr=0;addr<PHY_MAX_ADDR;addr++){
		phy_device*phydev=bus->phy_map[addr];
		if(phydev&&phydev->of_node.fdt==node->fdt&&
		   phydev->of_node.node==node->node)return phy_device_get(phydev);
	}
	return NULL;
}

static phy_interface_t of_get_phy_mode(of_node*node){
	char*name=of_read_string(node,"phy-mode",NULL);
	phy_interface_t mode;
	if(!name)name=of_read_string(node,"phy-connection-type",NULL);
	mode=phy_interface_by_name(name);
	free(name);
	return mode;
}

static bool of_property_present(const of_node*node,const char*name){
	fdt tree;
	int length;
	return node&&(tree=of_node_get_fdt((of_node*)node))&&
		fdt_getprop(tree,node->node,name,&length)!=NULL;
}

static phy_device*of_fixed_phy_create(
	device*mac,net_device*dev,
	void(*adjust_link)(net_device*,phy_device*)
){
	fdt tree=of_node_get_fdt(&mac->of);
	of_node fixed;
	uint32_t speed;
	int node;
	if(!tree||(node=fdt_subnode_offset(tree,mac->of.node,"fixed-link"))<0)
		return NULL;
	fixed=(of_node){.fdt=mac->of.fdt,.node=node};
	if(of_read_u32(&fixed,"speed",&speed)<0||!speed)return NULL;
	return fixed_phy_create(
		dev,(int)speed,of_property_present(&fixed,"full-duplex"),
		of_property_present(&fixed,"pause"),
		of_property_present(&fixed,"asym-pause"),adjust_link
	);
}

phy_device*of_phy_connect(
	device*mac,net_device*dev,mii_bus*bus,
	void(*adjust_link)(net_device*,phy_device*)
){
	phy_device*phydev=NULL;
	phy_interface_t mode;
	of_node node;
	uint32_t phandle;
	int count;
	if(unlikely(!mac||!dev))return NULL;
	mode=of_get_phy_mode(&mac->of);
	if((phydev=of_fixed_phy_create(mac,dev,adjust_link))){
		phydev->interface=mode;
		return phydev;
	}
	if(of_read_u32(&mac->of,"phy-handle",&phandle)<0)
		(void)of_read_u32(&mac->of,"phy",&phandle);
	if(phandle&&of_find_node_by_phandle(&mac->of,phandle,&node)==0)
		phydev=bus?phy_find_by_node(bus,&node):
			mdiobus_find_phy_by_node(&node);
	if(!phydev&&(count=of_count_u32(&mac->of,"fixed-link"))>=5){
		uint32_t duplex=0,speed=0,pause=0,asym=0;
		(void)of_read_u32_index(&mac->of,"fixed-link",1,&duplex);
		(void)of_read_u32_index(&mac->of,"fixed-link",2,&speed);
		(void)of_read_u32_index(&mac->of,"fixed-link",3,&pause);
		(void)of_read_u32_index(&mac->of,"fixed-link",4,&asym);
		phydev=fixed_phy_create(
			dev,(int)speed,duplex!=0,pause!=0,asym!=0,adjust_link
		);
		if(phydev)phydev->interface=mode;
		return phydev;
	}
	if(!phydev&&bus)for(int addr=0;addr<PHY_MAX_ADDR;addr++)
		if(bus->phy_map[addr]){
			phydev=phy_device_get(bus->phy_map[addr]);
			break;
		}
	if(!phydev)return NULL;
	if(phy_connect_direct(dev,phydev,adjust_link,mode)!=0){
		phy_device_put(phydev);
		return NULL;
	}
	return phydev;
}

int phy_start(phy_device*phydev){
	int r,code;
	task*worker;
	if(unlikely(!phydev||!phydev->attached_dev))RET(EINVAL);
	if((r=mutex_lock(&phydev->lock))!=0)return r;
	spinlock_lock(&phydev->state_lock);
	if(phydev->started){
		spinlock_unlock(&phydev->state_lock);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	phydev->stopping=false,phydev->suspended=false;
	spinlock_unlock(&phydev->state_lock);
	if(!phydev->fixed){
		if(phydev->drv&&phydev->drv->soft_reset)
			r=phydev->drv->soft_reset(phydev);
		else r=genphy_soft_reset(phydev);
		if(r<0){r=-r;goto fail_unlock;}
		if(phydev->drv&&phydev->drv->config_init&&
		   (r=phydev->drv->config_init(phydev))<0){r=-r;goto fail_unlock;}
		if(phydev->drv&&phydev->drv->config_aneg)
			r=phydev->drv->config_aneg(phydev);
		else r=genphy_config_aneg(phydev);
		if(r<0){r=-r;goto fail_unlock;}
		(void)phy_read_status(phydev);
	}
	phy_adjust(phydev);
	if(phydev->fixed){
		spinlock_lock(&phydev->state_lock);
		phydev->started=true;
		spinlock_unlock(&phydev->state_lock);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	if(unlikely(!(worker=task_create_kernel(
		"phy-state",phy_state_machine,phydev
	)))){r=ENOMEM;goto fail_unlock;}
	spinlock_lock(&phydev->state_lock);
	phydev->state_task=worker;
	phydev->started=true;
	spinlock_unlock(&phydev->state_lock);
	if(unlikely((r=task_start(worker))!=0)){
		spinlock_lock(&phydev->state_lock);
		phydev->state_task=NULL;
		phydev->started=false;
		spinlock_unlock(&phydev->state_lock);
		task_free(worker);
		goto fail_unlock;
	}
	if(phydev->irq!=IRQ_SPURIOUS&&phydev->drv&&
	   phydev->drv->config_intr&&phydev->drv->handle_interrupt){
		if((r=irq_register(phydev->irq,phy_interrupt,phydev,"ethernet-phy"))!=0)
			goto fail_worker;
		if(phydev->irq_type!=IRQ_TYPE_NONE&&
		   (r=irq_set_type(phydev->irq,phydev->irq_type))!=0){
			irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
			goto fail_worker;
		}
		irq_disable(phydev->irq);
		if((r=phydev->drv->config_intr(phydev,true))<0){
			irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
			r=-r;
			goto fail_worker;
		}
		spinlock_lock(&phydev->state_lock);
		phydev->irq_registered=true;
		phydev->interrupts_enabled=true;
		spinlock_unlock(&phydev->state_lock);
		irq_enable(phydev->irq);
	}
	mutex_unlock(&phydev->lock);
	return 0;
	fail_worker:
	spinlock_lock(&phydev->state_lock);
	phydev->stopping=true;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock(&phydev->state_lock);
	(void)task_join(worker,&code);
	spinlock_lock(&phydev->state_lock);
	phydev->state_task=NULL;
	phydev->started=false;
	phydev->stopping=false;
	spinlock_unlock(&phydev->state_lock);
	fail_unlock:
	mutex_unlock(&phydev->lock);
	return r;
}

int phy_stop(phy_device*phydev){
	task*worker;
	int code,r;
	if(unlikely(!phydev))RET(EINVAL);
	if((r=mutex_lock(&phydev->lock))!=0)return r;
	spinlock_lock(&phydev->state_lock);
	if(!phydev->started){
		spinlock_unlock(&phydev->state_lock);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	phydev->stopping=true;
	worker=phydev->state_task;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock(&phydev->state_lock);
	if(phydev->irq_registered){
		irq_disable(phydev->irq);
		if(phydev->drv&&phydev->drv->config_intr)
			(void)phydev->drv->config_intr(phydev,false);
		(void)irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
	}
	if(worker)task_join(worker,&code);
	spinlock_lock(&phydev->state_lock);
	phydev->state_task=NULL;
	phydev->started=false;
	phydev->stopping=false;
	phydev->irq_registered=false;
	phydev->interrupts_enabled=false;
	phydev->irq_pending=false;
	spinlock_unlock(&phydev->state_lock);
	mutex_unlock(&phydev->lock);
	return 0;
}

int phy_suspend(phy_device*phydev){
	int r=0;
	if(unlikely(!phydev))RET(EINVAL);
	CHKRET(mutex_lock(&phydev->lock));
	spinlock_lock(&phydev->state_lock);
	if(phydev->suspended){
		spinlock_unlock(&phydev->state_lock);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	phydev->suspended=true;
	spinlock_unlock(&phydev->state_lock);
	if(phydev->irq_registered){
		irq_disable(phydev->irq);
		if(phydev->drv&&phydev->drv->config_intr)
			r=phydev->drv->config_intr(phydev,false);
	}
	if(!r&&phydev->drv&&phydev->drv->suspend)r=phydev->drv->suspend(phydev);
	else if(!r&&!phydev->fixed)r=phy_modify(phydev,MII_BMCR,0,BMCR_PDOWN);
	if(r){
		if(phydev->irq_registered){
			if(phydev->drv&&phydev->drv->config_intr)
				(void)phydev->drv->config_intr(phydev,true);
			irq_enable(phydev->irq);
		}
		spinlock_lock(&phydev->state_lock);
		phydev->suspended=false;
		phydev->irq_pending=true;
		wait_queue_wake_all(&phydev->state_wait);
		spinlock_unlock(&phydev->state_lock);
	}
	mutex_unlock(&phydev->lock);
	return r<0?SETERR(-r):r;
}

int phy_resume(phy_device*phydev){
	int r=0;
	if(unlikely(!phydev))RET(EINVAL);
	CHKRET(mutex_lock(&phydev->lock));
	spinlock_lock(&phydev->state_lock);
	if(!phydev->suspended){
		spinlock_unlock(&phydev->state_lock);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	spinlock_unlock(&phydev->state_lock);
	if(phydev->drv&&phydev->drv->resume)r=phydev->drv->resume(phydev);
	else if(!phydev->fixed)r=phy_modify(phydev,MII_BMCR,BMCR_PDOWN,0);
	if(!r&&phydev->irq_registered&&phydev->drv&&phydev->drv->config_intr)
		r=phydev->drv->config_intr(phydev,true);
	if(!r){
		spinlock_lock(&phydev->state_lock);
		phydev->suspended=false;
		phydev->irq_pending=true;
		wait_queue_wake_all(&phydev->state_wait);
		spinlock_unlock(&phydev->state_lock);
		if(phydev->irq_registered)irq_enable(phydev->irq);
	}
	mutex_unlock(&phydev->lock);
	return r<0?SETERR(-r):r;
}
