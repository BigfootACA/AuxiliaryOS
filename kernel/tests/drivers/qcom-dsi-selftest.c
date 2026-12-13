/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include"../../drivers/interaction/display/qcom/panels.h"
#include"../../drivers/interaction/display/qcom/panel-dsc.h"
#include<kernel/tests/selftest.h>
#include<kernel/power/regulator.h>
#include<kernel/power/qcom-supply-entries.h>
#include<kernel/connections/pinctrl.h>
#include<libfdt.h>
#include<stdio.h>

struct qcom_dsi_follower_fixture {
	unsigned int starts, stops;
	int start_error;
};

static int qcom_dsi_follower_start(display_panel_follower *follower)
{
	struct qcom_dsi_follower_fixture *fixture = follower->private;

	fixture->starts++;
	return fixture->start_error;
}

static int qcom_dsi_follower_stop(display_panel_follower *follower)
{
	struct qcom_dsi_follower_fixture *fixture = follower->private;

	fixture->stops++;
	return 0;
}

static const display_panel_follower_ops qcom_dsi_follower_ops = {
	.panel_prepared = qcom_dsi_follower_start,
	.panel_unpreparing = qcom_dsi_follower_stop,
};

typedef struct qcom_dsi_test_transfer{
	unsigned count;
	uint8_t channel[16];
	uint8_t type[16];
	size_t length[16];
	uint32_t flags[16];
	uint8_t first[16];
	uint8_t second[16];
	uint8_t third[16];
}qcom_dsi_test_transfer;

static int qcom_dsi_capture_transfer(
	display_mipi_dsi_host*host,uint8_t channel,uint8_t type,
	const void*tx,size_t tx_len,void*rx,size_t rx_len,uint32_t flags
){
	qcom_dsi_test_transfer*state=host?host->private:NULL;
	const uint8_t*payload=tx;
	unsigned index;
	(void)rx;
	if (unlikely(!state || state->count >= ARRAY_SIZE(state->type) ||
		     (!tx && tx_len) || rx_len || tx_len > INT_MAX))
		return -EINVAL;
	index=state->count++;
	state->channel[index]=channel;
	state->type[index]=type;
	state->length[index]=tx_len;
	state->flags[index]=flags;
	state->first[index]=tx_len?payload[0]:0;
	state->second[index]=tx_len>1U?payload[1]:0;
	state->third[index]=tx_len>2U?payload[2]:0;
	return (int)tx_len;
}

static const display_mipi_dsi_host_ops qcom_dsi_test_host_ops={
	.transfer_flags=qcom_dsi_capture_transfer,
};

static int qcom_dsi_add_timing(fdt tree,int panel){
	static const uint8_t on_commands[]={
		0x15,0x01,0x00,0x00,0x00,0x00,0x02,0x11,0x00,
		0x05,0x01,0x00,0x00,0x0a,0x00,0x01,0x29,
	};
	static const uint8_t off_commands[]={
		0x05,0x01,0x00,0x00,0x14,0x00,0x02,0x28,0x00,
		0x05,0x01,0x00,0x00,0x14,0x00,0x02,0x10,0x00,
	};
	const fdt32_t topology[]={
		cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(1),
		cpu_to_fdt32(2),cpu_to_fdt32(2),cpu_to_fdt32(1),
	};
	int timings=fdt_add_subnode(tree,panel,"qcom,mdss-dsi-display-timings");
	int timing;
	if(timings<0)return timings;
	if((timing=fdt_add_subnode(tree,timings,"timing@0"))<0)return timing;
	#define SET(_name,_value) do{if(fdt_setprop_u32(tree,timing,_name,_value)<0)return EIO;}while(0)
	SET("qcom,mdss-dsi-panel-width",1440);
	SET("qcom,mdss-dsi-panel-height",2560);
	SET("qcom,mdss-dsi-h-front-porch",100);
	SET("qcom,mdss-dsi-h-back-porch",32);
	SET("qcom,mdss-dsi-h-pulse-width",16);
	SET("qcom,mdss-dsi-v-front-porch",10);
	SET("qcom,mdss-dsi-v-back-porch",8);
	SET("qcom,mdss-dsi-v-pulse-width",2);
	SET("qcom,mdss-dsi-panel-framerate",60);
	SET("qcom,mdss-dsc-slice-width",720);
	SET("qcom,mdss-dsc-slice-height",16);
	SET("qcom,mdss-dsc-slice-per-pkt",2);
	SET("qcom,mdss-dsc-bit-per-component",8);
	SET("qcom,mdss-dsc-bit-per-pixel",8);
	#undef SET
	if(
		fdt_setprop_string(tree,timing,"qcom,compression-mode","dsc")<0||
		fdt_setprop(tree,timing,"qcom,mdss-dsc-block-prediction-enable",NULL,0)<0||
		fdt_setprop(tree,timing,"qcom,display-topology",topology,sizeof(topology))<0||
		fdt_setprop_u32(tree,timing,"qcom,default-topology-index",1)<0||
		fdt_setprop(tree,timing,"qcom,mdss-dsi-on-command",on_commands,sizeof(on_commands))<0||
		fdt_setprop_string(tree,timing,"qcom,mdss-dsi-on-command-state","dsi_hs_mode")<0||
		fdt_setprop(tree,timing,"qcom,mdss-dsi-off-command",off_commands,sizeof(off_commands))<0||
		fdt_setprop_string(tree,timing,"qcom,mdss-dsi-off-command-state","dsi_hs_mode")<0
	)return EIO;
	return 0;
}

static int qcom_dsi_add_supply_config(fdt tree){
	const fdt32_t supply_ref=cpu_to_fdt32(0x103);
	int root=fdt_path_offset(tree,"/soc");
	int supply;
	int entry;
	int panel;
	if(root<0)return root;
	if((supply=fdt_add_subnode(tree,root,"dsi_panel_pwr_supply"))<0)return supply;
	if(fdt_setprop_u32(tree,supply,"phandle",0x103)<0)return EIO;
	if((entry=fdt_add_subnode(tree,supply,"qcom,panel-supply-entry@2"))<0)return entry;
	if(
		fdt_setprop_string(tree,entry,"qcom,supply-name","ibb")<0||
		fdt_setprop_u32(tree,entry,"qcom,supply-min-voltage",4600000)<0||
		fdt_setprop_u32(tree,entry,"qcom,supply-max-voltage",6000000)<0||
		fdt_setprop_u32(tree,entry,"qcom,supply-enable-load",100000)<0||
		fdt_setprop_u32(tree,entry,"qcom,supply-disable-load",100)<0||
		fdt_setprop_u32(tree,entry,"qcom,supply-post-on-sleep",20)<0
	)return EIO;
	panel=fdt_path_offset(tree,"/soc/panel");
	if(
		panel<0||
		fdt_setprop(tree,panel,"qcom,panel-supply-entries",&supply_ref,sizeof(supply_ref))<0
	)return EIO;
	return 0;
}

static int qcom_dsi_build_downstream_tree(fdt tree,size_t size,int*controller){
	fdt32_t controller_ref=cpu_to_fdt32(0x100);
	fdt32_t phy_ref=cpu_to_fdt32(0x101);
	fdt32_t panel_ref=cpu_to_fdt32(0x102);
	fdt32_t visible_circle[]={
		cpu_to_fdt32(720),cpu_to_fdt32(1280),cpu_to_fdt32(120),
	};
	fdt32_t rounded_corners[]={
		cpu_to_fdt32(24),cpu_to_fdt32(24),cpu_to_fdt32(24),cpu_to_fdt32(24),
	};
	const fdt32_t reset_sequence[]={
		cpu_to_fdt32(1),cpu_to_fdt32(10),
		cpu_to_fdt32(0),cpu_to_fdt32(10),
		cpu_to_fdt32(1),cpu_to_fdt32(10),
	};
	int root,soc,phy,panel,display,node,r;
	if((r=fdt_create_empty_tree(tree,(int)size))<0)return r;
	root=fdt_path_offset(tree,"/");
	if((soc=fdt_add_subnode(tree,root,"soc"))<0)return soc;
	if((display=fdt_add_subnode(tree,soc,"qcom,dsi-display@6"))<0)return display;
	if((panel=fdt_add_subnode(tree,soc,"panel"))<0)return panel;
	if((phy=fdt_add_subnode(tree,soc,"qcom,mdss_dsi_phy0@ae96400"))<0)return phy;
	if((*controller=fdt_add_subnode(tree,soc,"qcom,mdss_dsi_ctrl1@ae96000"))<0)return *controller;
	panel=fdt_path_offset(tree,"/soc/panel");
	if(panel<0)return panel;
	if((r=qcom_dsi_add_timing(tree,panel))!=0)return r;
	*controller=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
	if(
		fdt_setprop_string(tree,*controller,"compatible","qcom,dsi-ctrl-hw-v2.2")<0||
		fdt_setprop_u32(tree,*controller,"phandle",0x100)<0||
		fdt_setprop_u32(tree,*controller,"cell-index",1)<0
	)return EIO;
	phy=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_phy0@ae96400");
	if(
		phy<0||
		fdt_setprop_string(tree,phy,"compatible","qcom,dsi-phy-v3.0")<0||
		fdt_setprop_u32(tree,phy,"phandle",0x101)<0
	)return EIO;
	panel=fdt_path_offset(tree,"/soc/panel");
	if(
		panel<0||
		fdt_setprop_u32(tree,panel,"phandle",0x102)<0||
		fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-name","nt35597 cmd mode dsi truly panel with DSC")<0||
		fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-type","dsi_cmd_mode")<0||
		fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bpp",24)<0||
		fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-virtual-channel-id",0)<0||
		fdt_setprop(tree,panel,"auxiliaryos,visible-circle",visible_circle,sizeof(visible_circle))<0||
		fdt_setprop(tree,panel,"rounded-corners",rounded_corners,sizeof(rounded_corners))<0||
		fdt_setprop(tree,panel,"qcom,mdss-dsi-reset-sequence",reset_sequence,sizeof(reset_sequence))<0||
		fdt_setprop_string(tree,panel,"qcom,mdss-dsi-mode-sel-gpio-state","single_port")<0
	)return EIO;
	display=fdt_path_offset(tree,"/soc/qcom,dsi-display@6");
	if(
		display<0||
		fdt_setprop_string(tree,display,"compatible","qcom,dsi-display")<0||
		fdt_setprop(tree,display,"qcom,dsi-ctrl",&controller_ref,sizeof(controller_ref))<0||
		fdt_setprop(tree,display,"qcom,dsi-phy",&phy_ref,sizeof(phy_ref))<0||
		fdt_setprop(tree,display,"qcom,dsi-panel",&panel_ref,sizeof(panel_ref))<0||
		fdt_setprop(tree,display,"qcom,dsi-display-active",NULL,0)<0
	)return EIO;
	if((r=qcom_dsi_add_supply_config(tree))!=0)return r;
	if((node=fdt_add_subnode(tree,soc,"follower"))<0||
	   fdt_setprop(tree,node,"panel",&panel_ref,sizeof(panel_ref))<0)return EIO;
	*controller=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
	return *controller<0?*controller:0;
}

static int qcom_dsi_build_cphy_tree(fdt tree,size_t size,int*controller){
	const fdt32_t controllers[]={cpu_to_fdt32(0x100),cpu_to_fdt32(0x105)};
	const fdt32_t phys[]={cpu_to_fdt32(0x101),cpu_to_fdt32(0x106)};
	const fdt32_t topology[]={cpu_to_fdt32(2),cpu_to_fdt32(2),cpu_to_fdt32(2)};
	int soc,node,timing,r;
	if((r=qcom_dsi_build_downstream_tree(tree,size,controller))!=0)return r;
	soc=fdt_path_offset(tree,"/soc");
	node=fdt_add_subnode(tree,soc,"controller-peer");
	if(node<0||
	   fdt_setprop_string(tree,node,"compatible","qcom,dsi-ctrl-hw-v2.2")<0||
	   fdt_setprop_u32(tree,node,"phandle",0x105)<0||
	   fdt_setprop_u32(tree,node,"cell-index",0)<0)
		return EIO;
	if((node=fdt_add_subnode(tree,soc,"phy-peer"))<0||fdt_setprop_u32(tree,node,"phandle",0x106)<0)return EIO;
	node=fdt_path_offset(tree,"/soc/qcom,dsi-display@6");
	if(fdt_setprop(tree,node,"qcom,dsi-ctrl",controllers,sizeof(controllers))<0||
	   fdt_setprop(tree,node,"qcom,dsi-phy",phys,sizeof(phys))<0)return EIO;
	node=fdt_path_offset(tree,"/soc/panel");
	if(fdt_setprop(tree,node,"qcom,panel-cphy-mode",NULL,0)<0||
	   fdt_setprop(tree,node,"qcom,mdss-dsi-lane-0-state",NULL,0)<0||
	   fdt_setprop(tree,node,"qcom,mdss-dsi-lane-1-state",NULL,0)<0||
	   fdt_setprop(tree,node,"qcom,mdss-dsi-lane-2-state",NULL,0)<0||
	   fdt_setprop_u32(tree,node,"qcom,mdss-dsi-bpp",30)<0||
	   fdt_setprop_string(tree,node,"qcom,mdss-dsi-panel-type","dsi_video_mode")<0)return EIO;
	timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
	#define SET(_name,_value) do{if(fdt_setprop_u32(tree,timing,_name,_value)<0)return EIO;}while(0)
	SET("qcom,mdss-dsi-panel-width",952);
	SET("qcom,mdss-dsi-panel-height",3040);
	SET("qcom,mdss-dsi-h-front-porch",138);
	SET("qcom,mdss-dsi-h-back-porch",16);
	SET("qcom,mdss-dsi-h-pulse-width",16);
	SET("qcom,mdss-dsi-v-front-porch",26);
	SET("qcom,mdss-dsi-v-back-porch",330);
	SET("qcom,mdss-dsi-v-pulse-width",4);
	SET("qcom,mdss-dsi-panel-framerate",120);
	SET("qcom,mdss-dsc-version",0x12);
	SET("qcom,mdss-dsc-slice-width",476);
	SET("qcom,mdss-dsc-slice-height",20);
	SET("qcom,mdss-dsc-bit-per-component",10);
	SET("qcom,default-topology-index",0);
	#undef SET
	if(fdt_setprop(tree,timing,"qcom,display-topology",topology,sizeof(topology))<0)return EIO;
	*controller=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
	return *controller<0?*controller:0;
}

static int qcom_dsi_supply_test(unsigned count,uint32_t voltage,int expected,const char*extra){
	static const qcom_dsi_variant variant={.force_6g=true,.downstream=true};
	static const regulator_ops ops={0};
	struct supply_fixture{
		uint32_t storage[2048],registers[256];
		device consumer,provider;
		qcom_dsi host;
		fdt tree;
	}*f=zalloc(sizeof(*f));
	regulator_desc desc={.name="dsi-supply-test",.ops=&ops,.n_voltages=count,.fixed_uV=voltage};
	regulator_config config={0};
	regulator_dev*rail=NULL;
	int node,controller,r,cleanup;
	if(!f)return ENOMEM;
	f->tree=f->storage;
	if((r=qcom_dsi_build_downstream_tree(f->tree,sizeof(f->storage),&controller))!=0)goto out;
	node=fdt_path_offset(f->tree,"/soc");
	if((node=fdt_add_subnode(f->tree,node,"rail"))<0||
	   fdt_setprop_u32(f->tree,node,"phandle",0x104)||
	   (node=fdt_path_offset(f->tree,"/soc/qcom,dsi-display@6"))<0||
	   fdt_setprop_u32(f->tree,node,"ibb-supply",0x104)||
	   (extra&&fdt_setprop_u32(f->tree,node,extra,0x104))||
	   /* a panel that lists no supplies of its own */
	   (extra&&fdt_delprop(f->tree,fdt_path_offset(f->tree,"/soc/panel"),"qcom,panel-supply-entries"))){
		r=EIO;
		goto out;
	}
	f->provider.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/soc/rail")};
	config.dev=&f->provider;
	if(!(rail=regulator_register(&desc,&config))){r=errno?:EIO;goto out;}
	f->consumer.of=(of_node){.fdt=&f->tree,
		.node=fdt_path_offset(f->tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000")};
	f->host.dev=&f->consumer;
	f->host.variant=&variant;
	f->host.raw_base=(uint8_t*)f->registers;
	f->host.raw_length=sizeof(f->registers);
	if((r=dsi_downstream_resolve(&f->host))!=0)goto release;
	r=dsi_acquire_resources(&f->host);
	r=r==expected&&f->host.panel_supply_count==(extra?2U:1U)?0:EIO;
	if(!r&&extra&&(!f->host.panel_supply_names[1]||
	   strncmp(f->host.panel_supply_names[1],extra,strlen(f->host.panel_supply_names[1]))||
	   strcmp(extra+strlen(f->host.panel_supply_names[1]),"-supply")))r=EIO;
release:
	cleanup=dsi_release_resources(&f->host);
	if(cleanup)return cleanup;
	if((cleanup=regulator_unregister(rail))!=0)return cleanup;
out:
	free(f);
	return r;
}

static bool qcom_dsi_panel_rc_matches(fdt tree,qcom_dsi*d,device*dev,const char*fragment,unsigned bpg,unsigned qp){
	uint8_t pps[128];
	size_t length;
	char*xml=acpi_panel_xml(tree,&length);
	bool ok=xml&&strstr(xml,fragment);
	free(xml);
	memzero(d,sizeof(*d));
	d->dev=dev;
	dev->of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
	return ok&&!dsi_downstream_resolve(d)&&d->dsc&&!display_dsc_pack_pps(d->dsc,pps)&&
		pps[27]==bpg&&(((pps[58]<<8)|pps[59])>>6&31)==qp;
}

/* Vote supply "vdd" from a /consumer qcom,test-supply-entries entry on a test rail. */
static int qcom_supply_entries_test(unsigned count,const char*name,int name_length,
	uint32_t min,uint32_t max,int expected){
	static const regulator_ops ops={0};
	struct entries_fixture{
		uint32_t storage[1024];
		device consumer,provider;
		fdt tree;
	}*f=zalloc(sizeof(*f));
	regulator_desc desc={.name="supply-entries-test",.ops=&ops,.n_voltages=count,.fixed_uV=5000000};
	regulator_config config={0};
	regulator_dev*rail=NULL;
	regulator*reg;
	int node,r=EIO,cleanup;
	if(!f)return ENOMEM;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))||
	   (node=fdt_add_subnode(f->tree,0,"rail"))<0||fdt_setprop_u32(f->tree,node,"phandle",1)||
	   (node=fdt_add_subnode(f->tree,0,"consumer"))<0||fdt_setprop_u32(f->tree,node,"vdd-supply",1)||
	   (node=fdt_add_subnode(f->tree,node,"qcom,test-supply-entries"))<0||
	   (node=fdt_add_subnode(f->tree,node,"qcom,supply-entry@0"))<0||
	   fdt_setprop(f->tree,node,"qcom,supply-name",name,name_length)||
	   fdt_setprop_u32(f->tree,node,"qcom,supply-min-voltage",min)||
	   fdt_setprop_u32(f->tree,node,"qcom,supply-max-voltage",max))goto out;
	f->provider.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/rail")};
	config.dev=&f->provider;
	if(!(rail=regulator_register(&desc,&config))){r=errno?:EIO;goto out;}
	f->consumer.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/consumer")};
	if((reg=regulator_get(&f->consumer,"vdd"))){
		r=qcom_supply_entry_set_voltage(&f->consumer,"qcom,test-supply-entries","vdd",reg);
		r=r==expected?0:EIO;
		regulator_put(reg);
	}else r=errno?:EIO;
	if((cleanup=regulator_unregister(rail))!=0)return cleanup;
out:
	free(f);
	return r;
}

struct qcom_dsi_switch_fixture{
	uint32_t storage[512];
	fdt tree;
	device pins_dev,dev;
	qcom_dsi host;
	uint32_t applied[8];
	unsigned count;
};

static int qcom_dsi_switch_apply(pinctrl_dev*pins,of_node*node){
	struct qcom_dsi_switch_fixture*f=pinctrl_get_drvdata(pins);
	uint32_t id;
	int r=of_read_u32(node,"test-state",&id);
	if(r)return r;
	if(f->count<ARRAY_SIZE(f->applied))f->applied[f->count++]=id;
	return 0;
}

static const pinctrl_ops qcom_dsi_switch_ops={.dt_node_apply=qcom_dsi_switch_apply};
static const pinctrl_desc qcom_dsi_switch_desc={.name="dsi-switch-model",.ops=&qcom_dsi_switch_ops};

/*
 * A display node's <name>_enable/<name>_disable pin states switch a panel
 * rail: on after the regulators in prepare, off before panel_suspend.
 */
static int qcom_dsi_switch_test(void){
	static const char names[]="panel_active\0rail_enable\0rail_disable\0panel_suspend";
	struct qcom_dsi_switch_fixture*f=zalloc(sizeof(*f));
	pinctrl_dev*pins=NULL;
	int node,r=EIO;
	if(!f)return ENOMEM;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))||(node=fdt_add_subnode(f->tree,0,"pins"))<0)goto out;
	for(unsigned i=0;i<4;i++){
		char state[8],property[16];
		int child;
		snprintf(state,sizeof(state),"s%u",i);
		snprintf(property,sizeof(property),"pinctrl-%u",i);
		if((child=fdt_add_subnode(f->tree,node,state))<0||
		   fdt_setprop_u32(f->tree,child,"phandle",0x10+i)||
		   fdt_setprop_u32(f->tree,child,"test-state",i))goto out;
		if(!i&&(fdt_add_subnode(f->tree,0,"display")<0||fdt_add_subnode(f->tree,0,"panel")<0))goto out;
		if(fdt_setprop_u32(f->tree,fdt_path_offset(f->tree,"/display"),property,0x10+i))goto out;
		node=fdt_path_offset(f->tree,"/pins");
	}
	if(fdt_setprop(f->tree,fdt_path_offset(f->tree,"/display"),"pinctrl-names",names,sizeof(names)))goto out;
	f->pins_dev.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/pins")};
	strlcpy(f->pins_dev.id,"dsi-switch-pins",sizeof(f->pins_dev.id));
	if(!(pins=pinctrl_register_node(&qcom_dsi_switch_desc,&f->pins_dev,f,&f->pins_dev.of)))goto out;
	strlcpy(f->dev.id,"dsi-switch-test",sizeof(f->dev.id));
	f->host.dev=&f->dev;
	f->host.downstream=f->host.downstream_active=true;
	f->host.downstream_display=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/display")};
	f->host.downstream_panel=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/panel")};
	r=dsi_downstream_panel_prepare(&f->host);
	r=!r&&f->count==2&&f->applied[0]==0&&f->applied[1]==1?0:EIO;
	if(!r){
		r=dsi_downstream_panel_unprepare(&f->host);
		r=!r&&f->count==4&&f->applied[2]==2&&f->applied[3]==3?0:EIO;
	}
out:
	if(pins&&pinctrl_unregister(pins))return EBUSY;
	free(f);
	return r;
}

static int qcom_dsi_downstream_binding_selftest(void){
	void*storage=zalloc(8192);
	qcom_dsi*d=zalloc(sizeof(*d));
	fdt tree=storage,holder=tree;
	device dev={0};
	qcom_dsi_test_transfer transfer={0};
	qcom_dsi_supply_config supply={0};
	const uint8_t short_payload[]={0x11,0x00};
	const uint8_t long_payload[]={0xaa,0xbb,0xcc};
	const uint8_t read_payload[]={0x0a};
	uint8_t packet[16];
	size_t packet_size=0;
	uint64_t expected_pixel,expected_byte;
	int controller,r,passed=0,failed=0;
	#define check(_condition,_message) do{ \
		if(_condition){ \
			passed++; \
			log_debug("PASS: %s",_message); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",_message); \
		} \
	}while(0)
	if(unlikely(!storage||!d)){
		r=ENOMEM;
		goto out;
	}
	check(!qcom_dsi_supply_test(0,0,EPROBE_DEFER,NULL),"acquire an enable-only panel rail before waiting for PHY");
	check(!qcom_dsi_supply_test(1,5000000,EPROBE_DEFER,NULL),"accept a known panel voltage within its range");
	check(!qcom_dsi_supply_test(1,1000000,EINVAL,NULL),"reject a known panel voltage outside its range");
	check(!qcom_dsi_supply_test(0,0,EPROBE_DEFER,"avdd-supply"),
		"take every supply of a display node whose panel lists none");
	check(!qcom_dsi_switch_test(),"switch a display rail with its enable and disable pin states");
	check(!qcom_supply_entries_test(0,"vdd",4,1800000,1800000,0),
		"supply entries skip a rail without selectable voltages");
	check(!qcom_supply_entries_test(1,"vdd",3,1000000,1000000,0),
		"supply entries skip a name without its terminating NUL");
	check(!qcom_supply_entries_test(1,"vdd",4,6000000,5000000,ERANGE),
		"supply entries reject a minimum above the maximum");
	check(!qcom_supply_entries_test(1,"vdd",4,5000000,5000000,0),
		"supply entries vote a voltage the rail supports");
	if((r=qcom_dsi_build_downstream_tree(tree,8192,&controller))!=0)goto out;
	dev.of=(of_node){.fdt=&holder,.node=controller};
	d->dev=&dev;
	r=dsi_downstream_resolve(d);
	check(r==0,"parse downstream DSI topology");
	check(d->connector.safe_area.clip.kind==DISPLAY_CLIP_CIRCLE&&
		d->connector.safe_area.clip.cx==720&&
		d->connector.safe_area.clip.radius==120&&
		d->connector.safe_area.corner_radius[0]==24,
		"retain downstream panel geometry for connector publication");
	{
		struct area safe_rect;
		check(display_safe_area_validate(&d->connector.safe_area,1440,2560)==0&&
			display_safe_area_content_rect(&d->connector.safe_area,1440,2560,&safe_rect)==0&&
			safe_rect.s.x==635&&safe_rect.s.y==1195&&
			safe_rect.d.x==805&&safe_rect.d.y==1365,
			"validate downstream geometry before connector publication");
	}
	check(d->downstream&&d->downstream_active,"select active downstream display wrapper");
	check(d->downstream_controller_index==0&&d->downstream_intf_id==2,"map DSI1 to DPU interface 2");
	check(d->downstream_panel_valid&&d->mode_flags==MIPI_DSI_CLOCK_NON_CONTINUOUS&&
		d->format==MIPI_DSI_FMT_RGB888,"parse command-mode RGB888 panel with a burst clock lane");
	{
		int panel=fdt_path_offset(tree,"/soc/panel");

		check(!fdt_setprop(tree,panel,"qcom,mdss-dsi-force-clock-lane-hs",NULL,0),
			"request a forced HS clock lane");
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(!dsi_downstream_resolve(d)&&!(d->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS),
			"honor the downstream forced-HS clock property");
		panel=fdt_path_offset(tree,"/soc/panel");
		check(!fdt_delprop(tree,panel,"qcom,mdss-dsi-force-clock-lane-hs"),
			"restore the default clock-lane policy");
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(!dsi_downstream_resolve(d)&&(d->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS),
			"an absent forced-HS property restores burst clocking");
	}
	check(d->downstream_te_external,"parse the default external TE pin selection");
	check(
		d->downstream_mode.hdisplay==1440&&d->downstream_mode.vdisplay==2560&&d->downstream_mode.htotal==1588&&
		d->downstream_mode.vtotal==2580&&d->downstream_mode.clock_khz==245822,
		"parse downstream panel timing"
	);
	check(
		d->downstream_dsc_valid&&d->dsc==&d->downstream_dsc&&d->downstream_dsc.slice_width==720&&
		d->downstream_dsc.slice_height==16&&d->downstream_dsc.slice_count==2&&d->downstream_dsc.slice_chunk_size==720&&
		d->downstream_slices_per_packet==2,
		"parse and complete downstream DSC configuration"
	);
	check(
		d->downstream_mixers==2&&d->downstream_dsc_count==2&&d->downstream_interfaces==1&&d->downstream_topology_index==1,
		"select downstream 2 LM / 2 DSC / 1 interface topology"
	);
	check(
		d->downstream_wr_mem_start==0x2cU&&d->downstream_wr_mem_continue==0x3cU&&d->downstream_insert_dcs_command,
		"apply downstream command-stream write-memory defaults"
	);
	r=dsi_build_command_packet(packet,sizeof(packet),0,MIPI_DSI_DCS_SHORT_WRITE_PARAM,short_payload,sizeof(short_payload),false,&packet_size);
	check(
		r==0&&packet_size==4U&&packet[0]==0x11&&packet[1]==0&&packet[2]==MIPI_DSI_DCS_SHORT_WRITE_PARAM&&packet[3]==DSI_PACKET_LAST,
		"encode DCS short write without the long-packet payload bit"
	);
	r=dsi_build_command_packet(packet,sizeof(packet),0,MIPI_DSI_DCS_LONG_WRITE,long_payload,sizeof(long_payload),false,&packet_size);
	check(
		r==0&&packet_size==8U&&packet[0]==sizeof(long_payload)&&packet[1]==0&&packet[2]==MIPI_DSI_DCS_LONG_WRITE&&
		packet[3]==(DSI_PACKET_LAST|DSI_PACKET_PAYLOAD)&&!memcmp(&packet[4],long_payload,sizeof(long_payload))&&packet[7]==0xff,
		"encode and pad a DCS long write"
	);
	r=dsi_build_command_packet(packet,sizeof(packet),0,MIPI_DSI_DCS_READ,read_payload,sizeof(read_payload),true,&packet_size);
	check(
		r==0&&packet_size==4U&&packet[0]==0x0a&&packet[1]==0&&packet[2]==MIPI_DSI_DCS_READ&&
		packet[3]==(DSI_PACKET_LAST|DSI_PACKET_READ),
		"encode a DCS read with bus turnaround"
	);
	check(d->downstream_on_command_count==2&&d->downstream_off_command_count==2,"validate downstream panel command blobs");
	r=dsi_downstream_panel_supply_config(d,"ibb",&supply);
	check(
		r==0&&supply.present&&supply.have_voltage&&supply.min_uv==4600000&&supply.max_uv==6000000&&
		supply.enable_load==100000&&supply.disable_load==100&&supply.post_on_ms==20,
		"parse downstream IBB voltage, load and stabilization delay"
	);
	r=dsi_downstream_panel_supply_config(d,"lab",&supply);
	check(
		r==0&&!supply.present&&!supply.have_voltage&&supply.enable_load==-1,
		"accept an unlisted panel supply configuration"
	);
	d->lanes=4;
	expected_pixel=(uint64_t)d->downstream_mode.clock_khz*1000U;
	expected_pixel=(expected_pixel*628U+1587U)/1588U;
	expected_byte=(expected_pixel*24U+31U)/32U;
	r=dsi_calculate_rates(d,&d->downstream_mode);
	check(
		r==0&&d->pixel_rate==expected_pixel&&d->byte_rate==expected_byte&&d->bit_rate==expected_byte*8U,
		"calculate command-mode DSC link rate from 24-bit RGB payload clocks"
	);
	d->host.ops=&qcom_dsi_test_host_ops;
	d->host.private=&transfer;
	d->downstream_panel_prepared=true;
	r=dsi_downstream_panel_enable(d);
	check(
		r==0&&transfer.count==3&&transfer.channel[0]==0&&transfer.channel[1]==0&&transfer.channel[2]==0&&
		transfer.type[0]==0x15&&transfer.type[1]==0x05&&transfer.type[2]==MIPI_DSI_PICTURE_PARAMETER_SET&&
		transfer.length[0]==2&&transfer.length[1]==1&&transfer.length[2]==128&&transfer.first[0]==0x11&&transfer.second[0]==0&&
		transfer.first[1] == 0x29 && transfer.first[2] == 0x11 && !transfer.flags[0] &&
		!transfer.flags[1] && transfer.flags[2] == MIPI_DSI_MSG_USE_LPM,
		"send HS NT35597 panel-on commands followed by the LP DSC PPS"
	);
	r=dsi_downstream_panel_disable(d);
	check(
		r==0&&transfer.count==5&&transfer.channel[3]==0&&transfer.channel[4]==0&&transfer.type[3]==0x05&&
		transfer.type[4]==0x05&&transfer.length[3]==2&&transfer.length[4]==2&&transfer.first[3]==0x28&&
		transfer.first[4]==0x10&&transfer.second[3]==0&&transfer.second[4]==0&&!transfer.flags[3]&&!transfer.flags[4],
		"send NT35597 display-off and sleep-in commands in HS mode"
	);
	{
		struct qcom_dsi_follower_fixture fixture={.start_error=EIO};
		device follower_dev={.id="dsi-follower-test"};
		display_panel_follower follower={
			.dev=&follower_dev,.ops=&qcom_dsi_follower_ops,.private=&fixture,
		};

		follower_dev.of=(of_node){.fdt=&holder,.node=fdt_path_offset(tree,"/soc/follower")};
		check(!display_panel_follower_register(&follower),"register a downstream panel follower");
		d->downstream_panel_prepared=false;
		check(!dsi_downstream_panel_prepare(d)&&d->downstream_panel_prepared&&
			fixture.starts==1&&follower.prepare_error==EIO,
			"a follower error does not veto downstream panel preparation");
		check(!dsi_downstream_panel_unprepare(d)&&!d->downstream_panel_prepared&&
			fixture.stops==1&&!display_panel_follower_unregister(&follower)&&
			fixture.stops==1,
			"downstream unprepare pairs a failed prepare exactly once");
		d->downstream_panel_prepared=true;
	}
	{
		const uint8_t post[]={0x15,1,0,0,0,0,2,0x53,0x20};
		int panel=d->downstream_panel.node;
		check(fdt_setprop_string(tree,panel,"qcom,mdss-dsi-bl-pmic-control-type","bl_ctrl_dcs")==0&&
			fdt_setprop(tree,panel,"qcom,mdss-dsi-bl-dcs-type-ss",NULL,0)==0&&
			fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bl-max-level",2047)==0&&
			fdt_setprop_u32(tree,panel,"qcom,mdss-brightness-max-level",2047)==0,
			"describe downstream DCS backlight");
		d->downstream_timing.node=fdt_subnode_offset(tree,panel,"qcom,mdss-dsi-display-timings");
		d->downstream_timing.node=fdt_first_subnode(tree,d->downstream_timing.node);
		check(fdt_setprop(tree,d->downstream_timing.node,"qcom,mdss-dsi-post-panel-on-command",post,sizeof(post))==0&&
			dsi_downstream_parse_commands(d)==0,"validate post-on command blob");
		strcpy(dev.id,"dsi-backlight-test");
		check(dsi_downstream_backlight_init(d)==0&&d->backlight.registered,"register downstream DCS backlight");
		check(backlight_set_brightness(&d->backlight,2047)==0,"cache brightness while panel is off");
		d->downstream_dsc_valid=false;
		transfer.count=0;
		r=dsi_downstream_panel_enable(d);
		check(!r&&transfer.count==4&&transfer.first[2]==0x53&&transfer.first[3]==0x51&&
			transfer.second[3]==7&&transfer.third[3]==255,"send post-on then big-endian DCS brightness");
		check(backlight_set_brightness(&d->backlight,2048)==EINVAL,"reject out-of-range brightness");
		transfer.count=0;
		r=dsi_downstream_panel_disable(d);
		check(!r&&transfer.count==4&&transfer.first[0]==0x53&&transfer.first[1]==0x51&&
			!transfer.second[1]&&!transfer.third[1]&&transfer.first[2]==0x28,
			"blank backlight before display-off and sleep-in");
		check(dsi_downstream_backlight_release(d)==0,"release DCS backlight");
		check(fdt_setprop_string(tree,panel,"qcom,bl-update-flag","delay_until_first_frame")==0,
			"describe first-frame backlight delay");
		d->downstream_timing.node=fdt_subnode_offset(tree,panel,"qcom,mdss-dsi-display-timings");
		d->downstream_timing.node=fdt_first_subnode(tree,d->downstream_timing.node);
		check(dsi_downstream_backlight_init(d)==0,"register delayed backlight");
		transfer.count=0;
		check(dsi_downstream_panel_enable(d)==0&&d->bl_pending&&transfer.count==3,
			"defer brightness until a completed scanout flush");
		d->bridge.private=d;
		r=qcom_dsi_bridge_ops.atomic_post_flush(&d->bridge);
		flush_work(&d->bl_work);
		check(r==0&&!d->bl_pending&&transfer.count==4,
			"enable brightness after first scanout flush");
		check(qcom_dsi_bridge_ops.atomic_post_flush(&d->bridge)==0&&transfer.count==4,
			"subsequent flushes preserve brightness");
		check(dsi_downstream_panel_disable(d)==0&&dsi_downstream_backlight_release(d)==0,"release delayed backlight");
		check(fdt_delprop(tree,panel,"qcom,bl-update-flag")==0&&
			fdt_delprop(tree,panel,"qcom,mdss-dsi-bl-dcs-type-ss")==0&&
			fdt_setprop(tree,panel,"qcom,mdss-dsi-bl-inverted-dbv",NULL,0)==0&&
			fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bl-max-level",3515)==0&&
			fdt_setprop_u32(tree,panel,"qcom,mdss-brightness-max-level",4095)==0,
			"describe an inverted DBV backlight with a scaled 12-bit range");
		d->downstream_timing.node=fdt_subnode_offset(tree,panel,"qcom,mdss-dsi-display-timings");
		d->downstream_timing.node=fdt_first_subnode(tree,d->downstream_timing.node);
		check(!dsi_downstream_backlight_init(d)&&!backlight_set_brightness(&d->backlight,2047),
			"register and cache inverted DBV brightness");
		transfer.count=0;
		check(!dsi_downstream_panel_enable(d)&&transfer.count==4&&
			transfer.first[3]==0x51&&transfer.second[3]==0x06&&transfer.third[3]==0xdd,
			"send scaled inverted DBV brightness high byte first");
		transfer.count=0;
		check(!backlight_set_brightness(&d->backlight,0)&&transfer.count==1&&
			transfer.first[0]==0x51&&!transfer.second[0]&&!transfer.third[0],
			"inverted DBV blanking does not enable SS dimming commands");
		check(!dsi_downstream_panel_disable(d)&&!dsi_downstream_backlight_release(d),
			"release inverted DBV backlight");
		check(!fdt_delprop(tree,panel,"qcom,mdss-dsi-bl-inverted-dbv"),
			"describe ordinary DCS brightness byte order");
		d->downstream_timing.node=fdt_subnode_offset(tree,panel,"qcom,mdss-dsi-display-timings");
		d->downstream_timing.node=fdt_first_subnode(tree,d->downstream_timing.node);
		check(!dsi_downstream_backlight_init(d)&&!backlight_set_brightness(&d->backlight,2047),
			"register and cache ordinary DCS brightness");
		transfer.count=0;
		check(!dsi_downstream_panel_enable(d)&&transfer.count==4&&
			transfer.first[3]==0x51&&transfer.second[3]==0xdd&&transfer.third[3]==0x06,
			"preserve ordinary DCS brightness low byte first");
		check(!dsi_downstream_panel_disable(d)&&!dsi_downstream_backlight_release(d),
			"release ordinary DCS backlight");
	}
	{
		uint8_t pps[128];
		int panel=fdt_path_offset(tree,"/soc/panel");
		int timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");

		check(!fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bpp",30)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-width",1116)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-height",2480)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-slice-width",558)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-slice-height",20)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-bit-per-component",10)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-mdp-transfer-time-us",6235)&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-bit-per-pixel",10),
			"describe a 10bpc 10bpp DSC command panel");
		memzero(d,sizeof(*d));
		d->dev=&dev;
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		r=dsi_downstream_resolve(d);
		check(!r&&d->dsc&&d->dsc->initial_offset==5632&&d->dsc->initial_scale_value==25&&
			d->dsc->scale_decrement_interval==10&&d->dsc->scale_increment_interval==446,
			"derive 10bpp scaling from the selected rate-control fullness");
		check(!r&&d->downstream_transfer_time_us==6235&&d->downstream_refresh_rate==60,
			"retain the command transfer budget and exact panel refresh rate");
		check(!r&&d->dsc&&!display_dsc_pack_pps(d->dsc,pps)&&pps[21]==25&&pps[25]==10&&
			pps[14]==2&&pps[15]==0xba&&pps[18]==1&&pps[19]==0xe0,
			"encode decoder scale, chunk and delay fields for the 10bpp PPS");
	}
	if((r=qcom_dsi_build_cphy_tree(tree,8192,&controller))!=0)goto out;
	memzero(d,sizeof(*d));
	dev.of.node=controller;
	d->dev=&dev;
	r=dsi_downstream_resolve(d);
	check(r==0&&d->cphy&&d->lanes==3&&d->max_data_lanes==3&&d->lane_swap==0,
		"parse three C-PHY trios from the downstream panel");
	check(!r&&d->bonded&&d->bond_master&&d->downstream_interfaces==2&&
		d->downstream_mode.hdisplay==1904&&d->downstream_mode.vdisplay==3040&&
		d->downstream_mode.clock_khz==915552&&d->format==MIPI_DSI_FMT_RGB101010,
		"join two RGB101010 video links into the full display timing");
	check(!r&&d->sync_dual,"broadcast panel writes to both links without broadcast-mode");
	{
		/* A panel-rate link: a declared link rate and no transfer time. */
		int timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		bool rate_link=!r&&timing>=0&&
			!fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-clockrate",0x2d381490)&&
			!dsi_downstream_resolve(d)&&d->dsc&&dsi_panel_rate_link(d);
		bool was_6g=d->is_6g;
		uint32_t was_version=d->hw_version;
		uint32_t widebus,narrow;
		uint32_t was_format=d->format;
		uint64_t pixel_10bpc=0,byte_10bpc=0,pixel_8bpc=0,byte_8bpc=0;
		int rates_10bpc=EINVAL,rates_8bpc=EINVAL;
		d->is_6g=true;
		d->hw_version=DSI_6G_VERSION_2_5;
		widebus=dsi_video_link_format(d);
		d->hw_version=DSI_6G_VERSION_2_5-0x10000U;
		narrow=dsi_video_link_format(d);
		/* Without widebus the link is clocked for the RGB888 it sends, whatever the panel's depth. */
		if(rate_link){
			rates_10bpc=dsi_calculate_rates(d,&d->downstream_mode);
			pixel_10bpc=d->pixel_rate;
			byte_10bpc=d->byte_rate;
			d->format=MIPI_DSI_FMT_RGB888;
			rates_8bpc=dsi_calculate_rates(d,&d->downstream_mode);
			pixel_8bpc=d->pixel_rate;
			byte_8bpc=d->byte_rate;
			d->format=was_format;
		}
		d->is_6g=was_6g;
		d->hw_version=was_version;
		check(rate_link&&!rates_10bpc&&!rates_8bpc&&pixel_10bpc&&
			pixel_10bpc==pixel_8bpc&&byte_10bpc==byte_8bpc,
			"clock a panel-rate 10-bpc DSC video link without widebus for the RGB888 it sends");
		check(rate_link&&widebus==MIPI_DSI_FMT_RGB101010,
			"send a panel-rate 10-bpc DSC video link with widebus as RGB101010");
		check(rate_link&&narrow==MIPI_DSI_FMT_RGB888,
			"send a panel-rate 10-bpc DSC video link without widebus as RGB888");
		check(timing>=0&&!fdt_delprop(tree,timing,"qcom,mdss-dsi-panel-clockrate")&&
			!dsi_downstream_resolve(d)&&!dsi_panel_rate_link(d),
			"restore the C-PHY fixture without a declared link rate");
	}
	check(dsi_downstream_panel_owner(d),"assign panel resources to the first bonded controller");
	dev.of.node=fdt_path_offset(tree,"/soc/controller-peer");
	r=dsi_downstream_resolve(d);
	check(!r&&d->downstream_controller_index==1&&!dsi_downstream_panel_owner(d),
		"do not reacquire shared panel resources on the second controller");
	{
		const fdt32_t single[]={cpu_to_fdt32(1),cpu_to_fdt32(1),cpu_to_fdt32(1)};
		const fdt32_t dual[]={cpu_to_fdt32(2),cpu_to_fdt32(2),cpu_to_fdt32(2)};
		int panel=fdt_path_offset(tree,"/soc/panel");
		if(panel<0||fdt_setprop_u32(tree,panel,"qcom,dsi-ctrl-num",1)<0){
			r=EIO;
			goto out;
		}
		dev.of.node=fdt_path_offset(tree,"/soc/controller-peer");
		check(dsi_downstream_resolve(d)==ENODEV,"skip a controller absent from the selected panel list");
		int timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		if(timing<0||fdt_setprop(tree,timing,"qcom,display-topology",single,sizeof(single))<0){
			r=EIO;
			goto out;
		}
		memzero(d,sizeof(*d));
		d->dev=&dev;
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(!dsi_downstream_resolve(d)&&!d->bonded&&d->downstream_interfaces==1&&
		      dsi_downstream_panel_owner(d),"assign single-interface panel resources by the panel controller list");
		{
			of_phandle_args*specs=NULL;
			unsigned count=0;
			fdt32_t clock[]={cpu_to_fdt32(0x120),cpu_to_fdt32(42)};
			int node=fdt_path_offset(tree,"/soc");
			node=fdt_add_subnode(tree,node,"test-clock");
			if(node<0||
			   fdt_setprop_u32(tree,node,"phandle",0x120)<0||
			   fdt_setprop_u32(tree,node,"#clock-cells",1)<0){
				r=EIO;
				goto out;
			}
			node=fdt_path_offset(tree,"/soc/qcom,dsi-display@6");
			if(fdt_setprop(tree,node,"clocks",clock,sizeof(clock))<0){
				r=EIO;
				goto out;
			}
			clock[1]=cpu_to_fdt32(43);
			node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
			if(fdt_setprop(tree,node,"clocks",clock,sizeof(clock))<0){
				r=EIO;
				goto out;
			}
			clock[1]=cpu_to_fdt32(44);
			node=fdt_path_offset(tree,"/soc/controller-peer");
			if(fdt_setprop(tree,node,"clocks",clock,sizeof(clock))<0){
				r=EIO;
				goto out;
			}
			of_node source={.fdt=&holder,.node=fdt_path_offset(tree,"/soc/panel")};
			r=dsi_splash_clock_specs(&source,NULL,&specs,&count);
			check(!r&&count==2&&specs&&specs[0].args[0]==42&&specs[1].args[0]==43,
				"retain original display clocks and only the panel's selected controller clocks");
			free(specs);
		}
		panel=fdt_path_offset(tree,"/soc/panel");
		if(fdt_delprop(tree,panel,"qcom,dsi-ctrl-num")<0){
			r=EIO;
			goto out;
		}
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		if(timing<0||fdt_setprop(tree,timing,"qcom,display-topology",dual,sizeof(dual))<0){
			r=EIO;
			goto out;
		}
	}
	memzero(d,sizeof(*d));
	d->dev=&dev;
	controller=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
	dev.of.node=controller;
	r=dsi_downstream_resolve(d);
	check(!r&&d->dsc&&d->dsc->dsc_version_minor==2&&d->dsc->slice_chunk_size==476&&
		d->dsc->first_line_bpg_offset==13&&d->dsc->rc_range_params[0].range_max_qp==8&&
		d->downstream_slices_per_packet==2,
		"DSC 1.2 RGB uses the SCR1 rate-control table and slice-height BPG offset");
	check(!r&&d->dsc&&d->dsc->scale_increment_interval==441&&
		d->dsc->nfl_bpg_offset==1402&&d->dsc->slice_bpg_offset==1464,
		"DSC rate control agrees with the panel decoder setup");
	/* No declared link rate: the DSC video engine sends RGB888, so the link is clocked for 24 bpp. */
	r=dsi_calculate_rates(d,&d->downstream_mode);
	check(!r&&d->pixel_rate==172992000&&d->byte_rate==86496000&&d->bit_rate==605472000,
		"dual C-PHY DSC clocks follow the panel trios and the RGB888 payload sent");
	{
		uint8_t pps[128];
		r=d->dsc?display_dsc_pack_pps(d->dsc,pps):EINVAL;
		check(!r&&pps[0]==0x12&&pps[3]==0xab&&pps[27]==13,
			"encode the DSC 1.2 version and 10-bit component depth in PPS");
	}
	{
		int timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-version",0x112)<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==ENOTSUP,"reject DSC version bits outside the encoded byte");
		if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-version",0x22)<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==ENOTSUP,"reject an unsupported DSC major version");
		if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-version",0x12)<0){r=EIO;goto out;}
	}
	{
		int panel=fdt_path_offset(tree,"/soc/panel");
		if(fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-lane-1-state",0)<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==EINVAL,"reject a non-Boolean data-lane state");
		if(fdt_setprop(tree,panel,"qcom,mdss-dsi-lane-1-state",NULL,0)<0){r=EIO;goto out;}
		if(fdt_setprop_string(tree,panel,"status","disabled")<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==ENODEV,"reject a disabled downstream panel");
		if(fdt_delprop(tree,panel,"status")<0){r=EIO;goto out;}
		if(fdt_setprop(tree,panel,"qcom,mdss-dsi-lane-3-state",NULL,0)<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==ENOTSUP,"reject a four-trio C-PHY panel");
		if(fdt_delprop(tree,panel,"qcom,mdss-dsi-lane-3-state")<0||
		   fdt_delprop(tree,panel,"qcom,mdss-dsi-lane-1-state")<0){r=EIO;goto out;}
		dev.of.node=fdt_path_offset(tree,"/soc/qcom,mdss_dsi_ctrl1@ae96000");
		check(dsi_downstream_resolve(d)==ENOTSUP,"reject sparse downstream lanes without a swap mapping");
	}
	{
		#define PANEL_DSC_XML(_tags) " <DSIDSCSliceHeight>16</DSIDSCSliceHeight>\n" _tags " <DSIBitClockFrequency>"
		const char*table=PANEL_DSC_XML("");
		const char*p81=PANEL_DSC_XML(
			" <DSIDSCFirstLineBpgOffset>13</DSIDSCFirstLineBpgOffset>\n"
			" <DSIDSCRangeMaxQp0>8</DSIDSCRangeMaxQp0>\n"
		);
		const char*partial=PANEL_DSC_XML(" <DSIDSCRangeMaxQp0>7</DSIDSCRangeMaxQp0>\n");
		#undef PANEL_DSC_XML
		const char*generic="nt35597 cmd mode dsi truly panel with DSC";
		const fdt32_t panel_id[]={cpu_to_fdt32(0x00503831),cpu_to_fdt32(0x5042020a)};
		static uint64_t description[64];
		panel_description_pack pack={description,sizeof(description)};
		int chosen,panel,timing,node;

		if((r=qcom_dsi_build_downstream_tree(tree,8192,&controller))!=0)goto out;
		chosen=fdt_add_subnode(tree,0,"chosen");
		if(chosen<0||fdt_setprop_string(tree,chosen,"bootargs","msm_drm.dsi_display0=panel")<0){r=EIO;goto out;}
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsc-bit-per-component",10)<0){r=EIO;goto out;}
		check(qcom_dsi_panel_rc_matches(tree,d,&dev,table,12,4),
			"keep the DSC 1.1 table and write no RC tags for a panel without a description");

		panel=fdt_path_offset(tree,"/soc/panel");
		if(fdt_setprop(tree,panel,"mi,panel-id",panel_id,sizeof(panel_id))<0){r=EIO;goto out;}
		check(qcom_dsi_panel_rc_matches(tree,d,&dev,p81,13,8),
			"select the P81 description by its downstream panel ID for the XML and the PPS");

		panel=fdt_path_offset(tree,"/soc/panel");
		if(fdt_delprop(tree,panel,"mi,panel-id")<0||
		   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-name","xiaomi p81 35 02 0b vid mode dualdsi dsc panel")<0){
			r=EIO;
			goto out;
		}
		check(qcom_dsi_panel_rc_matches(tree,d,&dev,p81,13,8),
			"select the P81 description by its downstream panel name");

		panel=fdt_path_offset(tree,"/soc/panel");
		if(fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-name",generic)<0||
		   fdt_setprop_string(tree,panel,"compatible","xiaomi,p81-csot")<0){r=EIO;goto out;}
		check(qcom_dsi_panel_rc_matches(tree,d,&dev,p81,13,8),
			"select the P81 description by the mainline panel compatible");

		if(fdt_create_empty_tree(description,sizeof(description))<0||
		   fdt_setprop_string(description,0,"compatible","auxiliaryos,panel-description")<0||
		   (node=fdt_add_subnode(description,0,"match-downstream"))<0||
		   fdt_setprop_string(description,node,"qcom,mdss-dsi-panel-name",generic)<0||
		   fdt_setprop_u32(description,0,"auxiliaryos,dsc-range-max-qp0",7)<0){r=EIO;goto out;}
		panel_description_set_pack(&pack);
		check(qcom_dsi_panel_rc_matches(tree,d,&dev,partial,12,7),
			"write only the RC value a description carries and keep the table for the other");
		panel_description_set_pack(NULL);
	}
	{
		/* Factory DFPS porches, their precedence, the generic list and the DSC
		 * tag names the display driver reads. */
		static const struct{const char*name;uint32_t fps,vfp;}calibrated[]={
			{"timing@60",60,10},{"timing@30",30,2600},{"timing@24",24,3500},
		};
		const fdt32_t mi_list[]={cpu_to_fdt32(30)};
		const fdt32_t generic_list[]={cpu_to_fdt32(30),cpu_to_fdt32(60)};
		size_t length;
		char*xml;
		int chosen,panel,timing,dfps,node;
		/* Room for the DFPS nodes on top of the downstream fixture. */
		void*dfps_storage=zalloc(16384);
		fdt tree=dfps_storage;
		bool built=dfps_storage&&!qcom_dsi_build_downstream_tree(tree,16384,&controller);
		/* Adding a node moves the offsets after it: look the panel up afresh. */
		chosen=built?fdt_add_subnode(tree,0,"chosen"):-1;
		built=built&&chosen>=0&&fdt_setprop_string(tree,chosen,"bootargs","msm_drm.dsi_display0=panel")>=0&&
			(panel=fdt_path_offset(tree,"/soc/panel"))>=0&&fdt_add_subnode(tree,panel,"qcom,dfps-timings")>=0;
		for(size_t i=0;built&&i<ARRAY_SIZE(calibrated);i++){
			dfps=fdt_subnode_offset(tree,fdt_path_offset(tree,"/soc/panel"),"qcom,dfps-timings");
			built=dfps>=0&&(node=fdt_add_subnode(tree,dfps,calibrated[i].name))>=0&&
			   fdt_setprop_u32(tree,node,"fps",calibrated[i].fps)>=0&&fdt_setprop_u32(tree,node,"vfp",calibrated[i].vfp)>=0&&
			   fdt_setprop_u32(tree,node,"vbp",8)>=0&&fdt_setprop_u32(tree,node,"hfp",100)>=0;
		}
		check(built,"build a downstream panel with factory DFPS timings");
		if(!built){
			free(dfps_storage);
			goto dfps_done;
		}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicBlankingRefreshRateList>0x180000 0x1E0000 0x3C0000</DSIDynamicBlankingRefreshRateList>")&&
			strstr(xml,"<DSIDynamicVFrontPorchList>3500 2600 10</DSIDynamicVFrontPorchList>"),
			"list the factory-calibrated DFPS rates with their own front porches");
		check(xml&&strstr(xml,"<DSIDSCMajorVersion>")&&strstr(xml,"<DSIDSCMinorVersion>")&&strstr(xml,"<DSIDSCScrVersion>")&&
			strstr(xml,"<DSIDSCSlicePerPacket>2</DSIDSCSlicePerPacket>")&&!strstr(xml,"<DSIDSCMajor>")&&!strstr(xml,"DSIDSCPicWidthSlice"),
			"write the DSC version and slice-per-packet tags the display driver reads");
		free(xml);

		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(timing>=0&&fdt_setprop(tree,timing,"mi,mdss-dsi-supported-fps-list",mi_list,sizeof(mi_list))>=0,
			"add a stretched rate the calibrated list also names");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicVFrontPorchList>3500 2600 10</DSIDynamicVFrontPorchList>"),
			"a calibrated porch wins over the one stretched for the same rate");
		free(xml);

		node=fdt_path_offset(tree,"/soc/panel/qcom,dfps-timings/timing@60");
		check(node>=0&&fdt_setprop_u32(tree,node,"vfp",999)>=0,"calibrate the native rate with a different front porch");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicVFrontPorchList>3500 2600 10</DSIDynamicVFrontPorchList>"),
			"the native rate keeps its timing's own front porch");
		free(xml);

		panel=fdt_path_offset(tree,"/soc/panel");
		dfps=fdt_subnode_offset(tree,panel,"qcom,dfps-timings");
		check(dfps>=0&&fdt_del_node(tree,dfps)>=0,"drop the calibrated DFPS timings");
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		panel=fdt_path_offset(tree,"/soc/panel");
		check(timing>=0&&fdt_delprop(tree,timing,"mi,mdss-dsi-supported-fps-list")>=0&&
			fdt_setprop(tree,panel,"qcom,dsi-supported-dfps-list",generic_list,sizeof(generic_list))>=0,
			"name the rates in the generic DFPS list instead");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicBlankingRefreshRateList>0x1E0000 0x3C0000</DSIDynamicBlankingRefreshRateList>")&&
			strstr(xml,"<DSIDynamicVFrontPorchList>2590 10</DSIDynamicVFrontPorchList>"),
			"stretch the front porch for each rate of the generic DFPS list");
		free(xml);

		/* Borders count in the vertical total the display driver uses. */
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(timing>=0&&fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-top-border",10)>=0&&
			fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-bottom-border",10)>=0,"give the timing vertical borders");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicVFrontPorchList>2610 10</DSIDynamicVFrontPorchList>"),
			"stretch the front porch over a vertical total that includes the borders");
		free(xml);

		/* A native timing without a front porch keeps its own rate. */
		const fdt32_t lower_list[]={cpu_to_fdt32(30),cpu_to_fdt32(24)};
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		panel=fdt_path_offset(tree,"/soc/panel");
		check(timing>=0&&panel>=0&&fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-top-border",0)>=0&&
			fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-bottom-border",0)>=0&&
			fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-front-porch",0)>=0&&
			fdt_setprop(tree,panel,"qcom,dsi-supported-dfps-list",lower_list,sizeof(lower_list))>=0,
			"give the timing no front porch and only lower DFPS rates");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIDynamicBlankingRefreshRateList>0x180000 0x1E0000 0x3C0000</DSIDynamicBlankingRefreshRateList>")&&
			strstr(xml,"<DSIDynamicVFrontPorchList>3855 2570 0</DSIDynamicVFrontPorchList>"),
			"keep the native rate of a timing without a front porch");
		free(xml);

		/* A front porch so large that stretching it overflows: those rates
		 * are dropped and the native one stays the refresh rate. */
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(timing>=0&&fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-front-porch",UINT32_C(0xfffffff0))>=0,
			"give the timing a front porch near the 32-bit limit");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,"<DSIRefreshRate>0x3C0000</DSIRefreshRate>")&&
			!strstr(xml,"<DSIDynamicBlankingRefreshRateList>")&&!strstr(xml,"<DSIDynamicVFrontPorchList>"),
			"drop the rates whose stretched front porch does not fit, keeping the native one");
		free(xml);

		/* More lower rates than the list holds: the extras are dropped, never
		 * the native rate. */
		fdt32_t many[16];
		for(size_t i=0;i<ARRAY_SIZE(many);i++)many[i]=cpu_to_fdt32(20+(uint32_t)i);
		timing=fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
		check(timing>=0&&fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-v-front-porch",10)>=0&&
			fdt_setprop(tree,timing,"mi,mdss-dsi-supported-fps-list",many,sizeof(many))>=0,
			"list sixteen lower rates on the timing");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml," 0x3C0000</DSIDynamicBlankingRefreshRateList>"),
			"keep the native rate when the lower rates fill the list");
		free(xml);
		free(dfps_storage);
	}
dfps_done:
	{
		size_t length;
		char*xml;
		int panel=fdt_path_offset(tree,"/soc/panel");
		xml=acpi_panel_xml(tree,&length);
		check(xml&&!strstr(xml,"EDID Configuration"),
			"omit EDID physical dimensions when the panel DT lacks them");
		free(xml);

		if(fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-width-dimension",118)<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",190)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,
			"<Group id=\"EDID Configuration\">\n"
			" <HorizontalScreenSize>12</HorizontalScreenSize>\n"
			" <VerticalScreenSize>19</VerticalScreenSize>\n"
			" <HorizontalScreenSizeMM>118</HorizontalScreenSizeMM>\n"
			" <VerticalScreenSizeMM>190</VerticalScreenSizeMM>\n"
			" <HorizontalVerticalScreenSizeMM>0</HorizontalVerticalScreenSizeMM>\n"
			"</Group>\n"),
			"emit rounded cm and mm EDID physical dimensions for a tablet panel");
		free(xml);

		if(fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-width-dimension",345)<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",260)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,
			" <HorizontalScreenSize>35</HorizontalScreenSize>\n"
			" <VerticalScreenSize>26</VerticalScreenSize>\n"
			" <HorizontalScreenSizeMM>89</HorizontalScreenSizeMM>\n"
			" <VerticalScreenSizeMM>4</VerticalScreenSizeMM>\n"
			" <HorizontalVerticalScreenSizeMM>17</HorizontalVerticalScreenSizeMM>\n"),
			"split EDID mm dimensions above 255 mm into LSB and packed MSB nibbles");
		free(xml);

		if(fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-width-dimension",3)<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",4)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,
			" <HorizontalScreenSize>1</HorizontalScreenSize>\n"
			" <VerticalScreenSize>1</VerticalScreenSize>\n"
			" <HorizontalScreenSizeMM>3</HorizontalScreenSizeMM>\n"
			" <VerticalScreenSizeMM>4</VerticalScreenSizeMM>\n"),
			"clamp tiny non-zero EDID cm dimensions to at least 1 cm");
		free(xml);

		if(fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-width-dimension",3000)<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",2600)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&strstr(xml,
			" <HorizontalScreenSize>255</HorizontalScreenSize>\n"
			" <VerticalScreenSize>255</VerticalScreenSize>\n"
			" <HorizontalScreenSizeMM>184</HorizontalScreenSizeMM>\n"
			" <VerticalScreenSizeMM>40</VerticalScreenSizeMM>\n"
			" <HorizontalVerticalScreenSizeMM>186</HorizontalVerticalScreenSizeMM>\n"),
			"clamp EDID cm dimensions at 255 while keeping full 12-bit mm values");
		free(xml);

		if(fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-width-dimension",4096)<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",190)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&!strstr(xml,"EDID Configuration"),
			"omit EDID physical dimensions that exceed the 12-bit EDID range");
		free(xml);

		/* A 64-bit cell whose low word alone would be in range. */
		if(fdt_setprop_u64(tree,panel,"qcom,mdss-pan-physical-width-dimension",UINT64_C(0x100000076))<0||
		   fdt_setprop_u32(tree,panel,"qcom,mdss-pan-physical-height-dimension",190)<0){r=EIO;goto out;}
		xml=acpi_panel_xml(tree,&length);
		check(xml&&!strstr(xml,"EDID Configuration"),
			"omit an EDID dimension whose 64-bit value only fits once truncated");
		free(xml);
	}
	log_info("=== Qualcomm DSI self test: %d passed, %d failed ===",passed,failed);
	r=failed?EIO:0;
out:
	free(d);
	free(storage);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_dsi,"qcom-dsi","Qualcomm downstream DSI binding self test",qcom_dsi_downstream_binding_selftest,SELFTEST_DEFAULT);
