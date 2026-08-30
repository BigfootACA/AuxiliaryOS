/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Generic 2D acceleration engine registry and compose dispatch.
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/display.h>

#define BLIT2D_ENGINE_MAX 4U

static blit2d_engine*blit2d_engines[BLIT2D_ENGINE_MAX];
static size_t blit2d_engine_count;
static spinlock blit2d_lock=spinlock_initiator;
static bool blit2d_builtins_ready;

extern int blit2d_rga_engine_register(void);
extern int blit2d_qcom_rot_engine_register(void);

static void blit2d_register_builtins(void){
	if(blit2d_builtins_ready)return;
	(void)blit2d_qcom_rot_engine_register();
	(void)blit2d_rga_engine_register();
	blit2d_builtins_ready=true;
}

int blit2d_engine_register(blit2d_engine*engine){
	uintn_t flags;
	size_t index;
	if(unlikely(!engine||!engine->name||!engine->ops))RET(EINVAL);
	flags=spinlock_lock_irqsave(&blit2d_lock);
	for(index=0;index<blit2d_engine_count;index++)
		if(blit2d_engines[index]==engine||
			!strcmp(blit2d_engines[index]->name,engine->name)){
			spinlock_unlock_irqrestore(&blit2d_lock,flags);
			RET(EEXIST);
		}
	if(blit2d_engine_count>=BLIT2D_ENGINE_MAX){
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		RET(ENOSPC);
	}
	engine->registered=true;
	blit2d_engines[blit2d_engine_count++]=engine;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	RET(0);
}

void blit2d_engine_unregister(blit2d_engine*engine){
	uintn_t flags;
	size_t index;
	if(!engine)return;
	flags=spinlock_lock_irqsave(&blit2d_lock);
	for(index=0;index<blit2d_engine_count;index++){
		if(blit2d_engines[index]!=engine)continue;
		blit2d_engines[index]=blit2d_engines[blit2d_engine_count-1];
		blit2d_engine_count--;
		engine->registered=false;
		break;
	}
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
}

blit2d_engine*blit2d_engine_get(const char*name){
	uintn_t flags;
	size_t index;
	blit2d_engine*engine=NULL;
	if(!name||!name[0])return NULL;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	for(index=0;index<blit2d_engine_count;index++)
		if(!strcmp(blit2d_engines[index]->name,name)){
			engine=blit2d_engines[index];
			break;
		}
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	return engine;
}

blit2d_engine*blit2d_default_engine(void){
	uintn_t flags;
	blit2d_engine*engine=NULL;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	if(blit2d_engine_count){
		engine=blit2d_engines[0];
		for(size_t index=0;index<blit2d_engine_count;index++){
			if(!strcmp(blit2d_engines[index]->name,BLIT2D_ENGINE_QCOM_ROT)){
				engine=blit2d_engines[index];
				break;
			}
		}
		if(strcmp(engine->name,BLIT2D_ENGINE_QCOM_ROT)!=0){
			for(size_t index=0;index<blit2d_engine_count;index++){
				if(!strcmp(blit2d_engines[index]->name,BLIT2D_ENGINE_RGA)){
					engine=blit2d_engines[index];
					break;
				}
			}
		}
	}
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
	blit2d_engine*engine=blit2d_default_engine();
	int r;
	if(!engine||!engine->ops||!engine->ops->compose)RET(ENODEV);
	r=engine->ops->compose(engine,output,layers,layer_count,dirty);
	if(r==ENOTSUP||r==EBUSY)r=display_software_compose(output,layers,layer_count,dirty);
	return r;
}

int blit2d_fill(screen*output,const area*dirty,color fill){
	blit2d_engine*engine=blit2d_default_engine();
	int r;
	area local;
	if(unlikely(!output||!dirty))RET(EINVAL);
	if(engine&&engine->ops&&engine->ops->fill){
		r=engine->ops->fill(engine,output,dirty,fill);
		if(r!=ENOTSUP)return r;
	}
	local=*dirty,area_fix(&local);
	return screen_fill_block(output,&local,fill);
}

int blit2d_copy(
	screen*output,const area*dest,const void*src,size_t src_stride,
	color_format src_format,const area*src_rect
){
	blit2d_engine*engine=blit2d_default_engine();
	if(!engine||!engine->ops||!engine->ops->copy)RET(ENODEV);
	return engine->ops->copy(engine,output,dest,src,src_stride,src_format,src_rect);
}
