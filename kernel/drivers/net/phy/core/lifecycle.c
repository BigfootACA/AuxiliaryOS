/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Ethernet PHY connection, device-tree and runtime lifecycle management.
 */

#define TAG "phylib"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/phy.h>
#include"phylib.h"

int phy_disconnect(phy_device*phydev){
	phy_driver*driver;
	net_device*dev;
	int r;
	if(!phydev)return EINVAL;
	if((r=mutex_lock_uninterruptible(&phydev->lock))!=0)return r;
	if(phydev->disconnecting){
		mutex_unlock(&phydev->lock);
		return EBUSY;
	}
	phydev->disconnecting=true;
	mutex_unlock(&phydev->lock);
	if((r=phy_stop(phydev))!=0){
		if(mutex_lock_uninterruptible(&phydev->lock)==0){
			phydev->disconnecting=false;
			mutex_unlock(&phydev->lock);
		}
		return r;
	}
	if((r=mutex_lock_uninterruptible(&phydev->lock))!=0)return r;
	dev=phydev->attached_dev;
	driver=phydev->drv;
	if(driver&&driver->remove)driver->remove(phydev);
	phydev->attached_dev=NULL;
	phydev->adjust_link=NULL;
	phydev->adjust_link_data=NULL;
	phydev->drv=NULL;
	phydev->disconnecting=false;
	mutex_unlock(&phydev->lock);
	if(dev)netdev_put(dev);
	phy_driver_put(driver);
	return 0;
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

static phy_device *of_fixed_phy_create(of_node *mac, net_device *dev,
									  void (*adjust_link)(net_device *, phy_device *),
									  bool *present)
{
	fdt tree = of_node_get_fdt(mac);
	of_node fixed;
	uint32_t speed;
	int node;

	if (present)
		*present = false;
	if (!tree)
		return NULL;
	node = fdt_subnode_offset(tree, mac->node, "fixed-link");
	if (node < 0)
		return NULL;
	if (present)
		*present = true;
	fixed = (of_node) {.fdt = mac->fdt, .node = node};
	if (!of_is_enabled(&fixed)) {
		SETERR(ENODEV);
		return NULL;
	}
	if (of_read_u32(&fixed, "speed", &speed) < 0 || !speed) {
		SETERR(EINVAL);
		return NULL;
	}
	return fixed_phy_create(dev, (int)speed, of_property_present(&fixed, "full-duplex"),
		of_property_present(&fixed, "pause"), of_property_present(&fixed, "asym-pause"),
		adjust_link);
}

phy_device *of_phy_connect_node(const of_node *firmware, net_device *dev, mii_bus *bus,
							   void (*adjust_link)(net_device *, phy_device *))
{
	of_node consumer, node;
	phy_device *phydev = NULL;
	phy_interface_t mode;
	uint32_t phandle = 0;
	bool explicit_phy = false, fixed_present = false;
	int count;

	if (!firmware || !dev) {
		SETERR(EINVAL);
		return NULL;
	}
	consumer = *firmware;
	mode = of_get_phy_mode(&consumer);
	phydev = of_fixed_phy_create(&consumer, dev, adjust_link, &fixed_present);
	if (phydev) {
		phydev->interface = mode;
		return phydev;
	}
	if (fixed_present)
		return NULL;
	if (of_property_present(&consumer, "phy-handle")) {
		explicit_phy = true;
		if (of_read_u32(&consumer, "phy-handle", &phandle) < 0 || !phandle) {
			SETERR(EINVAL);
			return NULL;
		}
	} else if (of_property_present(&consumer, "phy")) {
		explicit_phy = true;
		if (of_read_u32(&consumer, "phy", &phandle) < 0 || !phandle) {
			SETERR(EINVAL);
			return NULL;
		}
	}
	if (explicit_phy) {
		if (of_find_node_by_phandle(&consumer, phandle, &node)) {
			SETERR(ENODEV);
			return NULL;
		}
		if (bus)
			phydev = mdiobus_find_phy_by_node_on_bus(bus, &node);
		if (!phydev)
			phydev = mdiobus_find_phy_by_node(&node);
		/* An explicit handle cannot select an unrelated PHY. */
		if (!phydev) {
			SETERR(EPROBE_DEFER);
			return NULL;
		}
	}
	if (!phydev && of_property_present(&consumer, "fixed-link")) {
		uint32_t duplex = 0, speed = 0, pause = 0, asym = 0;

		count = of_count_u32(&consumer, "fixed-link");
		if (count < 5) {
			SETERR(EINVAL);
			return NULL;
		}
		(void)of_read_u32_index(&consumer, "fixed-link", 1, &duplex);
		(void)of_read_u32_index(&consumer, "fixed-link", 2, &speed);
		(void)of_read_u32_index(&consumer, "fixed-link", 3, &pause);
		(void)of_read_u32_index(&consumer, "fixed-link", 4, &asym);
		phydev = fixed_phy_create(dev, (int)speed, duplex != 0, pause != 0, asym != 0, adjust_link);
		if (phydev)
			phydev->interface = mode;
		return phydev;
	}
	if (!phydev && !explicit_phy && bus)
		phydev = mdiobus_get_single_phy(bus);
	if (!phydev) {
		SETERR(ENODEV);
		return NULL;
	}
	if (phy_connect_direct(dev, phydev, adjust_link, mode)) {
		phy_device_put(phydev);
		return NULL;
	}
	return phydev;
}

phy_device *of_phy_connect(device *mac, net_device *dev, mii_bus *bus,
						   void (*adjust_link)(net_device *, phy_device *))
{
	if (!mac) {
		SETERR(EINVAL);
		return NULL;
	}
	return of_phy_connect_node(&mac->of, dev, bus, adjust_link);
}

int phy_start(phy_device*phydev){
	int r,code,join_r;
	task*worker;
	uintn_t flags;
	if(unlikely(!phydev))RET(EINVAL);
	if((r=mutex_lock(&phydev->lock))!=0)return r;
	if(phydev->disconnecting||!phydev->attached_dev){
		mutex_unlock(&phydev->lock);
		RET(ENODEV);
	}
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(phydev->started){
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	phydev->stopping=false;
	phydev->suspended=false;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if(!phydev->fixed){
		if(phydev->drv&&phydev->drv->soft_reset)
			r=phydev->drv->soft_reset(phydev);
		else r=genphy_soft_reset(phydev);
		if(r<0){
			r=-r;
			goto fail_unlock;
		}
		if(phydev->drv&&phydev->drv->config_init&&(r=phydev->drv->config_init(phydev))<0){
			r=-r;
			goto fail_unlock;
		}
		if(phydev->drv&&phydev->drv->config_aneg)
			r=phydev->drv->config_aneg(phydev);
		else r=genphy_config_aneg(phydev);
		if(r<0){
			r=-r;
			goto fail_unlock;
		}
		(void)phy_read_status(phydev);
	}
	phy_adjust(phydev);
	if(phydev->fixed){
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		phydev->started=true;
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	worker=task_create_kernel_ex("phy-state",phy_state_machine,phydev,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker)){
		r=ENOMEM;
		goto fail_unlock;
	}
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	phydev->state_task=worker;
	phydev->started=true;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if(unlikely((r=task_start(worker))!=0)){
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		phydev->state_task=NULL;
		phydev->started=false;
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		task_free(worker);
		goto fail_unlock;
	}
	if(phydev->irq!=IRQ_SPURIOUS&&phydev->drv&&phydev->drv->config_intr&&phydev->drv->handle_interrupt){
		if((r=irq_register(phydev->irq,phy_interrupt,phydev,"ethernet-phy"))!=0)
			goto fail_worker;
		if(phydev->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(phydev->irq,phydev->irq_type))!=0){
			irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
			goto fail_worker;
		}
		irq_disable(phydev->irq);
		if((r=phydev->drv->config_intr(phydev,true))<0){
			(void)phydev->drv->config_intr(phydev,false);
			irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
			r=-r;
			goto fail_worker;
		}
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		phydev->irq_registered=true;
		phydev->interrupts_enabled=true;
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		irq_enable(phydev->irq);
	}
	mutex_unlock(&phydev->lock);
	return 0;
	fail_worker:
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	phydev->stopping=true;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if((join_r=task_join(worker,&code))!=0){
		r=join_r;
		goto fail_unlock;
	}
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	phydev->state_task=NULL;
	phydev->started=false;
	phydev->stopping=false;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	fail_unlock:
	mutex_unlock(&phydev->lock);
	return r;
}

int phy_stop(phy_device*phydev){
	task*worker;
	int code,r;
	uintn_t flags;
	if(unlikely(!phydev))RET(EINVAL);
	if((r=mutex_lock_uninterruptible(&phydev->lock))!=0)return r;
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(!phydev->started){
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	if(phydev->state_task==task_current()){
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		RET(EDEADLK);
	}
	phydev->stopping=true;
	worker=phydev->state_task;
	wait_queue_wake_all(&phydev->state_wait);
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if(phydev->irq_registered){
		irq_disable(phydev->irq);
		if(phydev->drv&&phydev->drv->config_intr)
			(void)phydev->drv->config_intr(phydev,false);
		(void)irq_unregister_handler(phydev->irq,phy_interrupt,phydev);
	}
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	phydev->irq_registered=false;
	phydev->interrupts_enabled=false;
	phydev->irq_pending=false;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if(worker&&(r=task_join(worker,&code))!=0){
		mutex_unlock(&phydev->lock);
		return r;
	}
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	phydev->state_task=NULL;
	phydev->started=false;
	phydev->stopping=false;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	mutex_unlock(&phydev->lock);
	return 0;
}

int phy_suspend(phy_device*phydev){
	int r=0;
	uintn_t flags;
	if(unlikely(!phydev))RET(EINVAL);
	CHKRET(mutex_lock(&phydev->lock));
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(phydev->suspended){
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	phydev->suspended=true;
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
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
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		phydev->suspended=false;
		phydev->irq_pending=true;
		wait_queue_wake_all(&phydev->state_wait);
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	}
	mutex_unlock(&phydev->lock);
	if(r<0)return SETERR(-r);
	return r;
}

int phy_resume(phy_device*phydev){
	int r=0;
	uintn_t flags;
	if(unlikely(!phydev))RET(EINVAL);
	CHKRET(mutex_lock(&phydev->lock));
	flags=spinlock_lock_irqsave(&phydev->state_lock);
	if(!phydev->suspended){
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		mutex_unlock(&phydev->lock);
		return 0;
	}
	spinlock_unlock_irqrestore(&phydev->state_lock,flags);
	if(phydev->drv&&phydev->drv->resume)r=phydev->drv->resume(phydev);
	else if(!phydev->fixed)r=phy_modify(phydev,MII_BMCR,BMCR_PDOWN,0);
	if(!r&&phydev->irq_registered&&phydev->drv&&phydev->drv->config_intr)
		r=phydev->drv->config_intr(phydev,true);
	if(!r){
		flags=spinlock_lock_irqsave(&phydev->state_lock);
		phydev->suspended=false;
		phydev->irq_pending=true;
		wait_queue_wake_all(&phydev->state_wait);
		spinlock_unlock_irqrestore(&phydev->state_lock,flags);
		if(phydev->irq_registered)irq_enable(phydev->irq);
	}
	mutex_unlock(&phydev->lock);
	if(r<0)return SETERR(-r);
	return r;
}
