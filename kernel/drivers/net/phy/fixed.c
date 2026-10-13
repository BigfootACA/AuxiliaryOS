/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/phy.h>

phy_device*fixed_phy_create(
	net_device*dev,int speed,bool full_duplex,bool pause,bool asym_pause,
	void(*adjust_link)(net_device*,phy_device*)
){
	phy_device*phydev;
	if(!dev||speed<=0){
		SETERR(EINVAL);
		return NULL;
	}
	if(!(phydev=zalloc(sizeof(*phydev))))return NULL;
	mutex_init(&phydev->lock,"fixed-phy-control");
	spinlock_init(&phydev->state_lock);
	phydev->state_wait=(wait_queue)wait_queue_initiator("fixed-phy-state");
	atomic_set(&phydev->refs,1);
	phydev->irq=IRQ_SPURIOUS;
	phydev->irq_type=IRQ_TYPE_NONE;
	phydev->fixed=true;
	phydev->link=true;
	phydev->speed=speed;
	phydev->duplex=full_duplex?DUPLEX_FULL:DUPLEX_HALF;
	phydev->pause=pause;
	phydev->asym_pause=asym_pause;
	phydev->autoneg=false;
	if(!(phydev->attached_dev=netdev_get(dev))){
		phy_device_put(phydev);
		SETERR(ENODEV);
		return NULL;
	}
	phydev->adjust_link=adjust_link;
	return phydev;
}
