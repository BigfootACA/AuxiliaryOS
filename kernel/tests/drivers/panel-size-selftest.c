/*
 *
 * Copyright (C) 2026 AuxiliaryOS Developers
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Described panel sizes (docs/design/described-panel-size.md §6.1): the size
 * a panel's two readers report, from the live tree or a machine description.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/interaction/display/display-links.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"

#define BLOB 8192
#define WIDTH "qcom,mdss-pan-physical-width-dimension"
#define HEIGHT "qcom,mdss-pan-physical-height-dimension"
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static uint8_t desc[BLOB] __attribute__((aligned(8)));
static fdt live_handle=live;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int node(fdt t,const char*path){return fdt_path_offset(t,path);}
static int add(fdt t,const char*parent,const char*name){return fdt_add_subnode(t,node(t,parent),name);}
static of_node live_node(const char*path){return (of_node){.fdt=&live_handle,.node=node(live,path)};}

/* Two panels without a compatible, as downstream DSI panel nodes are. */
static void build_live(void){
	fdt_create_empty_tree(live,BLOB);
	fdt_setprop_string(live,0,"compatible","test,board");
	add(live,"/","soc");
	add(live,"/soc","mdss");
	add(live,"/soc/mdss","dsi-panel");
	add(live,"/soc/mdss","common-panel");
}

/* A description sizing each panel given a nonzero width. */
static int describe(uint32_t dsi_w,uint32_t dsi_h,uint32_t common_w,uint32_t common_h){
	fdt_create_empty_tree(desc,BLOB);
	fdt_setprop_string(desc,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
	fdt_setprop_string(desc,0,"model","fixture");
	fdt_setprop_string(desc,add(desc,"/","match-board"),"compatible","test,board");
	add(desc,"/","devices");
	const struct{const char*name,*path;uint32_t w,h;}rows[]={
		{"dsi","/soc/mdss/dsi-panel",dsi_w,dsi_h},
		{"common","/soc/mdss/common-panel",common_w,common_h},
	};
	for(size_t i=0;i<ARRAY_SIZE(rows);i++){
		if(!rows[i].w&&!rows[i].h)continue;
		int n=add(desc,"/devices",rows[i].name);
		fdt_setprop_string(desc,n,"match","match-board");
		char path[32];
		snprintf(path,sizeof(path),"/devices/%s",rows[i].name);
		fdt_setprop_string(desc,node(desc,path),"target-path",rows[i].path);
		fdt_setprop_u32(desc,node(desc,path),"width-mm",rows[i].w);
		fdt_setprop_u32(desc,node(desc,path),"height-mm",rows[i].h);
	}
	return machine_description_test_activate(desc,fdt_totalsize(desc),live);
}

static void set_live(const char*path,const char*key,uint32_t value){fdt_setprop_u32(live,node(live,path),key,value);}
static void clear_live(const char*path,const char*key){fdt_delprop(live,node(live,path),key);}

/* The downstream DSI reader, as connector registration calls it. */
static bool dsi_size(uint32_t w,uint32_t h){
	static qcom_dsi d;
	uint32_t width=0,height=0;
	memset(&d,0,sizeof(d));
	d.downstream_panel=live_node("/soc/mdss/dsi-panel");
	d.downstream_panel_valid=true;
	d.downstream_mode.hdisplay=1080,d.downstream_mode.vdisplay=1920;
	dsi_downstream_physical_size(&d,&width,&height);
	return width==w&&height==h;
}

static const display_panel_ops panel_ops;

/* The panel-common reader: registration fills an unset size. */
static bool common_size(uint32_t preset_w,uint32_t preset_h,uint32_t w,uint32_t h){
	static device dev;
	static display_panel panel;
	memset(&dev,0,sizeof(dev));
	memset(&panel,0,sizeof(panel));
	dev.of=live_node("/soc/mdss/common-panel");
	panel.dev=&dev,panel.ops=&panel_ops;
	panel.width_mm=preset_w,panel.height_mm=preset_h;
	if(display_panel_register(&panel))return false;
	bool ok=panel.width_mm==w&&panel.height_mm==h;
	return !display_panel_unregister(&panel)&&ok;
}

static void dsi_tests(void){
	check(!describe(86,152,0,0),"activate a description sizing the DSI panel");
	check(dsi_size(86,152),"a downstream panel without a live size takes the described one");
	set_live("/soc/mdss/dsi-panel",WIDTH,71);
	set_live("/soc/mdss/dsi-panel",HEIGHT,157);
	check(dsi_size(71,157),"a live downstream size wins over the description");
	set_live("/soc/mdss/dsi-panel",WIDTH,710);
	set_live("/soc/mdss/dsi-panel",HEIGHT,1570);
	check(dsi_size(71,157),"a live downstream size in tenths is still read as tenths");
	set_live("/soc/mdss/dsi-panel",WIDTH,0);
	check(dsi_size(0,0),"a live zero is the tree's statement: no size, the description not consulted");
	clear_live("/soc/mdss/dsi-panel",WIDTH);
	check(dsi_size(0,0),"a half-stated live size shadows the description");
	clear_live("/soc/mdss/dsi-panel",HEIGHT);
	set_live("/soc/mdss/dsi-panel","width-mm",60);
	check(dsi_size(0,0),"half a panel-common size on the node also shadows the description");
	set_live("/soc/mdss/dsi-panel","height-mm",100);
	check(dsi_size(60,100),"a whole live panel-common size reaches the DSI connector, before the description");
	fdt_setprop_u64(live,node(live,"/soc/mdss/dsi-panel"),"width-mm",((uint64_t)60<<32)|61);
	check(dsi_size(0,0),"a live panel-common width-mm two cells long is malformed: no size, not its first cell");
	clear_live("/soc/mdss/dsi-panel","width-mm");
	clear_live("/soc/mdss/dsi-panel","height-mm");
	describe(4001,152,0,0);
	check(dsi_size(0,0),"a described width over 4000 mm is refused");
	fdt_setprop_u32(desc,node(desc,"/devices/dsi"),"width-mm",0);
	machine_description_test_activate(desc,fdt_totalsize(desc),live);
	check(dsi_size(0,0),"a described width of 0 is refused");
	describe(4000,1,0,0);
	check(dsi_size(4000,1),"the range is inclusive");
	describe(600,1000,0,0);
	check(dsi_size(600,1000),"a described size is millimetres: the tenths rule is the live binding's only");
	machine_description_test_activate(NULL,0,NULL);
	check(dsi_size(0,0),"no description, no live size: no size");
}

static void common_tests(void){
	check(!describe(0,0,102,76),"activate a description sizing the panel-common panel");
	check(common_size(0,0,102,76),"a panel-common panel without a live size takes the described one");
	check(common_size(50,40,50,40),"a size the driver set is kept");
	set_live("/soc/mdss/common-panel","width-mm",90);
	set_live("/soc/mdss/common-panel","height-mm",70);
	check(common_size(0,0,90,70),"a live width-mm/height-mm wins over the description");
	fdt_setprop_u64(live,node(live,"/soc/mdss/common-panel"),"height-mm",((uint64_t)70<<32)|71);
	check(common_size(0,0,0,0),"a live panel-common height-mm two cells long is malformed: no size, not its first cell");
	clear_live("/soc/mdss/common-panel","height-mm");
	check(common_size(0,0,0,0),"a half-stated live panel-common size shadows the description");
	clear_live("/soc/mdss/common-panel","width-mm");
	machine_description_test_activate(NULL,0,NULL);
	check(common_size(0,0,0,0),"no description, no live size: no size");
}

static int run_tests(void){
	passed=failed=0;
	build_live();
	dsi_tests();
	common_tests();
	machine_description_test_activate(NULL,0,NULL);
	log_info("panel size self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(panel_size,"panel-size","described panel sizes through both panel readers",run_tests,SELFTEST_DEFAULT);
