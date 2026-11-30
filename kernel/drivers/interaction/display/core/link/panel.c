/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/task/task-api.h>
#include<kernel/firmware/machine-description.h>

static spinlock panel_registry_lock=spinlock_initiator;
static display_panel*panels;
static display_panel_follower*panel_followers;
static uint64_t panel_notify_epoch;

struct display_panel_notify_state{
	struct display_panel_notify_state*next;
	of_node panel_node;
	uint64_t epoch;
	mutex lock;
	task*notifier;
	bool prepared;
};

static struct display_panel_notify_state*panel_notify_states;

static struct display_panel_notify_state*display_panel_notify_state_find_locked(of_node*panel_node){
	struct display_panel_notify_state*state;
	for(state=panel_notify_states;state;state=state->next)
		if(state->panel_node.fdt==panel_node->fdt&&state->panel_node.node==panel_node->node)
			return state;
	return NULL;
}

static int display_panel_notify_state_get(of_node*panel_node,struct display_panel_notify_state**result){
	struct display_panel_notify_state*new_state,*state;
	if(unlikely(!panel_node||!result))return EINVAL;
	spinlock_lock(&panel_registry_lock);
	state=display_panel_notify_state_find_locked(panel_node);
	spinlock_unlock(&panel_registry_lock);
	if(state){
		*result=state;
		return 0;
	}
	new_state=zalloc(sizeof(*new_state));
	if(!new_state)return ENOMEM;
	new_state->panel_node=*panel_node;
	mutex_init(&new_state->lock,"display-panel-notify");
	spinlock_lock(&panel_registry_lock);
	state=display_panel_notify_state_find_locked(panel_node);
	if(state){
		*result=state;
	}else{
		new_state->next=panel_notify_states;
		panel_notify_states=new_state;
		*result=new_state;
	}
	spinlock_unlock(&panel_registry_lock);
	if(state)free(new_state);
	return 0;
}

static void display_panel_follower_unprepare_callback(display_panel_follower *follower)
{
	if (!follower->prepared)
		return;
	follower->cleanup_error = follower->ops && follower->ops->panel_unpreparing ?
		follower->ops->panel_unpreparing(follower) : 0;
	if (!follower->cleanup_error)
		follower->prepared = false;
}

static void display_panel_follower_prepare_callback(display_panel_follower *follower)
{
	if (follower->prepared && follower->cleanup_error)
		display_panel_follower_unprepare_callback(follower);
	if (follower->prepared)
		return;
	follower->prepared = true;
	follower->prepare_error = follower->ops && follower->ops->panel_prepared ?
		follower->ops->panel_prepared(follower) : 0;
}

static bool display_panel_follower_callback_hold_locked(display_panel_follower *follower);
static void display_panel_follower_callback_drop(display_panel_follower *follower);

static void display_panel_follower_notify_drain(of_node*panel_node,bool prepared,uint64_t epoch){
	display_panel_follower*follower,*it;
	for(;;){
		follower=NULL;
		spinlock_lock(&panel_registry_lock);
		for(it=panel_followers;it;it=it->registry_next){
			if(!it->registered||it->removing||it->panel)continue;
			if(it->panel_node.fdt!=panel_node->fdt||it->panel_node.node!=panel_node->node)continue;
			if(it->notify_epoch==epoch)continue;
			if(!display_panel_follower_callback_hold_locked(it))continue;
			it->notify_epoch=epoch;
			follower=it;
			break;
		}
		spinlock_unlock(&panel_registry_lock);
		if(!follower)break;
		if(!mutex_lock_uninterruptible(&follower->callback_lock)){
			if(prepared)display_panel_follower_prepare_callback(follower);
			else display_panel_follower_unprepare_callback(follower);
			mutex_unlock(&follower->callback_lock);
		}
		display_panel_follower_callback_drop(follower);
	}
}

static bool display_panel_follower_callback_hold_locked(display_panel_follower *follower)
{
	if (!follower->registered || follower->removing)
		return false;
	if (!follower->callbacks++)
		completion_reinit(&follower->idle);
	return true;
}

static bool display_panel_follower_callback_hold(display_panel_follower *follower)
{
	bool held;

	spinlock_lock(&panel_registry_lock);
	held = display_panel_follower_callback_hold_locked(follower);
	spinlock_unlock(&panel_registry_lock);
	return held;
}

static void display_panel_follower_callback_drop(display_panel_follower *follower)
{
	spinlock_lock(&panel_registry_lock);
	if (follower->callbacks && !--follower->callbacks)
		complete_all(&follower->idle);
	spinlock_unlock(&panel_registry_lock);
}

static void display_panel_follower_prepare(display_panel_follower *follower)
{
	if (!display_panel_follower_callback_hold(follower))
		return;
	if (!mutex_lock_uninterruptible(&follower->callback_lock)) {
		display_panel_follower_prepare_callback(follower);
		mutex_unlock(&follower->callback_lock);
	}
	display_panel_follower_callback_drop(follower);
}

static void display_panel_follower_unprepare(display_panel_follower *follower)
{
	if (!display_panel_follower_callback_hold(follower))
		return;
	if (!mutex_lock_uninterruptible(&follower->callback_lock)) {
		display_panel_follower_unprepare_callback(follower);
		mutex_unlock(&follower->callback_lock);
	}
	display_panel_follower_callback_drop(follower);
}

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
	if(!follower->registered||follower->removing||follower->panel)r=0;
	else if(!panel->registered)r=EPROBE_DEFER;
	else{
		follower->panel=panel,follower->next=panel->followers;
		panel->followers=follower;
	}
	spinlock_unlock(&panel_registry_lock);
	if (!r && follower->panel == panel && panel->prepared)
		display_panel_follower_prepare(follower);
	mutex_unlock(&panel->lock);
	return r;
}

static void display_panel_follower_try_notify_attach(display_panel_follower*follower){
	struct display_panel_notify_state*state;
	task*owner=task_current();
	uint64_t epoch;
	bool replay=false;
	spinlock_lock(&panel_registry_lock);
	state=display_panel_notify_state_find_locked(&follower->panel_node);
	spinlock_unlock(&panel_registry_lock);
	if(!state)return;
	spinlock_lock(&panel_registry_lock);
	if(state->notifier==owner){
		spinlock_unlock(&panel_registry_lock);
		return;
	}
	spinlock_unlock(&panel_registry_lock);
	if(mutex_lock_uninterruptible(&state->lock))return;
	spinlock_lock(&panel_registry_lock);
	if(state->prepared&&!follower->panel&&follower->registered&&!follower->removing&&
	   follower->notify_epoch!=state->epoch){
		state->notifier=owner;
		epoch=state->epoch;
		replay=true;
	}
	spinlock_unlock(&panel_registry_lock);
	if(replay){
		display_panel_follower_notify_drain(&follower->panel_node,true,epoch);
		spinlock_lock(&panel_registry_lock);
		state->notifier=NULL;
		spinlock_unlock(&panel_registry_lock);
	}
	mutex_unlock(&state->lock);
}

static void display_panel_attach_pending(display_panel*panel){
	display_panel_follower*follower;
	for(;;){
		spinlock_lock(&panel_registry_lock);
		for(follower=panel_followers;follower;follower=follower->registry_next)
			if(follower->registered&&!follower->removing&&!follower->panel&&
			   follower->panel_node.fdt==panel->dev->of.fdt&&follower->panel_node.node==panel->dev->of.node)break;
		spinlock_unlock(&panel_registry_lock);
		if(!follower)break;
		if(display_panel_follower_try_attach(follower))break;
	}
}

int display_of_read_rotation(of_node*node,uint32_t*clockwise){
	uint32_t degrees;
	if(unlikely(!node||!clockwise))RET(EINVAL);
	if(of_read_u32(node,"rotation",&degrees))RET(ENOENT);
	if(degrees!=0&&degrees!=90&&degrees!=180&&degrees!=270)RET(EINVAL);
	*clockwise=(360U-degrees)%360U;
	RET(0);
}

int display_panel_common_size(of_node*panel,const char*const*live_names,
	uint32_t*width_mm,uint32_t*height_mm){
	static const char*const common[]={"width-mm","height-mm"};
	uint32_t width=0,height=0;
	const char*source;
	int w,h;
	if(unlikely(!panel||!width_mm||!height_mm))RET(EINVAL);
	*width_mm=*height_mm=0;
	/* A size in the caller's own binding, even half or zero, is the tree's word. */
	for(size_t i=0;live_names&&live_names[i];i++)
		if(of_get_property(panel,live_names[i],NULL))RET(ENODATA);
	int width_len=-1,height_len=-1;
	bool live_width=of_get_property(panel,common[0],&width_len),live_height=of_get_property(panel,common[1],&height_len);
	if(live_width||live_height){
		if(!live_width||!live_height)RET(ENODATA);
		/* One cell each, as for a described size: a longer property is malformed, not its first cell. */
		w=width_len==4?of_read_u32(panel,common[0],&width):EINVAL;
		h=height_len==4?of_read_u32(panel,common[1],&height):EINVAL;
		source="the device tree";
	}else{
		w=machine_description_node_read_u32(panel,common[0],&width,NULL);
		h=machine_description_node_read_u32(panel,common[1],&height,NULL);
		if(w==ENOENT&&h==ENOENT)RET(ENODATA);
		source="the machine description";
	}
	const char*name=of_node_name(panel,NULL);
	if(w||h||!width||!height||width>DISPLAY_PANEL_MAX_MM||height>DISPLAY_PANEL_MAX_MM){
		log_warn("%s: ignoring the physical size from %s",name?name:"panel",source);
		RET(EINVAL);
	}
	if(!live_width)log_info("%s: physical size %ux%u mm from %s",name?name:"panel",width,height,source);
	*width_mm=width,*height_mm=height;
	return 0;
}

int display_panel_register(display_panel*panel){
	display_panel*it;
	backlight_device*backlight;
	int r;
	if(unlikely(!panel||!panel->dev||!panel->ops))RET(EINVAL);
	/* As Linux panel-common: width-mm/height-mm describe the active area. */
	if(!panel->width_mm||!panel->height_mm){
		uint32_t width,height;
		if(!display_panel_common_size(&panel->dev->of,NULL,&width,&height))
			panel->width_mm=width,panel->height_mm=height;
	}
	if((r=display_safe_area_parse(&panel->dev->of,&panel->safe_area))!=0)
		display_safe_area_invalidate(&panel->safe_area);
	if(!panel->rotation&&display_of_read_rotation(&panel->dev->of,&panel->rotation)==EINVAL)
		dev_warn(panel->dev,"ignoring an invalid rotation");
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
	if((r=mutex_trylock(&panel->lock))){
		spinlock_unlock(&panel_registry_lock);
		if(backlight)(void)backlight_put(backlight);
		return r;
	}
	panel->backlight=backlight;
	panel->followers=NULL,panel->timing_valid=false;
	panel->cleanup_pending = 0;
	panel->next=panels,panels=panel,panel->registered=true;
	spinlock_unlock(&panel_registry_lock);
	if(backlight)backlight_panel_link(backlight,true);
	mutex_unlock(&panel->lock);
	display_panel_attach_pending(panel);
	return 0;
}

int display_panel_unregister(display_panel*panel){
	display_panel**at;
	int r;
	if(unlikely(!panel))RET(EINVAL);
	CHKRET(mutex_lock(&panel->lock));
	if (panel->prepared || panel->enabled || panel->cleanup_pending || panel->followers) {
		mutex_unlock(&panel->lock);
		RET(EBUSY);
	}
	spinlock_lock(&panel_registry_lock);
	for(at=&panels;*at&&*at!=panel;at=&(*at)->next);
	if(!*at)r=ENOENT;
	else *at=panel->next,panel->next=NULL,panel->registered=false,r=0;
	spinlock_unlock(&panel_registry_lock);
	if(!r&&panel->backlight){
		backlight_panel_link(panel->backlight,false);
		(void)backlight_put(panel->backlight);
		panel->backlight=NULL;
	}
	mutex_unlock(&panel->lock);
	return r;
}

static int display_panel_unprepare_locked(display_panel *panel)
{
	int r;

	panel->cleanup_pending |= DISPLAY_PANEL_CLEANUP_PREPARE;
	for (display_panel_follower *f = panel->followers; f; f = f->next)
		display_panel_follower_unprepare(f);
	r = panel->ops->unprepare ? panel->ops->unprepare(panel) : 0;
	if (!r) {
		panel->prepared = false;
		panel->cleanup_pending &= ~DISPLAY_PANEL_CLEANUP_PREPARE;
	}
	return r;
}

int display_panel_prepare(display_panel *panel)
{
	int r = 0, cleanup;

	if (unlikely(!panel))
		return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if (!panel->registered)
		r = ENODEV;
	else if (panel->cleanup_pending)
		r = EBUSY;
	else if (!panel->prepared) {
		panel->cleanup_pending |= DISPLAY_PANEL_CLEANUP_PREPARE;
		r = panel->ops->prepare ? panel->ops->prepare(panel) : 0;
		if (!r)
			for (display_panel_follower *f = panel->followers; f; f = f->next)
				display_panel_follower_prepare(f);
		if (r) {
			cleanup = display_panel_unprepare_locked(panel);
			if (cleanup)
				r = cleanup;
		} else {
			panel->prepared = true;
			panel->cleanup_pending &= ~DISPLAY_PANEL_CLEANUP_PREPARE;
		}
	}
	mutex_unlock(&panel->lock);
	return r;
}

/*
 * A panel the firmware left on and streaming becomes prepared and enabled
 * without a reset or a command: its driver only takes the supplies it would
 * hold, and its followers start as after a prepare. The stream keeps the
 * format the firmware set the panel up for.
 */
int display_panel_adopt(display_panel *panel)
{
	int r = 0;

	if (unlikely(!panel))
		return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if (!panel->registered)
		r = ENODEV;
	else if (panel->cleanup_pending || panel->prepared || panel->enabled)
		r = EBUSY;
	else if (!panel->ops->adopt)
		r = ENOTSUP;
	else
		r = panel->ops->adopt(panel);
	/* The backlight keeps the brightness it read back from the firmware's setting. */
	if (!r && panel->backlight)
		r = backlight_enable(panel->backlight);
	if (!r) {
		panel->prepared = true;
		for (display_panel_follower *f = panel->followers; f; f = f->next)
			display_panel_follower_prepare(f);
		panel->enabled = true;
	}
	mutex_unlock(&panel->lock);
	return r;
}

static int display_panel_disable_locked(display_panel *panel)
{
	int r;

	panel->cleanup_pending |= DISPLAY_PANEL_CLEANUP_ENABLE;
	if (panel->backlight) {
		r = backlight_disable(panel->backlight);
		if (r)
			return r;
	}
	r = panel->ops->disable ? panel->ops->disable(panel) : 0;
	if (!r) {
		panel->enabled = false;
		panel->cleanup_pending &= ~DISPLAY_PANEL_CLEANUP_ENABLE;
	}
	return r;
}

int display_panel_enable(display_panel *panel)
{
	int r = 0, cleanup;

	if (unlikely(!panel))
		return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if (!panel->registered)
		r = EINVAL;
	else if (panel->cleanup_pending)
		r = EBUSY;
	else if (!panel->prepared)
		r = EINVAL;
	else if (!panel->enabled) {
		panel->cleanup_pending |= DISPLAY_PANEL_CLEANUP_ENABLE;
		r = panel->ops->enable ? panel->ops->enable(panel) : 0;
		if (!r && panel->backlight)
			r = backlight_enable(panel->backlight);
		if (r) {
			cleanup = display_panel_disable_locked(panel);
			if (cleanup)
				r = cleanup;
		} else {
			panel->enabled = true;
			panel->cleanup_pending &= ~DISPLAY_PANEL_CLEANUP_ENABLE;
		}
	}
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_disable(display_panel *panel)
{
	int r = 0;

	if (unlikely(!panel))
		return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if (panel->enabled || (panel->cleanup_pending & DISPLAY_PANEL_CLEANUP_ENABLE))
		r = display_panel_disable_locked(panel);
	mutex_unlock(&panel->lock);
	return r;
}

int display_panel_unprepare(display_panel *panel)
{
	int r = 0;

	if (unlikely(!panel))
		return EINVAL;
	CHKRET(mutex_lock(&panel->lock));
	if (panel->enabled || (panel->cleanup_pending & DISPLAY_PANEL_CLEANUP_ENABLE))
		r = EBUSY;
	else if (panel->prepared || (panel->cleanup_pending & DISPLAY_PANEL_CLEANUP_PREPARE))
		r = display_panel_unprepare_locked(panel);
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
	else if (panel->prepared || panel->enabled || panel->cleanup_pending)
		r = EBUSY;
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
	if(it||follower->registered||follower->removing)r=EEXIST;
	else{
		follower->panel_node=args.node;
		follower->registry_next=panel_followers;
		follower->prepare_error = follower->cleanup_error = 0;
		follower->callbacks = 0;
		follower->notify_epoch = 0;
		follower->removing = false;
		follower->prepared = false;
		mutex_init(&follower->callback_lock, "display-panel-follower");
		completion_init(&follower->idle, "display-panel-follower");
		panel_followers=follower,follower->registered=true,r=0;
	}
	spinlock_unlock(&panel_registry_lock);
	if(!r){
		r=display_panel_follower_try_attach(follower);
		if(!r)display_panel_follower_try_notify_attach(follower);
	}
	if(r)(void)display_panel_follower_unregister(follower);
	return r;
}

static void display_panel_follower_clear_removing(display_panel_follower*follower){
	spinlock_lock(&panel_registry_lock);
	follower->removing=false;
	spinlock_unlock(&panel_registry_lock);
}

int display_panel_follower_unregister(display_panel_follower*follower){
	display_panel_follower**at,**registry;
	display_panel*panel;
	int r=0;
	if(unlikely(!follower||!follower->registered))return ENOENT;
	spinlock_lock(&panel_registry_lock);
	if(!follower->registered){
		spinlock_unlock(&panel_registry_lock);
		return ENOENT;
	}
	if(follower->removing){
		spinlock_unlock(&panel_registry_lock);
		return EBUSY;
	}
	follower->removing=true;
	panel=follower->panel;
	spinlock_unlock(&panel_registry_lock);
	for(;;){
		spinlock_lock(&panel_registry_lock);
		r=!follower->callbacks;
		spinlock_unlock(&panel_registry_lock);
		if(r)break;
		if((r=wait_for_completion(&follower->idle))){
			display_panel_follower_clear_removing(follower);
			return r;
		}
	}
	if(!panel){
		if((r=mutex_lock_uninterruptible(&follower->callback_lock))){
			display_panel_follower_clear_removing(follower);
			return r;
		}
		display_panel_follower_unprepare_callback(follower);
		r=follower->cleanup_error;
		if(r){
			mutex_unlock(&follower->callback_lock);
			display_panel_follower_clear_removing(follower);
			return r;
		}
		spinlock_lock(&panel_registry_lock);
		for(registry=&panel_followers;*registry&&*registry!=follower;registry=&(*registry)->registry_next);
		if(!*registry)r=ENOENT;
		else{
			*registry=follower->registry_next;
			follower->registry_next=NULL,follower->registered=false;
		}
		spinlock_unlock(&panel_registry_lock);
		mutex_unlock(&follower->callback_lock);
		display_panel_follower_clear_removing(follower);
		return r;
	}
	if((r=mutex_lock(&panel->lock))){
		display_panel_follower_clear_removing(follower);
		return r;
	}
	if((r=mutex_lock_uninterruptible(&follower->callback_lock))){
		mutex_unlock(&panel->lock);
		display_panel_follower_clear_removing(follower);
		return r;
	}
	for(at=&panel->followers;*at&&*at!=follower;at=&(*at)->next);
	if(!*at)r=ENOENT;
	else{
		display_panel_follower_unprepare_callback(follower);
		r = follower->cleanup_error;
		if(!r){
			spinlock_lock(&panel_registry_lock);
			for(registry=&panel_followers;*registry&&*registry!=follower;registry=&(*registry)->registry_next);
			if(!*registry)r=ENOENT;
			else{
				*registry=follower->registry_next;
				*at=follower->next,follower->next=NULL;
				follower->registry_next=NULL,follower->panel=NULL;
				follower->registered=false,follower->prepared=false;
			}
			spinlock_unlock(&panel_registry_lock);
		}
	}
	mutex_unlock(&follower->callback_lock);
	mutex_unlock(&panel->lock);
	display_panel_follower_clear_removing(follower);
	return r;
}

static int display_panel_follower_notify(of_node*panel_node,bool prepared){
	struct display_panel_notify_state*state;
	uint64_t epoch;
	int r;
	if((r=display_panel_notify_state_get(panel_node,&state)))return r;
	if((r=mutex_lock_uninterruptible(&state->lock)))return r;
	spinlock_lock(&panel_registry_lock);
	epoch=++panel_notify_epoch;
	if(!epoch)epoch=++panel_notify_epoch;
	state->epoch=epoch;
	state->prepared=prepared;
	state->notifier=task_current();
	spinlock_unlock(&panel_registry_lock);
	display_panel_follower_notify_drain(panel_node,prepared,epoch);
	spinlock_lock(&panel_registry_lock);
	state->notifier=NULL;
	spinlock_unlock(&panel_registry_lock);
	mutex_unlock(&state->lock);
	return 0;
}

int display_panel_follower_notify_prepared(of_node*panel_node){
	return display_panel_follower_notify(panel_node,true);
}

int display_panel_follower_notify_unpreparing(of_node*panel_node){
	return display_panel_follower_notify(panel_node,false);
}
