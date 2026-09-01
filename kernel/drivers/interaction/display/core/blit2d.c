/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Generic 2D acceleration engine registry and compose dispatch.
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/display.h>

static blit2d_engine*blit2d_engines;
static blit2d_engine*blit2d_engines_tail;
static spinlock blit2d_lock=spinlock_initiator;
static spinlock blit2d_builtins_lock=spinlock_initiator;
static bool blit2d_builtins_ready;

extern int blit2d_rga_engine_register(void);
extern int blit2d_qcom_rot_engine_register(void);

static void blit2d_register_builtins(void){
	uintn_t flags=spinlock_lock_irqsave(&blit2d_builtins_lock);
	if(!blit2d_builtins_ready){
		(void)blit2d_qcom_rot_engine_register();
		(void)blit2d_rga_engine_register();
		blit2d_builtins_ready=true;
	}
	spinlock_unlock_irqrestore(&blit2d_builtins_lock,flags);
}

static bool blit2d_engine_callback_get_locked(blit2d_engine*engine){
	if(!engine||!engine->registered)return false;
	if(!engine->callbacks)completion_reinit(&engine->callbacks_idle);
	engine->callbacks++;
	return true;
}

static void blit2d_engine_callback_put(blit2d_engine*engine){
	bool idle=false;
	uintn_t flags;
	if(unlikely(!engine))return;
	flags=spinlock_lock_irqsave(&blit2d_lock);
	if(engine->callbacks)idle=--engine->callbacks==0;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	if(idle)complete_all(&engine->callbacks_idle);
}

static blit2d_engine*blit2d_default_engine_locked(void){
	blit2d_engine*first=blit2d_engines,*rga=NULL;
	for(blit2d_engine*engine=blit2d_engines;engine;engine=engine->next){
		if(!strcmp(engine->name,BLIT2D_ENGINE_QCOM_ROT))return engine;
		if(!strcmp(engine->name,BLIT2D_ENGINE_RGA))rga=engine;
	}
	return rga?:first;
}

static blit2d_engine*blit2d_default_engine_acquire(void){
	blit2d_engine*engine;
	uintn_t flags;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	engine=blit2d_default_engine_locked();
	if(!blit2d_engine_callback_get_locked(engine))engine=NULL;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	return engine;
}

int blit2d_engine_register(blit2d_engine*engine){
	blit2d_engine*current;
	uintn_t flags;
	if(unlikely(!engine||!engine->name||!engine->ops))RET(EINVAL);
	flags=spinlock_lock_irqsave(&blit2d_lock);
	if(unlikely(engine->unregistering)){
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		RET(EBUSY);
	}
	for(current=blit2d_engines;current;current=current->next)
		if(current==engine||!strcmp(current->name,engine->name)){
			spinlock_unlock_irqrestore(&blit2d_lock,flags);
			RET(EEXIST);
		}
	completion_init(&engine->callbacks_idle,"blit2d-engine");
	engine->callbacks=0,engine->unregistering=false;
	engine->next=NULL,engine->previous=blit2d_engines_tail;
	if(blit2d_engines_tail)blit2d_engines_tail->next=engine;
	else blit2d_engines=engine;
	blit2d_engines_tail=engine;
	engine->registered=true;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	RET(0);
}

void blit2d_engine_unregister(blit2d_engine*engine){
	uintn_t flags;
	if(!engine)return;
	flags=spinlock_lock_irqsave(&blit2d_lock);
	if(!engine->registered){
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		return;
	}
	if(engine->previous)engine->previous->next=engine->next;
	else blit2d_engines=engine->next;
	if(engine->next)engine->next->previous=engine->previous;
	else blit2d_engines_tail=engine->previous;
	engine->registered=false,engine->unregistering=true;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	for(;;){
		unsigned callbacks;
		flags=spinlock_lock_irqsave(&blit2d_lock);
		callbacks=engine->callbacks;
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		if(!callbacks)break;
		while(wait_for_completion(&engine->callbacks_idle)==EINTR);
	}
	flags=spinlock_lock_irqsave(&blit2d_lock);
	engine->next=NULL,engine->previous=NULL;
	engine->unregistering=false;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
}

blit2d_engine*blit2d_engine_get(const char*name){
	uintn_t flags;
	blit2d_engine*engine=NULL;
	if(!name||!name[0])return NULL;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	for(blit2d_engine*current=blit2d_engines;current;current=current->next)
		if(!strcmp(current->name,name)){
			engine=current;
			break;
		}
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	return engine;
}

blit2d_engine*blit2d_default_engine(void){
	uintn_t flags;
	blit2d_engine*engine;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	engine=blit2d_default_engine_locked();
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	return engine;
}

bool blit2d_engine_available(void){
	return blit2d_default_engine()!=NULL;
}

int blit2d_compose(
	screen*output,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	blit2d_engine*engine=blit2d_default_engine_acquire();
	int r;
	if(!engine)RET(ENODEV);
	if(!engine->ops||!engine->ops->compose){
		blit2d_engine_callback_put(engine);
		RET(ENODEV);
	}
	r=engine->ops->compose(engine,output,layers,layer_count,dirty);
	blit2d_engine_callback_put(engine);
	if(r==ENOTSUP||r==EBUSY)r=display_software_compose(output,layers,layer_count,dirty);
	return r;
}

int blit2d_fill(screen*output,const area*dirty,color fill){
	blit2d_engine*engine;
	int r;
	area local;
	if(unlikely(!output||!dirty))RET(EINVAL);
	engine=blit2d_default_engine_acquire();
	if(engine&&engine->ops&&engine->ops->fill){
		r=engine->ops->fill(engine,output,dirty,fill);
		blit2d_engine_callback_put(engine);
		if(r!=ENOTSUP)return r;
	}else if(engine)blit2d_engine_callback_put(engine);
	local=*dirty,area_fix(&local);
	return screen_fill_block(output,&local,fill);
}

int blit2d_copy(
	screen*output,const area*dest,const void*src,size_t src_stride,
	color_format src_format,const area*src_rect
){
	blit2d_engine*engine=blit2d_default_engine_acquire();
	int r;
	if(!engine)RET(ENODEV);
	if(!engine->ops||!engine->ops->copy){
		blit2d_engine_callback_put(engine);
		RET(ENODEV);
	}
	r=engine->ops->copy(engine,output,dest,src,src_stride,src_format,src_rect);
	blit2d_engine_callback_put(engine);
	return r;
}
