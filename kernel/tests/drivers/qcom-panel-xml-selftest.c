/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The display driver's panel XML for a command-mode DSC panel: tear check and DSC tags. */

#define TAG "qcom-panel-xml-test"
#include<defines.h>
#include"../../drivers/interaction/display/qcom/panels.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<libfdt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define PANEL_XML_TREE_SIZE 8192

/* The downstream TE and tear-check properties a command-mode panel may carry. */
static const char*const panel_xml_te_flags[]={
	"qcom,mdss-dsi-te-check-enable","qcom,mdss-dsi-te-using-te-pin",
};
static const char*const panel_xml_tear_numbers[]={
	"qcom,mdss-tear-check-start-pos","qcom,mdss-tear-check-sync-threshold-continue",
	"qcom,mdss-tear-check-sync-threshold-start","qcom,mdss-tear-check-rd-ptr-trigger-intr",
	"qcom,mdss-tear-check-sync-init-val",
};

static int panel_xml_add_timing(fdt tree,const char*name,uint32_t rate){
	const fdt32_t topology[]={cpu_to_fdt32(2),cpu_to_fdt32(2),cpu_to_fdt32(1)};
	int panel=fdt_path_offset(tree,"/soc/panel"),timings,timing;
	if(panel<0)return EIO;
	if((timings=fdt_subnode_offset(tree,panel,"qcom,mdss-dsi-display-timings"))<0&&
	   (timings=fdt_add_subnode(tree,panel,"qcom,mdss-dsi-display-timings"))<0)return EIO;
	if((timing=fdt_add_subnode(tree,timings,name))<0)return EIO;
	#define SET(_name,_value) do{if(fdt_setprop_u32(tree,timing,_name,_value)<0)return EIO;}while(0)
	SET("qcom,mdss-dsi-panel-width",1280);
	SET("qcom,mdss-dsi-panel-height",2772);
	SET("qcom,mdss-dsi-h-front-porch",408);
	SET("qcom,mdss-dsi-h-back-porch",4);
	SET("qcom,mdss-dsi-h-pulse-width",2);
	SET("qcom,mdss-dsi-v-front-porch",54);
	SET("qcom,mdss-dsi-v-back-porch",10);
	SET("qcom,mdss-dsi-v-pulse-width",10);
	SET("qcom,mdss-dsi-panel-framerate",rate);
	SET("qcom,mdss-dsi-panel-clockrate",1384000000);
	SET("qcom,mdss-dsc-version",0x12);
	SET("qcom,mdss-dsc-scr-version",0);
	SET("qcom,mdss-dsc-slice-width",640);
	SET("qcom,mdss-dsc-slice-height",12);
	SET("qcom,mdss-dsc-slice-per-pkt",2);
	SET("qcom,mdss-dsc-bit-per-component",10);
	SET("qcom,mdss-dsc-bit-per-pixel",8);
	#undef SET
	if(fdt_setprop_string(tree,timing,"qcom,compression-mode","dsc")<0||
	   fdt_setprop(tree,timing,"qcom,mdss-dsc-block-prediction-enable",NULL,0)<0||
	   fdt_setprop(tree,timing,"qcom,display-topology",topology,sizeof(topology))<0)return EIO;
	return 0;
}

/* A 1280x2772 command-mode panel, DSC 1.2 at 10 bpc and 8 bpp in two 640-pixel slices. */
static int panel_xml_build(fdt tree){
	int soc,panel,chosen;
	if(fdt_create_empty_tree(tree,PANEL_XML_TREE_SIZE)<0||
	   (soc=fdt_add_subnode(tree,0,"soc"))<0||fdt_add_subnode(tree,soc,"panel")<0||
	   (chosen=fdt_add_subnode(tree,0,"chosen"))<0||
	   fdt_setprop_string(tree,chosen,"bootargs","console=ttyMSM0 msm_drm.dsi_display0=panel:config0")<0)return EIO;
	if(panel_xml_add_timing(tree,"timing@0",60)||panel_xml_add_timing(tree,"timing@1",120))return EIO;
	panel=fdt_path_offset(tree,"/soc/panel");
	if(panel<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-name","command mode dsc panel")<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-type","dsi_cmd_mode")<0||
	   fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bpp",30)<0||
	   fdt_setprop(tree,panel,"qcom,mdss-dsi-te-check-enable",NULL,0)<0||
	   fdt_setprop(tree,panel,"qcom,mdss-dsi-te-using-te-pin",NULL,0)<0||
	   fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-te-pin-select",1)<0||
	   fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-te-dcs-command",1)<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-mdp-trigger","none")<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-dma-trigger","trigger_sw")<0)return EIO;
	for(unsigned lane=0;lane<4;lane++){
		char property[32];
		snprintf(property,sizeof(property),"qcom,mdss-dsi-lane-%u-state",lane);
		if(fdt_setprop(tree,fdt_path_offset(tree,"/soc/panel"),property,NULL,0)<0)return EIO;
	}
	return 0;
}

static bool panel_xml_has(const char*xml,const char*tag){
	return xml&&strstr(xml,tag);
}

/* The tag sits in the DSI interface group. */
static bool panel_xml_in_dsi_group(const char*xml,const char*tag){
	const char*group=xml?strstr(xml,"<Group id=\"DSI Interface\">"):NULL;
	const char*end=group?strstr(group,"</Group>"):NULL,*at=group?strstr(group,tag):NULL;
	return end&&at&&at<end;
}

static int panel_xml_set_flag(fdt tree,const char*name,bool set){
	int panel=fdt_path_offset(tree,"/soc/panel"),r;
	if(panel<0)return EIO;
	if(set)return fdt_setprop(tree,panel,name,NULL,0)<0?EIO:0;
	r=fdt_delprop(tree,panel,name);
	return r<0&&r!=-FDT_ERR_NOTFOUND?EIO:0;
}

static int panel_xml_set_number(fdt tree,const char*path,const char*name,uint32_t value){
	int node=fdt_path_offset(tree,path);
	return node<0||fdt_setprop_u32(tree,node,name,value)<0?EIO:0;
}

static void panel_xml_drop(fdt tree,const char*path,const char*const*names,size_t count){
	for(size_t i=0;i<count;i++){
		int node=fdt_path_offset(tree,path);
		if(node>=0)fdt_delprop(tree,node,names[i]);
	}
}

/* A display on DSI1 whose panel names its wiring the way a secondary does. */
static int panel_xml_add_secondary(fdt tree){
	static const uint8_t on[]={0x15,0x01,0x00,0x00,0x00,0x00,0x02,0x60,0x01};
	static const uint8_t post[]={0x05,0x01,0x00,0x00,0x32,0x00,0x01,0x29};
	int soc,panel,display,timings,timing;
	if((soc=fdt_path_offset(tree,"/soc"))<0||(panel=fdt_add_subnode(tree,soc,"lower"))<0||
	   fdt_setprop_u32(tree,panel,"phandle",0x40)<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-name","lower panel")<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-type","dsi_cmd_mode")<0||
	   fdt_setprop_u32(tree,panel,"qcom,mdss-dsi-bpp",24)<0||
	   fdt_setprop_string(tree,panel,"qcom,mdss-dsi-sec-bl-pmic-control-type","bl_ctrl_dcs")<0||
	   (timings=fdt_add_subnode(tree,panel,"qcom,mdss-dsi-display-timings"))<0||
	   (timing=fdt_add_subnode(tree,timings,"timing@0"))<0||
	   fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-width",1280)<0||
	   fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-height",960)<0||
	   fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-framerate",120)<0||
	   fdt_setprop(tree,timing,"qcom,mdss-dsi-on-command",on,sizeof(on))<0||
	   fdt_setprop(tree,timing,"qcom,mdss-dsi-post-panel-on-command",post,sizeof(post))<0)return EIO;
	if((soc=fdt_path_offset(tree,"/soc"))<0||(display=fdt_add_subnode(tree,soc,"lower-display"))<0||
	   fdt_setprop_string(tree,display,"compatible","qcom,dsi-display")<0||
	   fdt_setprop_string(tree,display,"label","secondary")<0||
	   fdt_setprop_u32(tree,display,"qcom,panel-te-source",1)<0)return EIO;
	return 0;
}

static int qcom_panel_xml_selftest(void){
	void*storage=zalloc(PANEL_XML_TREE_SIZE);
	fdt tree=storage;
	size_t length=0,bare_length=0;
	char*xml=NULL,*bare=NULL;
	int passed=0,failed=0,r=0,panel;
	#define check(_condition,_message) do{ \
		if(_condition){ \
			passed++; \
			log_debug("PASS: %s",_message); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",_message); \
		} \
	}while(0)
	#define REBUILD() do{free(xml);xml=acpi_panel_xml(tree,&length);}while(0)
	if(!storage)return ENOMEM;
	if(panel_xml_build(tree)){
		r=EIO;
		goto out;
	}

	REBUILD();
	check(xml,"describe the command-mode DSC panel");
	check(panel_xml_has(xml,"<InterfaceType>9</InterfaceType>")&&panel_xml_has(xml,"<DSIChannelId>2</DSIChannelId>"),
		"write the panel as a DSI command-mode interface");
	check(panel_xml_in_dsi_group(xml," <DSITECheckEnable>True</DSITECheckEnable>\n"),
		"enable tear check for a panel with te-check-enable");
	check(panel_xml_in_dsi_group(xml," <DSITEUsingDedicatedTEPin>True</DSITEUsingDedicatedTEPin>\n"),
		"feed tear check from the TE pin for a panel using hardware vsync");
	check(!panel_xml_has(xml,"<DSITEvSync")&&!panel_xml_has(xml,"DSITEPercentVariance"),
		"write no tear-check numbers the tree does not name");
	check(!panel_xml_has(xml,"<DSICMD"),
		"write no command tags for the TE mode, TE DCS and trigger properties");
	check(panel_xml_has(xml,"<DSIDSCEnable>True</DSIDSCEnable>")&&panel_xml_has(xml,"<DSIDSCProfileID>0xA</DSIDSCProfileID>"),
		"select the two-encoder 10 bpc, 8 bpp DSC profile without a mixer split");
	check(panel_xml_has(xml,"<DSIDSCMajorVersion>1</DSIDSCMajorVersion>")&&
		panel_xml_has(xml,"<DSIDSCMinorVersion>2</DSIDSCMinorVersion>")&&
		panel_xml_has(xml,"<DSIDSCScrVersion>0</DSIDSCScrVersion>"),"write DSC version 1.2 with SCR 0");
	check(panel_xml_has(xml,"<DSIDSCSliceWidth>640</DSIDSCSliceWidth>")&&
		panel_xml_has(xml,"<DSIDSCSliceHeight>12</DSIDSCSliceHeight>")&&
		panel_xml_has(xml,"<DSIDSCSlicePerPacket>2</DSIDSCSlicePerPacket>"),"write the 640x12 slices, two per packet");
	check(panel_xml_has(xml,"<DSIBitClockFrequency>1384000000</DSIBitClockFrequency>")&&
		panel_xml_has(xml,"<DSILanes>4</DSILanes>"),"write the 1384 MHz bit clock on four lanes");
	check(panel_xml_has(xml,"<HorizontalActive>1280</HorizontalActive>")&&
		panel_xml_has(xml,"<VerticalActive>2772</VerticalActive>")&&
		panel_xml_has(xml,"<HorizontalFrontPorch>408</HorizontalFrontPorch>")&&
		panel_xml_has(xml,"<VerticalFrontPorch>54</VerticalFrontPorch>")&&
		panel_xml_has(xml,"<VerticalBackPorch>10</VerticalBackPorch>"),"write the panel's active timing");

	check(!panel_xml_set_flag(tree,"qcom,mdss-dsi-te-check-enable",false),"drop te-check-enable");
	REBUILD();
	check(panel_xml_in_dsi_group(xml," <DSITECheckEnable>False</DSITECheckEnable>\n"),
		"leave tear check off for a panel without te-check-enable");
	check(!panel_xml_set_flag(tree,"qcom,mdss-dsi-te-check-enable",true)&&
		!panel_xml_set_flag(tree,"qcom,mdss-tear-check-disable",true),"enable tear check and also disable it");
	REBUILD();
	check(panel_xml_has(xml,"<DSITECheckEnable>False</DSITECheckEnable>"),"a tear-check disable wins over te-check-enable");
	check(!panel_xml_set_flag(tree,"qcom,mdss-tear-check-disable",false)&&
		!panel_xml_set_flag(tree,"qcom,mdss-dsi-te-using-te-pin",false),"drop te-using-te-pin");
	REBUILD();
	check(panel_xml_has(xml,"<DSITECheckEnable>True</DSITECheckEnable>")&&
		panel_xml_has(xml,"<DSITEUsingDedicatedTEPin>False</DSITEUsingDedicatedTEPin>"),
		"keep the TE pin off for a panel without hardware vsync");
	check(!panel_xml_set_flag(tree,"qcom,mdss-dsi-te-using-te-pin",true),"restore te-using-te-pin");

	check(!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-start-pos",11)&&
		!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-threshold-continue",5)&&
		!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-threshold-start",4)&&
		!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-rd-ptr-trigger-intr",2773)&&
		!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-init-val",2772),
		"name every tear-check number on the panel");
	REBUILD();
	check(panel_xml_in_dsi_group(xml," <DSITEvSyncStartPos>11</DSITEvSyncStartPos>\n")&&
		panel_xml_in_dsi_group(xml," <DSITEvSyncContinueLines>5</DSITEvSyncContinueLines>\n")&&
		panel_xml_in_dsi_group(xml," <DSITEvSyncRdPtrIrqLine>2773</DSITEvSyncRdPtrIrqLine>\n")&&
		panel_xml_in_dsi_group(xml," <DSITEvSyncInitVal>2772</DSITEvSyncInitVal>\n"),
		"write the named start position, continue threshold, read-pointer line and init value");
	check(panel_xml_in_dsi_group(xml," <DSITEvSyncStartLineDivisor>693</DSITEvSyncStartLineDivisor>\n")&&2772/693==4,
		"give the start threshold as the active-height divisor that yields it");
	/* The generator describes the first timing the tree lists. */
	panel=fdt_first_subnode(tree,fdt_path_offset(tree,"/soc/panel/qcom,mdss-dsi-display-timings"));
	check(panel>=0&&fdt_setprop_u32(tree,panel,"qcom,mdss-tear-check-start-pos",20)>=0,
		"name another start position on the described timing");
	REBUILD();
	check(panel_xml_has(xml,"<DSITEvSyncStartPos>20</DSITEvSyncStartPos>")&&!panel_xml_has(xml,"<DSITEvSyncStartPos>11<"),
		"a timing's own tear-check number wins over the panel's");
	check(!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-threshold-start",0),"zero start threshold");
	REBUILD();
	check(!panel_xml_has(xml,"DSITEvSyncStartLineDivisor"),"leave out a zero start threshold");
	check(!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-threshold-start",2773),
		"a start threshold beyond the active height");
	REBUILD();
	check(!panel_xml_has(xml,"DSITEvSyncStartLineDivisor"),"leave out a start threshold beyond the active height");
	panel=fdt_path_offset(tree,"/soc/panel");
	check(panel>=0&&fdt_setprop_u64(tree,panel,"qcom,mdss-tear-check-sync-init-val",UINT64_C(0x100000000))>=0,
		"an init value wider than 32 bits");
	REBUILD();
	check(!panel_xml_has(xml,"DSITEvSyncInitVal"),"leave out a tear-check number wider than 32 bits");

	/* Video mode: the TE and tear-check properties change nothing. */
	panel=fdt_path_offset(tree,"/soc/panel");
	check(panel>=0&&fdt_setprop_string(tree,panel,"qcom,mdss-dsi-panel-type","dsi_video_mode")>=0&&
		!panel_xml_set_number(tree,"/soc/panel","qcom,mdss-tear-check-sync-init-val",2772),
		"turn the panel into a video-mode panel that keeps every TE property");
	REBUILD();
	check(xml&&!panel_xml_has(xml,"DSITE")&&panel_xml_has(xml,"<InterfaceType>8</InterfaceType>"),
		"write no tear-check tags for a video-mode panel");
	panel_xml_drop(tree,"/soc/panel",panel_xml_te_flags,ARRAY_SIZE(panel_xml_te_flags));
	panel_xml_drop(tree,"/soc/panel",panel_xml_tear_numbers,ARRAY_SIZE(panel_xml_tear_numbers));
	panel_xml_drop(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@0",panel_xml_tear_numbers,ARRAY_SIZE(panel_xml_tear_numbers));
	panel_xml_drop(tree,"/soc/panel/qcom,mdss-dsi-display-timings/timing@1",panel_xml_tear_numbers,ARRAY_SIZE(panel_xml_tear_numbers));
	bare=acpi_panel_xml(tree,&bare_length);
	check(xml&&bare&&length==bare_length&&!memcmp(xml,bare,length),
		"a video-mode panel's XML is byte-identical with and without TE and tear-check properties");

	#define SECOND() do{free(xml);xml=acpi_panel_rom(tree,ACPI_PANEL_SECONDARY,&length,NULL,NULL);}while(0)
	SECOND();
	check(!xml,"describe no second panel without a secondary display");
	check(!panel_xml_add_secondary(tree),"add a secondary display and its panel");
	SECOND();
	check(!xml,"describe no second panel for a secondary display that names none");
	check(!panel_xml_set_number(tree,"/soc/lower-display","qcom,dsi-default-panel",0x40),"name the panel on the display");
	SECOND();
	check(!xml,"describe no second panel that is not wired as a secondary");
	check(!panel_xml_set_number(tree,"/soc/lower","qcom,dsi-sec-ctrl-num",1),"wire the panel to DSI1");
	SECOND();
	check(panel_xml_has(xml,"<PanelDescription>lower panel</PanelDescription>")&&
		panel_xml_has(xml,"<VerticalActive>960</VerticalActive>"),"describe the panel the secondary display names");
	check(panel_xml_in_dsi_group(xml," <DSIControllerMapping>\n  01\n </DSIControllerMapping>\n"),
		"name the controller of a lone panel on DSI1");
	check(panel_xml_in_dsi_group(xml," <DSITEvSyncSelect>1</DSITEvSyncSelect>\n"),"feed tear check from the display's TE source");
	check(panel_xml_has(xml,"<DSIInitSequence>\n 15 60 01\n 05 29\n FF 32\n</DSIInitSequence>\n"),
		"end the initialization with the commands due once the panel is on");
	check(panel_xml_has(xml,"<BacklightType>3</BacklightType>"),"take the backlight control from the secondary's property");
	check(!panel_xml_set_number(tree,"/soc/lower","qcom,dsi-sec-ctrl-num",0)&&
		!panel_xml_set_number(tree,"/soc/lower-display","qcom,panel-te-source",0),"move the panel to DSI0 and the first TE source");
	SECOND();
	check(xml&&!panel_xml_has(xml,"DSIControllerMapping")&&!panel_xml_has(xml,"DSITEvSyncSelect"),
		"write neither tag for what the display driver assumes");
	REBUILD();
	check(xml&&length==bare_length&&!memcmp(xml,bare,length),"a second panel leaves the first one's XML alone");

	static const uint8_t cells[8]={0,0,0,1,0,0,0,1};
	static const struct{
		int length;
		const char*message;
	}wirings[]={
		{0,"an empty secondary controller list"},
		{2,"half a cell as the secondary controller"},
		{6,"a cell and a half as the secondary controllers"},
		{8,"the same secondary controller twice"},
	};
	for(size_t i=0;i<ARRAY_SIZE(wirings);i++){
		panel=fdt_path_offset(tree,"/soc/lower");
		check(panel>=0&&fdt_setprop(tree,panel,"qcom,dsi-sec-ctrl-num",cells,wirings[i].length)>=0,wirings[i].message);
		SECOND();
		check(!xml,"describe no second panel with that wiring");
	}
	check(!panel_xml_set_number(tree,"/soc/lower","qcom,dsi-sec-ctrl-num",2),"wire the panel to a third controller");
	SECOND();
	check(!xml,"describe no second panel on a controller there is not");
	check(!panel_xml_set_number(tree,"/soc/lower","qcom,dsi-sec-ctrl-num",1)&&
		!panel_xml_set_number(tree,"/soc/lower","qcom,panel-sec-supply-entries",0x41)&&
		(panel=fdt_path_offset(tree,"/soc"))>=0&&(panel=fdt_add_subnode(tree,panel,"entries"))>=0&&
		fdt_setprop_u32(tree,panel,"phandle",0x41)>=0&&(panel=fdt_add_subnode(tree,panel,"entry@0"))>=0&&
		fdt_setprop_string(tree,panel,"qcom,supply-name","avdd")>=0,"give the second panel a supply its display does not name");
	SECOND();
	check(xml,"describe a second panel whose rail nothing switches");
	panel=fdt_path_offset(tree,"/soc/lower-display");
	check(panel>=0&&fdt_setprop(tree,panel,"avdd-supply",cells,2)>=0,"half a phandle as the supply");
	SECOND();
	check(!xml,"describe no second panel with half a phandle as its supply");
	panel=fdt_path_offset(tree,"/soc/lower-display");
	check(panel>=0&&fdt_setprop(tree,panel,"avdd-supply",NULL,0)>=0,"an empty supply");
	SECOND();
	check(!xml,"describe no second panel with an empty supply");
	#undef SECOND

	log_info("=== Qualcomm panel XML self test: %d passed, %d failed ===",passed,failed);
	r=failed?EIO:0;
out:
	free(xml);
	free(bare);
	free(storage);
	#undef REBUILD
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_panel_xml,"qcom-panel-xml","Qualcomm panel XML tear check and DSC self test",
	qcom_panel_xml_selftest,SELFTEST_DEFAULT);
