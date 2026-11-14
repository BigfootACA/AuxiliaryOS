/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include<kernel/core/of.h>
#include<kernel/interaction/display/display-refresh.h>
#include<kernel/interaction/display/display-edid.h>

static int refresh_u32(of_node*node,const char*key,bool range,uint32_t*out){
	fdt tree=of_node_get_fdt(node);
	const fdt32_t*p;
	int length;
	if(!tree)return EINVAL;
	p=fdt_getprop(tree,node->node,key,&length);
	if(!p)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(length!=4&&(!range||length!=12))return EINVAL;
	*out=fdt32_to_cpu(p[length==12?1:0]);
	if(length==12&&(fdt32_to_cpu(p[0])>*out||*out>fdt32_to_cpu(p[2])))return EINVAL;
	return 0;
}

static int refresh_string(of_node*node,const char*key,const char**out){
	int length;
	const char*p=fdt_getprop(of_node_get_fdt(node),node->node,key,&length);
	if(!p)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(length<1||p[length-1]||strlen(p)!=(size_t)length-1U)return EINVAL;
	*out=p;
	return 0;
}

static int refresh_sum(uint32_t active,uint32_t front,uint32_t sync,uint32_t back,
	uint32_t*start,uint32_t*end,uint32_t*total){
	uint64_t n=(uint64_t)active+front;
	if(!active||!sync||n+sync+back>UINT32_MAX)return ERANGE;
	*start=(uint32_t)n,*end=(uint32_t)(n+sync),*total=(uint32_t)(n+sync+back);
	return 0;
}

static int refresh_clock(display_refresh_mode*mode,uint32_t fps){
	uint64_t total=(uint64_t)mode->timing.htotal*mode->timing.vtotal;
	if(!fps||fps>UINT32_MAX/1000U||total>UINT64_MAX/fps)return ERANGE;
	mode->pixel_clock_hz=total*fps;
	if(mode->pixel_clock_hz>UINT32_MAX*1000ULL)return ERANGE;
	mode->timing.clock_khz=(uint32_t)((mode->pixel_clock_hz+500U)/1000U);
	mode->refresh_millihz=fps*1000U;
	return mode->timing.clock_khz?0:ERANGE;
}

static int refresh_bounds_check(display_refresh_bounds bounds){
	if(!bounds.valid)return EINVAL;
	if(!bounds.min_millihz||bounds.min_millihz>bounds.max_millihz)return ERANGE;
	return 0;
}

static int refresh_capability_add(display_refresh_modes*modes,
	display_refresh_capability_kind kind,uint32_t min,uint32_t max,
	bool validated,bool transition_supported){
	display_refresh_capability*cap;
	if(!modes||!min||min>max||modes->capability_count>=DISPLAY_REFRESH_MAX_CAPABILITIES)return ERANGE;
	cap=&modes->capabilities[modes->capability_count++];
	*cap=(display_refresh_capability){
		.kind=kind,.bounds={.min_millihz=min,.max_millihz=max,.valid=true},
		.validated=validated,.transition_supported=transition_supported,
	};
	return 0;
}

static int refresh_discrete_add(display_refresh_modes*modes,uint32_t rate,
	bool transition_supported){
	if(!rate||modes->rate_count>=DISPLAY_REFRESH_MAX_MODES)return ERANGE;
	for(size_t i=0;i<modes->rate_count;i++)if(modes->rates[i]==rate)return EEXIST;
	modes->rates[modes->rate_count++]=rate;
	return refresh_capability_add(modes,DISPLAY_REFRESH_DISCRETE,rate,rate,true,
		transition_supported);
}

static int refresh_command(of_node*node,const char*key,const char*state,
	display_refresh_command*command){
	const uint8_t*p;
	const char*value;
	int length,r;
	size_t offset=0;
	p=fdt_getprop(of_node_get_fdt(node),node->node,key,&length);
	if(!p)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<=0)return EINVAL;
	while(offset<(size_t)length){
		size_t bytes;
		if((size_t)length-offset<7U)return EINVAL;
		bytes=((size_t)p[offset+5U]<<8)|p[offset+6U];
		/* Byte 3 holds downstream message flags; commands are sent one by one. */
		if(p[offset+1U]>1U||p[offset+2U]>3U||
			bytes>(size_t)length-offset-7U)return EINVAL;
		offset+=7U+bytes;
	}
	command->data=p,command->length=(size_t)length,command->low_power=true;
	r=refresh_string(node,state,&value);
	if(r==ENOENT)return 0;
	if(r)return r;
	if(!strcmp(value,"dsi_hs_mode"))command->low_power=false;
	else if(strcmp(value,"dsi_lp_mode"))return EINVAL;
	return 0;
}

static int refresh_timing(of_node*node,bool vendor,display_refresh_mode*mode){
	display_timing*t=&mode->timing;
	uint32_t hf,hb,hs,vf,vb,vs,clock,fps,polarity;
	int r;
#define READ(_field,_standard,_vendor) do{ \
	r=refresh_u32(node,vendor?_vendor:_standard,!vendor,&(_field)); \
	if(r)return r; \
}while(0)
	READ(t->hdisplay,"hactive","qcom,mdss-dsi-panel-width");
	READ(t->vdisplay,"vactive","qcom,mdss-dsi-panel-height");
	READ(hf,"hfront-porch","qcom,mdss-dsi-h-front-porch");
	READ(hb,"hback-porch","qcom,mdss-dsi-h-back-porch");
	READ(hs,"hsync-len","qcom,mdss-dsi-h-pulse-width");
	READ(vf,"vfront-porch","qcom,mdss-dsi-v-front-porch");
	READ(vb,"vback-porch","qcom,mdss-dsi-v-back-porch");
	READ(vs,"vsync-len","qcom,mdss-dsi-v-pulse-width");
#undef READ
	CHKRET(refresh_sum(t->hdisplay,hf,hs,hb,&t->hsync_start,&t->hsync_end,&t->htotal));
	CHKRET(refresh_sum(t->vdisplay,vf,vs,vb,&t->vsync_start,&t->vsync_end,&t->vtotal));
	mode->node=*node,mode->source=DISPLAY_REFRESH_DT;
	if(vendor){
		CHKRET(refresh_u32(node,"qcom,mdss-dsi-panel-framerate",false,&fps));
		CHKRET(refresh_clock(mode,fps));
		r=refresh_u32(node,"qcom,mdss-mdp-transfer-time-us",false,&mode->transfer_us);
		if(r!=ENOENT&&r)return r;
		if(mode->transfer_us&&mode->transfer_us>1000000U/fps)return ERANGE;
		CHKRET(refresh_command(node,"qcom,mdss-dsi-timing-switch-command",
			"qcom,mdss-dsi-timing-switch-command-state",&mode->command));
		CHKRET(refresh_command(node,"qcom,mdss-dsi-timing-switch-video-command",
			"qcom,mdss-dsi-timing-switch-video-command-state",&mode->video_command));
	}else{
		uint64_t rate,total=(uint64_t)t->htotal*t->vtotal;
		CHKRET(refresh_u32(node,"clock-frequency",true,&clock));
		if(!clock||!total)return ERANGE;
		mode->pixel_clock_hz=clock,t->clock_khz=(uint32_t)(((uint64_t)clock+500U)/1000U);
		rate=((uint64_t)clock*1000U+total/2U)/total;
		if(!rate||rate>UINT32_MAX)return ERANGE;
		mode->refresh_millihz=(uint32_t)rate;
	}
	r=refresh_u32(node,"hsync-active",false,&polarity);
	if(r!=ENOENT&&r)return r;
	if(!r&&polarity>1U)return EINVAL;
	t->flags|=!r&&polarity?DISPLAY_TIMING_PHSYNC:DISPLAY_TIMING_NHSYNC;
	r=refresh_u32(node,"vsync-active",false,&polarity);
	if(r!=ENOENT&&r)return r;
	if(!r&&polarity>1U)return EINVAL;
	t->flags|=!r&&polarity?DISPLAY_TIMING_PVSYNC:DISPLAY_TIMING_NVSYNC;
	return 0;
}

static int refresh_rates(of_node*panel,display_refresh_modes*modes,
	int(*timing_valid)(const display_timing*timing,void*private),void*private){
	fdt tree=of_node_get_fdt(panel);
	const char*method;
	const fdt32_t*p;
	int length;
	if(!fdt_getprop(tree,panel->node,"qcom,mdss-dsi-pan-enable-dynamic-fps",&length))return 0;
	if(length)return EINVAL;
	CHKRET(refresh_string(panel,"qcom,mdss-dsi-pan-fps-update",&method));
	modes->dynamic=true;
	if(!strcmp(method,"dfps_immediate_porch_mode_vfp"))modes->update=DISPLAY_REFRESH_VFP;
	else if(!strcmp(method,"dfps_immediate_porch_mode_hfp"))modes->update=DISPLAY_REFRESH_HFP;
	else if(!strcmp(method,"dfps_immediate_clk_mode"))modes->update=DISPLAY_REFRESH_CLOCK;
	else if(!strcmp(method,"dfps_suspend_resume_mode"))modes->update=DISPLAY_REFRESH_SUSPEND;
	else if(!strcmp(method,"dfps_custom"))modes->update=DISPLAY_REFRESH_CUSTOM;
	else modes->update=DISPLAY_REFRESH_UNKNOWN;
	p=fdt_getprop(tree,panel->node,"qcom,dsi-supported-dfps-list",&length);
	if(!p||length<=0||length%4)return EINVAL;
	if((unsigned)length/4U>DISPLAY_REFRESH_MAX_MODES)return E2BIG;
	for(int i=0;i<length/4;i++){
		uint32_t fps=fdt32_to_cpu(p[i]);
		if(!fps||fps>UINT32_MAX/1000U)return ERANGE;
		for(size_t j=0;j<modes->rate_count;j++)if(modes->rates[j]==fps*1000U)return EEXIST;
		modes->rates[modes->rate_count++]=fps*1000U;
	}
	if(modes->update==DISPLAY_REFRESH_CUSTOM){
		int parent=of_subnode_offset(tree,panel->node,"qcom,dfps-timings"),child;
		if(parent<0)return parent==-FDT_ERR_NOTFOUND?0:EINVAL;
		fdt_for_each_subnode(child,tree,parent){
			of_node node=*panel;
			uint32_t fps,vfp,vbp,hfp;
			display_refresh_mode*base=NULL;
			display_timing timing;
			uint64_t htotal,vtotal,total,pixel;
			size_t at=modes->custom_count;
			node.node=child;
			if(at==DISPLAY_REFRESH_MAX_MODES)return E2BIG;
			CHKRET(refresh_u32(&node,"fps",false,&fps));
			if(!fps||fps>UINT32_MAX/1000U)return ERANGE;
			bool found=false;
			for(size_t j=0;j<modes->rate_count;j++)if(modes->rates[j]==fps*1000U){
				found=true;
				for(size_t k=0;k<modes->count;k++)if(modes->modes[k].refresh_millihz==fps*1000U){
					base=&modes->modes[k];
					break;
				}
				break;
			}
			if(!found)return EINVAL;
			if(!base)for(size_t k=0;k<modes->count;k++)
				if(modes->modes[k].timing.flags&DISPLAY_TIMING_PREFERRED){
					base=&modes->modes[k];
					break;
				}
			if(!base)return ENOTSUP;
			timing=base->timing;
			for(size_t j=0;j<at;j++)if(modes->custom[j].rate==fps*1000U)return EEXIST;
			CHKRET(refresh_u32(&node,"vfp",false,&vfp));
			CHKRET(refresh_u32(&node,"vbp",false,&vbp));
			CHKRET(refresh_u32(&node,"hfp",false,&hfp));
			CHKRET(refresh_sum(timing.hdisplay,hfp,timing.hsync_end-timing.hsync_start,
				timing.htotal-timing.hsync_end,&timing.hsync_start,&timing.hsync_end,&timing.htotal));
			CHKRET(refresh_sum(timing.vdisplay,vfp,timing.vsync_end-timing.vsync_start,
				vbp,&timing.vsync_start,&timing.vsync_end,&timing.vtotal));
			htotal=timing.htotal,vtotal=timing.vtotal;
			if(htotal>UINT32_MAX||vtotal>UINT32_MAX||!htotal||!vtotal)return ERANGE;
			uint32_t declared;
			int r=refresh_u32(&node,"htotal",false,&declared);
			if(r!=ENOENT&&(r||declared!=htotal))return r?:EINVAL;
			r=refresh_u32(&node,"vtotal",false,&declared);
			if(r!=ENOENT&&(r||declared!=vtotal))return r?:EINVAL;
			total=htotal*vtotal;
			if(total>UINT64_MAX/fps)return ERANGE;
			pixel=total*fps;
			if(pixel>UINT32_MAX*1000ULL||!((pixel+500U)/1000U))return ERANGE;
			uint32_t clock_khz=(uint32_t)((pixel+500U)/1000U);
			uint64_t actual=((uint64_t)clock_khz*1000000U+total/2U)/total;
			if(!actual||actual>UINT32_MAX||((actual+500U)/1000U)!=fps)return ERANGE;
			timing.clock_khz=clock_khz;
			if(timing_valid)CHKRET(timing_valid(&timing,private));
			modes->custom[at]=(typeof(*modes->custom)){.rate=fps*1000U,
				.vfront=vfp,.vback=vbp,.hfront=hfp,.timing=timing,
				.pixel_clock_hz=(uint64_t)clock_khz*1000U};
			modes->custom_count++;
		}
		if(child!=-FDT_ERR_NOTFOUND)return EINVAL;
	}
	return 0;
}

int display_refresh_parse(of_node*panel,display_refresh_modes*modes,
	int(*timing_valid)(const display_timing*timing,void*private),void*private){
	fdt tree;
	of_node node;
	const char*type;
	uint32_t flags=0,native=0;
	int parent,child,r;
	bool vendor;
	if(!panel||!modes||!(tree=of_node_get_fdt(panel)))return EINVAL;
	memzero(modes,sizeof(*modes));
	modes->link_count=1;
	node=*panel;
	parent=of_subnode_offset(tree,panel->node,"qcom,mdss-dsi-display-timings");
	vendor=parent>=0;
	if(vendor){
		const fdt32_t*links;
		int length;
		links=fdt_getprop(tree,panel->node,"qcom,dsi-ctrl-num",&length);
		if(links){
			if(length!=4&&length!=8)return EINVAL;
			modes->link_count=(uint32_t)length/4U;
			if(length==8&&links[0]==links[1])return EINVAL;
		}
		r=refresh_string(panel,"qcom,mdss-dsi-panel-type",&type);
		if(r!=ENOENT&&r)return r;
		if(!r&&!strcmp(type,"dsi_cmd_mode"))flags|=DISPLAY_REFRESH_COMMAND;
		if(fdt_getprop(tree,panel->node,"qcom,panel-cphy-mode",NULL))flags|=DISPLAY_REFRESH_CPHY;
	}else parent=of_subnode_offset(tree,panel->node,"display-timings");
	if(parent<0){
		child=of_subnode_offset(tree,panel->node,"panel-timing");
		if(child<0)return ENOENT;
		node.node=child;
		CHKRET(refresh_timing(&node,false,&modes->modes[0]));
		modes->count=1;
	}else{
		node.node=parent;
		r=refresh_u32(&node,"native-mode",false,&native);
		if(r!=ENOENT&&r)return r;
		fdt_for_each_subnode(child,tree,parent){
			display_refresh_mode*mode;
			if(modes->count==DISPLAY_REFRESH_MAX_MODES)return E2BIG;
			mode=&modes->modes[modes->count];
			node.node=child;
			CHKRET(refresh_timing(&node,vendor,mode));
			mode->flags=flags;
			if(fdt_getprop(tree,child,"qcom,compression-mode",NULL))mode->flags|=DISPLAY_REFRESH_DSC;
			mode->timing.id=(uint32_t)modes->count++;
			if(native&&fdt_get_phandle(tree,child)==native)mode->timing.flags|=DISPLAY_TIMING_PREFERRED;
		}
		if(child!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(!modes->count)return ENOENT;
		if(native){
			bool found=false;
			for(size_t i=0;i<modes->count;i++)if(modes->modes[i].timing.flags&DISPLAY_TIMING_PREFERRED)found=true;
			if(!found)return EINVAL;
		}
	}
	if(!native)modes->modes[0].timing.flags|=DISPLAY_TIMING_PREFERRED;
	if(vendor){
		CHKRET(refresh_rates(panel,modes,timing_valid,private));
		for(size_t i=0;i<modes->rate_count;i++){
			CHKRET(refresh_capability_add(modes,DISPLAY_REFRESH_DISCRETE,
				modes->rates[i],modes->rates[i],true,false));
		}
	}
	if(!modes->dynamic)for(size_t i=0;i<modes->count;i++){
		uint32_t rate=modes->modes[i].refresh_millihz;
		bool found=false;
		for(size_t j=0;j<modes->rate_count;j++)if(modes->rates[j]==rate)found=true;
		if(!found)CHKRET(refresh_discrete_add(modes,rate,false));
	}
	return 0;
}

int display_refresh_intersect(display_refresh_modes*modes,
	display_refresh_bounds sink,display_refresh_bounds controller,
	display_refresh_bounds link){
	display_refresh_bounds allowed={0};
	display_refresh_capability*continuous=NULL;
	if(!modes)return EINVAL;
	if(modes->capability_count>DISPLAY_REFRESH_MAX_CAPABILITIES||
		modes->rate_count>DISPLAY_REFRESH_MAX_MODES)return E2BIG;
	modes->sink_bounds=sink,modes->controller_bounds=controller,modes->link_bounds=link;
	modes->allowed_bounds=(display_refresh_bounds){0},modes->vrr_capable=false;
	for(size_t i=0;i<modes->capability_count;i++)modes->capabilities[i].allowed=false;
	if((sink.valid&&refresh_bounds_check(sink))||
		(controller.valid&&refresh_bounds_check(controller))||
		(link.valid&&refresh_bounds_check(link)))return ERANGE;
	for(size_t i=0;i<modes->capability_count;i++){
		display_refresh_capability*cap=&modes->capabilities[i];
		if(refresh_bounds_check(cap->bounds))return ERANGE;
		if(cap->kind==DISPLAY_REFRESH_CONTINUOUS){
			if(continuous)return EINVAL;
			continuous=cap;
		}else if(cap->kind!=DISPLAY_REFRESH_DISCRETE||
			cap->bounds.min_millihz!=cap->bounds.max_millihz)return EINVAL;
		if(cap->kind==DISPLAY_REFRESH_DISCRETE&&cap->validated&&cap->transition_supported){
			uint32_t rate=cap->bounds.min_millihz;
			cap->allowed=(!sink.valid||(rate>=sink.min_millihz&&rate<=sink.max_millihz))&&
				(!controller.valid||(rate>=controller.min_millihz&&rate<=controller.max_millihz))&&
				(!link.valid||(rate>=link.min_millihz&&rate<=link.max_millihz));
		}
	}
	if(!continuous||!continuous->validated||!continuous->transition_supported||
		!sink.valid||!controller.valid||!link.valid)return 0;
	allowed.min_millihz=MAX(continuous->bounds.min_millihz,MAX(sink.min_millihz,
		MAX(controller.min_millihz,link.min_millihz)));
	allowed.max_millihz=MIN(continuous->bounds.max_millihz,MIN(sink.max_millihz,
		MIN(controller.max_millihz,link.max_millihz)));
	if(allowed.min_millihz>allowed.max_millihz)return 0;
	allowed.valid=true;
	continuous->allowed=true;
	modes->allowed_bounds=allowed,modes->vrr_capable=true;
	return 0;
}

bool display_refresh_rate_supported(const display_refresh_modes*modes,uint32_t rate){
	if(!modes||!rate||modes->capability_count>DISPLAY_REFRESH_MAX_CAPABILITIES)return false;
	for(size_t i=0;i<modes->capability_count;i++){
		const display_refresh_capability*cap=&modes->capabilities[i];
		if(!cap->allowed||!cap->validated||!cap->transition_supported)continue;
		if(cap->kind==DISPLAY_REFRESH_DISCRETE&&rate==cap->bounds.min_millihz)return true;
		if(cap->kind==DISPLAY_REFRESH_CONTINUOUS&&modes->vrr_capable&&
			rate>=modes->allowed_bounds.min_millihz&&rate<=modes->allowed_bounds.max_millihz)return true;
	}
	return false;
}

static int refresh_complete_discrete(display_refresh_modes*modes,bool supported){
	if(modes->capability_count>DISPLAY_REFRESH_MAX_CAPABILITIES||
		modes->rate_count>DISPLAY_REFRESH_MAX_MODES||modes->count>DISPLAY_REFRESH_MAX_MODES||
		modes->custom_count>DISPLAY_REFRESH_MAX_MODES)return E2BIG;
	for(size_t i=0;i<modes->rate_count;i++){
		bool present=false;
		for(size_t j=0;j<modes->capability_count;j++)
			if(modes->capabilities[j].kind==DISPLAY_REFRESH_DISCRETE&&
				modes->capabilities[j].bounds.min_millihz==modes->rates[i])present=true;
		if(!present)CHKRET(refresh_capability_add(modes,DISPLAY_REFRESH_DISCRETE,
			modes->rates[i],modes->rates[i],true,supported));
	}
	return 0;
}

int display_refresh_get(device*dev,display_refresh_modes*modes){
	const display_driver*driver;
	display_device*display=display_from_device(dev);
	display_edid_snapshot snapshot;
	display_refresh_bounds sink={0},controller={0},link={0};
	int r;
	if(!display||!modes)return EINVAL;
	driver=(const display_driver*)dev->driver;
	if(driver->ops&&driver->ops->get_refresh_modes){
		r=driver->ops->get_refresh_modes(dev,modes);
		if(r!=ENOENT&&r!=ENOTSUP){
			if(r)return r;
			controller=modes->controller_bounds,link=modes->link_bounds;
			CHKRET(refresh_complete_discrete(modes,false));
			goto intersect;
		}
	}
	memzero(modes,sizeof(*modes));
	modes->link_count=1;
	for(size_t i=0;i<display->mode_count;i++){
		display_mode mode;
		display_refresh_mode*out;
		if(modes->count==DISPLAY_REFRESH_MAX_MODES)return E2BIG;
		CHKRET(display_mode_get(dev,i,&mode));
		if(mode.width>UINT32_MAX||mode.height>UINT32_MAX)return ERANGE;
		out=&modes->modes[modes->count++];
		out->timing=(display_timing){.id=mode.id,.hdisplay=(uint32_t)mode.width,.vdisplay=(uint32_t)mode.height};
		out->refresh_millihz=mode.refresh_millihz,out->source=DISPLAY_REFRESH_DRIVER;
		if(mode.refresh_millihz){
			bool found=false;
			for(size_t j=0;j<modes->rate_count;j++)if(modes->rates[j]==mode.refresh_millihz)found=true;
			if(!found)CHKRET(refresh_discrete_add(modes,mode.refresh_millihz,false));
		}
	}
intersect:
	sink=modes->sink_bounds;
	if(display->endpoint&&!display_endpoint_edid_get(display->endpoint,&snapshot)){
		if(snapshot.range.valid)sink=(display_refresh_bounds){
			.min_millihz=snapshot.range.min_millihz,
			.max_millihz=snapshot.range.max_millihz,.valid=true};
		display_edid_snapshot_put(&snapshot);
	}
	return display_refresh_intersect(modes,sink,controller,link);
}
