/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<kernel/interaction/display/display-endpoint.h>

typedef struct refresh_fixture{
	fdt32_t storage[4096];
	fdt tree;
	of_node panel;
	display_refresh_modes modes;
	uint32_t max_clock_khz;
}refresh_fixture;

static int refresh_fixture_timing(refresh_fixture*f,bool vendor,const char*name,uint32_t fps,uint32_t phandle){
	fdt tree=f->tree;
	int parent=fdt_path_offset(tree,vendor?"/panel/qcom,mdss-dsi-display-timings":"/panel/display-timings");
	int node=fdt_add_subnode(tree,parent,name);
	if(node<0)return EIO;
#define SET(_key,_value) do{if(fdt_setprop_u32(tree,node,_key,_value))return EIO;}while(0)
#define TIMING(_standard,_vendor,_value) SET(vendor?_vendor:_standard,_value)
	SET("phandle",phandle);
	TIMING("hactive","qcom,mdss-dsi-panel-width",640);
	TIMING("vactive","qcom,mdss-dsi-panel-height",480);
	TIMING("hfront-porch","qcom,mdss-dsi-h-front-porch",16);
	TIMING("hback-porch","qcom,mdss-dsi-h-back-porch",48);
	TIMING("hsync-len","qcom,mdss-dsi-h-pulse-width",96);
	TIMING("vfront-porch","qcom,mdss-dsi-v-front-porch",10);
	TIMING("vback-porch","qcom,mdss-dsi-v-back-porch",33);
	TIMING("vsync-len","qcom,mdss-dsi-v-pulse-width",2);
	SET(vendor?"qcom,mdss-dsi-panel-framerate":"clock-frequency",vendor?fps:800U*525U*fps);
#undef TIMING
#undef SET
	return 0;
}

static int refresh_fixture_init(refresh_fixture*f,bool vendor){
	int panel,parent,r;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EIO;
	panel=fdt_add_subnode(f->tree,0,"panel");
	if(panel<0)return EIO;
	if(vendor&&fdt_setprop_string(f->tree,panel,"qcom,mdss-dsi-panel-type","dsi_cmd_mode"))return EIO;
	parent=fdt_add_subnode(f->tree,panel,vendor?"qcom,mdss-dsi-display-timings":"display-timings");
	if(parent<0)return EIO;
	if((r=refresh_fixture_timing(f,vendor,"timing@0",60,1))!=0||
		(r=refresh_fixture_timing(f,vendor,"timing@1",120,2))!=0||
		(r=refresh_fixture_timing(f,vendor,"timing@2",144,3))!=0)return r;
	f->panel=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/panel")};
	return 0;
}

static int refresh_fixture_valid(const display_timing*timing,void*private){
	refresh_fixture*f=private;
	return f->max_clock_khz&&timing->clock_khz>f->max_clock_khz?ERANGE:0;
}

static int refresh_fixture_parse(refresh_fixture*f){
	f->panel.node=fdt_path_offset(f->tree,"/panel");
	return display_refresh_parse(&f->panel,&f->modes,refresh_fixture_valid,f);
}

static display_refresh_mode*refresh_fixture_mode(refresh_fixture*f,uint32_t rate){
	for(size_t i=0;i<f->modes.count;i++)if(f->modes.modes[i].refresh_millihz==rate)return &f->modes.modes[i];
	return NULL;
}

static void refresh_capability_test(display_refresh_modes*modes){
	display_refresh_bounds sink={40000,165000,true},controller={48000,144000,true};
	display_refresh_bounds link={60000,120000,true};
	memzero(modes,sizeof(*modes));
	modes->capability_count=1;
	modes->capabilities[0]=(display_refresh_capability){.kind=DISPLAY_REFRESH_CONTINUOUS,
		.bounds={30000,144000,true},.validated=true,.transition_supported=true};
	check(!display_refresh_intersect(modes,sink,controller,link)&&modes->vrr_capable&&
		modes->allowed_bounds.min_millihz==60000&&modes->allowed_bounds.max_millihz==120000,
		"VRR intersects sink controller link and validated backend bounds");
	check(display_refresh_rate_supported(modes,60000)&&display_refresh_rate_supported(modes,120000)&&
		!display_refresh_rate_supported(modes,59999)&&!display_refresh_rate_supported(modes,120001)&&
		!display_refresh_rate_supported(modes,0),"continuous range includes both endpoints only within limits");
	size_t count=modes->capability_count;
	check(!display_refresh_intersect(modes,sink,controller,link)&&modes->capability_count==count,
		"repeated intersection does not append duplicate capabilities");
	link=(display_refresh_bounds){40000,48000,true};
	check(!display_refresh_intersect(modes,sink,controller,link)&&modes->vrr_capable&&
		modes->capabilities[0].allowed&&modes->allowed_bounds.min_millihz==48000&&
		modes->allowed_bounds.max_millihz==48000&&display_refresh_rate_supported(modes,48000)&&
		!display_refresh_rate_supported(modes,47999)&&!display_refresh_rate_supported(modes,48001),
		"inclusive VRR intersection preserves its single supported rate");
	link=(display_refresh_bounds){60000,120000,true};
	modes->capabilities[0].transition_supported=false;
	check(!display_refresh_intersect(modes,sink,controller,link)&&!modes->vrr_capable&&
		!display_refresh_rate_supported(modes,60000),"unsupported transition never becomes VRR capable");
	modes->capabilities[0].transition_supported=true;
	link.valid=false;
	check(!display_refresh_intersect(modes,sink,controller,link)&&!modes->vrr_capable,
		"unknown link bounds do not authorize continuous refresh");
	link=(display_refresh_bounds){170000,180000,true};
	check(!display_refresh_intersect(modes,sink,controller,link)&&!modes->vrr_capable,
		"disjoint limits disable VRR");
	link=(display_refresh_bounds){0,120000,true};
	check(display_refresh_intersect(modes,sink,controller,link)==ERANGE&&!modes->vrr_capable,
		"zero range endpoint is invalid");
	link=(display_refresh_bounds){UINT32_MAX,1,true};
	check(display_refresh_intersect(modes,sink,controller,link)==ERANGE,
		"wrapped range endpoints are rejected");
	link=(display_refresh_bounds){1,UINT32_MAX,true};
	sink=controller=link;
	check(!display_refresh_intersect(modes,sink,controller,link)&&
		modes->allowed_bounds.max_millihz==144000,"large bounds intersect without arithmetic overflow");
	modes->capabilities[0]=(display_refresh_capability){.kind=DISPLAY_REFRESH_DISCRETE,
		.bounds={60000,60000,true},.validated=true,.transition_supported=true};
	check(!display_refresh_intersect(modes,sink,controller,link)&&!modes->vrr_capable&&
		display_refresh_rate_supported(modes,60000)&&!display_refresh_rate_supported(modes,60001),
		"discrete DFPS never implies an intermediate continuous rate");
	link=(display_refresh_bounds){120000,144000,true};
	check(!display_refresh_intersect(modes,sink,controller,link)&&
		!display_refresh_rate_supported(modes,60000),"discrete transitions obey link bounds too");
}

void test_display_refresh_modes(void){
	refresh_fixture*f=zalloc(sizeof(*f));
	display_refresh_mode*mode;
	int parent,node;
	static const uint8_t command[]={0x39,1,0,0,0,0,2,0xb2,0x40};
	fdt32_t rates[]={cpu_to_fdt32(60),cpu_to_fdt32(120),cpu_to_fdt32(144)};
	fdt32_t range[]={cpu_to_fdt32(20000000),cpu_to_fdt32(25200000),cpu_to_fdt32(30000000)};
	check(f!=NULL,"refresh fixture allocation");
	if(!f)return;
	check(!refresh_fixture_init(f,true)&&!refresh_fixture_parse(f)&&f->modes.count==3&&
		f->modes.rate_count==3&&!f->modes.dynamic,"vendor timings enumerate without authorizing switching");
	mode=refresh_fixture_mode(f,120000);
	check(mode&&mode->source==DISPLAY_REFRESH_DT&&mode->pixel_clock_hz==50400000&&
		(mode->flags&DISPLAY_REFRESH_COMMAND),"vendor geometry and command mode normalize");
	parent=fdt_path_offset(f->tree,"/panel");
	check(!fdt_setprop(f->tree,parent,"qcom,mdss-dsi-pan-enable-dynamic-fps",NULL,0)&&
		!fdt_setprop_string(f->tree,parent,"qcom,mdss-dsi-pan-fps-update","dfps_custom"),"custom DFPS fixture");
	parent=fdt_path_offset(f->tree,"/panel");
	check(!fdt_setprop(f->tree,parent,"qcom,dsi-supported-dfps-list",rates,sizeof(rates))&&
		!refresh_fixture_parse(f)&&f->modes.update==DISPLAY_REFRESH_CUSTOM&&f->modes.dynamic,
		"custom DFPS is distinct from supported VFP switching");
	parent=fdt_path_offset(f->tree,"/panel");
	node=fdt_add_subnode(f->tree,parent,"qcom,dfps-timings");
	if(node>=0)node=fdt_add_subnode(f->tree,node,"dtiming@0");
	check(node>=0&&!fdt_setprop_u32(f->tree,node,"fps",120)&&
		!fdt_setprop_u32(f->tree,node,"vfp",26)&&!fdt_setprop_u32(f->tree,node,"vbp",330)&&
		!fdt_setprop_u32(f->tree,node,"hfp",138)&&!refresh_fixture_parse(f)&&
		f->modes.custom_count==1&&f->modes.custom[0].rate==120000&&
		f->modes.custom[0].vback==330,"custom porch tuples are retained without enabling transitions");
	check(f->modes.custom[0].timing.htotal==922&&f->modes.custom[0].timing.vtotal==838&&
		f->modes.custom[0].timing.hsync_end==874&&f->modes.custom[0].timing.vsync_end==508&&
		f->modes.custom[0].pixel_clock_hz==92716000,
		"custom timing includes active sync and porches with rounded pixel clock");
	f->max_clock_khz=90000;
	check(refresh_fixture_parse(f)==ERANGE&&!f->modes.custom_count,
		"hardware pixel clock bound is checked before publishing a custom tuple");
	f->max_clock_khz=0;
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"htotal",800)&&refresh_fixture_parse(f)==EINVAL&&
		!f->modes.custom_count,"custom horizontal total must equal active sync and both porches");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"htotal",922)&&!fdt_setprop_u32(f->tree,node,"vtotal",525)&&
		refresh_fixture_parse(f)==EINVAL&&!f->modes.custom_count,"custom vertical total includes sync and both porches");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"vtotal",838)&&!fdt_setprop_u32(f->tree,node,"vfp",UINT32_MAX)&&
		refresh_fixture_parse(f)==ERANGE&&!f->modes.custom_count,"custom porch overflow is rejected before publication");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"vfp",26)&&!fdt_setprop_u32(f->tree,node,"fps",0)&&
		refresh_fixture_parse(f)==ERANGE&&!f->modes.custom_count,"zero custom refresh is rejected");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"fps",UINT32_MAX)&&refresh_fixture_parse(f)==ERANGE&&
		!f->modes.custom_count,"custom refresh conversion overflow is rejected");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"fps",120)&&!refresh_fixture_parse(f),"restore validated custom tuple");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_delprop(f->tree,node,"htotal")&&!fdt_delprop(f->tree,node,"vtotal")&&
		!fdt_setprop_u32(f->tree,node,"vfp",1000000000)&&refresh_fixture_parse(f)==ERANGE&&
		!f->modes.custom_count,"custom pixel clock arithmetic rejects hardware representation overflow");
	node=fdt_path_offset(f->tree,"/panel/qcom,dfps-timings/dtiming@0");
	check(!fdt_setprop_u32(f->tree,node,"vfp",26)&&!refresh_fixture_parse(f),"restore custom porch after overflow");
	parent=fdt_path_offset(f->tree,"/panel");
	rates[1]=rates[0];
	check(!fdt_setprop(f->tree,parent,"qcom,dsi-supported-dfps-list",rates,sizeof(rates))&&
		refresh_fixture_parse(f)==EEXIST,"duplicate DFPS rates are rejected");
	parent=fdt_path_offset(f->tree,"/panel");
	rates[1]=cpu_to_fdt32(120);
	check(!fdt_setprop(f->tree,parent,"qcom,dsi-supported-dfps-list",rates,sizeof(rates)),"restore DFPS list");
	parent=fdt_path_offset(f->tree,"/panel");
	check(!fdt_setprop_string(f->tree,parent,"qcom,mdss-dsi-pan-fps-update","dfps_future")&&
		!refresh_fixture_parse(f)&&f->modes.update==DISPLAY_REFRESH_UNKNOWN,"unknown DFPS stays unknown");
	check(f->modes.capability_count==3&&!f->modes.capabilities[0].transition_supported&&
		!display_refresh_rate_supported(&f->modes,120000),"unknown DFPS metadata cannot authorize switching");
	node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@0");
	check(!fdt_setprop(f->tree,node,"qcom,mdss-dsi-timing-switch-command",command,sizeof(command))&&
		!refresh_fixture_parse(f)&&(mode=refresh_fixture_mode(f,60000))&&
		mode->command.length==sizeof(command)&&mode->command.low_power,"bounded timing command view survives parsing");
	node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@0");
	check(!fdt_setprop(f->tree,node,"qcom,mdss-dsi-timing-switch-command",command,sizeof(command)-1U)&&
		refresh_fixture_parse(f)==EINVAL,"truncated command payload is rejected");
	{
		/* Downstream panels set message flags in byte 3, e.g. 0x40. */
		static const uint8_t flagged[]={0x39,0,0,0x40,0,0,2,0xff,0x10,0x39,1,0,0,0,0,2,0xb2,0x91};
		node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(!fdt_setprop(f->tree,node,"qcom,mdss-dsi-timing-switch-command",command,sizeof(command)),
			"restore the timing command");
		node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(!fdt_setprop(f->tree,node,"qcom,mdss-dsi-timing-switch-video-command",
			flagged,sizeof(flagged))&&!refresh_fixture_parse(f)&&
			(mode=refresh_fixture_mode(f,60000))&&mode->video_command.length==sizeof(flagged),
			"command message flags do not reject a timing");
		node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(!fdt_delprop(f->tree,node,"qcom,mdss-dsi-timing-switch-video-command"),
			"drop the flagged command");
	}
	check(!refresh_fixture_init(f,true),"reset vendor fixture");
	node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@1");
	check(!fdt_setprop_u32(f->tree,node,"qcom,mdss-dsi-panel-framerate",0)&&
		refresh_fixture_parse(f)==ERANGE,"zero refresh is rejected");
	check(!refresh_fixture_init(f,true),"reset overflow fixture");
	node=fdt_path_offset(f->tree,"/panel/qcom,mdss-dsi-display-timings/timing@1");
	check(!fdt_setprop_u32(f->tree,node,"qcom,mdss-dsi-panel-width",UINT32_MAX)&&
		refresh_fixture_parse(f)==ERANGE,"raster total overflow is rejected");
	check(!refresh_fixture_init(f,false)&&!refresh_fixture_parse(f)&&f->modes.count==3,
		"mainline timing list enumerates the same rates");
	mode=refresh_fixture_mode(f,120000);
	check(mode&&mode->pixel_clock_hz==50400000&&mode->timing.htotal==800&&mode->timing.vtotal==525,
		"mainline and vendor arithmetic agree");
	parent=fdt_path_offset(f->tree,"/panel/display-timings");
	check(!fdt_setprop_u32(f->tree,parent,"native-mode",2)&&!refresh_fixture_parse(f)&&
		(mode=refresh_fixture_mode(f,120000))&&(mode->timing.flags&DISPLAY_TIMING_PREFERRED),
		"native-mode chooses preference independently of child order");
	parent=fdt_path_offset(f->tree,"/panel/display-timings");
	check(!fdt_setprop_u32(f->tree,parent,"native-mode",99)&&refresh_fixture_parse(f)==EINVAL,
		"foreign native-mode phandle is rejected");
	check(!refresh_fixture_init(f,false),"reset range fixture");
	node=fdt_path_offset(f->tree,"/panel/display-timings/timing@0");
	check(!fdt_setprop(f->tree,node,"clock-frequency",range,sizeof(range))&&!refresh_fixture_parse(f)&&
		refresh_fixture_mode(f,60000),"standard ranges choose the typical value");
	node=fdt_path_offset(f->tree,"/panel/display-timings/timing@0");
	check(!fdt_setprop(f->tree,node,"clock-frequency",range,sizeof(range)-1U)&&
		refresh_fixture_parse(f)==EINVAL,"partial timing cells are rejected");
	parent=fdt_path_offset(f->tree,"/panel");
	check(!fdt_del_node(f->tree,fdt_subnode_offset(f->tree,parent,"display-timings"))&&
		refresh_fixture_parse(f)==ENOENT,"missing DT timings do not invent driver modes");
	check(!refresh_fixture_init(f,false),"reset single timing fixture");
	parent=fdt_path_offset(f->tree,"/panel/display-timings");
	node=fdt_subnode_offset(f->tree,parent,"timing@1");
	check(node>=0&&!fdt_del_node(f->tree,node),"remove second timing");
	parent=fdt_path_offset(f->tree,"/panel/display-timings");
	node=fdt_subnode_offset(f->tree,parent,"timing@2");
	check(node>=0&&!fdt_del_node(f->tree,node)&&!refresh_fixture_parse(f)&&f->modes.count==1&&
		f->modes.rate_count==1&&!f->modes.dynamic,"single-mode panel retains a fixed rate");
	refresh_capability_test(&f->modes);
	free(f);
}

static int display_refresh_inventory_selftest(void){
	display_record*records;
	display_refresh_modes*modes;
	size_t written=0,total=0,checked=0;
	int r=display_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return r;
	if(!total)return ENODEV;
	records=calloc(total,sizeof(*records)),modes=malloc(sizeof(*modes));
	if(!records||!modes){free(records);free(modes);return ENOMEM;}
	r=display_inventory_snapshot(records,total,&written,&total);
	for(size_t i=0;!r&&i<written;i++){
		display_endpoint*endpoint=display_endpoint_get_by_id(records[i].id);
		display_access access;
		if(!endpoint){r=ENODEV;break;}
		r=display_endpoint_access_begin(endpoint,&access);
		if(!r){
			r=display_refresh_get(access.device,modes);
			if(!r){
				log_debug("refresh inventory: output=%llu modes=%zu rates=%zu links=%u update=%u",
					(unsigned long long)records[i].id,modes->count,modes->rate_count,
					modes->link_count,(unsigned)modes->update);
				for(size_t j=0;j<modes->count;j++)log_debug(
					"refresh timing: id=%u %ux%u rate=%u source=%u flags=%u",
					modes->modes[j].timing.id,modes->modes[j].timing.hdisplay,
					modes->modes[j].timing.vdisplay,modes->modes[j].refresh_millihz,
					(unsigned)modes->modes[j].source,modes->modes[j].flags);
				checked++;
			}
			display_endpoint_access_end(&access);
		}
		display_endpoint_put(endpoint);
	}
	log_info("display refresh inventory self test: %zu passed, %u failed",checked,r?1U:0U);
	free(records),free(modes);
	return r;
}

REGISTER_DRIVER_SELFTEST(display_refresh_inventory,"display-refresh",
	"Display refresh inventory",display_refresh_inventory_selftest,SELFTEST_ALLOW_ENODEV);
