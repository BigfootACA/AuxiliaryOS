/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-dsi-splash-test"
#include"../../drivers/interaction/display/qcom/qcom-display.h"
#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<stdlib.h>

typedef struct splash_fixture{
	uint32_t storage[8192];
	uint32_t controller[0x300/4];
	fdt tree;
	device mdss;
}splash_fixture;

static unsigned passed,failed;

struct splash_log_capture {
	unsigned int warnings;
};

static bool splash_capture_warning(log_level level, const char *str, size_t length, void *data)
{
	struct splash_log_capture *capture = data;

	(void)length;
	if (level == LOG_WARNING && strstr(str, "framebuffer@fc800000") &&
	    strstr(str, "panel mode dimensions differ"))
		capture->warnings++;
	return true;
}

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static int splash_fixture_build(splash_fixture *f)
{
	fdt tree=f->storage;
	fdt64_t reg[]={cpu_to_fdt64(0x90000000),cpu_to_fdt64(0x1000000)};
	int parent,node,timing;
	f->tree=tree;
	if (fdt_create_empty_tree(tree, sizeof(f->storage)) ||
	    fdt_setprop_u32(tree, 0, "#address-cells", 2) ||
	    fdt_setprop_u32(tree, 0, "#size-cells", 2))
		return EIO;
	parent=fdt_add_subnode(tree,0,"reserved-memory");
	if(parent<0||fdt_setprop_u32(tree,parent,"#address-cells",2)||
	   fdt_setprop_u32(tree,parent,"#size-cells",2))return EIO;
	node=fdt_add_subnode(tree,parent,"framebuffer@90000000");
	if(node<0||fdt_setprop_string(tree,node,"label","cont_splash_region")||
	   fdt_setprop(tree,node,"reg",reg,sizeof(reg)))return EIO;
	parent=fdt_add_subnode(tree,0,"soc");
	if(parent<0)return EIO;
	node=fdt_add_subnode(tree,parent,"mdss");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,sde-kms")||
	   fdt_setprop_u32(tree,node,"phandle",4))return EIO;
	for(unsigned i=0;i<2;i++){
		parent=of_path_offset(tree,"/soc");
		node=fdt_add_subnode(tree,parent,i?"controller@1":"controller@0");
		if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,dsi-ctrl-hw-v2.2")||
		   fdt_setprop_u32(tree,node,"phandle",i?5:3)||
		   fdt_setprop_u32(tree,node,"cell-index",i))return EIO;
	}
	parent=of_path_offset(tree,"/soc");
	node=fdt_add_subnode(tree,parent,"panel");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",2)||
	   fdt_setprop_string(tree,node,"qcom,mdss-dsi-panel-type","dsi_cmd_mode"))return EIO;
	timing=fdt_add_subnode(tree,node,"qcom,mdss-dsi-display-timings");
	if(timing<0||(timing=fdt_add_subnode(tree,timing,"timing@0"))<0||
	   fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-width",1080)||
	   fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-height",2248))return EIO;
	parent=of_path_offset(tree,"/soc");
	node=fdt_add_subnode(tree,parent,"display");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,dsi-display")||
	   fdt_setprop(tree,node,"qcom,dsi-display-active",NULL,0)||
	   fdt_setprop_u32(tree,node,"qcom,mdp",4)||
	   fdt_setprop_u32(tree,node,"qcom,dsi-ctrl",3)||
	   fdt_setprop_u32(tree,node,"qcom,dsi-panel",2))return EIO;
	return 0;
}

static int splash_simplefb_fixture_build(splash_fixture *f)
{
	fdt64_t reg[] = { cpu_to_fdt64(0xfc800000), cpu_to_fdt64(0x2b00000) };
	fdt32_t controllers[] = { cpu_to_fdt32(3), cpu_to_fdt32(5) };
	fdt32_t panel_controllers[] = { cpu_to_fdt32(0), cpu_to_fdt32(1) };
	int chosen, reserved, memory, node, panel;

	if (splash_fixture_build(f))
		return EIO;
	if (fdt_del_node(f->tree, fdt_path_offset(f->tree, "/reserved-memory")) < 0)
		return EIO;
	reserved = fdt_add_subnode(f->tree, 0, "reserved-memory");
	if (reserved < 0 ||
	    fdt_setprop_u32(f->tree, reserved, "#address-cells", 2) ||
	    fdt_setprop_u32(f->tree, reserved, "#size-cells", 2) ||
	    fdt_setprop(f->tree, reserved, "ranges", NULL, 0))
		return -EIO;
	memory = fdt_add_subnode(f->tree, reserved, "framebuffer-memory");
	if (memory < 0 || fdt_setprop_u32(f->tree, memory, "phandle", 6) ||
	    fdt_setprop(f->tree, memory, "reg", reg, sizeof(reg)))
		return EIO;
	panel = fdt_path_offset(f->tree, "/soc/panel");
	if (panel < 0 ||
	    fdt_setprop_string(f->tree, panel, "qcom,mdss-dsi-panel-type", "dsi_video_mode") ||
	    fdt_setprop_u32(f->tree, panel, "qcom,mdss-dsi-bpp", 30) ||
	    fdt_setprop(f->tree, panel, "qcom,dsi-ctrl-num", panel_controllers,
			 sizeof(panel_controllers)))
		return EIO;
	node = fdt_path_offset(f->tree, "/soc/panel/qcom,mdss-dsi-display-timings/timing@0");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "qcom,mdss-dsi-panel-width", 952) ||
	    fdt_setprop_u32(f->tree, node, "qcom,mdss-dsi-panel-height", 3040))
		return EIO;
	node = fdt_path_offset(f->tree, "/soc/display");
	if (node < 0 ||
	    fdt_setprop(f->tree, node, "qcom,dsi-ctrl", controllers, sizeof(controllers)))
		return EIO;
	chosen = fdt_add_subnode(f->tree, 0, "chosen");
	if (chosen < 0)
		return EIO;
	node = fdt_add_subnode(f->tree, chosen, "framebuffer@fc800000");
	if (node < 0 ||
	    fdt_setprop_string(f->tree, node, "compatible", "simple-framebuffer") ||
	    fdt_setprop(f->tree, node, "reg", reg, sizeof(reg)) ||
	    fdt_setprop_u32(f->tree, node, "width", 1904) ||
	    fdt_setprop_u32(f->tree, node, "height", 3040) ||
	    fdt_setprop_u32(f->tree, node, "stride", 1904 * 4U) ||
	    fdt_setprop_string(f->tree, node, "format", "a8r8g8b8") ||
	    fdt_setprop_u32(f->tree, node, "memory-region", 6))
		return EIO;
	return 0;
}

static uint32_t splash_interfaces(splash_fixture*f){
	f->mdss.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/soc/mdss")};
	return qcom_dsi_firmware_scanout(&f->mdss);
}

static int splash_selftest(void){
	splash_fixture*f=zalloc(sizeof(*f));
	fdt32_t controllers[] = { cpu_to_fdt32(3), cpu_to_fdt32(5) };
	fdt32_t panels[] = { cpu_to_fdt32(2), cpu_to_fdt32(3) };

	static const display_timing video_mode = { .hdisplay = 1904, .vdisplay = 3040 };
	static const display_dsc_config dsc = {
		.bits_per_component = 10, .bits_per_pixel = 160,
		.slice_count = 2, .slice_chunk_size = 476,
	};
	static qcom_dsi host;
	uint32_t interfaces;
	bool controller_valid;
	log_backend *warning_backend = NULL;
	struct splash_log_capture warning_log = { 0 };
	int node, r = 0;

	if(!f)return ENOMEM;
	passed=failed=0;
	memzero(&host, sizeof(host));
#define RESET() do{if((r=splash_fixture_build(f))!=0)goto out;}while(0)
#define SET(_path,_property,_value) do{ \
	node=of_path_offset(f->tree,_path); \
	if(node<0||(_value)){log_error("fixture property %s",_property);r=EIO;goto out;} \
}while(0)
	RESET();
	check(splash_interfaces(f)==BIT(1),"retain a command panel without a video timing engine");
	r = splash_simplefb_fixture_build(f);
	if (r)
		goto out;
	interfaces = splash_interfaces(f);
	check(interfaces == (BIT(1) | BIT(2)),
	      "retain a bonded video panel covered only by a simple framebuffer");
	{
		fdt64_t narrow_reg[] = { cpu_to_fdt64(0xfc800000), cpu_to_fdt64(0x1000) };

		node = fdt_path_offset(f->tree, "/chosen/framebuffer@fc800000");
		check(node >= 0 && !fdt_setprop(f->tree, node, "reg", narrow_reg,
						 sizeof(narrow_reg)) &&
			      splash_interfaces(f) == (BIT(1) | BIT(2)),
			      "prefer a valid memory-region over a smaller simplefb reg");
	}
	host.base = (uint8_t *)f->controller;
	host.length = sizeof(f->controller);
	host.lanes = 3;
	host.mode_flags = MIPI_DSI_MODE_VIDEO;
	host.format = MIPI_DSI_FMT_RGB101010;
	host.bonded = host.cphy = host.is_6g = true;
	host.hw_version = DSI_6G_VERSION_2_8;
	host.dsc = &dsc;
	host.downstream_slices_per_packet = 2;
	dsi_write(&host, DSI_CTRL,
		  DSI_CTRL_ENABLE | DSI_CTRL_VIDEO_MODE | DSI_CTRL_CLOCK_LANE |
		  ((DSI_CTRL_LANE0 << 3) - DSI_CTRL_LANE0));
	dsi_write(&host, DSI_ACTIVE_H, 254U << 16);
	dsi_write(&host, DSI_ACTIVE_V, 3040U << 16);
	dsi_write(&host, DSI_VIDEO_COMPRESSION_CTRL,
		  DSI_COMPRESSION_ENABLE | DSI_COMPRESSION_EOL(1) |
		  DSI_COMPRESSION_DATATYPE(MIPI_DSI_COMPRESSED_PIXEL_STREAM) |
		  DSI_COMPRESSION_WORD_COUNT(952));
	dsi_write(&host, DSI_RESET, 0xa5);
	dsi_write(&host, DSI_PHY_RESET, 0x5a);
	controller_valid = dsi_firmware_mode_valid(&host, &video_mode);
	check(controller_valid && dsi_read(&host, DSI_RESET) == 0xa5 &&
	      dsi_read(&host, DSI_PHY_RESET) == 0x5a,
	      "accept enabled bonded video controller state without resetting DSI");
	warning_backend = log_register_flush_cb_no_replay("qcom-dsi-splash-warning", LOG_INFO,
								 splash_capture_warning,
								 &warning_log);
	check(warning_backend != NULL, "capture simple framebuffer fallback warning");
	SET("/chosen/framebuffer@fc800000", "width",
	    fdt_setprop_u32(f->tree, node, "width", 1903));
	check(!splash_interfaces(f) && warning_log.warnings == 1,
	      "reject a simple framebuffer too narrow for the panel mode with a warning");
	if (warning_backend) {
		log_unregister_flush_cb(warning_backend);
		warning_backend = NULL;
	}
	RESET();
	SET("/soc/display","label",fdt_setprop_string(f->tree,node,"label","primary"));
	node=of_path_offset(f->tree,"/soc/mdss");
	node=fdt_add_subnode(f->tree,node,"override-panel");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",6)||
	   fdt_setprop_string(f->tree,node,"qcom,mdss-dsi-panel-type","dsi_cmd_mode")){
		r=EIO;goto out;
	}
	node=fdt_add_subnode(f->tree,node,"qcom,mdss-dsi-display-timings");
	if(node<0||(node=fdt_add_subnode(f->tree,node,"timing@0"))<0||
	   fdt_setprop_u32(f->tree,node,"qcom,mdss-dsi-panel-width",1080)||
	   fdt_setprop_u32(f->tree,node,"qcom,mdss-dsi-panel-height",2248)){
		r=EIO;goto out;
	}
	(void)splash_interfaces(f);
	check(qcom_dsi_firmware_scanout_selected(&f->mdss,
	      "msm_drm.dsi_display0=override-panel:config0:")==BIT(1),
		"retain the boot panel override even when the default phandle names another panel");
	SET("/soc/display","label",fdt_setprop_string(f->tree,node,"label","secondary"));
	(void)splash_interfaces(f);
	check(!qcom_dsi_firmware_scanout_selected(&f->mdss,
	      "msm_drm.dsi_display0=override-panel:"),"do not apply a primary override to a secondary display");
	RESET();
	SET("/soc/display","qcom,mdp",fdt_delprop(f->tree,node,"qcom,mdp"));
	check(splash_interfaces(f)==BIT(1),"accept legacy sibling controllers without an MDP reference");
	SET("/soc/display","qcom,dsi-ctrl",fdt_setprop(f->tree,node,"qcom,dsi-ctrl",controllers,sizeof(controllers)));
	check(splash_interfaces(f)==(BIT(1)|BIT(2)),"retain both controllers of a bonded firmware panel");
	SET("/soc/panel", "qcom,dsi-ctrl-num",
	    fdt_setprop_u32(f->tree, node, "qcom,dsi-ctrl-num", 0));
	check(splash_interfaces(f) == BIT(1),
	      "retain only the controller selected by the panel");
	SET("/soc/panel", "qcom,dsi-ctrl-num",
	    fdt_delprop(f->tree, node, "qcom,dsi-ctrl-num"));
	SET("/soc/display","qcom,dsi-default-panel",fdt_setprop_u32(f->tree,node,"qcom,dsi-default-panel",2));
	SET("/soc/display","qcom,dsi-panel",fdt_delprop(f->tree,node,"qcom,dsi-panel"));
	check(splash_interfaces(f)==(BIT(1)|BIT(2)),"accept the downstream default panel reference");
	SET("/soc/display","qcom,dsi-default-panel",
	    fdt_setprop(f->tree,node,"qcom,dsi-default-panel",panels,sizeof(panels)));
	check(!splash_interfaces(f),"reject a multi-cell default panel reference");
	RESET();
	SET("/soc/display","qcom,dsi-panel",
	    fdt_setprop(f->tree,node,"qcom,dsi-panel",panels,sizeof(panels)));
	check(!splash_interfaces(f),"reject a multi-cell panel reference");
	RESET();
	controllers[1]=controllers[0];
	SET("/soc/display","qcom,dsi-ctrl",fdt_setprop(f->tree,node,"qcom,dsi-ctrl",controllers,sizeof(controllers)));
	check(!splash_interfaces(f),"reject repeated controller identities in a bonded panel");
	RESET();
	node=of_path_offset(f->tree,"/soc");
	node=fdt_add_subnode(f->tree,node,"display@1");
	if(node<0){r=EIO;goto out;}
	SET("/soc/display@1","compatible",
	    fdt_setprop_string(f->tree,node,"compatible","qcom,dsi-display"));
	SET("/soc/display@1","qcom,dsi-display-active",
	    fdt_setprop(f->tree,node,"qcom,dsi-display-active",NULL,0));
	SET("/soc/display@1","qcom,mdp",fdt_setprop_u32(f->tree,node,"qcom,mdp",4));
	SET("/soc/display@1","qcom,dsi-ctrl",fdt_setprop_u32(f->tree,node,"qcom,dsi-ctrl",3));
	SET("/soc/display@1","qcom,dsi-panel",fdt_setprop_u32(f->tree,node,"qcom,dsi-panel",2));
	check(!splash_interfaces(f),"reject a controller shared by two display nodes");
	RESET();
	SET("/soc/panel","type",fdt_setprop_string(f->tree,node,"qcom,mdss-dsi-panel-type","dsi_video_mode"));
	check(!splash_interfaces(f),"leave video scanout detection to the timing engine");
	const char*disabled[]={"/soc/display","/soc/panel","/soc/controller@0"};
	for(unsigned i=0;i<ARRAY_SIZE(disabled);i++){
		RESET();
		SET(disabled[i],"status",fdt_setprop_string(f->tree,node,"status","disabled"));
		check(!splash_interfaces(f),"ignore disabled firmware display resources");
	}
	RESET();
	SET("/soc/display","qcom,mdp",fdt_setprop_u32(f->tree,node,"qcom,mdp",3));
	check(!splash_interfaces(f),"do not claim another MDSS pipeline");
	RESET();
	SET("/soc/display","qcom,dsi-display-active",fdt_delprop(f->tree,node,"qcom,dsi-display-active"));
	check(!splash_interfaces(f),"do not infer ownership from an inactive panel");
	RESET();
	SET("/reserved-memory/framebuffer@90000000","reg",fdt_delprop(f->tree,node,"reg"));
	check(!splash_interfaces(f),"require a usable firmware framebuffer region");
	RESET();
	fdt64_t short_region[]={cpu_to_fdt64(0x90000000),cpu_to_fdt64(4096)};
	SET("/reserved-memory/framebuffer@90000000","reg",fdt_setprop(f->tree,node,"reg",short_region,sizeof(short_region)));
	check(!splash_interfaces(f),"reject a framebuffer smaller than the active panel");
	RESET();
	SET("/soc/controller@0","cell-index",fdt_setprop_u32(f->tree,node,"cell-index",31));
	check(!splash_interfaces(f),"reject a controller index outside the supported interface map");
	RESET();
	SET("/soc/display","qcom,dsi-ctrl",fdt_setprop(f->tree,node,"qcom,dsi-ctrl",controllers,1));
	check(!splash_interfaces(f),"reject a truncated controller reference");
	log_info("Qualcomm DSI splash self test: %u passed, %u failed",passed,failed);
	r=failed?EIO:0;
out:
	if (warning_backend)
		log_unregister_flush_cb(warning_backend);
	free(f);
	return r;
#undef SET
#undef RESET
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_splash,"qcom-dsi-splash","Qualcomm command splash ownership",splash_selftest,SELFTEST_DEFAULT);
