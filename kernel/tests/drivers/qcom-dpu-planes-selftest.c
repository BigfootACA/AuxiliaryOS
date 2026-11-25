/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dpu-planes-test"
#include"../../drivers/interaction/display/qcom/dpu/internal.h"
#include"../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include<kernel/tests/selftest.h>
#include<stdlib.h>

static unsigned passed,failed;

static void check(bool ok,const char*message){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static int planes_selftest(void){
	qcom_dpu*dpu=zalloc(sizeof(*dpu));
	qcom_dpu_variant variant=dpu_v12_0_sm8750;
	struct dpu_mixer_cfg cfg=*variant.mixers;
	struct dpu_source_cfg sources[DPU_MAX_SOURCES];
	dpu_plane_plan plan;
	struct qcom_dpu_scanout frame={0};
	display_timing mode={.hdisplay=128,.vdisplay=64};
	display_layer_view layers[6];
	uint32_t pixel=0;
	passed=failed=0;
	if(!dpu)return ENOMEM;
	memcpy(sources,cfg.sources,sizeof(sources));
	cfg.sources=sources,variant.mixers=&cfg,dpu->variant=&variant;
	spinlock_init(&dpu->irq_lock);
	{
		display_layer_geometry geometry = { 0 };
		display_layer_geometry invalid = {
			.source_x = 7, .source_y = 1, .source_width = 2,
			.source_height = 2, .destination_width = 4,
			.destination_height = 4,
		};

		check(!display_layer_geometry_normalize(&geometry, 8, 4) &&
				geometry.source_width == 8 && geometry.source_height == 4 &&
				geometry.destination_width == 8 && geometry.destination_height == 4,
				"empty geometry normalizes to an identity source and destination");
		check(display_layer_geometry_normalize(&invalid, 8, 4) == EINVAL,
				"source crops outside the BO are rejected before plane allocation");
	}
	for(unsigned i=0;i<variant.pipe_count;i++)dpu->pipes[i].dpu=dpu;
	qcom_dpu_pipe*pipe=&dpu->pipes[0];
	pipe->bound=true;
	dpu->pipes[1].bound=true;
	for(unsigned i=0;i<ARRAY_SIZE(layers);i++)layers[i]=(display_layer_view){
		.buffer=&pixel,.info={.id=i,.width=64,.height=32,.stride=256,.buffer_size=8192,
			.format=FORMAT_BGRA8888,.state={.visible=true,.opacity=255-i*20,.x=i*8,.y=i*4}},
	};
	int r=dpu_planes_check(pipe,&mode,layers,6,&plan,false);
	check(!r&&plan.count==6&&!(plan.mask&BIT(1))&&!pipe->source_mask,
		"six planes avoid the other output's legacy source and check does not reserve");
	if(r)goto out;
	dpu->pipes[1].source_retired=plan.mask;
	check(dpu_planes_check(pipe,&mode,layers,6,&plan,false)==ENOTSUP,
		"sources held by an unlatched frame cannot be reassigned");
	dpu->pipes[1].source_retired=0;
	r=dpu_planes_check(pipe,&mode,layers,6,&plan,true);
	check(!r&&pipe->source_mask==plan.mask&&!dpu_source_available(dpu,2),
		"reservation also excludes new outputs from an occupied source");
	pipe->source_mask=0;
	layers[0].info.state.x=-9,layers[0].info.state.y=-7;
	r=dpu_planes_check(pipe,&mode,layers,1,&plan,false);
	check(!r&&plan.count==1&&plan.parts[0].sx==9&&plan.parts[0].sy==7&&
		plan.parts[0].x==0&&plan.parts[0].width==55&&plan.parts[0].height==25,
		"negative destinations clip source rectangles before register programming");
	for(unsigned i=0;i<cfg.source_count;i++)sources[i].max_width=32;
	layers[0].info.state.x=0,layers[0].info.state.y=0;
	r=dpu_planes_check(pipe,&mode,layers,1,&plan,false);
	check(!r&&plan.count==2&&plan.parts[0].width==32&&plan.parts[1].sx==32&&
		plan.parts[1].x==32&&plan.parts[0].stage==plan.parts[1].stage,
		"catalog width splits one layer into two disjoint sources at one blend stage");
	pipe->split_peer=&dpu->pipes[2];
	dpu->pipes[2].split_owner=pipe,dpu->pipes[2].bound=true;
	layers[0].info.state.x=48;
	r=dpu_planes_check(pipe,&mode,layers,1,&plan,false);
	check(!r&&plan.count==3&&plan.parts[0].mixer==0&&plan.parts[0].width==16&&
		plan.parts[1].mixer==1&&plan.parts[1].x==0&&plan.parts[1].sx==16,
		"a layer crossing mixers retains source coordinates and tile-local destinations");
	pipe->split_peer=NULL;
	dpu->pipes[2].bound=false,dpu->pipes[2].split_owner=NULL;
	layers[0].info.state.x=0;
	layers[0].info.stride=1;
	check(dpu_planes_check(pipe,&mode,layers,1,&plan,false)==ENOTSUP,
		"short stride is rejected before reading source storage");
	layers[0].info.stride=256;
	layers[0].info.format=FORMAT_ARGB2101010;
	check(dpu_planes_check(pipe,&mode,layers,1,&plan,false)==ENOTSUP,
		"unsupported formats return to the software composition plan");
	layers[0].info.format=FORMAT_BGRA8888;
	cfg.stages=1;
	layers[0].info.state.visible=false;
	layers[1].info.state.x=mode.hdisplay;
	layers[2].info.state.opacity=0;
	layers[3].info.state.visible=false;
	layers[4].info.state.visible=false;
	r=dpu_planes_check(pipe,&mode,layers,6,&plan,false);
	check(!r&&plan.count==2&&plan.parts[0].stage==0&&plan.parts[1].stage==0&&
		plan.parts[0].layer==5&&plan.parts[1].layer==5,
		"hidden and clipped layers do not consume blend stages or lose their storage index");
	cfg.stages=11;
	{
		display_layer_view covered[2];

		for(unsigned i=0;i<cfg.source_count;i++)sources[i].max_width=mode.hdisplay;
		for(unsigned i=0;i<ARRAY_SIZE(covered);i++)covered[i]=(display_layer_view){
			.buffer=&pixel,.info={.id=i,.width=mode.hdisplay,.height=mode.vdisplay,
				.stride=mode.hdisplay*4,.buffer_size=mode.hdisplay*mode.vdisplay*4,
				.format=FORMAT_BGRA8888,
				.state={.visible=true,.opaque=true,.opacity=255}},
		};
		r=dpu_planes_check(pipe,&mode,covered,2,&plan,false);
		check(!r&&plan.count==1&&!plan.sizes[0]&&plan.parts[0].layer==1,
			"an opaque fullscreen layer removes hidden scanout copies and sources");
		covered[1].info.state.corner_radius=4;
		r=dpu_planes_check(pipe,&mode,covered,2,&plan,false);
		check(!r&&plan.count==2&&plan.sizes[0],"rounded corners retain the background");
		covered[1].info.state.corner_radius=0;
		covered[1].info.state.opacity=128;
		r=dpu_planes_check(pipe,&mode,covered,2,&plan,false);
		check(!r&&plan.count==2&&plan.sizes[0],"translucent layers retain the background");
		for(unsigned i=0;i<cfg.source_count;i++)sources[i].max_width=32;
	}
	layers[0].info.state.visible=true;
	layers[0].info.state.opacity=128;
	dpu->base=zalloc(0x93000);
	if(!dpu->base){r=ENOMEM;goto out;}
	r=dpu_planes_check(pipe,&mode,layers,1,&pipe->planes,false);
	if(!r){
		uint32_t lm=variant.lm[0];
		pipe->multi=true;
		frame.buffers[0].dma=0x100000;
		dpu_planes_program(pipe,&mode,&frame);
		check(dpu_read(dpu,lm+LM_BLEND0_BASE_V12+LM_BLEND_FG_SRC_SEL_V12)==0x0200&&
			dpu_read(dpu,variant.ctl[0]+CTL_PIPE_ACTIVE)==(BIT(0)|BIT(2)),
			"split sources occupy the two selectors and active mask without a second blend");
		uint32_t stage=lm+LM_BLEND0_BASE_V12;
		check(dpu_read(dpu,stage+LM_BLEND_CONST_ALPHA_V12)==0x02020202&&
			dpu_read(dpu,stage+LM_BLEND_OP)==(BIT(30)|LM_BLEND_FG_PIXEL|LM_BLEND_BG_PIXEL|
			LM_BLEND_FG_MOD_ALPHA|LM_BLEND_BG_MOD_ALPHA|
			LM_BLEND_BG_INV_MOD_ALPHA),
			"straight-alpha coverage combines the plane opacity with pixel alpha in the mixer");
		check(!(dpu_read(dpu,sources[plan.parts[0].source].base+SSPP_SRC_OP_MODE)&SSPP_OP_SRC_SPLIT_ORDER)&&
			(dpu_read(dpu,sources[plan.parts[1].source].base+SSPP_SRC_OP_MODE)&SSPP_OP_SRC_SPLIT_ORDER),
			"the second source of a split stage selects the right-hand source order");
	}
out:
	free(dpu->base);
	free(dpu);
	log_info("DPU planes self test: %u passed, %u failed",passed,failed);
	return r?r:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dpu_planes,"qcom-dpu-planes","DPU multi-plane allocation",
	planes_selftest,SELFTEST_DEFAULT);
