/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"display-core.h"
#include"endpoint-private.h"
#include"frame-private.h"
#include"present-private.h"
#include<kernel/task/wait-event.h>
#include<kernel/interaction/display/display-present.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/core/cmdline.h>
#include<kernel/soc/clock.h>
#include<kernel/time/timer.h>
#include<kernel/video/pixel-ops.h>
#include<kernel/video/kiosk-guard.h>

typedef struct display_layer_snapshot{
	display_layer*layer;
	gfx_bo*bo;
	uint64_t generation;
	area dirty;
	/*
	 * Whether this compose acquired the layer's flushing flag, rather than
	 * finding it already held. Saving the old value and restoring it on
	 * release hands the flag back to an owner that has since finished, and
	 * nothing ever clears it again.
	 */
	bool owns_flushing;
	bool dirty_valid;
	bool visible;
}display_layer_snapshot;

typedef struct display_snapshot_hold{
	display_fence_callback callback;
	work_struct work;
	display_fence*fence;
	display_device*display;
	display_layer_snapshot*snapshots;
	size_t count;
	area composed;
	atomic_t refs;
	atomic_t released;
	volatile bool tearing_down;
}display_snapshot_hold;

static void display_snapshot_hold_get(display_snapshot_hold*hold){
	if(hold)atomic_inc(&hold->refs);
}

static void display_snapshot_release(display_device*display,
	display_layer_snapshot*snapshots,size_t count,bool committed,
	const area*composed);

static bool display_snapshot_hold_release_once(display_snapshot_hold*hold,
	bool committed,const area*composed){
	if(atomic_test_and_set(&hold->released,1))return false;
	display_snapshot_release(hold->display,hold->snapshots,hold->count,
		committed,composed);
	free(hold->snapshots);
	hold->snapshots=NULL;
	return true;
}

static void display_snapshot_hold_put(display_snapshot_hold*hold){
	if(hold&&atomic_dec_and_test(&hold->refs)){
		display_fence_put(hold->fence);
		free(hold);
	}
}

static bool display_snapshot_hold_detach(display_snapshot_hold*hold){
	display_device*display=hold?hold->display:NULL;
	bool owned=false;
	uintn_t flags;
	if(!hold||!display)return false;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	for(unsigned i=0;i<ARRAYLEN(display->fenced_snapshot_hold);i++)
		if(display->fenced_snapshot_hold[i]==hold){
			display->fenced_snapshot_hold[i]=NULL;
			owned=true;
		}
	if(owned)__atomic_store_n(&hold->tearing_down,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return owned;
}

typedef struct display_fenced_redraw{
	display_fence_callback callback;
	display_device*display;
	display_fence*drawn;
}display_fenced_redraw;

/* Taken after whatever lock a compose event is raised under, and takes none. */
static spinlock display_redraw_lock=spinlock_initiator;

/* Queue the redraw which is owed, unless the display goes away. */
static void display_fenced_redraw_queue(display_device*display){
	uintn_t flags=spinlock_lock_irqsave(&display_redraw_lock);
	if(display->fenced_redraw_owed&&!display->fenced_redraw_stopped)
		(void)queue_work(system_wq,&display->fenced_redraw_work);
	spinlock_unlock_irqrestore(&display_redraw_lock,flags);
}

static void display_fenced_redraw_owe(display_device*display){
	uintn_t flags=spinlock_lock_irqsave(&display_redraw_lock);
	display->fenced_redraw_owed=true;
	spinlock_unlock_irqrestore(&display_redraw_lock,flags);
}

/*
 * A busy screen takes no redraw: it stays owed, and the compose event which ends the other flush or mode change
 * queues it again.
 */
static void display_fenced_redraw_work(work_struct*work){
	display_device*display=container_of(work,display_device,fenced_redraw_work);
	area full={{0,0},{display->screen.width,display->screen.height}};
	uintn_t flags=spinlock_lock_irqsave(&display_redraw_lock);
	bool owed=display->fenced_redraw_owed;
	display->fenced_redraw_owed=false;
	spinlock_unlock_irqrestore(&display_redraw_lock,flags);
	if(!owed)return;
	int r=screen_mark_dirty(&display->screen,&full);
	bool marked=!r;
	if(marked)r=screen_flush(&display->screen);
	if(r==EBUSY){
		display_fenced_redraw_owe(display);
		if(marked)return;
		/* It may have become idle before the debt was there to be seen. */
		flags=spinlock_lock_irqsave(&display->screen.lock);
		bool busy=display->screen.changing||display->screen.flushing;
		spinlock_unlock_irqrestore(&display->screen.lock,flags);
		if(!busy)display_fenced_redraw_queue(display);
	}else if(r)log_warn("cannot draw a failed frame again: %s",strerror(r));
}

void display_redraw_later(display_device*display){
	if(!display)return;
	display_fenced_redraw_owe(display);
	display_fenced_redraw_queue(display);
}

/* The present released its buffer: if drawing it failed, it never reached the screen. */
static void display_fenced_redraw_signal(display_fence_callback*callback){
	display_fenced_redraw*redraw=container_of(callback,display_fenced_redraw,callback);
	display_fence_state state={0};
	display_fence_get_state(redraw->drawn,&state);
	if(state.error){
		display_fenced_redraw_owe(redraw->display);
		display_fenced_redraw_queue(redraw->display);
	}
	display_fence_put(redraw->drawn);
	free(redraw);
}

/* Takes redraw, and a reference of its own on drawn. */
static void display_fenced_redraw_watch(display_device*display,display_present*present,
	display_fence*drawn,display_fenced_redraw*redraw){
	display_fence*released=display_present_fence(present,true);
	redraw->callback.signal=display_fenced_redraw_signal;
	redraw->display=display,redraw->drawn=drawn;
	display_fence_get(drawn);
	if(display_fence_add_callback(released,&redraw->callback))display_fenced_redraw_signal(&redraw->callback);
	display_fence_put(released);
}

static void display_snapshot_hold_work(work_struct*work){
	display_snapshot_hold*hold=container_of(work,display_snapshot_hold,work);
	bool owned=display_snapshot_hold_detach(hold);
	display_snapshot_hold_release_once(hold,true,&hold->composed);
	if(owned)display_snapshot_hold_put(hold);
	display_snapshot_hold_put(hold);
}

static void display_snapshot_hold_signal(display_fence_callback*callback){
	display_snapshot_hold*hold=container_of(callback,display_snapshot_hold,callback);
	display_device*display=hold->display;
	bool queued=false,work_ref=false;
	uintn_t flags=spinlock_lock_irqsave(&display->layer_lock);
	if(!__atomic_load_n(&hold->tearing_down,__ATOMIC_ACQUIRE)){
		atomic_inc(&hold->refs);
		work_ref=true;
		queued=queue_work(system_wq,&hold->work);
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	if(work_ref&&!queued)
		display_snapshot_hold_put(hold);
	display_snapshot_hold_put(hold);
}

static void display_screen_release(screen*scr){
	display_device*display;
	if(!scr)return;
	display=(display_device*)((uint8_t*)scr-offsetof(display_device,screen));
	if(scr==&display->screen)atomic_dec(&display->screen_references);
}

bool display_device_get(display_device*display){
	uintn_t flags,layer_flags;
	bool got=false;
	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered||display->unregistering){
		atomic_inc(&display->references);
		got=true;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return got;
}

void display_device_put(display_device*display){
	if(display)atomic_dec(&display->references);
}

static display_client*display_clients;
static display_client*display_clients_tail;
static spinlock display_client_lock=spinlock_initiator;

typedef struct display_client_pending display_client_pending;
struct display_client_pending{
	display_device*display;
	display_client*client;
	display_client_pending*next;
	display_client_pending*client_next;
};

static void display_clients_pending_push_locked(
	display_device*display,display_client_pending*item
){
	display_client*client=item->client;
	display_client_pending**tail;
	item->display=display;
	item->next=NULL;
	for(tail=&display->clients_pending;*tail;tail=&(*tail)->next);
	*tail=item;
	item->client_next=NULL;
	for(tail=&client->pending;*tail;tail=&(*tail)->client_next);
	*tail=item;
}

static void display_clients_pending_unlink_client_locked(display_client_pending*item){
	display_client_pending**link;
	for(link=&item->client->pending;*link;link=&(*link)->client_next)
		if(*link==item){
			*link=item->client_next;
			break;
		}
}

static void display_clients_pending_unlink_locked(display_client_pending*item){
	display_client_pending**link;
	for(link=&item->display->clients_pending;*link;link=&(*link)->next)
		if(*link==item){
			*link=item->next;
			break;
		}
	display_clients_pending_unlink_client_locked(item);
}

static int display_clients_pending_add(display_device*display,display_client*client){
	display_client_pending*item,**tail;
	uintn_t flags;
	int r=0;
	if(unlikely(!display||!client))RET(EINVAL);
	if(unlikely(!(item=malloc(sizeof(*item)))))RET(ENOMEM);
	item->client=client,item->next=NULL,item->client_next=NULL;
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(unlikely(display->client_work_stopping||!client->registered))r=ENODEV;
	else for(tail=&display->clients_pending;*tail;tail=&(*tail)->next)
		if(unlikely((*tail)->client==client)){
			r=EALREADY;
			break;
		}
	if(!r)display_clients_pending_push_locked(display,item);
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	if(r)free(item);
	return r;
}

static void display_clients_pending_clear(display_device*display){
	display_client_pending*item,*next;
	uintn_t flags;
	if(unlikely(!display))return;
	flags=spinlock_lock_irqsave(&display_client_lock);
	item=display->clients_pending;
	display->clients_pending=NULL;
	for(display_client_pending*current=item;current;current=current->next)
		display_clients_pending_unlink_client_locked(current);
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(item){
		next=item->next;
		free(item);
		item=next;
	}
}

void display_clients_schedule(display_device*display){
	uintn_t flags;
	if(unlikely(!display))return;
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(!display->client_work_stopping){
		display->client_retry_generation++;
		if(display->clients_pending)queue_work(system_wq,&display->client_work);
	}
	spinlock_unlock_irqrestore(&display_client_lock,flags);
}

void display_notify(device*dev,uint32_t event){
	display_client*client,*next;
	uintn_t flags;
	if(unlikely(!dev||!event))return;
	flags=spinlock_lock_irqsave(&display_client_lock);
	client=display_clients;
	if(client)client->active++;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(client){
		flags=spinlock_lock_irqsave(&display_client_lock);
		next=client->next;
		if(next)next->active++;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		if(client->notify)client->notify(dev,event);
		flags=spinlock_lock_irqsave(&display_client_lock);
		client->active--;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		client=next;
	}
}

int display_commit_begin(device*dev,uint64_t cookie,uint64_t generation){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	if(!display||!generation)return EINVAL;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	if(display->commit.valid){
		spinlock_unlock_irqrestore(&display->commit_lock,flags);
		return EBUSY;
	}
	display->commit=(display_commit){.cookie=cookie,.generation=generation,.valid=true};
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return 0;
}

bool display_commit_defer(device*dev){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool deferred=false;
	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	if(display->commit.valid)display->commit.deferred=true,deferred=true;
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return deferred;
}

bool display_commit_snapshot(device*dev,display_commit*commit){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool snapped=false;
	if(!display||!commit)return false;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	if(display->commit.valid){
		*commit=display->commit;
		display->commit.deferred=true;
		snapped=true;
	}
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return snapped;
}

bool display_commit_is_deferred(device*dev){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool deferred=false;
	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	deferred=display->commit.valid&&display->commit.deferred;
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return deferred;
}

bool display_commit_take(device*dev,display_commit*commit){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool taken=false;
	if(!display||!commit)return false;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	/* Completion must always identify the batch that it is retiring. */
	if(display->commit.valid&&commit->valid&&(
		display->commit.cookie==commit->cookie&&
		display->commit.generation==commit->generation)){
		*commit=display->commit;
		display->commit.valid=false;
		taken=true;
	}
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return taken;
}

bool display_commit_cancel(device*dev,uint64_t cookie,uint64_t generation){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool canceled=false;
	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->commit_lock);
	if(display->commit.valid&&display->commit.cookie==cookie&&
		display->commit.generation==generation){
		display->commit.valid=false;
		canceled=true;
	}
	spinlock_unlock_irqrestore(&display->commit_lock,flags);
	return canceled;
}

void display_commit_complete(device*dev,const display_commit*commit,int status){
	display_client*client,*next;
	uintn_t flags;
	if(!dev||!commit||!commit->valid)return;
	flags=spinlock_lock_irqsave(&display_client_lock);
	client=display_clients;
	if(client)client->active++;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(client){
		flags=spinlock_lock_irqsave(&display_client_lock);
		next=client->next;
		if(next)next->active++;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		if(client->commit_done)
			client->commit_done(dev,commit->cookie,commit->generation,status);
		flags=spinlock_lock_irqsave(&display_client_lock);
		client->active--;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		client=next;
	}
}

static void display_clients_work(work_struct*work){
	display_device*display=container_of(work,display_device,client_work);
	display_client_pending*item;
	display_client*client;
	device*dev;
	uintn_t flags;
	uint64_t generation;
	unsigned remaining=0;
	int r;
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(display->client_work_stopping){
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		return;
	}
	generation=display->client_retry_generation;
	for(item=display->clients_pending;item;item=item->next)remaining++;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(remaining--){
		bool free_item=true;
		flags=spinlock_lock_irqsave(&display_client_lock);
		if(display->client_work_stopping||!(item=display->clients_pending)){
			spinlock_unlock_irqrestore(&display_client_lock,flags);
			break;
		}
		display->clients_pending=item->next;
		display_clients_pending_unlink_client_locked(item);
		client=item->client,dev=display->dev;
		client->active++;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		r=client->added(dev);
		flags=spinlock_lock_irqsave(&display_client_lock);
		client->active--;
		if(r==EBUSY&&!display->client_work_stopping&&client->registered){
			display_clients_pending_push_locked(display,item);
			free_item=false;
		}
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		if(r&&r!=EBUSY&&r!=EALREADY&&r!=ENODEV&&dev)
			dev_warn(dev,"display client attach failed: %s",strerror(r));
		if(free_item)free(item);
	}
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(!display->client_work_stopping&&display->clients_pending&&
		display->client_retry_generation!=generation)
		queue_work(system_wq,&display->client_work);
	spinlock_unlock_irqrestore(&display_client_lock,flags);
}

int display_client_register(display_client*client){
	int r=0;
	uintn_t flags;
	if(unlikely(!client||!client->added))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(unlikely(client->registered))r=EALREADY;
	else{
		client->next=NULL;
		client->previous=display_clients_tail;
		if(display_clients_tail)display_clients_tail->next=client;
		else display_clients=client;
		display_clients_tail=client;
		client->registered=true;
	}
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	return r;
}

int display_client_unregister(display_client*client){
	display_client_pending*item=NULL,*next;
	uintn_t flags;
	int r=0;
	if(unlikely(!client))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display_client_lock);
	if(unlikely(!client->registered))r=ENODEV;
	else if(unlikely(client->active))r=EBUSY;
	else{
		if(client->previous)client->previous->next=client->next;
		else display_clients=client->next;
		if(client->next)client->next->previous=client->previous;
		else display_clients_tail=client->previous;
		client->next=client->previous=NULL;
		client->registered=false;
		item=client->pending,client->pending=NULL;
		for(display_client_pending*current=item;current;current=next){
			next=current->client_next;
			display_clients_pending_unlink_locked(current);
		}
	}
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(item){
		next=item->client_next;
		free(item);
		item=next;
	}
	return r;
}

static void display_clients_notify(display_device*display){
	display_client*client,*next;
	device*dev=display->dev;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&display_client_lock);
	client=display_clients;
	if(client)client->active++;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(client){
		flags=spinlock_lock_irqsave(&display_client_lock);
		next=client->next;
		if(next)next->active++;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		int r=client->added(dev);
		if(r==EBUSY)r=display_clients_pending_add(display,client);
		flags=spinlock_lock_irqsave(&display_client_lock);
		client->active--;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		if(r&&r!=EALREADY&&r!=ENODEV)
			dev_warn(dev,"display client attach failed: %s",strerror(r));
		client=next;
	}
	display_clients_schedule(display);
}

uint64_t display_compose_epoch(display_device*display){
	return display?__atomic_load_n(&display->compose_events,__ATOMIC_ACQUIRE):0;
}

void display_compose_event(display_device*display){
	if(!display)return;
	__atomic_add_fetch(&display->compose_events,1,__ATOMIC_ACQ_REL);
	wait_queue_wake_all(&display->compose_wait);
	if(__atomic_load_n(&display->fenced_redraw_owed,__ATOMIC_ACQUIRE))display_fenced_redraw_queue(display);
}

int display_compose_wait(display_device*display,uint64_t epoch,unsigned timeout_ms){
	if(unlikely(!display))RET(EINVAL);
	return wait_event_timeout(&display->compose_wait,
		__atomic_load_n(&display->compose_events,__ATOMIC_ACQUIRE)!=epoch,timeout_ms?timeout_ms:1U);
}

/* How long a retry that keeps moving its own epoch sleeps: about a frame. Settable, for the tests. */
unsigned display_compose_retry_ms=16U;

void display_compose_wait_refused(display_device*display,uint64_t epoch,unsigned*looked,unsigned timeout_ms){
	uint64_t now;
	if(unlikely(!display||!looked))return;
	now=display_compose_epoch(display);
	if(now==epoch){
		*looked=0;
		(void)display_compose_wait(display,epoch,timeout_ms);
		return;
	}
	if(!(*looked)++)return;
	(void)display_compose_wait(display,now,MIN(timeout_ms,display_compose_retry_ms));
}

void display_output_idle(screen*scr){
	display_compose_event(display_from_device(scr->owner));
}

void display_layer_idle(screen*scr){
	display_layer*layer=(display_layer*)scr;
	display_compose_event(layer->display);
}

void display_compose_hold_locked(display_device*display){
	display->composing=true;
}

/* The one place composing ends: whoever was refused for it is told. */
void display_compose_drop_locked(display_device*display){
	display->composing=false;
	display_compose_event(display);
}

static void display_screen_flushed(screen*scr,int result){
	display_device*display;
	display_commit commit={0};
	if(unlikely(!scr))return;
	if(!(display=display_from_device(scr->owner)))return;
	if(!result&&display_commit_is_deferred(display->dev)){
		display_clients_schedule(display);
		return;
	}
	/* Synchronous providers have no batch object; snapshot their exact token
	 * before taking it so a stale completion can never consume a later Present. */
	if(display_commit_snapshot(display->dev,&commit)&&
		display_commit_take(display->dev,&commit)){
		display_commit_complete(display->dev,&commit,result);
		display_clients_schedule(display);
		return;
	}
	if(result){
		/* A refused flush is no failed frame: reporting it latches the clock and every later present fails. */
		if(result!=EBUSY&&result!=EAGAIN)
			display_frame_done(display->dev,display_frame_now_ns(),result<0?-result:result);
		return;
	}
	display_notify(display->dev,DISPLAY_NOTIFY_COMMIT_DONE);
	display_clients_schedule(display);
}

static int display_clients_remove(device*dev){
	display_client*client,*previous;
	uintn_t flags;
	int result=0,r;
	flags=spinlock_lock_irqsave(&display_client_lock);
	client=display_clients_tail;
	if(client)client->active++;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	while(client){
		flags=spinlock_lock_irqsave(&display_client_lock);
		previous=client->previous;
		/* Keep the next client alive until its own callback takes over. */
		if(previous)previous->active++;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		r=0;
		if(client->removed){
			r=client->removed(dev);
			if(r==ENODEV||r==ENOENT)r=0;
		}
		flags=spinlock_lock_irqsave(&display_client_lock);
		client->active--;
		if(r&&r!=EBUSY&&r!=EAGAIN&&previous)previous->active--;
		spinlock_unlock_irqrestore(&display_client_lock,flags);
		if(r&&r!=EBUSY&&r!=EAGAIN)return r;
		if(r&&!result)result=r;
		client=previous;
	}
	return result;
}

display_device*display_from_device(device*dev){
	display_device*display;
	if(unlikely(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY))return NULL;
	display=dev->data;
	if(unlikely(!display||!display->registered||display->unregistering||display->dev!=dev))return NULL;
	return display;
}

static bool display_rotation_swaps(uint32_t degrees){
	return degrees==90||degrees==270;
}

void display_device_set_physical_size(display_device*display,uint32_t width_mm,uint32_t height_mm){
	if(unlikely(!display))return;
	/* A single known dimension cannot give a density for both axes. */
	if(!width_mm||!height_mm)width_mm=height_mm=0;
	__atomic_store_n(&display->width_mm,width_mm,__ATOMIC_RELAXED);
	__atomic_store_n(&display->height_mm,height_mm,__ATOMIC_RELAXED);
}

void display_device_set_safe_area(display_device*display,const display_safe_area*area){
	uint32_t count;
	uintn_t flags;
	if(unlikely(!display))return;
	if(!display->registered){
		count=area?MIN(area->cutout_count,DISPLAY_SAFE_AREA_CUTOUT_MAX):0;
		display->safe_area=area?(display_safe_area){
			.clip=area->clip,.invalid=area->invalid,.cutout_count=count,
		}: (display_safe_area){0};
		if(area)memcpy(display->safe_area.cutouts,area->cutouts,
			count*sizeof(area->cutouts[0]));
		if(area)memcpy(display->safe_area.corner_radius,area->corner_radius,
			sizeof(display->safe_area.corner_radius));
		return;
	}
	flags=spinlock_lock_irqsave(&display->screen.lock);
	count=area?MIN(area->cutout_count,DISPLAY_SAFE_AREA_CUTOUT_MAX):0;
	display->safe_area=area?(display_safe_area){
		.clip=area->clip,
		.invalid=area->invalid,
		.cutout_count=count,
	}: (display_safe_area){0};
	if(area)memcpy(
		display->safe_area.cutouts,area->cutouts,
		count*sizeof(area->cutouts[0])
	);
	if(area)memcpy(
		display->safe_area.corner_radius,area->corner_radius,
		sizeof(display->safe_area.corner_radius)
	);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
}

int display_get_safe_area(device*dev,display_safe_area*area){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	if(unlikely(!display||!area))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	*area=display->safe_area;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return 0;
}

int display_get_output_snapshot(
	device*dev,display_safe_area*area,display_mode*mode,screen_info*info,
	uint32_t*width_mm,uint32_t*height_mm
){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	int r=0;
	if(unlikely(!display||!area||!mode||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->current_mode>=display->mode_count))r=ENODEV;
	else if(unlikely(display->screen.changing))r=EBUSY;
	else if(unlikely(!screen_check_locked(&display->screen)))r=EINVAL;
	else{
		*mode=display->modes[display->current_mode];
		*info=(screen_info){
			.buffer_size=display->screen.buffer_size,
			.width=display->screen.width,
			.height=display->screen.height,
			.stride=display->screen.stride,
			.format=display->screen.format,
			.generation=display->screen.generation,
			.frame=display->screen.frame,
		};
		*area=display->safe_area;
		if(width_mm)*width_mm=__atomic_load_n(&display->width_mm,__ATOMIC_RELAXED);
		if(height_mm)*height_mm=__atomic_load_n(&display->height_mm,__ATOMIC_RELAXED);
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_get_safe_area_snapshot(
	device*dev,display_safe_area*area,uint32_t*width,uint32_t*height
){
	display_mode mode;
	screen_info info;
	int r;
	if(unlikely(!area||!width||!height))RET(EINVAL);
	if((r=display_get_output_snapshot(dev,area,&mode,&info,NULL,NULL))!=0)return r;
	if(unlikely(info.width>UINT32_MAX||info.height>UINT32_MAX))RET(EOVERFLOW);
	*width=(uint32_t)info.width;
	*height=(uint32_t)info.height;
	return 0;
}

int display_get_physical_size(device*dev,uint32_t*width_mm,uint32_t*height_mm){
	display_device*display=display_from_device(dev);
	uint32_t width,height;
	if(unlikely(!display||!width_mm||!height_mm))RET(EINVAL);
	width=__atomic_load_n(&display->width_mm,__ATOMIC_RELAXED);
	height=__atomic_load_n(&display->height_mm,__ATOMIC_RELAXED);
	if(!width||!height)RET(ENODATA);
	*width_mm=width,*height_mm=height;
	return 0;
}

int display_get_dpi(device*dev,uint32_t*dpi_x,uint32_t*dpi_y){
	display_mode mode;
	uint32_t width_mm,height_mm;
	uint64_t x,y;
	if(unlikely(!dpi_x||!dpi_y))RET(EINVAL);
	CHKRET(display_get_physical_size(dev,&width_mm,&height_mm));
	CHKRET(display_mode_current(dev,NULL,&mode));
	if(unlikely(mode.width>UINT32_MAX||mode.height>UINT32_MAX))RET(EOVERFLOW);
	/* dpi = pixels * 25.4 / mm, rounded to the nearest integer. */
	x=((uint64_t)mode.width*254U+(uint64_t)width_mm*5U)/((uint64_t)width_mm*10U);
	y=((uint64_t)mode.height*254U+(uint64_t)height_mm*5U)/((uint64_t)height_mm*10U);
	if(unlikely(!x||!y||x>UINT32_MAX||y>UINT32_MAX))RET(ERANGE);
	*dpi_x=(uint32_t)x,*dpi_y=(uint32_t)y;
	if(display_from_device(dev)&&display_rotation_swaps(display_from_device(dev)->rotation))
		*dpi_x=(uint32_t)y,*dpi_y=(uint32_t)x;
	return 0;
}

struct display_rotated{
	screen picture;
	void*buffer;
	size_t length;
	/* Page-backed storage a 2D engine can map, NULL when buffer is plain memory. */
	gfx_bo*bo;
	/* The picture holds a full composition. */
	bool valid;
	/* How the last turn ran, kept to log each change once. */
	bool turned,hardware;
	int fallback;
};

static void display_rotated_storage_free(struct display_rotated*rotated){
	if(rotated->bo)gfx_bo_put(rotated->bo);
	else free(rotated->buffer);
	rotated->bo=NULL,rotated->buffer=NULL,rotated->length=0;
}

static bool display_rotated_valid(const display_device*display){
	return display->rotated&&display->rotated->valid;
}

static bool display_rotation_valid(uint32_t degrees){
	return degrees==0||degrees==90||degrees==180||degrees==270;
}

#define DISPLAY_GEOMETRY_SIZE_BITS 31U
#define DISPLAY_GEOMETRY_SIZE_MASK ((UINT64_C(1)<<DISPLAY_GEOMETRY_SIZE_BITS)-1U)

void display_geometry_publish(display_device*display){
	uint64_t word=((uint64_t)(display->rotation/90U)<<(2U*DISPLAY_GEOMETRY_SIZE_BITS))|
		(((uint64_t)display->screen.height&DISPLAY_GEOMETRY_SIZE_MASK)<<DISPLAY_GEOMETRY_SIZE_BITS)|
		((uint64_t)display->screen.width&DISPLAY_GEOMETRY_SIZE_MASK);
	__atomic_store_n(&display->geometry,word,__ATOMIC_RELEASE);
}

typedef struct display_geometry{
	uint32_t rotation;
	/* The scanout size, and the logical size the turn gives it. */
	uint64_t width,height,logical_width,logical_height;
}display_geometry;

static void display_geometry_read(const display_device*display,display_geometry*geometry){
	uint64_t word=__atomic_load_n(&display->geometry,__ATOMIC_ACQUIRE);
	geometry->rotation=(uint32_t)(word>>(2U*DISPLAY_GEOMETRY_SIZE_BITS))*90U;
	geometry->width=word&DISPLAY_GEOMETRY_SIZE_MASK;
	geometry->height=(word>>DISPLAY_GEOMETRY_SIZE_BITS)&DISPLAY_GEOMETRY_SIZE_MASK;
	bool swap=geometry->rotation==90||geometry->rotation==270;
	geometry->logical_width=swap?geometry->height:geometry->width;
	geometry->logical_height=swap?geometry->width:geometry->height;
}

static void(*display_area_test_hook)(const display_device*,void*);
static void*display_area_test_priv;

void display_area_set_test_hook(void(*hook)(const display_device*,void*),void*priv){
	display_area_test_priv=priv;
	__atomic_store_n(&display_area_test_hook,hook,__ATOMIC_RELEASE);
}

/* display->screen.lock held, or the display not yet published. */
static void display_logical_dims(const display_device*display,uint64_t*width,uint64_t*height){
	bool swap=display_rotation_swaps(display->rotation);
	*width=swap?display->screen.height:display->screen.width;
	*height=swap?display->screen.width:display->screen.height;
}

static int display_rotation_apply(display_device*display){
	int r=0;
	bool changed=false;
	area full;
	uintn_t flags,layer_flags;
	display_layer*primary,*notify=NULL;
	struct display_rotated*released=NULL;
	uint32_t degrees=display->rotation_setting?display->rotation_setting-1U:display->rotation_default;
	if(!display->registered){
		display->rotation=degrees;
		display_geometry_publish(display);
		RET(0);
	}
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->rotation==degrees)r=0;
	else if(unlikely(display->composing||display->screen.changing||display->screen.flushing))r=EBUSY;
	else{
		/* The rotated picture is composed apart from the scanout, so a direct primary moves off it. */
		primary=display_primary_locked(display);
		if(primary&&primary->direct&&degrees){
			uintn_t primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
			r=display_primary_switch_locked(display,primary,false);
			spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
			if(!r)notify=primary;
		}
		if(!r){
			display->rotation=degrees;
			display_geometry_publish(display);
			/*
			 * A turn to the opposite side keeps the picture's size, so it is
			 * reused. Have its next composition cover the whole frame, rather
			 * than rely on an area flush racing the full mark below to keep it.
			 */
			if(display->rotated)display->rotated->valid=false;
			display->screen.generation++;
			full=(area){{0,0},{display->screen.width,display->screen.height}};
			r=screen_mark_dirty_locked(&display->screen,&full);
			changed=true;
		}
		if(!r&&!degrees){
			/* Back upright: a primary that fits the scanout scans out directly again. */
			if(primary&&!primary->direct&&
				display_primary_eligible_locked(display,primary,&primary->state,display->layer_count)){
				uintn_t primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
				if(!display_primary_switch_locked(display,primary,true))notify=primary;
				spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
			}
			/* Nothing composes into the logical picture any more. */
			released=display->rotated,display->rotated=NULL;
		}
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(released){
		display_rotated_storage_free(released);
		free(released);
	}
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
	if(changed){
		dev_info(display->dev,"output rotation %"FMT_U32" degrees",degrees);
		display_frame_bus_rotation_changed(display->dev);
		display_notify(display->dev,DISPLAY_NOTIFY_GEOMETRY_CHANGED);
		display_clients_schedule(display);
		/*
		 * Show the turned picture now rather than at the next damage. EBUSY means
		 * a flush is running, which composes the whole picture marked above.
		 */
		{
			int refreshed=display_refresh(display->dev);
			if(refreshed&&refreshed!=EBUSY)
				dev_warn(display->dev,"refresh after rotation: %s",strerror(refreshed));
		}
	}
	return r;
}

int display_device_set_rotation(display_device*display,uint32_t degrees){
	if(unlikely(!display||!display_rotation_valid(degrees)))RET(EINVAL);
	display->rotation_default=(uint16_t)degrees;
	return display_rotation_apply(display);
}

int display_set_rotation_override(device*dev,bool enabled,uint32_t degrees){
	display_device*display=display_from_device(dev);
	uint16_t old;
	int r;
	if(unlikely(!display||(enabled&&!display_rotation_valid(degrees))))RET(EINVAL);
	old=display->rotation_setting;
	display->rotation_setting=enabled?(uint16_t)(degrees+1U):0;
	if((r=display_rotation_apply(display))!=0)display->rotation_setting=old;
	return r;
}

int display_get_rotation(device*dev,uint32_t*degrees){
	display_device*display=display_from_device(dev);
	display_geometry geometry;
	if(unlikely(!display||!degrees))RET(EINVAL);
	display_geometry_read(display,&geometry);
	*degrees=geometry.rotation;
	RET(0);
}

int display_get_generation(device*dev,uint64_t*generation){
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!generation))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	*generation=display->screen.generation;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	RET(0);
}

int display_get_panel(device*dev,of_node*panel){
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!panel))RET(EINVAL);
	if(!display->panel.fdt)RET(ENOENT);
	*panel=display->panel;
	RET(0);
}

int display_get_scanout_mirror(device*dev,bool*mirror_x,bool*mirror_y){
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!mirror_x||!mirror_y))RET(EINVAL);
	*mirror_x=display->mirror_x,*mirror_y=display->mirror_y;
	RET(0);
}

int display_get_logical_size(device*dev,size_t*width,size_t*height){
	uint64_t w,h;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!width||!height))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	display_logical_dims(display,&w,&h);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	*width=(size_t)w,*height=(size_t)h;
	RET(0);
}

int display_get_geometry_snapshot(device*dev,display_geometry_snapshot*snapshot){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	uint64_t logical_width,logical_height;
	int r=0;
	if(unlikely(!display||!snapshot))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->current_mode>=display->mode_count))r=ENODEV;
	else if(unlikely(display->screen.changing))r=EBUSY;
	else if(unlikely(!screen_check_locked(&display->screen)))r=EINVAL;
	else{
		display_logical_dims(display,&logical_width,&logical_height);
		*snapshot=(display_geometry_snapshot){
			.mode=display->modes[display->current_mode],
			.scanout={
				.buffer_size=display->screen.buffer_size,
				.width=display->screen.width,
				.height=display->screen.height,
				.stride=display->screen.stride,
				.format=display->screen.format,
				.generation=display->screen.generation,
				.frame=display->screen.frame,
			},
			.safe_area=display->safe_area,
			.logical_width=logical_width,
			.logical_height=logical_height,
			.rotation=display->rotation,
			.width_mm=__atomic_load_n(&display->width_mm,__ATOMIC_RELAXED),
			.height_mm=__atomic_load_n(&display->height_mm,__ATOMIC_RELAXED),
		};
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

/*
 * Callers need not hold screen.lock: the turn and the sizes come from one read
 * of the geometry, so a rotation changing meanwhile cannot mix two of them.
 */
bool display_area_to_scanout(const display_device*display,const area*logical,area*scanout){
	uint64_t width,height,x0,y0,x1,y1;
	display_geometry geometry;
	void(*hook)(const display_device*,void*);
	area clipped;
	if(unlikely(!display||!logical||!scanout))return false;
	display_geometry_read(display,&geometry);
	if((hook=__atomic_load_n(&display_area_test_hook,__ATOMIC_ACQUIRE)))hook(display,display_area_test_priv);
	width=geometry.logical_width,height=geometry.logical_height;
	clipped=*logical,area_fix(&clipped);
	x0=clipped.s.x,y0=clipped.s.y;
	x1=MIN(clipped.d.x,width),y1=MIN(clipped.d.y,height);
	if(x0>=x1||y0>=y1)return false;
	switch(geometry.rotation){
	case 90:*scanout=(area){{height-y1,x0},{height-y0,x1}};break;
	case 180:*scanout=(area){{width-x1,height-y1},{width-x0,height-y0}};break;
	case 270:*scanout=(area){{y0,width-x1},{y1,width-x0}};break;
	default:*scanout=(area){{x0,y0},{x1,y1}};break;
	}
	return true;
}

/* The logical area a scanout area shows; the inverse of display_area_to_scanout(). */
static bool display_area_from_scanout(const display_device*display,const area*scanout,area*logical){
	uint64_t width,height,x0,y0,x1,y1;
	display_geometry geometry;
	area clipped;
	display_geometry_read(display,&geometry);
	width=geometry.logical_width,height=geometry.logical_height;
	clipped=*scanout,area_fix(&clipped);
	x0=clipped.s.x,y0=clipped.s.y;
	x1=MIN(clipped.d.x,geometry.width),y1=MIN(clipped.d.y,geometry.height);
	if(x0>=x1||y0>=y1)return false;
	switch(geometry.rotation){
	case 90:*logical=(area){{y0,height-x1},{y1,height-x0}};break;
	case 180:*logical=(area){{width-x1,height-y1},{width-x0,height-y0}};break;
	case 270:*logical=(area){{width-y1,x0},{width-y0,x1}};break;
	default:*logical=(area){{x0,y0},{x1,y1}};break;
	}
	return true;
}

/*
 * Where layers compose: the scanout itself, or the logical picture of a
 * rotated output, (re)allocated for the current mode. *fresh reports a
 * picture with no content yet. Callers hold overlay_lock or composing.
 */
static screen*display_compose_target(display_device*display,bool*fresh){
	screen*picture;
	uint64_t width,height;
	size_t bytes,stride,required;
	if(fresh)*fresh=false;
	if(!display->rotation)return &display->screen;
	display_logical_dims(display,&width,&height);
	if(!display->rotated&&unlikely(!(display->rotated=zalloc(sizeof(*display->rotated))))){
		errno=ENOMEM;
		return NULL;
	}
	picture=&display->rotated->picture;
	if(picture->buffer&&picture->buffer==display->rotated->buffer&&
		picture->width==width&&picture->height==height&&picture->format==display->screen.format)
		return picture;
	bytes=color_format_bytes(display->screen.format);
	if(unlikely(!bytes||!width||!height||width>SIZE_MAX/bytes||width>UINT32_MAX||height>UINT32_MAX)){
		errno=ENOTSUP;
		return NULL;
	}
	stride=(size_t)width*bytes;
	if(unlikely((size_t)height>SIZE_MAX/stride)){errno=EOVERFLOW;return NULL;}
	required=stride*(size_t)height;
	{
		/*
		 * A new size gets new storage, sized exactly so a 2D engine sees the
		 * picture's own bounds: page-backed when possible, plain otherwise.
		 */
		struct display_rotated old=*display->rotated;
		gfx_bo*bo=NULL;
		void*buffer=NULL;
		if(gfx_bo_create_cached((uint32_t)width,(uint32_t)height,stride,display->screen.format,&bo)==0&&
			bo->cpu&&bo->size>=required)buffer=bo->cpu;
		else{
			if(bo)gfx_bo_put(bo),bo=NULL;
			buffer=zalloc(required);
		}
		if(unlikely(!buffer)){errno=ENOMEM;return NULL;}
		display->rotated->bo=bo,display->rotated->buffer=buffer,display->rotated->length=required;
		display_rotated_storage_free(&old);
	}
	display->rotated->valid=false;
	if(screen_init(picture,display->rotated->buffer,display->rotated->length,
		width,height,stride,display->screen.format)!=0)return NULL;
	if(fresh)*fresh=true;
	return picture;
}

/* Log once each time the turn moves between a 2D engine and gfx2d's software, or for a new reason. */
static void display_rotate_note(display_device*display,bool hardware,int fallback){
	struct display_rotated*rotated=display->rotated;
	if(rotated->turned&&rotated->hardware==hardware&&rotated->fallback==fallback)return;
	rotated->turned=true,rotated->hardware=hardware,rotated->fallback=fallback;
	if(hardware)dev_info(display->dev,"rotation turns on a 2D engine");
	else if(fallback==ENOTSUP||fallback==EBUSY)
		dev_info(display->dev,"rotation turns in gfx2d software on %d CPUs: no 2D engine takes the turn (%s)",
			gfx2d_rotate_strip_count((uint32_t)display->screen.width,(uint32_t)display->screen.height),
			strerror(fallback));
	else dev_warn(display->dev,"rotation turns in gfx2d software: the 2D engine failed: %s",strerror(fallback));
}

int display_rotation_last_turn(const display_device*display,bool*hardware,int*fallback){
	if(unlikely(!display||!display->rotated||!display->rotated->turned))RET(ENOENT);
	if(hardware)*hardware=display->rotated->hardware;
	if(fallback)*fallback=display->rotated->fallback;
	RET(0);
}

static int display_rotate_to_scanout(display_device*display,const area*logical,area*scanout){
	screen*picture=&display->rotated->picture,*output=&display->screen;
	area clipped;
	gfx_bo source,destination;
	gfx2d_op op;
	int r;
	if(!display_area_to_scanout(display,logical,scanout))RET(ERANGE);
	clipped=*logical,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,picture->width),clipped.d.y=MIN(clipped.d.y,picture->height);
	source=(gfx_bo){.cpu=picture->buffer,.size=picture->buffer_size,.width=picture->width,
		.height=picture->height,.stride=picture->stride,.format=picture->format};
	destination=(gfx_bo){.cpu=output->buffer,.size=output->buffer_size,.width=output->width,
		.height=output->height,.stride=output->stride,.format=output->format,.writable=true};
	/* The picture's page-backed storage lets an engine that maps pages read it. */
	op=(gfx2d_op){.src=display->rotated->bo?:&source,.dst=&destination,.cmd={.op=GFX2D_ROTATE,
		.rotation=display->rotation,
		.from={clipped.s.x,clipped.s.y,clipped.d.x-clipped.s.x,clipped.d.y-clipped.s.y},
		.to={scanout->s.x,scanout->s.y,scanout->d.x-scanout->s.x,scanout->d.y-scanout->s.y}}};
	if((r=gfx2d_validate(&op))!=0)RET(r);
	/*
	 * Always through gfx2d: a 2D engine when one takes the turn, gfx2d's own
	 * software otherwise, so a new engine needs no change here.
	 */
	if((r=gfx2d_accelerate(&op))==0){
		display_rotate_note(display,true,0);
		RET(0);
	}
	display_rotate_note(display,false,r);
	return gfx2d_cpu_exec(&op);
}

display_layer*display_layer_valid(display_layer*layer){
	if(unlikely(!layer||!layer->registered||!layer->display||
		!layer->display->registered||layer->display->unregistering||
		layer->display->dev!=layer->screen.owner))
		return NULL;
	return layer;
}

bool display_layer_owner_matches(const display_layer*layer,const void*owner){
	return layer&&(!layer->owner||layer->owner==owner);
}

bool display_hardware_layers(const display_device*display){
	const display_driver*driver;
	display_safe_area safe_area;
	area content;
	uint32_t width,height;
	uintn_t flags;
	if(unlikely(!display||!display->dev||!display->dev->driver))return false;
	flags=spinlock_lock_irqsave((spinlock*)&display->screen.lock);
	safe_area=display->safe_area;
	width=(uint32_t)display->screen.width;
	height=(uint32_t)display->screen.height;
	spinlock_unlock_irqrestore((spinlock*)&display->screen.lock,flags);
	if(!display_safe_area_empty(&safe_area)){
		if(display_safe_area_content_rect(&safe_area,width,height,&content)!=0||
			content.s.x||content.s.y||content.d.x!=width||content.d.y!=height)
			return false;
	}
	driver=(const display_driver*)display->dev->driver;
	return driver->ops&&driver->ops->compose;
}

bool display_has_hardware_layers(device*dev){
	return display_hardware_layers(display_from_device(dev));
}

device*display_dma_device(device*dev){
	display_device*display=display_from_device(dev);
	return display&&display->dma_dev?display->dma_dev:dev;
}

int display_scanout_claim(device*dev,const void*owner,const char*name){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	int r=0;
	if(unlikely(!display||!owner||!name||!*name))RET(EINVAL);
	if((r=kiosk_guard_display_check(owner))!=0)return r;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->unregistering))r=ENODEV;
	else if(display->scanout_owner&&display->scanout_owner!=owner)r=EBUSY;
	else{
		display->scanout_owner=owner;
		strlcpy(display->scanout_name,name,sizeof(display->scanout_name));
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

void display_scanout_release(device*dev,const void*owner){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	if(unlikely(!display||!owner))return;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(display->scanout_owner==owner){
		display->scanout_owner=NULL;
		display->scanout_name[0]=0;
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
}

int display_scanout_get(device*dev,const void**owner,char*name,size_t size){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	if(unlikely(!display||!owner||(!name&&size)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	*owner=display->scanout_owner;
	if(name&&size)strlcpy(name,display->scanout_name,size);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return 0;
}

display_layer*display_primary_locked(display_device*display){
	for(display_layer*layer=display?display->layers:NULL;layer;layer=layer->next)
		if(layer->primary)return layer;
	return NULL;
}

bool display_primary_eligible_locked(const display_device*display,const display_layer*layer,const display_layer_state*state,size_t layer_count){
	return display&&layer&&state&&layer->primary&&layer_count==1&&!display->rotation&&
		state->visible&&state->opaque&&state->opacity==255&&
		state->x==0&&state->y==0&&
		!state->geometry.source_x&&!state->geometry.source_y&&
		state->geometry.source_width==layer->screen.width&&
		state->geometry.source_height==layer->screen.height&&
		state->geometry.destination_width==layer->screen.width&&
		state->geometry.destination_height==layer->screen.height&&
		layer->screen.width==display->screen.width&&
		layer->screen.height==display->screen.height&&
		layer->screen.stride==display->screen.stride&&
		layer->screen.format==display->screen.format;
}

/* display->screen, display->layer_lock, and layer->screen must be locked. */
int display_primary_switch_locked(display_device*display,display_layer*layer,bool direct){
	void*target;
	size_t required=0,target_length;
	int r;
	if(unlikely(!display||!layer||!layer->primary))RET(EINVAL);
	if(layer->direct==direct)RET(0);
	target=direct?layer->scanout_buffer:layer->fallback_buffer;
	target_length=direct?layer->scanout_length:layer->fallback_length;
	if(unlikely(!target||!target_length))RET(ENOSPC);
	r=screen_required_size(layer->screen.width,layer->screen.height,layer->screen.stride,layer->screen.format,&required);
	if(unlikely(r))return r;
	if(unlikely(required>target_length||required>layer->screen.buffer_size))RET(ENOSPC);
	memmove(target,layer->screen.buffer,required);
	layer->screen.buffer=target,layer->screen.buffer_size=target_length;
	layer->screen.generation++,layer->direct=direct;
	RET(0);
}

static bool display_direct_view(const screen*output,const display_layer_view*views,size_t count){
	const display_layer_view*view;
	if(unlikely(!output||!views||count!=1))return false;
	view=&views[0];
	if(!display_layer_geometry_is_identity(&view->info))return false;
	return view->buffer==output->buffer&&view->info.state.visible&&
		view->info.state.opaque&&view->info.state.opacity==255&&
		view->info.state.x==0&&view->info.state.y==0&&
		view->info.width==output->width&&view->info.height==output->height&&
		view->info.stride==output->stride&&view->info.format==output->format;
}

int display_layer_geometry_normalize(
	display_layer_geometry*geometry,size_t width,size_t height
){
	bool empty;
	if(!geometry||!width||!height||width>UINT32_MAX||height>UINT32_MAX)
		return EINVAL;
	empty=!geometry->source_x&&!geometry->source_y&&
		!geometry->source_width&&!geometry->source_height&&
		!geometry->destination_width&&!geometry->destination_height;
	if(empty){
		*geometry=(display_layer_geometry){
			.source_width=(uint32_t)width,.source_height=(uint32_t)height,
			.destination_width=(uint32_t)width,
			.destination_height=(uint32_t)height,
		};
		return 0;
	}
	if(!geometry->source_width||!geometry->source_height||
		!geometry->destination_width||!geometry->destination_height||
		geometry->source_x>width||geometry->source_y>height||
		geometry->source_width>width-geometry->source_x||
		geometry->source_height>height-geometry->source_y)
		return EINVAL;
	return 0;
}

bool display_layer_geometry_is_identity(const display_layer_info*info)
{
	display_layer_geometry geometry;

	if(!info)return false;
	geometry=info->geometry;
	if(display_layer_geometry_normalize(&geometry,info->width,info->height))
		return false;
	return !geometry.source_x&&!geometry.source_y&&
		geometry.source_width==info->width&&
		geometry.source_height==info->height&&
		geometry.destination_width==info->width&&
		geometry.destination_height==info->height;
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

static bool display_map_axis_geometry(int64_t position,
	uint32_t source_origin,uint32_t source_extent,uint32_t destination_extent,
	uint64_t source_start,uint64_t source_end,uint64_t output_limit,
	uint64_t*dest_start,uint64_t*dest_end){
	uint64_t relative_start,relative_end,destination_start,destination_end;
	if(source_start<source_origin)source_start=source_origin;
	if(source_end>(uint64_t)source_origin+source_extent)
		source_end=(uint64_t)source_origin+source_extent;
	if(source_start>=source_end||!source_extent||!destination_extent)return false;
	relative_start=source_start-source_origin;
	relative_end=source_end-source_origin;
	if(relative_start>UINT64_MAX/destination_extent||
		relative_end>UINT64_MAX/destination_extent)return false;
	destination_start=relative_start*destination_extent/source_extent;
	destination_end=(relative_end*destination_extent+source_extent-1U)/source_extent;
	if(destination_start>=destination_end)return false;
	return display_map_axis(position,destination_start,destination_end,output_limit,
		dest_start,dest_end);
}

bool display_layer_map_area(const display_device*display,const display_layer*layer,const area*source,area*dest){
	uint64_t width,height;
	area local;
	display_layer_geometry geometry;
	if(unlikely(!display||!layer||!source||!dest))return false;
	local=*source,area_fix(&local);
	local.d.x=MIN(local.d.x,layer->screen.width);
	local.d.y=MIN(local.d.y,layer->screen.height);
	if(local.s.x>=local.d.x||local.s.y>=local.d.y)return false;
	display_logical_dims(display,&width,&height);
	geometry=layer->state.geometry;
	if(display_layer_geometry_normalize(&geometry,layer->screen.width,layer->screen.height))
		return false;
	return display_map_axis_geometry(layer->state.x,geometry.source_x,
		geometry.source_width,geometry.destination_width,local.s.x,local.d.x,
		width,&dest->s.x,&dest->d.x)&&
		display_map_axis_geometry(layer->state.y,geometry.source_y,
		geometry.source_height,geometry.destination_height,local.s.y,local.d.y,
		height,&dest->s.y,&dest->d.y);
}

bool display_layer_map_scanout(const display_device*display,const display_layer*layer,const area*source,area*dest){
	area mapped;
	return display_layer_map_area(display,layer,source,&mapped)&&display_area_to_scanout(display,&mapped,dest);
}

bool display_layer_state_equal(const display_layer_state*left,const display_layer_state*right){
	return left->x==right->x&&left->y==right->y&&left->z==right->z&&
		left->opacity==right->opacity&&left->visible==right->visible&&
		left->opaque==right->opaque&&left->overlay==right->overlay&&
		left->corner_radius==right->corner_radius&&
		!memcmp(&left->geometry,&right->geometry,sizeof(left->geometry));
}

int display_damage_layer_locked(display_device*display,display_layer*layer,const area*local){
	area mapped;
	if(!layer->state.visible||!display_layer_map_scanout(display,layer,local,&mapped))
		RET(0);
	return screen_mark_dirty_locked(&display->screen,&mapped);
}

static void display_layer_complete_hidden(display_device*display){
	display_commit commit={0};
	if(display_commit_snapshot(display->dev,&commit)&&
		display_commit_take(display->dev,&commit)){
		display_commit_complete(display->dev,&commit,0);
		display_clients_schedule(display);
	}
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
	if(layer->state.overlay&&!display_hardware_layers(display))return display_overlay_paint(layer);
	output_flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!layer->registered||display->composing))r=EBUSY;
	else if(unlikely(display->screen.changing||display->screen.flushing))r=EBUSY;
	else if(layer->state.visible&&display_layer_map_scanout(display,layer,dirty,&mapped))
		visible=true;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,output_flags);
	if(r)return r;
	if(!visible){
		display_layer_complete_hidden(display);
		return 0;
	}
	/*
	 * Flush only this layer's mapped rect. screen_flush would compose the
	 * union of leftover output dirty (often the full scanout) and livelock
	 * virtio-gpu once many windows exist.
	 */
	return screen_refresh_replace(&display->screen,&mapped);
}

/* A layer's own flush counts its frame only once the output is done with it. */
void display_layer_screen_flushed(screen*scr,int result){
	display_layer*layer=(display_layer*)scr;
	if(!result&&!__atomic_exchange_n(&layer->first_frame_told,true,__ATOMIC_ACQ_REL))
		display_notify(layer->display->dev,DISPLAY_NOTIFY_FIRST_FRAME);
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

static bool display_area_contains(const area*outer,const area*inner){
	return inner->s.x>=outer->s.x&&inner->s.y>=outer->s.y&&
		inner->d.x<=outer->d.x&&inner->d.y<=outer->d.y;
}

static bool display_area_overlap(const area*left,const area*right){
	return left&&right&&
		left->s.x<right->d.x&&right->s.x<left->d.x&&
		left->s.y<right->d.y&&right->s.y<left->d.y;
}

static bool display_layer_intersects_dirty(
	const display_device*display,const display_layer*layer,const area*dirty
){
	area local,mapped;
	if(!layer||!dirty)return false;
	if(layer->state.overlay)return true;
	if(!layer->state.visible)return false;
	local=(area){{0,0},{layer->screen.width,layer->screen.height}};
	if(!display_layer_map_area(display,layer,&local,&mapped))return false;
	return display_area_overlap(&mapped,dirty);
}

static void display_snapshot_release(
	display_device*display,display_layer_snapshot*snapshots,size_t count,
	bool committed,const area*composed
){
	uintn_t flags;
	bool first_frame=false;
	for(size_t i=0;i<count;i++){
		screen*scr=&snapshots[i].layer->screen;
		area mapped;
		bool covered;
		flags=spinlock_lock_irqsave(&scr->lock);
		covered=false;
		if (committed && composed && snapshots[i].visible &&
		    snapshots[i].dirty_valid && scr->dirty_valid &&
		    scr->generation == snapshots[i].generation &&
		    display_layer_map_area(display, snapshots[i].layer,
					   &snapshots[i].dirty, &mapped))
			covered = display_area_contains(composed, &mapped);
		if (covered) {
			scr->dirty_valid = false;
			if (!scr->frame++)
				first_frame = true;
		}
		if(snapshots[i].owns_flushing)screen_set_flushing_locked(scr,false);
		spinlock_unlock_irqrestore(&scr->lock,flags);
		gfx_bo_put(snapshots[i].bo);
	}
	flags=spinlock_lock_irqsave(&display->layer_lock);
	bool held=false;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_snapshot_hold);i++)
		if(display->fenced_snapshot_hold[i])held=true;
	if(!held)display_compose_drop_locked(display);
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	display_clients_schedule(display);
	if(first_frame)display_notify(display->dev,DISPLAY_NOTIFY_FIRST_FRAME);
}

static int display_snapshot_prepare(
	display_device*display,area*dirty,
	display_layer_snapshot**snapshot_result,
	display_layer_view**view_result,size_t*count,bool include_all
){
	int r=0;
	size_t expected=0,current=0,prepared=0;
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
		display_compose_hold_locked(display);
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
			if(display->overlays_held&&layer->state.overlay)continue;
			if(!include_all&&!display_layer_intersects_dirty(display,layer,dirty))continue;
			snapshots[current++].layer=layer;
		}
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
			snapshot->owns_flushing=!scr->flushing;
			snapshot->generation=scr->generation;
			snapshot->dirty_valid=scr->dirty_valid;
			snapshot->visible = snapshot->layer->state.visible;
			if(scr->dirty_valid)snapshot->dirty=scr->dirty;
			screen_set_flushing_locked(scr,true);
			views[prepared]=(display_layer_view){
				.info={
					.id=snapshot->layer->id,
					.state=snapshot->layer->state,
					.buffer_size=scr->buffer_size,
					.width=scr->width,
					.height=scr->height,
					.stride=scr->stride,
					.format=scr->format,
					.geometry=snapshot->layer->state.geometry,
					.generation=scr->generation,
					.frame=scr->frame,
				},
				.buffer=scr->buffer,
				.bo=snapshot->layer->bo,
			};
			snapshot->bo=snapshot->layer->bo;
			gfx_bo_get(snapshot->bo);
			/*
			 * Do not expand the flush rectangle to every layer's dirty
			 * region. Overlay cursor moves would union a 12x18 sprite
			 * with a fullscreen client dirty, compositor_clear that AABB,
			 * and wipe the scanout.
			 */
		}
		spinlock_unlock_irqrestore(&scr->lock,flags);
		if(r)break;
	}
	if(r){
		display_snapshot_release(display,snapshots,prepared,false,NULL);
		goto free_arrays;
	}
	*snapshot_result=snapshots,*view_result=views,*count=current;
	RET(0);
fail:
	display_snapshot_release(display,NULL,0,false,NULL);
free_arrays:
	free(views);
	free(snapshots);
	return r;
}

static int display_scanout_flush(display_device*display,const area*dirty){
	const display_driver*driver;
	area clipped;
	if(unlikely(!display||!dirty||!display->dev||!display->dev->driver))RET(ENODEV);
	driver=(const display_driver*)display->dev->driver;
	if(display->rotation){
		/* Overlay damage is logical: turn it onto the scanout first. */
		if(!display_rotated_valid(display)){
			/* Nothing composed yet: leave the whole picture to the next flush. */
			clipped=(area){{0,0},{display->screen.width,display->screen.height}};
			(void)screen_mark_dirty(&display->screen,&clipped);
			RET(0);
		}
		CHKRET(display_rotate_to_scanout(display,dirty,&clipped));
		if(!driver->ops||!driver->ops->flush)RET(0);
		display->scanout_frame=true;
		return driver->ops->flush(display->dev,&clipped);
	}
	if(!driver->ops||!driver->ops->flush)RET(0);
	clipped=*dirty,area_fix(&clipped);
	if(unlikely(clipped.s.x>=display->screen.width||clipped.s.y>=display->screen.height))RET(ERANGE);
	clipped.d.x=MIN(clipped.d.x,display->screen.width);
	clipped.d.y=MIN(clipped.d.y,display->screen.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(EINVAL);
	return driver->ops->flush(display->dev,&clipped);
}

static void display_fenced_release_completed(display_device*display){
	for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++){
		display_present*present=display->fenced_present[i];
		display_fence*fence;
		display_fence_state state;
		if(!present)continue;
		fence=display_present_fence(present,true);
		display_fence_get_state(fence,&state);
		display_fence_put(fence);
		if(state.complete){
			display_snapshot_hold*hold;
			uintn_t flags=spinlock_lock_irqsave(&display->layer_lock);
			hold=display->fenced_snapshot_hold[i];
			if(hold)display_snapshot_hold_get(hold);
			spinlock_unlock_irqrestore(&display->layer_lock,flags);
			if(hold){
				bool owned=display_snapshot_hold_detach(hold);
				flush_work(&hold->work);
				display_snapshot_hold_release_once(hold,false,NULL);
				if(owned)display_snapshot_hold_put(hold);
				display_snapshot_hold_put(hold);
			}
			display_present_put(present);
			display->fenced_present[i]=NULL;
		}
	}
}

static int display_fenced_destroy(display_device*display);

static int display_fenced_bo_free(display_device*display,unsigned slot){
	gfx_bo*bo=display->fenced_bo[slot];
	device*dma_dev=NULL;
	void*dma_cpu=NULL;
	dma_addr_t dma_addr=UINT64_MAX;
	size_t dma_size=0;
	if(!bo)return 0;
	if(bo->dma){
		if(__atomic_load_n(&bo->refs,__ATOMIC_ACQUIRE)>1U)return EBUSY;
		dma_dev=bo->dma_device;
		dma_cpu=bo->cpu;
		dma_addr=bo->dma_address;
		dma_size=bo->size;
	}
	display->fenced_bo[slot]=NULL;
	gfx_bo_put(bo);
	if(dma_dev&&dma_cpu)
		return dma_free_coherent_checked(dma_dev,dma_size,dma_cpu,dma_addr);
	return 0;
}

static int display_fenced_bo_alloc(display_device*display,unsigned slot,const screen*scr){
	device*dma_dev=display->dma_dev;
	if(dma_dev&&scr->height&&scr->stride<=SIZE_MAX/scr->height){
		size_t size=scr->stride*scr->height;
		dma_addr_t dma=UINT64_MAX;
		void*cpu=size?dma_alloc_noncontiguous(dma_dev,size,&dma):NULL;
		if(cpu){
			int r=dma!=UINT64_MAX?gfx_bo_import_dma(dma_dev,cpu,dma,size,
				scr->width,scr->height,scr->stride,scr->format,
				&display->fenced_bo[slot]):ERANGE;
			if(!r){
				/* The CPU seldom draws here, and takes it first: no cache work for the frames between. */
				display->fenced_bo[slot]->cpu_managed=true;
				return 0;
			}
			(void)dma_free_coherent_checked(dma_dev,size,cpu,dma);
		}else if(size){
			(void)dma_cleanup_failed_coherent(dma_dev);
		}
	}
	return gfx_bo_create_private(scr->width,scr->height,scr->stride,
		scr->format,&display->fenced_bo[slot]);
}

static int display_fenced_prepare(display_device*display){
	screen*scr=&display->screen;
	bool all_bos=true,any_bo=false;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_bo);i++){
		if(display->fenced_bo[i])any_bo=true;
		else all_bos=false;
	}
	if(display->fenced_gfx_queue&&all_bos&&
		display->fenced_generation==scr->generation&&
		display->fenced_width==scr->width&&display->fenced_height==scr->height&&
		display->fenced_stride==scr->stride&&display->fenced_format==scr->format)
		return 0;
	if(display->fenced_gfx_queue||any_bo){
		display_fenced_release_completed(display);
		for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++)
			if(display->fenced_present[i])return ENOTSUP;
		int r=display_fenced_destroy(display);
		if(r)return r;
	}
	display->fenced_gfx_queue=gfx2d_queue_create();
	if(!display->fenced_gfx_queue)return ENOMEM;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_bo);i++){
		int r=display_fenced_bo_alloc(display,i,scr);
		if(r){
			for(unsigned j=0;j<i;j++)(void)display_fenced_bo_free(display,j);
			gfx2d_queue_destroy(display->fenced_gfx_queue);
			display->fenced_gfx_queue=NULL;
			return r;
		}
	}
	display->fenced_slot=0;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_dirty);i++){
		display->fenced_dirty[i]=(area){{0,0},{scr->width,scr->height}};
		display->fenced_dirty_valid[i]=true;
	}
	display->fenced_generation=scr->generation;
	display->fenced_width=scr->width,display->fenced_height=scr->height;
	display->fenced_stride=scr->stride,display->fenced_format=scr->format;
	return 0;
}

static void display_area_union(area*dst,const area*src){
	dst->s.x=MIN(dst->s.x,src->s.x);
	dst->s.y=MIN(dst->s.y,src->s.y);
	dst->d.x=MAX(dst->d.x,src->d.x);
	dst->d.y=MAX(dst->d.y,src->d.y);
}

static int display_fenced_flush(display_device*display,
	const display_layer_view*views,size_t count,
	display_layer_snapshot**snapshots,size_t snapshot_count,area*composed){
	display_frame_state clock;
	display_present_queue*queue;
	display_present*present=NULL;
	display_fence*acquire=NULL;
	area full,frame_dirty,compose_dirty;
	screen target;
	gfx_bo*bo=NULL;
	display_snapshot_hold*hold=NULL;
	bool hold_installed=false;
	bool composed_slot=false;
	uint64_t sequence=0;
	unsigned slot=0;
	int r;
	const display_driver*driver=(const display_driver*)display->dev->driver;
	if(!driver||!driver->ops||!driver->ops->present||!driver->ops->present_check)
		return ENOTSUP;
	if(!gfx2d_hardware_available())return ENOTSUP;
	if(!display->dev||!display->dev->of.fdt)return ENOTSUP;
	if(!display->endpoint)return ENOTSUP;
	CHKRET(display_fenced_prepare(display));
	display_fenced_release_completed(display);
	for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++){
		unsigned candidate=(display->fenced_slot+i)%ARRAYLEN(display->fenced_present);
		if(!display->fenced_present[candidate]){slot=candidate;bo=display->fenced_bo[slot];break;}
	}
	if(!bo)return EBUSY;
	hold=calloc(1,sizeof(*hold));
	if(!hold)return ENOMEM;
	display_fenced_redraw*redraw=calloc(1,sizeof(*redraw));
	if(!redraw){free(hold);return ENOMEM;}
	full=(area){{0,0},{display->screen.width,display->screen.height}};
	frame_dirty=composed?*composed:full;
	area_fix(&frame_dirty);
	if(frame_dirty.s.x>=full.d.x||frame_dirty.s.y>=full.d.y)frame_dirty=full;
	else{
		frame_dirty.d.x=MIN(frame_dirty.d.x,full.d.x);
		frame_dirty.d.y=MIN(frame_dirty.d.y,full.d.y);
		if(frame_dirty.s.x>=frame_dirty.d.x||frame_dirty.s.y>=frame_dirty.d.y)
			frame_dirty=full;
	}
	compose_dirty=frame_dirty;
	if(display->fenced_dirty_valid[slot])
		display_area_union(&compose_dirty,&display->fenced_dirty[slot]);
	r=display_gfx2d_compose_queue(display->fenced_gfx_queue,views,count,&compose_dirty,bo,&sequence);
	/* An earlier frame failed, and its buffer holds anything: draw this one whole. */
	if(r==EIO||r==ETIMEDOUT)compose_dirty=frame_dirty=full,r=ENOTSUP;
	if(r==ENOTSUP){
		if(__atomic_exchange_n(&bo->cpu_error,0,__ATOMIC_ACQ_REL))compose_dirty=frame_dirty=full;
		r=gfx_bo_cpu_acquire(bo);
		if(!r)r=screen_init(&target,bo->cpu,bo->size,bo->width,bo->height,bo->stride,bo->format);
		if(!r)r=display_software_compose(&target,views,count,&compose_dirty);
		if(!r){
			acquire=display_fence_create();
			if(!acquire)r=ENOMEM;
			else{
				display_fence_state ready={0};
				(void)display_fence_signal(acquire,&ready);
			}
		}
	}else if(!r)r=gfx2d_queue_fence(display->fenced_gfx_queue,sequence,&acquire);
	if(r)goto out;
	composed_slot=true;
	queue=display_present_queue_get_display(display);
	if(!queue){r=errno?:ENODEV;goto out;}
	r=display_frame_get(display->dev,&clock);
	if(!r)r=display_present_submit_scene(queue,clock.generation,bo,&full,acquire,0,
		clock.sequence,&present);
	display_present_queue_put(queue);
	if(r){
		if(sequence)r=gfx2d_wait(display->fenced_gfx_queue,sequence,-1);
		if(r==0)r=EBUSY;
		goto out;
	}
	display->fenced_present[slot]=present;
	/* Only what the queue draws can fail after it was presented. */
	if(sequence){
		display_fenced_redraw_watch(display,present,acquire,redraw);
		redraw=NULL;
	}
	display->fenced_dirty_valid[slot]=false;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_dirty);i++){
		if(i==slot)continue;
		if(display->fenced_dirty_valid[i])
			display_area_union(&display->fenced_dirty[i],&frame_dirty);
		else{
			display->fenced_dirty[i]=frame_dirty;
			display->fenced_dirty_valid[i]=true;
		}
	}
	display->fenced_slot=(slot+1)%ARRAYLEN(display->fenced_present);
	if(composed)*composed=compose_dirty;
	if(snapshots&&*snapshots){
		hold->display=display,hold->snapshots=*snapshots,
			hold->count=snapshot_count,hold->composed=compose_dirty;
		atomic_set(&hold->refs,2);
		atomic_set(&hold->released,0);
		hold->fence=acquire;
		display_fence_get(acquire);
		INIT_WORK(&hold->work,display_snapshot_hold_work);
		hold->callback.signal=display_snapshot_hold_signal;
		uintn_t hold_flags=spinlock_lock_irqsave(&display->layer_lock);
		display->fenced_snapshot_hold[slot]=hold;
		hold_installed=true;
		spinlock_unlock_irqrestore(&display->layer_lock,hold_flags);
		int callback=display_fence_add_callback(acquire,&hold->callback);
		if(callback&&callback!=EALREADY){
			(void)display_snapshot_hold_detach(hold);
			display_snapshot_hold_put(hold);
			display_snapshot_hold_put(hold);
			hold=NULL;
			hold_installed=false;
			(void)display_fence_wait(acquire,-1);
			goto out;
		}
		if(callback==EALREADY){
			/* The reserved callback reference becomes the work reference. */
			bool queued;
			hold_flags=spinlock_lock_irqsave(&display->layer_lock);
			queued=!__atomic_load_n(&hold->tearing_down,__ATOMIC_ACQUIRE)&&
				queue_work(system_wq,&hold->work);
			spinlock_unlock_irqrestore(&display->layer_lock,hold_flags);
			if(!queued)
				display_snapshot_hold_put(hold);
		}
		*snapshots=NULL;
	}
	/* A submitted queue job owns all layer BO references before snapshots drop. */
	present=NULL;
	r=0;
out:
	if(r&&composed_slot){
		display->fenced_dirty[slot]=full;
		display->fenced_dirty_valid[slot]=true;
	}
	if(hold&&!hold_installed)free(hold);
	free(redraw);
	if(r&&acquire)(void)display_fence_wait(acquire,-1);
	display_fence_put(acquire);
	display_present_put(present);
	return r;
}

static int display_fenced_destroy(display_device*display){
	int r=0;
	bool had_resources=false;
	if(!display)return 0;
	if(display->fenced_gfx_queue){
		gfx2d_queue_destroy(display->fenced_gfx_queue);
		display->fenced_gfx_queue=NULL;
		had_resources=true;
	}
	for(unsigned i=0;i<ARRAYLEN(display->fenced_snapshot_hold);i++){
		uintn_t flags=spinlock_lock_irqsave(&display->layer_lock);
		display_snapshot_hold*hold=display->fenced_snapshot_hold[i];
		if(hold)display_snapshot_hold_get(hold);
		spinlock_unlock_irqrestore(&display->layer_lock,flags);
		if(!hold)continue;
		bool owned=display_snapshot_hold_detach(hold);
		flush_work(&hold->work);
		display_snapshot_hold_release_once(hold,false,NULL);
		if(owned)display_snapshot_hold_put(hold);
		display_snapshot_hold_put(hold);
		had_resources=true;
	}
	for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++){
		display_present*present=display->fenced_present[i];
		display_fence*rel;
		if(!present)continue;
		had_resources=true;
		(void)display_present_cancel(present);
		rel=display_present_fence(present,true);
		if(rel){
			(void)display_fence_wait(rel,-1);
			display_fence_put(rel);
		}
	}
	for(unsigned i=0;i<ARRAYLEN(display->fenced_bo);i++)
		if(display->fenced_bo[i])had_resources=true;
	if(had_resources){
		flush_workqueue(system_wq);
		if(display->present_queue)
			display_present_queue_flush(display->present_queue);
	}
	for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++){
		display_present_put(display->fenced_present[i]);
		display->fenced_present[i]=NULL;
		int slot_r=display_fenced_bo_free(display,i);
		if(slot_r&&!r)r=slot_r;
	}
	if(!r)display->fenced_generation=0;
	return r;
}

int display_fenced_invalidate(display_device*display){
	int r;
	if(!display)return EINVAL;
	for(unsigned i=0;i<ARRAYLEN(display->fenced_present);i++)
		if(display->fenced_present[i])
			(void)display_present_cancel(display->fenced_present[i]);
	r=display_present_stop(display);
	if(r)return r;
	return display_fenced_destroy(display);
}

static bool display_overlay_map(const display_device*display,const display_layer*layer,area*rect){
	area local;
	if(!display||!layer||!rect||!layer->state.visible)return false;
	local=(area){{0,0},{layer->screen.width,layer->screen.height}};
	return display_layer_map_area(display,layer,&local,rect);
}

static void display_overlay_merge_damage(area*dirty,bool*valid,const area*extra){
	if(!*valid){
		*dirty=*extra;
		*valid=true;
		return;
	}
	dirty->s.x=MIN(dirty->s.x,extra->s.x);
	dirty->s.y=MIN(dirty->s.y,extra->s.y);
	dirty->d.x=MAX(dirty->d.x,extra->d.x);
	dirty->d.y=MAX(dirty->d.y,extra->d.y);
}

static bool display_overlay_damage(const display_device*display,const display_layer*layer,area*dirty){
	area rect;
	bool valid=false;
	if(layer->overlay_under_valid){
		rect=(area){
			{layer->overlay_under_x,layer->overlay_under_y},
			{
				layer->overlay_under_x+(int64_t)layer->overlay_under_width,
				layer->overlay_under_y+(int64_t)layer->overlay_under_height
			}
		};
		display_overlay_merge_damage(dirty,&valid,&rect);
	}
	if(display_overlay_map(display,layer,&rect))
		display_overlay_merge_damage(dirty,&valid,&rect);
	return valid;
}

/* Refresh a logical area of the picture, which the output tracks on the scanout. */
static int display_refresh_logical(display_device*display,const area*logical){
	area scanout;
	if(!display_area_to_scanout(display,logical,&scanout))RET(0);
	return screen_refresh_replace(&display->screen,&scanout);
}

static bool display_overlay_has_peer(display_device*display,display_layer*layer){
	bool found=false;
	uintn_t flags=spinlock_lock_irqsave(&display->layer_lock);
	for(display_layer*peer=display->layers;peer;peer=peer->next)
		if(peer!=layer&&peer->registered&&peer->state.overlay){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return found;
}

static int display_overlay_copy(
	screen*scr,const area*rect,void*packed,size_t packed_stride,bool to_screen
){
	size_t bytes;
	uint64_t width,height;
	uintn_t flags;
	int r=0;
	if(unlikely(!scr||!rect||!packed||!packed_stride))RET(EINVAL);
	bytes=color_format_bytes(scr->format);
	if(unlikely(!bytes))RET(ENOTSUP);
	width=rect->d.x>rect->s.x?rect->d.x-rect->s.x:0;
	height=rect->d.y>rect->s.y?rect->d.y-rect->s.y:0;
	if(unlikely(!width||!height||width>SIZE_MAX/bytes))RET(EINVAL);
	if(unlikely(packed_stride<width*bytes))RET(EINVAL);
	flags=spinlock_lock_irqsave(&scr->lock);
	if(unlikely(!screen_check_locked(scr)))r=EINVAL;
	else{
		for(uint64_t row=0;row<height;row++){
			uint8_t*screen_row=(uint8_t*)scr->buffer+
				(rect->s.y+row)*scr->stride+rect->s.x*bytes;
			uint8_t*pack_row=(uint8_t*)packed+row*packed_stride;
			if(to_screen)pixel_copy(screen_row,pack_row,width*bytes);
			else pixel_copy(pack_row,screen_row,width*bytes);
		}
	}
	spinlock_unlock_irqrestore(&scr->lock,flags);
	return r;
}

static int display_overlay_ensure(display_layer*layer,uint64_t width,uint64_t height,size_t bytes){
	size_t stride,size;
	void*buffer;
	if(unlikely(!width||!height||!bytes||width>SIZE_MAX/bytes))RET(EOVERFLOW);
	stride=width*bytes;
	if(unlikely(height>SIZE_MAX/stride))RET(EOVERFLOW);
	size=height*stride;
	if(layer->overlay_under&&layer->overlay_under_size>=size&&layer->overlay_under_stride==stride)
		RET(0);
	if(unlikely(!(buffer=malloc(size))))RET(ENOMEM);
	free(layer->overlay_under);
	layer->overlay_under=buffer;
	layer->overlay_under_size=size;
	layer->overlay_under_stride=stride;
	layer->overlay_under_width=width;
	layer->overlay_under_height=height;
	layer->overlay_under_valid=false;
	RET(0);
}

static int display_overlay_restore_one(display_device*display,display_layer*layer){
	area rect;
	size_t bytes;
	screen*target;
	if(!layer->overlay_under_valid||!layer->overlay_under)RET(0);
	if(unlikely(!(target=display_compose_target(display,NULL))))RET(errno?:ENOMEM);
	bytes=color_format_bytes(target->format);
	if(unlikely(!bytes))RET(ENOTSUP);
	rect=(area){
		{layer->overlay_under_x,layer->overlay_under_y},
		{
			layer->overlay_under_x+(int64_t)layer->overlay_under_width,
			layer->overlay_under_y+(int64_t)layer->overlay_under_height
		}
	};
	area_fix(&rect);
	rect.d.x=MIN(rect.d.x,target->width);
	rect.d.y=MIN(rect.d.y,target->height);
	if(rect.s.x>=rect.d.x||rect.s.y>=rect.d.y){
		layer->overlay_under_valid=false;
		RET(0);
	}
	CHKRET(display_overlay_copy(
		target,&rect,layer->overlay_under,layer->overlay_under_stride,true
	));
	layer->overlay_under_valid=false;
	RET(0);
}

static int display_overlay_stamp_one(display_device*display,display_layer*layer,area*painted){
	area rect;
	display_layer_view view;
	size_t bytes;
	screen*target;
	if(!layer->state.visible||!display_overlay_map(display,layer,&rect))RET(0);
	if(unlikely(!(target=display_compose_target(display,NULL))))RET(errno?:ENOMEM);
	bytes=color_format_bytes(target->format);
	if(unlikely(!bytes||target->format!=layer->screen.format))RET(ENOTSUP);
	CHKRET(display_overlay_ensure(
		layer,rect.d.x-rect.s.x,rect.d.y-rect.s.y,bytes
	));
	CHKRET(display_overlay_copy(
		target,&rect,layer->overlay_under,layer->overlay_under_stride,false
	));
	layer->overlay_under_x=rect.s.x;
	layer->overlay_under_y=rect.s.y;
	layer->overlay_under_width=rect.d.x-rect.s.x;
	layer->overlay_under_height=rect.d.y-rect.s.y;
	layer->overlay_under_valid=true;
	view=(display_layer_view){
		.info={
			.id=layer->id,
			.state=layer->state,
			.buffer_size=layer->screen.buffer_size,
			.width=layer->screen.width,
			.height=layer->screen.height,
			.stride=layer->screen.stride,
			.format=layer->screen.format,
			.generation=layer->screen.generation,
			.frame=layer->screen.frame,
		},
		.buffer=layer->screen.buffer,
		.bo=layer->bo,
	};
	view.info.state.opaque=false;
	CHKRET(display_software_blend(target,&view,&rect));
	if(painted)*painted=rect;
	RET(0);
}

static bool display_overlay_affects(
	const display_device*display,const display_layer*layer,const area*dirty
){
	area rect;
	if(!layer||!dirty||!layer->state.overlay)return false;
	if(layer->overlay_under_valid){
		rect=(area){
			{layer->overlay_under_x,layer->overlay_under_y},
			{
				layer->overlay_under_x+(int64_t)layer->overlay_under_width,
				layer->overlay_under_y+(int64_t)layer->overlay_under_height
			}
		};
		area_fix(&rect);
		if(display_area_overlap(&rect,dirty))return true;
	}
	if(!display_overlay_map(display,layer,&rect))return false;
	return display_area_overlap(&rect,dirty);
}

static int display_overlay_restore_all(
	display_device*display,display_layer_snapshot*snapshots,size_t count,const area*dirty
){
	int r=0;
	for(size_t i=0;i<count;i++){
		if(!snapshots[i].layer->state.overlay)continue;
		if(dirty&&!display_overlay_affects(display,snapshots[i].layer,dirty))continue;
		if((r=display_overlay_restore_one(display,snapshots[i].layer))!=0)return r;
	}
	RET(0);
}

static int display_overlay_stamp_all(
	display_device*display,display_layer_snapshot*snapshots,size_t count,const area*dirty
){
	int r=0;
	for(size_t i=0;i<count;i++){
		if(!snapshots[i].layer->state.overlay)continue;
		if(dirty&&!display_overlay_affects(display,snapshots[i].layer,dirty))continue;
		if((r=display_overlay_stamp_one(display,snapshots[i].layer,NULL))!=0)return r;
	}
	RET(0);
}

static int display_overlay_begin(display_device*display){
	int r=0;
	uintn_t flags,layer_flags;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->composing||display->screen.changing||display->screen.flushing))
		r=EBUSY;
	else screen_set_flushing_locked(&display->screen,true);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

static void display_overlay_end(display_device*display){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	screen_set_flushing_locked(&display->screen,false);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
}

static void display_overlay_retry(
	display_device*display,const area*dirty,bool dirty_valid,int result
){
	area scanout;
	if(!display||!dirty||!dirty_valid||!result)return;
	if(display_area_to_scanout(display,dirty,&scanout))
		(void)screen_mark_dirty(&display->screen,&scanout);
}

int display_overlay_paint(display_layer*layer){
	int r,flush=0,result;
	area full,mapped,dirty;
	bool dirty_valid,peer;
	display_device*display;
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	display=layer->display;
	if(display_hardware_layers(display)){
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		if(!display_layer_map_scanout(display,layer,&full,&mapped))RET(0);
		return screen_refresh_replace(&display->screen,&mapped);
	}
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	dirty_valid=display_overlay_damage(display,layer,&dirty);
	/* Saved-under pixels are independent only while no other overlay can cover them. */
	peer=display_overlay_has_peer(display,layer);
	if(peer){
		int result;
		display->overlay_refreshing=true;
		mutex_unlock(&display->overlay_lock);
		result=dirty_valid?display_refresh_logical(display,&dirty):0;
		(void)mutex_lock_uninterruptible(&display->overlay_lock);
		display_overlay_retry(display,&dirty,dirty_valid,result);
		display->overlay_refreshing=false;
		mutex_unlock(&display->overlay_lock);
		return result;
	}
	if((r=display_overlay_begin(display))!=0){
		mutex_unlock(&display->overlay_lock);
		return r;
	}
	r=display_overlay_restore_one(display,layer);
	if(!r)r=display_overlay_stamp_one(display,layer,NULL);
	if(dirty_valid)flush=display_scanout_flush(display,&dirty);
	display_overlay_end(display);
	result=r?:flush;
	display_overlay_retry(display,&dirty,dirty_valid,result);
	mutex_unlock(&display->overlay_lock);
	display_clients_schedule(display);
	return result;
}

int display_overlay_move(display_layer*layer,int64_t x,int64_t y){
	int r,flush=0;
	area dirty={{0,0},{0,0}},rect={{0,0},{0,0}};
	bool dirty_valid=false,peer;
	display_device*display;
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	display=layer->display;
	if(display_hardware_layers(display)){
		if((r=display_layer_set_position(layer,x,y))!=0)return r;
		return screen_flush(&display->screen);
	}
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	/* Recompose peers together so restore order cannot expose stale saved-under pixels. */
	peer=display_overlay_has_peer(display,layer);
	if(peer){
		int result;
		dirty_valid=display_overlay_damage(display,layer,&dirty);
		if((r=display_layer_set_overlay_position(layer,x,y))!=0){
			mutex_unlock(&display->overlay_lock);
			return r;
		}
		if(display_overlay_damage(display,layer,&rect))
			display_overlay_merge_damage(&dirty,&dirty_valid,&rect);
		display->overlay_refreshing=true;
		mutex_unlock(&display->overlay_lock);
		result=dirty_valid?display_refresh_logical(display,&dirty):0;
		(void)mutex_lock_uninterruptible(&display->overlay_lock);
		display_overlay_retry(display,&dirty,dirty_valid,result);
		display->overlay_refreshing=false;
		mutex_unlock(&display->overlay_lock);
		return result;
	}
	if((r=display_overlay_begin(display))!=0){
		mutex_unlock(&display->overlay_lock);
		return r;
	}
	if(layer->overlay_under_valid){
		rect=(area){
			{layer->overlay_under_x,layer->overlay_under_y},
			{
				layer->overlay_under_x+(int64_t)layer->overlay_under_width,
				layer->overlay_under_y+(int64_t)layer->overlay_under_height
			}
		};
		display_overlay_merge_damage(&dirty,&dirty_valid,&rect);
	}
	r=display_overlay_restore_one(display,layer);
	if(!r)r=display_layer_set_overlay_position(layer,x,y);
	if(!r)r=display_overlay_stamp_one(display,layer,&rect);
	if(!r&&rect.d.x>rect.s.x&&rect.d.y>rect.s.y)
		display_overlay_merge_damage(&dirty,&dirty_valid,&rect);
	if(dirty_valid){
		flush=display_scanout_flush(display,&dirty);
		if(!r)r=flush;
	}
	display_overlay_end(display);
	display_overlay_retry(display,&dirty,dirty_valid,r);
	mutex_unlock(&display->overlay_lock);
	display_clients_schedule(display);
	return r;
}

static int display_screen_flush(screen*scr,const area*dirty){
	int r=0;
	area composed,scanout;
	size_t count=0;
	display_device*display;
	const display_driver*driver;
	display_layer_snapshot*snapshots=NULL;
	display_layer_view*views=NULL;
	display_safe_area safe_area;
	uint32_t safe_width,safe_height;
	if(unlikely(!scr||!dirty||!(display=display_from_device(scr->owner))))RET(ENODEV);
	driver=(const display_driver*)display->dev->driver;
	composed=*dirty;
	if(display->layers_managed){
		uint64_t started=timer_is_initialized()?timer_read_milliseconds():0;
		uint64_t begin=cmdline_lookup("gfx2d_profile")>=0?timer_read_tick():0;
		uint64_t prepared=0,composed_at=0,flushed=0;
		size_t base_count=0;
		bool direct_scanout=false;
		bool rotated=display->rotation!=0;
		bool hardware=!rotated&&display_hardware_layers(display);
		screen*output=scr;
		if(rotated){
			bool fresh;
			/* The logical picture is shared with overlay updates. */
			(void)mutex_lock_uninterruptible(&display->overlay_lock);
			output=display_compose_target(display,&fresh);
			if(unlikely(!output))r=errno?:ENOMEM;
			else if(fresh||!display_rotated_valid(display))
				composed=(area){{0,0},{output->width,output->height}};
			else if(!display_area_from_scanout(display,dirty,&composed))r=ERANGE;
			if(r){
				mutex_unlock(&display->overlay_lock);
				return r==ERANGE?0:r;
			}
		}
		r=display_snapshot_prepare(
			display,&composed,&snapshots,&views,&count,
			hardware
		);
		if(r){
			if(rotated)mutex_unlock(&display->overlay_lock);
			return r;
		}
		if(hardware&&driver->ops&&driver->ops->present&&driver->ops->present_check){
			r=display_fenced_flush(display,views,count,&snapshots,count,
				&composed);
			if(r!=ENOTSUP){
				if(snapshots)
					display_snapshot_release(display,snapshots,count,!r,&composed);
				free(views);
				free(snapshots);
				return r;
			}
			r=0;
		}
		if(begin)prepared=timer_read_tick();
		if(!hardware&&!rotated)
			(void)mutex_lock_uninterruptible(&display->overlay_lock);
		if(!hardware)r=display_overlay_restore_all(display,snapshots,count,&composed);
		if(!r){
			bool try_blit2d=true;
			for(size_t i=0;i<count;i++){
				if(!views[i].info.state.visible||!views[i].info.state.opacity)continue;
				if(!hardware&&views[i].info.state.overlay)continue;
				if(!hardware&&views[i].buffer==output->buffer){
					if(display_direct_view(output,&views[i],1)){
						direct_scanout=true;
						continue;
					}
				}
				if(base_count!=i)views[base_count]=views[i];
				if(views[base_count].info.format!=output->format||
					!views[base_count].info.state.opaque||
					views[base_count].info.state.opacity!=255)
					try_blit2d=false;
				base_count++;
			}
			if(hardware){
				r=driver->ops->compose(display->dev,views,base_count,&composed);
				if(r==ENOTSUP||r==EBUSY)
					r=display_software_compose(output,views,base_count,&composed);
			}
			else if(display_direct_view(output,views,base_count))r=0;
			else if(base_count){
				if(try_blit2d){
					r=blit2d_compose(output,views,base_count,&composed);
					if(r==ENODEV||r==ENOTSUP||r==EBUSY)
						r=display_software_compose(output,views,base_count,&composed);
				}else r=display_software_compose(output,views,base_count,&composed);
			}else if(direct_scanout)r=0;
			else r=display_software_compose(output,NULL,0,&composed);
		}
		if(!hardware){
			int stamp=display_overlay_stamp_all(display,snapshots,count,&composed);
			if(!r)r=stamp;
		}
		if(begin)composed_at=timer_read_tick();
		scanout=composed;
		if(!r&&rotated){
			r=display_rotate_to_scanout(display,&composed,&scanout);
			if(!r&&composed.s.x==0&&composed.s.y==0&&
				composed.d.x>=output->width&&composed.d.y>=output->height)
				display->rotated->valid=true;
		}
		if(!r){
			if(display_get_safe_area_snapshot(display->dev,&safe_area,
				&safe_width,&safe_height)!=0)r=ENODEV;
			else{
				r=display_safe_area_mask_snapshot(&safe_area,&display->screen,
					&scanout,safe_width,safe_height);
			}
		}
		if(!r&&driver->ops&&driver->ops->flush){
			/* A software or rotated frame is in the scanout buffer; a hardware one is not. */
			display->scanout_frame=!hardware;
			r=driver->ops->flush(display->dev,&scanout);
		}
		if(begin)flushed=timer_read_tick();
		if(!hardware)
			mutex_unlock(&display->overlay_lock);
		display_snapshot_release(display,snapshots,count,!r,&composed);
		free(views);
		free(snapshots);
		if(begin){
			static uint64_t last;
			uint64_t freq=timer_read_freq(),second=flushed/freq;
			if(__atomic_exchange_n(&last,second,__ATOMIC_RELAXED)!=second)
				log_debug("display profile layers=%zu hardware=%u prepare_us=%"FMT_U64" compose_us=%"FMT_U64" flush_us=%"FMT_U64" status=%d",
					base_count,hardware?1U:0U,(prepared-begin)*1000000U/freq,
					(composed_at-prepared)*1000000U/freq,(flushed-composed_at)*1000000U/freq,r);
		}
		{
			static unsigned compose_logs;
			static unsigned compose_calls;
			uint64_t wide=composed.d.x>composed.s.x?(uint64_t)(composed.d.x-composed.s.x):0;
			uint64_t high=composed.d.y>composed.s.y?(uint64_t)(composed.d.y-composed.s.y):0;
			uint64_t ms=started&&timer_is_initialized()?timer_read_milliseconds()-started:0;
			unsigned n=__atomic_fetch_add(&compose_calls,1,__ATOMIC_RELAXED)+1U;
			if((n<=16U||ms>=8U||(n&63U)==0U)&&compose_logs<80U){
				log_verb(
					"display-compose: %llu,%llu %llux%llu layers=%zu views=%zu ms=%llu n=%u r=%d",
					(unsigned long long)composed.s.x,
					(unsigned long long)composed.s.y,
					(unsigned long long)wide,
					(unsigned long long)high,
					count,base_count,
					(unsigned long long)ms,n,r
				);
				compose_logs++;
			}
		}
		return r;
	}
	if(!driver->ops||!driver->ops->flush)RET(0);
	display->scanout_frame=true;
	return driver->ops->flush(display->dev,&composed);
}

/*
 * What the screen shows, composed again in software: with hardware planes the
 * output storage never holds the whole picture, and overlays such as the
 * cursor are stamped only at flush. Layer dirty state is left for the next
 * flush, so a capture changes nothing on the screen.
 */
int display_capture(
	device*dev,void*buffer,size_t buffer_size,
	size_t width,size_t height,size_t stride,color_format format
){
	int r;
	area full;
	screen output;
	size_t count=0,shown=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	display_layer_snapshot*snapshots=NULL;
	display_layer_view*views=NULL;
	if(unlikely(!display))RET(ENODEV);
	if(unlikely(!width||!height))RET(EINVAL);
	if(unlikely(!display->layers_managed))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	{
		uint64_t logical_width,logical_height;
		display_logical_dims(display,&logical_width,&logical_height);
		r=logical_width!=width||logical_height!=height?ESTALE:0;
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(r)RET(r);
	CHKRET(screen_init(&output,buffer,buffer_size,width,height,stride,format));
	full=(area){{0,0},{width,height}};
	CHKRET(display_snapshot_prepare(display,&full,&snapshots,&views,&count,true));
	for(size_t i=0;i<count;i++)
		if(views[i].info.state.visible&&views[i].info.state.opacity)views[shown++]=views[i];
	r=display_software_compose(&output,views,shown,&full);
	display_snapshot_release(display,snapshots,count,false,NULL);
	free(views);
	free(snapshots);
	return r;
}

static int display_device_init_common(
	display_device*display,device*dev,
	void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode,
	bool announce
){
	size_t i,j,required;
	uint32_t width_mm,height_mm,rotation;
	enum display_sink_type sink_type;
	uint16_t rotation_default,rotation_setting;
	display_safe_area safe_area;
	device*dma_dev;
	char connector_key[sizeof(display->connector_key)];
	unsigned endpoint_role,endpoint_scanout;
	of_node panel;
	bool mirror_x,mirror_y;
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
	/* Clients open the device as soon as it is published, so its size must already be there. */
	width_mm=display->width_mm,height_mm=display->height_mm,rotation=display->rotation;
	sink_type=display->sink_type;
	memcpy(connector_key,display->connector_key,sizeof(connector_key));
	endpoint_role=display->endpoint_role,endpoint_scanout=display->endpoint_scanout;
	safe_area=display->safe_area;
	if(modes[current_mode].width>UINT32_MAX||modes[current_mode].height>UINT32_MAX||
		display_safe_area_validate(&safe_area,(uint32_t)modes[current_mode].width,
			(uint32_t)modes[current_mode].height)!=0)
		display_safe_area_invalidate(&safe_area);
	dma_dev=display->dma_dev;
	int (*panel_brightness)(display_device*,unsigned*,unsigned*,bool)=display->panel_brightness;
	int (*panel_power)(display_device*,bool)=display->panel_power;
	rotation_default=display->rotation_default,rotation_setting=display->rotation_setting;
	panel=display->panel,mirror_x=display->mirror_x,mirror_y=display->mirror_y;
	memzero(display,sizeof(*display));
	display->panel_brightness=panel_brightness;
	display->panel_power=panel_power;
	display->width_mm=width_mm,display->height_mm=height_mm,display->rotation=rotation;
	display->sink_type=sink_type;
	display->safe_area=safe_area;
	display->dma_dev=dma_dev;
	memcpy(display->connector_key,connector_key,sizeof(display->connector_key));
	display->endpoint_role=endpoint_role,display->endpoint_scanout=endpoint_scanout;
	display->rotation_default=rotation_default,display->rotation_setting=rotation_setting;
	display->panel=panel,display->mirror_x=mirror_x,display->mirror_y=mirror_y;
	if(width_mm)dev_info(
		dev,"physical size %"FMT_U32"x%"FMT_U32" mm, %"FMT_U32"x%"FMT_U32" dpi",width_mm,height_mm,
		(uint32_t)(((uint64_t)modes[current_mode].width*254U+width_mm*5U)/(width_mm*10U)),
		(uint32_t)(((uint64_t)modes[current_mode].height*254U+height_mm*5U)/(height_mm*10U))
	);
	r=screen_init(
		&display->screen,buffer,buffer_length,
		modes[current_mode].width,modes[current_mode].height,
		modes[current_mode].stride,modes[current_mode].format
	);
	if(r)return r;
	display->screen.release=display_screen_release;
	atomic_init(&display->screen_references);
	atomic_init(&display->references);
	spinlock_init(&display->layer_lock);
	spinlock_init(&display->commit_lock);
	mutex_init(&display->overlay_lock,"display-overlay");
	display->compose_wait=(wait_queue)wait_queue_initiator("display-compose");
	display->dev=dev,display->modes=modes,display->mode_count=mode_count;
	display->current_mode=current_mode,display->registered=true;
	display_geometry_publish(display);
	display->screen.owner=dev,display->screen.flush=display_screen_flush;
	display->screen.flush_complete=display_screen_flushed;
	display->screen.idle=display_output_idle;
	if((r=display_frame_init(display))!=0){
		display->registered=false;
		return r;
	}
	display->endpoint=display_endpoint_prepare(dev,modes,mode_count,current_mode);
	if(!display->endpoint){
		display_frame_destroy(display);
		display->registered=false;
		return errno?:ENOMEM;
	}
	INIT_WORK(&display->client_work,display_clients_work);
	INIT_WORK(&display->fenced_redraw_work,display_fenced_redraw_work);
	display->fenced_redraw_owed=display->fenced_redraw_stopped=false;
	/* Window clients need the published identity before they attach. */
	display_endpoint_publish(display);
	if (announce) {
		display_clients_notify(display);
		if (dev->status == DEVICE_STARTED)
			display_notify(dev, DISPLAY_NOTIFY_READY);
	}
	RET(0);
}

int display_device_init(
	display_device*display,device*dev,void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
){
	return display_device_init_common(
		display,dev,buffer,buffer_length,modes,mode_count,current_mode,true
	);
}

int display_device_init_private(
	display_device*display,device*dev,void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
){
	return display_device_init_common(
		display,dev,buffer,buffer_length,modes,mode_count,current_mode,false
	);
}

int display_device_unregister(display_device*display){
	device*dev=NULL;
	uintn_t flags,layer_flags;
	int r=0;
	if(unlikely(!display))return EINVAL;
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->overlay_refreshing||display->unregistering||display->composing||display->screen.changing||display->screen.flushing))r=EBUSY;
	else display->unregistering=true,dev=display->dev;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	if(r)return r;
	flags=spinlock_lock_irqsave(&display_client_lock);
	display->client_work_stopping=true;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	cancel_work_sync(&display->client_work);
	/* Revoke consumers before waiting for endpoint access to quiesce. */
	display_notify(dev,DISPLAY_NOTIFY_ENDPOINT_REVOKED);
	if((r=display_endpoint_suspend(display->endpoint)))goto cancel;
	if((r=display_present_stop(display)))goto cancel;
	if((r=display_clients_remove(dev))!=0)goto cancel;
	/* From this point the backend cannot be made live again. */
	if (display->endpoint) {
		r = display_endpoint_invalidate(display->endpoint);
		if (r)
			goto cancel;
	}
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered||!display->unregistering||display->dev!=dev))r=ENODEV;
	else if(unlikely(display->layer_count||display->layers||display->composing||display->screen.changing||display->screen.flushing))r=EBUSY;
	else{
		display->registered=false;
		display->unregistering=false;
		display->dev=NULL;
		display->console_owner=NULL;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(!r){
		display_clients_pending_clear(display);
		display_frame_disconnect(display);
		display_frame_bus_remove(dev);
		display_present_destroy(display);
		/* Compose events go on until the screen is gone: none may queue it again. */
		flags=spinlock_lock_irqsave(&display_redraw_lock);
		display->fenced_redraw_stopped=true;
		spinlock_unlock_irqrestore(&display_redraw_lock,flags);
		cancel_work_sync(&display->fenced_redraw_work);
		(void)display_fenced_destroy(display);
		display_frame_destroy(display);
		display_endpoint_detach(display);
		while(atomic_read(&display->screen_references))cpu_relax();
		flags=spinlock_lock_irqsave(&display->screen.lock);
		display->modes=NULL;
		display->mode_count=0;
		display->current_mode=0;
		display->screen.owner=NULL;
		display->screen.flush=NULL;
		display->screen.release=NULL;
		display->screen.buffer=NULL;
		display->screen.buffer_size=0;
		display->screen.dirty_valid=false;
		spinlock_unlock_irqrestore(&display->screen.lock,flags);
		display_compose_event(display);
		while(atomic_read(&display->references))cpu_relax();
		if(display->rotated)display_rotated_storage_free(display->rotated);
		free(display->rotated);
		display->rotated=NULL;
	}
	else goto cancel;
	return r;
cancel:
	/* Restore endpoint access before releasing this removal's exclusive gate. */
	display_endpoint_resume(display->endpoint);
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered&&display->dev==dev)display->unregistering=false;
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display_client_lock);
	display->client_work_stopping=false;
	spinlock_unlock_irqrestore(&display_client_lock,flags);
	display_clients_schedule(display);
	display_compose_event(display);
	return r;
}

screen*display_get_screen(device*dev){
	display_device*display=display_from_device(dev);
	display_layer*layer;
	screen*result=NULL;
	uintn_t flags;
	if(!display)return NULL;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered&&!display->unregistering){
		result=&display->screen;
		for(layer=display->layers;layer;layer=layer->next)if(layer->registered&&layer->state.z==INT32_MIN){
			result=&layer->screen;
			atomic_inc(&layer->references);
			break;
		}
		atomic_inc(&display->screen_references);
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return result;
}

bool display_console_available(device*dev){
	display_device*display=display_from_device(dev);
	bool available=false;
	uintn_t flags;
	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered&&!display->unregistering){
		available=!display->console_owner;
		for(display_layer*layer=display->layers;layer;layer=layer->next){
			/* INT32_MIN is the console's background plane. */
			if(!layer->registered||layer->state.z==INT32_MIN||layer->state.overlay)continue;
			if(!layer->state.visible||!layer->state.opacity)continue;
			available=false;
			break;
		}
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return available;
}

const void*display_console_claim_owner(device*dev){
	display_device*display=display_from_device(dev);
	const void*owner=NULL;
	uintn_t flags;
	if(!display)return NULL;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered&&!display->unregistering)owner=display->console_owner;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return owner;
}

int display_console_claim(device*dev,const void*owner){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	int r=0;
	if(unlikely(!display||!owner))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered||display->unregistering))r=ENODEV;
	else if(unlikely(display->console_owner&&display->console_owner!=owner))r=EBUSY;
	else display->console_owner=owner;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return r;
}

int display_console_release(device*dev,const void*owner){
	display_device*display=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!owner))RET(EINVAL);
	/* Removal callbacks can release a claim before the device is detached. */
	if(dev&&dev->driver&&dev->driver->type==DRIVER_DISPLAY)display=dev->data;
	if(!display)RET(ENODEV);
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(!display->registered||display->dev!=dev)r=ENODEV;
	else if(display->console_owner==owner)display->console_owner=NULL;
	else if(display->console_owner)r=EPERM;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return r;
}

void display_put_screen(screen*scr){
	if(scr&&scr->release)scr->release(scr);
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

static bool firmware_framebuffers_retired;

bool display_firmware_framebuffers_retired(void){
	return __atomic_load_n(&firmware_framebuffers_retired,__ATOMIC_ACQUIRE);
}

#ifdef CONFIG_FULL_SELFTEST
void display_firmware_framebuffers_test_reset(void)
{
	__atomic_store_n(&firmware_framebuffers_retired, false, __ATOMIC_RELEASE);
}
#endif

void display_firmware_framebuffers_release_boot_handoff(void)
{
	clk_boot_handoff_cancel_type(DRIVER_DISPLAY);
}

int display_remove_firmware_framebuffers(device*native){
	device*dev;
	int r;
	if(unlikely(!native))return EINVAL;
	/*
	 * As Linux sysfb_disable(): the native driver is about to reset the
	 * scanout, so a firmware framebuffer device that has not probed yet must
	 * not bind afterwards and take the display clocks back.
	 */
	__atomic_store_n(&firmware_framebuffers_retired,true,__ATOMIC_RELEASE);
	while((dev=device_find_by_driver_id("simplefb"))&&dev->status==DEVICE_STARTED){
		dev_dbg(native,"removing firmware display %s",dev->id);
		/* Like Linux aperture removal unbinding fbcon, the console on top goes first. */
		for(;;){
			list_ext*first;
			device*child=NULL;
			spinlock_lock(&dev->lock);
			if((first=list_first_ext(dev->children)))child=LIST_DATA(first,device*);
			spinlock_unlock(&dev->lock);
			if(!child)break;
			dev_dbg(native,"removing %s on firmware display %s",child->id,dev->id);
			if((r=device_unregister(child))!=0){
				dev_warn(native,"%s removal failed: %s",child->id,strerror(r));
				return r;
			}
		}
		if((r=device_unregister(dev))!=0){
			dev_warn(native,"firmware framebuffer %s removal failed: %s",dev->id,strerror(r));
			return r;
		}
	}
	return 0;
}
