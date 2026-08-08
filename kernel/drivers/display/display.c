//
// Created by bigfoot on 2023/11/1.
//

#define TAG "display"
#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>
#include<string.h>
#include<stdio.h>
#include<stdlib.h>
#include<libfdt.h>
#include<errno.h>
#include<list.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>

struct display_layer{
	/* Keep screen first so its flush callback can recover the layer. */
	screen screen;
	display_device*display;
	display_layer*next;
	display_layer_state state;
	const void*owner;
	void*scanout_buffer;
	void*fallback_buffer;
	size_t scanout_length,fallback_length;
	display_layer_storage_changed_fn storage_changed;
	uint64_t sequence;
	uint32_t id;
	bool registered;
	bool primary;
	bool direct;
};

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

static display_device*display_from_device(device*dev){
	display_device*display;
	if(unlikely(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY||
	   !(display=dev->data)||!display->registered||display->dev!=dev))return NULL;
	return display;
}

static display_layer*display_layer_valid(display_layer*layer){
	if(unlikely(!layer||!layer->registered||!layer->display||
	   !layer->display->registered||layer->display->dev!=layer->screen.owner))
		return NULL;
	return layer;
}

static bool display_layer_owner_matches(
	const display_layer*layer,const void*owner
){
	return layer&&(!layer->owner||layer->owner==owner);
}

static bool display_hardware_layers(const display_device*display){
	const display_driver*driver;
	if(unlikely(!display||!display->dev||!display->dev->driver))return false;
	driver=(const display_driver*)display->dev->driver;
	return driver->ops&&driver->ops->compose;
}

bool display_has_hardware_layers(device*dev){
	return display_hardware_layers(display_from_device(dev));
}

static display_layer*display_primary_locked(display_device*display){
	for(display_layer*layer=display?display->layers:NULL;layer;layer=layer->next)
		if(layer->primary)return layer;
	return NULL;
}

static bool display_primary_eligible_locked(
	const display_device*display,const display_layer*layer,
	const display_layer_state*state,size_t layer_count
){
	return display&&layer&&state&&layer->primary&&layer_count==1&&
	       state->visible&&state->opaque&&state->opacity==255&&
	       state->x==0&&state->y==0&&
	       layer->screen.width==display->screen.width&&
	       layer->screen.height==display->screen.height&&
	       layer->screen.stride==display->screen.stride&&
	       layer->screen.format==display->screen.format;
}

/* display->screen, display->layer_lock, and layer->screen must be locked. */
static void display_primary_switch_locked(
	display_device*display,display_layer*layer,bool direct
){
	void*target;
	size_t required=0,target_length;
	if(unlikely(!display||!layer||!layer->primary||layer->direct==direct))return;
	target=direct?layer->scanout_buffer:layer->fallback_buffer;
	target_length=direct?layer->scanout_length:layer->fallback_length;
	if(unlikely(!target||screen_required_size(
	   layer->screen.width,layer->screen.height,layer->screen.stride,
	   layer->screen.format,&required
	)!=0||required>target_length||required>layer->screen.buffer_size))return;
	memcpy(target,layer->screen.buffer,required);
	layer->screen.buffer=target,layer->screen.buffer_size=target_length;
	layer->screen.generation++,layer->direct=direct;
}

static bool display_direct_view(
	const screen*output,const display_layer_view*views,size_t count
){
	const display_layer_view*view;
	if(unlikely(!output||!views||count!=1))return false;
	view=&views[0];
	return view->buffer==output->buffer&&view->info.state.visible&&
	       view->info.state.opaque&&view->info.state.opacity==255&&
	       view->info.state.x==0&&view->info.state.y==0&&
	       view->info.width==output->width&&view->info.height==output->height&&
	       view->info.stride==output->stride&&view->info.format==output->format;
}

static bool display_map_axis(
	int64_t position,uint64_t source_start,uint64_t source_end,
	uint64_t output_limit,uint64_t*dest_start,uint64_t*dest_end
){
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

static bool display_layer_map_area(
	const display_device*display,const display_layer*layer,
	const area*source,area*dest
){
	area local;
	if(unlikely(!display||!layer||!source||!dest))return false;
	local=*source,area_fix(&local);
	local.d.x=MIN(local.d.x,layer->screen.width);
	local.d.y=MIN(local.d.y,layer->screen.height);
	if(local.s.x>=local.d.x||local.s.y>=local.d.y)return false;
	return display_map_axis(
		layer->state.x,local.s.x,local.d.x,display->screen.width,
		&dest->s.x,&dest->d.x
	)&&display_map_axis(
		layer->state.y,local.s.y,local.d.y,display->screen.height,
		&dest->s.y,&dest->d.y
	);
}

static void display_area_merge(area*dest,const area*source){
	dest->s.x=MIN(dest->s.x,source->s.x);
	dest->s.y=MIN(dest->s.y,source->s.y);
	dest->d.x=MAX(dest->d.x,source->d.x);
	dest->d.y=MAX(dest->d.y,source->d.y);
}

static bool display_layer_state_equal(
	const display_layer_state*left,const display_layer_state*right
){
	return left->x==right->x&&left->y==right->y&&left->z==right->z&&
	       left->opacity==right->opacity&&left->visible==right->visible&&
	       left->opaque==right->opaque;
}

static int display_damage_layer_locked(
	display_device*display,display_layer*layer,const area*local
){
	area mapped;
	if(!layer->state.visible||!display_layer_map_area(display,layer,local,&mapped))
		RET(0);
	return screen_mark_dirty_locked(&display->screen,&mapped);
}

static int display_layer_screen_flush(screen*scr,const area*dirty){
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
	else if(layer->state.visible&&
	        display_layer_map_area(display,layer,dirty,&mapped)){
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
	CHKRET(screen_required_size(
		mode->width,mode->height,mode->stride,mode->format,&visible
	));
	if(unlikely(mode->buffer_length&&mode->buffer_length<visible))RET(EINVAL);
	if(required)*required=MAX(visible,mode->buffer_length);
	RET(0);
}

static bool display_snapshot_after(
	const display_layer_snapshot*left,const display_layer_snapshot*right
){
	if(left->layer->state.z!=right->layer->state.z)
		return left->layer->state.z>right->layer->state.z;
	return left->layer->sequence>right->layer->sequence;
}

static void display_snapshot_sort(display_layer_snapshot*snapshots,size_t count){
	for(size_t i=1;i<count;i++){
		display_layer_snapshot current=snapshots[i];
		size_t j=i;
		while(j&&display_snapshot_after(&snapshots[j-1],&current)){
			snapshots[j]=snapshots[j-1];
			j--;
		}
		snapshots[j]=current;
	}
}

static void display_snapshot_release(
	display_device*display,display_layer_snapshot*snapshots,
	size_t count,bool committed
){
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
	display_layer_snapshot*snapshots,display_layer_view*views,size_t*count
){
	int r=0;
	size_t current=0,prepared=0;
	area mapped;
	uintn_t flags;
	display_layer*layer;
	if(unlikely(!display||!dirty||!snapshots||!views||!count))RET(EINVAL);
	*count=0;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->composing))r=EBUSY;
	else if(unlikely(display->layer_count>DISPLAY_MAX_LAYERS))r=EOVERFLOW;
	else{
		for(layer=display->layers;layer;layer=layer->next){
			if(unlikely(current>=DISPLAY_MAX_LAYERS)){r=EOVERFLOW;break;}
			snapshots[current++].layer=layer;
		}
		if(!r&&unlikely(current!=display->layer_count))r=EFAULT;
		if(!r)display_snapshot_sort(snapshots,current),display->composing=true;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	if(r)return r;
	for(prepared=0;prepared<current;prepared++){
		display_layer_snapshot*snapshot=&snapshots[prepared];
		screen*scr=&snapshot->layer->screen;
		flags=spinlock_lock_irqsave(&scr->lock);
		if(unlikely(!snapshot->layer->registered||!screen_check_locked(scr)||
		   scr->changing))r=EBUSY;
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
					.width=scr->width,.height=scr->height,
					.stride=scr->stride,.format=scr->format,
					.generation=scr->generation,.frame=scr->frame,
				},
				.buffer=scr->buffer,
			};
			if(scr->dirty_valid&&snapshot->layer->state.visible&&
			   display_layer_map_area(display,snapshot->layer,&scr->dirty,&mapped))
				display_area_merge(dirty,&mapped);
		}
		spinlock_unlock_irqrestore(&scr->lock,flags);
		if(r)break;
	}
	if(r){
		display_snapshot_release(display,snapshots,prepared,false);
		return r;
	}
	*count=current;
	RET(0);
}

static int display_screen_flush(screen*scr,const area*dirty){
	int r=0;
	area composed;
	size_t count=0;
	display_device*display;
	const display_driver*driver;
	display_layer_snapshot snapshots[DISPLAY_MAX_LAYERS];
	display_layer_view views[DISPLAY_MAX_LAYERS];
	if(unlikely(!scr||!dirty||!(display=display_from_device(scr->owner))))RET(ENODEV);
	driver=(const display_driver*)display->dev->driver;
	composed=*dirty;
	if(display->layers_managed){
		CHKRET(display_snapshot_prepare(
			display,&composed,snapshots,views,&count
		));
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
	if(unlikely(!display||!dev||!buffer||!buffer_length||!modes||!mode_count||
	   current_mode>=mode_count||!dev->driver||dev->driver->type!=DRIVER_DISPLAY||
	   dev->data!=display))RET(EINVAL);
	for(i=0;i<mode_count;i++){
		CHKRET(display_mode_required_size(&modes[i],&required));
		if(unlikely(required>buffer_length))RET(ENOSPC);
		for(j=0;j<i;j++)if(unlikely(modes[j].id==modes[i].id))RET(EEXIST);
	}
	memzero(display,sizeof(*display));
	CHKRET(screen_init(
		&display->screen,buffer,buffer_length,
		modes[current_mode].width,modes[current_mode].height,
		modes[current_mode].stride,modes[current_mode].format
	));
	spinlock_init(&display->layer_lock);
	display->dev=dev,display->modes=modes,display->mode_count=mode_count;
	display->current_mode=current_mode,display->registered=true;
	display->screen.owner=dev,display->screen.flush=display_screen_flush;
	display_clients_notify(dev);
	RET(0);
}

screen*display_get_screen(device*dev){
	display_device*display=display_from_device(dev);
	return display?&display->screen:NULL;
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

int display_mode_get(device*dev,size_t index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!mode))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else *mode=display->modes[index];
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_current(device*dev,size_t*index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||(!index&&!mode)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->current_mode>=display->mode_count))r=ENODEV;
	else{
		if(index)*index=display->current_mode;
		if(mode)*mode=display->modes[display->current_mode];
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_set(device*dev,size_t index){
	int r=0;
	bool switch_mode=false;
	area full;
	size_t required;
	uintn_t flags,layer_flags;
	const display_mode*mode;
	const display_driver*driver;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))RET(EINVAL);
	driver=(const display_driver*)dev->driver;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else if(index==display->current_mode)r=0;
	else if(unlikely(display->screen.changing||display->screen.flushing||
	                   display->composing))r=EBUSY;
	else if(unlikely(!driver->ops||!driver->ops->set_mode))r=ENOTSUP;
	else{
		mode=&display->modes[index];
		r=display_mode_required_size(mode,&required);
		if(!r&&required>display->screen.buffer_size)r=ENOSPC;
		if(!r)display->screen.changing=true,switch_mode=true;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(!switch_mode)return r;
	r=driver->ops->set_mode(dev,mode);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(!r){
		display->screen.width=mode->width,display->screen.height=mode->height;
		display->screen.stride=mode->stride,display->screen.format=mode->format;
		display->current_mode=index,display->screen.generation++;
		display->screen.dirty_valid=false;
		full=(area){{0,0},{mode->width,mode->height}};
		r=screen_mark_dirty_locked(&display->screen,&full);
	}
	display->screen.changing=false;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_refresh(device*dev){
	int r=0;
	area mapped;
	uintn_t flags,layer_flags,screen_flags;
	display_layer*layer;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))RET(ENODEV);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(display->screen.changing||display->screen.flushing||
	   display->composing))r=EBUSY;
	else for(layer=display->layers;layer;layer=layer->next){
		screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
		if(unlikely(!screen_check_locked(&layer->screen)))r=EINVAL;
		else if(layer->screen.dirty_valid&&!layer->screen.flushing){
			if(layer->state.visible&&display_layer_map_area(
			   display,layer,&layer->screen.dirty,&mapped))
				r=screen_mark_dirty_locked(&display->screen,&mapped);
			else layer->screen.dirty_valid=false,layer->screen.frame++;
		}
		spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
		if(r)break;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(r)return r;
	return screen_flush(&display->screen);
}

int display_refresh_area(device*dev,const area*dirty){
	screen*scr=display_get_screen(dev);
	if(unlikely(!scr||!dirty))RET(EINVAL);
	return screen_refresh(scr,dirty);
}

static int display_layer_create_owned_int(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner,bool primary,
	display_layer_storage_changed_fn storage_changed
){
	int r=0;
	area full={{0,0},{width,height}};
	uintn_t flags,layer_flags,primary_flags;
	display_layer*current,*layer,*notify=NULL,*primary_layer=NULL;
	display_device*display=display_from_device(dev);
	if(result)*result=NULL;
	if(unlikely(!display||!result||!buffer||!buffer_length||!state||
	   width>INT64_MAX||height>INT64_MAX))RET(EINVAL);
	/* INT32_MIN is the reserved, single-owner background plane. */
	if(unlikely(state->z==INT32_MIN&&!owner))RET(EPERM);
	if(unlikely(primary&&(
	   state->z!=INT32_MIN||!owner||display_hardware_layers(display)
	)))RET(EINVAL);
	if(unlikely(!(layer=zalloc(sizeof(*layer)))))RET(ENOMEM);
	if((r=screen_init(
	   &layer->screen,buffer,buffer_length,width,height,stride,format
	))!=0)goto fail;
	layer->display=display,layer->id=id,layer->owner=owner;
	layer->state=*state;
	if(primary){
		layer->primary=true,layer->fallback_buffer=buffer;
		layer->fallback_length=buffer_length;
		layer->scanout_buffer=display->screen.buffer;
		layer->scanout_length=display->screen.buffer_size;
		layer->storage_changed=storage_changed;
	}
	layer->screen.owner=dev,layer->screen.flush=display_layer_screen_flush;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(display->screen.changing||display->screen.flushing||
	   display->composing))r=EBUSY;
	else if(unlikely(display->layer_count>=DISPLAY_MAX_LAYERS))r=ENOSPC;
	else if(unlikely(display->next_layer_sequence==UINT64_MAX))r=EOVERFLOW;
	else{
		for(current=display->layers;current;current=current->next)
			if(current->id==id){r=EEXIST;break;}
			else if(state->z==INT32_MIN&&current->state.z==INT32_MIN){
				r=EBUSY;
				break;
			}
	}
	if(!r)r=display_damage_layer_locked(display,layer,&full);
	if(!r){
		primary_layer=display_primary_locked(display);
		if(primary&&primary_layer)r=EBUSY;
		else if(!primary&&primary_layer&&primary_layer->direct){
			primary_flags=spinlock_lock_irqsave(&primary_layer->screen.lock);
			display_primary_switch_locked(display,primary_layer,false);
			spinlock_unlock_irqrestore(&primary_layer->screen.lock,primary_flags);
			notify=primary_layer;
		}
	}
	if(!r){
		layer->sequence=display->next_layer_sequence++;
		layer->next=display->layers,display->layers=layer;
		display->layer_count++,display->layers_managed=true;
		layer->registered=true,*result=layer;
		if(primary&&display_primary_eligible_locked(
		   display,layer,&layer->state,display->layer_count
		))display_primary_switch_locked(display,layer,true),notify=layer;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
fail:
	if(r)free(layer);
	return r;
}

int display_layer_create_owned_with_state(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner
){
	return display_layer_create_owned_int(
		dev,result,id,buffer,buffer_length,width,height,stride,format,
		state,owner,false,NULL
	);
}

int display_layer_create_owned_primary(
	device*dev,display_layer**result,uint32_t id,
	void*fallback,size_t fallback_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner,
	display_layer_storage_changed_fn storage_changed
){
	return display_layer_create_owned_int(
		dev,result,id,fallback,fallback_length,width,height,stride,format,
		state,owner,true,storage_changed
	);
}

int display_layer_create_with_state(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state
){
	return display_layer_create_owned_with_state(
		dev,result,id,buffer,buffer_length,width,height,stride,format,
		state,NULL
	);
}

int display_layer_create(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format
){
	display_layer_state state={.opacity=255,.visible=true};
	return display_layer_create_with_state(
		dev,result,id,buffer,buffer_length,width,height,stride,format,&state
	);
}

int display_layer_destroy_owned(display_layer*layer,const void*owner){
	int r=0;
	area full;
	uintn_t flags,layer_flags,screen_flags,primary_flags=0;
	display_layer**entry;
	display_device*display;
	display_layer*primary=NULL,*notify=NULL;
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	display=layer->display;
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||
	        display->composing||layer->screen.changing||layer->screen.flushing))r=EBUSY;
	else{
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		r=display_damage_layer_locked(display,layer,&full);
		if(!r){
			for(entry=&display->layers;*entry&&*entry!=layer;entry=&(*entry)->next);
			if(unlikely(!*entry))r=ENOENT;
			else{
				primary=display_primary_locked(display);
				if(primary&&primary!=layer&&display->layer_count==2&&
				   display_primary_eligible_locked(
					display,primary,&primary->state,1
				   )){
					primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
					display_primary_switch_locked(display,primary,true);
					spinlock_unlock_irqrestore(
						&primary->screen.lock,primary_flags
					);
					notify=primary;
				}
				*entry=layer->next,display->layer_count--;
				layer->registered=false,layer->next=NULL;
			}
		}
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
	if(!r)free(layer);
	return r;
}

int display_layer_destroy(display_layer*layer){
	return display_layer_destroy_owned(layer,NULL);
}

size_t display_layer_count(device*dev){
	size_t count=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))return 0;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered)count=display->layer_count;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return count;
}

screen*display_layer_get_owned_screen(display_layer*layer,const void*owner){
	return display_layer_valid(layer)&&display_layer_owner_matches(layer,owner)?
		&layer->screen:NULL;
}

screen*display_layer_get_screen(display_layer*layer){
	return display_layer_get_owned_screen(layer,NULL);
}

int display_layer_get_info(display_layer*layer,display_layer_info*info){
	int r=0;
	uintn_t flags,screen_flags;
	display_device*display;
	if(unlikely(!info||!display_layer_valid(layer)))RET(EINVAL);
	display=layer->display;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered||!screen_check_locked(&layer->screen)))r=ENODEV;
	else *info=(display_layer_info){
		.id=layer->id,.state=layer->state,
		.buffer_size=layer->screen.buffer_size,
		.width=layer->screen.width,.height=layer->screen.height,
		.stride=layer->screen.stride,.format=layer->screen.format,
		.generation=layer->screen.generation,.frame=layer->screen.frame,
	};
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return r;
}

int display_layer_set_owned_state(
	display_layer*layer,const display_layer_state*state,const void*owner
){
	int r=0;
	area full;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	bool notify=false,want_direct;
	if(unlikely(!state||!display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	if(unlikely(state->z==INT32_MIN&&!owner))RET(EPERM);
	display=layer->display;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||
	        display->composing||layer->screen.changing||layer->screen.flushing))r=EBUSY;
	else if(!display_layer_state_equal(&layer->state,state)){
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		r=display_damage_layer_locked(display,layer,&full);
		if(!r){
			want_direct=display_primary_eligible_locked(
				display,layer,state,display->layer_count
			);
			if(layer->primary&&layer->direct!=want_direct){
				display_primary_switch_locked(display,layer,want_direct);
				notify=true;
			}
			layer->state=*state,layer->screen.generation++;
			r=display_damage_layer_locked(display,layer,&full);
		}
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(notify&&layer->storage_changed)
		layer->storage_changed(layer,layer->owner);
	return r;
}

int display_layer_set_state(
	display_layer*layer,const display_layer_state*state
){
	return display_layer_set_owned_state(layer,state,NULL);
}

int display_layer_set_owned_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve,
	const void*owner
){
	int r=0;
	area old_full,new_full={{0,0},{width,height}};
	size_t bytes,copy_width,copy_height,required;
	void*old_buffer;
	size_t old_buffer_size,old_width,old_height,old_stride;
	color_format old_format;
	uintptr_t old_start,old_end,new_start,new_end;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	if(unlikely(!buffer||!buffer_length||width>INT64_MAX||height>INT64_MAX||
	   !display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	if(unlikely(layer->primary))RET(ENOTSUP);
	CHKRET(screen_required_size(width,height,stride,format,&required));
	if(unlikely(required>buffer_length))RET(ENOSPC);
	display=layer->display;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||
	        display->composing||layer->screen.changing||layer->screen.flushing))r=EBUSY;
	else{
		old_full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		old_buffer=layer->screen.buffer,old_buffer_size=layer->screen.buffer_size;
		old_width=layer->screen.width,old_height=layer->screen.height;
		old_stride=layer->screen.stride,old_format=layer->screen.format;
		if(preserve&&old_format!=format)r=ENOTSUP;
		if(!r&&preserve){
			old_start=(uintptr_t)old_buffer,new_start=(uintptr_t)buffer;
			if(old_buffer_size>UINTN_MAX-old_start||
			   buffer_length>UINTN_MAX-new_start)r=EOVERFLOW;
			else{
				old_end=old_start+old_buffer_size,new_end=new_start+buffer_length;
				if(old_start<new_end&&new_start<old_end)r=EINVAL;
			}
		}
		if(!r)r=display_damage_layer_locked(display,layer,&old_full);
		if(!r)display->screen.changing=true,layer->screen.changing=true;
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(r)return r;
	if(preserve){
		bytes=color_format_bytes(format);
		copy_width=MIN(old_width,width)*bytes;
		copy_height=MIN(old_height,height);
		for(size_t y=0;y<copy_height;y++)memcpy(
			(uint8_t*)buffer+y*stride,
			(const uint8_t*)old_buffer+y*old_stride,copy_width
		);
	}
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	layer->screen.buffer=buffer,layer->screen.buffer_size=buffer_length;
	layer->screen.width=width,layer->screen.height=height;
	layer->screen.stride=stride,layer->screen.format=format;
	layer->screen.dirty_valid=false,layer->screen.generation++;
	r=screen_mark_dirty_locked(&layer->screen,&new_full);
	if(!r)r=display_damage_layer_locked(display,layer,&new_full);
	layer->screen.changing=false,display->screen.changing=false;
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_layer_set_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve
){
	return display_layer_set_owned_surface(
		layer,buffer,buffer_length,width,height,stride,format,preserve,NULL
	);
}

int display_layer_refresh_owned(display_layer*layer,const void*owner){
	screen*scr;
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	if(unlikely(!(scr=display_layer_get_owned_screen(layer,owner))))RET(EPERM);
	return screen_flush(scr);
}

int display_layer_refresh(display_layer*layer){
	return display_layer_refresh_owned(layer,NULL);
}

int display_layer_refresh_owned_area(
	display_layer*layer,const area*dirty,const void*owner
){
	screen*scr;
	if(unlikely(!dirty))RET(EINVAL);
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	if(unlikely(!(scr=display_layer_get_owned_screen(layer,owner))))RET(EPERM);
	return screen_refresh(scr,dirty);
}

int display_layer_refresh_area(display_layer*layer,const area*dirty){
	return display_layer_refresh_owned_area(layer,dirty,NULL);
}

static int console_populate_one(device*pdev){
	int r;
	list_ext*l,*n;
	size_t i=0;
	char buff[128];
	const driver*drv;
	device*ndev;
	if(unlikely(!display_get_screen(pdev)))RET(ENODEV);
	if(likely((l=list_first_ext(pdev->children))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		if(d->driver->type==DRIVER_SERIAL)RET(EALREADY);
	}while((l=n));
	do{
		memzero(buff,sizeof(buff));
		snprintf(buff,sizeof(buff)-1,"console%"FMT_S,i++);
	}while(unlikely(device_find_by_id(buff)));
	if(unlikely(!(drv=driver_find_by_id("screen-vconsole"))))
		e_log_warn(errno?:ENOTSUP,"vconsole driver not found");
	if(unlikely(!(ndev=device_create_by_driver(drv))))
		e_log_warn(errno?:ENOTSUP,"create vconsole failed: %s",strerr);
	strncpy(ndev->id,buff,MIN(sizeof(buff),sizeof(ndev->id))-1);
	if(unlikely((r=device_register(pdev,ndev))!=0))
		e_log_warn(r,"register vconsole failed: %s",strerror(r));
	if(pdev->status==DEVICE_STARTED){
		if(unlikely((r=driver_call_probe(ndev))!=0))
			e_log_warn(r,"probe vconsole failed: %s",strerror(r));
		if(drv->type==DRIVER_SERIAL)serial_logger_register(ndev,LOG_ALL);
	}
	RET(0);
}

int console_populate(void){
	list_ext*l,*n;
	if(likely((l=list_first_ext(drv_devices))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		if(d->driver->type!=DRIVER_DISPLAY)continue;
		if(!d->driver->features.console)continue;
		console_populate_one(d);
	}while((l=n));
	RET(0);
}
