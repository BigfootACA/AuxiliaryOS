/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/backlight.h>

static spinlock panel_registry_lock=spinlock_initiator;
static display_panel*panels;
static display_panel_follower*panel_followers;

display_panel*display_panel_find(of_node*node){
	display_panel*it;
	if(unlikely(!node))return NULL;
	spinlock_lock(&panel_registry_lock);
	for(it=panels;it;it=it->next)if(it->registered&&it->dev&&it->dev->of.fdt==node->fdt&&it->dev->of.node==node->node)break;
	spinlock_unlock(&panel_registry_lock);
	return it;
}

static int display_panel_follower_try_attach(display_panel_follower*follower){
	display_panel*panel;
	int r=0;
	if(!follower||!follower->registered||follower->panel)return 0;
	if(!(panel=display_panel_find(&follower->panel_node)))return 0;
	CHKRET(mutex_lock(&panel->lock));
	spinlock_lock(&panel_registry_lock);
	if(!follower->registered||follower->panel)r=0;
	else if(!panel->registered)r=EPROBE_DEFER;
	else{
		follower->panel=panel,follower->next=panel->followers;
		panel->followers=follower;
	}
	spinlock_unlock(&panel_registry_lock);
	if(!r&&follower->panel==panel&&panel->prepared&&follower->ops->panel_prepared){
		r=follower->ops->panel_prepared(follower);
		if(!r)follower->active=true;
		else{
			display_panel_follower**at;
			for(at=&panel->followers;*at&&*at!=follower;at=&(*at)->next);
			if(*at)*at=follower->next;
			follower->next=NULL,follower->panel=NULL;
		}
	}
	mutex_unlock(&panel->lock);
	return r;
}

static void display_panel_attach_pending(display_panel*panel){
	display_panel_follower*follower;
	for(;;){
		spinlock_lock(&panel_registry_lock);
		for(follower=panel_followers;follower;follower=follower->registry_next)
			if(!follower->panel&&follower->panel_node.fdt==panel->dev->of.fdt&&follower->panel_node.node==panel->dev->of.node)break;
		spinlock_unlock(&panel_registry_lock);
		if(!follower)break;
		if(display_panel_follower_try_attach(follower))break;
	}
}

int display_panel_register(display_panel*panel){
	display_panel*it;
	backlight_device*backlight;
	if(unlikely(!panel||!panel->dev||!panel->ops))RET(EINVAL);
	errno=0;
	backlight=backlight_get_by_phandle(panel->dev,"backlight");
	if(!backlight&&errno!=ENOENT)RET(errno?:EPROBE_DEFER);
	spinlock_lock(&panel_registry_lock);
	for(it=panels;it;it=it->next)
		if(it==panel||it->dev==panel->dev)break;
	if(it){
		spinlock_unlock(&panel_registry_lock);
		if(backlight)(void)backlight_put(backlight);
		RET(EEXIST);
	}
	mutex_init(&panel->lock,"display-panel");
	panel->backlight=backlight;
	panel->followers=NULL,panel->timing_valid=false;
	panel->next=panels,panels=panel,panel->registered=true;
	spinlock_unlock(&panel_registry_lock);
	display_panel_attach_pending(panel);
	return 0;
}

int display_panel_unregister(display_panel*panel){
	display_panel**at;
	int r;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if(panel->prepared||panel->enabled||panel->followers){
		mutex_unlock(&panel->lock);
		RET(EBUSY);
	}
	spinlock_lock(&panel_registry_lock);
	for(at=&panels;*at&&*at!=panel;at=&(*at)->next);
	if(!*at)r=ENOENT;
	else *at=panel->next,panel->next=NULL,panel->registered=false,r=0;
	spinlock_unlock(&panel_registry_lock);
	if(!r&&panel->backlight){
		(void)backlight_put(panel->backlight);
		panel->backlight=NULL;
	}
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_prepare(display_panel*panel){
	display_panel_follower*follower;
	int r=0,rollback=0;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if(!panel->registered)r=ENODEV;
	else if(!panel->prepared){
		if(panel->ops->prepare)r=panel->ops->prepare(panel);
		if(!r)for(follower=panel->followers;follower;follower=follower->next){
			if(follower->active)continue;
			if(follower->ops&&follower->ops->panel_prepared)
				r=follower->ops->panel_prepared(follower);
			if(r)break;
			follower->active=true;
		}
		if(r){
			for(follower=panel->followers;follower;follower=follower->next)
				if(follower->active){
					int stop;
					if(follower->ops&&follower->ops->panel_unpreparing)
						stop=follower->ops->panel_unpreparing(follower);
					else stop=0;
					if(!stop)follower->active=false;
					else if(!rollback)rollback=stop;
				}
			if(panel->ops->unprepare){
				int stop=panel->ops->unprepare(panel);
				if(stop&&!rollback)rollback=stop;
			}
			if(rollback)r=rollback;
		}else panel->prepared=true;
	}
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_enable(display_panel*panel){
	int r=0;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if(!panel->registered||!panel->prepared)r=EINVAL;
	else if(!panel->enabled){
		if(panel->ops->enable)r=panel->ops->enable(panel);
		if(!r&&panel->backlight&&(r=backlight_enable(panel->backlight))!=0)
			if(panel->ops->disable)(void)panel->ops->disable(panel);
		if(!r)panel->enabled=true;
	}
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_disable(display_panel*panel){
	int r=0;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if(panel->enabled){
		if(panel->backlight&&(r=backlight_disable(panel->backlight))!=0)goto out;
		if(panel->ops->disable)r=panel->ops->disable(panel);
		if(!r)panel->enabled=false;
		else if(panel->backlight)(void)backlight_enable(panel->backlight);
	}
out:
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_unprepare(display_panel*panel){
	display_panel_follower*follower;
	int r=0,rollback=0;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if(panel->enabled)r=EBUSY;
	else if(panel->prepared){
		for(follower=panel->followers;follower;follower=follower->next){
			if(!follower->active)continue;
			if(follower->ops&&follower->ops->panel_unpreparing)
				r=follower->ops->panel_unpreparing(follower);
			if(r)break;
			follower->active=false;
		}
		if(!r&&panel->ops->unprepare)r=panel->ops->unprepare(panel);
		if(r){
			for(follower=panel->followers;follower;follower=follower->next)
				if(!follower->active){
					int start;
					if(follower->ops&&follower->ops->panel_prepared)
						start=follower->ops->panel_prepared(follower);
					else start=0;
					if(!start)follower->active=true;
					else if(!rollback)rollback=start;
				}
			if(rollback)r=rollback;
		}else panel->prepared=false;
	}
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_get_modes(display_panel*panel,display_timing*timings,size_t capacity){
	int r;
	if(unlikely(!panel||!timings||!capacity||!panel->registered||!panel->ops->get_modes))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	r=panel->ops->get_modes(panel,timings,capacity);
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_set_timing(display_panel*panel,const display_timing*timing){
	int r=0;
	if(unlikely(!panel||!timing||!timing->clock_khz||!timing->hdisplay||!timing->vdisplay))return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if(!panel->registered)r=ENODEV;
	else if(panel->prepared||panel->enabled)r=EBUSY;
	else panel->timing=*timing,panel->timing_valid=true;
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_get_timing(display_panel*panel,display_timing*timing){
	int r=0;
	if(unlikely(!panel||!timing))return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if(!panel->registered)r=ENODEV;
	else if(!panel->timing_valid)r=ENOENT;
	else *timing=panel->timing;
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_follower_register(display_panel_follower*follower){
	of_phandle_args args;
	display_panel_follower*it;
	int r;
	if(unlikely(!follower||!follower->dev||!follower->ops||(!follower->ops->panel_prepared&&!follower->ops->panel_unpreparing)))return EINVAL;
	r=of_parse_phandle_with_fixed_args(&follower->dev->of,"panel",0,0,&args);
	if(r)return r;
	spinlock_lock(&panel_registry_lock);
	for(it=panel_followers;it&&it!=follower;it=it->registry_next);
	if(it||follower->registered)r=EEXIST;
	else{
		follower->panel_node=args.node;
		follower->registry_next=panel_followers;
		panel_followers=follower,follower->registered=true,r=0;
	}
	spinlock_unlock(&panel_registry_lock);
	if(r)return r;
	r=display_panel_follower_try_attach(follower);
	if(r)(void)display_panel_follower_unregister(follower);
	return r;
}

int display_panel_follower_unregister(display_panel_follower*follower){
	display_panel_follower**at,**registry;
	display_panel*panel;
	int r=0;
	if(unlikely(!follower||!follower->registered))return ENOENT;
	panel=follower->panel;
	if(!panel){
		spinlock_lock(&panel_registry_lock);
		for(registry=&panel_followers;*registry&&*registry!=follower;registry=&(*registry)->registry_next);
		if(!*registry)r=ENOENT;
		else *registry=follower->registry_next,follower->registry_next=NULL,follower->registered=false;
		spinlock_unlock(&panel_registry_lock);
		return r;
	}
	CHKRET(mutex_lock(&panel->lock));
	for(at=&panel->followers;*at&&*at!=follower;at=&(*at)->next);
	if(!*at)r=ENOENT;
	else{
		if(follower->active&&follower->ops->panel_unpreparing)
			r=follower->ops->panel_unpreparing(follower);
		if(!r){
			spinlock_lock(&panel_registry_lock);
			for(registry=&panel_followers;*registry&&*registry!=follower;registry=&(*registry)->registry_next);
			if(!*registry)r=ENOENT;
			else{
				*registry=follower->registry_next;
				*at=follower->next,follower->next=NULL;
				follower->registry_next=NULL,follower->panel=NULL;
				follower->registered=false,follower->active=false;
			}
			spinlock_unlock(&panel_registry_lock);
		}
	}
	mutex_unlock(&panel->lock);
	return r;
}
