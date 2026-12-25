/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include"endpoint-private.h"
#include"present-private.h"

struct display_present{
	display_present*next;
	display_present_queue*queue;
	gfx_bo*bo;
	display_fence*acquire,*present,*release;
	display_fence_callback producer;
	work_struct producer_work;
	area damage;
	uint64_t id,cookie,generation,target,eligible;
	unsigned refs;
	int cancel_error;
	bool submitted,missed,debt,kernel_scene,exhausted;
};

struct display_present_queue{
	spinlock lock;
	display_endpoint*endpoint;
	device*dev;
	display_frame_listener listener;
	display_frame_state clock;
	workqueue*wq;
	work_struct work;
	display_present*head,*tail,*active,*quarantine,*quarantine_next,*inflight,*producers;
	uint64_t next_id,quiescence,observed_quiescence,quarantine_done_count;
	unsigned count,refs,debt;
	int error,quarantine_error,quarantine_next_error;
	bool closing;
};

void display_present_get(display_present*p){
	if(p)__atomic_add_fetch(&p->refs,1,__ATOMIC_RELAXED);
}

void display_present_queue_put(display_present_queue*q){
	if(q&&!__atomic_sub_fetch(&q->refs,1,__ATOMIC_ACQ_REL)){
		display_endpoint_put(q->endpoint);
		free(q);
	}
}

void display_present_put(display_present*p){
	if(!p||__atomic_sub_fetch(&p->refs,1,__ATOMIC_ACQ_REL))return;
	gfx_bo_put(p->bo);
	display_fence_put(p->acquire);
	display_fence_put(p->present);
	display_fence_put(p->release);
	display_present_queue_put(p->queue);
	free(p);
}

display_fence*display_present_fence(display_present*p,bool release){
	display_fence*fence=p?(release?p->release:p->present):NULL;
	display_fence_get(fence);
	return fence;
}

uint64_t display_present_id(display_present*p){return p?p->id:0;}
uint64_t display_present_cookie(display_present*p){return p?p->cookie:0;}
bool display_present_missed(display_present*p){return p&&__atomic_load_n(&p->missed,__ATOMIC_ACQUIRE);}

static void present_signal(display_present*p,bool release,int error,const display_frame_state*clock){
	display_fence_state state={.error=error,.generation=p->generation};
	if(clock){
		state.sequence=clock->sequence,state.source=clock->source;
		state.timestamp_ns=release||error?display_frame_now_ns():clock->done_ns;
	}
	if(!display_fence_signal(release?p->release:p->present,&state)&&release){
		gfx_bo*bo=__atomic_exchange_n(&p->bo,NULL,__ATOMIC_ACQ_REL);
		gfx_bo_present_release(bo);
		gfx_bo_put(bo);
	}
	/* A retired present frees one of the compositor's two scanout slots. */
	if(release){
		display_present_queue*q=p->queue;
		uintn_t flags=spinlock_lock_irqsave(&q->lock);
		/* Its producer can be late, and the output gone by then. */
		if(q->dev)display_compose_event(display_from_device(q->dev));
		spinlock_unlock_irqrestore(&q->lock,flags);
	}
}

static bool present_produced(display_present*p,int*error){
	display_fence_state state={.complete=true};
	if(p->acquire)display_fence_get_state(p->acquire,&state);
	*error=state.error;
	return state.complete;
}

static int present_next_sequence(uint64_t sequence,uint64_t*next){
	if(sequence==UINT64_MAX)return EOVERFLOW;
	*next=sequence+1;
	return 0;
}

static int present_validate_device(device*dev,uint64_t generation,const gfx_bo*bo){
	const display_driver*driver=(const display_driver*)dev->driver;
	display_mode mode;
	display_frame_state clock;
	int r=display_frame_get(dev,&clock);
	if(!r&&generation!=clock.generation)r=ESTALE;
	if(!r)r=display_mode_current(dev,NULL,&mode);
	if(!r&&(mode.width!=bo->width||mode.height!=bo->height))r=EINVAL;
	if(!r){
		if(!driver->ops||!driver->ops->present||!driver->ops->present_check)r=ENOTSUP;
		else r=driver->ops->present_check(dev,bo);
	}
	return r;
}

static int present_validate(display_present_queue*q,uint64_t generation,const gfx_bo*bo,const area*damage,bool kernel_scene){
	if(bo->format<FORMAT_RGB565||bo->format>FORMAT_BGRA1010102)return ENOTSUP;
	if(!bo->height)return EINVAL;
	if(bo->stride>SIZE_MAX/bo->height)return EOVERFLOW;
	struct gfx2d_rect full={.w=bo->width,.h=bo->height};
	if(!gfx_bo_rect_valid(bo,&full)||damage->d.x<=damage->s.x||damage->d.y<=damage->s.y||
		damage->d.x>bo->width||damage->d.y>bo->height)return EINVAL;
	if(kernel_scene)return present_validate_device(q->dev,generation,bo);
	display_access access;
	int r=display_endpoint_access_begin(q->endpoint,&access);
	if(r)return r;
	/* A rotated output only shows composed layers. */
	display_device*display=display_from_device(access.device);
	if(display&&display->rotation)r=ENOTSUP;
	else r=present_validate_device(access.device,generation,bo);
	display_endpoint_access_end(&access);
	return r;
}

static void present_cancelled(display_present*p,int error){
	int producer_error;
	display_present_queue*q=p->queue;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	bool produced=present_produced(p,&producer_error);
	q->count--;
	if(!produced){
		p->debt=true,q->debt++,p->next=q->producers,q->producers=p;
	}
	__atomic_store_n(&p->cancel_error,error,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&q->lock,flags);
	present_signal(p,false,error,NULL);
	if(produced)present_signal(p,true,producer_error,NULL);
}

static void present_producer_work(work_struct*work){
	display_present*p=container_of_work(work,display_present,producer_work);
	display_present_queue*q=p->queue;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	int error=p->cancel_error,producer_error;
	if(p->debt){
		for(display_present**at=&q->producers;*at;at=&(*at)->next)if(*at==p){*at=p->next;break;}
		p->debt=false,p->next=NULL,q->debt--;
	}
	if(!q->closing)queue_work(q->wq,&q->work);
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(error){
		(void)present_produced(p,&producer_error);
		present_signal(p,true,producer_error,NULL);
	}
	display_present_put(p);
}

static void present_producer_signal(display_fence_callback*callback){
	display_present*p=container_of(callback,display_present,producer);
	queue_work(system_wq,&p->producer_work);
}

static int present_commit(display_present*p,display_frame_state*state,bool*entered){
	display_access access;
	*entered=false;
	int r=display_endpoint_access_begin(p->queue->endpoint,&access);
	if(r)return r;
	display_device*display=access.device->data;
	const display_driver*driver=(const display_driver*)access.device->driver;
	bool mark_flushing=!p->kernel_scene;
	uintn_t flags=spinlock_lock_irqsave(&access.screen->lock);
	if(display->unregistering)r=ENODEV;
	/* The output may have turned since submit: it then only shows composed layers. */
	else if(display->rotation)r=ENOTSUP;
	else if(access.screen->changing||
		((access.screen->flushing||display->composing)&&!p->kernel_scene))r=EAGAIN;
	else if(!driver->ops||!driver->ops->present)r=ENOTSUP;
	else if(mark_flushing)
		screen_set_flushing_locked(access.screen,true),access.screen->flush_nonblocking=false;
	spinlock_unlock_irqrestore(&access.screen->lock,flags);
	if(!r){
		r=display_frame_get(access.device,state);
		if(!r&&state->generation!=p->generation)r=ESTALE;
		if(!r){
			r=driver->ops->present(access.device,p->bo,&p->damage,state,entered);
		}
		if(mark_flushing){
			flags=spinlock_lock_irqsave(&access.screen->lock);
			screen_set_flushing_locked(access.screen,false);
			spinlock_unlock_irqrestore(&access.screen->lock,flags);
		}
	}
	display_endpoint_access_end(&access);
	return r;
}

static bool present_recover_locked(display_present_queue*q,display_frame_state*state,
	display_present**retired_out,display_present**replaced_out,int*replaced_error){
	display_frame_state live;
	display_present*retired,*replaced;
	if(!q->quarantine||display_frame_get(q->dev,&live))return false;
	if(!live.connected||live.generation!=q->quarantine->generation||
		live.done_count<=q->quarantine_done_count)return false;
	retired=q->active,replaced=NULL;
	if(q->quarantine_next){
		uint64_t delta=live.done_count-q->quarantine_done_count;
		if(delta==1){
			q->active=q->quarantine;
			q->quarantine=q->quarantine_next;
			q->quarantine_next=NULL;
			q->quarantine_error=q->quarantine_next_error;
			q->quarantine_next_error=0;
			q->quarantine_done_count=live.done_count;
		}else{
			replaced=q->quarantine;
			*replaced_error=q->quarantine_error;
			q->active=q->quarantine_next;
			q->quarantine=NULL,q->quarantine_next=NULL;
			q->quarantine_error=0,q->quarantine_next_error=0,q->quarantine_done_count=0;
		}
	}else{
		q->active=q->quarantine;
		q->quarantine=NULL,q->quarantine_error=0,q->quarantine_done_count=0;
	}
	q->clock=live;
	q->error=0;
	if(retired)q->count--;
	if(replaced)q->count--;
	*retired_out=retired;
	*replaced_out=replaced;
	*state=live;
	return true;
}

static void present_work(work_struct*work){
	display_present_queue*q=container_of_work(work,display_present_queue,work);
	for(;;){
		display_present*p,*retired=NULL;
		display_present*replaced=NULL,*replaced_next=NULL;
		int error=0,retired_error=0,replaced_error=0,replaced_next_error=0;
		display_frame_state recovery_state={0};
		uintn_t flags=spinlock_lock_irqsave(&q->lock);
		if(q->observed_quiescence!=q->quiescence){
			q->observed_quiescence=q->quiescence;
			if(q->active){
				retired=q->active,q->active=NULL;
			}else if(q->quarantine){
				retired=q->quarantine,q->quarantine=NULL;
				retired_error=q->quarantine_error?:EIO;
				q->quarantine_error=0,q->quarantine_done_count=0;
			}else if(q->quarantine_next){
				retired=q->quarantine_next,q->quarantine_next=NULL;
				retired_error=q->quarantine_next_error?:EIO;
				q->quarantine_next_error=0;
			}
			if(retired)q->count--;
			if(q->active||q->quarantine||q->quarantine_next)q->observed_quiescence--;
		}
		if(!retired&&!replaced)
			present_recover_locked(q,&recovery_state,&retired,&replaced,&replaced_error);
		p=q->head;
		if(retired||replaced){
			spinlock_unlock_irqrestore(&q->lock,flags);
			if(retired){
				present_signal(retired,true,retired_error,
					recovery_state.generation?&recovery_state:NULL);
				display_present_put(retired);
			}
			if(replaced){
				present_signal(replaced,true,replaced_error,
					recovery_state.generation?&recovery_state:NULL);
				display_present_put(replaced);
			}
			continue;
		}
		/* A second timed-out submission is still a possible scanout source. */
		if(q->quarantine_next){spinlock_unlock_irqrestore(&q->lock,flags);return;}
		if(!p){spinlock_unlock_irqrestore(&q->lock,flags);return;}
		if(q->closing)error=ENODEV;
		else if(!q->clock.connected)error=ENODEV;
		else if(p->generation!=q->clock.generation)error=ESTALE;
		else if(p->exhausted)error=EOVERFLOW;
		else error=q->error;
		if(!error&&!present_produced(p,&error)){
			spinlock_unlock_irqrestore(&q->lock,flags);
			return;
		}
		if(!error&&q->clock.sequence<p->eligible){
			int r=display_frame_request(&q->listener,p->generation,p->id,0);
			if(r){
				q->error=r;
				spinlock_unlock_irqrestore(&q->lock,flags);
				continue;
			}
			spinlock_unlock_irqrestore(&q->lock,flags);
			return;
		}
		q->head=p->next;
		if(!q->head)q->tail=NULL;
		p->next=NULL,p->submitted=!error;
		if(!error)q->inflight=p;
		spinlock_unlock_irqrestore(&q->lock,flags);
		if(error){
			present_cancelled(p,error);
			display_present_put(p);
			continue;
		}
		display_frame_state state={0};
		bool entered=false;
		error=present_commit(p,&state,&entered);
		flags=spinlock_lock_irqsave(&q->lock);
		q->inflight=NULL;
		if(error==EAGAIN&&!entered){
			error=present_next_sequence(q->clock.sequence,&p->eligible);
			if(!error){
				p->submitted=false,p->next=q->head,q->head=p;
				if(!q->tail)q->tail=p;
				spinlock_unlock_irqrestore(&q->lock,flags);
				continue;
			}
		}
		if(error){
			if(entered){
				if(q->quarantine){
					display_frame_state live={0};
					display_present*late_retired=NULL,*late_replaced=NULL;
					int late_replaced_error=0;
					if(present_recover_locked(q,&live,&late_retired,&late_replaced,
						&late_replaced_error)){
						retired=late_retired,replaced=late_replaced;
						replaced_error=late_replaced_error,state=live;
						q->quarantine=p,q->quarantine_error=error;
						q->quarantine_done_count=live.done_count;
					}else{
						/* Keep both possible scanout sources until a stop or a later success. */
						q->quarantine_next=p,q->quarantine_next_error=error;
					}
				}else{
					display_frame_state live={0};
					bool completed=!display_frame_get(q->dev,&live)&&live.connected&&
						live.generation==p->generation&&live.done_count>state.done_count;
					if(completed){
						retired=q->active,q->active=p,q->error=0;
						if(retired)q->count--;
						state=live;
					}else{
						q->quarantine=p,q->quarantine_error=error;
						q->quarantine_done_count=state.done_count;
					}
				}
			}
		}else{
			retired=q->active,q->active=p;
			if(retired)q->count--;
			replaced=q->quarantine,q->quarantine=NULL;
			replaced_error=q->quarantine_error;
			q->quarantine_error=0,q->quarantine_done_count=0;
			replaced_next=q->quarantine_next,q->quarantine_next=NULL;
			replaced_next_error=q->quarantine_next_error;
			q->quarantine_next_error=0;
			if(replaced)q->count--;
			if(replaced_next)q->count--;
			__atomic_store_n(&p->missed,p->target&&state.sequence>p->target,__ATOMIC_RELEASE);
			/* Kept on the present: this commit's own done pulse clears q->error. */
			/* A kernel scene goes out at once: a beat of waiting here and one for its latch halve the rate. */
			if(q->head&&!q->head->kernel_scene&&q->head->eligible<=state.sequence&&
				present_next_sequence(state.sequence,&q->head->eligible))q->head->exhausted=true;
		}
		spinlock_unlock_irqrestore(&q->lock,flags);
		if(error&&!entered){
			present_cancelled(p,error);
			display_present_put(p);
			continue;
		}
		present_signal(p,false,error,&state);
		if(retired){
			bool wake_scene=retired->kernel_scene;
			present_signal(retired,true,0,&state);
			display_present_put(retired);
			if(wake_scene)display_compose_event(display_from_device(q->dev));
		}
		if(replaced){
			present_signal(replaced,true,replaced_error,&state);
			display_present_put(replaced);
		}
		if(replaced_next){
			present_signal(replaced_next,true,replaced_next_error,&state);
			display_present_put(replaced_next);
		}
	}
}

static void present_frame(display_frame_listener*listener,display_frame_event event,
	const display_frame_state*state,uint64_t cookie){
	display_present_queue*q=listener->private;
	(void)cookie;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	q->clock=*state;
	if(event==DISPLAY_FRAME_CHANGED||event==DISPLAY_FRAME_DONE)q->error=0;
	if(event==DISPLAY_FRAME_TIMING_LOST)q->error=state->error?:EIO;
	if(!q->closing)queue_work(q->wq,&q->work);
	spinlock_unlock_irqrestore(&q->lock,flags);
}

static display_present_queue*present_queue_create(display_device*display){
	display_present_queue*q=zalloc(sizeof(*q));
	if(!q){errno=ENOMEM;return NULL;}
	q->endpoint=display_endpoint_ref(display->endpoint),q->dev=display->dev,q->refs=1,q->next_id=1;
	spinlock_init(&q->lock);
	INIT_WORK(&q->work,present_work);
	q->listener.notify=present_frame,q->listener.private=q;
	q->wq=alloc_ordered_workqueue("display-present",0);
	int r=q->wq?display_frame_listen(display->dev,&q->listener):ENOMEM;
	if(r){
		if(q->wq)destroy_workqueue(q->wq);
		display_present_queue_put(q);
		errno=r;
		return NULL;
	}
	(void)display_frame_get(display->dev,&q->clock);
	return q;
}

static void present_queue_discard(display_present_queue*q){
	display_frame_unlisten(&q->listener);
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	q->closing=true;
	queue_work(q->wq,&q->work);
	spinlock_unlock_irqrestore(&q->lock,flags);
	flush_work(&q->work);
	destroy_workqueue(q->wq);
	display_present_queue_put(q);
}

display_present_queue*display_present_queue_get_display(display_device*display){
	if(!display||!display->endpoint){errno=ENODEV;return NULL;}
	display_present_queue*q=__atomic_load_n(&display->present_queue,__ATOMIC_ACQUIRE);
	if(!q){
		display_present_queue*created=present_queue_create(display);
		if(!created)return NULL;
		if(__atomic_compare_exchange_n(&display->present_queue,&q,created,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
			q=created;
		else present_queue_discard(created);
	}
	__atomic_add_fetch(&q->refs,1,__ATOMIC_RELAXED);
	return q;
}

display_present_queue*display_present_queue_get(display_endpoint*endpoint){
	display_access access;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r){errno=r;return NULL;}
	display_present_queue*q=display_present_queue_get_display(display_from_device(access.device));
	display_endpoint_access_end(&access);
	return q;
}

/* A lost timing error belongs to the queue; timed-out scanouts keep their own errors. */
static bool present_error_recovered_locked(display_present_queue*q){
	display_frame_state live;
	if(!q->dev||display_frame_get(q->dev,&live))return false;
	if(!live.connected||live.error||live.generation!=q->clock.generation)return false;
	q->error=0;
	return true;
}

static int display_present_submit_int(display_present_queue*q,uint64_t generation,gfx_bo*bo,
	const area*damage,display_fence*acquire,uint64_t target_sequence,uint64_t cookie,
	display_present**out,bool kernel_scene){
	if(!q||!bo||!damage||!out)return EINVAL;
	int r=present_validate(q,generation,bo,damage,kernel_scene);
	if(r)return r;
	r=gfx_bo_present_claim_fence(bo,acquire);
	if(r)return r;
	display_present*p=zalloc(sizeof(*p));
	if(!p){gfx_bo_present_release(bo);return ENOMEM;}
	p->present=display_fence_create(),p->release=display_fence_create();
	if(!p->present||!p->release){
		display_fence_put(p->present),display_fence_put(p->release);
		gfx_bo_present_release(bo);
		free(p);
		return ENOMEM;
	}
	p->refs=1,p->queue=q,p->generation=generation,p->cookie=cookie,p->damage=*damage;
	p->kernel_scene=kernel_scene;
	p->bo=bo,p->acquire=acquire;
	gfx_bo_get(bo),display_fence_get(acquire);
	__atomic_add_fetch(&q->refs,1,__ATOMIC_RELAXED);
	INIT_WORK(&p->producer_work,present_producer_work);
	p->producer.signal=present_producer_signal;
	r=0;
	uint64_t eligible=0;
	unsigned limit=kernel_scene?DISPLAY_FENCED_SLOTS:2U;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(q->closing||!q->clock.connected)r=ENODEV;
	else if(generation!=q->clock.generation)r=ESTALE;
	else if(q->quarantine_next)r=EAGAIN;
	else if(q->error&&!present_error_recovered_locked(q))r=q->error;
	/* A timed-out present keeps its own slot, so one successor can replace it. */
	else if(q->count+q->debt>=limit+(q->quarantine?1U:0U))r=EAGAIN;
	else if(!q->next_id||present_next_sequence(q->clock.sequence,&eligible))r=EOVERFLOW;
	else{
		/* Kernel scenes rely on the display pipeline's own VSync/TE latch. */
		p->id=q->next_id++,p->target=target_sequence;
		p->eligible=target_sequence?:(kernel_scene?0:eligible);
		for(display_present*at=q->head;at;at=at->next)if(gfx_bo_alias(at->bo,bo))r=EBUSY;
		for(display_present*at=q->producers;at;at=at->next)if(gfx_bo_alias(at->bo,bo))r=EBUSY;
		if(q->active&&gfx_bo_alias(q->active->bo,bo))r=EBUSY;
		if(q->quarantine&&gfx_bo_alias(q->quarantine->bo,bo))r=EBUSY;
		if(q->quarantine_next&&gfx_bo_alias(q->quarantine_next->bo,bo))r=EBUSY;
		if(q->inflight&&gfx_bo_alias(q->inflight->bo,bo))r=EBUSY;
	}
	if(!r){
		display_present_get(p);
		if(q->tail)q->tail->next=p;else q->head=p;
		q->tail=p,q->count++;
		if(acquire){
			display_present_get(p);
			if(display_fence_add_callback(acquire,&p->producer)==EALREADY)display_present_put(p);
		}
		*out=p;
		queue_work(q->wq,&q->work);
	}
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(r){
		gfx_bo_present_release(bo);
		display_present_put(p);
	}
	return r;
}

int display_present_submit(display_present_queue*q,uint64_t generation,gfx_bo*bo,
	const area*damage,display_fence*acquire,uint64_t target_sequence,uint64_t cookie,
	display_present**out){
	return display_present_submit_int(q,generation,bo,damage,acquire,target_sequence,
		cookie,out,false);
}

int display_present_submit_scene(display_present_queue*q,uint64_t generation,gfx_bo*bo,
	const area*damage,display_fence*acquire,uint64_t target_sequence,uint64_t cookie,
	display_present**out){
	return display_present_submit_int(q,generation,bo,damage,acquire,target_sequence,
		cookie,out,true);
}

int display_present_cancel(display_present*p){
	if(!p)return EINVAL;
	display_present_queue*q=p->queue;
	int r=ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(p->submitted)r=EBUSY;
	else for(display_present**at=&q->head;*at;at=&(*at)->next)if(*at==p){
		*at=p->next;
		if(q->tail==p){
			q->tail=NULL;
			for(display_present*tail=q->head;tail;tail=tail->next)q->tail=tail;
		}
		p->next=NULL,r=0;
		if(!q->closing)queue_work(q->wq,&q->work);
		break;
	}
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(!r){present_cancelled(p,ECANCELED);display_present_put(p);}
	return r;
}

void display_present_queue_flush(display_present_queue*q){
	if(q&&!q->closing)flush_work(&q->work);
}

void display_present_quiesced(device*dev){
	display_device*display=dev&&dev->driver&&dev->driver->type==DRIVER_DISPLAY?dev->data:NULL;
	display_present_queue*q=display?display->present_queue:NULL;
	if(!q)return;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	q->quiescence++;
	if(!q->closing)queue_work(q->wq,&q->work);
	spinlock_unlock_irqrestore(&q->lock,flags);
}

void display_present_destroy(display_device*display){
	display_present_queue*q=display->present_queue;
	if(!q)return;
	display_frame_unlisten(&q->listener);
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	q->closing=true;
	queue_work(q->wq,&q->work);
	spinlock_unlock_irqrestore(&q->lock,flags);
	flush_work(&q->work);
	/* Failed stops keep the output registered and do not enter destruction. */
	assert(!q->active&&!q->quarantine&&!q->quarantine_next);
	destroy_workqueue(q->wq);
	display->present_queue=NULL;
	flags=spinlock_lock_irqsave(&q->lock);
	q->dev=NULL;
	spinlock_unlock_irqrestore(&q->lock,flags);
	display_present_queue_put(q);
}

int display_present_stop(display_device*display){
	display_present_queue*q=display->present_queue;
	if(!q)return 0;
	flush_work(&q->work);
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	bool retained=q->active||q->quarantine||q->quarantine_next;
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(!retained)return 0;
	const display_driver*driver=(const display_driver*)display->dev->driver;
	if(!driver->ops||!driver->ops->present_stop)return ENOTSUP;
	int r=driver->ops->present_stop(display->dev);
	if(r)return r;
	display_present_quiesced(display->dev);
	flush_work(&q->work);
	return 0;
}
