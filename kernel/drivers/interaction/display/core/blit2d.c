/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Generic 2D acceleration engine registry and compose dispatch.
 */

#include<defines.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/cmdline.h>
#include<kernel/time/timer.h>
#include<kernel/interaction/display/display.h>

static blit2d_engine*blit2d_engines;
static blit2d_engine*blit2d_engines_tail;
static spinlock blit2d_lock=spinlock_initiator;
static spinlock blit2d_builtins_lock=spinlock_initiator;
static bool blit2d_builtins_ready;
static unsigned gfx2d_engine_count;

extern int blit2d_rga_engine_register(void);
extern int blit2d_qcom_rot_engine_register(void);

static void blit2d_register_builtins(void){
	uintn_t flags=spinlock_lock_irqsave(&blit2d_builtins_lock);
	if(!blit2d_builtins_ready){
#ifdef CONFIG_BLIT_QCOM_ROT
		(void)blit2d_qcom_rot_engine_register();
#endif
#ifdef CONFIG_BLIT_RGA
		(void)blit2d_rga_engine_register();
#endif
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
	uintn_t flags;
	if(unlikely(!engine))return;
	flags=spinlock_lock_irqsave(&blit2d_lock);
	if(engine->callbacks&&!--engine->callbacks)complete_all(&engine->callbacks_idle);
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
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
	if(unlikely(!engine||!engine->name||!engine->ops||
		!!engine->ops->map!=!!engine->ops->unmap))RET(EINVAL);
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
	if(gfx2d_engine_count==GFX2D_MAX_ENGINES){
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		RET(ENOSPC);
	}
	completion_init(&engine->callbacks_idle,"blit2d-engine");
	engine->callbacks=0,engine->unregistering=false;
	engine->next=NULL,engine->previous=blit2d_engines_tail;
	if(blit2d_engines_tail)blit2d_engines_tail->next=engine;
	else blit2d_engines=engine;
	blit2d_engines_tail=engine;
	engine->registered=true;
	gfx2d_engine_count++;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	gfx2d_engines_changed();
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
	gfx2d_engine_count--;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	for(;;){
		unsigned callbacks;
		flags=spinlock_lock_irqsave(&blit2d_lock);
		callbacks=engine->callbacks;
		spinlock_unlock_irqrestore(&blit2d_lock,flags);
		if(!callbacks)break;
		while(wait_for_completion(&engine->callbacks_idle)==EINTR);
	}
	gfx2d_engine_release_mappings(engine);
	flags=spinlock_lock_irqsave(&blit2d_lock);
	engine->next=NULL,engine->previous=NULL;
	engine->unregistering=false;
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	gfx2d_engines_changed();
}

static size_t gfx2d_engines_get(gfx2d_engine**engines){
	size_t count=0;
	uintn_t flags;
	blit2d_register_builtins();
	flags=spinlock_lock_irqsave(&blit2d_lock);
	for(gfx2d_engine*e=blit2d_engines;e;e=e->next){
		if(blit2d_engine_callback_get_locked(e))engines[count++]=e;
	}
	spinlock_unlock_irqrestore(&blit2d_lock,flags);
	return count;
}

bool gfx2d_hardware_available(void){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	size_t count=gfx2d_engines_get(engines);
	bool available=false;
	for(size_t i=0;i<count;i++){
		gfx2d_engine*engine=engines[i];
		available|=engine->validated&&engine->ops&&
			(engine->ops->batch||engine->ops->exec);
		blit2d_engine_callback_put(engine);
	}
	return available;
}

bool gfx2d_hardware_supports_convert(color_format from, color_format to)
{
	struct gfx2d_engine *engines[GFX2D_MAX_ENGINES];
	size_t count;
	bool supported = false;
	if (from == to || from == FORMAT_NONE || to == FORMAT_NONE)
		return false;
	count = gfx2d_engines_get(engines);
	for (size_t i = 0; i < count; i++) {
		gfx2d_engine *engine = engines[i];
		if (engine->validated && engine->ops && engine->ops->batch &&
		    (engine->caps & GFX2D_CAP(GFX2D_CONVERT)) &&
		    (engine->formats & GFX2D_FORMAT(from)) &&
		    (engine->formats & GFX2D_FORMAT(to)))
			supported = true;
		blit2d_engine_callback_put(engine);
	}
	return supported;
}

void gfx2d_engines_write(ipcbus_writer*writer){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	size_t count=gfx2d_engines_get(engines);
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<=count;i++){
		gfx2d_engine*e=i<count?engines[i]:NULL;
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"name");
		ipcbus_write_string(writer,e?e->name:"cpu");
		ipcbus_write_key(writer,"caps");
		ipcbus_write_int(writer,e?e->caps:GFX2D_CAP_ALL);
		ipcbus_write_key(writer,"formats");
		ipcbus_write_int(writer,e?e->formats:GFX2D_FORMATS);
		ipcbus_write_key(writer,"version");
		ipcbus_write_int(writer,GFX2D_ABI_VERSION);
		ipcbus_write_key(writer,"validated");
		ipcbus_write_bool(writer,e&&e->validated&&e->ops->check_op);
		ipcbus_write_map_end(writer);
		if(e)blit2d_engine_callback_put(e);
	}
	ipcbus_write_array_end(writer);
}

void gfx2d_profiles_write(ipcbus_writer*writer){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	size_t count=gfx2d_engines_get(engines);
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<count;i++){
		gfx2d_engine*e=engines[i];
		if(e->ops->profile){
			ipcbus_write_map_begin(writer);
			ipcbus_write_key(writer,"name");
			ipcbus_write_string(writer,e->name);
			e->ops->profile(e,writer);
			ipcbus_write_map_end(writer);
		}
		blit2d_engine_callback_put(e);
	}
	ipcbus_write_array_end(writer);
}

static void gfx2d_ops_get(const gfx2d_op*ops,size_t count);
static void gfx2d_ops_put(const gfx2d_op*ops,size_t count);

/* Offer a validated op to every engine; ENOTSUP or EBUSY when none took it. */
static int gfx2d_execute_engines(const gfx2d_op*op,bool*hardware){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	size_t count;
	int r=ENOTSUP;
	count=gfx2d_engines_get(engines);
	for(size_t i=0;i<count;i++){
		gfx2d_engine*e=engines[i];
		void*src=NULL,*dst=NULL;
		bool src_mapped=false,dst_mapped=false;
		if((r==ENOTSUP||r==EBUSY)&&e->ops->exec&&
			(e->caps&GFX2D_CAP(op->cmd.op))&&
			(e->formats&GFX2D_FORMAT(op->dst->format))&&
			(!op->src||(e->formats&GFX2D_FORMAT(op->src->format)))){
			r=0;
			if(e->ops->map){
				if(op->src){
					r=gfx2d_map_bo(e,op->src,false,&src);
					src_mapped=!r;
				}
				if(!r){
					r=gfx2d_map_bo(e,op->dst,true,&dst);
					dst_mapped=!r;
				}
			}
			if(!r){
				r=e->ops->exec(e,op,src,dst);
				if(!r&&hardware)*hardware=true;
			}
			if(dst_mapped)gfx2d_unmap_bo(e,op->dst,true,dst);
			if(src_mapped)gfx2d_unmap_bo(e,op->src,false,src);
		}
		blit2d_engine_callback_put(e);
	}
	return r;
}

int gfx2d_execute_counted(const gfx2d_op*op,bool*hardware){
	int r;
	if(hardware)*hardware=false;
	if(!op)return EINVAL;
	gfx2d_ops_get(op,1);
	if((r=gfx2d_validate(op)))goto out;
	/* Legacy DMA paths do not promise overlap-safe copies. */
	if(gfx_bo_alias(op->src,op->dst)){r=gfx2d_cpu_exec(op);goto out;}
	r=gfx2d_execute_engines(op,hardware);
	if(r==ENOTSUP||r==EBUSY)r=gfx2d_cpu_exec(op);
out:
	gfx2d_ops_put(op,1);
	return r;
}

int gfx2d_accelerate(const gfx2d_op*op){
	bool hardware=false;
	int r;
	if(!op)return EINVAL;
	gfx2d_ops_get(op,1);
	if((r=gfx2d_validate(op)))goto out;
	if(gfx_bo_alias(op->src,op->dst)){r=ENOTSUP;goto out;}
	r=gfx2d_execute_engines(op,&hardware);
	if(!r&&!hardware)r=ENOTSUP;
out:
	gfx2d_ops_put(op,1);
	return r;
}

int gfx2d_execute(const gfx2d_op*op){
	return gfx2d_execute_counted(op,NULL);
}

typedef struct gfx2d_mapping{
	struct gfx2d_mapping*hash_next;
	gfx_bo*bo;
	void*private;
	bool write,mapped;
}gfx2d_mapping;

static void gfx2d_ops_get(const gfx2d_op*ops,size_t count){
	for(size_t i=0;i<count;i++){
		if(ops[i].src&&ops[i].src->memfd)gfx_bo_get(ops[i].src);
		if(ops[i].dst&&ops[i].dst->memfd)gfx_bo_get(ops[i].dst);
	}
}

static void gfx2d_ops_put(const gfx2d_op*ops,size_t count){
	for(size_t i=0;i<count;i++){
		if(ops[i].src&&ops[i].src->memfd)gfx_bo_put(ops[i].src);
		if(ops[i].dst&&ops[i].dst->memfd)gfx_bo_put(ops[i].dst);
	}
}

static bool gfx2d_engine_supports(gfx2d_engine*e,const gfx2d_op*op){
	return (e->caps&GFX2D_CAP(op->cmd.op))&&
		(e->formats&GFX2D_FORMAT(op->dst->format))&&
		(!op->src||(e->formats&GFX2D_FORMAT(op->src->format)))&&
		(!e->ops->check_op||!e->ops->check_op(e,op));
}

int gfx2d_check_batch(const gfx2d_op*ops,size_t count){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	int r=ENOTSUP;
	if(!ops||!count||count>GFX2D_MAX_OPS)return EINVAL;
	for(size_t i=0;i<count;i++){
		int error=gfx2d_validate(&ops[i]);
		if(error)return error;
	}
	size_t n=gfx2d_engines_get(engines);
	for(size_t i=0;i<n;i++){
		gfx2d_engine*e=engines[i];
		bool supported=e->validated&&e->ops->check_op&&e->ops->batch;
		const gfx_bo*last_src=NULL,*last_dst=NULL;
		for(size_t j=0;supported&&j<count;j++){
			bool distinct=ops[j].src&&ops[j].dst&&
				(ops[j].src!=last_src||ops[j].dst!=last_dst);
			if(distinct&&gfx_bo_alias(ops[j].src,ops[j].dst)){
				supported=false;
				break;
			}
			if(distinct)last_src=ops[j].src,last_dst=ops[j].dst;
			supported=gfx2d_engine_supports(e,&ops[j]);
		}
		if(supported)r=0;
		blit2d_engine_callback_put(e);
	}
	return r;
}

static int gfx2d_try_batch(gfx2d_engine*e,const gfx2d_op*ops,size_t count){
	gfx2d_mapping*buckets[256]={0};
	gfx2d_mapping*maps=calloc(count*2,sizeof(*maps));
	gfx2d_binding*bindings=calloc(count,sizeof(*bindings));
	size_t used=0;
	static uint64_t last_profile;
	uint64_t second=timer_read_tick()/timer_read_freq();
	bool profile=cmdline_lookup("gfx2d_profile")>=0&&
		__atomic_exchange_n(&last_profile,second,__ATOMIC_RELAXED)!=second;
	uint64_t begin=profile?timer_read_tick():0,mapped=begin,executed=begin;
	uint64_t read_bytes=0,write_bytes=0;
	int r=ENOMEM;
	if(!maps||!bindings)goto out;
	for(size_t i=0;i<count;i++)for(unsigned side=0;side<2;side++){
		gfx_bo*bo=side?ops[i].dst:ops[i].src;
		if(!bo)continue;
		unsigned bucket=(((uintptr_t)bo>>4)^((uintptr_t)bo>>12))&(ARRAY_SIZE(buckets)-1U);
		gfx2d_mapping*mapping;
		for(mapping=buckets[bucket];mapping;mapping=mapping->hash_next)if(mapping->bo==bo)break;
		if(!mapping){
			for(size_t j=0;j<used;j++)if(gfx_bo_alias(maps[j].bo,bo)){r=ENOTSUP;goto out;}
			mapping=&maps[used++];
			mapping->bo=bo,mapping->hash_next=buckets[bucket],buckets[bucket]=mapping;
		}
		if(side)mapping->write=true,bindings[i].dst=mapping;
		else bindings[i].src=mapping;
	}
	for(size_t i=0;i<used;i++)if(e->ops->map){
		r=gfx2d_map_bo(e,maps[i].bo,maps[i].write,&maps[i].private);
		if(r)goto unmap;
		maps[i].mapped=true;
		read_bytes+=maps[i].bo->size;
		if(maps[i].write)write_bytes+=maps[i].bo->size;
	}
	for(size_t i=0;i<count;i++){
		bindings[i].op=&ops[i];
		if(bindings[i].src)bindings[i].src=((gfx2d_mapping*)bindings[i].src)->private;
		if(bindings[i].dst)bindings[i].dst=((gfx2d_mapping*)bindings[i].dst)->private;
	}
	if(profile)mapped=timer_read_tick();
	r=e->ops->batch(e,bindings,count);
	if(profile)executed=timer_read_tick();
unmap:
	for(size_t i=used;i>0;i--)if(maps[i-1].mapped)
		gfx2d_unmap_bo(e,maps[i-1].bo,maps[i-1].write,maps[i-1].private);
out:
	if(profile&&mapped!=begin)log_debug("gfx2d batch %s ops=%zu bos=%zu read=%"FMT_U64
		" write=%"FMT_U64" map_us=%"FMT_U64" exec_us=%"FMT_U64" unmap_us=%"FMT_U64,
		e->name,count,used,read_bytes,write_bytes,(mapped-begin)*1000000U/timer_read_freq(),
		(executed-mapped)*1000000U/timer_read_freq(),
		(timer_read_tick()-executed)*1000000U/timer_read_freq());
	free(bindings);free(maps);
	return r;
}

int gfx2d_engine_test_batch(gfx2d_engine*engine,const gfx2d_op*ops,size_t count){
	int error=0;
	if(!engine||engine->registered||engine->unregistering||!engine->ops||
		!engine->ops->batch||!engine->ops->check_op||!!engine->ops->map!=!!engine->ops->unmap||
		!ops||!count||count>GFX2D_MAX_OPS)return EINVAL;
	gfx2d_ops_get(ops,count);
	for(size_t i=0;i<count;i++){
		if((error=gfx2d_validate(&ops[i])))goto out;
		if(gfx_bo_alias(ops[i].src,ops[i].dst)||!gfx2d_engine_supports(engine,&ops[i])){
			error=ENOTSUP;goto out;
		}
	}
	error=gfx2d_try_batch(engine,ops,count);
out:
	gfx2d_ops_put(ops,count);
	return error;
}

int gfx2d_accelerate_batch(const gfx2d_op*ops,size_t count){
	gfx2d_engine*engines[GFX2D_MAX_ENGINES];
	size_t n;
	int r=ENOTSUP;
	bool alias=false;
	if(!ops||!count||count>GFX2D_MAX_OPS)return EINVAL;
	gfx2d_ops_get(ops,count);
	const gfx_bo*last_src=NULL,*last_dst=NULL;
	for(size_t i=0;i<count;i++){
		int err=gfx2d_validate(&ops[i]);
		if(err){r=err;goto out;}
		if(ops[i].src&&ops[i].dst&&(ops[i].src!=last_src||ops[i].dst!=last_dst)){
			if(gfx_bo_alias(ops[i].src,ops[i].dst))alias=true;
			else last_src=ops[i].src,last_dst=ops[i].dst;
		}
	}
	n=gfx2d_engines_get(engines);
	for(size_t i=0;i<n;i++){
		gfx2d_engine*e=engines[i];
		bool supported=!alias&&e->ops->batch;
		for(size_t j=0;supported&&j<count;j++)supported=gfx2d_engine_supports(e,&ops[j]);
		if((r==ENOTSUP||r==EBUSY)&&supported)r=gfx2d_try_batch(e,ops,count);
		blit2d_engine_callback_put(e);
	}
	out:
	gfx2d_ops_put(ops,count);
	return r;
}

int gfx2d_execute_batch(const gfx2d_op*ops,size_t count,uint64_t*hardware,uint64_t*software){
	int r;
	if(!hardware||!software)return EINVAL;
	if(!ops||!count||count>GFX2D_MAX_OPS)return EINVAL;
	*hardware=*software=0;
	gfx2d_ops_get(ops,count);
	r=gfx2d_accelerate_batch(ops,count);
	if(!r){*hardware=count;goto out;}
	if(r!=ENOTSUP&&r!=EBUSY)goto out;
	for(size_t i=0;i<count;i++){
		bool accelerated=false;
		if((r=gfx2d_execute_counted(&ops[i],&accelerated)))goto out;
		if(accelerated)(*hardware)++;
		else (*software)++;
	}
	out:
	gfx2d_ops_put(ops,count);
	return r;
}

int gfx2d_legacy_exec(gfx2d_engine*engine,const gfx2d_op*op){
	const struct gfx2d_rect*d=&op->cmd.to,*s=&op->cmd.from;
	gfx_bo*bo=op->dst;
	screen output={.buffer=bo->cpu,.buffer_size=bo->size,.width=bo->width,
		.height=bo->height,.stride=bo->stride,.format=bo->format};
	area dest={{d->x,d->y},{d->x+d->w,d->y+d->h}};
	area source={{s->x,s->y},{s->x+s->w,s->y+s->h}};
	uint32_t c=op->cmd.argb;
	spinlock_init(&output.lock);
	if(op->cmd.op==GFX2D_FILL&&engine->ops->fill)
		return engine->ops->fill(engine,&output,&dest,color_gen_argb(c>>24,c>>16,c>>8,c));
	if(op->cmd.op==GFX2D_COPY&&engine->ops->copy)
		return engine->ops->copy(engine,&output,&dest,op->src->cpu,
			op->src->stride,op->src->format,&source);
	return ENOTSUP;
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
