/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<kernel/soc/iommu.h>
#include"../format.h"

static uint32_t legacy_mask(qcom_dpu*dpu,unsigned index){
	const struct dpu_mixer_cfg*cfg=dpu->variant->mixers;
	if(!cfg)return 0;
	for(unsigned i=0;i<cfg->source_count;i++)
		if(cfg->sources[i].id==dpu->variant->sspp_id[index])return BIT(i);
	return 0;
}

static int dpu_layer_geometry(const display_layer_info *info,
				      display_layer_geometry *geometry)
{
	if (!info || !geometry)
		return EINVAL;
	*geometry = info->geometry;
	return display_layer_geometry_normalize(geometry, info->width, info->height);
}

static bool dpu_direct_geometry(const display_layer_info *info)
{
	display_layer_geometry geometry;

	if (!info)
		return false;
	geometry = info->geometry;
	if (display_layer_geometry_normalize(&geometry, info->width, info->height))
		return false;
	return !geometry.source_x && !geometry.source_y &&
		geometry.source_width == info->width &&
		geometry.source_height == info->height &&
		geometry.destination_width == info->width &&
		geometry.destination_height == info->height;
}

bool dpu_source_available(qcom_dpu*dpu,unsigned index){
	uint32_t mask=legacy_mask(dpu,index);
	uintn_t flags=spinlock_lock_irqsave(&dpu->irq_lock);
	bool available=true;
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		qcom_dpu_pipe*p=&dpu->pipes[i];
		if((p->source_mask|p->source_retired)&mask)available=false;
	}
	spinlock_unlock_irqrestore(&dpu->irq_lock,flags);
	return available;
}

uint32_t dpu_sources_active(qcom_dpu_pipe*pipe,uint32_t mask){
	const struct dpu_mixer_cfg*cfg=pipe->dpu->variant->mixers;
	uint32_t bits=0;
	if(!cfg)return 0;
	for(unsigned i=0;i<cfg->source_count;i++)if(mask&BIT(i)){
		unsigned id=cfg->sources[i].id;
		if(id>=DPU_SSPP_DMA0&&id<=DPU_SSPP_DMA5)bits|=BIT(id-DPU_SSPP_DMA0);
		else if(id>=DPU_SSPP_VIG0&&id<=DPU_SSPP_VIG3)bits|=BIT(16+id-DPU_SSPP_VIG0);
	}
	return bits;
}

uint32_t dpu_sources_flush(qcom_dpu_pipe*pipe,uint32_t mask){
	const struct dpu_mixer_cfg*cfg=pipe->dpu->variant->mixers;
	uint32_t bits=0;
	if(cfg)for(unsigned i=0;i<cfg->source_count;i++)
		if(mask&BIT(i))bits|=dpu_sspp_flush_bit(cfg->sources[i].id);
	return bits;
}

void dpu_sources_legacy(qcom_dpu_pipe*pipe){
	qcom_dpu*dpu=pipe->dpu;
	uintn_t flags=spinlock_lock_irqsave(&dpu->irq_lock);
	pipe->source_retired|=pipe->source_mask;
	pipe->source_mask=legacy_mask(dpu,pipe-dpu->pipes);
	if(pipe->split_peer)pipe->source_mask|=legacy_mask(dpu,pipe->split_peer-dpu->pipes);
	pipe->source_flush=dpu_sources_flush(pipe,pipe->source_mask|pipe->source_retired);
	if(pipe->multi)pipe->plane_signature=0;
	pipe->multi=false;
	spinlock_unlock_irqrestore(&dpu->irq_lock,flags);
}

static bool fullscreen_covered(const display_layer_view*layers,size_t index,size_t count,
	const display_timing*mode){
	for(size_t i=index+1;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		display_layer_geometry geometry;
		if(dpu_layer_geometry(info,&geometry))continue;

		if(info->state.visible&&info->state.opaque&&info->state.opacity==255&&
			!info->state.corner_radius&&!info->state.x&&!info->state.y&&
			geometry.destination_width>=mode->hdisplay&&
			geometry.destination_height>=mode->vdisplay)return true;
	}
	return false;
}

static int make_plan(qcom_dpu_pipe*pipe,const display_timing*mode,
	const display_layer_view*layers,size_t count,dpu_plane_plan*plan,uint32_t busy){
	const struct dpu_mixer_cfg*cfg=pipe->dpu->variant->mixers;
	unsigned mixers=pipe->split_peer?2:1,tile=mode->hdisplay/mixers;
	unsigned stage=0;
	/* Hardware planes do not mirror their layers yet; compose a mirrored mount in software. */
	if(!cfg||!cfg->source_count||cfg->source_count>DPU_MAX_SOURCES||
		count>DPU_MAX_SOURCES||!tile||pipe->flip_h||pipe->flip_v)return ENOTSUP;
	*plan=(dpu_plane_plan){.layers=count};
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		display_layer_geometry geometry;
		qcom_mdp_format fmt;
		uint32_t sx,sy,x,y,w,h;
		uint32_t source_width,source_height;
		uint32_t destination_width,destination_height;
		if(!info->state.visible||!info->state.opacity)continue;
		if(dpu_layer_geometry(info,&geometry))return ENOTSUP;
		source_width=geometry.source_width,source_height=geometry.source_height;
		destination_width=geometry.destination_width;
		destination_height=geometry.destination_height;
		/* QSEED programming is intentionally deferred to the next phase. */
		if(source_width!=destination_width||source_height!=destination_height)
			return ENOTSUP;
		if(!layers[i].buffer||!info->width||!info->height||
			info->width>DPU_MAX_WIDTH||info->height>DPU_MAX_HEIGHT||
			qcom_mdp_format_from_color(info->format,&fmt)||
			info->stride<info->width*fmt.bytes||info->stride>UINT16_MAX||
			info->height>SIZE_MAX/info->stride||info->buffer_size<info->height*info->stride)
			return ENOTSUP;
		if(info->state.x>=mode->hdisplay||info->state.y>=mode->vdisplay||
			info->state.x<=-(int64_t)destination_width||
			info->state.y<=-(int64_t)destination_height)continue;
		if(fullscreen_covered(layers,i,count,mode))continue;
		if(stage>=cfg->stages)return ENOTSUP;
		sx=geometry.source_x+(info->state.x<0?-info->state.x:0);
		sy=geometry.source_y+(info->state.y<0?-info->state.y:0);
		x=info->state.x<0?0:info->state.x,y=info->state.y<0?0:info->state.y;
		w=MIN(destination_width-(sx-geometry.source_x),mode->hdisplay-x);
		h=MIN(destination_height-(sy-geometry.source_y),mode->vdisplay-y);
		if(!w||!h||sx>info->width||sy>info->height||
			w>info->width-sx||h>info->height-sy)return ENOTSUP;
		plan->sizes[i]=info->height*info->stride;
		if(plan->sizes[i]>UINT32_MAX||plan->sizes[i]>SIZE_MAX-plan->size)return EOVERFLOW;
		plan->size+=plan->sizes[i];
		for(unsigned m=0;m<mixers;m++){
			unsigned first=MAX(x,m*tile),last=MIN(x+w,(m+1)*tile),parts=0;
			while(first<last){
				unsigned s;
				if(parts++>=2||plan->count>=DPU_MAX_SOURCES)return ENOTSUP;
				for(s=0;s<cfg->source_count;s++)
					if(!((busy|plan->mask)&BIT(s))&&cfg->sources[s].max_width)break;
				if(s==cfg->source_count)return ENOTSUP;
				unsigned width=MIN(last-first,cfg->sources[s].max_width);
				plan->parts[plan->count++]=(dpu_plane_part){
					.sx=sx+first-x,.sy=sy,.x=first-m*tile,.y=y,.width=width,.height=h,
					.stride=info->stride,.format=fmt.src_format,.unpack=fmt.unpack,
					.source=s,.stage=stage,.mixer=m,
					.opacity=info->state.opacity,.layer=i,
					.pixel_alpha=fmt.alpha&&(!info->state.opaque||info->state.corner_radius),
				};
				plan->mask|=BIT(s);
				first+=width;
			}
		}
		stage++;
	}
	return 0;
}

static int scanout_unavailable(qcom_dpu_pipe*pipe,size_t size){
	if(!pipe->planes_fallback_reported){
		dev_warn(pipe->dpu->dev,
			"DPU planes pipe=%u: software fallback, scanout %zu bytes unavailable",
			(unsigned int)(pipe-pipe->dpu->pipes),size);
		pipe->planes_fallback_reported=true;
	}
	return ENOTSUP;
}

int dpu_planes_check(qcom_dpu_pipe*pipe,const display_timing*mode,
	const display_layer_view*layers,size_t count,dpu_plane_plan*plan,bool reserve){
	qcom_dpu*dpu=pipe->dpu;
	display_pipeline*pipeline=qcom_mdss_pipeline(dpu->mdss);
	uintn_t outer=0,flags;
	uint32_t busy=0;
	device*dev=dpu_dma_device(dpu);
	bool direct=!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev);
	size_t unavailable=0;
	int r;
	if(pipeline)outer=spinlock_lock_irqsave(&pipeline->lock);
	flags=spinlock_lock_irqsave(&dpu->irq_lock);
	for(unsigned i=0;i<dpu->variant->pipe_count;i++){
		qcom_dpu_pipe*p=&dpu->pipes[i];
		if(p==pipe||p==pipe->split_peer)continue;
		busy|=p->source_mask|p->source_retired;
		if(p->bound)busy|=legacy_mask(dpu,i);
	}
	r=make_plan(pipe,mode,layers,count,plan,busy);
	if(!r&&direct)for(size_t i=0;i<count;i++)
		if(plan->sizes[i]>dma_max_coherent_size(dev))unavailable=plan->sizes[i];
	if(unavailable)r=ENOTSUP;
	if(!r&&reserve){
		pipe->source_retired|=pipe->source_mask;
		pipe->source_mask=plan->mask;
		pipe->source_flush=dpu_sources_flush(pipe,pipe->source_mask|pipe->source_retired);
	}
	spinlock_unlock_irqrestore(&dpu->irq_lock,flags);
	if(pipeline)spinlock_unlock_irqrestore(&pipeline->lock,outer);
	if(unavailable)return scanout_unavailable(pipe,unavailable);
	if(!r&&!reserve){
		struct dpu_perf_demand demand;
		r=dpu_perf_check_layers(pipe,mode,layers,count,&demand);
		if(r==ERANGE)r=ENOTSUP;
	}
	return r;
}

static uint32_t source_select(unsigned id){
	return id>=DPU_SSPP_DMA0?id-DPU_SSPP_DMA0:BIT(6)|(id-DPU_SSPP_VIG0);
}

void dpu_planes_program(qcom_dpu_pipe*pipe,const display_timing*mode,
	const struct qcom_dpu_scanout*frame){
	qcom_dpu*dpu=pipe->dpu;
	const qcom_dpu_variant*v=dpu->variant;
	const struct dpu_mixer_cfg*cfg=v->mixers;
	qcom_dpu_pipe*parts[]={pipe,pipe->split_peer};
	unsigned tile=mode->hdisplay/(pipe->split_peer?2:1);
	uint32_t active=dpu_sources_active(pipe,pipe->planes.mask),lms=0;
	for(unsigned m=0;m<ARRAY_SIZE(parts);m++)if(parts[m]){
		unsigned index=parts[m]-dpu->pipes;
		uint32_t lm=v->lm[index];
		lms|=BIT(v->lm_id[index]);
		dpu_block_write(dpu,lm,LM_OUT_SIZE,dpu_size(tile,mode->vdisplay));
		dpu_block_write(dpu,lm,LM_BORDER_COLOR_0_V12,0);
		dpu_block_write(dpu,lm,LM_BORDER_COLOR_1_V12,0);
		dpu_block_write(dpu,lm,LM_BG_SRC_SEL_V12,LM_SRC_SEL_RESET_V12);
		for(unsigned stage=0;stage<cfg->stages;stage++)
			dpu_block_write(dpu,lm,cfg->stage_base+stage*cfg->stage_stride+LM_BLEND_FG_SRC_SEL_V12,
				LM_SRC_SEL_RESET_V12);
		/* Active mixers also supply border pixels outside all sources. */
		parts[m]->dma_routed=true;
	}
	for(unsigned i=0;i<pipe->planes.count;i++){
		const dpu_plane_part*p=&pipe->planes.parts[i];
		const struct dpu_source_cfg*s=&cfg->sources[p->source];
		uint32_t lm=v->lm[parts[p->mixer]-dpu->pipes];
		uint32_t stage=cfg->stage_base+p->stage*cfg->stage_stride;
		uint32_t sel=dpu_read(dpu,lm+stage+LM_BLEND_FG_SRC_SEL_V12);
		uint32_t fg=p->opacity*257U,bg=65535-fg,op=BIT(30)|LM_BLEND_BG_CONST;
		dpu_block_write(dpu,s->base,SSPP_SRC_SIZE,dpu_size(p->width,p->height));
		dpu_block_write(dpu,s->base,SSPP_SRC_XY,dpu_size(p->sx,p->sy));
		dpu_block_write(dpu,s->base,SSPP_OUT_SIZE,dpu_size(p->width,p->height));
		dpu_block_write(dpu,s->base,SSPP_OUT_XY,dpu_size(p->x,p->y));
		dpu_block_write(dpu,s->base,SSPP_SRC0_ADDR,frame->buffers[p->layer].dma);
		dpu_block_write(dpu,s->base,SSPP_SRC_YSTRIDE0,p->stride);
		dpu_block_write(dpu,s->base,SSPP_SRC_FORMAT,p->format);
		dpu_block_write(dpu,s->base,SSPP_SRC_UNPACK_PATTERN,p->unpack);
		dpu_block_write(dpu,s->base,SSPP_SRC_OP_MODE,SSPP_OP_PE_OVERRIDE|
			((sel&0xff)!=0xc0?SSPP_OP_SRC_SPLIT_ORDER:0));
		for(unsigned c=0;c<3;c++){
			uint32_t ext=SSPP_SW_PIX_EXT_C0_LR+c*16;
			dpu_block_write(dpu,s->base,ext,0);
			dpu_block_write(dpu,s->base,ext+4,0);
			dpu_block_write(dpu,s->base,ext+8,dpu_size(p->width,p->height));
		}
		if(s->multirect)dpu_block_write(dpu,s->base,SSPP_MULTIRECT_OPMODE,0);
		if(s->cdp)dpu_block_write(dpu,s->base,SSPP_CDP_CNTL,SSPP_CDP_ENABLE|SSPP_CDP_PRELOAD_AHEAD_64);
		if(s->scaler)dpu_block_write(dpu,s->base,s->scaler+4,0);
		if(s->csc)dpu_block_write(dpu,s->base,s->csc,dpu_read(dpu,s->base+s->csc)&~3U);
		if((sel&0xff)==0xc0)sel=(sel&~0xffU)|source_select(s->id);
		else sel=(sel&~0xff00U)|(source_select(s->id)<<8);
		if(p->pixel_alpha){
			/* Surfaces contain straight RGB, as in the software compositor. */
			op=BIT(30)|LM_BLEND_FG_PIXEL|LM_BLEND_BG_PIXEL;
			if(p->opacity!=255){
				bg=fg;
				op|=LM_BLEND_FG_MOD_ALPHA|
					LM_BLEND_BG_MOD_ALPHA|LM_BLEND_BG_INV_MOD_ALPHA;
			}else bg=0,op|=LM_BLEND_BG_INV_ALPHA;
		}
		dpu_block_write(dpu,lm,stage+LM_BLEND_FG_SRC_SEL_V12,sel);
		dpu_block_write(dpu,lm,stage+LM_BLEND_CONST_ALPHA_V12,((fg>>6)<<16)|(bg>>6));
		dpu_block_write(dpu,lm,stage+LM_BLEND_OP,op);
	}
	for(unsigned m=0;m<ARRAY_SIZE(parts);m++)if(parts[m]){
		uint32_t ctl=v->ctl[dpu_pipe_ctl_index(parts[m])];
		dpu_block_write(dpu,ctl,CTL_FETCH_PIPE_ACTIVE,active);
		dpu_block_write(dpu,ctl,CTL_PIPE_ACTIVE,active);
		dpu_block_write(dpu,ctl,CTL_LAYER_ACTIVE,lms);
	}
}

int dpu_planes_commit(qcom_dpu_pipe*pipe,const display_timing*mode,
	const display_layer_view*layers,size_t count){
	dpu_plane_plan plan;
	qcom_dpu*dpu=pipe->dpu;
	uint32_t old_mask=pipe->source_mask,old_retired=pipe->source_retired;
	uint32_t old_flush=pipe->source_flush,signature=2166136261U;
	int r=dpu_planes_check(pipe,mode,layers,count,&plan,false);
	if(r)return r;
	{
		bool direct=true;

		for(size_t i=0;i<count;i++)
			if(plan.sizes[i]&&(!layers[i].bo||!dpu_direct_geometry(&layers[i].info)||
				!gfx_bo_scanout_eligible(layers[i].bo,dpu_dma_device(dpu)))){
				direct=false;
				break;
			}
		r=direct?dpu_scanout_bind_layers(pipe,layers,count,&plan):
			dpu_scanout_stage_layers(pipe,layers,count,&plan);
	}
	if(r){
		if(pipe->staged_direct)
			(void)dpu_scanout_abort_direct(pipe);
		if((r==ENOMEM||r==ENOSPC)&&!pipe->scanout_cleanup_pending)
			return scanout_unavailable(pipe,plan.size);
		return r;
	}
	if((r=dpu_perf_prepare_layers(pipe,mode,layers,count)))goto fail;
	if((r=dpu_planes_check(pipe,mode,layers,count,&plan,true)))goto fail;
	for(unsigned i=0;i<plan.count;i++){
		const struct dpu_source_cfg*s=&dpu->variant->mixers->sources[plan.parts[i].source];
		if((r=dpu_fetch_source(dpu,s->base,s->xin))){
			uintn_t flags=spinlock_lock_irqsave(&dpu->irq_lock);
			pipe->source_mask=old_mask,pipe->source_retired=old_retired,pipe->source_flush=old_flush;
			spinlock_unlock_irqrestore(&dpu->irq_lock,flags);
			goto fail;
		}
	}
	pipe->planes=plan,pipe->multi=true;
	dpu_planes_program(pipe,mode,&pipe->scanout[pipe->staged_slot-1]);
	for(unsigned i=0;i<plan.count;i++){
		const dpu_plane_part*p=&plan.parts[i];
		uint32_t words[]={p->source,p->stage,p->mixer,p->sx,p->sy,p->x,p->y,
			p->width,p->height,p->stride,p->format,p->unpack,p->opacity,p->pixel_alpha};
		for(size_t j=0;j<ARRAY_SIZE(words);j++)signature=(signature^words[j])*16777619U;
	}
	if(!pipe->planes_logged||signature!=pipe->plane_signature){
		dev_printf(dpu->dev,LOG_DEBUG,
			"DPU planes pipe=%u layers=%zu sources=%u buffers=%s",
			(unsigned)(pipe-dpu->pipes),count,plan.count,
			iommu_device_is_attached(dpu_dma_device(dpu))&&
			!iommu_device_dma_direct(dpu_dma_device(dpu))?"iommu":"contiguous");
		for(unsigned i=0;i<plan.count;i++){
			dpu_plane_part*p=&plan.parts[i];
			dev_verb(dpu->dev,
				"DPU stage=%u mixer=%u sspp=%u src=%u,%u %ux%u dst=%u,%u alpha=%u pixel=%u",
				p->stage,p->mixer,dpu->variant->mixers->sources[p->source].id,
				p->sx,p->sy,p->width,p->height,p->x,p->y,p->opacity,p->pixel_alpha);
		}
		pipe->plane_signature=signature;
		pipe->planes_logged=true;
	}
	return 0;
fail:
	if (pipe->staged_direct)
		(void)dpu_scanout_abort_direct(pipe);
	pipe->staged_valid=false;
	return r;
}
