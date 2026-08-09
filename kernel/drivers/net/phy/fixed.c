/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/netdevice.h>
#include<kernel/net/phy.h>

phy_device*fixed_phy_create(
	net_device*dev,int speed,bool full_duplex,bool pause,bool asym_pause,
	void(*adjust_link)(net_device*,phy_device*)
){
	phy_device*phydev;
	if(!dev||speed<=0){SETERR(EINVAL);return NULL;}
	if(!(phydev=zalloc(sizeof(*phydev))))return NULL;
	spinlock_init(&phydev->lock);
	phydev->fixed=true;
	phydev->link=true;
	phydev->speed=speed;
	phydev->duplex=full_duplex?DUPLEX_FULL:DUPLEX_HALF;
	phydev->pause=pause;
	phydev->asym_pause=asym_pause;
	phydev->autoneg=false;
	phydev->attached_dev=dev;
	phydev->adjust_link=adjust_link;
	return phydev;
}
