/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"display-core.h"

typedef struct display_layer_snapshot{
	display_layer*layer;
	area dirty;
	bool was_flushing;
	bool dirty_valid;
}display_layer_snapshot;

static display_client*display_clients[DISPLAY_MAX_CLIENTS];
static size_t display_client_count;
static spinlock display_client_lock=spinlock_initiator;

int display_client_register(display_client*client){
	int r=0;
	uintn_t flags;
	if(unlikely(!client||!client->added))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(unlikely(client->registered))r=EALREADY;
	else if(unlikely(display_client_count>=DISPLAY_MAX_CLIENTS))r=ENOSPC;
	else{
		display_clients[display_client_count++]=client;
		client->registered=true;
	}
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	return r;
}

static void display_clients_notify(device*dev){
	display_client*clients[DISPLAY_MAX_CLIENTS];
	size_t count;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&display_client_lock);
	count=display_client_count;
	memcpy(clients,display_clients,count*sizeof(*clients));
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	for(size_t i=0;i<count;i++){
		int r=clients[i]->added(dev);
		if(r&&r!=EALREADY&&r!=ENODEV)
			dev_warn(dev,"display client attach failed: %s",strerror(r));
	}
}

static int display_clients_remove(device*dev){
	display_client*clients[DISPLAY_MAX_CLIENTS];
	size_t count;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&display_client_lock);
	count=display_client_count;
	memcpy(clients,display_clients,count*sizeof(*clients));
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	for(size_t i=count;i>0;i--){
		display_client*client=clients[i-1U];
		if(!client->removed)continue;
		r=client->removed(dev);
		if(r==ENODEV||r==ENOENT)r=0;
		if(r)return r;
	}
	return 0;
}

display_device*display_from_device(device*dev){
	display_device*display;
	if(unlikely(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY))return NULL;
	display=dev->data;
	if(unlikely(!display||!display->registered||display->unregistering||display->dev!=dev))return NULL;
	return display;
}

display_layer*display_layer_valid(display_layer*layer){
	if(unlikely(!layer||!layer->registered||!layer->display||!layer->display->registered||layer->display->dev!=layer->screen.owner))
		return NULL;
	return layer;
}

bool display_layer_owner_matches(const display_layer*layer,const void*owner){
	return layer&&(!layer->owner||layer->owner==owner);
}

bool display_hardware_layers(const display_device*display){
	const display_driver*driver;
	if(unlikely(!display||!display->dev||!display->dev->driver))return false;
	driver=(const display_driver*)display->dev->driver;
	return driver->ops&&driver->ops->compose;
}

bool display_has_hardware_layers(device*dev){
	return display_hardware_layers(display_from_device(dev));
}

display_layer*display_primary_locked(display_device*display){
	for(display_layer*layer=display?display->layers:NULL;layer;layer=layer->next)
		if(layer->primary)return layer;
	return NULL;
}

bool display_primary_eligible_locked(const display_device*display,const display_layer*layer,const display_layer_state*state,size_t layer_count){
	return display&&layer&&state&&layer->primary&&layer_count==1&&
		state->visible&&state->opaque&&state->opacity==255&&
		state->x==0&&state->y==0&&
		layer->screen.width==display->screen.width&&
		layer->screen.height==display->screen.height&&
		layer->screen.stride==display->screen.stride&&
		layer->screen.format==display->screen.format;
}

/* display->screen, display->layer_lock, and layer->screen must be locked. */
void display_primary_switch_locked(display_device*display,display_layer*layer,bool direct){
	void*target;
	size_t required=0,target_length;
	int r;
	if(unlikely(!display||!layer||!layer->primary||layer->direct==direct))return;
	target=direct?layer->scanout_buffer:layer->fallback_buffer;
	target_length=direct?layer->scanout_length:layer->fallback_length;
	if(unlikely(!target))return;
	r=screen_required_size(layer->screen.width,layer->screen.height,layer->screen.stride,layer->screen.format,&required);
	if(unlikely(r||required>target_length||required>layer->screen.buffer_size))return;
	memcpy(target,layer->screen.buffer,required);
	layer->screen.buffer=target,layer->screen.buffer_size=target_length;
	layer->screen.generation++,layer->direct=direct;
}

static bool display_direct_view(const screen*output,const display_layer_view*views,size_t count){
	const display_layer_view*view;
	if(unlikely(!output||!views||count!=1))return false;
	view=&views[0];
	return view->buffer==output->buffer&&view->info.state.visible&&
		view->info.state.opaque&&view->info.state.opacity==255&&
		view->info.state.x==0&&view->info.state.y==0&&
		view->info.width==output->width&&view->info.height==output->height&&
		view->info.stride==output->stride&&view->info.format==output->format;
}

static bool display_map_axis(int64_t position,uint64_t source_start,uint64_t source_end,uint64_t output_limit,uint64_t*dest_start,uint64_t*dest_end){
	uint64_t base,first,last;
	if(unlikely(source_start>=source_end||!output_limit))return false;
	if(position>=0){
		base=(uint64_t)position;
		if(base>=output_limit||source_start>UINT64_MAX-base)return false;
		first=base+source_start;
		if(first>=output_limit)return false;
		last=MIN(source_end,output_limit-base)+base;
	}else{
		base=(uint64_t)(-(position+1))+1;
		if(source_end<=base)return false;
		first=MAX(source_start,base)-base;
		last=MIN(source_end-base,output_limit);
		if(first>=last)return false;
	}
	if(dest_start)*dest_start=first;
	if(dest_end)*dest_end=last;
	return first<last;
}

bool display_layer_map_area(const display_device*display,const display_layer*layer,const area*source,area*dest){
	area local;
	if(unlikely(!display||!layer||!source||!dest))return false;
	local=*source,area_fix(&local);
	local.d.x=MIN(local.d.x,layer->screen.width);
	local.d.y=MIN(local.d.y,layer->screen.height);
	if(local.s.x>=local.d.x||local.s.y>=local.d.y)return false;
	return display_map_axis(layer->state.x,local.s.x,local.d.x,display->screen.width,&dest->s.x,&dest->d.x)&&
		display_map_axis(layer->state.y,local.s.y,local.d.y,display->screen.height,&dest->s.y,&dest->d.y);
}

static void display_area_merge(area*dest,const area*source){
	dest->s.x=MIN(dest->s.x,source->s.x);
	dest->s.y=MIN(dest->s.y,source->s.y);
	dest->d.x=MAX(dest->d.x,source->d.x);
	dest->d.y=MAX(dest->d.y,source->d.y);
}

bool display_layer_state_equal(const display_layer_state*left,const display_layer_state*right){
	return left->x==right->x&&left->y==right->y&&left->z==right->z&&
		left->opacity==right->opacity&&left->visible==right->visible&&left->opaque==right->opaque;
}

int display_damage_layer_locked(display_device*display,display_layer*layer,const area*local){
	area mapped;
	if(!layer->state.visible||!display_layer_map_area(display,layer,local,&mapped))
		RET(0);
	return screen_mark_dirty_locked(&display->screen,&mapped);
}

int display_layer_screen_flush(screen*scr,const area*dirty){
	int r=0;
	area mapped;
	bool visible=false;
	uintn_t output_flags,layer_flags;
	display_layer*layer=(display_layer*)scr;
	display_device*display;
	if(unlikely(!dirty||&layer->screen!=scr||!display_layer_valid(layer)))RET(ENODEV);
	display=layer->display;
	output_flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!layer->registered||display->composing))r=EBUSY;
	else if(unlikely(display->screen.changing||display->screen.flushing))r=EBUSY;
	else if(layer->state.visible&&display_layer_map_area(display,layer,dirty,&mapped)){
		visible=true;
		r=screen_mark_dirty_locked(&display->screen,&mapped);
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,output_flags);
	if(r||!visible)return r;
	return screen_flush(&display->screen);
}

int display_mode_required_size(const display_mode*mode,size_t*required){
	size_t visible;
	if(required)*required=0;
	if(unlikely(!mode))RET(EINVAL);
	CHKRET(screen_required_size(mode->width,mode->height,mode->stride,mode->format,&visible));
	if(unlikely(mode->buffer_length&&mode->buffer_length<visible))RET(EINVAL);
	if(required)*required=MAX(visible,mode->buffer_length);
	RET(0);
}

static bool display_snapshot_after(const display_layer_snapshot*left,const display_layer_snapshot*right){
	if(left->layer->state.z!=right->layer->state.z)
		return left->layer->state.z>right->layer->state.z;
	return left->layer->sequence>right->layer->sequence;
}

static void display_snapshot_swap(display_layer_snapshot*left,display_layer_snapshot*right){
	display_layer_snapshot swap=*left;
	*left=*right;
	*right=swap;
}

static void display_snapshot_sift(display_layer_snapshot*snapshots,size_t count,size_t root){
	while(count>1&&root<=(count-2)/2){
		size_t child=root*2+1;
		size_t largest=root;
		if(display_snapshot_after(&snapshots[child],&snapshots[largest]))largest=child;
		if(child+1<count&&display_snapshot_after(&snapshots[child+1],&snapshots[largest]))largest=child+1;
		if(largest==root)return;
		display_snapshot_swap(&snapshots[root],&snapshots[largest]);
		root=largest;
	}
}

static void display_snapshot_sort(display_layer_snapshot*snapshots,size_t count){
	for(size_t root=count/2;root>0;root--)
		display_snapshot_sift(snapshots,count,root-1);
	for(size_t end=count;end>1;end--){
		display_snapshot_swap(&snapshots[0],&snapshots[end-1]);
		display_snapshot_sift(snapshots,end-1,0);
	}
}

static void display_snapshot_release(display_device*display,display_layer_snapshot*snapshots,size_t count,bool committed){
	uintn_t flags;
	for(size_t i=0;i<count;i++){
		screen*scr=&snapshots[i].layer->screen;
		flags=spinlock_lock_irqsave(&scr->lock);
		if(committed&&snapshots[i].dirty_valid&&!snapshots[i].was_flushing){
			scr->dirty_valid=false;
			scr->frame++;
		}
		scr->flushing=snapshots[i].was_flushing;
		spinlock_unlock_irqrestore(&scr->lock,flags);
	}
	flags=spinlock_lock_irqsave(&display->layer_lock);
	display->composing=false;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
}

static int display_snapshot_prepare(
	display_device*display,area*dirty,
	display_layer_snapshot**snapshot_result,
	display_layer_view**view_result,size_t*count
){
	int r=0;
	size_t expected=0,current=0,prepared=0;
	area mapped;
	uintn_t flags;
	display_layer*layer;
	display_layer_snapshot*snapshots=NULL;
	display_layer_view*views=NULL;
	if(unlikely(!display||!dirty||!snapshot_result||!view_result||!count))RET(EINVAL);
	*snapshot_result=NULL,*view_result=NULL,*count=0;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->composing))r=EBUSY;
	else{
		expected=display->layer_count;
		display->composing=true;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	if(r)return r;
	if(expected>SIZE_MAX/sizeof(*snapshots)||expected>SIZE_MAX/sizeof(*views))r=EOVERFLOW;
	else if(expected){
		snapshots=zalloc(expected*sizeof(*snapshots));
		views=zalloc(expected*sizeof(*views));
		if(unlikely(!snapshots||!views))r=ENOMEM;
	}
	if(r)goto fail;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered||!display->composing||display->layer_count!=expected))r=EFAULT;
	else{
		for(layer=display->layers;layer;layer=layer->next){
			if(unlikely(current>=expected)){
				r=EFAULT;
				break;
			}
			snapshots[current++].layer=layer;
		}
		if(!r&&unlikely(current!=expected))r=EFAULT;
		if(!r)display_snapshot_sort(snapshots,current);
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	if(r)goto fail;
	for(prepared=0;prepared<current;prepared++){
		display_layer_snapshot*snapshot=&snapshots[prepared];
		screen*scr=&snapshot->layer->screen;
		flags=spinlock_lock_irqsave(&scr->lock);
		if(unlikely(!snapshot->layer->registered||!screen_check_locked(scr)||scr->changing))r=EBUSY;
		else{
			snapshot->was_flushing=scr->flushing;
			snapshot->dirty_valid=scr->dirty_valid;
			if(scr->dirty_valid)snapshot->dirty=scr->dirty;
			scr->flushing=true;
			views[prepared]=(display_layer_view){
				.info={
					.id=snapshot->layer->id,
					.state=snapshot->layer->state,
					.buffer_size=scr->buffer_size,
					.width=scr->width,
					.height=scr->height,
					.stride=scr->stride,
					.format=scr->format,
					.generation=scr->generation,
					.frame=scr->frame,
				},
				.buffer=scr->buffer,
			};
			if(scr->dirty_valid&&snapshot->layer->state.visible&&display_layer_map_area(display,snapshot->layer,&scr->dirty,&mapped))
				display_area_merge(dirty,&mapped);
		}
		spinlock_unlock_irqrestore(&scr->lock,flags);
		if(r)break;
	}
	if(r){
		display_snapshot_release(display,snapshots,prepared,false);
		goto free_arrays;
	}
	*snapshot_result=snapshots,*view_result=views,*count=current;
	RET(0);
fail:
	display_snapshot_release(display,NULL,0,false);
free_arrays:
	free(views);
	free(snapshots);
	return r;
}

static int display_screen_flush(screen*scr,const area*dirty){
	int r=0;
	area composed;
	size_t count=0;
	display_device*display;
	const display_driver*driver;
	display_layer_snapshot*snapshots=NULL;
	display_layer_view*views=NULL;
	if(unlikely(!scr||!dirty||!(display=display_from_device(scr->owner))))RET(ENODEV);
	driver=(const display_driver*)display->dev->driver;
	composed=*dirty;
	if(display->layers_managed){
		CHKRET(display_snapshot_prepare(display,&composed,&snapshots,&views,&count));
		if(driver->ops&&driver->ops->compose){
			r=driver->ops->compose(display->dev,views,count,&composed);
			if(r==ENOTSUP)
				r=display_software_compose(scr,views,count,&composed);
		}
		else if(display_direct_view(scr,views,count))r=0;
		else r=display_software_compose(scr,views,count,&composed);
		if(!r&&driver->ops&&driver->ops->flush)
			r=driver->ops->flush(display->dev,&composed);
		display_snapshot_release(display,snapshots,count,!r);
		free(views);
		free(snapshots);
		return r;
	}
	if(!driver->ops||!driver->ops->flush)RET(0);
	return driver->ops->flush(display->dev,&composed);
}

int display_device_init(
	display_device*display,device*dev,
	void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
){
	size_t i,j,required;
	bool invalid;
	int r;
	invalid=!display||!dev||!buffer||!buffer_length||!modes||!mode_count||current_mode>=mode_count;
	if(!invalid)invalid=!dev->driver||dev->driver->type!=DRIVER_DISPLAY||dev->data!=display;
	if(unlikely(invalid))RET(EINVAL);
	for(i=0;i<mode_count;i++){
		CHKRET(display_mode_required_size(&modes[i],&required));
		if(unlikely(required>buffer_length))RET(ENOSPC);
		for(j=0;j<i;j++)if(unlikely(modes[j].id==modes[i].id))RET(EEXIST);
	}
	memzero(display,sizeof(*display));
	r=screen_init(
		&display->screen,buffer,buffer_length,
		modes[current_mode].width,modes[current_mode].height,
		modes[current_mode].stride,modes[current_mode].format
	);
	if(r)return r;
	spinlock_init(&display->layer_lock);
	display->dev=dev,display->modes=modes,display->mode_count=mode_count;
	display->current_mode=current_mode,display->registered=true;
	display->screen.owner=dev,display->screen.flush=display_screen_flush;
	display_clients_notify(dev);
	RET(0);
}

int display_device_unregister(display_device*display){
	device*dev=NULL;
	uintn_t flags,layer_flags;
	int r=0;
	if(unlikely(!display))return EINVAL;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->unregistering||display->composing||display->screen.changing||display->screen.flushing))r=EBUSY;
	else display->unregistering=true,dev=display->dev;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(r)return r;
	if((r=display_clients_remove(dev))!=0)goto cancel;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered||!display->unregistering||display->dev!=dev))r=ENODEV;
	else if(unlikely(display->layer_count||display->layers||display->composing||display->screen.changing||display->screen.flushing))r=EBUSY;
	else{
		display->registered=false;
		display->unregistering=false;
		display->dev=NULL;
		display->modes=NULL;
		display->mode_count=0;
		display->current_mode=0;
		display->screen.owner=NULL;
		display->screen.flush=NULL;
		display->screen.buffer=NULL;
		display->screen.buffer_size=0;
		display->screen.dirty_valid=false;
	}
	if(r&&display->registered&&display->dev==dev)display->unregistering=false;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
cancel:
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered&&display->dev==dev)display->unregistering=false;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

screen*display_get_screen(device*dev){
	display_device*display=display_from_device(dev);
	display_layer*layer;
	screen*result;
	uintn_t flags;
	if(!display)return NULL;
	result=&display->screen;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	for(layer=display->layers;layer;layer=layer->next)if(layer->registered&&layer->state.z==INT32_MIN){
		result=&layer->screen;
		break;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return result;
}

size_t display_mode_count(device*dev){
	size_t count=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))return 0;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(display->registered)count=display->mode_count;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return count;
}
