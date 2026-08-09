/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style MAC/PCS/PHY link coordinator.
 */

#define TAG "phylink"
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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/netdevice.h>
#include<kernel/net/phy.h>
#include<kernel/net/phylink.h>

struct phylink{
	mutex lock;
	phylink_config config;
	const phylink_mac_ops*ops;
	void*private;
	phy_device*phydev;
	phylink_pcs*pcs;
	phylink_link_state state;
	bool inband;
	bool started;
};

static int phylink_validate(phylink*link,phylink_link_state*state){
	int r;
	if(link->ops->validate&&(r=link->ops->validate(link->private,state))!=0)
		return r;
	if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_validate)
		return link->pcs->ops->pcs_validate(link->pcs,state);
	return 0;
}

static void phylink_state_from_phy(
	phy_device*phydev,phylink_link_state*state
){
	state->interface=phydev->interface;
	state->speed=phydev->speed;
	state->duplex=phydev->duplex;
	state->link=phydev->link;
	state->an_enabled=phydev->autoneg;
	state->an_complete=phydev->autoneg_complete;
	state->pause=phydev->pause;
	state->asym_pause=phydev->asym_pause;
}

static int phylink_apply_locked(phylink*link,phylink_link_state*next){
	bool changed,old_link=link->state.link;
	int r;
	if((r=phylink_validate(link,next))!=0)return r;
	changed=memcmp(&link->state,next,sizeof(*next))!=0;
	if(!changed)return 0;
	if(old_link&&(!next->link||next->interface!=link->state.interface)&&
	   link->ops->mac_link_down)
		link->ops->mac_link_down(link->private,&link->state);
	if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_config&&
	   (r=link->pcs->ops->pcs_config(link->pcs,next))!=0)return r;
	if(link->ops->mac_config)link->ops->mac_config(link->private,next);
	link->state=*next;
	if(next->link&&!old_link){
		if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_link_up)
			link->pcs->ops->pcs_link_up(link->pcs,next);
		if(link->ops->mac_link_up)link->ops->mac_link_up(link->private,next);
	}
	return 0;
}

static int phylink_resolve_locked(phylink*link){
	phylink_link_state state=link->state;
	if(link->phydev)phylink_state_from_phy(link->phydev,&state);
	else if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_get_state)
		link->pcs->ops->pcs_get_state(link->pcs,&state);
	else if(link->config.get_fixed_state)
		link->config.get_fixed_state(&link->config,&state);
	return phylink_apply_locked(link,&state);
}

static void phylink_phy_change(net_device*dev,phy_device*phydev){
	phylink*link=phydev?phydev->adjust_link_data:NULL;
	(void)dev;
	if(!link||mutex_lock(&link->lock)!=0)return;
	if(link->started)(void)phylink_resolve_locked(link);
	mutex_unlock(&link->lock);
}

phylink*phylink_create(
	const phylink_config*config,phy_interface_t interface,
	const phylink_mac_ops*ops,void*private
){
	phylink*link;
	char*managed;
	if(unlikely(!config||!config->dev||!config->netdev||!ops))EPRET(EINVAL);
	if(unlikely(!(link=zalloc(sizeof(*link)))))return NULL;
	mutex_init(&link->lock,"phylink");
	link->config=*config;
	link->ops=ops;
	link->private=private;
	link->state.interface=interface;
	link->state.speed=SPEED_UNKNOWN;
	link->state.duplex=DUPLEX_UNKNOWN;
	managed=of_read_string(&config->dev->of,"managed",NULL);
	link->inband=managed&&!strcmp(managed,"in-band-status");
	free(managed);
	return link;
}

void phylink_destroy(phylink*link){
	if(!link)return;
	phylink_stop(link);
	phylink_disconnect_phy(link);
	free(link);
}

int phylink_set_pcs(phylink*link,phylink_pcs*pcs){
	if(unlikely(!link))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->started){mutex_unlock(&link->lock);RET(EBUSY);}
	link->pcs=pcs;
	mutex_unlock(&link->lock);
	return 0;
}

int phylink_connect_phy(phylink*link,phy_device*phydev){
	int r;
	if(unlikely(!link||!phydev))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->phydev){mutex_unlock(&link->lock);RET(EBUSY);}
	if((r=phy_connect_direct(
		link->config.netdev,phydev,phylink_phy_change,link->state.interface
	))!=0){mutex_unlock(&link->lock);return r;}
	phydev->adjust_link_data=link;
	link->phydev=phy_device_get(phydev);
	mutex_unlock(&link->lock);
	return link->phydev?0:SETERR(ENODEV);
}

int phylink_of_phy_connect(phylink*link,mii_bus*bus){
	phy_device*phydev;
	if(unlikely(!link))RET(EINVAL);
	if(link->inband)return 0;
	phydev=of_phy_connect(
		link->config.dev,link->config.netdev,bus,phylink_phy_change
	);
	if(!phydev)return errno?:ENODEV;
	if(mutex_lock(&link->lock)!=0){
		phy_disconnect(phydev);
		phy_device_put(phydev);
		RET(EINTR);
	}
	if(link->phydev){
		mutex_unlock(&link->lock);
		phy_disconnect(phydev);
		phy_device_put(phydev);
		RET(EBUSY);
	}
	phydev->adjust_link_data=link;
	link->phydev=phydev;
	mutex_unlock(&link->lock);
	return 0;
}

void phylink_disconnect_phy(phylink*link){
	phy_device*phydev;
	if(!link||mutex_lock(&link->lock)!=0)return;
	phydev=link->phydev;
	link->phydev=NULL;
	if(phydev)phydev->adjust_link_data=NULL;
	mutex_unlock(&link->lock);
	if(phydev){
		phy_disconnect(phydev);
		phy_device_put(phydev);
	}
}

int phylink_start(phylink*link){
	phy_device*phydev;
	int r=0;
	if(unlikely(!link))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->started){mutex_unlock(&link->lock);return 0;}
	if(link->ops->mac_prepare&&
	   (r=link->ops->mac_prepare(link->private,link->state.interface))!=0)
		goto done;
	link->started=true;
	phydev=link->phydev;
	mutex_unlock(&link->lock);
	if(phydev&&(r=phy_start(phydev))!=0){
		if(mutex_lock(&link->lock)==0){
			link->started=false;
			mutex_unlock(&link->lock);
		}
		return r;
	}
	CHKRET(mutex_lock(&link->lock));
	if((r=phylink_resolve_locked(link))!=0){
		link->started=false;
		mutex_unlock(&link->lock);
		if(phydev)(void)phy_stop(phydev);
		return r;
	}
	if(link->ops->mac_finish)
		r=link->ops->mac_finish(link->private,link->state.interface);
	done:
	mutex_unlock(&link->lock);
	return r;
}

void phylink_stop(phylink*link){
	phy_device*phydev;
	phylink_link_state state;
	if(!link||mutex_lock(&link->lock)!=0)return;
	if(!link->started){mutex_unlock(&link->lock);return;}
	state=link->state;
	link->started=false;
	if(state.link&&link->ops->mac_link_down)
		link->ops->mac_link_down(link->private,&state);
	link->state.link=false;
	phydev=link->phydev;
	mutex_unlock(&link->lock);
	if(phydev)(void)phy_stop(phydev);
}

int phylink_suspend(phylink*link){
	int r=0;
	if(unlikely(!link))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->phydev)r=phy_suspend(link->phydev);
	mutex_unlock(&link->lock);
	return r;
}

int phylink_resume(phylink*link){
	int r=0;
	if(unlikely(!link))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->phydev)r=phy_resume(link->phydev);
	if(!r&&link->started)r=phylink_resolve_locked(link);
	mutex_unlock(&link->lock);
	return r;
}

int phylink_an_restart(phylink*link){
	int r;
	if(unlikely(!link))RET(EINVAL);
	CHKRET(mutex_lock(&link->lock));
	if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_an_restart)
		r=link->pcs->ops->pcs_an_restart(link->pcs);
	else if(link->phydev)r=genphy_config_aneg(link->phydev);
	else r=EOPNOTSUPP;
	mutex_unlock(&link->lock);
	return r<0?SETERR(-r):r;
}

void phylink_mac_change(phylink*link,bool up){
	phylink_link_state state;
	if(!link||mutex_lock(&link->lock)!=0)return;
	state=link->state;
	if(link->pcs&&link->pcs->ops&&link->pcs->ops->pcs_get_state)
		link->pcs->ops->pcs_get_state(link->pcs,&state);
	state.link=up;
	if(link->started)(void)phylink_apply_locked(link,&state);
	mutex_unlock(&link->lock);
}
